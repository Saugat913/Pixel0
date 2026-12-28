#include "pixelzero/native/native.hpp"

#include <atomic>
#include <mutex>

namespace pixelzero::connector {

BridgeRegistry& BridgeRegistry::instance() {
    static BridgeRegistry reg;
    return reg;
}

void BridgeRegistry::register_symbol(std::string_view name, RawConnectorFn fn) {
    std::lock_guard<std::mutex> lock(mutex_);
    symbols_[std::string(name)] = fn;
}

RawConnectorFn BridgeRegistry::lookup(std::string_view name) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = symbols_.find(std::string(name));
    return (it == symbols_.end()) ? nullptr : it->second;
}

Promise<std::string> invoke(Runtime& rt, std::string_view symbol_name,
                            std::string payload, CancellationToken cancel) {
    std::string sym(symbol_name);
    return rt.run_async<std::string>([sym = std::move(sym), payload = std::move(payload)]() -> Result<std::string> {
        auto fn = BridgeRegistry::instance().lookup(sym);
        if (!fn) {
            return Err<std::string>(Status::Error(ErrorDomain::Native, 404, "Connector symbol not registered: " + sym));
        }
        std::string buf(4096, '\0');
        int32_t rc = fn(payload.c_str(), buf.data(), static_cast<int32_t>(buf.size()));
        if (rc < 0) {
            return Err<std::string>(Status::Error(ErrorDomain::Native, rc, "Connector bridge returned error"));
        }
        buf.resize(static_cast<size_t>(rc));
        return buf;
    }, cancel);
}

} // namespace pixelzero::connector

namespace pixelzero::native {

namespace {
std::atomic<uint64_t> g_next_path_id{1};
std::mutex g_clipboard_mutex;
std::string g_clipboard_text;
} // namespace

Promise<PathHandle> FilePicker::pick_file(Runtime& rt, FilePickerOptions opts, CancellationToken cancel) {
    return rt.run_async<PathHandle>([opts = std::move(opts)]() -> Result<PathHandle> {
        std::string mime = opts.mime_types.empty() ? "*/*" : opts.mime_types.front();
        uint64_t id = g_next_path_id.fetch_add(1, std::memory_order_relaxed);
#if defined(PIXELZERO_PLATFORM_ANDROID)
        return PathHandle{id, PathBackend::AndroidSafUri, "content://dev.pixelzero.saf/doc/" + std::to_string(id), "selected.bin", mime};
#elif defined(PIXELZERO_PLATFORM_IOS)
        return PathHandle{id, PathBackend::IosSecurityScopedBookmark, "bookmark://pixelzero.ios/doc/" + std::to_string(id), "selected.bin", mime};
#else
        return PathHandle{id, PathBackend::LocalVirtual, "pixelzero://picker/doc/" + std::to_string(id), "selected.bin", mime};
#endif
    }, cancel);
}

Promise<PathHandle> FilePicker::save_export(Runtime& rt, std::string suggested_name, std::string mime_type, CancellationToken cancel) {
    return rt.run_async<PathHandle>([name = std::move(suggested_name), mime = std::move(mime_type)]() -> Result<PathHandle> {
        uint64_t id = g_next_path_id.fetch_add(1, std::memory_order_relaxed);
        return PathHandle{id, PathBackend::LocalVirtual, "pixelzero://export/" + name, name, mime};
    }, cancel);
}

Promise<PathHandle> Camera::capture_photo(Runtime& rt, CancellationToken cancel) {
    return rt.run_async<PathHandle>([]() -> Result<PathHandle> {
        uint64_t id = g_next_path_id.fetch_add(1, std::memory_order_relaxed);
        return PathHandle{id, PathBackend::LocalVirtual, "pixelzero://camera/photo_" + std::to_string(id) + ".jpg", "photo.jpg", "image/jpeg"};
    }, cancel);
}

Promise<PermissionStatus> Permissions::request(Runtime& rt, Permission /*perm*/, CancellationToken cancel) {
    return rt.run_async<PermissionStatus>([]() -> Result<PermissionStatus> {
        return PermissionStatus::Granted;
    }, cancel);
}

Promise<LocationFix> Location::current_position(Runtime& rt, CancellationToken cancel) {
    return rt.run_async<LocationFix>([]() -> Result<LocationFix> {
        return LocationFix{.latitude = 27.7172, .longitude = 85.3240, .accuracy_meters = 5.0, .timestamp_ms = 1};
    }, cancel);
}

Promise<bool> Biometrics::authenticate(Runtime& rt, std::string /*reason*/, CancellationToken cancel) {
    return rt.run_async<bool>([]() -> Result<bool> { return true; }, cancel);
}

Promise<bool> Haptics::impact(Runtime& rt, HapticStyle /*style*/, CancellationToken cancel) {
    return rt.run_async<bool>([]() -> Result<bool> { return true; }, cancel);
}

Promise<bool> Clipboard::set_text(Runtime& rt, std::string text, CancellationToken cancel) {
    return rt.run_async<bool>([text = std::move(text)]() -> Result<bool> {
        std::lock_guard<std::mutex> lock(g_clipboard_mutex);
        g_clipboard_text = text;
        return true;
    }, cancel);
}

Promise<std::string> Clipboard::get_text(Runtime& rt, CancellationToken cancel) {
    return rt.run_async<std::string>([]() -> Result<std::string> {
        std::lock_guard<std::mutex> lock(g_clipboard_mutex);
        return g_clipboard_text;
    }, cancel);
}

Promise<bool> ShareSheet::share_text(Runtime& rt, std::string /*text*/, CancellationToken cancel) {
    return rt.run_async<bool>([]() -> Result<bool> { return true; }, cancel);
}

Promise<SensorReading> Sensors::sample_accelerometer(Runtime& rt, CancellationToken cancel) {
    return rt.run_async<SensorReading>([]() -> Result<SensorReading> {
        return SensorReading{.x = 0.0f, .y = 9.81f, .z = 0.0f, .timestamp_ms = 1};
    }, cancel);
}

} // namespace pixelzero::native
