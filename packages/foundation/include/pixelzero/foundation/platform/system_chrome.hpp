#pragma once

#include "pixelzero/foundation/render/glass.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace pixelzero {

enum class DeviceOrientation : uint8_t {
    PortraitUp = 0,
    PortraitDown,
    LandscapeLeft,
    LandscapeRight
};

enum class SystemUiMode : uint8_t {
    EdgeToEdge = 0,   // Transparent status & navigation bars; app renders edge-to-edge
    Manual,           // Explicitly show/hide Top (status bar) and Bottom (navigation bar)
    LeanBack,         // Full screen; tap anywhere to reveal system bars
    Immersive,        // Full screen; swipe from edge to reveal system bars
    ImmersiveSticky   // True full screen; edge swipe shows translucent bars that auto-hide
};

enum class SystemUiOverlay : uint8_t {
    Top = 0,          // Status bar
    Bottom            // Navigation bar
};

enum class SystemUiBrightness : uint8_t {
    Light = 0,        // Light icons/text (best on dark / OLED backgrounds)
    Dark              // Dark icons/text (best on light backgrounds)
};

struct SystemUiOverlayStyle {
    std::optional<Color> status_bar_color;
    std::optional<SystemUiBrightness> status_bar_icon_brightness;
    std::optional<bool> status_bar_contrast_enforced;
    std::optional<Color> navigation_bar_color;
    std::optional<SystemUiBrightness> navigation_bar_icon_brightness;
    std::optional<bool> navigation_bar_contrast_enforced;

    // Light icons on transparent bars (ideal for dark OLED / iOS 26-27 dark themes)
    static SystemUiOverlayStyle light() noexcept {
        return SystemUiOverlayStyle{
            .status_bar_color = Color{0, 0, 0, 0},
            .status_bar_icon_brightness = SystemUiBrightness::Light,
            .status_bar_contrast_enforced = false,
            .navigation_bar_color = Color{0, 0, 0, 0},
            .navigation_bar_icon_brightness = SystemUiBrightness::Light,
            .navigation_bar_contrast_enforced = false
        };
    }

    // Dark icons on transparent bars (ideal for light themes)
    static SystemUiOverlayStyle dark() noexcept {
        return SystemUiOverlayStyle{
            .status_bar_color = Color{0, 0, 0, 0},
            .status_bar_icon_brightness = SystemUiBrightness::Dark,
            .status_bar_contrast_enforced = false,
            .navigation_bar_color = Color{0, 0, 0, 0},
            .navigation_bar_icon_brightness = SystemUiBrightness::Dark,
            .navigation_bar_contrast_enforced = false
        };
    }
};

struct SystemChromeConfig {
    std::optional<std::vector<DeviceOrientation>> orientations;
    std::optional<bool> lock_current_orientation;
    std::optional<SystemUiMode> ui_mode;
    std::vector<SystemUiOverlay> overlays = {SystemUiOverlay::Top, SystemUiOverlay::Bottom};
    std::optional<SystemUiOverlayStyle> overlay_style;
    std::optional<bool> keep_screen_on;
};

// Platform-decoupled SystemChrome API for configuring edge-to-edge, status/nav bar appearance,
// orientation locks, and keep-screen-on behavior.
class SystemChrome {
public:
    using PlatformApplyCallback = std::function<void(const SystemChromeConfig&)>;

    static void set_platform_handler(PlatformApplyCallback cb) {
        handler_storage() = std::move(cb);
    }

    static void set_preferred_orientations(std::vector<DeviceOrientation> orientations) {
        active_storage().orientations = std::move(orientations);
        active_storage().lock_current_orientation = false;
        notify_platform();
    }

    static void set_enabled_system_ui_mode(
        SystemUiMode mode,
        std::vector<SystemUiOverlay> overlays = {SystemUiOverlay::Top, SystemUiOverlay::Bottom}) {
        active_storage().ui_mode = mode;
        active_storage().overlays = std::move(overlays);
        notify_platform();
    }

    static void set_system_ui_overlay_style(const SystemUiOverlayStyle& style) {
        active_storage().overlay_style = style;
        notify_platform();
    }

    static void set_keep_screen_on(bool keep_on) {
        active_storage().keep_screen_on = keep_on;
        notify_platform();
    }

    static void apply_config(const SystemChromeConfig& config) {
        active_storage() = config;
        notify_platform();
    }

    [[nodiscard]] static const SystemChromeConfig& active_config() noexcept {
        return active_storage();
    }

private:
    static SystemChromeConfig& active_storage() noexcept {
        static SystemChromeConfig cfg{};
        return cfg;
    }

    static PlatformApplyCallback& handler_storage() noexcept {
        static PlatformApplyCallback cb{};
        return cb;
    }

    static void notify_platform() {
        if (auto& h = handler_storage()) h(active_storage());
    }
};

} // namespace pixelzero
