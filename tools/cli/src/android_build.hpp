// PixelZero CLI — Android build pipeline.
//
// Turns an app project (app.toml + CMakeLists.txt + android/) into signed APKs:
//   1. CMake + Ninja + NDK toolchain native build for every ABI
//   2. aapt2 (resources + R.java) -> javac -> d8 (classes.dex)
//   3. per-ABI native library strip, ZIP assembly, zipalign, apksigner
//
// With split_per_abi=true one APK is emitted per ABI; otherwise a single
// universal APK containing all ABIs is emitted.
#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <regex>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace pixelzero_cli {

namespace fs = std::filesystem;

inline std::string env_str(const char* name) {
    const char* v = std::getenv(name);
    return v ? std::string(v) : std::string();
}

inline void set_env_str(const char* name, const std::string& value) {
#if defined(_WIN32)
    _putenv_s(name, value.c_str());
#else
    setenv(name, value.c_str(), 1);
#endif
}

inline std::string qpath(const fs::path& p) { return "\"" + p.generic_string() + "\""; }
inline std::string qstr(const std::string& s) { return "\"" + s + "\""; }

inline int run_shell(const std::string& cmd) {
#if defined(_WIN32)
    // cmd.exe /c strips the first and last quote when a command starts with a
    // quoted executable path; wrapping the whole command protects paths with spaces.
    return std::system(("\"" + cmd + "\"").c_str());
#else
    return std::system(cmd.c_str());
#endif
}

inline std::string find_in_path(const std::string& exe) {
#if defined(_WIN32)
    std::string cmd = "where " + exe + " 2>nul";
    FILE* pipe = _popen(cmd.c_str(), "r");
#else
    std::string cmd = "command -v " + exe + " 2>/dev/null";
    FILE* pipe = popen(cmd.c_str(), "r");
#endif
    if (!pipe) return {};
    std::string out;
    char buf[512];
    while (std::fgets(buf, sizeof(buf), pipe)) out += buf;
#if defined(_WIN32)
    _pclose(pipe);
#else
    pclose(pipe);
#endif
    if (auto nl = out.find('\n'); nl != std::string::npos) out.resize(nl);
    while (!out.empty() && (out.back() == '\r' || out.back() == '\n' || out.back() == ' ')) out.pop_back();
    return out;
}

inline fs::path with_exe(const fs::path& dir, const std::string& stem) {
    std::error_code ec;
#if defined(_WIN32)
    fs::path exe = dir / (stem + ".exe");
    if (fs::exists(exe, ec)) return exe;
#endif
    fs::path plain = dir / stem;
    if (fs::exists(plain, ec)) return plain;
    return {};
}

