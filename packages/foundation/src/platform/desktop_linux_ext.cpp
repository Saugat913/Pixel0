#include "pixelzero/foundation/platform/desktop_platform.hpp"

#if defined(__linux__) && !defined(__ANDROID__) && defined(PIXELZERO_HAS_GLFW)

#define GLFW_INCLUDE_NONE
#if defined(PIXELZERO_LINUX_X11)
#  define GLFW_EXPOSE_NATIVE_X11
#endif
#if defined(PIXELZERO_LINUX_WAYLAND)
#  define GLFW_EXPOSE_NATIVE_WAYLAND
#endif
#include <GLFW/glfw3.h>
#include <GLFW/glfw3native.h>

// X11 headers pollute the global namespace with macros that collide with PixelZero enums/types.
#undef Status
#undef Success
#undef None
#undef Bool
#undef True
#undef False
#undef Font

#include "pixelzero/foundation/assets/cache_manager.hpp"
#include "pixelzero/foundation/audio/audio_player.hpp"
#include "pixelzero/foundation/platform/native_modules.hpp"
#include "pixelzero/foundation/video/video_player.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#define MINIAUDIO_IMPLEMENTATION
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wpedantic"
#include "miniaudio.h"
#pragma GCC diagnostic pop

#if defined(PIXELZERO_LINUX_LIBAV)
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
}
#endif

