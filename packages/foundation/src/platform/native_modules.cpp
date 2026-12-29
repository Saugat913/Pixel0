#include "pixelzero/foundation/platform/native_modules.hpp"
#include "pixelzero/foundation/assets/cache_manager.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>
#include <unordered_map>

#if defined(__APPLE__)
#  include <TargetConditionals.h>
#endif

#if defined(_WIN32)
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <winsock2.h>
#  include <ws2tcpip.h>
#  include <iphlpapi.h>
#  include <shellapi.h>
#else
#  include <arpa/inet.h>
#  include <ifaddrs.h>
#  include <net/if.h>
#  include <netinet/in.h>
#  include <sys/socket.h>
#  include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace pixelzero::native {

namespace {

std::mutex g_native_mu;

Camera::Backend g_camera{};
Microphone::Backend g_mic{};
Location::Backend g_location{};
Notifications::Backend g_notifs{};
Vibration::Backend g_vib{};
Sensors::Backend g_sensors{};
SecureStorage::Backend g_secure{};
FilePicker::Backend g_file_picker{};
Clipboard::Backend g_clipboard{};
Permissions::Backend g_perms{};
Share::Backend g_share{};
Nfc::Backend g_nfc{};
WiFi::Backend g_wifi{};
Bluetooth::Backend g_bt{};
Mdns::Backend g_mdns{};
std::function<DeviceInfoData()> g_device_info_fn{};
std::function<ConnectivityType()> g_conn_fn{};
std::function<Status(const std::string&)> g_url_fn{};
std::function<Status(const std::string&)> g_fs_open_fn{};
std::function<Status(const std::string&)> g_fs_reveal_fn{};
std::function<SystemThemeMode()> g_theme_fn{};

// Preferences in-memory + persistent TSV store
std::string g_prefs_path;
std::unordered_map<std::string, std::string> g_prefs_map;
bool g_prefs_loaded = false;

std::string default_prefs_path_locked() {
    if (!g_prefs_path.empty()) return g_prefs_path;
    std::error_code ec;
    auto dir = fs::path(FileSystem::app_data_dir()) / "prefs";
    fs::create_directories(dir, ec);
    g_prefs_path = (dir / "preferences.tsv").generic_string();
    return g_prefs_path;
}

void load_prefs_locked() {
    if (g_prefs_loaded) return;
    g_prefs_loaded = true;
    std::ifstream ifs(default_prefs_path_locked());
    if (!ifs) return;
    std::string line;
    while (std::getline(ifs, line)) {
        auto tab = line.find('\t');
        if (tab != std::string::npos) {
            g_prefs_map[line.substr(0, tab)] = line.substr(tab + 1);
        }
    }
}

Status save_prefs_locked() {
    std::ofstream ofs(default_prefs_path_locked(), std::ios::binary | std::ios::trunc);
    if (!ofs) return Status::Internal("Failed to persist preferences");
    for (const auto& [k, v] : g_prefs_map) {
        ofs << k << '\t' << v << '\n';
    }
    return ofs.good() ? Status::Ok() : Status::Internal("Failed writing preferences");
}

// Listeners & state
std::atomic<uint64_t> g_next_token{1};
LifecycleEvent g_lifecycle_state = LifecycleEvent::Launch;
std::unordered_map<uint64_t, AppLifecycle::Callback> g_lifecycle_listeners;
std::unordered_map<uint64_t, NetworkConnectivity::Listener> g_conn_listeners;
std::unordered_map<uint64_t, DeepLinks::Callback> g_deeplink_listeners;
std::optional<std::string> g_initial_deeplink;
std::unordered_map<uint64_t, Share::IncomingFilesCallback> g_incoming_files_listeners;
std::vector<std::string> g_initial_incoming_files;
std::unordered_map<uint64_t, SystemTheme::Listener> g_theme_listeners;
AppInfoData g_app_info{"Pixel0App", "com.pixelzero.app", "1.0.0", 1};
std::string g_fs_app_name = "Pixel0App";

std::string sanitize_app_folder(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (unsigned char c : raw) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_') {
            out.push_back(static_cast<char>(c));
        }
    }
    return out.empty() ? "Pixel0App" : out;
}

} // namespace

// 1. Device Capabilities
void Camera::set_backend(Backend b) { std::lock_guard<std::mutex> lk(g_native_mu); g_camera = std::move(b); }
std::vector<CameraDevice> Camera::list_cameras() {
    std::function<std::vector<CameraDevice>()> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_camera.list_cameras; }
    return fn ? fn() : std::vector<CameraDevice>{};
}
Result<MediaCaptureResult> Camera::take_photo(CameraLens lens) {
    std::function<Result<MediaCaptureResult>(CameraLens)> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_camera.take_photo; }
    return fn ? fn(lens) : Err<MediaCaptureResult>(Status::Unsupported("Camera capture not registered on this platform"));
}
Result<MediaCaptureResult> Camera::record_video(CameraLens lens, float max_sec) {
    std::function<Result<MediaCaptureResult>(CameraLens, float)> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_camera.record_video; }
    return fn ? fn(lens, max_sec) : Err<MediaCaptureResult>(Status::Unsupported("Video recording not registered on this platform"));
}

void Microphone::set_backend(Backend b) { std::lock_guard<std::mutex> lk(g_native_mu); g_mic = std::move(b); }
Status Microphone::start_recording(const std::string& out) {
    std::function<Status(const std::string&)> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_mic.start_recording; }
    return fn ? fn(out) : Status::Unsupported("Microphone recording not registered on this platform");
}
Result<MediaCaptureResult> Microphone::stop_recording() {
    std::function<Result<MediaCaptureResult>()> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_mic.stop_recording; }
    return fn ? fn() : Err<MediaCaptureResult>(Status::Unsupported("Microphone recording not registered on this platform"));
}
bool Microphone::is_recording() {
    std::function<bool()> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_mic.is_recording; }
    return fn ? fn() : false;
}

void Location::set_backend(Backend b) { std::lock_guard<std::mutex> lk(g_native_mu); g_location = std::move(b); }
Result<GeoCoordinate> Location::current_position() {
    std::function<Result<GeoCoordinate>()> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_location.current_position; }
    return fn ? fn() : Err<GeoCoordinate>(Status::Unsupported("Location service not registered on this platform"));
}
Status Location::start_updates(UpdateCallback cb) {
    std::function<Status(UpdateCallback)> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_location.start_updates; }
    return fn ? fn(std::move(cb)) : Status::Unsupported("Location updates not registered on this platform");
}
void Location::stop_updates() {
    std::function<void()> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_location.stop_updates; }
    if (fn) fn();
}

void Notifications::set_backend(Backend b) { std::lock_guard<std::mutex> lk(g_native_mu); g_notifs = std::move(b); }
Status Notifications::show(const LocalNotification& n) {
    std::function<Status(const LocalNotification&)> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_notifs.show; }
    return fn ? fn(n) : Status::Unsupported("Notifications backend not registered on this platform");
}
Status Notifications::cancel(const std::string& id) {
    std::function<Status(const std::string&)> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_notifs.cancel; }
    return fn ? fn(id) : Status::Unsupported("Notifications backend not registered on this platform");
}
Status Notifications::cancel_all() {
    std::function<Status()> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_notifs.cancel_all; }
    return fn ? fn() : Status::Unsupported("Notifications backend not registered on this platform");
}
Result<std::string> Notifications::get_push_token() {
    std::function<Result<std::string>()> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_notifs.get_push_token; }
    return fn ? fn() : Err<std::string>(Status::Unsupported("Push notifications not registered on this platform"));
}

