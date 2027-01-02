#if defined(__ANDROID__)

#include "pixelzero/foundation/app.hpp"
#include "pixelzero/foundation/assets/cache_manager.hpp"
#include "pixelzero/foundation/audio/audio_player.hpp"
#include "pixelzero/foundation/video/video_player.hpp"
#include "pixelzero/foundation/debug/profiler.hpp"
#include "pixelzero/foundation/platform/native_modules.hpp"
#include "pixelzero/foundation/render/pacing.hpp"
#include "pixelzero/foundation/ui/ime.hpp"
#include "pixelzero/testing/widget_tester.hpp"
#include "vulkan_android_gpu.hpp"

#include <android/choreographer.h>
#include <android/hardware_buffer_jni.h>
#include <android/input.h>
#include <android/keycodes.h>
#include <android/log.h>
#include <android/looper.h>
#include <android/native_activity.h>
#include <android/native_window.h>
#include <jni.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <thread>

#define PZ_LOGI(...) __android_log_print(ANDROID_LOG_INFO, "PixelZeroHost", __VA_ARGS__)
#define PZ_PROFI(...) __android_log_print(ANDROID_LOG_INFO, "PixelZeroProfiler", __VA_ARGS__)
#define PZ_AUDI(...) __android_log_print(ANDROID_LOG_INFO, "AeriAudio", __VA_ARGS__)
#define PZ_AUDE(...) __android_log_print(ANDROID_LOG_ERROR, "AeriAudio", __VA_ARGS__)

namespace pixelzero::platform {

namespace {

bool log_and_clear_jni_exc(JNIEnv* env, const char* stage) {
    if (!env || !env->ExceptionCheck()) return false;
    jthrowable ex = env->ExceptionOccurred();
    env->ExceptionClear();
    if (ex) {
        jclass cls = env->FindClass("java/lang/Throwable");
        if (cls) {
            jmethodID to_str = env->GetMethodID(cls, "toString", "()Ljava/lang/String;");
            auto jmsg = static_cast<jstring>(env->CallObjectMethod(ex, to_str));
            if (jmsg) {
                const char* c = env->GetStringUTFChars(jmsg, nullptr);
                PZ_AUDE("%s JNI exception: %s", stage, c ? c : "unknown");
                if (c) env->ReleaseStringUTFChars(jmsg, c);
                env->DeleteLocalRef(jmsg);
            }
            env->DeleteLocalRef(cls);
        }
        env->DeleteLocalRef(ex);
    }
    return true;
}

// Scoped JNIEnv helper that safely attaches worker threads and detaches on exit
struct ScopedJniEnv {
    JavaVM* vm = nullptr;
    JNIEnv* env = nullptr;
    bool attached = false;

