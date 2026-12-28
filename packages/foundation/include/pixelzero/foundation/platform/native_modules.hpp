#pragma once

// Pixel0 Essential Native Modules — unified cross-platform C++23 API for
// Android, iOS, Windows, Linux, and macOS with zero platform headers in user code.

#include "pixelzero/foundation/platform/platform_capabilities.hpp"
#include "pixelzero/foundation/status.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace pixelzero::native {

// ===========================================================================
// 1. Device Capabilities (Camera, Microphone, Location, Notifications, Vibration, Sensors)
// ===========================================================================

enum class CameraLens : uint8_t { Back = 0, Front, External };

struct CameraDevice {
    std::string id;
    std::string name;
    CameraLens lens = CameraLens::Back;
};

struct MediaCaptureResult {
    std::string file_path;
    std::string mime_type;
    uint32_t width = 0;
    uint32_t height = 0;
    float duration_sec = 0.0f;
};

class Camera {
public:
    struct Backend {
        std::function<std::vector<CameraDevice>()> list_cameras;
        std::function<Result<MediaCaptureResult>(CameraLens)> take_photo;
        std::function<Result<MediaCaptureResult>(CameraLens, float max_sec)> record_video;
    };
    static void set_backend(Backend b);
    [[nodiscard]] static std::vector<CameraDevice> list_cameras();
    static Result<MediaCaptureResult> take_photo(CameraLens lens = CameraLens::Back);
    static Result<MediaCaptureResult> record_video(CameraLens lens = CameraLens::Back, float max_sec = 60.0f);
};

class Microphone {
public:
    struct Backend {
        std::function<Status(const std::string& output_path)> start_recording;
        std::function<Result<MediaCaptureResult>()> stop_recording;
        std::function<bool()> is_recording;
    };
    static void set_backend(Backend b);
    static Status start_recording(const std::string& output_path);
    static Result<MediaCaptureResult> stop_recording();
    [[nodiscard]] static bool is_recording();
};

struct GeoCoordinate {
    double latitude = 0.0;
    double longitude = 0.0;
    double altitude_m = 0.0;
    float accuracy_m = 0.0f;
    uint64_t timestamp_ms = 0;
};

class Location {
public:
    using UpdateCallback = std::function<void(const GeoCoordinate&)>;
    struct Backend {
        std::function<Result<GeoCoordinate>()> current_position;
        std::function<Status(UpdateCallback)> start_updates;
        std::function<void()> stop_updates;
    };
    static void set_backend(Backend b);
    static Result<GeoCoordinate> current_position();
    static Status start_updates(UpdateCallback cb);
    static void stop_updates();
};

struct LocalNotification {
    std::string id;
    std::string title;
    std::string body;
    std::string payload;
    uint32_t delay_seconds = 0;
};

class Notifications {
public:
    struct Backend {
        std::function<Status(const LocalNotification&)> show;
        std::function<Status(const std::string& id)> cancel;
        std::function<Status()> cancel_all;
        std::function<Result<std::string>()> get_push_token;
    };
    static void set_backend(Backend b);
    static Status show(const LocalNotification& n);
    static Status cancel(const std::string& id);
    static Status cancel_all();
    static Result<std::string> get_push_token();
};

enum class HapticStyle : uint8_t { Light = 0, Medium, Heavy, Selection, Success, Warning, Error };

class Vibration {
public:
    struct Backend {
        std::function<Status(uint32_t duration_ms)> vibrate;
        std::function<Status(HapticStyle)> haptic;
    };
    static void set_backend(Backend b);
    static Status vibrate(uint32_t duration_ms = 40);
    static Status haptic(HapticStyle style = HapticStyle::Medium);
};

struct Vec3Sample {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    uint64_t timestamp_ms = 0;
};

class Sensors {
public:
    using Vec3Callback = std::function<void(const Vec3Sample&)>;
    using HeadingCallback = std::function<void(float degrees_north)>;
    struct Backend {
        std::function<Status(Vec3Callback)> watch_accelerometer;
        std::function<Status(Vec3Callback)> watch_gyroscope;
        std::function<Status(HeadingCallback)> watch_compass;
        std::function<void()> stop_all;
    };
    static void set_backend(Backend b);
    static Status watch_accelerometer(Vec3Callback cb);
    static Status watch_gyroscope(Vec3Callback cb);
    static Status watch_compass(HeadingCallback cb);
    static void stop_all();
};

// ===========================================================================
// 2. Storage & Files (FileSystem, SecureStorage, Preferences, FilePicker, MediaPicker, Clipboard)
// ===========================================================================