void Vibration::set_backend(Backend b) { std::lock_guard<std::mutex> lk(g_native_mu); g_vib = std::move(b); }
Status Vibration::vibrate(uint32_t ms) {
    std::function<Status(uint32_t)> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_vib.vibrate; }
    return fn ? fn(ms) : Status::Unsupported("Vibration unsupported on this device");
}
Status Vibration::haptic(HapticStyle style) {
    std::function<Status(HapticStyle)> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_vib.haptic; }
    return fn ? fn(style) : Status::Unsupported("Haptics unsupported on this device");
}

void Sensors::set_backend(Backend b) { std::lock_guard<std::mutex> lk(g_native_mu); g_sensors = std::move(b); }
Status Sensors::watch_accelerometer(Vec3Callback cb) {
    std::function<Status(Vec3Callback)> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_sensors.watch_accelerometer; }
    return fn ? fn(std::move(cb)) : Status::Unsupported("Accelerometer unsupported on this device");
}
Status Sensors::watch_gyroscope(Vec3Callback cb) {
    std::function<Status(Vec3Callback)> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_sensors.watch_gyroscope; }
    return fn ? fn(std::move(cb)) : Status::Unsupported("Gyroscope unsupported on this device");
}
Status Sensors::watch_compass(HeadingCallback cb) {
    std::function<Status(HeadingCallback)> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_sensors.watch_compass; }
    return fn ? fn(std::move(cb)) : Status::Unsupported("Compass unsupported on this device");
}
void Sensors::stop_all() {
    std::function<void()> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_sensors.stop_all; }
    if (fn) fn();
}

// 2. Storage & Files (Per-app persistent user-mode directories across Windows/macOS/Linux/Mobile)
void FileSystem::set_app_name(const std::string& app_name) {
    std::lock_guard<std::mutex> lk(g_native_mu);
    g_fs_app_name = sanitize_app_folder(app_name);
}
std::string FileSystem::app_name() {
    std::lock_guard<std::mutex> lk(g_native_mu);
    return g_fs_app_name;
}
std::string FileSystem::app_data_dir() {
    // Desktop caches may be siblings of other applications' caches.
    // Preserve the app-scoped mobile sandbox convention, including custom hosts.
#if defined(__ANDROID__) || (defined(__APPLE__) && TARGET_OS_IPHONE)
    std::string c = CacheManager::instance().cache_dir();
    if (!c.empty()) {
        std::error_code ec;
        auto p = fs::path(c).parent_path() / "data";
        fs::create_directories(p, ec);
        return p.generic_string();
    }
#endif
    std::string app_dir = app_name();
    std::error_code ec;
#if defined(_WIN32)
    if (const char* local_app = std::getenv("LOCALAPPDATA"); local_app && *local_app) {
        auto p = fs::path(local_app) / app_dir / "data";
        fs::create_directories(p, ec);
        return p.generic_string();
    }
#elif defined(__APPLE__) && !(defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE)
    if (const char* home = std::getenv("HOME"); home && *home) {
        auto p = fs::path(home) / "Library" / "Application Support" / app_dir / "data";
        fs::create_directories(p, ec);
        return p.generic_string();
    }
#elif defined(__linux__) && !defined(__ANDROID__)
    if (const char* xdg = std::getenv("XDG_DATA_HOME"); xdg && *xdg) {
        auto p = fs::path(xdg) / app_dir / "data";
        fs::create_directories(p, ec);
        return p.generic_string();
    }
    if (const char* home = std::getenv("HOME"); home && *home) {
        auto p = fs::path(home) / ".local" / "share" / app_dir / "data";
        fs::create_directories(p, ec);
        return p.generic_string();
    }
#endif
    auto fallback = fs::temp_directory_path(ec) / app_dir / "data";
    fs::create_directories(fallback, ec);
    return fallback.generic_string();
}
std::string FileSystem::app_documents_dir() {
    std::error_code ec;
    auto p = fs::path(app_data_dir()) / "documents";
    fs::create_directories(p, ec);
    return p.generic_string();
}
std::string FileSystem::downloads_dir() {
    std::error_code ec;
#if defined(_WIN32)
    if (const char* user_prof = std::getenv("USERPROFILE"); user_prof && *user_prof) {
        auto p = fs::path(user_prof) / "Downloads";
        fs::create_directories(p, ec);
        return p.generic_string();
    }
#elif defined(__ANDROID__)
    {
        auto is_dir_writable = [](const fs::path& dir) -> bool {
            std::error_code dir_ec;
            if (!fs::exists(dir, dir_ec) && !fs::create_directories(dir, dir_ec)) return false;
            auto probe = dir / ".pz_write_probe";
            std::ofstream ofs(probe, std::ios::binary | std::ios::trunc);
            if (!ofs.is_open()) return false;
            ofs.close();
            fs::remove(probe, dir_ec);
            return true;
        };
        auto pub_dl = fs::path("/storage/emulated/0/Download");
        if (is_dir_writable(pub_dl)) {
            return pub_dl.generic_string();
        }
        if (const char* ext_dir = std::getenv("PIXELZERO_EXTERNAL_DATA_DIR"); ext_dir && *ext_dir) {
            auto ext_dl = fs::path(ext_dir) / "Download";
            if (is_dir_writable(ext_dl)) {
                return ext_dl.generic_string();
            }
        }
    }
#elif defined(__APPLE__) && (defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE)
    if (const char* home = std::getenv("HOME"); home && *home) {
        auto p = fs::path(home) / "Documents";
        fs::create_directories(p, ec);
        return p.generic_string();
    }
    return app_documents_dir();
#elif defined(__APPLE__) || defined(__linux__)
    if (const char* xdg_dl = std::getenv("XDG_DOWNLOAD_DIR"); xdg_dl && *xdg_dl) {
        auto p = fs::path(xdg_dl);
        fs::create_directories(p, ec);
        return p.generic_string();
    }
    if (const char* home = std::getenv("HOME"); home && *home) {
        auto p = fs::path(home) / "Downloads";
        fs::create_directories(p, ec);
        return p.generic_string();
    }
#endif
    return app_documents_dir();
}
std::string FileSystem::app_cache_dir() {
    std::string c = CacheManager::instance().cache_dir();
    if (!c.empty()) return c;
    std::string app_dir = app_name();
    std::error_code ec;
#if defined(_WIN32)
    if (const char* local_app = std::getenv("LOCALAPPDATA"); local_app && *local_app) {
        auto p = fs::path(local_app) / app_dir / "cache";
        fs::create_directories(p, ec);
        return p.generic_string();
    }
#elif defined(__APPLE__) && !(defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE)
    if (const char* home = std::getenv("HOME"); home && *home) {
        auto p = fs::path(home) / "Library" / "Caches" / app_dir;
        fs::create_directories(p, ec);
        return p.generic_string();
    }
#elif defined(__linux__) && !defined(__ANDROID__)
    if (const char* xdg = std::getenv("XDG_CACHE_HOME"); xdg && *xdg) {
        auto p = fs::path(xdg) / app_dir;
        fs::create_directories(p, ec);
        return p.generic_string();
    }
    if (const char* home = std::getenv("HOME"); home && *home) {
        auto p = fs::path(home) / ".cache" / app_dir;
        fs::create_directories(p, ec);
        return p.generic_string();
    }
#endif
    auto fallback = fs::temp_directory_path(ec) / app_dir / "cache";
    fs::create_directories(fallback, ec);
    return fallback.generic_string();
}
std::string FileSystem::temp_dir() {
    std::error_code ec;
    return fs::temp_directory_path(ec).generic_string();
}
bool FileSystem::exists(const std::string& path) {
    std::error_code ec;
    return fs::exists(path, ec);
}
Status FileSystem::create_dir(const std::string& path) {
    std::error_code ec;
    fs::create_directories(path, ec);
    return ec ? Status::Internal(ec.message()) : Status::Ok();
}
Status FileSystem::remove(const std::string& path) {
    std::error_code ec;
    fs::remove_all(path, ec);
    return ec ? Status::Internal(ec.message()) : Status::Ok();
}
Result<std::string> FileSystem::read_text(const std::string& path) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) return Err<std::string>(Status::NotFound("File not found: " + path));
    std::ostringstream ss;
    ss << ifs.rdbuf();
    return ss.str();
}
Status FileSystem::write_text(const std::string& path, const std::string& content) {
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs) return Status::Internal("Could not open for write: " + path);
    ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
    return ofs.good() ? Status::Ok() : Status::Internal("Write failed");
}
Result<std::vector<uint8_t>> FileSystem::read_bytes(const std::string& path) {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs) return Err<std::vector<uint8_t>>(Status::NotFound("File not found: " + path));
    auto sz = ifs.tellg();
    ifs.seekg(0);
    std::vector<uint8_t> out(static_cast<size_t>(std::max<std::streamoff>(0, sz)));
    if (!out.empty()) ifs.read(reinterpret_cast<char*>(out.data()), sz);
    return out;
}
Status FileSystem::write_bytes(const std::string& path, const std::vector<uint8_t>& data) {
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs) return Status::Internal("Could not open for write: " + path);
    if (!data.empty()) ofs.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    return ofs.good() ? Status::Ok() : Status::Internal("Write failed");
}
Result<std::vector<std::string>> FileSystem::list_dir(const std::string& path) {
    std::error_code ec;
    if (!fs::exists(path, ec)) return Err<std::vector<std::string>>(Status::NotFound("Directory not found"));
    std::vector<std::string> out;
    for (const auto& e : fs::directory_iterator(path, ec)) {
        out.push_back(e.path().generic_string());
    }
    return out;
}
void FileSystem::set_open_handlers(std::function<Status(const std::string&)> open_fn,
                                   std::function<Status(const std::string&)> reveal_fn) {
    std::lock_guard<std::mutex> lk(g_native_mu);
    g_fs_open_fn = std::move(open_fn);
    g_fs_reveal_fn = std::move(reveal_fn);
}
Status FileSystem::open_file(const std::string& path) {
    if (path.empty()) return Status::InvalidArgument("Path is empty");
    {
        std::function<Status(const std::string&)> fn;
        { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_fs_open_fn; }
        if (fn) return fn(path);
    }
#if defined(_WIN32)
    int n = MultiByteToWideChar(CP_UTF8, 0, path.data(), static_cast<int>(path.size()), nullptr, 0);
    std::wstring wpath(static_cast<size_t>(std::max(0, n)), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, path.data(), static_cast<int>(path.size()), wpath.data(), n);
    auto r = reinterpret_cast<intptr_t>(ShellExecuteW(nullptr, L"open", wpath.c_str(), nullptr, nullptr, SW_SHOWNORMAL));
    return (r > 32) ? Status::Ok() : Status::Internal("ShellExecuteW failed");
#elif defined(__APPLE__) && !(defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE)
    std::string cmd = "open \"" + path + "\" &";
    return (std::system(cmd.c_str()) == 0) ? Status::Ok() : Status::Internal("open failed");
#elif defined(__linux__) && !defined(__ANDROID__)
    std::string cmd = "xdg-open \"" + path + "\" >/dev/null 2>&1 &";
    return (std::system(cmd.c_str()) == 0) ? Status::Ok() : Status::Internal("xdg-open failed");
#else
    auto st = Share::share_file(path, "*/*");
    return st.ok() ? st : UrlLauncher::open("file://" + path);
#endif
}
Status FileSystem::reveal_in_explorer(const std::string& path) {
    if (path.empty()) return Status::InvalidArgument("Path is empty");
    {
        std::function<Status(const std::string&)> fn;
        { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_fs_reveal_fn; }
        if (fn) return fn(path);
    }
#if defined(_WIN32)
    fs::path p(path);
    std::wstring wp = p.make_preferred().wstring();
    std::error_code ec;
    std::wstring args = fs::is_directory(p, ec) ? (L"\"" + wp + L"\"") : (L"/select,\"" + wp + L"\"");
    auto r = reinterpret_cast<intptr_t>(ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL));
    return (r > 32) ? Status::Ok() : Status::Internal("explorer.exe failed");
