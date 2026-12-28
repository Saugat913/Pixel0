#pragma once

#include <algorithm>
#include <cstdint>
#include <string>

namespace pixelzero {

struct Color {
    uint8_t r = 0;
    uint8_t g = 0;
    uint8_t b = 0;
    uint8_t a = 255;

    static constexpr Color from_rgba(uint32_t hex) noexcept {
        return Color{
            static_cast<uint8_t>((hex >> 24) & 0xFF),
            static_cast<uint8_t>((hex >> 16) & 0xFF),
            static_cast<uint8_t>((hex >> 8) & 0xFF),
            static_cast<uint8_t>(hex & 0xFF)
        };
    }

    static constexpr Color from_rgb(uint32_t hex, uint8_t alpha = 255) noexcept {
        return Color{
            static_cast<uint8_t>((hex >> 16) & 0xFF),
            static_cast<uint8_t>((hex >> 8) & 0xFF),
            static_cast<uint8_t>(hex & 0xFF),
            alpha
        };
    }

    constexpr Color with_alpha(uint8_t alpha) const noexcept {
        return Color{r, g, b, alpha};
    }

    constexpr bool operator==(const Color&) const noexcept = default;
};

// Apple iOS 26/27 UIKit `UIGlassEffect` Material System
enum class GlassMode : uint8_t {
    None = 0,     // Solid opaque/tonal UIKit surface
    Clear,        // Optical lens refraction with crisp light frost (1.5dp)
    Regular,      // Balanced UIKit UIGlassEffect(.regular): 2.0dp frost + 0.55 wide diffusion
    Frosted,      // Heavy frosted sheet/modal glass: 6.0dp frost + 0.88 wide diffusion
    Tinted        // Regular optical glass + custom semantic tint overlay
};

struct RefractionParams {
    float ior = 1.65f;                    // Legacy IOR compatibility
    float refraction_strength = 0.65f;    // Maps to uBend = refraction_strength * 26.0 * density
    float edge_refraction_width = 20.0f;  // Bezel lensing band in logical dp (uBand)
    float chromatic_aberration = 0.18f;   // Subtle RGB edge dispersion near steepest bevel
};

struct GlassLighting {
    float light_angle_deg = -45.0f;       // Top-left -45 deg (-pi/4 rad) specular angle
    float specular_intensity = 0.48f;     // Fresnel rim catch-light strength (uHighlight)
    float rim_highlight_width = 1.5f;     // Rim specular thickness in logical dp
    float glow_intensity = 0.0f;          // Base internal luminance lift
    float brightness = 1.0f;              // Surface brightness multiplier
    float dim = 0.22f;                    // Luma-proportional backdrop calming in dark mode
    float border_width = 0.8f;            // Hairline specular glass border (logical dp)
    float border_alpha = 0.30f;           // Hairline border opacity
    bool border_is_light = true;          // White vs dark hairline border
    bool show_shadow = true;              // Hollowed outer Gaussian drop shadow
    float shadow_blur = 6.0f;             // Outer shadow softness (logical dp)
    float shadow_opacity = 0.12f;         // Outer shadow alpha
    float shadow_offset_y = 1.5f;         // Outer shadow vertical offset (logical dp)
    bool dynamic_tilt_response = true;
};

struct GlassInteractiveResponse {
    bool enabled = true;
    float press_scale = 1.03f;
    float specular_ripple = 0.35f;
    float brightness_bloom = 0.18f;
};

struct GlassStyle {
    GlassMode mode = GlassMode::None;
    RefractionParams refraction{};
    float blur_radius = 2.0f;             // 16-tap golden-angle frost sigma in logical dp (uFrost)
    float diffusion = 0.55f;              // 24-tap wide scatter mix weight [0..1]
    float diffusion_spread = 14.0f;       // 24-tap scatter radius in logical dp
    Color tint_color = Color{28, 28, 30, 255};
    float tint_opacity = 0.22f;
    float backdrop_saturation = 1.35f;
    GlassLighting lighting{};
    GlassInteractiveResponse interactive_response{};
    uint32_t morph_group_id = 0;