inline std::string read_file_text(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

inline std::string regex_first(const std::string& text, const std::string& pattern) {
    std::smatch m;
    std::regex re(pattern);
    if (std::regex_search(text, m, re) && m.size() > 1) return m[1].str();
    return {};
}

inline std::vector<int> numeric_key(const std::string& s) {
    std::vector<int> parts;
    int cur = -1;
    for (char c : s) {
        if (std::isdigit(static_cast<unsigned char>(c))) {
            if (cur < 0) cur = 0;
            cur = cur * 10 + (c - '0');
        } else if (cur >= 0) {
            parts.push_back(cur);
            cur = -1;
        }
    }
    if (cur >= 0) parts.push_back(cur);
    return parts;
}

inline bool key_greater(const std::vector<int>& a, const std::vector<int>& b) {
    return std::lexicographical_compare(b.begin(), b.end(), a.begin(), a.end());
}

template <typename Pred>
fs::path best_dir(const fs::path& parent, Pred valid) {
    fs::path best;
    std::vector<int> best_key;
    std::error_code ec;
    if (!fs::exists(parent, ec)) return best;
    for (const auto& e : fs::directory_iterator(parent, ec)) {
        std::error_code dir_ec;
        if (!e.is_directory(dir_ec) || !valid(e.path())) continue;
        auto k = numeric_key(e.path().filename().string());
        if (best.empty() || key_greater(k, best_key)) {
            best = e.path();
            best_key = std::move(k);
        }
    }
    return best;
}

inline fs::path find_android_sdk() {
    std::vector<fs::path> candidates;
    for (const char* name : {"ANDROID_HOME", "ANDROID_SDK_ROOT"}) {
        std::string v = env_str(name);
        if (!v.empty()) candidates.emplace_back(v);
    }
    std::string local_app_data = env_str("LOCALAPPDATA");
    std::string home = env_str("USERPROFILE").empty() ? env_str("HOME") : env_str("USERPROFILE");
#if defined(_WIN32)
    if (!local_app_data.empty()) candidates.emplace_back(fs::path(local_app_data) / "Android" / "Sdk");
#endif
    if (!home.empty()) {
        candidates.emplace_back(fs::path(home) / "Android" / "Sdk");
        candidates.emplace_back(fs::path(home) / "Library" / "Android" / "sdk");
    }
    for (const auto& c : candidates) {
        std::error_code ec;
        if (fs::exists(c / "build-tools", ec) && fs::exists(c / "platforms", ec)) return c;
    }
    return {};
}

inline fs::path find_java_home() {
    std::vector<fs::path> candidates;
    std::string java_home = env_str("JAVA_HOME");
    if (!java_home.empty()) candidates.emplace_back(java_home);
#if defined(_WIN32)
    candidates.emplace_back("C:/Program Files/Android/Android Studio/jbr");
    std::string local_app_data = env_str("LOCALAPPDATA");
    if (!local_app_data.empty()) candidates.emplace_back(fs::path(local_app_data) / "Programs" / "Android Studio" / "jbr");
#elif defined(__APPLE__)
    candidates.emplace_back("/Applications/Android Studio.app/Contents/jbr/Contents/Home");
#else
    candidates.emplace_back("/opt/android-studio/jbr");
#endif
    std::string javac = find_in_path("javac");
    if (!javac.empty()) candidates.emplace_back(fs::path(javac).parent_path().parent_path());
    for (const auto& c : candidates) {
        if (!with_exe(c / "bin", "javac").empty() && !with_exe(c / "bin", "java").empty()) return c;
    }
    return {};
}

struct AndroidTools {
    fs::path sdk_root;
    fs::path build_tools;
    fs::path platform_jar;
    fs::path ndk;
    fs::path ninja;
    fs::path java_home;
    fs::path java_exe;
    fs::path javac_exe;
    fs::path keytool_exe;
    fs::path d8_jar;
    fs::path apksigner_jar;
    fs::path aapt2;
    fs::path zipalign;
    fs::path strip;
    bool ok = false;
    std::string error;
};

inline AndroidTools discover_android_tools(const fs::path& sdk_repo_root, int target_sdk) {
    AndroidTools t;
    t.sdk_root = find_android_sdk();
    if (t.sdk_root.empty()) {
        t.error = "Android SDK not found (set ANDROID_HOME or install it via Android Studio).";
        return t;
    }

    t.build_tools = best_dir(t.sdk_root / "build-tools", [](const fs::path& d) {
        return !with_exe(d, "aapt2").empty() && !with_exe(d, "zipalign").empty() &&
               fs::exists(d / "lib" / "d8.jar") && fs::exists(d / "lib" / "apksigner.jar");
    });
    if (t.build_tools.empty()) {
        t.error = "Android build-tools not found in " + t.sdk_root.generic_string();
        return t;
    }
    t.aapt2 = with_exe(t.build_tools, "aapt2");
    t.zipalign = with_exe(t.build_tools, "zipalign");
    t.d8_jar = t.build_tools / "lib" / "d8.jar";
    t.apksigner_jar = t.build_tools / "lib" / "apksigner.jar";

    if (target_sdk > 0) {
        fs::path pj = t.sdk_root / "platforms" / ("android-" + std::to_string(target_sdk)) / "android.jar";
        if (fs::exists(pj)) t.platform_jar = pj;
    }
    if (t.platform_jar.empty()) {
        fs::path plat = best_dir(t.sdk_root / "platforms", [](const fs::path& d) {
            return fs::exists(d / "android.jar");
        });
        if (!plat.empty()) t.platform_jar = plat / "android.jar";
    }
    if (t.platform_jar.empty()) {
        t.error = "Android platform android.jar not found (install platforms;android-" + std::to_string(target_sdk) + ").";
        return t;
    }

    // NDK: env overrides, then newest SDK NDK, then bundled locations.
    std::vector<fs::path> ndk_candidates;
    for (const char* name : {"ANDROID_NDK_HOME", "ANDROID_NDK_ROOT"}) {
        std::string v = env_str(name);
        if (!v.empty()) ndk_candidates.emplace_back(v);
    }
    {
        std::vector<fs::path> sdk_ndks;
        std::error_code ec;
        if (fs::exists(t.sdk_root / "ndk", ec)) {
            for (const auto& e : fs::directory_iterator(t.sdk_root / "ndk", ec)) {
                std::error_code dir_ec;
                if (e.is_directory(dir_ec)) sdk_ndks.push_back(e.path());
            }
        }
        std::sort(sdk_ndks.begin(), sdk_ndks.end(), [](const fs::path& a, const fs::path& b) {
            return key_greater(numeric_key(a.filename().string()), numeric_key(b.filename().string()));
        });
        ndk_candidates.insert(ndk_candidates.end(), sdk_ndks.begin(), sdk_ndks.end());
    }
    ndk_candidates.push_back(t.sdk_root / "ndk-bundle");
    ndk_candidates.push_back(sdk_repo_root / ".resources" / "android-ndk");
    ndk_candidates.push_back(sdk_repo_root / "vendor" / "ndk");
    for (const auto& c : ndk_candidates) {
        if (fs::exists(c / "toolchains" / "llvm" / "prebuilt")) {
            t.ndk = c;
            break;
        }
    }
    if (t.ndk.empty()) {
        t.error = "Android NDK not found (install an NDK under <sdk>/ndk or set ANDROID_NDK_HOME).";
        return t;
    }
    {
        std::error_code ec;
        for (const auto& e : fs::directory_iterator(t.ndk / "toolchains" / "llvm" / "prebuilt", ec)) {
            fs::path strip = with_exe(e.path() / "bin", "llvm-strip");
            if (!strip.empty()) { t.strip = strip; break; }
        }
    }

    t.java_home = find_java_home();
    if (t.java_home.empty()) {
        t.error = "JDK not found (set JAVA_HOME or install Android Studio).";
        return t;
    }
    t.java_exe = with_exe(t.java_home / "bin", "java");
    t.javac_exe = with_exe(t.java_home / "bin", "javac");
    t.keytool_exe = with_exe(t.java_home / "bin", "keytool");
    if (t.keytool_exe.empty()) {
        t.error = "keytool not found in JDK at " + t.java_home.generic_string();
        return t;
    }

    std::string ninja = find_in_path("ninja");
    if (!ninja.empty()) t.ninja = ninja;
    else {
        fs::path cmake_pkg = best_dir(t.sdk_root / "cmake", [](const fs::path& d) {
            return !with_exe(d / "bin", "ninja").empty();
        });
        if (!cmake_pkg.empty()) t.ninja = with_exe(cmake_pkg / "bin", "ninja");
    }
    if (t.ninja.empty()) {
        t.error = "Ninja not found (install ninja or the Android SDK cmake package).";
        return t;
    }

    t.ok = true;
    return t;
}

// ---- Minimal ZIP writer (copies aapt2's compressed entries verbatim) ----
inline uint32_t crc32_bytes(const uint8_t* data, size_t len) {
    static uint32_t table[256];
    static bool init = false;
    if (!init) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            table[i] = c;
        }
        init = true;
    }
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