#elif defined(__APPLE__) && !(defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE)
    std::string cmd = "open -R \"" + path + "\" &";
    return (std::system(cmd.c_str()) == 0) ? Status::Ok() : Status::Internal("open -R failed");
#elif defined(__linux__) && !defined(__ANDROID__)
    fs::path p(path);
    std::error_code ec;
    std::string dir = fs::is_directory(p, ec) ? p.string() : p.parent_path().string();
    std::string cmd = "xdg-open \"" + dir + "\" >/dev/null 2>&1 &";
    return (std::system(cmd.c_str()) == 0) ? Status::Ok() : Status::Internal("xdg-open failed");
#else
    return open_file(path);
#endif
}

void SecureStorage::set_backend(Backend b) { std::lock_guard<std::mutex> lk(g_native_mu); g_secure = std::move(b); }
Status SecureStorage::write(const std::string& key, const std::string& value) {
    std::function<Status(const std::string&, const std::string&)> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_secure.write; }
    return fn ? fn(key, value) : Status::Unsupported("SecureStorage backend not registered");
}
Result<std::string> SecureStorage::read(const std::string& key) {
    std::function<Result<std::string>(const std::string&)> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_secure.read; }
    return fn ? fn(key) : Err<std::string>(Status::Unsupported("SecureStorage backend not registered"));
}
Status SecureStorage::remove(const std::string& key) {
    std::function<Status(const std::string&)> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_secure.remove; }
    return fn ? fn(key) : Status::Unsupported("SecureStorage backend not registered");
}

void Preferences::configure_path(const std::string& file_path) {
    std::lock_guard<std::mutex> lk(g_native_mu);
    g_prefs_path = file_path;
    g_prefs_map.clear();
    g_prefs_loaded = false;
}
Status Preferences::set_string(const std::string& k, const std::string& v) {
    std::lock_guard<std::mutex> lk(g_native_mu);
    load_prefs_locked();
    g_prefs_map[k] = v;
    return save_prefs_locked();
}
std::optional<std::string> Preferences::get_string(const std::string& k) {
    std::lock_guard<std::mutex> lk(g_native_mu);
    load_prefs_locked();
    auto it = g_prefs_map.find(k);
    return it != g_prefs_map.end() ? std::optional<std::string>(it->second) : std::nullopt;
}
Status Preferences::set_int(const std::string& k, int64_t v) { return set_string(k, std::to_string(v)); }
std::optional<int64_t> Preferences::get_int(const std::string& k) {
    auto s = get_string(k);
    if (!s) return std::nullopt;
    try { return std::stoll(*s); } catch (...) { return std::nullopt; }
}
Status Preferences::set_bool(const std::string& k, bool v) { return set_string(k, v ? "1" : "0"); }
std::optional<bool> Preferences::get_bool(const std::string& k) {
    auto s = get_string(k);
    return s ? std::optional<bool>(*s == "1" || *s == "true") : std::nullopt;
}
Status Preferences::set_double(const std::string& k, double v) { return set_string(k, std::to_string(v)); }
std::optional<double> Preferences::get_double(const std::string& k) {
    auto s = get_string(k);
    if (!s) return std::nullopt;
    try { return std::stod(*s); } catch (...) { return std::nullopt; }
}
Status Preferences::remove(const std::string& k) {
    std::lock_guard<std::mutex> lk(g_native_mu);
    load_prefs_locked();
    g_prefs_map.erase(k);
    return save_prefs_locked();
}
Status Preferences::clear() {
    std::lock_guard<std::mutex> lk(g_native_mu);
    g_prefs_map.clear();
    g_prefs_loaded = true;
    return save_prefs_locked();
}

