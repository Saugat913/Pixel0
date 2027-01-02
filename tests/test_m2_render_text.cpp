#include "pixelzero/foundation/render/frame_snapshot.hpp"
#include "pixelzero/foundation/render/glass.hpp"
#include "pixelzero/foundation/render/pacing.hpp"
#include "pixelzero/foundation/render/renderer.hpp"
#include "pixelzero/foundation/render/text_engine.hpp"
#include "pixelzero/foundation/render/vulkan_common.hpp"

#include <cassert>
#include <cmath>
#include <iostream>

using namespace pixelzero;
using namespace pixelzero::render;

namespace {

FrameSnapshot build_parity_scene(uint64_t frame_idx) {
    FrameSnapshot snap{};
    snap.frame_index = frame_idx;
    snap.viewport_width = 390;
    snap.viewport_height = 844;
    snap.clear_color = Color::from_rgb(0x0A0A0E);
    snap.damage_rects.push_back(Rect{0, 0, 390, 200});
    snap.glass_regions.push_back(GlassBackdropRegion{.capture_rect = Rect{16, 20, 358, 72}, .blur_radius = 20.0f, .backdrop_dirty = true});
    snap.glass_regions.push_back(GlassBackdropRegion{.capture_rect = Rect{16, 740, 358, 64}, .blur_radius = 20.0f, .backdrop_dirty = false});

    // 1. Gradient RoundedRect
    snap.commands.push_back(DrawCommand{
        .type = DrawCommandType::RoundedRect,
        .bounds = Rect{16, 16, 358, 180},
        .radii = CornerRadii::all(16.0f),
        .fill_color = Color::from_rgb(0x1E293B),
        .gradient_end_color = Color::from_rgb(0x0F172A),
        .has_gradient = true,
        .gradient_angle_deg = 135.0f,
        .border_color = Color::from_rgba(0xFFFFFF24),
        .border_width = 1.0f,
        .opacity = 1.0f,
    });

    // 2. Clipped + Opacity + Rotated VectorIcon & CircularArc
    snap.commands.push_back(DrawCommand{.type = DrawCommandType::PushClip, .bounds = Rect{16, 16, 358, 400}});
    snap.commands.push_back(DrawCommand{.type = DrawCommandType::PushOpacity, .opacity = 0.85f});
    snap.commands.push_back(DrawCommand{
        .type = DrawCommandType::PushRotation,
        .bounds = Rect{32, 40, 24, 24},
        .icon_rotation = 0.35f,
    });
    snap.commands.push_back(DrawCommand{
        .type = DrawCommandType::VectorIcon,
        .bounds = Rect{32, 40, 24, 24},
        .fill_color = Color::from_rgb(0x1ED760),
        .icon_id = 1,
        .stroke_width = 2.0f,
    });
    snap.commands.push_back(DrawCommand{.type = DrawCommandType::PopRotation});
    snap.commands.push_back(DrawCommand{
        .type = DrawCommandType::CircularArc,
        .bounds = Rect{80, 40, 32, 32},
        .fill_color = Color::from_rgb(0x3B82F6),
        .border_color = Color::from_rgba(0xFFFFFF28),
        .stroke_width = 3.0f,
        .progress = 0.65f,
    });

    // 3. GlyphRun ("Pixel0")
    DrawCommand text_cmd{};
    text_cmd.type = DrawCommandType::GlyphRun;
    text_cmd.bounds = Rect{32, 96, 200, 28};
    text_cmd.fill_color = Color::from_rgb(0xFFFFFF);
    text_cmd.text = "Pixel0";
    text_cmd.font_size = 20.0f;
    text_cmd.font_bold = true;
    for (char c : text_cmd.text) {
        text_cmd.glyphs.push_back(ShapedGlyphQuad{.codepoint = static_cast<uint32_t>(c)});
    }
    snap.commands.push_back(std::move(text_cmd));

    // 4. LiquidGlassPanel with outer shadow
    GlassStyle frosted = GlassStyle::frosted(24.0f);
    snap.commands.push_back(DrawCommand{
        .type = DrawCommandType::LiquidGlassPanel,
        .bounds = Rect{16, 220, 358, 72},
        .radii = CornerRadii::all(20.0f),
        .glass = frosted,
        .local_touch_pos = Vec2{180.0f, 256.0f},
        .local_touch_glow = 0.5f,
    });

    snap.commands.push_back(DrawCommand{.type = DrawCommandType::PopOpacity});
    snap.commands.push_back(DrawCommand{.type = DrawCommandType::PopClip});
    return snap;
}

} // namespace