class FileSystem {
public:
    static void set_app_name(const std::string& app_name);
    static std::string app_name();
    static std::string app_data_dir();
    static std::string app_documents_dir();
    static std::string downloads_dir();
    static std::string app_cache_dir();
    static std::string temp_dir();
    static bool exists(const std::string& path);
    static Status create_dir(const std::string& path);
    static Status remove(const std::string& path);
    static Result<std::string> read_text(const std::string& path);
    static Status write_text(const std::string& path, const std::string& content);
    static Result<std::vector<uint8_t>> read_bytes(const std::string& path);
    static Status write_bytes(const std::string& path, const std::vector<uint8_t>& data);
    static Result<std::vector<std::string>> list_dir(const std::string& path);
    static Status open_file(const std::string& path);
    static Status reveal_in_explorer(const std::string& path);
    static void set_open_handlers(std::function<Status(const std::string&)> open_fn,
                                  std::function<Status(const std::string&)> reveal_fn);
};

class SecureStorage {
public:
    struct Backend {
        std::function<Status(const std::string& key, const std::string& value)> write;
        std::function<Result<std::string>(const std::string& key)> read;
        std::function<Status(const std::string& key)> remove;
    };
    static void set_backend(Backend b);
    static Status write(const std::string& key, const std::string& value);
    static Result<std::string> read(const std::string& key);
    static Status remove(const std::string& key);
};

class Preferences {
public:
    static void configure_path(const std::string& file_path);
    static Status set_string(const std::string& key, const std::string& value);
    static std::optional<std::string> get_string(const std::string& key);
    static Status set_int(const std::string& key, int64_t value);
    static std::optional<int64_t> get_int(const std::string& key);
    static Status set_bool(const std::string& key, bool value);
    static std::optional<bool> get_bool(const std::string& key);
    static Status set_double(const std::string& key, double value);
    static std::optional<double> get_double(const std::string& key);
    static Status remove(const std::string& key);
    static Status clear();
};

struct FileFilter {
    std::string label;
    std::vector<std::string> extensions; // e.g. {"png", "jpg"}
};

class FilePicker {
public:
    struct Backend {
        std::function<Result<std::vector<std::string>>(const std::vector<FileFilter>&, bool allow_multiple)> pick_files;
        std::function<Result<std::string>(const std::string& suggested_name, const std::vector<FileFilter>&)> save_file;
        std::function<Result<std::string>()> pick_directory;
    };
    static void set_backend(Backend b);
    static Result<std::vector<std::string>> pick_files(const std::vector<FileFilter>& filters = {}, bool allow_multiple = false);
    static Result<std::string> save_file(const std::string& suggested_name, const std::vector<FileFilter>& filters = {});
    static Result<std::string> pick_directory();
};

class MediaPicker {
public:
    static Result<std::vector<std::string>> pick_images(bool allow_multiple = false);
    static Result<std::vector<std::string>> pick_videos(bool allow_multiple = false);
};

class Clipboard {
public:
    struct Backend {
        std::function<Status(const std::string& text)> set_text;
        std::function<Result<std::string>()> get_text;
    };
    static void set_backend(Backend b);
    static Status copy(const std::string& text);
    static Result<std::string> paste();
};

// ===========================================================================
// 3. Operating System Integration
//    (Permissions, AppLifecycle, DeviceInfo, NetworkConnectivity, UrlLauncher, Share, DeepLinks, AppInfo, SystemTheme)
// ===========================================================================

enum class Permission : uint8_t {
    Camera = 0,
    Microphone,
    Location,
    Notifications,
    Storage,
    Photos,
    Bluetooth,
    NearbyWifi,
    Nfc
};

enum class PermissionState : uint8_t {
    Granted = 0,
    Denied,
    PermanentlyDenied,
    Restricted,
    Unsupported
};

class Permissions {
public:
    struct Backend {
        std::function<PermissionState(Permission)> check;
        std::function<PermissionState(Permission)> request;
        std::function<Status()> open_app_settings;
    };
    static void set_backend(Backend b);
    [[nodiscard]] static PermissionState check(Permission p);
    static PermissionState request(Permission p);
    static Status open_app_settings();
};

enum class LifecycleEvent : uint8_t { Launch = 0, Resume, Pause, Terminate };

class AppLifecycle {
public:
    using Callback = std::function<void(LifecycleEvent)>;
    static uint64_t add_listener(Callback cb);
    static void remove_listener(uint64_t token);
    static void dispatch(LifecycleEvent ev);
    [[nodiscard]] static LifecycleEvent current_state() noexcept;
};

struct DeviceInfoData {
    TargetPlatform platform = compile_time_platform();
    std::string os_name;
    std::string os_version;
    std::string device_model;
    std::string cpu_arch;
    bool is_physical_device = true;
};