void FilePicker::set_backend(Backend b) { std::lock_guard<std::mutex> lk(g_native_mu); g_file_picker = std::move(b); }
Result<std::vector<std::string>> FilePicker::pick_files(const std::vector<FileFilter>& filters, bool allow_multiple) {
    std::function<Result<std::vector<std::string>>(const std::vector<FileFilter>&, bool)> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_file_picker.pick_files; }
    return fn ? fn(filters, allow_multiple) : Err<std::vector<std::string>>(Status::Unsupported("FilePicker not registered"));
}
Result<std::string> FilePicker::save_file(const std::string& name, const std::vector<FileFilter>& filters) {
    std::function<Result<std::string>(const std::string&, const std::vector<FileFilter>&)> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_file_picker.save_file; }
    return fn ? fn(name, filters) : Err<std::string>(Status::Unsupported("SaveFile picker not registered"));
}
Result<std::string> FilePicker::pick_directory() {
    std::function<Result<std::string>()> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_file_picker.pick_directory; }
    return fn ? fn() : Err<std::string>(Status::Unsupported("Directory picker not registered"));
}

Result<std::vector<std::string>> MediaPicker::pick_images(bool allow_multiple) {
    return FilePicker::pick_files({FileFilter{"Images", {"png", "jpg", "jpeg", "webp", "gif"}}}, allow_multiple);
}
Result<std::vector<std::string>> MediaPicker::pick_videos(bool allow_multiple) {
    return FilePicker::pick_files({FileFilter{"Videos", {"mp4", "mov", "mkv", "webm"}}}, allow_multiple);
}

void Clipboard::set_backend(Backend b) { std::lock_guard<std::mutex> lk(g_native_mu); g_clipboard = std::move(b); }
Status Clipboard::copy(const std::string& text) {
    std::function<Status(const std::string&)> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_clipboard.set_text; }
    return fn ? fn(text) : Status::Unsupported("Clipboard backend not registered");
}
Result<std::string> Clipboard::paste() {
    std::function<Result<std::string>()> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_clipboard.get_text; }
    return fn ? fn() : Err<std::string>(Status::Unsupported("Clipboard backend not registered"));
}

// 3. Operating System Integration
void Permissions::set_backend(Backend b) { std::lock_guard<std::mutex> lk(g_native_mu); g_perms = std::move(b); }
PermissionState Permissions::check(Permission p) {
    std::function<PermissionState(Permission)> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_perms.check; }
    return fn ? fn(p) : (is_desktop_platform(compile_time_platform()) ? PermissionState::Granted : PermissionState::Unsupported);
}
PermissionState Permissions::request(Permission p) {
    std::function<PermissionState(Permission)> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_perms.request; }
    return fn ? fn(p) : check(p);
}
Status Permissions::open_app_settings() {
    std::function<Status()> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_perms.open_app_settings; }
    return fn ? fn() : Status::Unsupported("Open app settings not registered");
}

uint64_t AppLifecycle::add_listener(Callback cb) {
    std::lock_guard<std::mutex> lk(g_native_mu);
    uint64_t tok = g_next_token.fetch_add(1);
    g_lifecycle_listeners[tok] = std::move(cb);
    return tok;
}
void AppLifecycle::remove_listener(uint64_t tok) {
    std::lock_guard<std::mutex> lk(g_native_mu);
    g_lifecycle_listeners.erase(tok);
}
void AppLifecycle::dispatch(LifecycleEvent ev) {
    std::vector<Callback> cbs;
    {
        std::lock_guard<std::mutex> lk(g_native_mu);
        g_lifecycle_state = ev;
        for (const auto& [_, cb] : g_lifecycle_listeners) cbs.push_back(cb);
    }
    for (const auto& cb : cbs) if (cb) cb(ev);
}
LifecycleEvent AppLifecycle::current_state() noexcept {
    std::lock_guard<std::mutex> lk(g_native_mu);
    return g_lifecycle_state;
}

void DeviceInfo::set_provider(std::function<DeviceInfoData()> fn) {
    std::lock_guard<std::mutex> lk(g_native_mu);
    g_device_info_fn = std::move(fn);
}
DeviceInfoData DeviceInfo::get() {
    std::function<DeviceInfoData()> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_device_info_fn; }
    if (fn) return fn();
    DeviceInfoData d{};
    d.platform = compile_time_platform();
    d.os_name = std::string(platform_name(d.platform));
#if defined(__aarch64__) || defined(_M_ARM64)
    d.cpu_arch = "arm64";
#elif defined(__x86_64__) || defined(_M_X64)
    d.cpu_arch = "x86_64";
#else
    d.cpu_arch = "unknown";
#endif
    return d;
}

void NetworkConnectivity::set_provider(std::function<ConnectivityType()> fn) {
    std::lock_guard<std::mutex> lk(g_native_mu);
    g_conn_fn = std::move(fn);
}
ConnectivityType NetworkConnectivity::status() {
    std::function<ConnectivityType()> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_conn_fn; }
    return fn ? fn() : ConnectivityType::Other;
}
uint64_t NetworkConnectivity::add_listener(Listener cb) {
    std::lock_guard<std::mutex> lk(g_native_mu);
    uint64_t tok = g_next_token.fetch_add(1);
    g_conn_listeners[tok] = std::move(cb);
    return tok;
}
void NetworkConnectivity::remove_listener(uint64_t tok) {
    std::lock_guard<std::mutex> lk(g_native_mu);
    g_conn_listeners.erase(tok);
}
void NetworkConnectivity::notify_changed(ConnectivityType next) {
    std::vector<Listener> cbs;
    {
        std::lock_guard<std::mutex> lk(g_native_mu);
        for (const auto& [_, cb] : g_conn_listeners) cbs.push_back(cb);
    }
    for (const auto& cb : cbs) if (cb) cb(next);
}

void UrlLauncher::set_handler(std::function<Status(const std::string&)> fn) {
    std::lock_guard<std::mutex> lk(g_native_mu);
    g_url_fn = std::move(fn);
}
Status UrlLauncher::open(const std::string& url) {
    if (url.empty()) return Status::InvalidArgument("URL is empty");
    std::function<Status(const std::string&)> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_url_fn; }
    return fn ? fn(url) : Status::Unsupported("UrlLauncher backend not registered");
}