    static constexpr GlassStyle none() noexcept {
        return GlassStyle{.mode = GlassMode::None, .blur_radius = 0.0f, .diffusion = 0.0f};
    }

    // Pure Crystal-Clear Optical Lens (zero tint, crisp bezel refraction)
    static constexpr GlassStyle clear(bool is_dark = true) noexcept {
        GlassStyle g{};
        g.mode = GlassMode::Clear;
        g.blur_radius = 1.4f;
        g.diffusion = 0.0f;
        g.diffusion_spread = 10.0f;
        g.tint_color = Color{255, 255, 255, 255};
        g.tint_opacity = 0.0f; // Zero tint wash — pure clear optical glass
        g.backdrop_saturation = 1.25f;
        g.refraction = RefractionParams{1.85f, 0.85f, 22.0f, 0.24f};
        g.lighting.specular_intensity = is_dark ? 0.58f : 0.68f;
        g.lighting.dim = is_dark ? 0.08f : 0.0f;
        g.lighting.border_alpha = is_dark ? 0.34f : 0.24f;
        g.lighting.shadow_opacity = is_dark ? 0.10f : 0.035f;
        return g;
    }

    // Clear Balanced Optical Glass for floating bars, pills & controls (no tint wash)
    static constexpr GlassStyle regular(bool is_dark = true) noexcept {
        GlassStyle g = clear(is_dark);
        g.mode = GlassMode::Regular;
        g.blur_radius = 1.6f;
        g.diffusion = 0.0f;
        g.diffusion_spread = 10.0f;
        g.tint_opacity = 0.0f;
        g.backdrop_saturation = is_dark ? 1.28f : 1.35f;
        g.refraction = RefractionParams{1.80f, 0.80f, 22.0f, 0.20f};
        g.lighting.specular_intensity = is_dark ? 0.56f : 0.62f;
        g.lighting.dim = is_dark ? 0.10f : 0.0f;
        return g;
    }

    // Clear Frosted Modal / Sheet / Dialog Glass (gentle optical blur, zero color tint)
    static constexpr GlassStyle frosted(float blur = 5.0f, bool is_dark = true) noexcept {
        GlassStyle g = clear(is_dark);
        g.mode = GlassMode::Frosted;
        g.blur_radius = (blur > 8.0f) ? (blur * 0.22f) : blur;
        g.diffusion = 0.35f;
        g.diffusion_spread = 12.0f;
        g.tint_opacity = 0.0f;
        g.refraction = RefractionParams{1.55f, 0.55f, 18.0f, 0.10f};
        g.lighting.specular_intensity = is_dark ? 0.48f : 0.52f;
        g.lighting.dim = is_dark ? 0.16f : 0.0f;
        return g;
    }

    // Opt-in Tinted Glass (only if explicitly requested; defaults very subtle)
    static constexpr GlassStyle tinted(Color tint, float opacity = 0.14f, float blur = 1.8f, bool is_dark = true) noexcept {
        GlassStyle g = clear(is_dark);
        g.mode = GlassMode::Tinted;
        g.blur_radius = (blur > 8.0f) ? (blur * 0.10f) : blur;
        g.diffusion = 0.0f;
        g.tint_color = tint;
        g.tint_opacity = std::min(opacity, 0.18f);
        g.refraction = RefractionParams{1.75f, 0.75f, 20.0f, 0.18f};
        g.lighting.specular_intensity = 0.58f;
        g.lighting.dim = 0.06f;
        return g;
    }
};

struct AccessibilityRenderPrefs {
    bool reduce_transparency = false;
    bool reduce_motion = false;
};

enum class DeviceTier : uint8_t {
    Low = 0,   // Software GPU, < 4 cores, or < 3 GB RAM -> Liquid Glass auto-disabled
    Mid = 1,   // Hardware GPU + 4..7 cores or 3..6 GB RAM -> Liquid Glass enabled with runtime FPS guard
    High = 2   // Hardware GPU + 8+ cores & 6+ GB RAM -> Full Liquid Glass + runtime FPS guard
};

struct DeviceCapabilityInfo {
    DeviceTier tier = DeviceTier::High;
    uint32_t cpu_cores = 8;
    uint64_t ram_mb = 8192;
    bool has_hardware_gpu = true;
    bool supports_liquid_glass = true;
    std::string gpu_name{"Hardware GPU"};
};

// System-wide Liquid Glass switch + Device Capability & Runtime Lag Auto-Fallback!
// Automatically disables Liquid Glass on weak GPUs or if live frame times stay laggy (> 32ms).
struct GlassSystemConfig {
    static bool& enabled() noexcept {
        static bool g_enabled = true;
        return g_enabled;
    }
    static bool& auto_adaptive() noexcept {
        static bool g_adaptive = true;
        return g_adaptive;
    }
    static bool& auto_disabled_for_perf() noexcept {
        static bool g_auto_off = false;
        return g_auto_off;
    }
    static DeviceCapabilityInfo& device_info() noexcept {
        static DeviceCapabilityInfo g_info{};
        return g_info;
    }