namespace pixelzero::platform {

namespace {

std::string sh_quote(const std::string& s) {
    std::string out = "'";
    for (char c : s) {
        if (c == '\'') out += "'\\''";
        else out.push_back(c);
    }
    out.push_back('\'');
    return out;
}

bool has_tool(const char* name) {
    std::string cmd = std::string("command -v ") + name + " >/dev/null 2>&1";
    return std::system(cmd.c_str()) == 0;
}

bool run_capture(const std::string& cmd, std::string& out) {
    FILE* p = popen(cmd.c_str(), "r");
    if (!p) return false;
    char buf[1024];
    out.clear();
    while (size_t n = std::fread(buf, 1, sizeof(buf), p)) {
        out.append(buf, n);
    }
    int rc = pclose(p);
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    return rc == 0;
}

HttpRawResponse linux_http_request(const std::string& url,
                                   const std::vector<std::string>& headers,
                                   const std::string* post_body,
                                   int timeout_s) {
    HttpRawResponse resp;
    if (url.empty() || !has_tool("curl")) return resp;

    static std::atomic<uint64_t> seq{0};
    const uint64_t id = ++seq;
    const std::string hdr_path = "/tmp/pz_hdr_" + std::to_string(id) + ".txt";
    const std::string body_path = "/tmp/pz_body_" + std::to_string(id) + ".bin";

    std::ostringstream cmd;
    cmd << "curl -sS -L --max-time " << std::max(1, timeout_s)
        << " -D " << sh_quote(hdr_path);
    for (const auto& h : headers) {
        if (!h.empty()) cmd << " -H " << sh_quote(h);
    }
    if (post_body) {
        std::ofstream ofs(body_path, std::ios::binary | std::ios::trunc);
        ofs.write(post_body->data(), static_cast<std::streamsize>(post_body->size()));
        ofs.close();
        cmd << " --data-binary @" << sh_quote(body_path);
    }
    cmd << " " << sh_quote(url);

    FILE* p = popen(cmd.str().c_str(), "r");
    if (p) {
        char buf[4096];
        while (size_t n = std::fread(buf, 1, sizeof(buf), p)) {
            resp.body.append(buf, n);
        }
        pclose(p);
    }

    std::ifstream hfs(hdr_path);
    std::string line;
    while (std::getline(hfs, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("HTTP/", 0) == 0) {
            auto sp = line.find(' ');
            if (sp != std::string::npos) {
                resp.status = std::atoi(line.c_str() + sp + 1);
            }
        } else if (line.size() > 11 &&
                   strncasecmp(line.c_str(), "set-cookie:", 11) == 0) {
            std::string val = line.substr(11);
            auto first = val.find_first_not_of(" \t");
            if (first != std::string::npos) resp.set_cookies.push_back(val.substr(first));
        }
    }
    hfs.close();

    std::remove(hdr_path.c_str());
    if (post_body) std::remove(body_path.c_str());
    return resp;
}

std::optional<DecodedImage> linux_decode_image_rgba(const std::string& path) {
    if (path.empty() || !has_tool("ffmpeg")) return std::nullopt;

    std::string cmd = "ffmpeg -v error -i " + sh_quote(path) +
                      " -frames:v 1 -f image2pipe -vcodec pam - 2>/dev/null";
    FILE* p = popen(cmd.c_str(), "r");
    if (!p) return std::nullopt;

    std::string data;
    char buf[8192];
    while (size_t n = std::fread(buf, 1, sizeof(buf), p)) {
        data.append(buf, n);
    }
    int rc = pclose(p);
    if (rc != 0 || data.size() < 16 || data.rfind("P7\n", 0) != 0) return std::nullopt;

    size_t hdr_end = data.find("\nENDHDR\n");
    if (hdr_end == std::string::npos) return std::nullopt;

    uint32_t w = 0, h = 0, depth = 0, maxval = 255;
    std::istringstream iss(data.substr(3, hdr_end - 3));
    std::string key;
    while (iss >> key) {
        if (key == "WIDTH") iss >> w;
        else if (key == "HEIGHT") iss >> h;
        else if (key == "DEPTH") iss >> depth;
        else if (key == "MAXVAL") iss >> maxval;
        else {
            std::string rest;
            std::getline(iss, rest);
        }
    }
    if (w == 0 || h == 0 || w > 4096 || h > 4096 || maxval == 0) return std::nullopt;

    size_t px_offset = hdr_end + 8; // strlen("\nENDHDR\n")
    size_t expected = static_cast<size_t>(w) * h * depth;
    if (depth < 1 || depth > 4 || data.size() < px_offset + expected) return std::nullopt;

    DecodedImage img{};
    img.width = w;
    img.height = h;
    img.rgba.resize(static_cast<size_t>(w) * h * 4);
    const unsigned char* src = reinterpret_cast<const unsigned char*>(data.data() + px_offset);
    for (size_t i = 0; i < static_cast<size_t>(w) * h; ++i) {
        unsigned char r = 0, g = 0, b = 0, a = 255;
        if (depth == 1) { r = g = b = src[i]; }
        else if (depth == 2) { r = g = b = src[i * 2]; a = src[i * 2 + 1]; }
        else if (depth == 3) { r = src[i * 3]; g = src[i * 3 + 1]; b = src[i * 3 + 2]; }
        else { r = src[i * 4]; g = src[i * 4 + 1]; b = src[i * 4 + 2]; a = src[i * 4 + 3]; }
        img.rgba[i * 4 + 0] = r;
        img.rgba[i * 4 + 1] = g;
        img.rgba[i * 4 + 2] = b;
        img.rgba[i * 4 + 3] = a;
    }
    detail::detect_content_crop(img);
    return img;
}

void init_linux_native_bridges_once() {
    static bool done = false;
    if (done) return;
    done = true;

    CacheManager::instance().set_image_decoder(linux_decode_image_rgba);

    std::string cdir = CacheManager::instance().cache_dir();
    if (cdir.empty()) cdir = native::FileSystem::app_cache_dir();
    CacheManager::instance().configure(
        cdir,
        [](const std::string& url, const std::string& dst) -> bool {
            auto r = linux_http_request(url, {"User-Agent: Mozilla/5.0 (X11; Linux x86_64)"}, nullptr, 15);
            if (r.status < 200 || r.status >= 300 || r.body.empty()) return false;
            std::ofstream ofs(dst, std::ios::binary | std::ios::trunc);
            if (!ofs) return false;
            ofs.write(r.body.data(), static_cast<std::streamsize>(r.body.size()));
            return ofs.good();
        },
        [](const std::string& url) -> std::string {
            auto r = linux_http_request(url, {"User-Agent: Mozilla/5.0 (X11; Linux x86_64)"}, nullptr, 15);
            return (r.status >= 200 && r.status < 300) ? r.body : std::string{};
        },
        linux_http_request);

    native::UrlLauncher::set_handler([](const std::string& url) -> Status {
        if (url.empty()) return Status::InvalidArgument("Empty URL");
        std::string cmd = "xdg-open " + sh_quote(url) + " >/dev/null 2>&1 &";
        int rc = std::system(cmd.c_str());
        return rc == 0 ? Status::Ok() : Status::Internal("xdg-open failed");
    });

    native::Clipboard::set_backend({
        .set_text = [](const std::string& text) -> Status {
            glfwSetClipboardString(nullptr, text.c_str());
            return Status::Ok();
        },
        .get_text = []() -> Result<std::string> {
            const char* s = glfwGetClipboardString(nullptr);
            return s ? std::string(s) : std::string{};
        }
    });

    native::FilePicker::set_backend({
        .pick_files = [](const std::vector<native::FileFilter>&, bool allow_multiple) -> Result<std::vector<std::string>> {
            std::string raw;
            bool ok = false;
            if (has_tool("zenity")) {
                std::string cmd = "zenity --file-selection";
                if (allow_multiple) cmd += " --multiple --separator='\n'";
                cmd += " 2>/dev/null";
                ok = run_capture(cmd, raw);
            } else if (has_tool("kdialog")) {
                std::string cmd = allow_multiple
                    ? "kdialog --getopenfilename --multiple --separate-output 2>/dev/null"
                    : "kdialog --getopenfilename 2>/dev/null";
                ok = run_capture(cmd, raw);
            } else {
                return Err<std::vector<std::string>>(Status::Unsupported("Install zenity or kdialog for Linux file picker"));
            }
            if (!ok || raw.empty()) return Err<std::vector<std::string>>(Status::Cancelled("Cancelled"));
            std::vector<std::string> paths;
            std::istringstream iss(raw);
            std::string line;
            while (std::getline(iss, line)) {
                while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
                if (!line.empty()) paths.push_back(line);
            }
            if (paths.empty()) return Err<std::vector<std::string>>(Status::Cancelled("Cancelled"));
            return paths;
        },
        .save_file = [](const std::string& default_name, const std::vector<native::FileFilter>&) -> Result<std::string> {
            std::string raw;
            bool ok = false;
            if (has_tool("zenity")) {
                std::string cmd = "zenity --file-selection --save --confirm-overwrite";
                if (!default_name.empty()) cmd += " --filename=" + sh_quote(default_name);
                cmd += " 2>/dev/null";
                ok = run_capture(cmd, raw);
            } else if (has_tool("kdialog")) {
                std::string cmd = "kdialog --getsavefilename " + sh_quote(default_name.empty() ? "." : default_name) + " 2>/dev/null";
                ok = run_capture(cmd, raw);
            } else {
                return Err<std::string>(Status::Unsupported("Install zenity or kdialog for Linux save dialog"));
            }
            if (!ok || raw.empty()) return Err<std::string>(Status::Cancelled("Cancelled"));
            return raw;
        },
        .pick_directory = []() -> Result<std::string> {
            std::string raw;
            bool ok = false;
            if (has_tool("zenity")) {
                ok = run_capture("zenity --file-selection --directory 2>/dev/null", raw);
            } else if (has_tool("kdialog")) {
                ok = run_capture("kdialog --getexistingdirectory 2>/dev/null", raw);
            } else {
                return Err<std::string>(Status::Unsupported("Install zenity or kdialog for Linux folder picker"));
            }
            if (!ok || raw.empty()) return Err<std::string>(Status::Cancelled("Cancelled"));
            return raw;
        }
    });

    native::Notifications::set_backend({
        .show = [](const native::LocalNotification& n) -> Status {
            if (!has_tool("notify-send")) return Status::Unsupported("notify-send not installed");
            std::string cmd = "notify-send " + sh_quote(n.title.empty() ? "Notification" : n.title) +
                              " " + sh_quote(n.body) + " >/dev/null 2>&1 &";
            return std::system(cmd.c_str()) == 0 ? Status::Ok() : Status::Internal("notify-send failed");
        }
    });

    // Native Linux Video Engine (ffmpeg/ffprobe pipe -> BGRA8 Vulkan GPU + paplay/aplay audio; supports HTTP, HLS .m3u8, Local)
    class LinuxVideoEngine {
    public:
        static LinuxVideoEngine& instance() {
            static LinuxVideoEngine inst{};
            return inst;
        }
        ~LinuxVideoEngine() { stop(); }

        void load(const std::string& uri, VideoSourceKind, bool autoplay) {
            stop();
            uint64_t gen = ++gen_;
            playing_.store(autoplay, std::memory_order_release);
            seek_req_.store(-1.0f, std::memory_order_release);
            stop_flag_.store(false, std::memory_order_release);
            worker_ = std::thread([this, uri, gen]() { worker_loop(uri, gen); });
        }
        void set_playing(bool p) { playing_.store(p, std::memory_order_release); }
        void seek(float sec) { seek_req_.store(std::max(0.0f, sec), std::memory_order_release); }
        void set_volume(float v) { volume_.store(std::clamp(v, 0.0f, 1.0f), std::memory_order_release); }
        void set_muted(bool m) { muted_.store(m, std::memory_order_release); }
        void set_looping(bool l) { looping_.store(l, std::memory_order_release); }
        void set_rate(float r) { rate_.store(std::clamp(r, 0.25f, 3.0f), std::memory_order_release); }
        void stop() {
            ++gen_;
            stop_flag_.store(true, std::memory_order_release);
            if (worker_.joinable()) worker_.join();
        }

    private:
        void worker_loop(const std::string& uri, uint64_t gen) {
            if (!has_tool("ffmpeg")) {
                VideoPlayer::instance().report_error("Install ffmpeg for Linux video playback");
                return;
            }
            uint32_t vw = 1280, vh = 720;
            float fps = 30.0f, dur = 0.0f;
            if (has_tool("ffprobe")) {
                std::string probe_out;
                std::string pcmd = "ffprobe -v error -select_streams v:0 "
                                   "-show_entries stream=width,height,r_frame_rate:format=duration "
                                   "-of default=noprint_wrappers=1:nokey=1 " + sh_quote(uri) + " 2>/dev/null";
                if (run_capture(pcmd, probe_out)) {
                    std::istringstream iss(probe_out);
                    std::string l0, l1, l2, l3;
                    if (std::getline(iss, l0) && std::getline(iss, l1)) {
                        int pw = std::atoi(l0.c_str()), ph = std::atoi(l1.c_str());
                        if (pw > 0 && ph > 0) { vw = static_cast<uint32_t>(pw); vh = static_cast<uint32_t>(ph); }
                    }
                    if (std::getline(iss, l2)) {
                        size_t sl = l2.find('/');
                        if (sl != std::string::npos) {
                            float n = std::strtof(l2.c_str(), nullptr);
                            float d = std::strtof(l2.c_str() + sl + 1, nullptr);
                            if (n > 0.0f && d > 0.0f) fps = std::clamp(n / d, 1.0f, 120.0f);
                        }
                    }
                    if (std::getline(iss, l3)) {
                        float d = std::strtof(l3.c_str(), nullptr);
                        if (std::isfinite(d) && d > 0.0f) dur = d;
                    }
                }
            }
            float start_sec = 0.0f;
            const size_t frame_bytes = static_cast<size_t>(vw) * static_cast<size_t>(vh) * 4u;
            VideoPlayer::instance().update_playback_metrics(playing_.load(), false, dur <= 0.0f, 0.0f, dur, dur, vw, vh, fps);

            while (!stop_flag_.load(std::memory_order_acquire) && gen == gen_.load(std::memory_order_acquire)) {
                char ss_buf[32];
                std::snprintf(ss_buf, sizeof(ss_buf), "%.3f", start_sec);
                std::string cmd = "ffmpeg -v error -ss " + std::string(ss_buf) + " -i " + sh_quote(uri) +
                                  " -f rawvideo -pix_fmt bgra -s " + std::to_string(vw) + "x" + std::to_string(vh) +
                                  " - 2>/dev/null";
                FILE* fp = popen(cmd.c_str(), "r");
                if (!fp) {
                    VideoPlayer::instance().report_error("Failed to start ffmpeg video decoder");
                    return;
                }
                auto base_tp = std::chrono::steady_clock::now();
                double base_pos = start_sec;
                uint64_t fidx = 0;
                bool restarted = false;

                while (!stop_flag_.load(std::memory_order_acquire) && gen == gen_.load(std::memory_order_acquire)) {
                    float req = seek_req_.exchange(-1.0f, std::memory_order_acq_rel);
                    if (req >= 0.0f) {
                        start_sec = req;
                        restarted = true;
                        break;
                    }
                    if (!playing_.load(std::memory_order_acquire)) {
                        VideoPlayer::instance().update_playback_metrics(false, false, dur <= 0.0f,
                            static_cast<float>(base_pos), dur, dur, vw, vh, fps);
                        std::this_thread::sleep_for(std::chrono::milliseconds(20));
                        base_tp = std::chrono::steady_clock::now();
                        fidx = 0;
                        continue;
                    }
                    auto buf = std::make_shared<std::vector<uint8_t>>(frame_bytes);
                    size_t got = 0;
                    while (got < frame_bytes && !stop_flag_.load(std::memory_order_acquire)) {
                        size_t n = std::fread(buf->data() + got, 1, frame_bytes - got, fp);
                        if (n == 0) break;
                        got += n;
                    }
                    if (got < frame_bytes) break;

                    float rate = std::max(0.25f, rate_.load(std::memory_order_acquire));
                    double cur_pos = base_pos + static_cast<double>(fidx) / static_cast<double>(fps);
                    auto target_tp = base_tp + std::chrono::microseconds(
                        static_cast<int64_t>((static_cast<double>(fidx) / (static_cast<double>(fps) * rate)) * 1e6));
                    auto now = std::chrono::steady_clock::now();
                    if (target_tp > now) std::this_thread::sleep_until(target_tp);
                    ++fidx;

                    VideoPlayer::instance().push_frame_shared(std::move(buf), vw, vh, VideoPixelFormat::BGRA8);
                    VideoPlayer::instance().update_playback_metrics(true, false, dur <= 0.0f,
                        static_cast<float>(cur_pos), dur, dur, vw, vh, fps);
                }
                pclose(fp);
                if (restarted) continue;
                if (stop_flag_.load(std::memory_order_acquire) || gen != gen_.load(std::memory_order_acquire)) break;
                if (looping_.load(std::memory_order_acquire)) {
                    start_sec = 0.0f;
                    continue;
                }
                playing_.store(false, std::memory_order_release);
                VideoPlayer::instance().update_playback_metrics(false, false, dur <= 0.0f, dur, dur, dur, vw, vh, fps);
                break;
            }
        }

        std::thread worker_{};
        std::atomic<uint64_t> gen_{0};
        std::atomic<bool> stop_flag_{false};
        std::atomic<bool> playing_{false};
        std::atomic<bool> looping_{false};
        std::atomic<bool> muted_{false};
        std::atomic<float> volume_{1.0f};
        std::atomic<float> rate_{1.0f};
        std::atomic<float> seek_req_{-1.0f};
    };

    VideoPlayer::instance().set_platform_bridge({
        .load = [](const std::string& uri, VideoSourceKind k, bool ap) { LinuxVideoEngine::instance().load(uri, k, ap); },
        .set_playing = [](bool p) { LinuxVideoEngine::instance().set_playing(p); },
        .seek = [](float s) { LinuxVideoEngine::instance().seek(s); },
        .set_volume = [](float v) { LinuxVideoEngine::instance().set_volume(v); },
        .set_muted = [](bool m) { LinuxVideoEngine::instance().set_muted(m); },
        .set_looping = [](bool l) { LinuxVideoEngine::instance().set_looping(l); },
        .set_playback_rate = [](float r) { LinuxVideoEngine::instance().set_rate(r); },
        .stop = []() { LinuxVideoEngine::instance().stop(); },
        .dispose = []() { LinuxVideoEngine::instance().stop(); }
    });

    class LinuxAudioEngine {
    public:
        static LinuxAudioEngine& instance() {
            static LinuxAudioEngine inst;
            return inst;
        }

        ~LinuxAudioEngine() {
            shutdown();
        }

        void load(const std::string& url, float duration_sec, const std::string& user_agent = {}) {
            uint64_t gen = ++gen_;
            stop_stream();
            if (url.empty()) return;

            url_ = url;
            duration_sec_ = duration_sec;
            user_agent_ = user_agent.empty() ? "Mozilla/5.0 (X11; Linux x86_64)" : user_agent;
            position_sec_.store(0.0f);
            playing_.store(true);

            start_stream_at(0.0f, gen);
        }

        void set_playing(bool playing) {
            playing_.store(playing);
            AudioPlayer::instance().sync_native_state(position_sec_.load(), duration_sec_, playing);
        }

        void seek(float sec) {
            float target = std::max(0.0f, sec);
            position_sec_.store(target);
            if (url_.empty()) return;
            uint64_t gen = ++gen_;
            stop_stream();
            playing_.store(true);
            start_stream_at(target, gen);
        }

        void shutdown() {
            ++gen_;
            stop_stream();
        }

    private:
        static void audio_callback(ma_device* dev, void* output, const void*, ma_uint32 frame_count) {
            auto* self = static_cast<LinuxAudioEngine*>(dev->pUserData);
            auto* out = static_cast<int16_t*>(output);
            const size_t samples = static_cast<size_t>(frame_count) * 2;
            if (!self || !self->playing_.load(std::memory_order_relaxed)) {
                std::memset(out, 0, samples * sizeof(int16_t));
                return;
            }
            const float vol = std::clamp(AudioPlayer::instance().state().volume, 0.0f, 1.0f);
            const size_t bytes_needed = samples * sizeof(int16_t);
            std::lock_guard<std::mutex> lock(self->rb_mu_);
            size_t avail = self->rb_.size() - self->rb_read_;
            size_t to_copy = std::min(bytes_needed, avail);
            if (to_copy > 0) {
                std::memcpy(out, self->rb_.data() + self->rb_read_, to_copy);
                if (vol < 0.999f) {
                    size_t copied_samples = to_copy / sizeof(int16_t);
                    for (size_t i = 0; i < copied_samples; ++i) {
                        out[i] = static_cast<int16_t>(static_cast<float>(out[i]) * vol);
                    }
                }
                self->rb_read_ += to_copy;
                if (self->rb_read_ > 65536 && self->rb_read_ * 2 >= self->rb_.size()) {
                    self->rb_.erase(self->rb_.begin(), self->rb_.begin() + static_cast<std::ptrdiff_t>(self->rb_read_));
                    self->rb_read_ = 0;
                }
                float frames_played = static_cast<float>(to_copy) / static_cast<float>(2 * sizeof(int16_t));
                self->position_sec_.store(self->position_sec_.load() + frames_played / 48000.0f);
            }
            if (to_copy < bytes_needed) {
                std::memset(reinterpret_cast<uint8_t*>(out) + to_copy, 0, bytes_needed - to_copy);
            }
        }

        void stop_stream() {
            stop_flag_.store(true);
            {
                std::lock_guard<std::mutex> lock(dev_mu_);
                if (device_ready_) {
                    ma_device_uninit(&device_);
                    device_ready_ = false;
                }
            }
            if (reader_thread_.joinable()) {
                // Never block the UI thread waiting on a stalled ffmpeg fread().
                reader_thread_.detach();
            }
            std::lock_guard<std::mutex> lock(rb_mu_);
            rb_.clear();
            rb_read_ = 0;
        }

        void start_stream_at(float start_sec, uint64_t gen) {
#if !defined(PIXELZERO_LINUX_LIBAV)
            (void)start_sec; (void)gen;
            AudioPlayer::instance().set_buffering(false);
            return;
#else
            stop_flag_.store(false);
            std::string url = url_;
            std::string ua = user_agent_;
            float dur = duration_sec_;
            const bool is_remote = (url.rfind("http://", 0) == 0 || url.rfind("https://", 0) == 0);

            reader_thread_ = std::thread([this, url, ua, start_sec, dur, is_remote, gen]() {
                {
                    std::lock_guard<std::mutex> lock(dev_mu_);
                    if (gen != gen_.load()) return;
                    if (!device_ready_) {
                        ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
                        cfg.playback.format = ma_format_s16;
                        cfg.playback.channels = 2;
                        cfg.sampleRate = 48000;
                        cfg.dataCallback = audio_callback;
                        cfg.pUserData = this;
                        if (ma_device_init(nullptr, &cfg, &device_) != MA_SUCCESS) {
                            AudioPlayer::instance().set_buffering(false);
                            return;
                        }
                        device_ready_ = true;
                    }
                }

                AVFormatContext* fmt = nullptr;
                AVDictionary* opts = nullptr;
                if (is_remote) {
                    av_dict_set(&opts, "user_agent", ua.c_str(), 0);
                    av_dict_set(&opts, "reconnect", "1", 0);
                    av_dict_set(&opts, "reconnect_streamed", "1", 0);
                }
                if (avformat_open_input(&fmt, url.c_str(), nullptr, &opts) != 0) {
                    av_dict_free(&opts);
                    if (gen == gen_.load()) AudioPlayer::instance().set_buffering(false);
                    return;
                }
                av_dict_free(&opts);

                if (avformat_find_stream_info(fmt, nullptr) < 0) {
                    avformat_close_input(&fmt);
                    if (gen == gen_.load()) AudioPlayer::instance().set_buffering(false);
                    return;
                }

                int stream_idx = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
                if (stream_idx < 0) {
                    avformat_close_input(&fmt);
                    if (gen == gen_.load()) AudioPlayer::instance().set_buffering(false);
                    return;
                }

                AVCodecParameters* par = fmt->streams[stream_idx]->codecpar;
                const AVCodec* codec = avcodec_find_decoder(par->codec_id);
                AVCodecContext* ctx = codec ? avcodec_alloc_context3(codec) : nullptr;
                if (!ctx || avcodec_parameters_to_context(ctx, par) < 0 || avcodec_open2(ctx, codec, nullptr) < 0) {
                    if (ctx) avcodec_free_context(&ctx);
                    avformat_close_input(&fmt);
                    if (gen == gen_.load()) AudioPlayer::instance().set_buffering(false);
                    return;
                }

                if (start_sec > 0.1f) {
                    int64_t ts = static_cast<int64_t>(start_sec * AV_TIME_BASE);
                    av_seek_frame(fmt, -1, ts, AVSEEK_FLAG_BACKWARD);
                    avcodec_flush_buffers(ctx);
                }

                SwrContext* swr = nullptr;
                AVChannelLayout out_ch = AV_CHANNEL_LAYOUT_STEREO;
                if (swr_alloc_set_opts2(&swr, &out_ch, AV_SAMPLE_FMT_S16, 48000,
                                        &ctx->ch_layout, ctx->sample_fmt, ctx->sample_rate, 0, nullptr) < 0 ||
                    swr_init(swr) < 0) {
                    if (swr) swr_free(&swr);
                    avcodec_free_context(&ctx);
                    avformat_close_input(&fmt);
                    if (gen == gen_.load()) AudioPlayer::instance().set_buffering(false);
                    return;
                }

                float actual_dur = dur;
                if (fmt->duration != AV_NOPTS_VALUE && fmt->duration > 0) {
                    actual_dur = static_cast<float>(fmt->duration) / static_cast<float>(AV_TIME_BASE);
                }

                AVPacket* pkt = av_packet_alloc();
                AVFrame* frame = av_frame_alloc();
                bool started_playback = false;
                std::vector<uint8_t> out_buf;

                while (!stop_flag_.load() && gen == gen_.load() && av_read_frame(fmt, pkt) >= 0) {
                    if (pkt->stream_index == stream_idx && avcodec_send_packet(ctx, pkt) == 0) {
                        while (!stop_flag_.load() && gen == gen_.load() && avcodec_receive_frame(ctx, frame) == 0) {
                            int out_samples = swr_get_out_samples(swr, frame->nb_samples);
                            out_buf.resize(static_cast<size_t>(std::max(0, out_samples)) * 2 * sizeof(int16_t));
                            uint8_t* dst = out_buf.data();
                            int converted = swr_convert(swr, &dst, out_samples,
                                                        const_cast<const uint8_t**>(frame->data), frame->nb_samples);
                            if (converted > 0) {
                                size_t nbytes = static_cast<size_t>(converted) * 2 * sizeof(int16_t);
                                {
                                    std::lock_guard<std::mutex> lock(rb_mu_);
                                    rb_.insert(rb_.end(), out_buf.data(), out_buf.data() + nbytes);
                                }
                                if (!started_playback) {
                                    std::lock_guard<std::mutex> lock(dev_mu_);
                                    if (gen == gen_.load() && device_ready_ && ma_device_start(&device_) == MA_SUCCESS) {
                                        started_playback = true;
                                        AudioPlayer::instance().sync_native_state(position_sec_.load(), actual_dur, true);
                                    }
                                }
                            }
                        }
                    }
                    av_packet_unref(pkt);

                    // Backpressure (~2s buffer max) + UI position sync
                    while (!stop_flag_.load() && gen == gen_.load()) {
                        if (started_playback) {
                            AudioPlayer::instance().sync_native_position(position_sec_.load());
                        }
                        size_t buffered = 0;
                        {
                            std::lock_guard<std::mutex> lock(rb_mu_);
                            buffered = rb_.size() - rb_read_;
                        }
                        if (buffered < 48000 * 4 * 2) break;
                        std::this_thread::sleep_for(std::chrono::milliseconds(50));
                    }
                }

                av_frame_free(&frame);
                av_packet_free(&pkt);
                swr_free(&swr);
                avcodec_free_context(&ctx);
                avformat_close_input(&fmt);
                if (!started_playback && gen == gen_.load()) {
                    AudioPlayer::instance().set_buffering(false);
                }
            });
#endif
        }

        std::mutex dev_mu_;
        std::mutex rb_mu_;
        std::vector<uint8_t> rb_;
        size_t rb_read_ = 0;
        std::atomic<uint64_t> gen_{0};
        std::atomic<bool> stop_flag_{false};
        std::atomic<bool> playing_{false};
        std::atomic<float> position_sec_{0.0f};
        std::thread reader_thread_;
        ma_device device_{};
        bool device_ready_ = false;
        std::string url_;
        std::string user_agent_;
        float duration_sec_ = 0.0f;
    };

    AudioPlayer::instance().set_platform_bridge(
        [](const std::string& stream_url, const MediaMetadata& meta) {
            LinuxAudioEngine::instance().load(stream_url, meta.duration_sec, meta.user_agent);
        },
        [](bool playing) {
            LinuxAudioEngine::instance().set_playing(playing);
        },
        [](float seek_sec) {
            LinuxAudioEngine::instance().seek(seek_sec);
        },
        [](const MediaMetadata&, const PlaybackState&) {
            // Optional MPRIS integration
        });
}
} // namespace

WindowServerKind detect_native_window_server() {
    if (const char* xdg = std::getenv("XDG_SESSION_TYPE"); xdg && std::string(xdg) == "wayland") {
        return WindowServerKind::Wayland;
    }
    if (const char* wd = std::getenv("WAYLAND_DISPLAY"); wd && *wd) {
        return WindowServerKind::Wayland;
    }
    return WindowServerKind::X11;
}

void init_native_desktop_bridges() {
    init_linux_native_bridges_once();
}

NativeWindow extract_native_window_handle(GLFWwindow* win) {
    init_linux_native_bridges_once();
    NativeWindow nw{};
    if (!win) return nw;
    nw.backend_handle = static_cast<void*>(win);

#if defined(GLFW_PLATFORM_WAYLAND)
    int plat = glfwGetPlatform();
    if (plat == GLFW_PLATFORM_WAYLAND) {
        nw.type = NativeWindowHandleType::Wayland;
#  if defined(GLFW_EXPOSE_NATIVE_WAYLAND)
        nw.native_display = static_cast<void*>(glfwGetWaylandDisplay());
        nw.native_window = static_cast<void*>(glfwGetWaylandWindow(win));
#  endif
        return nw;
    }
#endif

    nw.type = NativeWindowHandleType::X11;
#if defined(GLFW_EXPOSE_NATIVE_X11)
    nw.native_display = static_cast<void*>(glfwGetX11Display());
    nw.native_window = reinterpret_cast<void*>(static_cast<uintptr_t>(glfwGetX11Window(win)));
#endif
    return nw;
}

void apply_native_window_decorations(GLFWwindow*, bool) {
    // Compositor/window manager handles native decorations on X11/Wayland
}

Status start_native_window_drag(GLFWwindow*) {
    return Status::Unsupported("Native window drag is compositor-managed on Linux");
}

} // namespace pixelzero::platform

#endif // __linux__ && !__ANDROID__ && PIXELZERO_HAS_GLFW