void Share::set_backend(Backend b) { std::lock_guard<std::mutex> lk(g_native_mu); g_share = std::move(b); }
Status Share::share_text(const std::string& text, const std::string& subject) {
    std::function<Status(const std::string&, const std::string&)> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_share.share_text; }
    if (fn) return fn(text, subject);
    return Clipboard::copy(text); // Graceful fallback on desktop
}
Status Share::share_file(const std::string& file_path, const std::string& mime_type) {
    std::function<Status(const std::string&, const std::string&)> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_share.share_file; }
    return fn ? fn(file_path, mime_type) : Status::Unsupported("Share file backend not registered");
}
uint64_t Share::on_incoming_files(IncomingFilesCallback cb) {
    std::lock_guard<std::mutex> lk(g_native_mu);
    uint64_t tok = g_next_token.fetch_add(1);
    g_incoming_files_listeners[tok] = std::move(cb);
    return tok;
}
void Share::remove_incoming_files_listener(uint64_t tok) {
    std::lock_guard<std::mutex> lk(g_native_mu);
    g_incoming_files_listeners.erase(tok);
}
void Share::dispatch_incoming_files(const std::vector<std::string>& paths) {
    if (paths.empty()) return;
    std::vector<IncomingFilesCallback> cbs;
    {
        std::lock_guard<std::mutex> lk(g_native_mu);
        if (g_incoming_files_listeners.empty()) {
            g_initial_incoming_files = paths;
        }
        for (const auto& [_, cb] : g_incoming_files_listeners) cbs.push_back(cb);
    }
    for (const auto& cb : cbs) if (cb) cb(paths);
}
std::vector<std::string> Share::take_initial_incoming_files() {
    std::lock_guard<std::mutex> lk(g_native_mu);
    auto out = std::move(g_initial_incoming_files);
    g_initial_incoming_files.clear();
    return out;
}

uint64_t DeepLinks::on_link(Callback cb) {
    std::lock_guard<std::mutex> lk(g_native_mu);
    uint64_t tok = g_next_token.fetch_add(1);
    g_deeplink_listeners[tok] = std::move(cb);
    return tok;
}
void DeepLinks::remove_listener(uint64_t tok) {
    std::lock_guard<std::mutex> lk(g_native_mu);
    g_deeplink_listeners.erase(tok);
}
void DeepLinks::dispatch(const std::string& url) {
    std::vector<Callback> cbs;
    {
        std::lock_guard<std::mutex> lk(g_native_mu);
        if (!g_initial_deeplink.has_value()) g_initial_deeplink = url;
        for (const auto& [_, cb] : g_deeplink_listeners) cbs.push_back(cb);
    }
    for (const auto& cb : cbs) if (cb) cb(url);
}
std::optional<std::string> DeepLinks::initial_link() {
    std::lock_guard<std::mutex> lk(g_native_mu);
    return g_initial_deeplink;
}

void AppInfo::configure(AppInfoData info) {
    std::lock_guard<std::mutex> lk(g_native_mu);
    g_app_info = std::move(info);
}
AppInfoData AppInfo::get() {
    std::lock_guard<std::mutex> lk(g_native_mu);
    return g_app_info;
}

void SystemTheme::set_provider(std::function<SystemThemeMode()> fn) {
    std::lock_guard<std::mutex> lk(g_native_mu);
    g_theme_fn = std::move(fn);
}
SystemThemeMode SystemTheme::current() {
    std::function<SystemThemeMode()> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_theme_fn; }
    return fn ? fn() : SystemThemeMode::Dark;
}
uint64_t SystemTheme::add_listener(Listener cb) {
    std::lock_guard<std::mutex> lk(g_native_mu);
    uint64_t tok = g_next_token.fetch_add(1);
    g_theme_listeners[tok] = std::move(cb);
    return tok;
}
void SystemTheme::remove_listener(uint64_t tok) {
    std::lock_guard<std::mutex> lk(g_native_mu);
    g_theme_listeners.erase(tok);
}
void SystemTheme::notify_changed(SystemThemeMode mode) {
    std::vector<Listener> cbs;
    {
        std::lock_guard<std::mutex> lk(g_native_mu);
        for (const auto& [_, cb] : g_theme_listeners) cbs.push_back(cb);
    }
    for (const auto& cb : cbs) if (cb) cb(mode);
}

// 4. Networking
Result<RestResponse> HttpClient::send(const RestRequest& req) {
    if (req.url.empty()) return Err<RestResponse>(Status::InvalidArgument("URL is empty"));
    std::vector<std::string> hdrs;
    hdrs.reserve(req.headers.size());
    for (const auto& [k, v] : req.headers) hdrs.push_back(k + ": " + v);
    const std::string* body_ptr = (req.method != "GET" && req.method != "HEAD") ? &req.body : nullptr;
    auto raw = CacheManager::instance().http_request(req.url, hdrs, body_ptr, req.timeout_sec);
    if (raw.status == 0 && raw.body.empty()) {
        return Err<RestResponse>(Status::Internal("HTTP request failed or no native HTTP backend registered"));
    }
    return RestResponse{raw.status, std::move(raw.body), std::move(raw.set_cookies)};
}
Result<RestResponse> HttpClient::get(const std::string& url, const std::map<std::string, std::string>& headers) {
    return send(RestRequest{.method = "GET", .url = url, .headers = headers});
}
Result<RestResponse> HttpClient::post(const std::string& url, const std::string& body, const std::map<std::string, std::string>& headers) {
    return send(RestRequest{.method = "POST", .url = url, .headers = headers, .body = body});
}
Result<RestResponse> HttpClient::put(const std::string& url, const std::string& body, const std::map<std::string, std::string>& headers) {
    return send(RestRequest{.method = "PUT", .url = url, .headers = headers, .body = body});
}
Result<RestResponse> HttpClient::del(const std::string& url, const std::map<std::string, std::string>& headers) {
    return send(RestRequest{.method = "DELETE", .url = url, .headers = headers});
}

Status WebSocket::connect(const std::string& url, MessageCallback on_msg, CloseCallback on_close) {
    if (!backend_.connect) return Status::Unsupported("WebSocket backend not registered");
    return backend_.connect(url, std::move(on_msg), std::move(on_close));
}
Status WebSocket::send_text(const std::string& text) {
    if (!backend_.send) return Status::Unsupported("WebSocket backend not registered");
    return backend_.send(text, false);
}
Status WebSocket::send_binary(const std::string& bytes) {
    if (!backend_.send) return Status::Unsupported("WebSocket backend not registered");
    return backend_.send(bytes, true);
}
void WebSocket::close(int code, const std::string& reason) {
    if (backend_.close) backend_.close(code, reason);
}
bool WebSocket::is_connected() const {
    return backend_.is_connected ? backend_.is_connected() : false;
}

Status DownloadManager::download(const std::string& url, const std::string& dest, TransferProgressCallback on_progress) {
    auto resp = HttpClient::get(url);
    if (!resp.has_value()) return resp.error();
    if (resp->status_code < 200 || resp->status_code >= 300) {
        return Status::Internal("Download HTTP status " + std::to_string(resp->status_code));
    }
    auto st = FileSystem::write_text(dest, resp->body);
    if (st.ok() && on_progress) on_progress(resp->body.size(), resp->body.size());
    return st;
}

Result<RestResponse> UploadManager::upload(const std::string& url,
                                           const std::string& file_path,
                                           const std::map<std::string, std::string>& headers,
                                           TransferProgressCallback on_progress) {
    auto content = FileSystem::read_text(file_path);
    if (!content.has_value()) return Err<RestResponse>(content.error());
    auto res = HttpClient::post(url, *content, headers);
    if (res.has_value() && on_progress) on_progress(content->size(), content->size());
    return res;
}