int main() {
    // 1) Adaptive Sync Pacing & Idle = 0 FPS
    FramePacer pacer({.min_hz = 10, .max_hz = 120});
    pacer.update_activity({.has_dirty_nodes = false, .has_active_animations = false});
    assert(pacer.is_display_link_paused());
    assert(pacer.target_hz() == 0);

    pacer.update_activity({.has_active_animations = true});
    assert(!pacer.is_display_link_paused());
    assert(pacer.target_hz() == 120);

    // 2) 3-frame deferred GPU destruction queue
    DeferredDestructionQueue dq;
    int destroyed = 0;
    dq.defer(1, [&]() { ++destroyed; });
    assert(dq.collect(2) == 0 && destroyed == 0);
    assert(dq.collect(3) == 0 && destroyed == 0);
    assert(dq.collect(4) == 1 && destroyed == 1);

    // 3) Liquid Glass accessibility + nested glass-on-glass flattening
    GlassStyle frosted = GlassStyle::frosted(24.0f);
    auto reduced = resolve_effective_glass(frosted, {.reduce_transparency = true});
    assert(reduced.mode == GlassMode::None && reduced.blur_radius == 0.0f);

    auto nested1 = resolve_effective_glass(frosted, {}, 1);
    assert(nested1.blur_radius < frosted.blur_radius);
    auto nested2 = resolve_effective_glass(frosted, {}, 2);
    assert(nested2.mode == GlassMode::None);

    // 4) Shared AOT Shaders (SPIR-V + MSL / .metallib) + Impeller Pipeline Precompilation & Warmup
    assert(AotShaders::shared_metal_msl().find("uiQuadFragment") != std::string_view::npos);
    assert(AotShaders::shared_metal_msl().find("liquidGlassFragment") != std::string_view::npos);
#if defined(PIXELZERO_HAS_AOT_SPIRV) && PIXELZERO_HAS_AOT_SPIRV
    assert(!AotShaders::ui_quad_vert_spv().empty());
    assert(!AotShaders::ui_quad_frag_spv().empty());
    assert(!AotShaders::liquid_glass_vert_spv().empty());
    assert(!AotShaders::liquid_glass_frag_spv().empty());
#endif
#if defined(PIXELZERO_HAS_AOT_METALLIB) && PIXELZERO_HAS_AOT_METALLIB
    assert(!AotShaders::shared_metallib().empty());
#endif
    assert(kAllPipelineVariants.size() == 4);
    assert(kUiQuadBlendModes.size() == 3);

    FrameSnapshot warmup_snap = build_shader_warmup_snapshot(64, 64);
    assert(warmup_snap.commands.size() == 5);
    assert(!warmup_snap.glass_regions.empty());

    // 5) Unified IRenderer contract validation + warmup verification
    HeadlessRenderer tri_renderer(QuadTopology::Triangles6, true);
    assert(!tri_renderer.is_ready());
    assert(!tri_renderer.initialize(SurfaceHandle{nullptr, 0, 0, 1.0f}).ok());
    assert(!tri_renderer.render_frame(build_parity_scene(1)).has_value());

    assert(tri_renderer.initialize(SurfaceHandle{nullptr, 780, 1688, 2.0f}).ok());
    assert(tri_renderer.is_ready());
    assert(tri_renderer.warmup_stats().warmup_executed);
    assert(tri_renderer.warmup_stats().variants_precompiled == kAllPipelineVariants.size());
    assert(tri_renderer.warmup_stats().warmup_draw_calls > 0);
    assert(tri_renderer.warmup_stats().warmup_vertices > 0);
#if defined(PIXELZERO_HAS_AOT_SPIRV) && PIXELZERO_HAS_AOT_SPIRV
    assert(tri_renderer.warmup_stats().used_aot_shaders);
#endif
    assert(tri_renderer.configure_pacing(pacer).ok());
    assert(!tri_renderer.display_link_paused() && tri_renderer.configured_hz() == 120);

    // 6) Golden-Hash Parity Test: Desktop/Metal (Triangles6) vs Android Vulkan (Indexed4)
    HeadlessRenderer idx_renderer(QuadTopology::Indexed4, true);
    assert(idx_renderer.initialize(SurfaceHandle{nullptr, 780, 1688, 2.0f}).ok());
    assert(idx_renderer.configure_pacing(pacer).ok());

    FrameSnapshot scene = build_parity_scene(10);
    auto tri_stats = tri_renderer.render_frame(scene);
    auto idx_stats = idx_renderer.render_frame(scene);
    assert(tri_stats.has_value() && idx_stats.has_value());

    // Exact draw-call, glass-pass, cache-hit, and damage-rect parity across topologies
    assert(tri_stats->draw_calls == idx_stats->draw_calls);
    assert(tri_stats->draw_calls > 0);
    assert(tri_stats->glass_blur_passes == 1 && idx_stats->glass_blur_passes == 1);
    assert(tri_stats->glass_cached_hits == 1 && idx_stats->glass_cached_hits == 1);
    assert(tri_stats->damage_rect_count == 1 && idx_stats->damage_rect_count == 1);

    // Triangles6 emits 6 verts/quad; Indexed4 emits 4 verts/quad -> exact 3:2 vertex ratio
    assert(tri_stats->vertex_count > 0 && idx_stats->vertex_count > 0);
    assert(tri_stats->vertex_count * 2 == idx_stats->vertex_count * 3);

    // Topology-normalized golden geometry hash MUST match 100% identically!
    const uint64_t hash_tri = tri_renderer.last_geometry_hash();
    const uint64_t hash_idx = idx_renderer.last_geometry_hash();
    assert(hash_tri != 0 && hash_tri == hash_idx);

    // Determinism across repeated frames
    auto tri_stats_repeat = tri_renderer.render_frame(scene);
    assert(tri_stats_repeat.has_value());
    assert(tri_renderer.last_geometry_hash() == hash_tri);

    // Mutation sensitivity: changing a command must change the geometry hash
    FrameSnapshot mutated = build_parity_scene(11);
    mutated.commands[0].fill_color = Color::from_rgb(0xFF0055);
    auto mut_stats = tri_renderer.render_frame(mutated);
    assert(mut_stats.has_value());
    assert(tri_renderer.last_geometry_hash() != hash_tri);

    // Resize to 0x0 suspends rendering cleanly; restoring size resumes
    assert(tri_renderer.resize(0, 0, 2.0f).ok());
    assert(!tri_renderer.is_ready());
    assert(!tri_renderer.render_frame(scene).has_value());
    assert(tri_renderer.resize(1170, 2532, 3.0f).ok());
    assert(tri_renderer.is_ready());
    assert(tri_renderer.render_frame(scene).has_value());

    tri_renderer.shutdown();
    idx_renderer.shutdown();
    assert(!tri_renderer.is_ready() && !idx_renderer.is_ready());

    // 7) Shared Cover-UV & Complex-Script Helpers
    CoverUvRect wide = compute_cover_uvs(1920, 1080, 0.0f, 0.0f, 1.0f, 1.0f, 200.0f, 200.0f);
    assert(wide.u0 > 0.0f && wide.u1 < 1.0f && std::abs(wide.v0 - 0.0f) < 1e-5f && std::abs(wide.v1 - 1.0f) < 1e-5f);
    assert(!contains_complex_script("Hello Pixel0 123"));
    assert(contains_complex_script("\xD9\x85\xD8\xB1\xD8\xAD\xD8\xA8\xD8\xA7")); // Arabic

    // 8) Text Engine (HarfBuzz + FreeType + LRU Glyph Atlas)
    TextEngine text_engine(64, 64, 32); // 2x2 = 4 cells to test LRU eviction
    auto font = text_engine.load_default_font();
    assert(font.has_value());
    auto shaped = text_engine.shape_and_rasterize(font.value(), "Hello, World!", 16);
    assert(shaped.has_value());
    assert(shaped->quads.size() == 13);
    assert(shaped->total_width > 0.0f);
    assert(text_engine.atlas().eviction_count() > 0);
    assert(!text_engine.atlas().dirty_uploads().empty());

    // RTL auto-detection (Arabic "مرحبا")
    auto rtl_run = text_engine.shape_and_rasterize(font.value(), "\xD9\x85\xD8\xB1\xD8\xAD\xD8\xA8\xD8\xA7", 16);
    assert(rtl_run.has_value() && rtl_run->is_rtl);

    std::cout << "[PASS] M2 Unified IRenderer, Golden-Hash Parity (Triangles6 == Indexed4), Liquid Glass & Text Engine tests passed!\n";
    return 0;
}
