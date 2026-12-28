#include "pixelzero/foundation/render/frame_snapshot.hpp"
#include "pixelzero/foundation/render/glass.hpp"
#include "pixelzero/foundation/render/gpu_backend.hpp"
#include "pixelzero/foundation/render/pacing.hpp"
#include "pixelzero/foundation/render/text_engine.hpp"

#include <cassert>
#include <iostream>

using namespace pixelzero;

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

    // 4) Vulkan (Android) + Metal (iOS) backends + static glass backdrop cache
    VulkanBackend vk;
    assert(vk.initialize(1080, 2400).ok());
    assert(vk.configure_pacing(pacer).ok());
    assert(vk.configured_hz() == 120);
    assert(VulkanBackend::liquid_glass_glsl().find("sdRoundedBox") != std::string_view::npos);

    MetalBackend mtl;
    assert(mtl.initialize(1179, 2556).ok());
    assert(mtl.configure_pacing(pacer).ok());
    assert(!mtl.display_link_paused() && mtl.configured_hz() == 120);
    assert(MetalBackend::liquid_glass_msl().find("liquid_glass_fragment") != std::string_view::npos);

    FrameSnapshot snap;
    snap.frame_index = 10;
    snap.viewport_width = 1080;
    snap.viewport_height = 2400;
    snap.damage_rects.push_back(Rect{0, 0, 1080, 200});
    snap.glass_regions.push_back(GlassBackdropRegion{.capture_rect = Rect{0, 0, 1080, 88}, .blur_radius = 20.0f, .backdrop_dirty = true});
    snap.glass_regions.push_back(GlassBackdropRegion{.capture_rect = Rect{0, 2300, 1080, 100}, .blur_radius = 20.0f, .backdrop_dirty = false});
    snap.commands.push_back(DrawCommand{.type = DrawCommandType::LiquidGlassPanel, .bounds = Rect{0, 0, 1080, 88}, .glass = frosted});

    auto vk_stats = vk.render_frame(snap);
    assert(vk_stats.has_value());
    assert(vk_stats->glass_blur_passes == 2);
    assert(vk_stats->glass_cached_hits == 1);

    auto mtl_stats = mtl.render_frame(snap);
    assert(mtl_stats.has_value());
    assert(mtl_stats->glass_blur_passes == 2);
    assert(mtl_stats->glass_cached_hits == 1);

    // 5) Text Engine (HarfBuzz + FreeType + LRU Glyph Atlas)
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

    std::cout << "[PASS] M2 GPU Renderer, Liquid Glass, Pacing & Text Engine tests passed!\n";
    return 0;
}