// 5. Connectivity & Hardware (NFC, WiFi, Bluetooth / BLE, mDNS)
void Nfc::set_backend(Backend b) { std::lock_guard<std::mutex> lk(g_native_mu); g_nfc = std::move(b); }
bool Nfc::is_available() {
    std::function<bool()> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_nfc.is_available; }
    return fn ? fn() : false;
}
bool Nfc::is_enabled() {
    std::function<bool()> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_nfc.is_enabled; }
    return fn ? fn() : false;
}
Status Nfc::start_reading(TagCallback cb) {
    std::function<Status(TagCallback)> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_nfc.start_reading; }
    return fn ? fn(std::move(cb)) : Status::Unsupported("NFC reader not available on this platform");
}
void Nfc::stop_reading() {
    std::function<void()> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_nfc.stop_reading; }
    if (fn) fn();
}
Status Nfc::write_ndef(const NdefRecord& rec) {
    std::function<Status(const NdefRecord&)> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_nfc.write_ndef; }
    return fn ? fn(rec) : Status::Unsupported("NFC write not available on this platform");
}

void WiFi::set_backend(Backend b) { std::lock_guard<std::mutex> lk(g_native_mu); g_wifi = std::move(b); }
bool WiFi::is_enabled() {
    std::function<bool()> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_wifi.is_enabled; }
    return fn ? fn() : false;
}
Result<WifiNetworkInfo> WiFi::current_network() {
    std::function<Result<WifiNetworkInfo>()> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_wifi.current_network; }
    return fn ? fn() : Err<WifiNetworkInfo>(Status::Unsupported("WiFi query not registered on this platform"));
}
Result<std::vector<WifiNetworkInfo>> WiFi::scan_networks() {
    std::function<Result<std::vector<WifiNetworkInfo>>()> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_wifi.scan_networks; }
    return fn ? fn() : Err<std::vector<WifiNetworkInfo>>(Status::Unsupported("WiFi scan not registered on this platform"));
}
Status WiFi::connect(const std::string& ssid, const std::string& password) {
    std::function<Status(const std::string&, const std::string&)> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_wifi.connect; }
    return fn ? fn(ssid, password) : Status::Unsupported("WiFi connect not registered on this platform");
}
Status WiFi::disconnect() {
    std::function<Status()> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_wifi.disconnect; }
    return fn ? fn() : Status::Unsupported("WiFi disconnect not registered on this platform");
}

void Bluetooth::set_backend(Backend b) { std::lock_guard<std::mutex> lk(g_native_mu); g_bt = std::move(b); }
bool Bluetooth::is_available() {
    std::function<bool()> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_bt.is_available; }
    return fn ? fn() : false;
}
bool Bluetooth::is_enabled() {
    std::function<bool()> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_bt.is_enabled; }
    return fn ? fn() : false;
}
Status Bluetooth::start_scan(DeviceCallback cb) {
    std::function<Status(DeviceCallback)> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_bt.start_scan; }
    return fn ? fn(std::move(cb)) : Status::Unsupported("Bluetooth scan not registered on this platform");
}
void Bluetooth::stop_scan() {
    std::function<void()> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_bt.stop_scan; }
    if (fn) fn();
}
std::vector<BluetoothDeviceInfo> Bluetooth::paired_devices() {
    std::function<std::vector<BluetoothDeviceInfo>()> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_bt.paired_devices; }
    return fn ? fn() : std::vector<BluetoothDeviceInfo>{};
}
Status Bluetooth::connect(const std::string& address) {
    std::function<Status(const std::string&)> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_bt.connect; }
    return fn ? fn(address) : Status::Unsupported("Bluetooth connect not registered on this platform");
}
Status Bluetooth::disconnect(const std::string& address) {
    std::function<Status(const std::string&)> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_bt.disconnect; }
    return fn ? fn(address) : Status::Unsupported("Bluetooth disconnect not registered on this platform");
}
Status Bluetooth::write_characteristic(const std::string& address,
                                       const std::string& service_uuid,
                                       const std::string& char_uuid,
                                       const std::vector<uint8_t>& data) {
    std::function<Status(const std::string&, const std::string&, const std::string&, const std::vector<uint8_t>&)> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_bt.write_characteristic; }
    return fn ? fn(address, service_uuid, char_uuid, data)
              : Status::Unsupported("Bluetooth GATT write not registered on this platform");
}

namespace {

// Built-in zero-dependency cross-platform LAN mDNS/Multicast Discovery fallback
// Works identically on Windows (Winsock2), macOS, Linux, Android, and iOS via
// UDP multicast (224.0.0.251:53318) + subnet broadcast (255.255.255.255:53318).
class BuiltinLanMdns {
public:
    static BuiltinLanMdns& instance() {
        static BuiltinLanMdns inst{};
        return inst;
    }

    static std::string detect_local_ipv4() {
        ensure_wsa();
#if defined(_WIN32)
        SOCKET s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s == INVALID_SOCKET) return "127.0.0.1";
#else
        int s = ::socket(AF_INET, SOCK_DGRAM, 0);
        if (s < 0) return "127.0.0.1";
#endif
        sockaddr_in dst{};
        dst.sin_family = AF_INET;
        dst.sin_port = htons(53);
        inet_pton(AF_INET, "8.8.8.8", &dst.sin_addr);
        std::string ip = "127.0.0.1";
        if (::connect(s, reinterpret_cast<sockaddr*>(&dst), sizeof(dst)) == 0) {
            sockaddr_in local{};
#if defined(_WIN32)
            int len = sizeof(local);
#else
            socklen_t len = sizeof(local);
#endif
            if (::getsockname(s, reinterpret_cast<sockaddr*>(&local), &len) == 0) {
                char buf[INET_ADDRSTRLEN]{};
                if (inet_ntop(AF_INET, &local.sin_addr, buf, sizeof(buf))) {
                    ip = buf;
                }
            }
        }
#if defined(_WIN32)
        ::closesocket(s);
#else
        ::close(s);
#endif
        return ip;
    }

    Status publish(const MdnsService& svc) {
        ensure_wsa();
        std::lock_guard<std::mutex> lk(mu_);
        MdnsService copy = svc;
        if (copy.host.empty()) copy.host = detect_local_ipv4();
        published_[copy.name] = copy;
        start_threads_locked();
        send_packet_locked("ANNOUNCE", copy);
        return Status::Ok();
    }

    Status unpublish(const std::string& name) {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = published_.find(name);
        if (it != published_.end()) {
            send_packet_locked("GOODBYE", it->second);
            published_.erase(it);
        }
        return Status::Ok();
    }

    Status browse(const std::string& service_type, Mdns::ServiceCallback cb) {
        ensure_wsa();
        std::lock_guard<std::mutex> lk(mu_);
        browse_type_ = service_type;
        browse_cb_ = std::move(cb);
        seen_.clear();
        start_threads_locked();
        // Send an immediate query so peers reply right away
        send_query_locked(service_type);
        return Status::Ok();
    }

    void stop_browse() {
        std::lock_guard<std::mutex> lk(mu_);
        browse_cb_ = nullptr;
        browse_type_.clear();
        seen_.clear();
    }

    ~BuiltinLanMdns() {
        running_.store(false);
        if (rx_thread_.joinable()) rx_thread_.join();
        if (tx_thread_.joinable()) tx_thread_.join();
    }

private:
    static constexpr uint16_t kMdnsPort = 53318;
    static constexpr const char* kMulticastGroup = "224.0.0.251";

    struct SeenPeer {
        MdnsService svc;
        std::chrono::steady_clock::time_point last_seen;
    };