inline uint16_t rd16(const std::vector<uint8_t>& b, size_t o) {
    return static_cast<uint16_t>(uint16_t(b[o]) | (uint16_t(b[o + 1]) << 8));
}

inline uint32_t rd32(const std::vector<uint8_t>& b, size_t o) {
    return uint32_t(b[o]) | (uint32_t(b[o + 1]) << 8) | (uint32_t(b[o + 2]) << 16) | (uint32_t(b[o + 3]) << 24);
}

inline void wr16(std::ofstream& out, uint16_t v) {
    char b[2] = {static_cast<char>(v & 0xFF), static_cast<char>((v >> 8) & 0xFF)};
    out.write(b, 2);
}

inline void wr32(std::ofstream& out, uint32_t v) {
    char b[4] = {static_cast<char>(v & 0xFF), static_cast<char>((v >> 8) & 0xFF),
                 static_cast<char>((v >> 16) & 0xFF), static_cast<char>((v >> 24) & 0xFF)};
    out.write(b, 4);
}

struct ZipRec {
    std::string name;
    uint16_t method = 0;
    uint16_t mtime = 0;
    uint16_t mdate = 0;
    uint32_t crc = 0;
    uint32_t comp_size = 0;
    uint32_t uncomp_size = 0;
    uint32_t offset = 0;
};

