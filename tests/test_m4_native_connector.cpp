#include "pixelzero/native/native.hpp"

#include <atomic>
#include <cassert>
#include <cstring>
#include <cstdlib>
#include <iostream>
#include <thread>

using namespace pixelzero;

static std::atomic<std::thread::id> g_connector_tid{};

extern "C" int32_t my_custom_device_echo(const char* input, char* out_buf, int32_t out_cap) {
    g_connector_tid.store(std::this_thread::get_id(), std::memory_order_release);
    std::string resp = std::string("native_echo:") + (input ? input : "");
    if (static_cast<int32_t>(resp.size()) + 1 > out_cap) return -1;
    std::memcpy(out_buf, resp.c_str(), resp.size() + 1);
    return static_cast<int32_t>(resp.size());
}

int main() {
    Runtime rt(2);

    // 1) Register and invoke custom extern "C" connector off the UI thread
    connector::BridgeRegistry::instance().register_symbol("my_custom_device_echo", &my_custom_device_echo);

    bool cb_ran_on_ui = false;
    auto p1 = connector::invoke(rt, "my_custom_device_echo", "hello_pixelzero");
    p1.then([&](const std::string& val) {
        assert(val == "native_echo:hello_pixelzero");
        cb_ran_on_ui = (std::this_thread::get_id() == rt.ui_thread_id());
    });

    auto r1 = p1.wait();
    assert(r1.has_value() && r1.value() == "native_echo:hello_pixelzero");
    // Connector executed off UI thread!
    assert(g_connector_tid.load() != rt.ui_thread_id());

    while (!cb_ran_on_ui) {
        rt.pump_ui_events();
        std::this_thread::yield();
    }
    assert(cb_ran_on_ui);

    // Missing platform implementations must fail explicitly, even in release builds.
    auto unavailable = [](auto result) {
        if (result.has_value() || result.error().domain != ErrorDomain::Unsupported) {
            std::cerr << "Expected an unsupported native operation\n";
            std::exit(1);
        }
    };
    unavailable(native::FilePicker::pick_file(rt).wait());
    unavailable(native::FilePicker::save_export(rt, "sample", "text/plain").wait());
    unavailable(native::Camera::capture_photo(rt).wait());
    unavailable(native::Permissions::request(rt, native::Permission::Camera).wait());
    unavailable(native::Location::current_position(rt).wait());
    unavailable(native::Biometrics::authenticate(rt, "Test").wait());
    unavailable(native::Haptics::impact(rt, native::HapticStyle::Light).wait());
    unavailable(native::Clipboard::set_text(rt, "sample").wait());
    unavailable(native::Clipboard::get_text(rt).wait());
    unavailable(native::ShareSheet::share_text(rt, "sample").wait());
    unavailable(native::Sensors::sample_accelerometer(rt).wait());

    std::cout << "[PASS] M4 Connector Bridge & Native Package tests passed!\n";
    return 0;
}