    static void ensure_wsa() {
#if defined(_WIN32)
        static std::once_flag once;
        std::call_once(once, []() {
            WSADATA wd{};
            (void)WSAStartup(MAKEWORD(2, 2), &wd);
        });
#endif
    }

    static std::string serialize_packet(const std::string& kind, const MdnsService& s) {
        std::ostringstream os;
        os << "PZMDNS1\n" << kind << "\n" << s.service_type << "\n" << s.name << "\n" << s.host << "\n" << s.port << "\n";
        for (const auto& [k, v] : s.txt_records) {
            os << k << "=" << v << "\n";
        }
        return os.str();
    }

    static bool parse_packet(const std::string& raw, std::string& kind, MdnsService& out) {
        std::istringstream is(raw);
        std::string magic, port_s;
        if (!std::getline(is, magic) || magic != "PZMDNS1") return false;
        if (!std::getline(is, kind)) return false;
        if (!std::getline(is, out.service_type)) return false;
        if (kind == "QUERY") return true;
        if (!std::getline(is, out.name)) return false;
        if (!std::getline(is, out.host)) return false;
        if (!std::getline(is, port_s)) return false;
        try { out.port = static_cast<uint16_t>(std::stoi(port_s)); } catch (...) { out.port = 0; }
        std::string line;
        while (std::getline(is, line)) {
            auto eq = line.find('=');
            if (eq != std::string::npos) {
                out.txt_records[line.substr(0, eq)] = line.substr(eq + 1);
            }
        }
        return !out.name.empty();
    }

    struct Ipv4InterfaceInfo {
        in_addr addr{};
        in_addr bcast{};
    };

    static std::vector<Ipv4InterfaceInfo> enumerate_ipv4_interfaces() {
        std::vector<Ipv4InterfaceInfo> out;
#if defined(_WIN32)
        ULONG bufLen = 16384;
        std::vector<uint8_t> buf(bufLen);
        auto* addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
        ULONG ret = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                                         nullptr, addrs, &bufLen);
        if (ret == ERROR_BUFFER_OVERFLOW) {
            buf.resize(bufLen);
            addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
            ret = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                                       nullptr, addrs, &bufLen);
        }
        if (ret == NO_ERROR) {
            for (auto* a = addrs; a != nullptr; a = a->Next) {
                if (a->OperStatus != IfOperStatusUp) continue;
                if (a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
                for (auto* ua = a->FirstUnicastAddress; ua != nullptr; ua = ua->Next) {
                    if (!ua->Address.lpSockaddr || ua->Address.lpSockaddr->sa_family != AF_INET) continue;
                    auto* sin = reinterpret_cast<sockaddr_in*>(ua->Address.lpSockaddr);
                    uint32_t ip_h = ntohl(sin->sin_addr.s_addr);
                    if ((ip_h >> 24) == 127 || (ip_h >> 16) == 0xA9FE) continue; // skip loopback & link-local
                    uint32_t prefix = std::min<uint32_t>(32, ua->OnLinkPrefixLength);
                    uint32_t mask_h = (prefix == 0) ? 0u : (~0u << (32u - prefix));
                    uint32_t bcast_h = (ip_h & mask_h) | ~mask_h;
                    Ipv4InterfaceInfo info{};
                    info.addr = sin->sin_addr;
                    info.bcast.s_addr = htonl(bcast_h);
                    out.push_back(info);
                }
            }
        }
#else
        ifaddrs* ifas = nullptr;
        if (getifaddrs(&ifas) == 0 && ifas) {
            for (auto* ifa = ifas; ifa != nullptr; ifa = ifa->ifa_next) {
                if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET) continue;
                if (!(ifa->ifa_flags & IFF_UP) || (ifa->ifa_flags & IFF_LOOPBACK)) continue;
                auto* sin = reinterpret_cast<sockaddr_in*>(ifa->ifa_addr);
                uint32_t ip_h = ntohl(sin->sin_addr.s_addr);
                if ((ip_h >> 24) == 127 || (ip_h >> 16) == 0xA9FE) continue;
                uint32_t mask_h = 0xFFFFFF00u;
                if (ifa->ifa_netmask && ifa->ifa_netmask->sa_family == AF_INET) {
                    mask_h = ntohl(reinterpret_cast<sockaddr_in*>(ifa->ifa_netmask)->sin_addr.s_addr);
                }
                uint32_t bcast_h = (ip_h & mask_h) | ~mask_h;
                Ipv4InterfaceInfo info{};
                info.addr = sin->sin_addr;
                info.bcast.s_addr = htonl(bcast_h);
                out.push_back(info);
            }
            freeifaddrs(ifas);
        }
#endif
        return out;
    }

    void send_raw_udp(const std::string& payload, const in_addr* unicast_target = nullptr) {
#if defined(_WIN32)
        SOCKET s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s == INVALID_SOCKET) return;
#else
        int s = ::socket(AF_INET, SOCK_DGRAM, 0);
        if (s < 0) return;
#endif
        int one = 1;
        ::setsockopt(s, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&one), sizeof(one));
        unsigned char ttl = 2;
        ::setsockopt(s, IPPROTO_IP, IP_MULTICAST_TTL, reinterpret_cast<const char*>(&ttl), sizeof(ttl));

        if (unicast_target) {
            sockaddr_in dst{};
            dst.sin_family = AF_INET;
            dst.sin_port = htons(kMdnsPort);
            dst.sin_addr = *unicast_target;
            ::sendto(s, payload.data(), static_cast<int>(payload.size()), 0,
                     reinterpret_cast<sockaddr*>(&dst), sizeof(dst));
        }

        sockaddr_in mc{};
        mc.sin_family = AF_INET;
        mc.sin_port = htons(kMdnsPort);
        inet_pton(AF_INET, kMulticastGroup, &mc.sin_addr);

        auto ifaces = enumerate_ipv4_interfaces();
        for (const auto& ifc : ifaces) {
            // Send multicast explicitly out of EACH active LAN interface (fixes Windows multi-NIC & iOS en0!)
            ::setsockopt(s, IPPROTO_IP, IP_MULTICAST_IF,
                         reinterpret_cast<const char*>(&ifc.addr), sizeof(ifc.addr));
            ::sendto(s, payload.data(), static_cast<int>(payload.size()), 0,
                     reinterpret_cast<sockaddr*>(&mc), sizeof(mc));

            // Send directed subnet broadcast (e.g. 192.168.1.255) for routers that filter 224.0.0.251 or 255.255.255.255
            sockaddr_in sbc{};
            sbc.sin_family = AF_INET;
            sbc.sin_port = htons(kMdnsPort);
            sbc.sin_addr = ifc.bcast;
            ::sendto(s, payload.data(), static_cast<int>(payload.size()), 0,
                     reinterpret_cast<sockaddr*>(&sbc), sizeof(sbc));
        }

        // Global fallback broadcast
        sockaddr_in bc{};
        bc.sin_family = AF_INET;
        bc.sin_port = htons(kMdnsPort);
        bc.sin_addr.s_addr = INADDR_BROADCAST;
        ::sendto(s, payload.data(), static_cast<int>(payload.size()), 0,
                 reinterpret_cast<sockaddr*>(&bc), sizeof(bc));

#if defined(_WIN32)
        ::closesocket(s);
#else
        ::close(s);
