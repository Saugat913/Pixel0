#include "pixelzero/foundation/render/pipeline_precompile.hpp"

#include <algorithm>

namespace pixelzero::render {

FrameSnapshot build_shader_warmup_snapshot(uint32_t width, uint32_t height) {
    const uint32_t w = std::max<uint32_t>(32, width);
    const uint32_t h = std::max<uint32_t>(32, height);
    const float fw = static_cast<float>(w);
    const float fh = static_cast<float>(h);

    FrameSnapshot snap{};
    snap.frame_index = 0;
    snap.viewport_width = w;
    snap.viewport_height = h;
    snap.clear_color = Color::from_rgb(0x0A0A0E);

    // 1) Opaque / gradient SDF RoundedRect (mode 0)
    snap.commands.push_back(DrawCommand{
        .type = DrawCommandType::RoundedRect,
        .bounds = Rect{2.0f, 2.0f, fw - 4.0f, fh - 4.0f},
        .radii = CornerRadii::all(8.0f),
        .fill_color = Color::from_rgb(0x1E293B),
        .gradient_end_color = Color::from_rgb(0x0F172A),
        .has_gradient = true,
        .gradient_angle_deg = 135.0f,
        .border_color = Color::from_rgba(0xFFFFFF30),
        .border_width = 1.0f,
        .opacity = 1.0f,
    });

    // 2) R8 GlyphRun (mode 2) — primes FreeType + R8 atlas upload
    DrawCommand glyph_cmd{};
    glyph_cmd.type = DrawCommandType::GlyphRun;
    glyph_cmd.bounds = Rect{4.0f, 4.0f, fw - 8.0f, 18.0f};
    glyph_cmd.fill_color = Color::from_rgb(0xFFFFFF);
    glyph_cmd.text = "Aa0";
    glyph_cmd.font_size = 14.0f;
    glyph_cmd.font_bold = false;
    for (char c : glyph_cmd.text) {
        glyph_cmd.glyphs.push_back(ShapedGlyphQuad{.codepoint = static_cast<uint32_t>(c)});
    }
    snap.commands.push_back(std::move(glyph_cmd));

    // 3) Lucide VectorIcon (SDF capsules + circles)
    snap.commands.push_back(DrawCommand{
        .type = DrawCommandType::VectorIcon,
        .bounds = Rect{4.0f, 24.0f, 18.0f, 18.0f},
        .fill_color = Color::from_rgb(0x1ED760),
        .icon_id = 1,
        .stroke_width = 2.0f,
    });

    // 4) CircularArc (SDF ring + capsule sweep)
    snap.commands.push_back(DrawCommand{
        .type = DrawCommandType::CircularArc,
        .bounds = Rect{26.0f, 24.0f, 18.0f, 18.0f},
        .fill_color = Color::from_rgb(0x3B82F6),
        .border_color = Color::from_rgba(0xFFFFFF30),
        .stroke_width = 2.0f,
        .progress = 0.5f,
    });

    // 5) LiquidGlassPanel (backdrop copy + refraction/frost/specular shader)
    GlassStyle frosted = GlassStyle::frosted(16.0f);
    snap.glass_regions.push_back(GlassBackdropRegion{
        .capture_rect = Rect{4.0f, 4.0f, fw - 8.0f, fh - 8.0f},
        .blur_radius = 16.0f,
        .backdrop_dirty = true,
    });
    snap.commands.push_back(DrawCommand{
        .type = DrawCommandType::LiquidGlassPanel,
        .bounds = Rect{6.0f, 6.0f, fw - 12.0f, fh - 12.0f},
        .radii = CornerRadii::all(10.0f),
        .glass = frosted,
        .local_touch_pos = Vec2{fw * 0.5f, fh * 0.5f},
        .local_touch_glow = 0.25f,
    });

    return snap;
}

} // namespace pixelzero::render
