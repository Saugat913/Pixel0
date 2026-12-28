#pragma once

#include <cstdint>
#include <string_view>

namespace pixelzero {

enum class TargetPlatform : uint8_t {
    Windows = 0,
    Linux,
    MacOS,
    Android,
    IOS,
    Unknown
};

enum class DeviceFormFactor : uint8_t {
    Phone = 0,
    Tablet,
    Desktop
};

enum class RendererBackendKind : uint8_t {
    Vulkan = 0,
    Metal,
    Software
};

enum class WindowServerKind : uint8_t {
    Win32 = 0,
    Cocoa,
    X11,
    Wayland,
    AndroidNative,
    UIKit,
    Headless
};

struct PlatformCapabilities {
    TargetPlatform platform = TargetPlatform::Unknown;
    RendererBackendKind default_renderer = RendererBackendKind::Software;
    WindowServerKind window_server = WindowServerKind::Headless;
    bool is_desktop = false;
    bool is_mobile = false;
    bool supports_window_management = false;
    bool supports_window_positioning = false;
    bool supports_exclusive_fullscreen = false;
    bool supports_borderless_fullscreen = false;
    bool supports_multi_monitor = false;
    bool supports_custom_cursor = false;
};

[[nodiscard]] constexpr TargetPlatform compile_time_platform() noexcept {
#if defined(__ANDROID__)
    return TargetPlatform::Android;
#elif defined(_WIN32)
    return TargetPlatform::Windows;
#elif defined(__APPLE__)
#  include <TargetConditionals.h>
#  if defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE
    return TargetPlatform::IOS;
#  else
    return TargetPlatform::MacOS;
#  endif
#elif defined(__linux__)
    return TargetPlatform::Linux;
#else
    return TargetPlatform::Unknown;
#endif
}

[[nodiscard]] constexpr bool is_desktop_platform(TargetPlatform p) noexcept {
    return p == TargetPlatform::Windows || p == TargetPlatform::Linux || p == TargetPlatform::MacOS;
}

[[nodiscard]] constexpr bool is_mobile_platform(TargetPlatform p) noexcept {
    return p == TargetPlatform::Android || p == TargetPlatform::IOS;
}

[[nodiscard]] constexpr RendererBackendKind default_renderer_for(TargetPlatform p) noexcept {
    switch (p) {
        case TargetPlatform::Windows:
        case TargetPlatform::Linux:
        case TargetPlatform::Android:
            return RendererBackendKind::Vulkan;
        case TargetPlatform::MacOS:
        case TargetPlatform::IOS:
            return RendererBackendKind::Metal;
        default:
            return RendererBackendKind::Software;
    }
}

[[nodiscard]] constexpr std::string_view platform_name(TargetPlatform p) noexcept {
    switch (p) {
        case TargetPlatform::Windows: return "Windows";
        case TargetPlatform::Linux:   return "Linux";
        case TargetPlatform::MacOS:   return "macOS";
        case TargetPlatform::Android: return "Android";
        case TargetPlatform::IOS:     return "iOS";
        default:                      return "Unknown";
    }
}

[[nodiscard]] inline PlatformCapabilities capabilities_for_platform(
    TargetPlatform p,
    WindowServerKind ws = WindowServerKind::Headless) noexcept {
    PlatformCapabilities caps{};
    caps.platform = p;
    caps.default_renderer = default_renderer_for(p);
    caps.is_desktop = is_desktop_platform(p);
    caps.is_mobile = is_mobile_platform(p);

    if (p == TargetPlatform::Windows) {
        caps.window_server = (ws == WindowServerKind::Headless) ? WindowServerKind::Win32 : ws;
        caps.supports_window_management = true;
        caps.supports_window_positioning = true;
        caps.supports_exclusive_fullscreen = true;
        caps.supports_borderless_fullscreen = true;
        caps.supports_multi_monitor = true;
        caps.supports_custom_cursor = true;
    } else if (p == TargetPlatform::MacOS) {
        caps.window_server = (ws == WindowServerKind::Headless) ? WindowServerKind::Cocoa : ws;
        caps.supports_window_management = true;
        caps.supports_window_positioning = true;
        caps.supports_exclusive_fullscreen = true;
        caps.supports_borderless_fullscreen = true;
        caps.supports_multi_monitor = true;
        caps.supports_custom_cursor = true;
    } else if (p == TargetPlatform::Linux) {
        caps.window_server = (ws == WindowServerKind::Headless) ? WindowServerKind::X11 : ws;
        caps.supports_window_management = true;
        // Wayland intentionally forbids client-driven absolute window positioning
        caps.supports_window_positioning = (caps.window_server != WindowServerKind::Wayland);
        caps.supports_exclusive_fullscreen = true;
        caps.supports_borderless_fullscreen = true;
        caps.supports_multi_monitor = true;
        caps.supports_custom_cursor = true;
    } else if (p == TargetPlatform::Android) {
        caps.window_server = WindowServerKind::AndroidNative;
    } else if (p == TargetPlatform::IOS) {
        caps.window_server = WindowServerKind::UIKit;
    }
    return caps;
}

} // namespace pixelzero