class DeviceInfo {
public:
    static void set_provider(std::function<DeviceInfoData()> fn);
    [[nodiscard]] static DeviceInfoData get();
};

enum class ConnectivityType : uint8_t { None = 0, WiFi, Cellular, Ethernet, Other };

class NetworkConnectivity {
public:
    using Listener = std::function<void(ConnectivityType)>;
    static void set_provider(std::function<ConnectivityType()> fn);
    [[nodiscard]] static ConnectivityType status();
    [[nodiscard]] static bool is_online() { return status() != ConnectivityType::None; }
    static uint64_t add_listener(Listener cb);
    static void remove_listener(uint64_t token);
    static void notify_changed(ConnectivityType next);
};

class UrlLauncher {
public:
    static void set_handler(std::function<Status(const std::string& url)> fn);
    static Status open(const std::string& url);
};

class Share {
public:
    using IncomingFilesCallback = std::function<void(const std::vector<std::string>& paths)>;
    struct Backend {
        std::function<Status(const std::string& text, const std::string& subject)> share_text;
        std::function<Status(const std::string& file_path, const std::string& mime_type)> share_file;
    };
    static void set_backend(Backend b);
    static Status share_text(const std::string& text, const std::string& subject = {});
    static Status share_file(const std::string& file_path, const std::string& mime_type = "*/*");

    // Inbound OS Share Sheet / Drag-and-Drop / Open-With files
    static uint64_t on_incoming_files(IncomingFilesCallback cb);
    static void remove_incoming_files_listener(uint64_t token);
    static void dispatch_incoming_files(const std::vector<std::string>& paths);
    [[nodiscard]] static std::vector<std::string> take_initial_incoming_files();
};

class DeepLinks {
public:
    using Callback = std::function<void(const std::string& url)>;
    static uint64_t on_link(Callback cb);
    static void remove_listener(uint64_t token);
    static void dispatch(const std::string& url);
    [[nodiscard]] static std::optional<std::string> initial_link();
};

struct AppInfoData {
    std::string name;
    std::string package_id;
    std::string version;
    uint32_t build_number = 1;
};

class AppInfo {
public:
    static void configure(AppInfoData info);
    [[nodiscard]] static AppInfoData get();
};

enum class SystemThemeMode : uint8_t { Dark = 0, Light };

class SystemTheme {
public:
    using Listener = std::function<void(SystemThemeMode)>;
    static void set_provider(std::function<SystemThemeMode()> fn);
    [[nodiscard]] static SystemThemeMode current();
    [[nodiscard]] static bool is_dark() { return current() == SystemThemeMode::Dark; }
    static uint64_t add_listener(Listener cb);
    static void remove_listener(uint64_t token);
    static void notify_changed(SystemThemeMode mode);
};

// ===========================================================================
// 4. Networking (HttpClient, WebSocket, DownloadManager, UploadManager)
// ===========================================================================

struct RestRequest {
    std::string method = "GET"; // GET, POST, PUT, DELETE, PATCH
    std::string url;
    std::map<std::string, std::string> headers;
    std::string body;
    long timeout_sec = 20;
};

struct RestResponse {
    long status_code = 0;
    std::string body;
    std::vector<std::string> set_cookies;
};

class HttpClient {
public:
    static Result<RestResponse> send(const RestRequest& req);
    static Result<RestResponse> get(const std::string& url, const std::map<std::string, std::string>& headers = {});
    static Result<RestResponse> post(const std::string& url, const std::string& body, const std::map<std::string, std::string>& headers = {});
    static Result<RestResponse> put(const std::string& url, const std::string& body, const std::map<std::string, std::string>& headers = {});
    static Result<RestResponse> del(const std::string& url, const std::map<std::string, std::string>& headers = {});
};

class WebSocket {
public:
    using MessageCallback = std::function<void(const std::string& payload, bool is_binary)>;
    using CloseCallback = std::function<void(int code, const std::string& reason)>;
    struct Backend {
        std::function<Status(const std::string& url, MessageCallback, CloseCallback)> connect;
        std::function<Status(const std::string& payload, bool is_binary)> send;
        std::function<void(int code, const std::string& reason)> close;
        std::function<bool()> is_connected;
    };

    WebSocket() = default;
    explicit WebSocket(Backend backend) : backend_(std::move(backend)) {}

    Status connect(const std::string& url, MessageCallback on_msg, CloseCallback on_close = {});
    Status send_text(const std::string& text);
    Status send_binary(const std::string& bytes);
    void close(int code = 1000, const std::string& reason = "normal");
    [[nodiscard]] bool is_connected() const;

private:
    Backend backend_{};
};

using TransferProgressCallback = std::function<void(uint64_t transferred_bytes, uint64_t total_bytes)>;