inline bool write_apk_zip(const fs::path& base_apk, const std::vector<std::pair<std::string, fs::path>>& extras,
                          const fs::path& out_apk) {
    std::ifstream in(base_apk, std::ios::binary);
    if (!in) return false;
    std::vector<uint8_t> base((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (base.size() < 22) return false;

    // Locate End Of Central Directory record.
    size_t eocd = std::string::npos;
    size_t min_pos = base.size() > 65557 ? base.size() - 65557 : 0;
    for (size_t i = base.size() - 22 + 1; i-- > min_pos;) {
        if (rd32(base, i) == 0x06054b50u) { eocd = i; break; }
    }
    if (eocd == std::string::npos) return false;
    uint16_t count = rd16(base, eocd + 10);
    uint32_t cd_off = rd32(base, eocd + 16);
    if (cd_off > base.size()) return false;

    std::ofstream out(out_apk, std::ios::binary | std::ios::trunc);
    if (!out) return false;

    std::vector<ZipRec> recs;
    size_t p = cd_off;
    for (uint16_t i = 0; i < count; ++i) {
        if (p + 46 > base.size() || rd32(base, p) != 0x02014b50u) return false;
        ZipRec r;
        r.method = rd16(base, p + 10);
        r.mtime = rd16(base, p + 12);
        r.mdate = rd16(base, p + 14);
        r.crc = rd32(base, p + 16);
        r.comp_size = rd32(base, p + 20);
        r.uncomp_size = rd32(base, p + 24);
        uint16_t nlen = rd16(base, p + 28), elen = rd16(base, p + 30), clen = rd16(base, p + 32);
        uint32_t lho = rd32(base, p + 42);
        if (p + 46 + nlen + elen + clen > base.size()) return false;
        r.name.assign(reinterpret_cast<const char*>(&base[p + 46]), nlen);
        p += 46 + nlen + elen + clen;

        if (size_t(lho) + 30 > base.size() || rd32(base, lho) != 0x04034b50u) return false;
        uint16_t lnlen = rd16(base, lho + 26), lelen = rd16(base, lho + 28);
        size_t data_off = size_t(lho) + 30 + lnlen + lelen;
        if (data_off + r.comp_size > base.size()) return false;

        r.offset = static_cast<uint32_t>(out.tellp());
        wr32(out, 0x04034b50u);
        wr16(out, 20);
        wr16(out, 0);
        wr16(out, r.method);
        wr16(out, r.mtime);
        wr16(out, r.mdate);
        wr32(out, r.crc);
        wr32(out, r.comp_size);
        wr32(out, r.uncomp_size);
        wr16(out, static_cast<uint16_t>(r.name.size()));
        wr16(out, 0);
        out.write(r.name.data(), static_cast<std::streamsize>(r.name.size()));
        out.write(reinterpret_cast<const char*>(&base[data_off]), r.comp_size);
        recs.push_back(std::move(r));
    }

    // Append entries stored uncompressed (classes.dex + native libraries).
    for (const auto& [name, path] : extras) {
        std::ifstream f(path, std::ios::binary);
        if (!f) return false;
        std::vector<uint8_t> data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        ZipRec r;
        r.name = name;
        r.method = 0;
        r.mtime = 0;
        r.mdate = 0x0021; // 1980-01-01
        r.crc = crc32_bytes(data.data(), data.size());
        r.comp_size = r.uncomp_size = static_cast<uint32_t>(data.size());
        r.offset = static_cast<uint32_t>(out.tellp());
        wr32(out, 0x04034b50u);
        wr16(out, 20);
        wr16(out, 0);
        wr16(out, 0);
        wr16(out, r.mtime);
        wr16(out, r.mdate);
        wr32(out, r.crc);
        wr32(out, r.comp_size);
        wr32(out, r.uncomp_size);
        wr16(out, static_cast<uint16_t>(r.name.size()));
        wr16(out, 0);
        out.write(r.name.data(), static_cast<std::streamsize>(r.name.size()));
        out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
        recs.push_back(std::move(r));
    }

    uint32_t cd_start = static_cast<uint32_t>(out.tellp());
    for (const auto& r : recs) {
        wr32(out, 0x02014b50u);
        wr16(out, 20);
        wr16(out, 20);
        wr16(out, 0);
        wr16(out, r.method);
        wr16(out, r.mtime);
        wr16(out, r.mdate);
        wr32(out, r.crc);
        wr32(out, r.comp_size);
        wr32(out, r.uncomp_size);
        wr16(out, static_cast<uint16_t>(r.name.size()));
        wr16(out, 0);
        wr16(out, 0);
        wr16(out, 0);
        wr16(out, 0);
        wr32(out, 0);
        wr32(out, r.offset);
        out.write(r.name.data(), static_cast<std::streamsize>(r.name.size()));
    }
    uint32_t cd_size = static_cast<uint32_t>(out.tellp()) - cd_start;
    wr32(out, 0x06054b50u);
    wr16(out, 0);
    wr16(out, 0);
    wr16(out, static_cast<uint16_t>(recs.size()));
    wr16(out, static_cast<uint16_t>(recs.size()));
    wr32(out, cd_size);
    wr32(out, cd_start);
    wr16(out, 0);
    return static_cast<bool>(out);
}

struct KeystoreInfo {
    fs::path path;
    std::string pass;
    std::string alias;
    bool ok = false;
};

inline KeystoreInfo resolve_keystore(const AndroidTools& tools, bool is_release) {
    KeystoreInfo k;
    std::string env_ks = env_str("PIXELZERO_KEYSTORE");
    if (!env_ks.empty()) {
        k.path = env_ks;
        k.pass = env_str("PIXELZERO_KEYSTORE_PASS");
        if (k.pass.empty()) k.pass = "android";
        k.alias = env_str("PIXELZERO_KEY_ALIAS");
        if (k.alias.empty()) k.alias = is_release ? "pixelzero" : "androiddebugkey";
        k.ok = fs::exists(k.path);
        if (!k.ok) std::cerr << "Error: PIXELZERO_KEYSTORE not found: " << k.path.string() << "\n";
        return k;
    }
    std::string home = env_str("USERPROFILE").empty() ? env_str("HOME") : env_str("USERPROFILE");
    if (!is_release) {
        fs::path dbg = fs::path(home) / ".android" / "debug.keystore";
        if (fs::exists(dbg)) {
            k.path = dbg;
            k.pass = "android";
            k.alias = "androiddebugkey";
            k.ok = true;
            return k;
        }
    }
    fs::path kdir = fs::path(home) / ".pixelzero";
    std::error_code ec;
    fs::create_directories(kdir, ec);
    k.path = kdir / (is_release ? "release.keystore" : "debug.keystore");
    k.pass = "pixelzero";
    k.alias = is_release ? "pixelzero" : "androiddebugkey";
    if (!fs::exists(k.path, ec)) {
        std::cerr << "[pixelzero build] No keystore configured; generating local "
                  << (is_release ? "release" : "debug") << " keystore at " << k.path.generic_string()
                  << "\n  (override with PIXELZERO_KEYSTORE / PIXELZERO_KEYSTORE_PASS / PIXELZERO_KEY_ALIAS)\n";
        std::ostringstream cmd;
        cmd << qpath(tools.keytool_exe) << " -genkeypair -keystore " << qpath(k.path)
            << " -storepass " << k.pass << " -alias " << k.alias
            << " -keyalg RSA -keysize 2048 -validity 10000"
            << " -dname \"CN=PixelZero, OU=Mobile, O=PixelZero, C=US\"";
        if (run_shell(cmd.str().c_str()) != 0) {
            std::cerr << "Error: keytool failed to generate keystore.\n";
            return k;
        }
    }
    k.ok = fs::exists(k.path, ec);
    return k;
}

inline std::string slugify(const std::string& s) {
    std::string out;
    for (char c : s) {
        unsigned char uc = static_cast<unsigned char>(c);
        if (std::isalnum(uc)) out.push_back(static_cast<char>(std::tolower(uc)));
        else if (!out.empty() && out.back() != '-') out.push_back('-');
    }
    while (!out.empty() && out.back() == '-') out.pop_back();
    return out.empty() ? std::string("app") : out;
}

inline int build_android(const fs::path& sdk_root, bool is_release, bool split_per_abi, bool release_bundle,
                         const std::string& out_arg) {
    const fs::path app_dir = fs::current_path();
    const fs::path manifest_path = app_dir / "android" / "AndroidManifest.xml";
    const fs::path res_dir = app_dir / "android" / "res";
    const fs::path java_dir = app_dir / "android" / "java";
    const fs::path app_cmake = app_dir / "CMakeLists.txt";
    if (!fs::exists(manifest_path) || !fs::exists(app_cmake)) {
        std::cerr << "Error: no Android app project found in " << app_dir.string()
                  << " (expected CMakeLists.txt and android/AndroidManifest.xml).\n";
        return 1;
    }
    if (release_bundle) {
        std::cerr << "[pixelzero build] Note: --releaseBundle (AAB) is not implemented yet; producing APK(s) instead.\n";
    }

    const std::string manifest_text = read_file_text(manifest_path);
    int min_sdk = std::atoi(regex_first(manifest_text, "minSdkVersion\\s*=\\s*\"(\\d+)\"").c_str());
    if (min_sdk <= 0) min_sdk = 28;
    int target_sdk = std::atoi(regex_first(manifest_text, "targetSdkVersion\\s*=\\s*\"(\\d+)\"").c_str());
    if (target_sdk <= 0) target_sdk = 36;
    std::string version_name = regex_first(manifest_text, "versionName\\s*=\\s*\"([^\"]+)\"");
    if (version_name.empty()) version_name = "1.0.0";

    std::string app_name = "App";
    const fs::path toml_path = app_dir / "app.toml";
    if (fs::exists(toml_path)) {
        const std::string toml = read_file_text(toml_path);
        std::string n = regex_first(toml, "name\\s*=\\s*\"([^\"]+)\"");
        if (!n.empty()) app_name = n;
        std::string v = regex_first(toml, "version\\s*=\\s*\"([^\"]+)\"");
        if (!v.empty()) version_name = v;
    }
    const std::string slug = slugify(app_name);
    std::string target = regex_first(read_file_text(app_cmake), "pixelzero_add_app\\s*\\(\\s*([A-Za-z0-9_\\-]+)");
    if (target.empty()) target = "app";

    AndroidTools tools = discover_android_tools(sdk_root, target_sdk);
    if (!tools.ok) {
        std::cerr << "Error: " << tools.error << "\n";
        return 1;
    }
    set_env_str("ANDROID_HOME", tools.sdk_root.generic_string());
    set_env_str("ANDROID_SDK_ROOT", tools.sdk_root.generic_string());
    set_env_str("ANDROID_NDK_HOME", tools.ndk.generic_string());
    set_env_str("JAVA_HOME", tools.java_home.generic_string());

    const std::string build_type = is_release ? "Release" : "Debug";
    const std::string mode = is_release ? "release" : "debug";
    const std::vector<std::string> all_abis = {"arm64-v8a", "armeabi-v7a", "x86_64", "x86"};
    const fs::path toolchain = sdk_root / "toolchains" / "android-clang.cmake";
    std::string cmake_bin = find_in_path("cmake");
    if (cmake_bin.empty()) cmake_bin = "cmake";

    std::cout << "[pixelzero build] app=" << app_name << " (" << target << ") platform=android mode=" << build_type
              << (split_per_abi ? " split-per-abi=true" : " universal=true") << "\n"
              << "  SDK:         " << tools.sdk_root.generic_string() << "\n"
              << "  Build-tools: " << tools.build_tools.filename().generic_string() << "\n"
              << "  Platform:    " << tools.platform_jar.parent_path().filename().generic_string() << "\n"
              << "  NDK:         " << tools.ndk.filename().generic_string() << "\n"
              << "  Java:        " << tools.java_home.generic_string() << "\n";

    // 1) Native libraries per ABI.
    std::map<std::string, fs::path> libs;
    for (const auto& abi : all_abis) {
        fs::path bdir = app_dir / "build" / ("android-" + abi + "-" + mode);
        std::cout << "\n[1/3] Native build (" << abi << ")\n";
        std::ostringstream cfg;
        cfg << qstr(cmake_bin) << " -S " << qpath(app_dir) << " -B " << qpath(bdir) << " -G Ninja"
            << " -DCMAKE_MAKE_PROGRAM=" << qpath(tools.ninja)
            << " -DCMAKE_TOOLCHAIN_FILE=" << qpath(toolchain)
            << " -DPIXELZERO_ANDROID_ABI=" << abi
            << " -DCMAKE_BUILD_TYPE=" << build_type;
        int rc = run_shell(cfg.str().c_str());
        if (rc != 0) {
            std::cerr << "Error: CMake configure failed for " << abi << "\n";
            return rc;
        }
        std::string bcmd = qstr(cmake_bin) + " --build " + qpath(bdir) + " --parallel";
        rc = run_shell(bcmd.c_str());
        if (rc != 0) {
            std::cerr << "Error: native build failed for " << abi << "\n";
            return rc;
        }
        fs::path lib = bdir / ("lib" + target + ".so");
        std::error_code ec;
        if (!fs::exists(lib, ec)) {
            for (const auto& e : fs::directory_iterator(bdir, ec)) {
                std::error_code file_ec;
                if (e.is_regular_file(file_ec) && e.path().extension() == ".so") { lib = e.path(); break; }
            }
        }
        if (!fs::exists(lib, ec)) {
            std::cerr << "Error: could not find built lib" << target << ".so for " << abi << "\n";
            return 1;
        }
        libs[abi] = lib;
    }

    // 2) Resources, Java and DEX (shared by all APKs).
    std::cout << "\n[2/3] Packaging resources / Java / DEX\n";
    fs::path staging = app_dir / "build" / "android-package";
    std::error_code ec;
    fs::remove_all(staging, ec);
    fs::create_directories(staging / "gen", ec);
    fs::create_directories(staging / "classes", ec);
    fs::create_directories(staging / "dex", ec);

    fs::path res_zip = staging / "res.zip";
    fs::path base_apk = staging / "base.apk";
    {
        std::string cmd = qpath(tools.aapt2) + " compile --dir " + qpath(res_dir) + " -o " + qpath(res_zip);
        int rc = run_shell(cmd.c_str());
        if (rc != 0) { std::cerr << "Error: aapt2 compile failed.\n"; return rc; }
    }
    {
        std::string cmd = qpath(tools.aapt2) + " link -o " + qpath(base_apk) + " -I " + qpath(tools.platform_jar) +
                          " --manifest " + qpath(manifest_path) + " --java " + qpath(staging / "gen") +
                          " --min-sdk-version " + std::to_string(min_sdk) +
                          " --target-sdk-version " + std::to_string(target_sdk) +
                          " --auto-add-overlay " + qpath(res_zip);
        int rc = run_shell(cmd.c_str());
        if (rc != 0) { std::cerr << "Error: aapt2 link failed.\n"; return rc; }
    }

    std::vector<fs::path> java_files;
    std::vector<std::string> seen_java_rel;
    auto add_java_root = [&](const fs::path& root) {
        std::error_code dir_ec;
        if (!fs::exists(root, dir_ec)) return;
        for (const auto& e : fs::recursive_directory_iterator(root, dir_ec)) {
            std::error_code file_ec;
            if (!e.is_regular_file(file_ec) || e.path().extension() != ".java") continue;
            std::string rel = fs::relative(e.path(), root, file_ec).generic_string();
            if (std::find(seen_java_rel.begin(), seen_java_rel.end(), rel) != seen_java_rel.end()) continue;
            seen_java_rel.push_back(std::move(rel));
            java_files.push_back(e.path());
        }
    };
    // Canonical Pixel0 SDK bridge classes (com/pixelzero/bridge/*) always take precedence so apps
    // never shadow updated SDK JNI bridges with stale local copies; app-specific Java follows.
    add_java_root(sdk_root / "packages" / "foundation" / "android" / "java");
    add_java_root(java_dir);
    add_java_root(staging / "gen");
    if (!java_files.empty()) {
        std::ostringstream cmd;
        cmd << qpath(tools.javac_exe) << " -source 11 -target 11 -Xlint:-options -encoding UTF-8 -classpath "
            << qpath(tools.platform_jar) << " -d " << qpath(staging / "classes");
        for (const auto& f : java_files) cmd << " " << qpath(f);
        int rc = run_shell(cmd.str().c_str());
        if (rc != 0) { std::cerr << "Error: javac failed.\n"; return rc; }
    }

    std::vector<fs::path> class_files;
    for (const auto& e : fs::recursive_directory_iterator(staging / "classes")) {
        std::error_code file_ec;
        if (e.is_regular_file(file_ec) && e.path().extension() == ".class") class_files.push_back(e.path());
    }
    bool has_dex = false;
    if (!class_files.empty()) {
        std::ostringstream cmd;
        cmd << qpath(tools.java_exe) << " -Xmx1024M -Xss1m -cp " << qpath(tools.d8_jar)
            << " com.android.tools.r8.D8 " << (is_release ? "--release " : "--debug ")
            << "--min-api " << min_sdk << " --lib " << qpath(tools.platform_jar)
            << " --output " << qpath(staging / "dex");
        for (const auto& f : class_files) cmd << " " << qpath(f);
        int rc = run_shell(cmd.str().c_str());
        if (rc != 0) { std::cerr << "Error: d8 dexing failed.\n"; return rc; }
        has_dex = fs::exists(staging / "dex" / "classes.dex");
    }

    // 3) Assemble, align and sign APK(s) into builds/<debug|release>/android/.
    fs::path out_dir = out_arg.empty() ? (app_dir / "builds" / mode / "android") : fs::path(out_arg);
    if (out_dir.is_relative()) out_dir = app_dir / out_dir;
    fs::create_directories(out_dir, ec);

    KeystoreInfo ks = resolve_keystore(tools, is_release);
    if (!ks.ok) { std::cerr << "Error: could not prepare signing keystore.\n"; return 1; }

    auto package_apk = [&](const std::string& label, const std::vector<std::string>& abis) -> int {
        fs::path work = staging / ("apk-" + label);
        fs::create_directories(work, ec);
        std::vector<std::pair<std::string, fs::path>> extras;
        if (has_dex) extras.emplace_back("classes.dex", staging / "dex" / "classes.dex");
        for (const auto& abi : abis) {
            fs::path src = libs.at(abi);
            fs::path dst = work / "lib" / abi / ("lib" + target + ".so");
            fs::create_directories(dst.parent_path(), ec);
            ec.clear();
            fs::copy_file(src, dst, fs::copy_options::overwrite_existing, ec);
            if (ec) { std::cerr << "Error: failed to copy " << src.string() << "\n"; return 1; }
            if (is_release && !tools.strip.empty()) {
                std::string scmd = qpath(tools.strip) + " --strip-unneeded " + qpath(dst);
                if (run_shell(scmd.c_str()) != 0) {
                    std::cerr << "Warning: llvm-strip failed for " << abi << "\n";
                }
            }
            extras.emplace_back("lib/" + abi + "/lib" + target + ".so", dst);
        }
        fs::path unaligned = work / "unaligned.apk";
        if (!write_apk_zip(base_apk, extras, unaligned)) {
            std::cerr << "Error: failed to assemble APK zip.\n";
            return 1;
        }
        fs::path aligned = work / "aligned.apk";
        {
            std::string cmd = qpath(tools.zipalign) + " -f -p 4 " + qpath(unaligned) + " " + qpath(aligned);
            int rc = run_shell(cmd.c_str());
            if (rc != 0) { std::cerr << "Error: zipalign failed.\n"; return rc; }
        }
        fs::path final_apk = out_dir / (slug + "-" + version_name + "-" + label + "-" + mode + ".apk");
        {
            std::ostringstream cmd;
            cmd << qpath(tools.java_exe) << " -Xmx1024M -Xss1m -jar " << qpath(tools.apksigner_jar) << " sign"
                << " --ks " << qpath(ks.path)
                << " --ks-pass pass:" << ks.pass
                << " --key-pass pass:" << ks.pass
                << " --ks-key-alias " << ks.alias
                << " --v4-signing-enabled false"
                << " --out " << qpath(final_apk) << " " << qpath(aligned);
            int rc = run_shell(cmd.str().c_str());
            if (rc != 0) { std::cerr << "Error: apksigner failed for " << label << "\n"; return rc; }
        }
        std::error_code sz_ec;
        auto sz = fs::file_size(final_apk, sz_ec);
        std::cout << "  [" << label << "] " << final_apk.filename().generic_string() << " ("
                  << (sz / 1048576) << "." << ((sz % 1048576) * 10 / 1048576) << " MB)\n";
        return 0;
    };

    std::cout << "\n[3/3] Signing APK(s)\n";
    if (split_per_abi) {
        for (const auto& abi : all_abis) {
            int rc = package_apk(abi, {abi});
            if (rc != 0) return rc;
        }
    } else {
        int rc = package_apk("universal", all_abis);
        if (rc != 0) return rc;
    }
    std::cout << "\n[pixelzero build] Done. Output: " << out_dir.generic_string() << "\n";
    return 0;
}

} // namespace pixelzero_cli
