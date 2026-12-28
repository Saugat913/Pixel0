#pragma once

#include "pixelzero/foundation/render/glass.hpp"

#include <cstdint>

namespace pixelzero {

struct ColorScheme {
    Color primary{};
    Color on_primary{};
    Color surface{};
    Color surface_container{};
    Color on_surface{};
    Color outline{};
    Color error{};
    Color on_error{};

    static constexpr ColorScheme expressive_light() noexcept {
        return ColorScheme{
            .primary           = Color::from_rgb(0x4F46E5),
            .on_primary        = Color::from_rgb(0xFFFFFF),
            .surface           = Color::from_rgb(0xF8F9FC),
            .surface_container = Color::from_rgb(0xEEF1F8),
            .on_surface        = Color::from_rgb(0x111827),
            .outline           = Color::from_rgb(0xCBD5E1),
            .error             = Color::from_rgb(0xDC2626),
            .on_error          = Color::from_rgb(0xFFFFFF)
        };
    }

    static constexpr ColorScheme expressive_dark() noexcept {
        return ColorScheme{
            .primary           = Color::from_rgb(0x818CF8),
            .on_primary        = Color::from_rgb(0x0F172A),
            .surface           = Color::from_rgb(0x0B0F19),
            .surface_container = Color::from_rgb(0x161D2F),
            .on_surface        = Color::from_rgb(0xF1F5F9),
            .outline           = Color::from_rgb(0x334155),
            .error             = Color::from_rgb(0xF87171),
            .on_error          = Color::from_rgb(0x1F0909)
        };
    }

    static constexpr ColorScheme high_contrast_light() noexcept {
        return ColorScheme{
            .primary           = Color::from_rgb(0x1E1B8B),
            .on_primary        = Color::from_rgb(0xFFFFFF),
            .surface           = Color::from_rgb(0xFFFFFF),
            .surface_container = Color::from_rgb(0xE2E8F0),
            .on_surface        = Color::from_rgb(0x000000),
            .outline           = Color::from_rgb(0x0F172A),
            .error             = Color::from_rgb(0x991B1B),
            .on_error          = Color::from_rgb(0xFFFFFF)
        };
    }
};

struct TypographyScale {
    float display = 36.0f;
    float headline = 26.0f;
    float title = 20.0f;
    float body = 15.0f;
    float label = 13.0f;
    float os_text_scale = 1.0f;

    [[nodiscard]] constexpr float scaled(float base) const noexcept {
        return base * os_text_scale;
    }
};

struct ShapeTokens {
    float none = 0.0f;
    float xs = 4.0f;
    float sm = 8.0f;
    float md = 14.0f;
    float lg = 22.0f;
    float full = 9999.0f;
    float border_width = 1.0f;
};

struct SpringSpec {
    float stiffness = 380.0f;
    float damping = 28.0f;
};

struct CubicBezier {
    float x1 = 0.2f, y1 = 0.0f, x2 = 0.0f, y2 = 1.0f;
};

struct MotionTokens {
    SpringSpec expressive_spring{380.0f, 28.0f};
    SpringSpec snappy_spring{520.0f, 34.0f};
    CubicBezier standard_curve{0.2f, 0.0f, 0.0f, 1.0f};
    uint32_t fast_ms = 140;
    uint32_t medium_ms = 260;
    bool reduce_motion = false;

    [[nodiscard]] constexpr uint32_t duration_ms(uint32_t base_ms) const noexcept {
        return reduce_motion ? 0u : base_ms;
    }
};

struct ExpressiveTheme {
    ColorScheme colors = ColorScheme::expressive_light();
    TypographyScale typography{};
    ShapeTokens shapes{};
    MotionTokens motion{};
    AccessibilityRenderPrefs accessibility{};

    // Floating control layer defaults to Liquid Glass
    GlassStyle app_bar_glass = GlassStyle::frosted(20.0f);
    GlassStyle tab_bar_glass = GlassStyle::frosted(22.0f);
    GlassStyle fab_glass = GlassStyle::tinted(Color::from_rgb(0x4F46E5), 0.35f, 18.0f);
    GlassStyle sheet_glass = GlassStyle::frosted(26.0f);
    GlassStyle dialog_glass = GlassStyle::frosted(24.0f);

    static ExpressiveTheme light() {
        return ExpressiveTheme{};
    }

    static ExpressiveTheme dark() {
        ExpressiveTheme t;
        t.colors = ColorScheme::expressive_dark();
        t.app_bar_glass = GlassStyle::tinted(Color::from_rgb(0x161D2F), 0.32f, 22.0f);
        t.tab_bar_glass = GlassStyle::tinted(Color::from_rgb(0x161D2F), 0.36f, 22.0f);
        t.fab_glass = GlassStyle::tinted(Color::from_rgb(0x818CF8), 0.38f, 18.0f);
        return t;
    }
};

} // namespace pixelzero