class DownloadManager {
public:
    static Status download(const std::string& url,
                           const std::string& destination_path,
                           TransferProgressCallback on_progress = {});
};

class UploadManager {
public:
    static Result<RestResponse> upload(const std::string& url,
                                       const std::string& file_path,
                                       const std::map<std::string, std::string>& headers = {},
                                       TransferProgressCallback on_progress = {});
};

// ===========================================================================
// 5. Connectivity & Hardware (NFC, WiFi, Bluetooth / BLE, mDNS / Bonjour)
// ===========================================================================

struct NdefRecord {
    std::string type; // e.g. "text/plain", "U" (URI), "application/json"
    std::vector<uint8_t> payload;
};

struct NfcTag {
    std::string id;
    std::string tech; // e.g. "Ndef", "IsoDep", "MifareClassic"
    std::vector<NdefRecord> records;
};

class Nfc {
public:
    using TagCallback = std::function<void(const NfcTag&)>;
    struct Backend {
        std::function<bool()> is_available;
        std::function<bool()> is_enabled;
        std::function<Status(TagCallback)> start_reading;
        std::function<void()> stop_reading;
        std::function<Status(const NdefRecord&)> write_ndef;
    };
    static void set_backend(Backend b);
    [[nodiscard]] static bool is_available();
    [[nodiscard]] static bool is_enabled();
    static Status start_reading(TagCallback on_tag);
    static void stop_reading();
    static Status write_ndef(const NdefRecord& record);
};

struct WifiNetworkInfo {
    std::string ssid;
    std::string bssid;
    int32_t rssi_dbm = 0;
    uint32_t frequency_mhz = 0;
    bool secured = true;
    std::string ipv4_address;
};

class WiFi {
public:
    struct Backend {
        std::function<bool()> is_enabled;
        std::function<Result<WifiNetworkInfo>()> current_network;
        std::function<Result<std::vector<WifiNetworkInfo>>()> scan_networks;
        std::function<Status(const std::string& ssid, const std::string& password)> connect;
        std::function<Status()> disconnect;
    };
    static void set_backend(Backend b);
    [[nodiscard]] static bool is_enabled();
    static Result<WifiNetworkInfo> current_network();
    static Result<std::vector<WifiNetworkInfo>> scan_networks();
    static Status connect(const std::string& ssid, const std::string& password = {});
    static Status disconnect();
};

struct BluetoothDeviceInfo {
    std::string address;
    std::string name;
    int32_t rssi_dbm = 0;
    bool paired = false;
    bool connected = false;
    std::vector<std::string> service_uuids;
};

class Bluetooth {
public:
    using DeviceCallback = std::function<void(const BluetoothDeviceInfo&)>;
    struct Backend {
        std::function<bool()> is_available;
        std::function<bool()> is_enabled;
        std::function<Status(DeviceCallback)> start_scan;
        std::function<void()> stop_scan;
        std::function<std::vector<BluetoothDeviceInfo>()> paired_devices;
        std::function<Status(const std::string& address)> connect;
        std::function<Status(const std::string& address)> disconnect;
        std::function<Status(const std::string& address, const std::string& service_uuid,
                             const std::string& char_uuid, const std::vector<uint8_t>& data)> write_characteristic;
    };
    static void set_backend(Backend b);
    [[nodiscard]] static bool is_available();
    [[nodiscard]] static bool is_enabled();
    static Status start_scan(DeviceCallback on_device);
    static void stop_scan();
    [[nodiscard]] static std::vector<BluetoothDeviceInfo> paired_devices();
    static Status connect(const std::string& address);
    static Status disconnect(const std::string& address);
    static Status write_characteristic(const std::string& address,
                                       const std::string& service_uuid,
                                       const std::string& char_uuid,
                                       const std::vector<uint8_t>& data);
};

struct MdnsService {
    std::string name;
    std::string service_type; // e.g. "_http._tcp.local.", "_pixel0._tcp."
    std::string host;
    uint16_t port = 0;
    std::map<std::string, std::string> txt_records;
};

class Mdns {
public:
    using ServiceCallback = std::function<void(const MdnsService& service, bool added)>;
    struct Backend {
        std::function<Status(const std::string& service_type, ServiceCallback)> browse;
        std::function<void()> stop_browse;
        std::function<Status(const MdnsService&)> publish;
        std::function<Status(const std::string& name)> unpublish;
    };
    static void set_backend(Backend b);
    static Status browse(const std::string& service_type, ServiceCallback on_service);
    static void stop_browse();
    static Status publish(const MdnsService& service);
    static Status unpublish(const std::string& name);
    [[nodiscard]] static std::string local_ipv4();
};

} // namespace pixelzero::native
