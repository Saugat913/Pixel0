#pragma once

#include "pixelzero/foundation/render/glass.hpp"

#include <cmath>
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
            .primary           = Color::from_rgb(0x5145CD),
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
            .primary           = Color::from_rgb(0xB3AEFF),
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

// Composite widgets take this by value so separate windows can use distinct
// palettes. Pass .palette = theme.controls() to share an application accent.
struct ControlPalette {
    Color panel, well, text, muted, edge, accent, on_accent;

    static constexpr ControlPalette for_mode(bool dark) noexcept {
        return dark ? ControlPalette{
            Color::from_rgb(0x1C2332), Color::from_rgb(0x293347), Color::from_rgb(0xF3F5FE),
            Color::from_rgb(0xB6C2D6), Color::from_rgb(0x384459), Color::from_rgb(0xB3AEFF),
            Color::from_rgb(0x171532)
        } : ControlPalette{
            Color::from_rgb(0xFFFFFF), Color::from_rgb(0xE9EDF5), Color::from_rgb(0x16223B),
            Color::from_rgb(0x53627A), Color::from_rgb(0xD7DEEA), Color::from_rgb(0x5145CD),
            Color::from_rgb(0xFFFFFF)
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
    GlassStyle fab_glass = GlassStyle::tinted(Color::from_rgb(0x5145CD), 0.35f, 18.0f);
    GlassStyle sheet_glass = GlassStyle::frosted(26.0f);
    GlassStyle dialog_glass = GlassStyle::frosted(24.0f);

    [[nodiscard]] bool reduced_motion() const noexcept {
        return motion.reduce_motion || accessibility.reduce_motion;
    }

    [[nodiscard]] ControlPalette controls() const noexcept {
        auto palette = ControlPalette::for_mode(colors.surface.r + colors.surface.g + colors.surface.b < 384);
        palette.accent = colors.primary;
        palette.on_accent = colors.on_primary;
        palette.text = colors.on_surface;
        palette.edge = colors.outline;
        return palette;
    }

    // Choose an opaque brand color with sufficient contrast on the app surface.
    [[nodiscard]] ExpressiveTheme with_accent(Color accent) const {
        ExpressiveTheme result = *this;
        auto linear = [](uint8_t c) {
            float x = c / 255.0f;
            return x <= 0.04045f ? x / 12.92f : std::pow((x + 0.055f) / 1.055f, 2.4f);
        };
        float y = 0.2126f * linear(accent.r) + 0.7152f * linear(accent.g) + 0.0722f * linear(accent.b);
        result.colors.primary = accent;
        result.colors.on_primary = Color::from_rgb(y > 0.17913f ? 0x000000 : 0xFFFFFF);
        result.fab_glass.tint_color = accent;
        return result;
    }

    static ExpressiveTheme light() {
        return ExpressiveTheme{};
    }

    static ExpressiveTheme dark() {
        ExpressiveTheme t;
        t.colors = ColorScheme::expressive_dark();
        t.app_bar_glass = GlassStyle::tinted(Color::from_rgb(0x161D2F), 0.32f, 22.0f);
        t.tab_bar_glass = GlassStyle::tinted(Color::from_rgb(0x161D2F), 0.36f, 22.0f);
        t.fab_glass = GlassStyle::tinted(Color::from_rgb(0xB3AEFF), 0.38f, 18.0f);
        return t;
    }
};

} // namespace pixelzero