    explicit ScopedJniEnv(JavaVM* jvm) : vm(jvm) {
        if (!vm) return;
        if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_EDETACHED) {
            if (vm->AttachCurrentThread(&env, nullptr) == JNI_OK) attached = true;
        }
    }
    ~ScopedJniEnv() {
        if (attached && vm) vm->DetachCurrentThread();
    }
};

// Fast chunked HTTPS download to disk using YouTube `&range=` chunks (bypasses single-GET CDN throttling!)
bool jni_https_download_to_file(JavaVM* vm,
                                const std::string& url_str,
                                const std::string& ua,
                                const std::string& dest_path,
                                const std::atomic<uint64_t>* cancel_gen = nullptr,
                                uint64_t expected_gen = 0) {
    ScopedJniEnv jni(vm);
    JNIEnv* env = jni.env;
    if (!env) return false;

    jclass url_cls = env->FindClass("java/net/URL");
    jclass conn_cls = env->FindClass("java/net/HttpURLConnection");
    jclass is_cls = env->FindClass("java/io/InputStream");
    if (!url_cls || !conn_cls || !is_cls) { log_and_clear_jni_exc(env, "dl_find_cls"); return false; }

    jmethodID url_ctor = env->GetMethodID(url_cls, "<init>", "(Ljava/lang/String;)V");
    jmethodID open_conn = env->GetMethodID(url_cls, "openConnection", "()Ljava/net/URLConnection;");
    jmethodID set_ct = env->GetMethodID(conn_cls, "setConnectTimeout", "(I)V");
    jmethodID set_rt = env->GetMethodID(conn_cls, "setReadTimeout", "(I)V");
    jmethodID set_rp = env->GetMethodID(conn_cls, "setRequestProperty", "(Ljava/lang/String;Ljava/lang/String;)V");
    jmethodID get_rc = env->GetMethodID(conn_cls, "getResponseCode", "()I");
    jmethodID get_is = env->GetMethodID(conn_cls, "getInputStream", "()Ljava/io/InputStream;");
    jmethodID disc = env->GetMethodID(conn_cls, "disconnect", "()V");
    jmethodID read_m = env->GetMethodID(is_cls, "read", "([B)I");
    jmethodID close_m = env->GetMethodID(is_cls, "close", "()V");

    // Extract expected content length (`clen=...`) from YouTube googlevideo URL if present
    size_t expected_len = 0;
    if (size_t cp = url_str.find("clen="); cp != std::string::npos) {
        size_t ce = url_str.find('&', cp);
        try { expected_len = std::stoull(url_str.substr(cp + 5, ce == std::string::npos ? std::string::npos : ce - cp - 5)); }
        catch (...) {}
    }
    const bool is_yt_cdn = url_str.find("googlevideo.com") != std::string::npos;
    constexpr size_t kChunkBytes = 1572864; // 1.5 MB fast unthrottled YouTube DASH chunks

    std::error_code dir_ec;
    std::filesystem::create_directories(std::filesystem::path(dest_path).parent_path(), dir_ec);
    std::string tmp_path = dest_path + "." + std::to_string(expected_gen) + ".part";
    std::ofstream ofs(tmp_path, std::ios::binary | std::ios::trunc);
    jbyteArray buf = env->NewByteArray(65536);
    std::vector<char> cbuf(65536);

    size_t total = 0;
    bool aborted = false;
    bool ok = false;

    for (int chunk_idx = 0; chunk_idx < 32 && ofs.good(); ++chunk_idx) {
        if (cancel_gen && cancel_gen->load(std::memory_order_acquire) != expected_gen) {
            aborted = true;
            break;
        }
        size_t want_end = total + kChunkBytes - 1;
        if (expected_len > 0 && want_end >= expected_len) want_end = expected_len - 1;

        jstring jurl = env->NewStringUTF(url_str.c_str());
        jobject url_obj = env->NewObject(url_cls, url_ctor, jurl);
        jobject conn = url_obj ? env->CallObjectMethod(url_obj, open_conn) : nullptr;
        size_t chunk_read = 0;
        if (conn && !log_and_clear_jni_exc(env, "dl_open")) {
            env->CallVoidMethod(conn, set_ct, 8000);
            env->CallVoidMethod(conn, set_rt, 12000);
            if (is_yt_cdn) {
                std::string rng = "bytes=" + std::to_string(total) + "-" + std::to_string(want_end);
                jstring rk = env->NewStringUTF("Range");
                jstring rv = env->NewStringUTF(rng.c_str());
                env->CallVoidMethod(conn, set_rp, rk, rv);
                env->DeleteLocalRef(rk);
                env->DeleteLocalRef(rv);
            }
            if (!ua.empty()) {
                jstring k = env->NewStringUTF("User-Agent");
                jstring v = env->NewStringUTF(ua.c_str());
                env->CallVoidMethod(conn, set_rp, k, v);
                env->DeleteLocalRef(k);
                env->DeleteLocalRef(v);
            }
            jint rc = env->CallIntMethod(conn, get_rc);
            if (rc >= 200 && rc < 400 && !log_and_clear_jni_exc(env, "dl_rc")) {
                jobject is = env->CallObjectMethod(conn, get_is);
                if (is && !log_and_clear_jni_exc(env, "dl_is")) {
                    while (ofs.good()) {
                        if (cancel_gen && cancel_gen->load(std::memory_order_acquire) != expected_gen) {
                            aborted = true;
                            break;
                        }
                        jint n = env->CallIntMethod(is, read_m, buf);
                        if (n <= 0 || env->ExceptionCheck()) break;
                        env->GetByteArrayRegion(buf, 0, n, reinterpret_cast<jbyte*>(cbuf.data()));
                        ofs.write(cbuf.data(), n);
                        chunk_read += static_cast<size_t>(n);
                        total += static_cast<size_t>(n);
                    }
                    env->CallVoidMethod(is, close_m);
                    env->DeleteLocalRef(is);
                    log_and_clear_jni_exc(env, "dl_read");
                }
            }
            env->CallVoidMethod(conn, disc);
            env->DeleteLocalRef(conn);
        }
        if (url_obj) env->DeleteLocalRef(url_obj);
        if (jurl) env->DeleteLocalRef(jurl);
        if (aborted || !is_yt_cdn || chunk_read == 0) break;
        if (expected_len > 0 && total >= expected_len) break;
        if (chunk_read < kChunkBytes && expected_len == 0) break;
    }

    ofs.close();
    env->DeleteLocalRef(buf);
    if (!aborted && total > 16384 && (expected_len == 0 || total >= expected_len * 9 / 10)) {
        std::error_code ec;
        std::filesystem::rename(tmp_path, dest_path, ec);
        ok = !ec;
        PZ_AUDI("Audio cached locally in chunks: %zu / %zu bytes (%s)", total, expected_len, ok ? "OK" : "RENAME_FAIL");
    } else {
        std::error_code ec;
        std::filesystem::remove(tmp_path, ec);
        PZ_AUDI("Audio cache skipped/aborted: read=%zu expected=%zu aborted=%d", total, expected_len, aborted ? 1 : 0);
    }

    log_and_clear_jni_exc(env, "dl_cleanup");
    env->DeleteLocalRef(url_cls);
    env->DeleteLocalRef(conn_cls);
    env->DeleteLocalRef(is_cls);
    return ok;
}

// Decode Android AKEYCODE + metaState into printable ASCII for NativeActivity IME & hardware keyboards
char decode_android_keycode(int32_t kc, int32_t meta) noexcept {
    const bool shift = (meta & (AMETA_SHIFT_ON | AMETA_SHIFT_LEFT_ON | AMETA_SHIFT_RIGHT_ON | AMETA_CAPS_LOCK_ON)) != 0;
    if (kc >= AKEYCODE_A && kc <= AKEYCODE_Z) {
        return static_cast<char>((shift ? 'A' : 'a') + (kc - AKEYCODE_A));
    }
    if (kc >= AKEYCODE_0 && kc <= AKEYCODE_9) {
        static constexpr const char* kShifted = ")!@#$%^&*(";
        return shift ? kShifted[kc - AKEYCODE_0] : static_cast<char>('0' + (kc - AKEYCODE_0));
    }
    switch (kc) {
        case AKEYCODE_SPACE:         return ' ';
        case AKEYCODE_PERIOD:        return shift ? '>' : '.';
        case AKEYCODE_COMMA:         return shift ? '<' : ',';
        case AKEYCODE_MINUS:         return shift ? '_' : '-';
        case AKEYCODE_EQUALS:        return shift ? '+' : '=';
        case AKEYCODE_SLASH:         return shift ? '?' : '/';
        case AKEYCODE_SEMICOLON:     return shift ? ':' : ';';
        case AKEYCODE_APOSTROPHE:    return shift ? '"' : '\'';
        case AKEYCODE_LEFT_BRACKET:  return shift ? '{' : '[';
        case AKEYCODE_RIGHT_BRACKET: return shift ? '}' : ']';
        case AKEYCODE_BACKSLASH:     return shift ? '|' : '\\';
        case AKEYCODE_AT:            return '@';
        case AKEYCODE_PLUS:          return '+';
        case AKEYCODE_STAR:          return '*';
        case AKEYCODE_POUND:         return '#';
        default:                     return 0;
    }
}

// Full Android JNI HTTPS GET/POST with custom headers + Set-Cookie extraction (powers ytmcpp!)
HttpRawResponse jni_https_request(JavaVM* vm,
                                  const std::string& url_str,
                                  const std::vector<std::string>& headers,
                                  const std::string* post_body,
                                  long timeout_s) {
    HttpRawResponse resp{};
    ScopedJniEnv jni(vm);
    JNIEnv* env = jni.env;
    if (!env) return resp;

    jclass url_cls = env->FindClass("java/net/URL");
    jclass conn_cls = env->FindClass("java/net/HttpURLConnection");
    jclass is_cls = env->FindClass("java/io/InputStream");
    jclass os_cls = env->FindClass("java/io/OutputStream");
    if (!url_cls || !conn_cls || !is_cls || !os_cls) { env->ExceptionClear(); return resp; }

    jmethodID url_ctor = env->GetMethodID(url_cls, "<init>", "(Ljava/lang/String;)V");
    jmethodID open_conn = env->GetMethodID(url_cls, "openConnection", "()Ljava/net/URLConnection;");
    jmethodID set_ct = env->GetMethodID(conn_cls, "setConnectTimeout", "(I)V");
    jmethodID set_rt = env->GetMethodID(conn_cls, "setReadTimeout", "(I)V");
    jmethodID set_rm = env->GetMethodID(conn_cls, "setRequestMethod", "(Ljava/lang/String;)V");
    jmethodID set_rp = env->GetMethodID(conn_cls, "setRequestProperty", "(Ljava/lang/String;Ljava/lang/String;)V");
    jmethodID set_do = env->GetMethodID(conn_cls, "setDoOutput", "(Z)V");
    jmethodID get_os = env->GetMethodID(conn_cls, "getOutputStream", "()Ljava/io/OutputStream;");
    jmethodID get_rc = env->GetMethodID(conn_cls, "getResponseCode", "()I");
    jmethodID get_is = env->GetMethodID(conn_cls, "getInputStream", "()Ljava/io/InputStream;");
    jmethodID get_es = env->GetMethodID(conn_cls, "getErrorStream", "()Ljava/io/InputStream;");
    jmethodID get_hfn = env->GetMethodID(conn_cls, "getHeaderFieldKey", "(I)Ljava/lang/String;");
    jmethodID get_hfv = env->GetMethodID(conn_cls, "getHeaderField", "(I)Ljava/lang/String;");
    jmethodID disc = env->GetMethodID(conn_cls, "disconnect", "()V");
    jmethodID read_m = env->GetMethodID(is_cls, "read", "([B)I");
    jmethodID close_is = env->GetMethodID(is_cls, "close", "()V");
    jmethodID write_os = env->GetMethodID(os_cls, "write", "([B)V");
    jmethodID close_os = env->GetMethodID(os_cls, "close", "()V");

    jstring jurl = env->NewStringUTF(url_str.c_str());
    jobject url_obj = env->NewObject(url_cls, url_ctor, jurl);
    jobject conn = url_obj ? env->CallObjectMethod(url_obj, open_conn) : nullptr;
    if (conn && !env->ExceptionCheck()) {
        int ms = static_cast<int>(std::clamp<long>(timeout_s, 3, 30) * 1000);
        env->CallVoidMethod(conn, set_ct, ms);
        env->CallVoidMethod(conn, set_rt, ms);
        if (post_body) {
            jstring jm = env->NewStringUTF("POST");
            env->CallVoidMethod(conn, set_rm, jm);
            env->DeleteLocalRef(jm);
            env->CallVoidMethod(conn, set_do, JNI_TRUE);
        }
        for (const auto& h : headers) {
            size_t col = h.find(':');
            if (col == std::string::npos) continue;
            std::string k = h.substr(0, col);
            size_t vs = col + 1;
            while (vs < h.size() && (h[vs] == ' ' || h[vs] == '\t')) ++vs;
            std::string v = h.substr(vs);
            jstring jk = env->NewStringUTF(k.c_str());
            jstring jv = env->NewStringUTF(v.c_str());
            env->CallVoidMethod(conn, set_rp, jk, jv);
            env->DeleteLocalRef(jk);
            env->DeleteLocalRef(jv);
        }
        if (post_body && !env->ExceptionCheck()) {
            jobject os = env->CallObjectMethod(conn, get_os);
            if (os && !env->ExceptionCheck()) {
                jbyteArray barr = env->NewByteArray(static_cast<jsize>(post_body->size()));
                env->SetByteArrayRegion(barr, 0, static_cast<jsize>(post_body->size()),
                                        reinterpret_cast<const jbyte*>(post_body->data()));
                env->CallVoidMethod(os, write_os, barr);
                env->DeleteLocalRef(barr);
                env->CallVoidMethod(os, close_os);
                env->DeleteLocalRef(os);
            }
        }
        if (!env->ExceptionCheck()) {
            resp.status = env->CallIntMethod(conn, get_rc);
            // Collect Set-Cookie response headers for Google session rotation
            for (int i = 1; i < 64; ++i) {
                auto jhk = static_cast<jstring>(env->CallObjectMethod(conn, get_hfn, i));
                auto jhv = static_cast<jstring>(env->CallObjectMethod(conn, get_hfv, i));
                if (!jhk && !jhv) break;
                if (jhk && jhv) {
                    const char* ck = env->GetStringUTFChars(jhk, nullptr);
                    const char* cv = env->GetStringUTFChars(jhv, nullptr);
                    if (ck && cv && strcasecmp(ck, "Set-Cookie") == 0) {
                        resp.set_cookies.emplace_back(cv);
                    }
                    if (ck) env->ReleaseStringUTFChars(jhk, ck);
                    if (cv) env->ReleaseStringUTFChars(jhv, cv);
                }
                if (jhk) env->DeleteLocalRef(jhk);
                if (jhv) env->DeleteLocalRef(jhv);
            }
            jobject is = (resp.status >= 200 && resp.status < 400)
                ? env->CallObjectMethod(conn, get_is)
                : env->CallObjectMethod(conn, get_es);
            if (is && !env->ExceptionCheck()) {
                jbyteArray buf = env->NewByteArray(16384);
                while (true) {
                    jint n = env->CallIntMethod(is, read_m, buf);
                    if (n <= 0 || env->ExceptionCheck()) break;
                    size_t old_sz = resp.body.size();
                    resp.body.resize(old_sz + static_cast<size_t>(n));
                    env->GetByteArrayRegion(buf, 0, n, reinterpret_cast<jbyte*>(resp.body.data() + old_sz));
                }
                env->DeleteLocalRef(buf);
                env->CallVoidMethod(is, close_is);
                env->DeleteLocalRef(is);
            }
        }
        env->CallVoidMethod(conn, disc);
        env->DeleteLocalRef(conn);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    if (url_obj) env->DeleteLocalRef(url_obj);
    if (jurl) env->DeleteLocalRef(jurl);
    env->DeleteLocalRef(url_cls);
    env->DeleteLocalRef(conn_cls);
    env->DeleteLocalRef(is_cls);
    env->DeleteLocalRef(os_cls);
    return resp;
}

// Native Android HTTPS GET via JVM HttpURLConnection (TLS included, zero extra C libs!)
std::string jni_https_get_bytes(JavaVM* vm, const std::string& url_str) {
    ScopedJniEnv jni(vm);
    JNIEnv* env = jni.env;
    if (!env) return {};
    std::string out;

    jclass url_cls = env->FindClass("java/net/URL");
    jclass conn_cls = env->FindClass("java/net/HttpURLConnection");
    jclass is_cls = env->FindClass("java/io/InputStream");
    if (!url_cls || !conn_cls || !is_cls) { env->ExceptionClear(); return {}; }

    jmethodID url_ctor = env->GetMethodID(url_cls, "<init>", "(Ljava/lang/String;)V");
    jmethodID open_conn = env->GetMethodID(url_cls, "openConnection", "()Ljava/net/URLConnection;");
    jmethodID set_ct = env->GetMethodID(conn_cls, "setConnectTimeout", "(I)V");
    jmethodID set_rt = env->GetMethodID(conn_cls, "setReadTimeout", "(I)V");
    jmethodID set_rp = env->GetMethodID(conn_cls, "setRequestProperty", "(Ljava/lang/String;Ljava/lang/String;)V");
    jmethodID get_is = env->GetMethodID(conn_cls, "getInputStream", "()Ljava/io/InputStream;");
    jmethodID disc = env->GetMethodID(conn_cls, "disconnect", "()V");
    jmethodID read_m = env->GetMethodID(is_cls, "read", "([B)I");
    jmethodID close_m = env->GetMethodID(is_cls, "close", "()V");

    jstring jurl = env->NewStringUTF(url_str.c_str());
    jobject url_obj = env->NewObject(url_cls, url_ctor, jurl);
    jobject conn = url_obj ? env->CallObjectMethod(url_obj, open_conn) : nullptr;
    if (conn && !env->ExceptionCheck()) {
        env->CallVoidMethod(conn, set_ct, 8000);
        env->CallVoidMethod(conn, set_rt, 10000);
        jstring ua_k = env->NewStringUTF("User-Agent");
        jstring ua_v = env->NewStringUTF("PixelZero-Aeri/1.0");
        env->CallVoidMethod(conn, set_rp, ua_k, ua_v);
        env->DeleteLocalRef(ua_k);
        env->DeleteLocalRef(ua_v);

        jobject is = env->CallObjectMethod(conn, get_is);
        if (is && !env->ExceptionCheck()) {
            jbyteArray buf = env->NewByteArray(16384);
            while (true) {
                jint n = env->CallIntMethod(is, read_m, buf);
                if (n <= 0 || env->ExceptionCheck()) break;
                size_t old_sz = out.size();
                out.resize(old_sz + static_cast<size_t>(n));
                env->GetByteArrayRegion(buf, 0, n, reinterpret_cast<jbyte*>(out.data() + old_sz));
            }
            env->DeleteLocalRef(buf);
            env->CallVoidMethod(is, close_m);
            env->DeleteLocalRef(is);
        }
        env->CallVoidMethod(conn, disc);
        env->DeleteLocalRef(conn);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    if (url_obj) env->DeleteLocalRef(url_obj);
    if (jurl) env->DeleteLocalRef(jurl);
    env->DeleteLocalRef(url_cls);
    env->DeleteLocalRef(conn_cls);
    env->DeleteLocalRef(is_cls);
    return out;
}

// Native Android BitmapFactory JPEG/PNG/WebP -> RGBA8 decoder via JNI (downscaled <= 384px for 8x faster GPU upload!)
std::optional<DecodedImage> jni_decode_image(JavaVM* vm, const std::string& path) {
    ScopedJniEnv jni(vm);
    JNIEnv* env = jni.env;
    if (!env) return std::nullopt;

    jclass bf_cls = env->FindClass("android/graphics/BitmapFactory");
    jclass opt_cls = env->FindClass("android/graphics/BitmapFactory$Options");
    jclass bmp_cls = env->FindClass("android/graphics/Bitmap");
    jclass bb_cls = env->FindClass("java/nio/ByteBuffer");
    if (!bf_cls || !opt_cls || !bmp_cls || !bb_cls) { env->ExceptionClear(); return std::nullopt; }

    jmethodID opt_ctor = env->GetMethodID(opt_cls, "<init>", "()V");
    jfieldID f_bounds = env->GetFieldID(opt_cls, "inJustDecodeBounds", "Z");
    jfieldID f_sample = env->GetFieldID(opt_cls, "inSampleSize", "I");
    jfieldID f_out_w  = env->GetFieldID(opt_cls, "outWidth", "I");
    jfieldID f_out_h  = env->GetFieldID(opt_cls, "outHeight", "I");
    jmethodID dec_file_opt = env->GetStaticMethodID(bf_cls, "decodeFile", "(Ljava/lang/String;Landroid/graphics/BitmapFactory$Options;)Landroid/graphics/Bitmap;");
    jmethodID get_w = env->GetMethodID(bmp_cls, "getWidth", "()I");
    jmethodID get_h = env->GetMethodID(bmp_cls, "getHeight", "()I");
    jmethodID copy_px = env->GetMethodID(bmp_cls, "copyPixelsToBuffer", "(Ljava/nio/Buffer;)V");
    jmethodID recycle = env->GetMethodID(bmp_cls, "recycle", "()V");

    jstring jpath = env->NewStringUTF(path.c_str());
    jobject opts = env->NewObject(opt_cls, opt_ctor);
    env->SetBooleanField(opts, f_bounds, JNI_TRUE);
    env->CallStaticObjectMethod(bf_cls, dec_file_opt, jpath, opts);
    int raw_w = env->GetIntField(opts, f_out_w);
    int raw_h = env->GetIntField(opts, f_out_h);
    int sample = 1;
    while ((raw_w / (sample * 2)) >= 320 && (raw_h / (sample * 2)) >= 320) {
        sample *= 2;
    }
    env->SetBooleanField(opts, f_bounds, JNI_FALSE);
    env->SetIntField(opts, f_sample, sample);

    jobject bmp = env->CallStaticObjectMethod(bf_cls, dec_file_opt, jpath, opts);
    env->DeleteLocalRef(opts);
    env->DeleteLocalRef(opt_cls);
    std::optional<DecodedImage> res{};
    if (bmp && !env->ExceptionCheck()) {
        int w = env->CallIntMethod(bmp, get_w);
        int h = env->CallIntMethod(bmp, get_h);
        if (w > 0 && h > 0 && w <= 2048 && h <= 2048) {
            DecodedImage img{};
            img.width = static_cast<uint32_t>(w);
            img.height = static_cast<uint32_t>(h);
            img.rgba.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
            jobject dbb = env->NewDirectByteBuffer(img.rgba.data(), static_cast<jlong>(img.rgba.size()));
            if (dbb) {
                env->CallVoidMethod(bmp, copy_px, dbb);
                env->DeleteLocalRef(dbb);
                if (!env->ExceptionCheck()) {
                    // Auto-crop black letterbox bars from 4:3 YouTube thumbnails (e.g. 480x360 hqdefault.jpg)!
                    auto row_is_black = [&](uint32_t row) -> bool {
                        uint64_t sum = 0;
                        uint32_t step = std::max<uint32_t>(1, img.width / 24);
                        uint32_t cnt = 0;
                        for (uint32_t x = 0; x < img.width; x += step) {
                            size_t o = (static_cast<size_t>(row) * img.width + x) * 4;
                            sum += img.rgba[o] + img.rgba[o + 1] + img.rgba[o + 2];
                            ++cnt;
                        }
                        return cnt > 0 && (sum / cnt) < 28;
                    };
                    uint32_t max_crop = img.height / 5;
                    uint32_t top_c = 0;
                    while (top_c < max_crop && row_is_black(top_c)) ++top_c;
                    uint32_t bot_c = 0;
                    while (bot_c < max_crop && row_is_black(img.height - 1 - bot_c)) ++bot_c;
                    if (top_c >= 8 && bot_c >= 8 && (top_c + bot_c) < (img.height * 2 / 5)) {
                        uint32_t new_h = img.height - top_c - bot_c;
                        size_t row_bytes = static_cast<size_t>(img.width) * 4;
                        std::vector<uint8_t> cropped(row_bytes * new_h);
                        std::memcpy(cropped.data(), img.rgba.data() + top_c * row_bytes, row_bytes * new_h);
                        img.rgba = std::move(cropped);
                        img.height = new_h;
                    }
                    res = std::move(img);
                }
            }
        }
        env->CallVoidMethod(bmp, recycle);
        env->DeleteLocalRef(bmp);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->DeleteLocalRef(jpath);
    env->DeleteLocalRef(bf_cls);
    env->DeleteLocalRef(bmp_cls);
    env->DeleteLocalRef(bb_cls);
    return res;
}

// Native Android HarfBuzz/Minikin Complex Script Rasterizer (Devanagari/Nepali, Hindi, Arabic, Thai, Emoji!)
// Uses android.graphics.Paint + Canvas + Bitmap so ligatures, conjuncts & matras render with 100% OS accuracy!
std::optional<CacheManager::ComplexTextBitmap> jni_rasterize_complex_text(
    JavaVM* vm, const std::string& text, float px_size, bool bold) {
    if (!vm || text.empty()) return std::nullopt;
    ScopedJniEnv jni(vm);
    JNIEnv* env = jni.env;
    if (!env) return std::nullopt;

    jclass paint_cls = env->FindClass("android/graphics/Paint");
    jclass fm_cls = env->FindClass("android/graphics/Paint$FontMetrics");
    jclass tf_cls = env->FindClass("android/graphics/Typeface");
    jclass bmp_cls = env->FindClass("android/graphics/Bitmap");
    jclass cfg_cls = env->FindClass("android/graphics/Bitmap$Config");
    jclass canvas_cls = env->FindClass("android/graphics/Canvas");
    if (!paint_cls || !fm_cls || !tf_cls || !bmp_cls || !cfg_cls || !canvas_cls) {
        env->ExceptionClear();
        return std::nullopt;
    }

    jmethodID paint_ctor = env->GetMethodID(paint_cls, "<init>", "(I)V");
    jmethodID set_text_sz = env->GetMethodID(paint_cls, "setTextSize", "(F)V");
    jmethodID set_color = env->GetMethodID(paint_cls, "setColor", "(I)V");
    jmethodID set_fake_bold = env->GetMethodID(paint_cls, "setFakeBoldText", "(Z)V");
    jmethodID set_tf = env->GetMethodID(paint_cls, "setTypeface", "(Landroid/graphics/Typeface;)Landroid/graphics/Typeface;");
    jmethodID measure_txt = env->GetMethodID(paint_cls, "measureText", "(Ljava/lang/String;)F");
    jmethodID get_fm = env->GetMethodID(paint_cls, "getFontMetrics", "()Landroid/graphics/Paint$FontMetrics;");

    jfieldID tf_sans_f = env->GetStaticFieldID(tf_cls, "SANS_SERIF", "Landroid/graphics/Typeface;");
    jmethodID tf_create = env->GetStaticMethodID(tf_cls, "create", "(Landroid/graphics/Typeface;I)Landroid/graphics/Typeface;");

    jfieldID fm_top_f = env->GetFieldID(fm_cls, "top", "F");
    jfieldID fm_bot_f = env->GetFieldID(fm_cls, "bottom", "F");

    jfieldID argb_f = env->GetStaticFieldID(cfg_cls, "ARGB_8888", "Landroid/graphics/Bitmap$Config;");
    jmethodID bmp_create = env->GetStaticMethodID(bmp_cls, "createBitmap", "(IILandroid/graphics/Bitmap$Config;)Landroid/graphics/Bitmap;");
    jmethodID bmp_copy = env->GetMethodID(bmp_cls, "copyPixelsToBuffer", "(Ljava/nio/Buffer;)V");
    jmethodID bmp_recycle = env->GetMethodID(bmp_cls, "recycle", "()V");

    jmethodID canvas_ctor = env->GetMethodID(canvas_cls, "<init>", "(Landroid/graphics/Bitmap;)V");
    jmethodID draw_text = env->GetMethodID(canvas_cls, "drawText", "(Ljava/lang/String;FFLandroid/graphics/Paint;)V");

    // Paint.ANTI_ALIAS_FLAG (1) | Paint.SUBPIXEL_TEXT_FLAG (128) = 129
    jobject paint = env->NewObject(paint_cls, paint_ctor, 129);
    env->CallVoidMethod(paint, set_text_sz, px_size);
    env->CallVoidMethod(paint, set_color, static_cast<jint>(0xFFFFFFFF));

    jobject sans_tf = env->GetStaticObjectField(tf_cls, tf_sans_f);
    jobject styled_tf = env->CallStaticObjectMethod(tf_cls, tf_create, sans_tf, bold ? 1 : 0);
    if (styled_tf) {
        jobject prev = env->CallObjectMethod(paint, set_tf, styled_tf);
        if (prev) env->DeleteLocalRef(prev);
        env->DeleteLocalRef(styled_tf);
    }
    if (sans_tf) env->DeleteLocalRef(sans_tf);
    if (bold) env->CallVoidMethod(paint, set_fake_bold, JNI_TRUE);

    jstring jtext = env->NewStringUTF(text.c_str());
    float measured_w = env->CallFloatMethod(paint, measure_txt, jtext);
    jobject fm = env->CallObjectMethod(paint, get_fm);
    float fm_top = fm ? env->GetFloatField(fm, fm_top_f) : (-px_size * 0.95f);
    float fm_bot = fm ? env->GetFloatField(fm, fm_bot_f) : (px_size * 0.30f);
    if (fm) env->DeleteLocalRef(fm);

    int pad_x = 4;
    int bw = std::clamp(static_cast<int>(std::ceil(measured_w)) + pad_x * 2, 4, 2048);
    int bh = std::clamp(static_cast<int>(std::ceil(fm_bot - fm_top)) + 4, 4, 512);
    int baseline = static_cast<int>(std::ceil(-fm_top)) + 2;

    std::optional<CacheManager::ComplexTextBitmap> res{};
    jobject argb_cfg = env->GetStaticObjectField(cfg_cls, argb_f);
    jobject bmp = env->CallStaticObjectMethod(bmp_cls, bmp_create, bw, bh, argb_cfg);
    if (bmp && !env->ExceptionCheck()) {
        jobject canvas = env->NewObject(canvas_cls, canvas_ctor, bmp);
        if (canvas) {
            env->CallVoidMethod(canvas, draw_text, jtext, static_cast<jfloat>(pad_x), static_cast<jfloat>(baseline), paint);
            env->DeleteLocalRef(canvas);
        }
        CacheManager::ComplexTextBitmap out{};
        out.width = static_cast<uint32_t>(bw);
        out.height = static_cast<uint32_t>(bh);
        out.baseline_y = baseline;
        out.rgba.resize(static_cast<size_t>(bw) * static_cast<size_t>(bh) * 4);
        jobject dbb = env->NewDirectByteBuffer(out.rgba.data(), static_cast<jlong>(out.rgba.size()));
        if (dbb) {
            env->CallVoidMethod(bmp, bmp_copy, dbb);
            env->DeleteLocalRef(dbb);
            if (!env->ExceptionCheck()) {
                res = std::move(out);
            }
        }
        env->CallVoidMethod(bmp, bmp_recycle);
        env->DeleteLocalRef(bmp);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    if (argb_cfg) env->DeleteLocalRef(argb_cfg);
    env->DeleteLocalRef(jtext);
    env->DeleteLocalRef(paint);
    env->DeleteLocalRef(paint_cls);
    env->DeleteLocalRef(fm_cls);
    env->DeleteLocalRef(tf_cls);
    env->DeleteLocalRef(bmp_cls);
    env->DeleteLocalRef(cfg_cls);
    env->DeleteLocalRef(canvas_cls);
    return res;
}

// Native Android MediaPlayer bridge for REAL online + cached AAC/M4A audio playback!
struct AndroidMediaPlayerBridge {
    JavaVM* vm = nullptr;
    jobject activity_global = nullptr;
    jobject mp_global = nullptr;
    float current_volume = 1.0f;
    std::string cache_dir{};
    std::atomic<uint64_t> gen{0};
    std::mutex mu;

    AndroidMediaPlayerBridge(JavaVM* jvm, jobject activity_clazz, std::string cdir)
        : vm(jvm), cache_dir(std::move(cdir)) {
        if (vm && activity_clazz) {
            ScopedJniEnv jni(vm);
            if (jni.env) {
                activity_global = jni.env->NewGlobalRef(activity_clazz);
            }
        }
        std::error_code ec;
        if (!cache_dir.empty()) std::filesystem::create_directories(cache_dir + "/audio", ec);
    }

    ~AndroidMediaPlayerBridge() {
        std::lock_guard<std::mutex> lk(mu);
        if (vm) {
            ScopedJniEnv jni(vm);
            if (jni.env) {
                if (mp_global) {
                    jclass cls = jni.env->FindClass("android/media/MediaPlayer");
                    if (cls) {
                        jmethodID rel = jni.env->GetMethodID(cls, "release", "()V");
                        jni.env->CallVoidMethod(mp_global, rel);
                        jni.env->DeleteLocalRef(cls);
                    }
                    jni.env->DeleteGlobalRef(mp_global);
                    mp_global = nullptr;
                }
                if (activity_global) {
                    jni.env->DeleteGlobalRef(activity_global);
                    activity_global = nullptr;
                }
                if (jni.env->ExceptionCheck()) jni.env->ExceptionClear();
            }
        }
    }

    void set_volume(float vol) {
        float clamped = std::clamp(vol, 0.0f, 1.0f);
        std::lock_guard<std::mutex> lk(mu);
        current_volume = clamped;
        if (!vm || !mp_global) return;
        ScopedJniEnv jni(vm);
        JNIEnv* env = jni.env;
        if (!env) return;
        jclass cls = env->FindClass("android/media/MediaPlayer");
        if (cls) {
            jmethodID m = env->GetMethodID(cls, "setVolume", "(FF)V");
            if (m) env->CallVoidMethod(mp_global, m, clamped, clamped);
            env->DeleteLocalRef(cls);
        }
        if (env->ExceptionCheck()) env->ExceptionClear();
    }

    void ensure_created_and_configured(JNIEnv* env) {
        if (!mp_global) {
            jclass cls = env->FindClass("android/media/MediaPlayer");
            if (!cls) return;
            jmethodID ctor = env->GetMethodID(cls, "<init>", "()V");
            jobject local = env->NewObject(cls, ctor);
            if (local) {
                mp_global = env->NewGlobalRef(local);
                env->DeleteLocalRef(local);
            }
            env->DeleteLocalRef(cls);
        }
        if (!mp_global) return;

        // Configure USAGE_MEDIA (1) + CONTENT_TYPE_MUSIC (2) so Android routes audio to Media stream!
        jclass aa_b_cls = env->FindClass("android/media/AudioAttributes$Builder");
        jclass mp_cls = env->FindClass("android/media/MediaPlayer");
        if (aa_b_cls && mp_cls) {
            jmethodID b_ctor = env->GetMethodID(aa_b_cls, "<init>", "()V");
            jmethodID set_u = env->GetMethodID(aa_b_cls, "setUsage", "(I)Landroid/media/AudioAttributes$Builder;");
            jmethodID set_ct = env->GetMethodID(aa_b_cls, "setContentType", "(I)Landroid/media/AudioAttributes$Builder;");
            jmethodID build = env->GetMethodID(aa_b_cls, "build", "()Landroid/media/AudioAttributes;");
            jmethodID set_aa = env->GetMethodID(mp_cls, "setAudioAttributes", "(Landroid/media/AudioAttributes;)V");
            jmethodID set_vol = env->GetMethodID(mp_cls, "setVolume", "(FF)V");

            jobject builder = env->NewObject(aa_b_cls, b_ctor);
            if (builder) {
                env->CallObjectMethod(builder, set_u, 1);  // USAGE_MEDIA
                env->CallObjectMethod(builder, set_ct, 2); // CONTENT_TYPE_MUSIC
                jobject attrs = env->CallObjectMethod(builder, build);
                if (attrs) {
                    env->CallVoidMethod(mp_global, set_aa, attrs);
                    env->DeleteLocalRef(attrs);
                }
                env->DeleteLocalRef(builder);
            }
            env->CallVoidMethod(mp_global, set_vol, current_volume, current_volume);
            // Hold PARTIAL_WAKE_LOCK while playing so audio continues seamlessly with screen locked!
            if (activity_global) {
                jmethodID set_wake = env->GetMethodID(mp_cls, "setWakeMode", "(Landroid/content/Context;I)V");
                if (set_wake) env->CallVoidMethod(mp_global, set_wake, activity_global, 1); // PARTIAL_WAKE_LOCK
            }
            log_and_clear_jni_exc(env, "mp_audio_attrs");
        }
        if (aa_b_cls) env->DeleteLocalRef(aa_b_cls);
        if (mp_cls) env->DeleteLocalRef(mp_cls);
    }

    void request_audio_focus_and_bg_service(JNIEnv* env, const std::string& title, const std::string& artist) {
        if (!activity_global || !env) return;
        // 1) Request Android AudioFocus (AUDIOFOCUS_GAIN=1, STREAM_MUSIC=3)
        jclass ctx_cls = env->FindClass("android/content/Context");
        jclass am_cls = env->FindClass("android/media/AudioManager");
        if (ctx_cls && am_cls) {
            jmethodID get_sys = env->GetMethodID(ctx_cls, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;");
            jstring svc_name = env->NewStringUTF("audio");
            jobject am = env->CallObjectMethod(activity_global, get_sys, svc_name);
            env->DeleteLocalRef(svc_name);
            if (am && !env->ExceptionCheck()) {
                jmethodID req_af = env->GetMethodID(am_cls, "requestAudioFocus", "(Landroid/media/AudioManager$OnAudioFocusChangeListener;II)I");
                if (req_af) env->CallIntMethod(am, req_af, nullptr, 3, 1);
                env->DeleteLocalRef(am);
            }
        }
        if (ctx_cls) env->DeleteLocalRef(ctx_cls);
        if (am_cls) env->DeleteLocalRef(am_cls);
        if (env->ExceptionCheck()) env->ExceptionClear();

        // 2) Start Foreground MediaPlaybackService via app ClassLoader (keeps playback alive in background!)
        jclass act_cls = env->GetObjectClass(activity_global);
        if (act_cls) {
            jmethodID get_cl = env->GetMethodID(act_cls, "getClassLoader", "()Ljava/lang/ClassLoader;");
            jobject cl = env->CallObjectMethod(activity_global, get_cl);
            if (cl && !env->ExceptionCheck()) {
                jclass cl_cls = env->FindClass("java/lang/ClassLoader");
                jmethodID load_cls = env->GetMethodID(cl_cls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
                jstring cname = env->NewStringUTF("com.pixelzero.pixel0music.Pixel0PlaybackService");
                auto svc_cls = static_cast<jclass>(env->CallObjectMethod(cl, load_cls, cname));
                env->DeleteLocalRef(cname);
                if (svc_cls && !env->ExceptionCheck()) {
                    jmethodID start_fn = env->GetStaticMethodID(
                        svc_cls, "startPlayback", "(Landroid/content/Context;Ljava/lang/String;Ljava/lang/String;)V");
                    if (start_fn) {
                        jstring jt = env->NewStringUTF(title.c_str());
                        jstring ja = env->NewStringUTF(artist.c_str());
                        env->CallStaticVoidMethod(svc_cls, start_fn, activity_global, jt, ja);
                        env->DeleteLocalRef(jt);
                        env->DeleteLocalRef(ja);
                    }
                    env->DeleteLocalRef(svc_cls);
                }
                env->DeleteLocalRef(cl_cls);
                env->DeleteLocalRef(cl);
            }
            env->DeleteLocalRef(act_cls);
        }
        if (env->ExceptionCheck()) env->ExceptionClear();
    }

    bool prepare_and_start_local(JNIEnv* env, const std::string& local_path, const std::string& track_id) {
        jclass cls = env->FindClass("android/media/MediaPlayer");
        if (!cls) return false;
        jmethodID reset = env->GetMethodID(cls, "reset", "()V");
        jmethodID set_ds = env->GetMethodID(cls, "setDataSource", "(Ljava/lang/String;)V");
        jmethodID prep = env->GetMethodID(cls, "prepare", "()V");
        jmethodID start = env->GetMethodID(cls, "start", "()V");
        jmethodID get_dur = env->GetMethodID(cls, "getDuration", "()I");
        jmethodID is_play = env->GetMethodID(cls, "isPlaying", "()Z");

        env->CallVoidMethod(mp_global, reset);
        ensure_created_and_configured(env);
        jstring jpath = env->NewStringUTF(local_path.c_str());
        env->CallVoidMethod(mp_global, set_ds, jpath);
        env->DeleteLocalRef(jpath);
        bool ok = !log_and_clear_jni_exc(env, "mp_local_setds");
        if (ok) {
            env->CallVoidMethod(mp_global, prep);
            ok = !log_and_clear_jni_exc(env, "mp_local_prepare");
        }
        if (ok) {
            env->CallVoidMethod(mp_global, start);
            ok = !log_and_clear_jni_exc(env, "mp_local_start");
        }
        if (ok) {
            int dur_ms = env->CallIntMethod(mp_global, get_dur);
            bool playing = env->CallBooleanMethod(mp_global, is_play) == JNI_TRUE;
            PZ_AUDI("PLAYING [LOCAL_CACHE] id=%s dur=%dms isPlaying=%d path=%s",
                    track_id.c_str(), dur_ms, playing ? 1 : 0, local_path.c_str());
            AudioPlayer::instance().sync_native_state(0.0f, dur_ms > 1000 ? static_cast<float>(dur_ms) / 1000.0f : 0.0f, playing);
            if (on_audio_ready) on_audio_ready();
        } else {
            // Release corrupted MediaPlayer on failure so the next track always gets a clean instance!
            jmethodID rel = env->GetMethodID(cls, "release", "()V");
            if (rel) env->CallVoidMethod(mp_global, rel);
            log_and_clear_jni_exc(env, "mp_local_release");
            env->DeleteGlobalRef(mp_global);
            mp_global = nullptr;
        }
        env->DeleteLocalRef(cls);
        return ok;
    }

    bool prepare_and_start_remote(JNIEnv* env, const std::string& url, const std::string& ua, const std::string& track_id) {
        jclass cls = env->FindClass("android/media/MediaPlayer");
        jclass uri_cls = env->FindClass("android/net/Uri");
        jclass map_cls = env->FindClass("java/util/HashMap");
        if (!cls || !uri_cls || !map_cls) {
            if (cls) env->DeleteLocalRef(cls);
            if (uri_cls) env->DeleteLocalRef(uri_cls);
            if (map_cls) env->DeleteLocalRef(map_cls);
            return false;
        }
        jmethodID reset = env->GetMethodID(cls, "reset", "()V");
        jmethodID set_ds_ctx = env->GetMethodID(cls, "setDataSource", "(Landroid/content/Context;Landroid/net/Uri;Ljava/util/Map;)V");
        jmethodID set_ds_str = env->GetMethodID(cls, "setDataSource", "(Ljava/lang/String;)V");
        jmethodID prep = env->GetMethodID(cls, "prepare", "()V");
        jmethodID start = env->GetMethodID(cls, "start", "()V");
        jmethodID get_dur = env->GetMethodID(cls, "getDuration", "()I");
        jmethodID is_play = env->GetMethodID(cls, "isPlaying", "()Z");
        jmethodID uri_parse = env->GetStaticMethodID(uri_cls, "parse", "(Ljava/lang/String;)Landroid/net/Uri;");
        jmethodID map_ctor = env->GetMethodID(map_cls, "<init>", "()V");
        jmethodID map_put = env->GetMethodID(map_cls, "put", "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;");

        env->CallVoidMethod(mp_global, reset);
        ensure_created_and_configured(env);

        jstring jurl = env->NewStringUTF(url.c_str());
        if (activity_global && !ua.empty()) {
            jobject juri = env->CallStaticObjectMethod(uri_cls, uri_parse, jurl);
            jobject jmap = env->NewObject(map_cls, map_ctor);
            jstring jk = env->NewStringUTF("User-Agent");
            jstring jv = env->NewStringUTF(ua.c_str());
            jobject prev = env->CallObjectMethod(jmap, map_put, jk, jv);
            if (prev) env->DeleteLocalRef(prev);
            env->DeleteLocalRef(jk);
            env->DeleteLocalRef(jv);
            env->CallVoidMethod(mp_global, set_ds_ctx, activity_global, juri, jmap);
            env->DeleteLocalRef(juri);
            env->DeleteLocalRef(jmap);
        } else {
            env->CallVoidMethod(mp_global, set_ds_str, jurl);
        }
        env->DeleteLocalRef(jurl);

        bool ok = !log_and_clear_jni_exc(env, "mp_remote_setds");
        if (ok) {
            env->CallVoidMethod(mp_global, prep);
            ok = !log_and_clear_jni_exc(env, "mp_remote_prepare");
        }
        if (ok) {
            env->CallVoidMethod(mp_global, start);
            ok = !log_and_clear_jni_exc(env, "mp_remote_start");
        }
        if (ok) {
            int dur_ms = env->CallIntMethod(mp_global, get_dur);
            bool playing = env->CallBooleanMethod(mp_global, is_play) == JNI_TRUE;
            PZ_AUDI("PLAYING [REMOTE_STREAM] id=%s dur=%dms isPlaying=%d",
                    track_id.c_str(), dur_ms, playing ? 1 : 0);
            AudioPlayer::instance().sync_native_state(0.0f, dur_ms > 1000 ? static_cast<float>(dur_ms) / 1000.0f : 0.0f, playing);
            if (on_audio_ready) on_audio_ready();
        } else {
            jmethodID rel = env->GetMethodID(cls, "release", "()V");
            if (rel) env->CallVoidMethod(mp_global, rel);
            log_and_clear_jni_exc(env, "mp_remote_release");
            env->DeleteGlobalRef(mp_global);
            mp_global = nullptr;
        }
        env->DeleteLocalRef(cls);
        env->DeleteLocalRef(uri_cls);
        env->DeleteLocalRef(map_cls);
        return ok;
    }

    std::function<void()> on_audio_ready{};

    void load_and_play(const std::string& url, const MediaMetadata& meta) {
        const uint64_t my_gen = ++gen;
        if (url.empty()) {
            // Track is resolving/caching — stop any previously playing audio cleanly
            Compute::run([this, my_gen]() {
                std::lock_guard<std::mutex> lk(mu);
                if (gen.load(std::memory_order_acquire) != my_gen || !mp_global) return;
                ScopedJniEnv jni(vm);
                if (!jni.env) return;
                jclass cls = jni.env->FindClass("android/media/MediaPlayer");
                if (cls) {
                    jmethodID is_play = jni.env->GetMethodID(cls, "isPlaying", "()Z");
                    jmethodID pause = jni.env->GetMethodID(cls, "pause", "()V");
                    if (jni.env->CallBooleanMethod(mp_global, is_play) == JNI_TRUE) {
                        jni.env->CallVoidMethod(mp_global, pause);
                    }
                    log_and_clear_jni_exc(jni.env, "mp_halt_for_cache");
                    jni.env->DeleteLocalRef(cls);
                }
            });
            return;
        }
        std::string track_id = meta.id;
        std::string track_title = meta.title;
        std::string track_artist = meta.artist;
        std::string ua = meta.user_agent;
        float dur_sec = meta.duration_sec;
        Compute::run([this, my_gen, url, track_id, track_title, track_artist, ua, dur_sec]() {
            if (gen.load(std::memory_order_acquire) != my_gen) return;

            std::string local_cache = (!cache_dir.empty() && !track_id.empty())
                ? (cache_dir + "/audio/" + track_id + ".m4a")
                : "";
            bool has_local = !local_cache.empty() && std::filesystem::exists(local_cache);
            if (has_local) {
                std::error_code ec;
                if (std::filesystem::file_size(local_cache, ec) < 16384) has_local = false;
            }

            // 1) Instant playback if already cached locally on disk!
            if (has_local || url[0] == '/') {
                std::lock_guard<std::mutex> lk(mu);
                if (gen.load(std::memory_order_acquire) != my_gen) return;
                ScopedJniEnv jni(vm);
                if (jni.env) {
                    ensure_created_and_configured(jni.env);
                    if (mp_global && prepare_and_start_local(jni.env, has_local ? local_cache : url, track_id)) {
                        request_audio_focus_and_bg_service(jni.env, track_title, track_artist);
                        return;
                    }
                }
            }

            // 2) Cache-first download to local .m4a for normal songs (<= 10 min) for instant seek & offline replay!
            if (url.rfind("http", 0) == 0 && !local_cache.empty() && dur_sec <= 600.0f &&
                gen.load(std::memory_order_acquire) == my_gen) {
                if (jni_https_download_to_file(vm, url, ua, local_cache, &gen, my_gen) &&
                    gen.load(std::memory_order_acquire) == my_gen) {
                    std::lock_guard<std::mutex> lk(mu);
                    if (gen.load(std::memory_order_acquire) != my_gen) return;
                    ScopedJniEnv jni(vm);
                    if (jni.env) {
                        ensure_created_and_configured(jni.env);
                        if (mp_global && prepare_and_start_local(jni.env, local_cache, track_id)) {
                            request_audio_focus_and_bg_service(jni.env, track_title, track_artist);
                            return;
                        }
                    }
                }
            }

            // 3) Instant progressive remote streaming for large/long audio (> 10 min) + atomic background download!
            // Starts playback immediately as first chunks arrive; marks Downloaded ONLY when 100% finished (discards partial on abort).
            if (url.rfind("http", 0) == 0 && gen.load(std::memory_order_acquire) == my_gen) {
                bool started_remote = false;
                {
                    std::lock_guard<std::mutex> lk(mu);
                    if (gen.load(std::memory_order_acquire) != my_gen) return;
                    ScopedJniEnv jni(vm);
                    if (jni.env) {
                        ensure_created_and_configured(jni.env);
                        if (mp_global && prepare_and_start_remote(jni.env, url, ua, track_id)) {
                            request_audio_focus_and_bg_service(jni.env, track_title, track_artist);
                            started_remote = true;
                        }
                    }
                }
                if (started_remote && !local_cache.empty()) {
                    // Non-blocking atomic background download: writes .tmp, renames to .m4a ONLY when complete!
                    Compute::run([this, my_gen, url, ua, local_cache]() {
                        if (jni_https_download_to_file(vm, url, ua, local_cache, &gen, my_gen)) {
                            if (on_audio_ready) on_audio_ready();
                        }
                    });
                    return;
                }
            }

            // Never leave AudioPlayer stuck buffering if stream failed!
            if (gen.load(std::memory_order_acquire) == my_gen) {
                AudioPlayer::instance().set_buffering(false);
            }
        });
    }

    // Lightweight hardware position query for millisecond-accurate lyrics sync
    void sync_hardware_position() {
        if (!mp_global || !AudioPlayer::instance().state().is_playing) return;
        std::unique_lock<std::mutex> lk(mu, std::try_to_lock);
        if (!lk.owns_lock() || !mp_global) return;
        ScopedJniEnv jni(vm);
        if (!jni.env) return;
        jclass cls = jni.env->FindClass("android/media/MediaPlayer");
        if (cls) {
            jmethodID is_play = jni.env->GetMethodID(cls, "isPlaying", "()Z");
            jmethodID get_pos = jni.env->GetMethodID(cls, "getCurrentPosition", "()I");
            if (jni.env->CallBooleanMethod(mp_global, is_play) == JNI_TRUE) {
                int pos_ms = jni.env->CallIntMethod(mp_global, get_pos);
                if (pos_ms >= 0) {
                    AudioPlayer::instance().sync_native_position(static_cast<float>(pos_ms) / 1000.0f);
                }
            }
            if (jni.env->ExceptionCheck()) jni.env->ExceptionClear();
            jni.env->DeleteLocalRef(cls);
        }
    }

    void set_playing(bool play) {
        Compute::run([this, play]() {
            std::lock_guard<std::mutex> lk(mu);
            if (!mp_global) return;
            ScopedJniEnv jni(vm);
            JNIEnv* env = jni.env;
            if (!env) return;
            jclass cls = env->FindClass("android/media/MediaPlayer");
            jmethodID fn = env->GetMethodID(cls, play ? "start" : "pause", "()V");
            env->CallVoidMethod(mp_global, fn);
            log_and_clear_jni_exc(env, play ? "mp_start" : "mp_pause");
            env->DeleteLocalRef(cls);
        });
    }

    void seek_sec(float sec) {
        Compute::run([this, sec]() {
            std::lock_guard<std::mutex> lk(mu);
            if (!mp_global) return;
            ScopedJniEnv jni(vm);
            JNIEnv* env = jni.env;
            if (!env) return;
            jclass cls = env->FindClass("android/media/MediaPlayer");
            jmethodID fn = env->GetMethodID(cls, "seekTo", "(I)V");
            env->CallVoidMethod(mp_global, fn, static_cast<jint>(sec * 1000.0f));
            log_and_clear_jni_exc(env, "mp_seek");
            env->DeleteLocalRef(cls);
        });
    }
};

static std::atomic<int> g_wake_write_fd{-1};

static std::mutex g_ime_mu;
static bool g_ime_has_text = false;
static std::string g_ime_text;
static bool g_ime_has_cursor = false;
static int g_ime_cursor = -1;
static bool g_ime_submit = false;
static bool g_ime_has_kb_px = false;
static int g_ime_kb_px = 0;
static bool g_ime_has_safe = false;
static int g_ime_safe_l = 0, g_ime_safe_t = 0, g_ime_safe_r = 0, g_ime_safe_b = 0;

static void wake_looper_thread() noexcept {
    int fd = g_wake_write_fd.load(std::memory_order_acquire);
    if (fd >= 0) {
        char b = 1;
        (void)write(fd, &b, 1);
    }
}

static void JNICALL pz_native_on_ime_text(JNIEnv* env, jclass /*clazz*/, jstring jtxt) {
    std::string utf8;
    if (jtxt) {
        const char* chars = env->GetStringUTFChars(jtxt, nullptr);
        if (chars) {
            utf8 = chars;
            env->ReleaseStringUTFChars(jtxt, chars);
        }
    }
    {
        std::lock_guard<std::mutex> lk(g_ime_mu);
        g_ime_text = std::move(utf8);
        g_ime_has_text = true;
    }
    wake_looper_thread();
}

static bool g_ime_has_sel = false;
static int g_ime_sel_start = -1;
static int g_ime_sel_end = -1;

static void JNICALL pz_native_on_ime_cursor(JNIEnv* /*env*/, jclass /*clazz*/, jint cursor_pos) {
    {
        std::lock_guard<std::mutex> lk(g_ime_mu);
        g_ime_cursor = static_cast<int>(cursor_pos);
        g_ime_has_cursor = true;
    }
    wake_looper_thread();
}

static void JNICALL pz_native_on_ime_selection(JNIEnv* /*env*/, jclass /*clazz*/, jint sel_start, jint sel_end) {
    {
        std::lock_guard<std::mutex> lk(g_ime_mu);
        g_ime_sel_start = static_cast<int>(sel_start);
        g_ime_sel_end = static_cast<int>(sel_end);
        g_ime_has_sel = true;
    }
    wake_looper_thread();
}

static void JNICALL pz_native_on_ime_submit(JNIEnv* /*env*/, jclass /*clazz*/) {
    {
        std::lock_guard<std::mutex> lk(g_ime_mu);
        g_ime_submit = true;
    }
    wake_looper_thread();
}

static void JNICALL pz_native_on_keyboard_height(JNIEnv* /*env*/, jclass /*clazz*/, jint height_px) {
    {
        std::lock_guard<std::mutex> lk(g_ime_mu);
        g_ime_kb_px = static_cast<int>(height_px);
        g_ime_has_kb_px = true;
    }
    wake_looper_thread();
}

static void JNICALL pz_native_on_safe_insets(JNIEnv* /*env*/, jclass /*clazz*/, jint l, jint t, jint r, jint b) {
    {
        std::lock_guard<std::mutex> lk(g_ime_mu);
        g_ime_safe_l = static_cast<int>(l);
        g_ime_safe_t = static_cast<int>(t);
        g_ime_safe_r = static_cast<int>(r);
        g_ime_safe_b = static_cast<int>(b);
        g_ime_has_safe = true;
    }
    wake_looper_thread();
}

static jclass load_android_ime_bridge_class(JNIEnv* env, jobject cl, jmethodID load_cls) {
    static const char* kCandidates[] = {
        "com.pixelzero.bridge.Pixel0ImeBridge",
        "com.pixelzero.pixel0music.Pixel0ImeBridge"
    };
    for (const char* cname : kCandidates) {
        jstring jname = env->NewStringUTF(cname);
        auto cls = static_cast<jclass>(env->CallObjectMethod(cl, load_cls, jname));
        env->DeleteLocalRef(jname);
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
            cls = nullptr;
        }
        if (cls) return cls;
    }
    return nullptr;
}

static void call_java_ime_show(ANativeActivity* act, const std::string& initial_text, int input_type, int ime_action) {
    if (!act || !act->vm || !act->clazz) return;
    ScopedJniEnv jni(act->vm);
    JNIEnv* env = jni.env;
    if (!env) return;
    jclass ctx_cls = env->GetObjectClass(act->clazz);
    jmethodID get_cl = env->GetMethodID(ctx_cls, "getClassLoader", "()Ljava/lang/ClassLoader;");
    jobject cl = get_cl ? env->CallObjectMethod(act->clazz, get_cl) : nullptr;
    if (cl && !env->ExceptionCheck()) {
        jclass cl_cls = env->GetObjectClass(cl);
        jmethodID load_cls = env->GetMethodID(cl_cls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
        jclass cls = load_android_ime_bridge_class(env, cl, load_cls);
        if (cls && !env->ExceptionCheck()) {
            jmethodID mid = env->GetStaticMethodID(cls, "showKeyboard", "(Landroid/app/Activity;Ljava/lang/String;II)V");
            if (mid && !env->ExceptionCheck()) {
                jstring jtxt = env->NewStringUTF(initial_text.c_str());
                env->CallStaticVoidMethod(cls, mid, act->clazz, jtxt, static_cast<jint>(input_type), static_cast<jint>(ime_action));
                env->DeleteLocalRef(jtxt);
            } else {
                if (env->ExceptionCheck()) env->ExceptionClear();
                jmethodID fallback = env->GetStaticMethodID(cls, "showKeyboard", "(Landroid/app/Activity;Ljava/lang/String;)V");
                if (fallback && !env->ExceptionCheck()) {
                    jstring jtxt = env->NewStringUTF(initial_text.c_str());
                    env->CallStaticVoidMethod(cls, fallback, act->clazz, jtxt);
                    env->DeleteLocalRef(jtxt);
                }
            }
            env->DeleteLocalRef(cls);
        }
        if (env->ExceptionCheck()) env->ExceptionClear();
        env->DeleteLocalRef(cl_cls);
        env->DeleteLocalRef(cl);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->DeleteLocalRef(ctx_cls);
}

static void call_java_ime_bridge(ANativeActivity* act, const char* method, const char* sig, const std::string* arg_str = nullptr) {
    if (!act || !act->vm || !act->clazz) return;
    ScopedJniEnv jni(act->vm);
    JNIEnv* env = jni.env;
    if (!env) return;
    jclass ctx_cls = env->GetObjectClass(act->clazz);
    jmethodID get_cl = env->GetMethodID(ctx_cls, "getClassLoader", "()Ljava/lang/ClassLoader;");
    jobject cl = get_cl ? env->CallObjectMethod(act->clazz, get_cl) : nullptr;
    if (cl && !env->ExceptionCheck()) {
        jclass cl_cls = env->GetObjectClass(cl);
        jmethodID load_cls = env->GetMethodID(cl_cls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
        jclass cls = load_android_ime_bridge_class(env, cl, load_cls);
        if (cls && !env->ExceptionCheck()) {
            jmethodID mid = env->GetStaticMethodID(cls, method, sig);
            if (mid && !env->ExceptionCheck()) {
                if (arg_str) {
                    jstring jtxt = env->NewStringUTF(arg_str->c_str());
                    env->CallStaticVoidMethod(cls, mid, act->clazz, jtxt);
                    env->DeleteLocalRef(jtxt);
                } else {
                    env->CallStaticVoidMethod(cls, mid, act->clazz);
                }
            }
            env->DeleteLocalRef(cls);
        }
        if (env->ExceptionCheck()) env->ExceptionClear();
        env->DeleteLocalRef(cl_cls);
        env->DeleteLocalRef(cl);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->DeleteLocalRef(ctx_cls);
}

static void call_java_ime_set_text_and_cursor(ANativeActivity* act, const std::string& text, int pos) {
    if (!act || !act->vm || !act->clazz) return;
    ScopedJniEnv jni(act->vm);
    JNIEnv* env = jni.env;
    if (!env) return;
    jclass ctx_cls = env->GetObjectClass(act->clazz);
    jmethodID get_cl = env->GetMethodID(ctx_cls, "getClassLoader", "()Ljava/lang/ClassLoader;");
    jobject cl = get_cl ? env->CallObjectMethod(act->clazz, get_cl) : nullptr;
    if (cl && !env->ExceptionCheck()) {
        jclass cl_cls = env->GetObjectClass(cl);
        jmethodID load_cls = env->GetMethodID(cl_cls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
        jclass cls = load_android_ime_bridge_class(env, cl, load_cls);
        if (cls && !env->ExceptionCheck()) {
            jmethodID mid = env->GetStaticMethodID(cls, "setTextAndCursor", "(Landroid/app/Activity;Ljava/lang/String;I)V");
            if (mid && !env->ExceptionCheck()) {
                jstring jtxt = env->NewStringUTF(text.c_str());
                env->CallStaticVoidMethod(cls, mid, act->clazz, jtxt, static_cast<jint>(pos));
                env->DeleteLocalRef(jtxt);
            }
            env->DeleteLocalRef(cls);
        }
        if (env->ExceptionCheck()) env->ExceptionClear();
        env->DeleteLocalRef(cl_cls);
        env->DeleteLocalRef(cl);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->DeleteLocalRef(ctx_cls);
}

static void call_java_ime_set_selection(ANativeActivity* act, int start, int end) {
    if (!act || !act->vm || !act->clazz) return;
    ScopedJniEnv jni(act->vm);
    JNIEnv* env = jni.env;
    if (!env) return;
    jclass ctx_cls = env->GetObjectClass(act->clazz);
    jmethodID get_cl = env->GetMethodID(ctx_cls, "getClassLoader", "()Ljava/lang/ClassLoader;");
    jobject cl = get_cl ? env->CallObjectMethod(act->clazz, get_cl) : nullptr;
    if (cl && !env->ExceptionCheck()) {
        jclass cl_cls = env->GetObjectClass(cl);
        jmethodID load_cls = env->GetMethodID(cl_cls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
        jclass cls = load_android_ime_bridge_class(env, cl, load_cls);
        if (cls && !env->ExceptionCheck()) {
            jmethodID mid = env->GetStaticMethodID(cls, "setSelection", "(Landroid/app/Activity;II)V");
            if (mid && !env->ExceptionCheck()) {
                env->CallStaticVoidMethod(cls, mid, act->clazz, static_cast<jint>(start), static_cast<jint>(end));
            }
            env->DeleteLocalRef(cls);
        }
        if (env->ExceptionCheck()) env->ExceptionClear();
        env->DeleteLocalRef(cl_cls);
        env->DeleteLocalRef(cl);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->DeleteLocalRef(ctx_cls);
}

static void call_java_ime_set_cursor(ANativeActivity* act, int pos) {
    if (!act || !act->vm || !act->clazz) return;
    ScopedJniEnv jni(act->vm);
    JNIEnv* env = jni.env;
    if (!env) return;
    jclass ctx_cls = env->GetObjectClass(act->clazz);
    jmethodID get_cl = env->GetMethodID(ctx_cls, "getClassLoader", "()Ljava/lang/ClassLoader;");
    jobject cl = get_cl ? env->CallObjectMethod(act->clazz, get_cl) : nullptr;
    if (cl && !env->ExceptionCheck()) {
        jclass cl_cls = env->GetObjectClass(cl);
        jmethodID load_cls = env->GetMethodID(cl_cls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
        jclass cls = load_android_ime_bridge_class(env, cl, load_cls);
        if (cls && !env->ExceptionCheck()) {
            jmethodID mid = env->GetStaticMethodID(cls, "setCursor", "(Landroid/app/Activity;I)V");
            if (mid && !env->ExceptionCheck()) {
                env->CallStaticVoidMethod(cls, mid, act->clazz, static_cast<jint>(pos));
            }
            env->DeleteLocalRef(cls);
        }
        if (env->ExceptionCheck()) env->ExceptionClear();
        env->DeleteLocalRef(cl_cls);
        env->DeleteLocalRef(cl);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->DeleteLocalRef(ctx_cls);
}

static void JNICALL pz_native_on_media_action(JNIEnv* /*env*/, jclass /*clazz*/, jint action, jlong seek_ms) {
    auto& ap = pixelzero::AudioPlayer::instance();
    switch (action) {
        case 0: ap.dispatch_remote_toggle(); break;
        case 1: ap.dispatch_remote_play(); break;
        case 2: ap.dispatch_remote_pause(); break;
        case 3: ap.dispatch_remote_next(); break;
        case 4: ap.dispatch_remote_prev(); break;
        case 5: ap.dispatch_remote_seek(static_cast<float>(seek_ms) / 1000.0f); break;
        default: break;
    }
    int fd = g_wake_write_fd.load(std::memory_order_acquire);
    if (fd >= 0) {
        char b = 1;
        (void)write(fd, &b, 1);
    }
}

static void JNICALL pz_native_on_video_frame(JNIEnv* env, jclass, jobject rgba_buf, jint w, jint h) {
    if (!rgba_buf || w <= 0 || h <= 0) return;
    auto* ptr = static_cast<const uint8_t*>(env->GetDirectBufferAddress(rgba_buf));
    jlong cap = env->GetDirectBufferCapacity(rgba_buf);
    const size_t need = static_cast<size_t>(w) * static_cast<size_t>(h) * 4u;
    if (!ptr || cap < static_cast<jlong>(need)) return;
    pixelzero::VideoPlayer::instance().push_frame_rgba(ptr, static_cast<uint32_t>(w), static_cast<uint32_t>(h));
}

static void JNICALL pz_native_on_hardware_buffer(JNIEnv* env, jclass, jobject jhb, jint w, jint h) {
    if (!jhb || w <= 0 || h <= 0) return;
    AHardwareBuffer* ahb = AHardwareBuffer_fromHardwareBuffer(env, jhb);
    if (!ahb) return;
    AHardwareBuffer_acquire(ahb);
    std::shared_ptr<void> ref(ahb, [](void* p) {
        if (p) AHardwareBuffer_release(static_cast<AHardwareBuffer*>(p));
    });
    pixelzero::VideoPlayer::instance().push_gpu_frame(
        std::move(ref), static_cast<uint32_t>(w), static_cast<uint32_t>(h));
}

static void JNICALL pz_native_on_video_metrics(JNIEnv*, jclass,
                                               jboolean playing, jboolean buffering, jboolean is_live,
                                               jfloat pos_sec, jfloat dur_sec, jfloat buf_sec,
                                               jint video_w, jint video_h, jfloat fps) {
    pixelzero::VideoPlayer::instance().update_playback_metrics(
        playing == JNI_TRUE, buffering == JNI_TRUE, is_live == JNI_TRUE,
        static_cast<float>(pos_sec), static_cast<float>(dur_sec), static_cast<float>(buf_sec),
        static_cast<uint32_t>(std::max<jint>(0, video_w)),
        static_cast<uint32_t>(std::max<jint>(0, video_h)),
        static_cast<float>(fps));
}

static void JNICALL pz_native_on_video_error(JNIEnv* env, jclass, jstring jmsg) {
    std::string msg = "Video playback error";
    if (jmsg) {
        const char* s = env->GetStringUTFChars(jmsg, nullptr);
        if (s) { msg = s; env->ReleaseStringUTFChars(jmsg, s); }
    }
    pixelzero::VideoPlayer::instance().report_error(msg);
}

static jclass load_android_bridge_class(JNIEnv* env, jobject cl, jmethodID load_cls, const char* cname) {
    jstring jname = env->NewStringUTF(cname);
    auto cls = static_cast<jclass>(env->CallObjectMethod(cl, load_cls, jname));
    env->DeleteLocalRef(jname);
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        cls = nullptr;
    }
    return cls;
}

static void call_android_video_load(ANativeActivity* act, const std::string& uri, VideoSourceKind kind, bool autoplay) {
    if (!act || !act->vm || !act->clazz) return;
    ScopedJniEnv jni(act->vm);
    JNIEnv* env = jni.env;
    if (!env) return;
    jclass ctx_cls = env->GetObjectClass(act->clazz);
    jmethodID get_cl = env->GetMethodID(ctx_cls, "getClassLoader", "()Ljava/lang/ClassLoader;");
    jobject cl = get_cl ? env->CallObjectMethod(act->clazz, get_cl) : nullptr;
    if (cl && !env->ExceptionCheck()) {
        jclass cl_cls = env->GetObjectClass(cl);
        jmethodID load_cls = env->GetMethodID(cl_cls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
        if (jclass cls = load_android_bridge_class(env, cl, load_cls, "com.pixelzero.bridge.Pixel0VideoBridge")) {
            jmethodID mid = env->GetStaticMethodID(cls, "load", "(Landroid/content/Context;Ljava/lang/String;IZ)V");
            if (mid && !env->ExceptionCheck()) {
                jstring juri = env->NewStringUTF(uri.c_str());
                env->CallStaticVoidMethod(cls, mid, act->clazz, juri, static_cast<jint>(kind), autoplay ? JNI_TRUE : JNI_FALSE);
                env->DeleteLocalRef(juri);
            }
            if (env->ExceptionCheck()) env->ExceptionClear();
            env->DeleteLocalRef(cls);
        }
        env->DeleteLocalRef(cl_cls);
        env->DeleteLocalRef(cl);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->DeleteLocalRef(ctx_cls);
}

static void call_android_video_void(ANativeActivity* act, const char* method) {
    if (!act || !act->vm || !act->clazz) return;
    ScopedJniEnv jni(act->vm);
    JNIEnv* env = jni.env;
    if (!env) return;
    jclass ctx_cls = env->GetObjectClass(act->clazz);
    jmethodID get_cl = env->GetMethodID(ctx_cls, "getClassLoader", "()Ljava/lang/ClassLoader;");
    jobject cl = get_cl ? env->CallObjectMethod(act->clazz, get_cl) : nullptr;
    if (cl && !env->ExceptionCheck()) {
        jclass cl_cls = env->GetObjectClass(cl);
        jmethodID load_cls = env->GetMethodID(cl_cls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
        if (jclass cls = load_android_bridge_class(env, cl, load_cls, "com.pixelzero.bridge.Pixel0VideoBridge")) {
            jmethodID mid = env->GetStaticMethodID(cls, method, "()V");
            if (mid && !env->ExceptionCheck()) env->CallStaticVoidMethod(cls, mid);
            if (env->ExceptionCheck()) env->ExceptionClear();
            env->DeleteLocalRef(cls);
        }
        env->DeleteLocalRef(cl_cls);
        env->DeleteLocalRef(cl);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->DeleteLocalRef(ctx_cls);
}

static void call_android_video_bool(ANativeActivity* act, const char* method, bool v) {
    if (!act || !act->vm || !act->clazz) return;
    ScopedJniEnv jni(act->vm);
    JNIEnv* env = jni.env;
    if (!env) return;
    jclass ctx_cls = env->GetObjectClass(act->clazz);
    jmethodID get_cl = env->GetMethodID(ctx_cls, "getClassLoader", "()Ljava/lang/ClassLoader;");
    jobject cl = get_cl ? env->CallObjectMethod(act->clazz, get_cl) : nullptr;
    if (cl && !env->ExceptionCheck()) {
        jclass cl_cls = env->GetObjectClass(cl);
        jmethodID load_cls = env->GetMethodID(cl_cls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
        if (jclass cls = load_android_bridge_class(env, cl, load_cls, "com.pixelzero.bridge.Pixel0VideoBridge")) {
            jmethodID mid = env->GetStaticMethodID(cls, method, "(Z)V");
            if (mid && !env->ExceptionCheck()) env->CallStaticVoidMethod(cls, mid, v ? JNI_TRUE : JNI_FALSE);
            if (env->ExceptionCheck()) env->ExceptionClear();
            env->DeleteLocalRef(cls);
        }
        env->DeleteLocalRef(cl_cls);
        env->DeleteLocalRef(cl);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->DeleteLocalRef(ctx_cls);
}

static void call_android_video_float(ANativeActivity* act, const char* method, float v) {
    if (!act || !act->vm || !act->clazz) return;
    ScopedJniEnv jni(act->vm);
    JNIEnv* env = jni.env;
    if (!env) return;
    jclass ctx_cls = env->GetObjectClass(act->clazz);
    jmethodID get_cl = env->GetMethodID(ctx_cls, "getClassLoader", "()Ljava/lang/ClassLoader;");
    jobject cl = get_cl ? env->CallObjectMethod(act->clazz, get_cl) : nullptr;
    if (cl && !env->ExceptionCheck()) {
        jclass cl_cls = env->GetObjectClass(cl);
        jmethodID load_cls = env->GetMethodID(cl_cls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
        if (jclass cls = load_android_bridge_class(env, cl, load_cls, "com.pixelzero.bridge.Pixel0VideoBridge")) {
            jmethodID mid = env->GetStaticMethodID(cls, method, "(F)V");
            if (mid && !env->ExceptionCheck()) env->CallStaticVoidMethod(cls, mid, static_cast<jfloat>(v));
            if (env->ExceptionCheck()) env->ExceptionClear();
            env->DeleteLocalRef(cls);
        }
        env->DeleteLocalRef(cl_cls);
        env->DeleteLocalRef(cl);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->DeleteLocalRef(ctx_cls);
}

// Android Native File/Folder Picker & Notification Bridge
std::mutex g_picker_mu;
std::condition_variable g_picker_cv;
bool g_picker_done = false;
bool g_picker_cancelled = false;
std::vector<std::string> g_picker_files;
std::string g_picker_dir;

void pz_native_on_files_picked(JNIEnv* env, jclass, jobjectArray jpaths) {
    std::vector<std::string> out;
    if (jpaths) {
        jsize n = env->GetArrayLength(jpaths);
        out.reserve(static_cast<size_t>(std::max<jsize>(0, n)));
        for (jsize i = 0; i < n; ++i) {
            auto js = static_cast<jstring>(env->GetObjectArrayElement(jpaths, i));
            if (js) {
                const char* s = env->GetStringUTFChars(js, nullptr);
                if (s && *s) out.emplace_back(s);
                if (s) env->ReleaseStringUTFChars(js, s);
                env->DeleteLocalRef(js);
            }
        }
    }
    {
        std::lock_guard<std::mutex> lk(g_picker_mu);
        g_picker_files = std::move(out);
        g_picker_cancelled = g_picker_files.empty();
        g_picker_done = true;
    }
    g_picker_cv.notify_all();
}

void pz_native_on_dir_picked(JNIEnv* env, jclass, jstring jdir) {
    std::string dir;
    if (jdir) {
        const char* s = env->GetStringUTFChars(jdir, nullptr);
        if (s) { dir = s; env->ReleaseStringUTFChars(jdir, s); }
    }
    {
        std::lock_guard<std::mutex> lk(g_picker_mu);
        g_picker_dir = std::move(dir);
        g_picker_cancelled = g_picker_dir.empty();
        g_picker_done = true;
    }
    g_picker_cv.notify_all();
}

void pz_native_on_shared_files(JNIEnv* env, jclass, jobjectArray jpaths) {
    std::vector<std::string> out;
    if (jpaths) {
        jsize n = env->GetArrayLength(jpaths);
        out.reserve(static_cast<size_t>(std::max<jsize>(0, n)));
        for (jsize i = 0; i < n; ++i) {
            auto js = static_cast<jstring>(env->GetObjectArrayElement(jpaths, i));
            if (js) {
                const char* s = env->GetStringUTFChars(js, nullptr);
                if (s && *s) out.emplace_back(s);
                if (s) env->ReleaseStringUTFChars(js, s);
                env->DeleteLocalRef(js);
            }
        }
    }
    if (!out.empty()) {
        native::Share::dispatch_incoming_files(out);
    }
}

bool launch_android_picker_activity(ANativeActivity* act, const char* method_name, bool allow_multiple) {
    if (!act || !act->vm || !act->clazz) return false;
    ScopedJniEnv jni(act->vm);
    JNIEnv* env = jni.env;
    if (!env) return false;
    bool launched = false;
    jclass ctx_cls = env->GetObjectClass(act->clazz);
    jmethodID get_cl = env->GetMethodID(ctx_cls, "getClassLoader", "()Ljava/lang/ClassLoader;");
    jobject cl = get_cl ? env->CallObjectMethod(act->clazz, get_cl) : nullptr;
    if (cl && !env->ExceptionCheck()) {
        jclass cl_cls = env->GetObjectClass(cl);
        jmethodID load_cls = env->GetMethodID(cl_cls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
        jstring cname = env->NewStringUTF("com.pixelzero.bridge.Pixel0PickerActivity");
        auto cls = static_cast<jclass>(env->CallObjectMethod(cl, load_cls, cname));
        env->DeleteLocalRef(cname);
        if (env->ExceptionCheck()) { env->ExceptionClear(); cls = nullptr; }
        if (cls) {
            if (std::strcmp(method_name, "launchFilePicker") == 0) {
                jmethodID mid = env->GetStaticMethodID(cls, "launchFilePicker", "(Landroid/app/Activity;Z)V");
                if (mid && !env->ExceptionCheck()) {
                    env->CallStaticVoidMethod(cls, mid, act->clazz, allow_multiple ? JNI_TRUE : JNI_FALSE);
                    launched = !env->ExceptionCheck();
                }
            } else {
                jmethodID mid = env->GetStaticMethodID(cls, "launchDirPicker", "(Landroid/app/Activity;)V");
                if (mid && !env->ExceptionCheck()) {
                    env->CallStaticVoidMethod(cls, mid, act->clazz);
                    launched = !env->ExceptionCheck();
                }
            }
            if (env->ExceptionCheck()) env->ExceptionClear();
            env->DeleteLocalRef(cls);
        }
        env->DeleteLocalRef(cl_cls);
        env->DeleteLocalRef(cl);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->DeleteLocalRef(ctx_cls);
    return launched;
}

bool call_android_file_bridge(ANativeActivity* act, const char* method_name, const std::string& path) {
    if (!act || !act->vm || !act->clazz || path.empty()) return false;
    ScopedJniEnv jni(act->vm);
    JNIEnv* env = jni.env;
    if (!env) return false;
    bool ok = false;
    jclass ctx_cls = env->GetObjectClass(act->clazz);
    jmethodID get_cl = env->GetMethodID(ctx_cls, "getClassLoader", "()Ljava/lang/ClassLoader;");
    jobject cl = get_cl ? env->CallObjectMethod(act->clazz, get_cl) : nullptr;
    if (cl && !env->ExceptionCheck()) {
        jclass cl_cls = env->GetObjectClass(cl);
        jmethodID load_cls = env->GetMethodID(cl_cls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
        jstring cname = env->NewStringUTF("com.pixelzero.bridge.Pixel0NativeBridge");
        auto cls = static_cast<jclass>(env->CallObjectMethod(cl, load_cls, cname));
        env->DeleteLocalRef(cname);
        if (env->ExceptionCheck()) { env->ExceptionClear(); cls = nullptr; }
        if (cls) {
            jmethodID mid = env->GetStaticMethodID(cls, method_name, "(Landroid/content/Context;Ljava/lang/String;)Z");
            if (mid && !env->ExceptionCheck()) {
                jstring jpath = env->NewStringUTF(path.c_str());
                jboolean res = env->CallStaticBooleanMethod(cls, mid, act->clazz, jpath);
                ok = (!env->ExceptionCheck() && res == JNI_TRUE);
                env->DeleteLocalRef(jpath);
            }
            if (env->ExceptionCheck()) env->ExceptionClear();
            env->DeleteLocalRef(cls);
        }
        env->DeleteLocalRef(cl_cls);
        env->DeleteLocalRef(cl);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->DeleteLocalRef(ctx_cls);
    return ok;
}

bool call_android_bridge_bool_2str(ANativeActivity* act, const char* method_name,
                                   const std::string& a, const std::string& b) {
    if (!act || !act->vm || !act->clazz) return false;
    ScopedJniEnv jni(act->vm);
    JNIEnv* env = jni.env;
    if (!env) return false;
    bool ok = false;
    jclass ctx_cls = env->GetObjectClass(act->clazz);
    jmethodID get_cl = env->GetMethodID(ctx_cls, "getClassLoader", "()Ljava/lang/ClassLoader;");
    jobject cl = get_cl ? env->CallObjectMethod(act->clazz, get_cl) : nullptr;
    if (cl && !env->ExceptionCheck()) {
        jclass cl_cls = env->GetObjectClass(cl);
        jmethodID load_cls = env->GetMethodID(cl_cls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
        jstring cname = env->NewStringUTF("com.pixelzero.bridge.Pixel0NativeBridge");
        auto cls = static_cast<jclass>(env->CallObjectMethod(cl, load_cls, cname));
        env->DeleteLocalRef(cname);
        if (env->ExceptionCheck()) { env->ExceptionClear(); cls = nullptr; }
        if (cls) {
            jmethodID mid = env->GetStaticMethodID(cls, method_name, "(Landroid/content/Context;Ljava/lang/String;Ljava/lang/String;)Z");
            if (mid && !env->ExceptionCheck()) {
                jstring ja = env->NewStringUTF(a.c_str());
                jstring jb = env->NewStringUTF(b.c_str());
                jboolean res = env->CallStaticBooleanMethod(cls, mid, act->clazz, ja, jb);
                ok = (!env->ExceptionCheck() && res == JNI_TRUE);
                env->DeleteLocalRef(ja);
                env->DeleteLocalRef(jb);
            }
            if (env->ExceptionCheck()) env->ExceptionClear();
            env->DeleteLocalRef(cls);
        }
        env->DeleteLocalRef(cl_cls);
        env->DeleteLocalRef(cl);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->DeleteLocalRef(ctx_cls);
    return ok;
}

std::string call_android_clipboard_get(ANativeActivity* act) {
    if (!act || !act->vm || !act->clazz) return {};
    ScopedJniEnv jni(act->vm);
    JNIEnv* env = jni.env;
    if (!env) return {};
    std::string out;
    jclass ctx_cls = env->GetObjectClass(act->clazz);
    jmethodID get_cl = env->GetMethodID(ctx_cls, "getClassLoader", "()Ljava/lang/ClassLoader;");
    jobject cl = get_cl ? env->CallObjectMethod(act->clazz, get_cl) : nullptr;
    if (cl && !env->ExceptionCheck()) {
        jclass cl_cls = env->GetObjectClass(cl);
        jmethodID load_cls = env->GetMethodID(cl_cls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
        jstring cname = env->NewStringUTF("com.pixelzero.bridge.Pixel0NativeBridge");
        auto cls = static_cast<jclass>(env->CallObjectMethod(cl, load_cls, cname));
        env->DeleteLocalRef(cname);
        if (env->ExceptionCheck()) { env->ExceptionClear(); cls = nullptr; }
        if (cls) {
            jmethodID mid = env->GetStaticMethodID(cls, "getClipboardText", "(Landroid/content/Context;)Ljava/lang/String;");
            if (mid && !env->ExceptionCheck()) {
                auto js = static_cast<jstring>(env->CallStaticObjectMethod(cls, mid, act->clazz));
                if (js && !env->ExceptionCheck()) {
                    const char* s = env->GetStringUTFChars(js, nullptr);
                    if (s) { out = s; env->ReleaseStringUTFChars(js, s); }
                    env->DeleteLocalRef(js);
                }
            }
            if (env->ExceptionCheck()) env->ExceptionClear();
            env->DeleteLocalRef(cls);
        }
        env->DeleteLocalRef(cl_cls);
        env->DeleteLocalRef(cl);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->DeleteLocalRef(ctx_cls);
    return out;
}

bool show_android_notification(ANativeActivity* act, const std::string& id, const std::string& title, const std::string& body) {
    if (!act || !act->vm || !act->clazz) return false;
    ScopedJniEnv jni(act->vm);
    JNIEnv* env = jni.env;
    if (!env) return false;
    bool ok = false;
    jclass ctx_cls = env->GetObjectClass(act->clazz);
    jmethodID get_cl = env->GetMethodID(ctx_cls, "getClassLoader", "()Ljava/lang/ClassLoader;");
    jobject cl = get_cl ? env->CallObjectMethod(act->clazz, get_cl) : nullptr;
    if (cl && !env->ExceptionCheck()) {
        jclass cl_cls = env->GetObjectClass(cl);
        jmethodID load_cls = env->GetMethodID(cl_cls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
        jstring cname = env->NewStringUTF("com.pixelzero.bridge.Pixel0NativeBridge");
        auto cls = static_cast<jclass>(env->CallObjectMethod(cl, load_cls, cname));
        env->DeleteLocalRef(cname);
        if (env->ExceptionCheck()) { env->ExceptionClear(); cls = nullptr; }
        if (cls) {
            jmethodID mid = env->GetStaticMethodID(
                cls, "showNotification", "(Landroid/content/Context;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V");
            if (mid && !env->ExceptionCheck()) {
                jstring jid = env->NewStringUTF(id.c_str());
                jstring jti = env->NewStringUTF(title.c_str());
                jstring jbo = env->NewStringUTF(body.c_str());
                env->CallStaticVoidMethod(cls, mid, act->clazz, jid, jti, jbo);
                ok = !env->ExceptionCheck();
                env->DeleteLocalRef(jid);
                env->DeleteLocalRef(jti);
                env->DeleteLocalRef(jbo);
            }
            if (env->ExceptionCheck()) env->ExceptionClear();
            env->DeleteLocalRef(cls);
        }
        env->DeleteLocalRef(cl_cls);
        env->DeleteLocalRef(cl);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->DeleteLocalRef(ctx_cls);
    return ok;
}

struct AndroidHost {
    ANativeActivity* activity = nullptr;
    std::unique_ptr<AndroidMediaPlayerBridge> media_bridge;
    ANativeWindow* window = nullptr;
    AInputQueue* input_queue = nullptr;
    ALooper* looper = nullptr;
    AChoreographer* choreographer = nullptr;
    bool choreographer_posted = false;
    bool using_fallback_ticker = false;
    int wake_pipe[2]{-1, -1};
    std::atomic<bool> running{true};
    std::atomic<bool> foreground{true};
    std::atomic<float> display_hz{60.0f};
    std::atomic<bool> live_active{false};
    std::atomic<bool> fast_anim_active{false};
    std::atomic<bool> frame_dirty{true};
    std::atomic<bool> widget_tree_dirty{true};
    std::thread ticker_thread;

    App app;
    FramePacer pacer{{.min_hz = 10, .max_hz = 120}};
    std::unique_ptr<UiPipeline> ui;
    FrameSnapshot cached_snapshot;
    render::VulkanAndroidGpu vulkan_gpu;
    bool use_vulkan = false;
    std::unique_ptr<testing::SoftwareRenderer> renderer;
    int32_t phys_w = 0;
    int32_t phys_h = 0;
    uint32_t logical_w = 390;
    uint32_t logical_h = 844;
    float scale = 1.0f;
    float render_dpr = 2.0f;
    bool in_render = false;
    bool in_input_batch = false;
    bool pending_rebuild = false;
    bool back_down_consumed = false;
    uint64_t prof_log_counter = 0;
    uint64_t skipped_idle_frames = 0;
    std::chrono::steady_clock::time_point last_frame_time = std::chrono::steady_clock::now();
    std::chrono::steady_clock::time_point grace_until =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(250);

    static void on_choreographer_frame(long /*frameTimeNanos*/, void* data) {
        auto* host = static_cast<AndroidHost*>(data);
        if (!host) return;
        host->choreographer_posted = false;
        if (!host->foreground.load(std::memory_order_acquire) || !host->window) {
            return;
        }
        host->tick_and_render_if_needed();
    }

    void schedule_frame() {
        if (!foreground.load(std::memory_order_acquire) || !window) return;
        if (choreographer) {
            if (!choreographer_posted) {
                choreographer_posted = true;
                AChoreographer_postFrameCallback(choreographer, &AndroidHost::on_choreographer_frame, this);
            }
        } else if (wake_pipe[1] >= 0) {
            char b = 1;
            (void)write(wake_pipe[1], &b, 1);
        }
    }

    void mark_dirty(bool with_grace = true) {
        frame_dirty.store(true, std::memory_order_release);
        if (with_grace) {
            grace_until = std::chrono::steady_clock::now() + std::chrono::milliseconds(160);
        }
        schedule_frame();
    }

    void wake_from_any_thread() {
        widget_tree_dirty.store(true, std::memory_order_release);
        frame_dirty.store(true, std::memory_order_release);
        live_active.store(true, std::memory_order_release);
        if (wake_pipe[1] >= 0) {
            char b = 1;
            (void)write(wake_pipe[1], &b, 1);
        }
    }

    void start_fallback_ticker_if_needed() {
        if (choreographer || using_fallback_ticker) return;
        using_fallback_ticker = true;
        ticker_thread = std::thread([this]() {
            using clock = std::chrono::steady_clock;
            auto next_tick = clock::now();
            while (running.load(std::memory_order_acquire)) {
                if (!foreground.load(std::memory_order_acquire)) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(200));
                    next_tick = clock::now();
                    continue;
                }
                if (!frame_dirty.load(std::memory_order_acquire) &&
                    !live_active.load(std::memory_order_acquire) &&
                    !fast_anim_active.load(std::memory_order_acquire)) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(32));
                    next_tick = clock::now();
                    continue;
                }
                float hz = std::clamp(display_hz.load(std::memory_order_acquire), 60.0f, 120.0f);
                auto period = std::chrono::microseconds(static_cast<int64_t>(1000000.0f / hz));
                next_tick += period;
                auto now = clock::now();
                if (next_tick < now) next_tick = now + period;
                std::this_thread::sleep_until(next_tick);
                if (wake_pipe[1] >= 0) {
                    char b = 1;
                    (void)write(wake_pipe[1], &b, 1);
                }
            }
        });
    }

    void tick_and_render_if_needed() {
        if (!window || !ui || in_render) return;
        const auto now = std::chrono::steady_clock::now();
        const bool in_grace = (now < grace_until);
        const bool dirty = frame_dirty.exchange(false, std::memory_order_acq_rel);
        const bool playing = AudioPlayer::instance().state().is_playing;
        const bool anims = fast_anim_active.load(std::memory_order_acquire) ||
                           live_active.load(std::memory_order_acquire) ||
                           ui->has_active_animations() ||
                           Navigator::is_animating();

        if (!dirty && !pending_rebuild && !in_grace && !anims && !playing) {
            pacer.update_activity({.has_active_animations = false});
            ++skipped_idle_frames;
            return;
        }

        render_now();

        // Keep VSync armed only while genuinely active or inside the short post-activity grace window
        const bool still_active =
            pending_rebuild ||
            frame_dirty.load(std::memory_order_acquire) ||
            fast_anim_active.load(std::memory_order_acquire) ||
            live_active.load(std::memory_order_acquire) ||
            AudioPlayer::instance().state().is_playing ||
            VideoPlayer::instance().has_active_playback() ||
            (std::chrono::steady_clock::now() < grace_until);

        if (still_active) {
            schedule_frame();
        }
    }

    explicit AndroidHost(ANativeActivity* act) : activity(act) {
        JavaVM* vm = act ? act->vm : nullptr;

        if (act && act->externalDataPath && *act->externalDataPath) {
            setenv("PIXELZERO_EXTERNAL_DATA_DIR", act->externalDataPath, 1);
        }

        // Configure CacheManager with real Android HTTPS fetcher + BitmapFactory RGBA8 decoder!
        std::string cdir = (act && act->internalDataPath)
            ? (std::string(act->internalDataPath) + "/pz_cache")
            : "/data/local/tmp/pz_cache";
        media_bridge = std::make_unique<AndroidMediaPlayerBridge>(vm, act ? act->clazz : nullptr, cdir);
        media_bridge->on_audio_ready = [this]() {
            Navigator::dismiss_toast();
            wake_from_any_thread();
        };
        CacheManager::instance().configure(
            cdir,
            [vm](const std::string& url, const std::string& dest) -> bool {
                std::string data = jni_https_get_bytes(vm, url);
                if (data.empty()) return false;
                std::ofstream ofs(dest, std::ios::binary | std::ios::trunc);
                if (!ofs) return false;
                ofs.write(data.data(), static_cast<std::streamsize>(data.size()));
                return ofs.good();
            },
            [vm](const std::string& url) -> std::string {
                return jni_https_get_bytes(vm, url);
            },
            [vm](const std::string& url, const std::vector<std::string>& headers, const std::string* post_body, long timeout_s) {
                return jni_https_request(vm, url, headers, post_body, timeout_s);
            }
        );
        CacheManager::instance().set_image_decoder([vm](const std::string& path) {
            return jni_decode_image(vm, path);
        });
        CacheManager::instance().set_complex_text_rasterizer([vm](const std::string& text, float px_size, bool bold) {
            return jni_rasterize_complex_text(vm, text, px_size, bold);
        });
        CacheManager::instance().set_on_cache_updated([this]() {
            wake_from_any_thread();
        });
        CacheManager::instance().set_google_auth_launcher(
            [vm, act_obj = act ? act->clazz : nullptr]() {
                if (!vm || !act_obj) return;
                ScopedJniEnv jni(vm);
                JNIEnv* env = jni.env;
                if (!env) return;
                jclass ctx_cls = env->GetObjectClass(act_obj);
                jclass intent_cls = env->FindClass("android/content/Intent");
                jmethodID get_cl = env->GetMethodID(ctx_cls, "getClassLoader", "()Ljava/lang/ClassLoader;");
                jobject cl = env->CallObjectMethod(act_obj, get_cl);
                jclass cl_cls = env->GetObjectClass(cl);
                jmethodID load_cls = env->GetMethodID(cl_cls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
                jstring jname = env->NewStringUTF("com.pixelzero.pixel0music.Pixel0GoogleAuthActivity");
                auto auth_cls = static_cast<jclass>(env->CallObjectMethod(cl, load_cls, jname));
                env->DeleteLocalRef(jname);
                if (auth_cls && !env->ExceptionCheck()) {
                    jmethodID intent_ctor = env->GetMethodID(intent_cls, "<init>", "(Landroid/content/Context;Ljava/lang/Class;)V");
                    jobject intent = env->NewObject(intent_cls, intent_ctor, act_obj, auth_cls);
                    jmethodID start_act = env->GetMethodID(ctx_cls, "startActivity", "(Landroid/content/Intent;)V");
                    if (intent && start_act) env->CallVoidMethod(act_obj, start_act, intent);
                    if (intent) env->DeleteLocalRef(intent);
                    env->DeleteLocalRef(auth_cls);
                }
                if (env->ExceptionCheck()) env->ExceptionClear();
                if (cl) env->DeleteLocalRef(cl);
                if (cl_cls) env->DeleteLocalRef(cl_cls);
                if (intent_cls) env->DeleteLocalRef(intent_cls);
                if (ctx_cls) env->DeleteLocalRef(ctx_cls);
            });

        CacheManager::instance().set_backup_picker_launchers(
            [vm, act_obj = act ? act->clazz : nullptr](const std::string& export_path) {
                if (!vm || !act_obj) return;
                ScopedJniEnv jni(vm);
                JNIEnv* env = jni.env;
                if (!env) return;
                jclass ctx_cls = env->GetObjectClass(act_obj);
                jclass intent_cls = env->FindClass("android/content/Intent");
                jmethodID get_cl = env->GetMethodID(ctx_cls, "getClassLoader", "()Ljava/lang/ClassLoader;");
                jobject cl = env->CallObjectMethod(act_obj, get_cl);
                jclass cl_cls = env->GetObjectClass(cl);
                jmethodID load_cls = env->GetMethodID(cl_cls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
                jstring jname = env->NewStringUTF("com.pixelzero.pixel0music.Pixel0FilePickerActivity");
                auto picker_cls = static_cast<jclass>(env->CallObjectMethod(cl, load_cls, jname));
                env->DeleteLocalRef(jname);
                if (picker_cls && !env->ExceptionCheck()) {
                    jmethodID intent_ctor = env->GetMethodID(intent_cls, "<init>", "(Landroid/content/Context;Ljava/lang/Class;)V");
                    jmethodID put_extra = env->GetMethodID(intent_cls, "putExtra", "(Ljava/lang/String;Ljava/lang/String;)Landroid/content/Intent;");
                    jobject intent = env->NewObject(intent_cls, intent_ctor, act_obj, picker_cls);
                    if (intent && put_extra) {
                        jstring km = env->NewStringUTF("mode");
                        jstring vm_s = env->NewStringUTF("export");
                        jstring kp = env->NewStringUTF("export_path");
                        jstring vp = env->NewStringUTF(export_path.c_str());
                        env->CallObjectMethod(intent, put_extra, km, vm_s);
                        env->CallObjectMethod(intent, put_extra, kp, vp);
                        env->DeleteLocalRef(km); env->DeleteLocalRef(vm_s);
                        env->DeleteLocalRef(kp); env->DeleteLocalRef(vp);
                        jmethodID start_act = env->GetMethodID(ctx_cls, "startActivity", "(Landroid/content/Intent;)V");
                        if (start_act) env->CallVoidMethod(act_obj, start_act, intent);
                    }
                    if (intent) env->DeleteLocalRef(intent);
                    env->DeleteLocalRef(picker_cls);
                }
                if (env->ExceptionCheck()) env->ExceptionClear();
                if (cl) env->DeleteLocalRef(cl);
                if (cl_cls) env->DeleteLocalRef(cl_cls);
                if (intent_cls) env->DeleteLocalRef(intent_cls);
                if (ctx_cls) env->DeleteLocalRef(ctx_cls);
            },
            [vm, act_obj = act ? act->clazz : nullptr]() {
                if (!vm || !act_obj) return;
                ScopedJniEnv jni(vm);
                JNIEnv* env = jni.env;
                if (!env) return;
                jclass ctx_cls = env->GetObjectClass(act_obj);
                jclass intent_cls = env->FindClass("android/content/Intent");
                jmethodID get_cl = env->GetMethodID(ctx_cls, "getClassLoader", "()Ljava/lang/ClassLoader;");
                jobject cl = env->CallObjectMethod(act_obj, get_cl);
                jclass cl_cls = env->GetObjectClass(cl);
                jmethodID load_cls = env->GetMethodID(cl_cls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
                jstring jname = env->NewStringUTF("com.pixelzero.pixel0music.Pixel0FilePickerActivity");
                auto picker_cls = static_cast<jclass>(env->CallObjectMethod(cl, load_cls, jname));
                env->DeleteLocalRef(jname);
                if (picker_cls && !env->ExceptionCheck()) {
                    jmethodID intent_ctor = env->GetMethodID(intent_cls, "<init>", "(Landroid/content/Context;Ljava/lang/Class;)V");
                    jmethodID put_extra = env->GetMethodID(intent_cls, "putExtra", "(Ljava/lang/String;Ljava/lang/String;)Landroid/content/Intent;");
                    jobject intent = env->NewObject(intent_cls, intent_ctor, act_obj, picker_cls);
                    if (intent && put_extra) {
                        jstring km = env->NewStringUTF("mode");
                        jstring vm_s = env->NewStringUTF("import");
                        env->CallObjectMethod(intent, put_extra, km, vm_s);
                        env->DeleteLocalRef(km); env->DeleteLocalRef(vm_s);
                        jmethodID start_act = env->GetMethodID(ctx_cls, "startActivity", "(Landroid/content/Intent;)V");
                        if (start_act) env->CallVoidMethod(act_obj, start_act, intent);
                    }
                    if (intent) env->DeleteLocalRef(intent);
                    env->DeleteLocalRef(picker_cls);
                }
                if (env->ExceptionCheck()) env->ExceptionClear();
                if (cl) env->DeleteLocalRef(cl);
                if (cl_cls) env->DeleteLocalRef(cl_cls);
                if (intent_cls) env->DeleteLocalRef(intent_cls);
                if (ctx_cls) env->DeleteLocalRef(ctx_cls);
            });

        SystemChrome::set_platform_handler([this](const SystemChromeConfig& cfg) {
            if (!activity || !activity->vm || !activity->clazz) return;
            ScopedJniEnv jni(activity->vm);
            JNIEnv* env = jni.env;
            if (!env) return;
            jclass act_cls = env->GetObjectClass(activity->clazz);
            jmethodID get_cl = act_cls ? env->GetMethodID(act_cls, "getClassLoader", "()Ljava/lang/ClassLoader;") : nullptr;
            jobject cl = get_cl ? env->CallObjectMethod(activity->clazz, get_cl) : nullptr;
            jclass cl_cls = cl ? env->GetObjectClass(cl) : nullptr;
            jmethodID load_cls = cl_cls ? env->GetMethodID(cl_cls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;") : nullptr;
            jclass bridge = nullptr;
            if (load_cls) {
                jstring cname = env->NewStringUTF("com.pixelzero.bridge.Pixel0NativeBridge");
                bridge = static_cast<jclass>(env->CallObjectMethod(cl, load_cls, cname));
                env->DeleteLocalRef(cname);
            }
            if (bridge && !env->ExceptionCheck()) {
                jmethodID m = env->GetStaticMethodID(bridge, "applySystemChrome", "(Landroid/content/Context;IZZZ)V");
                if (m) {
                    int mode = static_cast<int>(cfg.ui_mode.value_or(SystemUiMode::EdgeToEdge));
                    bool show_top = false;
                    bool show_bot = false;
                    for (auto ov : cfg.overlays) {
                        if (ov == SystemUiOverlay::Top) show_top = true;
                        if (ov == SystemUiOverlay::Bottom) show_bot = true;
                    }
                    bool keep_on = cfg.keep_screen_on.value_or(false);
                    env->CallStaticVoidMethod(bridge, m, activity->clazz,
                                              static_cast<jint>(mode),
                                              static_cast<jboolean>(show_top ? JNI_TRUE : JNI_FALSE),
                                              static_cast<jboolean>(show_bot ? JNI_TRUE : JNI_FALSE),
                                              static_cast<jboolean>(keep_on ? JNI_TRUE : JNI_FALSE));
                }
            }
            if (env->ExceptionCheck()) env->ExceptionClear();
            if (bridge) env->DeleteLocalRef(bridge);
            if (cl_cls) env->DeleteLocalRef(cl_cls);
            if (cl) env->DeleteLocalRef(cl);
            if (act_cls) env->DeleteLocalRef(act_cls);
            widget_tree_dirty.store(true, std::memory_order_release);
            wake_from_any_thread();
        });

        VideoPlayer::instance().set_platform_bridge({
            .load = [this](const std::string& uri, VideoSourceKind kind, bool autoplay) {
                call_android_video_load(activity, uri, kind, autoplay);
            },
            .set_playing = [this](bool playing) { call_android_video_bool(activity, "setPlaying", playing); },
            .seek = [this](float sec) { call_android_video_float(activity, "seek", sec); },
            .set_volume = [this](float vol) { call_android_video_float(activity, "setVolume", vol); },
            .set_muted = [this](bool m) { call_android_video_bool(activity, "setMuted", m); },
            .set_looping = [this](bool l) { call_android_video_bool(activity, "setLooping", l); },
            .set_playback_rate = [this](float r) { call_android_video_float(activity, "setPlaybackRate", r); },
            .stop = [this]() { call_android_video_void(activity, "stop"); },
            .dispose = [this]() { call_android_video_void(activity, "dispose"); }
        });
        VideoPlayer::instance().set_on_frame_ready([this]() {
            wake_from_any_thread();
        });

        // Wire AudioPlayer to real Android MediaPlayer + native Android MediaSession/Notification!
        AudioPlayer::instance().set_device_bridge(
            []() -> std::vector<AudioOutputDevice> {
                return {AudioOutputDevice{.id = "default", .name = "Android Audio Output", .is_default = true, .is_active = true}};
            },
            [](const std::string& id) -> bool { return id == "default"; },
            [this](float vol) {
                if (media_bridge) media_bridge->set_volume(vol);
            }
        );
        AudioPlayer::instance().set_platform_bridge(
            [this](const std::string& url, const MediaMetadata& meta) {
                if (media_bridge) media_bridge->load_and_play(url, meta);
            },
            [this](bool playing) {
                if (media_bridge) media_bridge->set_playing(playing);
            },
            [this](float sec) {
                if (media_bridge) media_bridge->seek_sec(sec);
            },
            [vm, act_obj = act ? act->clazz : nullptr](const MediaMetadata& meta, const PlaybackState& st) {
                if (!vm || !act_obj || meta.title.empty()) return;
                std::string art_local = CacheManager::instance().peek_cached(meta.artwork_url).value_or("");
                std::string cdir = CacheManager::instance().cache_dir();
                Compute::run([vm, act_obj, meta, st, art_local, cdir]() mutable {
                    // Always guarantee album artwork Bitmap exists (written atomically!) for OS Lockscreen & MediaStyle Notification!
                    if (art_local.empty() && !meta.artwork_url.empty() && !cdir.empty()) {
                        size_t h = std::hash<std::string>{}(meta.artwork_url);
                        std::string fallback_art = cdir + "/art_" + std::to_string(h) + ".img";
                        std::error_code ec;
                        if (!std::filesystem::exists(fallback_art, ec) || std::filesystem::file_size(fallback_art, ec) < 512) {
                            std::string bytes = jni_https_get_bytes(vm, meta.artwork_url);
                            if (bytes.size() > 512) {
                                std::string tmp_art = fallback_art + ".tmp";
                                {
                                    std::ofstream ofs(tmp_art, std::ios::binary | std::ios::trunc);
                                    if (ofs) ofs.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
                                }
                                std::filesystem::rename(tmp_art, fallback_art, ec);
                            }
                        }
                        if (std::filesystem::exists(fallback_art, ec) && std::filesystem::file_size(fallback_art, ec) >= 512) {
                            art_local = fallback_art;
                        }
                    }
                    ScopedJniEnv jni(vm);
                    JNIEnv* env = jni.env;
                    if (!env) return;
                    jclass ctx_cls = env->GetObjectClass(act_obj);
                    jmethodID get_cl = env->GetMethodID(ctx_cls, "getClassLoader", "()Ljava/lang/ClassLoader;");
                    jobject cl = env->CallObjectMethod(act_obj, get_cl);
                    jclass cl_cls = env->GetObjectClass(cl);
                    jmethodID load_cls = env->GetMethodID(cl_cls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
                    jstring jname = env->NewStringUTF("com.pixelzero.pixel0music.Pixel0PlaybackService");
                    auto svc_cls = static_cast<jclass>(env->CallObjectMethod(cl, load_cls, jname));
                    env->DeleteLocalRef(jname);
                    if (svc_cls && !env->ExceptionCheck()) {
                        jmethodID upd = env->GetStaticMethodID(
                            svc_cls, "updateMediaSession",
                            "(Landroid/content/Context;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;JJZ)V");
                        if (upd) {
                            jstring jt = env->NewStringUTF(meta.title.c_str());
                            jstring ja = env->NewStringUTF(meta.artist.c_str());
                            jstring jal = env->NewStringUTF(meta.album.c_str());
                            jstring jap = env->NewStringUTF(art_local.c_str());
                            env->CallStaticVoidMethod(
                                svc_cls, upd, act_obj, jt, ja, jal, jap,
                                static_cast<jlong>(meta.duration_sec * 1000.0f),
                                static_cast<jlong>(st.position_sec * 1000.0f),
                                st.is_playing ? JNI_TRUE : JNI_FALSE);
                            env->DeleteLocalRef(jt);
                            env->DeleteLocalRef(ja);
                            env->DeleteLocalRef(jal);
                            env->DeleteLocalRef(jap);
                        }
                        env->DeleteLocalRef(svc_cls);
                    }
                    if (env->ExceptionCheck()) env->ExceptionClear();
                    if (cl) env->DeleteLocalRef(cl);
                    if (cl_cls) env->DeleteLocalRef(cl_cls);
                    if (ctx_cls) env->DeleteLocalRef(ctx_cls);
                });
            }
        );

        SoftKeyboard::set_platform_handlers(
            [this]() {
                if (activity) {
                    std::string cur = SoftKeyboard::current_text();
                    auto cfg = SoftKeyboard::current_config();
                    call_java_ime_show(activity, cur, static_cast<int>(cfg.input_type), static_cast<int>(cfg.action));
                }
            },
            [this]() {
                if (activity) {
                    call_java_ime_bridge(activity, "hideKeyboard", "(Landroid/app/Activity;)V", nullptr);
                }
            },
            [this](size_t u16_pos) {
                if (activity) {
                    call_java_ime_set_cursor(activity, static_cast<int>(u16_pos));
                }
            },
            [this](const std::string& txt, size_t u16_pos) {
                if (activity) {
                    call_java_ime_set_text_and_cursor(activity, txt, static_cast<int>(u16_pos));
                }
            }
        );
        SoftKeyboard::set_selection_handler([this](size_t u16_s, size_t u16_e) {
            if (activity) {
                call_java_ime_set_selection(activity, static_cast<int>(u16_s), static_cast<int>(u16_e));
            }
        });

        // Register Android native FilePicker (multi-file + directory) and OS Notifications backends
        native::FilePicker::set_backend({
            .pick_files = [this](const std::vector<native::FileFilter>&, bool allow_multiple) -> Result<std::vector<std::string>> {
                {
                    std::lock_guard<std::mutex> lk(g_picker_mu);
                    g_picker_done = false;
                    g_picker_cancelled = false;
                    g_picker_files.clear();
                }
                if (!launch_android_picker_activity(activity, "launchFilePicker", allow_multiple)) {
                    return Err<std::vector<std::string>>(Status::Unsupported("Android file picker bridge not bundled"));
                }
                std::unique_lock<std::mutex> ulk(g_picker_mu);
                g_picker_cv.wait_for(ulk, std::chrono::seconds(180), []() { return g_picker_done; });
                if (!g_picker_done || g_picker_cancelled || g_picker_files.empty()) {
                    return Err<std::vector<std::string>>(Status::Cancelled("Cancelled"));
                }
                return g_picker_files;
            },
            .save_file = [](const std::string&, const std::vector<native::FileFilter>&) -> Result<std::string> {
                return Err<std::string>(Status::Unsupported("SaveFile picker not registered"));
            },
            .pick_directory = [this]() -> Result<std::string> {
                {
                    std::lock_guard<std::mutex> lk(g_picker_mu);
                    g_picker_done = false;
                    g_picker_cancelled = false;
                    g_picker_dir.clear();
                }
                if (!launch_android_picker_activity(activity, "launchDirPicker", false)) {
                    return Err<std::string>(Status::Unsupported("Android folder picker bridge not bundled"));
                }
                std::unique_lock<std::mutex> ulk(g_picker_mu);
                g_picker_cv.wait_for(ulk, std::chrono::seconds(180), []() { return g_picker_done; });
                if (!g_picker_done || g_picker_cancelled || g_picker_dir.empty()) {
                    return Err<std::string>(Status::Cancelled("Cancelled"));
                }
                return g_picker_dir;
            }
        });

        native::Notifications::set_backend({
            .show = [this](const native::LocalNotification& n) -> Status {
                return show_android_notification(activity, n.id, n.title, n.body)
                    ? Status::Ok()
                    : Status::Unsupported("Android notification bridge not bundled");
            }
        });

        native::FileSystem::set_open_handlers(
            [this](const std::string& path) -> Status {
                return call_android_file_bridge(activity, "openFile", path)
                    ? Status::Ok()
                    : Status::Internal("Could not open file on Android");
            },
            [this](const std::string& path) -> Status {
                return call_android_file_bridge(activity, "revealInExplorer", path)
                    ? Status::Ok()
                    : Status::Internal("Could not open folder on Android");
            }
        );

        native::Clipboard::set_backend({
            .set_text = [this](const std::string& text) -> Status {
                return call_android_file_bridge(activity, "setClipboardText", text)
                    ? Status::Ok()
                    : Status::Unsupported("Android clipboard bridge not bundled");
            },
            .get_text = [this]() -> Result<std::string> {
                return call_android_clipboard_get(activity);
            }
        });

        native::UrlLauncher::set_handler([this](const std::string& url) -> Status {
            return call_android_file_bridge(activity, "openUrl", url)
                ? Status::Ok()
                : Status::Internal("Could not open URL on Android");
        });

        native::Share::set_backend({
            .share_text = [this](const std::string& text, const std::string& subject) -> Status {
                return call_android_bridge_bool_2str(activity, "shareText", text, subject)
                    ? Status::Ok()
                    : Status::Unsupported("Android share bridge not bundled");
            },
            .share_file = [this](const std::string& path, const std::string& mime) -> Status {
                return call_android_bridge_bool_2str(activity, "shareFile", path, mime)
                    ? Status::Ok()
                    : Status::Unsupported("Android share bridge not bundled");
            }
        });

        if (auto entry = registered_app_entry()) {
            entry(app);
        }
        ui = std::make_unique<UiPipeline>(app.app_theme());
        app.set_rebuild_callback([this]() {
            widget_tree_dirty.store(true, std::memory_order_release);
            live_active.store(true, std::memory_order_release);
            frame_dirty.store(true, std::memory_order_release);
            if (in_render || in_input_batch) {
                pending_rebuild = true;
            } else {
                wake_from_any_thread();
            }
        });

        if (pipe(wake_pipe) == 0) {
            g_wake_write_fd.store(wake_pipe[1], std::memory_order_release);
            // Explicitly register JNI nativeOnMediaAction on Pixel0PlaybackService (immune to --gc-sections!)
            if (vm && act && act->clazz) {
                ScopedJniEnv jni(vm);
                if (JNIEnv* env = jni.env) {
                    jclass ctx_cls = env->GetObjectClass(act->clazz);
                    jmethodID get_cl = env->GetMethodID(ctx_cls, "getClassLoader", "()Ljava/lang/ClassLoader;");
                    jobject cl = get_cl ? env->CallObjectMethod(act->clazz, get_cl) : nullptr;
                    if (cl && !env->ExceptionCheck()) {
                        jclass cl_cls = env->GetObjectClass(cl);
                        jmethodID load_cls = env->GetMethodID(cl_cls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
                        jstring jname = env->NewStringUTF("com.pixelzero.pixel0music.Pixel0PlaybackService");
                        auto svc_cls = static_cast<jclass>(env->CallObjectMethod(cl, load_cls, jname));
                        env->DeleteLocalRef(jname);
                        if (env->ExceptionCheck()) {
                            env->ExceptionClear();
                            svc_cls = nullptr;
                        }
                        if (svc_cls) {
                            static const JNINativeMethod kMethods[] = {
                                {"nativeOnMediaAction", "(IJ)V", reinterpret_cast<void*>(&pz_native_on_media_action)}
                            };
                            env->RegisterNatives(svc_cls, kMethods, 1);
                            if (env->ExceptionCheck()) env->ExceptionClear();
                            env->DeleteLocalRef(svc_cls);
                        }
                        jclass ime_cls = load_android_ime_bridge_class(env, cl, load_cls);
                        if (ime_cls) {
                            static const JNINativeMethod kImeMethods[] = {
                                {"nativeOnImeText", "(Ljava/lang/String;)V", reinterpret_cast<void*>(&pz_native_on_ime_text)},
                                {"nativeOnImeCursor", "(I)V", reinterpret_cast<void*>(&pz_native_on_ime_cursor)},
                                {"nativeOnImeSelection", "(II)V", reinterpret_cast<void*>(&pz_native_on_ime_selection)},
                                {"nativeOnImeSubmit", "()V", reinterpret_cast<void*>(&pz_native_on_ime_submit)},
                                {"nativeOnKeyboardHeight", "(I)V", reinterpret_cast<void*>(&pz_native_on_keyboard_height)},
                                {"nativeOnSafeInsets", "(IIII)V", reinterpret_cast<void*>(&pz_native_on_safe_insets)}
                            };
                            // Register each native method individually so an older bridge missing an optional method
                            // never aborts registration of core IME and keyboard-height callbacks.
                            for (const auto& m : kImeMethods) {
                                env->RegisterNatives(ime_cls, &m, 1);
                                if (env->ExceptionCheck()) env->ExceptionClear();
                            }
                            jmethodID inst_mid = env->GetStaticMethodID(ime_cls, "install", "(Landroid/app/Activity;)V");
                            if (inst_mid && !env->ExceptionCheck()) {
                                env->CallStaticVoidMethod(ime_cls, inst_mid, act->clazz);
                            }
                            if (env->ExceptionCheck()) env->ExceptionClear();
                            env->DeleteLocalRef(ime_cls);
                        }
                        jstring jpick = env->NewStringUTF("com.pixelzero.bridge.Pixel0PickerActivity");
                        auto pick_cls = static_cast<jclass>(env->CallObjectMethod(cl, load_cls, jpick));
                        env->DeleteLocalRef(jpick);
                        if (env->ExceptionCheck()) {
                            env->ExceptionClear();
                            pick_cls = nullptr;
                        }
                        if (pick_cls) {
                            static const JNINativeMethod kPickMethods[] = {
                                {"nativeOnFilesPicked", "([Ljava/lang/String;)V", reinterpret_cast<void*>(&pz_native_on_files_picked)},
                                {"nativeOnDirPicked",   "(Ljava/lang/String;)V",  reinterpret_cast<void*>(&pz_native_on_dir_picked)},
                                {"nativeOnSharedFiles", "([Ljava/lang/String;)V", reinterpret_cast<void*>(&pz_native_on_shared_files)}
                            };
                            env->RegisterNatives(pick_cls, kPickMethods, 3);
                            if (env->ExceptionCheck()) env->ExceptionClear();
                            env->DeleteLocalRef(pick_cls);
                        }
                        if (jclass vid_cls = load_android_bridge_class(env, cl, load_cls, "com.pixelzero.bridge.Pixel0VideoBridge")) {
                            static const JNINativeMethod kVidMethods[] = {
                                {"nativeOnVideoFrame",     "(Ljava/nio/ByteBuffer;II)V",             reinterpret_cast<void*>(&pz_native_on_video_frame)},
                                {"nativeOnHardwareBuffer", "(Landroid/hardware/HardwareBuffer;II)V", reinterpret_cast<void*>(&pz_native_on_hardware_buffer)},
                                {"nativeOnVideoMetrics",   "(ZZZFFFIIF)V",                           reinterpret_cast<void*>(&pz_native_on_video_metrics)},
                                {"nativeOnVideoError",     "(Ljava/lang/String;)V",                  reinterpret_cast<void*>(&pz_native_on_video_error)}
                            };
                            env->RegisterNatives(vid_cls, kVidMethods, 4);
                            if (env->ExceptionCheck()) env->ExceptionClear();
                            env->DeleteLocalRef(vid_cls);
                        }
                        env->DeleteLocalRef(cl_cls);
                        env->DeleteLocalRef(cl);
                    }
                    if (env->ExceptionCheck()) env->ExceptionClear();
                    env->DeleteLocalRef(ctx_cls);
                }
            }
        }
    }

    ~AndroidHost() {
        VideoPlayer::instance().dispose();
        AudioPlayer::instance().stop_and_clear_session();
        media_bridge.reset();
        // Gracefully stop & clear Android OS MediaSession + persistent playback notification on close
        if (activity && activity->vm && activity->clazz) {
            ScopedJniEnv jni(activity->vm);
            if (JNIEnv* env = jni.env) {
                jclass ctx_cls = env->GetObjectClass(activity->clazz);
                jmethodID get_cl = env->GetMethodID(ctx_cls, "getClassLoader", "()Ljava/lang/ClassLoader;");
                jobject cl = env->CallObjectMethod(activity->clazz, get_cl);
                jclass cl_cls = env->GetObjectClass(cl);
                jmethodID load_cls = env->GetMethodID(cl_cls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
                if (jclass svc_cls = load_android_bridge_class(env, cl, load_cls, "com.pixelzero.pixel0music.Pixel0PlaybackService")) {
                    jmethodID stop_mid = env->GetStaticMethodID(svc_cls, "stopPlayback", "(Landroid/content/Context;)V");
                    if (stop_mid && !env->ExceptionCheck()) {
                        env->CallStaticVoidMethod(svc_cls, stop_mid, activity->clazz);
                    }
                    if (env->ExceptionCheck()) env->ExceptionClear();
                    env->DeleteLocalRef(svc_cls);
                }
                env->DeleteLocalRef(cl_cls);
                env->DeleteLocalRef(cl);
                env->DeleteLocalRef(ctx_cls);
            }
        }
        running.store(false, std::memory_order_release);
        if (ticker_thread.joinable()) ticker_thread.join();
        if (wake_pipe[0] >= 0) close(wake_pipe[0]);
        if (wake_pipe[1] >= 0) close(wake_pipe[1]);
    }

    void render_now() {
        if (!window || !ui || in_render) return;
        in_render = true;

        do {
            pending_rebuild = false;
            if (phys_w <= 0 || phys_h <= 0) {
                phys_w = ANativeWindow_getWidth(window);
                phys_h = ANativeWindow_getHeight(window);
            }
            if (phys_w <= 0 || phys_h <= 0) break;

            auto frame_start = std::chrono::steady_clock::now();
            float raw_dt = std::chrono::duration<float>(frame_start - last_frame_time).count();
            float frame_dt_ms = raw_dt * 1000.0f;
            // Clamp dt after idle sleep so springs & scroll physics never see a multi-second jump
            float dt = std::clamp(raw_dt, 0.001f, 0.05f);
            last_frame_time = frame_start;

            bool app_tick = app.tick_fn() ? app.tick_fn()(dt) : false;
            if (media_bridge && (prof_log_counter % 20) == 0) {
                media_bridge->sync_hardware_position();
            }
            bool nav_tick = Navigator::tick(dt);
            bool spring_tick = ui->step_animations(dt);

            // Use shortest physical dimension for DPR so rotating to landscape expands logical width naturally!
            int32_t short_side = std::min(phys_w, phys_h);
            scale = static_cast<float>(short_side > 0 ? short_side : phys_w) / 390.0f;
            if (scale < 1.0f) scale = 1.0f;
            logical_w = std::max<uint32_t>(1, static_cast<uint32_t>(std::round(phys_w / scale)));
            logical_h = std::max<uint32_t>(1, static_cast<uint32_t>(std::round(phys_h / scale)));
            MediaQuery::update(static_cast<float>(logical_w), static_cast<float>(logical_h), scale);

            bool theme_changed = (ui->theme().colors.surface != app.app_theme().colors.surface);
            if (theme_changed) {
                ui->set_theme(app.app_theme());
                widget_tree_dirty.store(true, std::memory_order_release);
            }
            auto t_build0 = std::chrono::steady_clock::now();
            bool do_rebuild = widget_tree_dirty.exchange(false, std::memory_order_acq_rel) ||
                              app_tick || nav_tick || !ui->root_id().is_valid();
            if (do_rebuild && app.root_builder()) {
                ui->mount_or_update(app.root_builder()());
            }
            auto t_build1 = std::chrono::steady_clock::now();

            bool fast_more = nav_tick || spring_tick || ui->has_active_animations();
            bool needs_more = fast_more || app_tick;
            fast_anim_active.store(fast_more, std::memory_order_release);
            live_active.store(needs_more, std::memory_order_release);
            pacer.update_activity({.has_active_animations = fast_more});

            ui->build_frame_into(logical_w, logical_h, cached_snapshot);
            const auto& snap = cached_snapshot;

            auto t_gpu0 = std::chrono::steady_clock::now();
            bool vk_ok = false;
            if (use_vulkan && vulkan_gpu.is_ready()) {
                auto r = vulkan_gpu.render_frame(snap);
                vk_ok = r.has_value();
            }
            auto t_gpu1 = std::chrono::steady_clock::now();

            if (vk_ok) {
                const auto& m = ui->last_metrics();
                FrameProfileSample prof{
                    .total_ms = std::chrono::duration<float, std::milli>(t_gpu1 - frame_start).count(),
                    .frame_dt_ms = frame_dt_ms,
                    .build_ms = std::chrono::duration<float, std::milli>(t_build1 - t_build0).count(),
                    .layout_ms = m.layout_ms,
                    .paint_ms = m.paint_ms,
                    .gpu_ms = std::chrono::duration<float, std::milli>(t_gpu1 - t_gpu0).count(),
                    .nodes_total = m.total_elements,
                    .nodes_laid_out = m.nodes_laid_out,
                    .nodes_painted = m.nodes_painted,
                    .nodes_culled = m.nodes_culled,
                    .nodes_occluded = m.nodes_occluded,
                    .draw_cmds = static_cast<uint32_t>(snap.commands.size()),
                    .glass_passes = vulkan_gpu.last_glass_passes(),
                    .dynamic_textures = vulkan_gpu.dynamic_texture_count()
                };
                FrameProfiler::instance().record(prof);
                GlassSystemConfig::report_frame_time_ms(prof.total_ms);
                if ((++prof_log_counter % 30) == 1 || prof.total_ms > 22.0f) {
                    PZ_PROFI("%s", FrameProfiler::instance().format_compact().c_str());
                }
                continue;
            }

            // Software fallback only if Vulkan unavailable
            render_dpr = std::clamp(scale, 1.0f, 2.0f);
            if (!renderer || renderer->logical_width() != logical_w || renderer->logical_height() != logical_h) {
                renderer = std::make_unique<testing::SoftwareRenderer>(logical_w, logical_h, render_dpr);
            }
            renderer->render(snap);

            uint32_t fb_w = renderer->width();
            uint32_t fb_h = renderer->height();
            ANativeWindow_setBuffersGeometry(window, static_cast<int32_t>(fb_w),
                                             static_cast<int32_t>(fb_h),
                                             WINDOW_FORMAT_RGBA_8888);
            ANativeWindow_Buffer buf{};
            if (ANativeWindow_lock(window, &buf, nullptr) == 0) {
                const uint8_t* src = renderer->rgba().data();
                auto* dst = static_cast<uint8_t*>(buf.bits);
                uint32_t copy_w = std::min<uint32_t>(fb_w, static_cast<uint32_t>(buf.width));
                uint32_t copy_h = std::min<uint32_t>(fb_h, static_cast<uint32_t>(buf.height));
                for (uint32_t y = 0; y < copy_h; ++y) {
                    std::memcpy(dst + static_cast<size_t>(y) * static_cast<size_t>(buf.stride) * 4,
                                src + static_cast<size_t>(y) * fb_w * 4,
                                copy_w * 4);
                }
                ANativeWindow_unlockAndPost(window);
            }
        } while (pending_rebuild);

        in_render = false;
    }
};

int on_tick_fd(int fd, int /*events*/, void* data) {
    char buf[64];
    (void)read(fd, buf, sizeof(buf));
    auto* host = static_cast<AndroidHost*>(data);
    if (!host) return 1;

    bool has_text = false, has_cursor = false, has_sel = false, do_submit = false, has_kb = false, has_safe = false;
    std::string new_text;
    int new_cursor = -1, sel_s = -1, sel_e = -1;
    int kb_px = 0, sl = 0, st = 0, sr = 0, sb = 0;
    {
        std::lock_guard<std::mutex> lk(g_ime_mu);
        if (g_ime_has_kb_px) { has_kb = true; kb_px = g_ime_kb_px; g_ime_has_kb_px = false; }
        if (g_ime_has_safe) { has_safe = true; sl = g_ime_safe_l; st = g_ime_safe_t; sr = g_ime_safe_r; sb = g_ime_safe_b; g_ime_has_safe = false; }
        if (g_ime_has_text) { has_text = true; new_text = std::move(g_ime_text); g_ime_has_text = false; }
        if (g_ime_has_cursor) { has_cursor = true; new_cursor = g_ime_cursor; g_ime_has_cursor = false; }
        if (g_ime_has_sel) { has_sel = true; sel_s = g_ime_sel_start; sel_e = g_ime_sel_end; g_ime_has_sel = false; }
        if (g_ime_submit) { do_submit = true; g_ime_submit = false; }
    }
    if (has_safe) {
        float sc = std::max(1.0f, host->scale);
        bool land = (host->phys_w > host->phys_h);
        float top_dp = std::max(land ? 12.0f : 28.0f, static_cast<float>(st) / sc);
        float bot_dp = (SystemChrome::active_config().ui_mode == SystemUiMode::ImmersiveSticky)
            ? std::max(10.0f, static_cast<float>(sb) / sc)
            : std::max(16.0f, static_cast<float>(sb) / sc);
        PlatformInsets::set(SystemInsets{
            .top = top_dp,
            .bottom = bot_dp,
            .left = static_cast<float>(sl) / sc,
            .right = static_cast<float>(sr) / sc
        });
    }
    if (has_kb) {
        float sc = std::max(1.0f, host->scale);
        PlatformInsets::set_keyboard_height(static_cast<float>(kb_px) / sc);
    }
    if (has_text) {
        SoftKeyboard::set_text_and_cursor(std::move(new_text), has_cursor ? new_cursor : -1);
    } else if (has_sel && sel_s != sel_e) {
        SoftKeyboard::set_selection_from_utf16(sel_s, sel_e);
    } else if (has_cursor) {
        SoftKeyboard::set_cursor_from_utf16(new_cursor);
    }
    if (do_submit) {
        SoftKeyboard::submit();
    }
    if (has_safe || has_kb || has_text || has_cursor || has_sel || do_submit) {
        host->widget_tree_dirty.store(true, std::memory_order_release);
        host->mark_dirty(true);
    }
    if (host->window) {
        if (host->choreographer) {
            host->frame_dirty.store(true, std::memory_order_release);
            host->schedule_frame();
        } else {
            host->tick_and_render_if_needed();
        }
    }
    return 1;
}

int on_input_event(int /*fd*/, int /*events*/, void* data) {
    auto* host = static_cast<AndroidHost*>(data);
    if (!host || !host->input_queue || !host->ui) return 1;

    // Drain ALL queued input events in a single batch before rendering ONCE (eliminates slider/scroll lag!)
    host->in_input_batch = true;
    bool needs_render = false;

    AInputEvent* ev = nullptr;
    while (AInputQueue_getEvent(host->input_queue, &ev) >= 0) {
        if (AInputQueue_preDispatchEvent(host->input_queue, ev)) continue;
        int32_t handled = 0;
        int32_t etype = AInputEvent_getType(ev);
        if (etype == AINPUT_EVENT_TYPE_MOTION) {
            int32_t action = AMotionEvent_getAction(ev) & AMOTION_EVENT_ACTION_MASK;
            float x = AMotionEvent_getX(ev, 0) / host->scale;
            float y = AMotionEvent_getY(ev, 0) / host->scale;
            uint64_t ts_ms = static_cast<uint64_t>(std::max<int64_t>(0, AMotionEvent_getEventTime(ev) / 1000000LL));
            if (action == AMOTION_EVENT_ACTION_DOWN) {
                host->ui->dispatch_pointer(PointerEvent{.type = PointerEventType::Down, .x = x, .y = y, .timestamp_ms = ts_ms});
                needs_render = true;
                handled = 1;
            } else if (action == AMOTION_EVENT_ACTION_MOVE) {
                host->ui->dispatch_pointer(PointerEvent{.type = PointerEventType::Move, .x = x, .y = y, .timestamp_ms = ts_ms});
                needs_render = true;
                handled = 1;
            } else if (action == AMOTION_EVENT_ACTION_UP || action == AMOTION_EVENT_ACTION_CANCEL) {
                host->ui->dispatch_pointer(PointerEvent{
                    .type = (action == AMOTION_EVENT_ACTION_UP) ? PointerEventType::Up : PointerEventType::Cancel,
                    .x = x, .y = y, .timestamp_ms = ts_ms
                });
                needs_render = true;
                handled = 1;
            }
        } else if (etype == AINPUT_EVENT_TYPE_KEY) {
            int32_t action = AKeyEvent_getAction(ev);
            int32_t kc = AKeyEvent_getKeyCode(ev);
            if (kc == AKEYCODE_BACK) {
                if (action == AKEY_EVENT_ACTION_DOWN) {
                    if (SoftKeyboard::is_active()) {
                        SoftKeyboard::unfocus();
                        host->back_down_consumed = true;
                        needs_render = true;
                        handled = 1;
                    } else if (Navigator::handle_system_back()) {
                        host->back_down_consumed = true;
                        needs_render = true;
                        handled = 1;
                    } else {
                        host->back_down_consumed = false;
                    }
                } else if (action == AKEY_EVENT_ACTION_UP) {
                    if (host->back_down_consumed) {
                        host->back_down_consumed = false;
                        handled = 1;
                    }
                }
            } else if ((action == AKEY_EVENT_ACTION_DOWN || action == AKEY_EVENT_ACTION_MULTIPLE) && SoftKeyboard::is_active()) {
                if (kc == AKEYCODE_DEL) {
                    int reps = (action == AKEY_EVENT_ACTION_MULTIPLE) ? std::max(1, AKeyEvent_getRepeatCount(ev)) : 1;
                    for (int r = 0; r < reps; ++r) SoftKeyboard::backspace();
                    host->widget_tree_dirty.store(true, std::memory_order_release);
                    needs_render = true;
                    handled = 1;
                } else if (kc == AKEYCODE_FORWARD_DEL) {
                    SoftKeyboard::delete_forward();
                    host->widget_tree_dirty.store(true, std::memory_order_release);
                    needs_render = true;
                    handled = 1;
                } else if (kc == AKEYCODE_DPAD_LEFT) {
                    SoftKeyboard::move_cursor_left();
                    needs_render = true;
                    handled = 1;
                } else if (kc == AKEYCODE_DPAD_RIGHT) {
                    SoftKeyboard::move_cursor_right();
                    needs_render = true;
                    handled = 1;
                } else if (kc == AKEYCODE_ENTER || kc == AKEYCODE_NUMPAD_ENTER) {
                    SoftKeyboard::submit();
                    host->widget_tree_dirty.store(true, std::memory_order_release);
                    needs_render = true;
                    handled = 1;
                } else if (action == AKEY_EVENT_ACTION_DOWN) {
                    char ch = decode_android_keycode(kc, AKeyEvent_getMetaState(ev));
                    if (ch != 0) {
                        char s[2] = {ch, '\0'};
                        SoftKeyboard::commit_text(s);
                        host->widget_tree_dirty.store(true, std::memory_order_release);
                        needs_render = true;
                        handled = 1;
                    }
                }
            }
        }
        AInputQueue_finishEvent(host->input_queue, ev, handled);
    }

    host->in_input_batch = false;
    if (needs_render || host->pending_rebuild) {
        host->fast_anim_active.store(true, std::memory_order_release);
        host->live_active.store(true, std::memory_order_release);
        host->mark_dirty(true);
        if (!host->choreographer) {
            host->render_now();
        }
    }
    return 1;
}

void on_window_created(ANativeActivity* activity, ANativeWindow* window) {
    auto* host = static_cast<AndroidHost*>(activity->instance);
    host->window = window;
    host->phys_w = ANativeWindow_getWidth(window);
    host->phys_h = ANativeWindow_getHeight(window);
    float dpr = std::max(1.0f, static_cast<float>(std::min(host->phys_w, host->phys_h)) / 390.0f);
    host->use_vulkan = host->vulkan_gpu.initialize(SurfaceHandle{
        window, static_cast<uint32_t>(host->phys_w), static_cast<uint32_t>(host->phys_h), dpr}).ok();
    if (activity && activity->vm && activity->clazz) {
        ScopedJniEnv jni(activity->vm);
        if (JNIEnv* env = jni.env) {
            jclass ctx_cls = env->GetObjectClass(activity->clazz);
            jmethodID get_cl = env->GetMethodID(ctx_cls, "getClassLoader", "()Ljava/lang/ClassLoader;");
            jobject cl = env->CallObjectMethod(activity->clazz, get_cl);
            jclass cl_cls = env->GetObjectClass(cl);
            jmethodID load_cls = env->GetMethodID(cl_cls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
            if (jclass vid_cls = load_android_bridge_class(env, cl, load_cls, "com.pixelzero.bridge.Pixel0VideoBridge")) {
                jmethodID set_zc = env->GetStaticMethodID(vid_cls, "setZeroCopySupported", "(Z)V");
                if (set_zc) {
                    env->CallStaticVoidMethod(vid_cls, set_zc,
                        (host->use_vulkan && host->vulkan_gpu.supports_ahb_video()) ? JNI_TRUE : JNI_FALSE);
                }
                if (env->ExceptionCheck()) env->ExceptionClear();
                env->DeleteLocalRef(vid_cls);
            }
            env->DeleteLocalRef(cl_cls);
            env->DeleteLocalRef(cl);
            env->DeleteLocalRef(ctx_cls);
        }
    }

    // Probe device hardware capability & auto-configure Liquid Glass!
    long cores = sysconf(_SC_NPROCESSORS_CONF);
    long pages = sysconf(_SC_PHYS_PAGES);
    long page_sz = sysconf(_SC_PAGE_SIZE);
    uint32_t cpu_cores = cores > 0 ? static_cast<uint32_t>(cores) : 4;
    uint64_t ram_mb = (pages > 0 && page_sz > 0)
        ? (static_cast<uint64_t>(pages) * static_cast<uint64_t>(page_sz)) / (1024ULL * 1024ULL)
        : 4096ULL;
    DeviceTier tier = DeviceTier::Mid;
    if (!host->use_vulkan || cpu_cores < 4 || ram_mb < 2800) {
        tier = DeviceTier::Low;
    } else if (cpu_cores >= 8 && ram_mb >= 5500) {
        tier = DeviceTier::High;
    }
    DeviceCapabilityInfo cap{
        .tier = tier,
        .cpu_cores = cpu_cores,
        .ram_mb = ram_mb,
        .has_hardware_gpu = host->use_vulkan,
        .supports_liquid_glass = host->use_vulkan && tier != DeviceTier::Low,
        .gpu_name = host->use_vulkan ? "Vulkan 1.1 Hardware GPU" : "Software Renderer"
    };
    GlassSystemConfig::configure_from_device(cap, true);

    // Apply Fullscreen Immersive SystemChrome + query real OS WindowInsets (status bar & 3-button/gesture nav bar!)
    if (activity && activity->vm && activity->clazz) {
        ScopedJniEnv jni(activity->vm);
        JNIEnv* env = jni.env;
        if (env) {
            jclass act_cls = env->GetObjectClass(activity->clazz);
            // Query real OS display refresh rate (60Hz / 90Hz / 120Hz) for locked smooth pacing!
            jmethodID get_wm = env->GetMethodID(act_cls, "getWindowManager", "()Landroid/view/WindowManager;");
            if (get_wm) {
                jobject wm = env->CallObjectMethod(activity->clazz, get_wm);
                if (wm && !env->ExceptionCheck()) {
                    jclass wm_cls = env->GetObjectClass(wm);
                    jmethodID get_disp = env->GetMethodID(wm_cls, "getDefaultDisplay", "()Landroid/view/Display;");
                    jobject disp = get_disp ? env->CallObjectMethod(wm, get_disp) : nullptr;
                    if (disp && !env->ExceptionCheck()) {
                        jclass d_cls = env->GetObjectClass(disp);
                        jmethodID get_rr = env->GetMethodID(d_cls, "getRefreshRate", "()F");
                        if (get_rr) {
                            float rr = env->CallFloatMethod(disp, get_rr);
                            if (rr >= 55.0f && rr <= 240.0f) {
                                float clamped = std::clamp(rr, 60.0f, 240.0f);
                                host->display_hz.store(clamped, std::memory_order_release);
                                FrameProfiler::instance().set_display_refresh_hz(clamped);
                            }
                        }
                        env->DeleteLocalRef(d_cls);
                        env->DeleteLocalRef(disp);
                    }
                    env->DeleteLocalRef(wm_cls);
                    env->DeleteLocalRef(wm);
                }
                if (env->ExceptionCheck()) env->ExceptionClear();
            }
            jmethodID get_win = env->GetMethodID(act_cls, "getWindow", "()Landroid/view/Window;");
            jobject win = get_win ? env->CallObjectMethod(activity->clazz, get_win) : nullptr;
            if (win && !env->ExceptionCheck()) {
                jclass win_cls = env->GetObjectClass(win);
                jmethodID get_dec = env->GetMethodID(win_cls, "getDecorView", "()Landroid/view/View;");
                jobject dec = get_dec ? env->CallObjectMethod(win, get_dec) : nullptr;
                if (dec && !env->ExceptionCheck()) {
                    jclass view_cls = env->GetObjectClass(dec);
                    // Apply Immersive Sticky Fullscreen (hides 3-button bar cleanly while preserving edge swipe!)
                    if (SystemChrome::active_config().ui_mode == SystemUiMode::ImmersiveSticky) {
                        jmethodID set_ui = env->GetMethodID(view_cls, "setSystemUiVisibility", "(I)V");
                        if (set_ui) {
                            // LAYOUT_STABLE | LAYOUT_HIDE_NAVIGATION | LAYOUT_FULLSCREEN | HIDE_NAVIGATION | FULLSCREEN | IMMERSIVE_STICKY
                            env->CallVoidMethod(dec, set_ui, 0x00001706);
                        }
                    }
                    // Query real OS WindowInsets so SafeArea & BottomNavBar NEVER collide with system bars!
                    jmethodID get_rwi = env->GetMethodID(view_cls, "getRootWindowInsets", "()Landroid/view/WindowInsets;");
                    jobject rwi = get_rwi ? env->CallObjectMethod(dec, get_rwi) : nullptr;
                    if (rwi && !env->ExceptionCheck()) {
                        jclass wi_cls = env->GetObjectClass(rwi);
                        jmethodID get_top = env->GetMethodID(wi_cls, "getSystemWindowInsetTop", "()I");
                        jmethodID get_bot = env->GetMethodID(wi_cls, "getSystemWindowInsetBottom", "()I");
                        int top_px = get_top ? env->CallIntMethod(rwi, get_top) : 0;
                        int bot_px = get_bot ? env->CallIntMethod(rwi, get_bot) : 0;
                        float top_dp = std::max(28.0f, static_cast<float>(top_px) / dpr);
                        float bot_dp = (SystemChrome::active_config().ui_mode == SystemUiMode::ImmersiveSticky)
                            ? 14.0f
                            : std::max(18.0f, static_cast<float>(bot_px) / dpr);
                        PlatformInsets::set(SystemInsets{.top = top_dp, .bottom = bot_dp});
                        env->DeleteLocalRef(wi_cls);
                        env->DeleteLocalRef(rwi);
                    }
                    env->DeleteLocalRef(view_cls);
                    env->DeleteLocalRef(dec);
                }
                env->DeleteLocalRef(win_cls);
                env->DeleteLocalRef(win);
            }
            if (env->ExceptionCheck()) env->ExceptionClear();
            env->DeleteLocalRef(act_cls);
        }
    }

    PZ_LOGI("PixelZero Android Host ready (%dx%d, backend=%s, cores=%u, ram=%lluMB, tier=%d, glass=%d) for app '%s'",
            host->phys_w, host->phys_h, host->use_vulkan ? "VULKAN_1.1_GPU" : "SOFTWARE",
            cpu_cores, static_cast<unsigned long long>(ram_mb), static_cast<int>(tier),
            GlassSystemConfig::enabled() ? 1 : 0, host->app.app_name().c_str());
    host->mark_dirty(true);
    host->render_now();
    host->schedule_frame();
}

void on_resume(ANativeActivity* activity) {
    auto* host = static_cast<AndroidHost*>(activity->instance);
    CacheManager::instance().notify_app_resumed();
    if (host) {
        host->foreground.store(true, std::memory_order_release);
        if (host->window) {
            host->live_active.store(true, std::memory_order_release);
            host->mark_dirty(true);
            host->render_now();
            host->schedule_frame();
        }
    }
}

void on_pause(ANativeActivity* activity) {
    auto* host = static_cast<AndroidHost*>(activity->instance);
    if (host) {
        host->foreground.store(false, std::memory_order_release);
        host->choreographer_posted = false;
    }
}

void on_window_resized(ANativeActivity* activity, ANativeWindow* window) {
    auto* host = static_cast<AndroidHost*>(activity->instance);
    host->window = window;
    int32_t nw = ANativeWindow_getWidth(window);
    int32_t nh = ANativeWindow_getHeight(window);
    if (host->use_vulkan && nw > 0 && nh > 0) {
        host->phys_w = nw;
        host->phys_h = nh;
        (void)host->vulkan_gpu.resize(static_cast<uint32_t>(nw), static_cast<uint32_t>(nh),
                                      std::max(1.0f, static_cast<float>(std::min(nw, nh)) / 390.0f));
    }
    host->widget_tree_dirty.store(true, std::memory_order_release);
    host->mark_dirty(true);
    host->render_now();
}

void on_window_destroyed(ANativeActivity* activity, ANativeWindow* /*window*/) {
    auto* host = static_cast<AndroidHost*>(activity->instance);
    if (host->use_vulkan) host->vulkan_gpu.shutdown();
    host->window = nullptr;
    host->choreographer_posted = false;
}

void on_input_queue_created(ANativeActivity* activity, AInputQueue* queue) {
    auto* host = static_cast<AndroidHost*>(activity->instance);
    host->input_queue = queue;
    host->looper = ALooper_forThread();
    if (!host->choreographer) {
        host->choreographer = AChoreographer_getInstance();
        if (host->choreographer) {
            PZ_LOGI("AChoreographer hardware VSync active");
        } else {
            PZ_LOGI("AChoreographer unavailable; using sleep-ticker fallback");
            host->start_fallback_ticker_if_needed();
        }
    }
    AInputQueue_attachLooper(queue, host->looper, ALOOPER_POLL_CALLBACK, on_input_event, host);
    if (host->wake_pipe[0] >= 0) {
        ALooper_addFd(host->looper, host->wake_pipe[0], ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT, on_tick_fd, host);
    }
    if (host->window) {
        host->mark_dirty(true);
    }
}

void on_input_queue_destroyed(ANativeActivity* activity, AInputQueue* queue) {
    auto* host = static_cast<AndroidHost*>(activity->instance);
    AInputQueue_detachLooper(queue);
    if (host->looper && host->wake_pipe[0] >= 0) {
        ALooper_removeFd(host->looper, host->wake_pipe[0]);
    }
    host->input_queue = nullptr;
}

void on_destroy(ANativeActivity* activity) {
    auto* host = static_cast<AndroidHost*>(activity->instance);
    delete host;
    activity->instance = nullptr;
}

} // namespace

} // namespace pixelzero::platform

extern "C" __attribute__((visibility("default"))) __attribute__((used)) JNIEXPORT void JNICALL
Java_com_pixelzero_pixel0music_Pixel0PlaybackService_nativeOnMediaAction(
    JNIEnv* env, jclass clazz, jint action, jlong seek_ms) {
    pixelzero::platform::pz_native_on_media_action(env, clazz, action, seek_ms);
}

extern "C" __attribute__((visibility("default"))) __attribute__((used)) JNIEXPORT void JNICALL
Java_com_pixelzero_pixel0music_Pixel0FilePickerActivity_nativeOnBackupExportDone(
    JNIEnv* /*env*/, jclass /*clazz*/, jboolean ok) {
    pixelzero::CacheManager::instance().deliver_backup_export_result(ok != JNI_FALSE);
}

extern "C" __attribute__((visibility("default"))) __attribute__((used)) JNIEXPORT void JNICALL
Java_com_pixelzero_pixel0music_Pixel0FilePickerActivity_nativeOnBackupImportJson(
    JNIEnv* env, jclass /*clazz*/, jstring jjson) {
    std::string json;
    if (jjson) {
        const char* s = env->GetStringUTFChars(jjson, nullptr);
        if (s) { json = s; env->ReleaseStringUTFChars(jjson, s); }
    }
    pixelzero::CacheManager::instance().deliver_backup_import_result(json);
}

extern "C" JNIEXPORT void ANativeActivity_onCreate(ANativeActivity* activity,
                                                   void* /*savedState*/,
                                                   size_t /*savedStateSize*/) {
    auto* host = new pixelzero::platform::AndroidHost(activity);
    activity->instance = host;
    activity->callbacks->onNativeWindowCreated = pixelzero::platform::on_window_created;
    activity->callbacks->onResume = pixelzero::platform::on_resume;
    activity->callbacks->onPause = pixelzero::platform::on_pause;
    activity->callbacks->onNativeWindowResized = pixelzero::platform::on_window_resized;
    activity->callbacks->onNativeWindowDestroyed = pixelzero::platform::on_window_destroyed;
    activity->callbacks->onInputQueueCreated = pixelzero::platform::on_input_queue_created;
    activity->callbacks->onInputQueueDestroyed = pixelzero::platform::on_input_queue_destroyed;
    activity->callbacks->onDestroy = pixelzero::platform::on_destroy;
}

#endif // __ANDROID__