    static void set_enabled(bool on) noexcept {
        enabled() = on;
        if (on) auto_disabled_for_perf() = false;
    }

    static void set_auto_adaptive(bool on) noexcept {
        auto_adaptive() = on;
    }

    // Evaluate device hardware power at boot (CPU cores, RAM, hardware Vulkan GPU)
    static void configure_from_device(const DeviceCapabilityInfo& info, bool enable_adaptive = true) noexcept {
        device_info() = info;
        auto_adaptive() = enable_adaptive;
        if (enable_adaptive && (!info.has_hardware_gpu || info.tier == DeviceTier::Low || !info.supports_liquid_glass)) {
            enabled() = false;
            auto_disabled_for_perf() = true;
        }
    }

    // Runtime thermal/lag watchdog: if 14+ frames in a 30-frame window exceed 32ms (< 31 FPS),
    // automatically turn off Liquid Glass so UI stays fluid on struggling devices!
    static void report_frame_time_ms(float frame_ms) noexcept {
        if (!auto_adaptive() || !enabled()) return;
        static uint32_t window_count = 0;
        static uint32_t slow_frames = 0;
        if (frame_ms > 32.0f && frame_ms < 500.0f) {
            ++slow_frames;
        }
        if (++window_count >= 30) {
            if (slow_frames >= 14) {
                enabled() = false;
                auto_disabled_for_perf() = true;
            }
            window_count = 0;
            slow_frames = 0;
        }
    }
};

// Enforces Apple HIG "No Glass-on-Glass" rule and OS Accessibility fallbacks.
inline GlassStyle resolve_effective_glass(const GlassStyle& requested,
                                          const AccessibilityRenderPrefs& prefs,
                                          uint32_t glass_nesting_depth = 0) noexcept {
    GlassStyle out = requested;
    if (out.mode == GlassMode::None) return out;

    if (!GlassSystemConfig::enabled() || prefs.reduce_transparency) {
        out.mode = GlassMode::None;
        out.blur_radius = 0.0f;
        out.diffusion = 0.0f;
        out.tint_opacity = std::max(out.tint_opacity, 0.92f);
        return out;
    }

    if (prefs.reduce_motion) {
        out.lighting.dynamic_tilt_response = false;
        out.interactive_response.press_scale = 1.0f;
        out.morph_group_id = 0;
    }

    if (out.mode == GlassMode::Clear && out.blur_radius > 2.0f) {
        out.blur_radius = 0.0f;
    }

    // Nested glass flattening: avoid muddy multi-pass blur stacking
    if (glass_nesting_depth >= 1) {
        out.blur_radius *= 0.35f;
        out.diffusion *= 0.35f;
        out.refraction.chromatic_aberration = 0.0f;
        if (glass_nesting_depth >= 2) {
            out.mode = GlassMode::None;
            out.blur_radius = 0.0f;
            out.diffusion = 0.0f;
            out.tint_opacity = std::min(1.0f, out.tint_opacity + 0.45f);
        }
    }
    return out;
}

} // namespace pixelzero
