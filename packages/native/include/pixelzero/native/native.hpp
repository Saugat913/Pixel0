#pragma once

#include "pixelzero/foundation/handle.hpp"
#include "pixelzero/foundation/promise.hpp"
#include "pixelzero/foundation/runtime.hpp"
#include "pixelzero/native/connector.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace pixelzero::native {

enum class PathBackend : uint8_t {
    AndroidSafUri = 0,
    IosSecurityScopedBookmark,
    LocalVirtual
};

// Abstracts Android SAF content:// URIs & iOS security-scoped bookmarks
struct PathHandle {
    uint64_t id = 0;
    PathBackend backend = PathBackend::LocalVirtual;
    std::string uri;
    std::string display_name;
    std::string mime_type;

    [[nodiscard]] bool is_valid() const noexcept { return id != 0 && !uri.empty(); }
};

enum class Permission : uint8_t {
    Camera = 0,
    Photos,
    LocationWhenInUse,
    Microphone,
    Notifications,
    Biometrics
};

enum class PermissionStatus : uint8_t {
    Granted = 0,
    Denied,
    PermanentlyDenied,
    Restricted
};

enum class HapticStyle : uint8_t {
    Light = 0,
    Medium,
    Heavy,
    Selection,
    Success,
    Error
};

struct LocationFix {
    double latitude = 0.0;
    double longitude = 0.0;
    double accuracy_meters = 0.0;
    uint64_t timestamp_ms = 0;
};

struct SensorReading {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    uint64_t timestamp_ms = 0;
};

struct FilePickerOptions {
    std::vector<std::string> mime_types{"*/*"};
    bool allow_multiple = false;
};

// OS Capability Facades (all async, off-UI-thread by default, returning Promise<Result<T>>)
class FilePicker {
public:
    static Promise<PathHandle> pick_file(Runtime& rt, FilePickerOptions opts = {}, CancellationToken cancel = {});
    static Promise<PathHandle> save_export(Runtime& rt, std::string suggested_name, std::string mime_type, CancellationToken cancel = {});
};

class Camera {
public:
    static Promise<PathHandle> capture_photo(Runtime& rt, CancellationToken cancel = {});
};

class Permissions {
public:
    static Promise<PermissionStatus> request(Runtime& rt, Permission perm, CancellationToken cancel = {});
};

class Location {
public:
    static Promise<LocationFix> current_position(Runtime& rt, CancellationToken cancel = {});
};

class Biometrics {
public:
    static Promise<bool> authenticate(Runtime& rt, std::string reason, CancellationToken cancel = {});
};

class Haptics {
public:
    static Promise<bool> impact(Runtime& rt, HapticStyle style, CancellationToken cancel = {});
};

class Clipboard {
public:
    static Promise<bool> set_text(Runtime& rt, std::string text, CancellationToken cancel = {});
    static Promise<std::string> get_text(Runtime& rt, CancellationToken cancel = {});
};

class ShareSheet {
public:
    static Promise<bool> share_text(Runtime& rt, std::string text, CancellationToken cancel = {});
};

class Sensors {
public:
    static Promise<SensorReading> sample_accelerometer(Runtime& rt, CancellationToken cancel = {});
};

} // namespace pixelzero::native