#endif
    }

    void send_packet_locked(const std::string& kind, const MdnsService& s, const in_addr* unicast_target = nullptr) {
        send_raw_udp(serialize_packet(kind, s), unicast_target);
    }

    void send_query_locked(const std::string& service_type) {
        std::string q = "PZMDNS1\nQUERY\n" + service_type + "\n";
        send_raw_udp(q);
    }

    void start_threads_locked() {
        if (running_.exchange(true)) return;
        rx_thread_ = std::thread([this]() { rx_loop(); });
        tx_thread_ = std::thread([this]() { tx_loop(); });
    }

    void rx_loop() {
#if defined(_WIN32)
        SOCKET s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s == INVALID_SOCKET) return;
#else
        int s = ::socket(AF_INET, SOCK_DGRAM, 0);
        if (s < 0) return;
#endif
        int reuse = 1;
        ::setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));
#if defined(SO_REUSEPORT) && !defined(_WIN32)
        ::setsockopt(s, SOL_SOCKET, SO_REUSEPORT, reinterpret_cast<const char*>(&reuse), sizeof(reuse));
#endif
#if defined(_WIN32)
        DWORD tv = 500;
        ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
#else
        timeval tv{0, 500000};
        ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif
        sockaddr_in bind_addr{};
        bind_addr.sin_family = AF_INET;
        bind_addr.sin_port = htons(kMdnsPort);
        bind_addr.sin_addr.s_addr = INADDR_ANY;
        if (::bind(s, reinterpret_cast<sockaddr*>(&bind_addr), sizeof(bind_addr)) == 0) {
            ip_mreq mreq{};
            inet_pton(AF_INET, kMulticastGroup, &mreq.imr_multiaddr);
            mreq.imr_interface.s_addr = INADDR_ANY;
            ::setsockopt(s, IPPROTO_IP, IP_ADD_MEMBERSHIP, reinterpret_cast<const char*>(&mreq), sizeof(mreq));
            // Also join multicast group explicitly on EVERY active IPv4 adapter (fixes Windows multi-NIC!)
            for (const auto& ifc : enumerate_ipv4_interfaces()) {
                ip_mreq if_mreq{};
                inet_pton(AF_INET, kMulticastGroup, &if_mreq.imr_multiaddr);
                if_mreq.imr_interface = ifc.addr;
                ::setsockopt(s, IPPROTO_IP, IP_ADD_MEMBERSHIP, reinterpret_cast<const char*>(&if_mreq), sizeof(if_mreq));
            }
        }

        char buf[2048];
        while (running_.load()) {
            sockaddr_in from{};
#if defined(_WIN32)
            int flen = sizeof(from);
#else
            socklen_t flen = sizeof(from);
#endif
            int n = ::recvfrom(s, buf, sizeof(buf) - 1, 0, reinterpret_cast<sockaddr*>(&from), &flen);
            if (n > 0) {
                buf[n] = '\0';
                std::string kind;
                MdnsService svc{};
                if (parse_packet(std::string(buf, static_cast<size_t>(n)), kind, svc)) {
                    // Always prefer the actual UDP source IPv4 when non-loopback so multi-NIC
                    // devices (WSL/VPN/cellular + Wi-Fi) advertise the reachable LAN address.
                    uint32_t from_h = ntohl(from.sin_addr.s_addr);
                    if (from_h != 0 && (from_h >> 24) != 127) {
                        char ipb[INET_ADDRSTRLEN]{};
                        if (inet_ntop(AF_INET, &from.sin_addr, ipb, sizeof(ipb))) svc.host = ipb;
                    } else if (svc.host.empty() || svc.host == "127.0.0.1") {
                        char ipb[INET_ADDRSTRLEN]{};
                        if (inet_ntop(AF_INET, &from.sin_addr, ipb, sizeof(ipb))) svc.host = ipb;
                    }
                    Mdns::ServiceCallback cb;
                    bool fire_added = false;
                    bool should_fire = false;
                    {
                        std::lock_guard<std::mutex> lk(mu_);
                        if (kind == "QUERY") {
                            for (const auto& [_, ps] : published_) {
                                if (svc.service_type.empty() || ps.service_type == svc.service_type) {
                                    // Reply both via direct unicast to the querying peer AND multicast/broadcast!
                                    send_packet_locked("ANNOUNCE", ps, &from.sin_addr);
                                }
                            }
                        } else if (browse_cb_ && (browse_type_.empty() || svc.service_type == browse_type_)) {
                            // Ignore self-published exact matches
                            if (published_.find(svc.name) == published_.end()) {
                                cb = browse_cb_;
                                if (kind == "GOODBYE") {
                                    if (seen_.erase(svc.name) > 0) {
                                        should_fire = true;
                                        fire_added = false;
                                    }
                                } else {
                                    seen_[svc.name] = SeenPeer{svc, std::chrono::steady_clock::now()};
                                    should_fire = true;
                                    fire_added = true;
                                }
                            }
                        }
                    }
                    if (should_fire && cb) cb(svc, fire_added);
                }
            }

            // Expire stale peers after 12 seconds of silence
            std::vector<MdnsService> expired;
            Mdns::ServiceCallback cb;
            {
                std::lock_guard<std::mutex> lk(mu_);
                cb = browse_cb_;
                auto now = std::chrono::steady_clock::now();
                for (auto it = seen_.begin(); it != seen_.end(); ) {
                    if (std::chrono::duration_cast<std::chrono::seconds>(now - it->second.last_seen).count() >= 12) {
                        expired.push_back(it->second.svc);
                        it = seen_.erase(it);
                    } else {
                        ++it;
                    }
                }
            }
            if (cb) {
                for (const auto& ex : expired) cb(ex, false);
            }
        }
#if defined(_WIN32)
        ::closesocket(s);
#else
        ::close(s);
#endif
    }

    void tx_loop() {
        while (running_.load()) {
            {
                std::lock_guard<std::mutex> lk(mu_);
                for (const auto& [_, svc] : published_) {
                    send_packet_locked("ANNOUNCE", svc);
                }
            }
            for (int i = 0; i < 20 && running_.load(); ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        }
    }

    std::mutex mu_;
    std::atomic<bool> running_{false};
    std::unordered_map<std::string, MdnsService> published_;
    std::string browse_type_;
    Mdns::ServiceCallback browse_cb_;
    std::unordered_map<std::string, SeenPeer> seen_;
    std::thread rx_thread_;
    std::thread tx_thread_;
};

} // namespace

void Mdns::set_backend(Backend b) { std::lock_guard<std::mutex> lk(g_native_mu); g_mdns = std::move(b); }
Status Mdns::browse(const std::string& service_type, ServiceCallback cb) {
    std::function<Status(const std::string&, ServiceCallback)> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_mdns.browse; }
    return fn ? fn(service_type, std::move(cb)) : BuiltinLanMdns::instance().browse(service_type, std::move(cb));
}
void Mdns::stop_browse() {
    std::function<void()> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_mdns.stop_browse; }
    if (fn) fn(); else BuiltinLanMdns::instance().stop_browse();
}
Status Mdns::publish(const MdnsService& service) {
    std::function<Status(const MdnsService&)> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_mdns.publish; }
    return fn ? fn(service) : BuiltinLanMdns::instance().publish(service);
}
Status Mdns::unpublish(const std::string& name) {
    std::function<Status(const std::string&)> fn;
    { std::lock_guard<std::mutex> lk(g_native_mu); fn = g_mdns.unpublish; }
    return fn ? fn(name) : BuiltinLanMdns::instance().unpublish(name);
}
std::string Mdns::local_ipv4() {
    return BuiltinLanMdns::detect_local_ipv4();
}

} // namespace pixelzero::native
