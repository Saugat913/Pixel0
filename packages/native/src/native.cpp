#include "pixelzero/native/native.hpp"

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
// These optional async APIs do not have a platform implementation yet.
// Preserve Runtime cancellation and never report a simulated OS operation as successful.
template <typename T>
Promise<T> unsupported(Runtime& rt, CancellationToken cancel) {
    return rt.run_async<T>([]() -> Result<T> {
        return Err<T>(Status::Unsupported("Native operation unavailable on this backend"));
    }, cancel);
}
} // namespace

Promise<PathHandle> FilePicker::pick_file(Runtime& rt, FilePickerOptions /*opts*/, CancellationToken cancel) {
    return unsupported<PathHandle>(rt, cancel);
}

Promise<PathHandle> FilePicker::save_export(Runtime& rt, std::string /*suggested_name*/, std::string /*mime_type*/, CancellationToken cancel) {
    return unsupported<PathHandle>(rt, cancel);
}

Promise<PathHandle> Camera::capture_photo(Runtime& rt, CancellationToken cancel) {
    return unsupported<PathHandle>(rt, cancel);
}

Promise<PermissionStatus> Permissions::request(Runtime& rt, Permission /*perm*/, CancellationToken cancel) {
    return unsupported<PermissionStatus>(rt, cancel);
}

Promise<LocationFix> Location::current_position(Runtime& rt, CancellationToken cancel) {
    return unsupported<LocationFix>(rt, cancel);
}

Promise<bool> Biometrics::authenticate(Runtime& rt, std::string /*reason*/, CancellationToken cancel) {
    return unsupported<bool>(rt, cancel);
}

Promise<bool> Haptics::impact(Runtime& rt, HapticStyle /*style*/, CancellationToken cancel) {
    return unsupported<bool>(rt, cancel);
}

Promise<bool> Clipboard::set_text(Runtime& rt, std::string /*text*/, CancellationToken cancel) {
    return unsupported<bool>(rt, cancel);
}

Promise<std::string> Clipboard::get_text(Runtime& rt, CancellationToken cancel) {
    return unsupported<std::string>(rt, cancel);
}

Promise<bool> ShareSheet::share_text(Runtime& rt, std::string /*text*/, CancellationToken cancel) {
    return unsupported<bool>(rt, cancel);
}

Promise<SensorReading> Sensors::sample_accelerometer(Runtime& rt, CancellationToken cancel) {
    return unsupported<SensorReading>(rt, cancel);
}

} // namespace pixelzero::native
