#pragma once

#include "pixelzero/foundation/render/frame_snapshot.hpp"
#include "pixelzero/foundation/render/pipeline_precompile.hpp"
#include "pixelzero/foundation/render/renderer.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace pixelzero::render {

constexpr uint32_t kGpuAtlasSize = 2048;

// Shared 80-byte GPU UI vertex layout matching ui_quad.vert (Vulkan) & uiQuadVertex (Metal).
struct UiVertex {
    float pos[2];
    float local_pos[2];
    float half_size[2];
    float uv[2];
    float color[4];
    float border_col[4];
    float params[4]; // x=corner_radius, y=border_width, z=softness, w=mode(0=SDF,1=RGBA,2=GlyphR8)
};
static_assert(sizeof(UiVertex) == 80, "UiVertex must be 80 bytes to match GPU vertex layout");

// Shared 112-byte Liquid Glass push-constant / uniform struct matching Vulkan & Metal shaders.
struct LiquidGlassUniforms {
    float size[2];
    float touch_pos[2];
    float rect[4];      // left, top, right, bottom (physical px)
    float tint_color[4];
    float optics_a[4];  // x=radius, y=bend, z=band, w=dispersion
    float optics_b[4];  // x=frost, y=diffusion, z=diffusion_spread, w=highlight
    float optics_c[4];  // x=light_angle, y=saturation, z=dim, w=glass_opacity
    float optics_d[4];  // x=glow, y=border_width, z=border_alpha, w=border_is_light
};
static_assert(sizeof(LiquidGlassUniforms) == 112, "LiquidGlassUniforms must be 112 bytes");

struct ScissorRect {
    int32_t x = 0;
    int32_t y = 0;
    uint32_t w = 0;
    uint32_t h = 0;

    [[nodiscard]] bool operator==(const ScissorRect& o) const noexcept {
        return x == o.x && y == o.y && w == o.w && h == o.h;
    }
};

enum class QuadTopology : uint8_t {
    Triangles6 = 0, // 6 vertices per quad (Desktop Vulkan, Desktop Metal, iOS Metal)
    Indexed4        // 4 vertices per quad with shared quad IBO (Android Vulkan)
};

struct GpuGlyphKey {
    uint32_t codepoint = 0;
    uint16_t px_size = 16;
    bool bold = false;

    [[nodiscard]] bool operator==(const GpuGlyphKey& o) const noexcept {
        return codepoint == o.codepoint && px_size == o.px_size && bold == o.bold;
    }
};

struct GpuGlyphKeyHash {
    size_t operator()(const GpuGlyphKey& k) const noexcept {
        return (static_cast<size_t>(k.codepoint) * 1315423911u) ^
               (static_cast<size_t>(k.px_size) << 1) ^
               (k.bold ? 1u : 0u);
    }
};

struct GpuGlyphInfo {
    float u0 = 0.0f, v0 = 0.0f, u1 = 0.0f, v1 = 0.0f;
    int gw = 0, gh = 0;
    int bearing_x = 0, bearing_y = 0;
    float advance_x = 0.0f;
};

// Shared 2048x2048 R8 shelf-packing FreeType glyph atlas with incremental dirty-band tracking.
class GpuGlyphAtlas {
public:
    GpuGlyphAtlas();
    ~GpuGlyphAtlas();

    GpuGlyphAtlas(const GpuGlyphAtlas&) = delete;
    GpuGlyphAtlas& operator=(const GpuGlyphAtlas&) = delete;

    bool initialize();
    void shutdown();

    [[nodiscard]] bool is_initialized() const noexcept { return initialized_; }
    [[nodiscard]] const GpuGlyphInfo* get_or_raster_glyph(uint32_t codepoint, uint16_t px_size, bool bold);
    [[nodiscard]] float ascender_px(uint16_t px_size, bool bold) const;

    [[nodiscard]] bool has_dirty_upload() const noexcept { return dirty_; }
    [[nodiscard]] bool was_full_reset() const noexcept { return full_reset_; }
    [[nodiscard]] uint32_t dirty_y0() const noexcept { return dirty_y0_; }
    [[nodiscard]] uint32_t dirty_y1() const noexcept { return dirty_y1_; }
    void clear_dirty() noexcept {
        dirty_ = false;
        full_reset_ = false;
        dirty_y0_ = kGpuAtlasSize;
        dirty_y1_ = 0;
    }

    [[nodiscard]] const std::vector<uint8_t>& pixels() const noexcept { return cpu_pixels_; }
    [[nodiscard]] size_t cached_glyph_count() const noexcept { return cache_.size(); }

private:
    struct FtState;
    FtState* ft_ = nullptr;
    bool initialized_ = false;
    std::vector<uint8_t> cpu_pixels_;
    std::unordered_map<GpuGlyphKey, GpuGlyphInfo, GpuGlyphKeyHash> cache_;
    uint32_t shelf_x_ = 2;
    uint32_t shelf_y_ = 2;
    uint32_t shelf_row_h_ = 0;
    uint32_t dirty_y0_ = kGpuAtlasSize;
    uint32_t dirty_y1_ = 0;
    bool dirty_ = false;
    bool full_reset_ = false;
};

struct CoverUvRect {
    float u0 = 0.0f, v0 = 0.0f, u1 = 1.0f, v1 = 1.0f;
};

// Computes center-cropped aspect-fill ("cover") UVs for an image inside a target box.
[[nodiscard]] CoverUvRect compute_cover_uvs(uint32_t tex_w, uint32_t tex_h,
                                            float crop_u0, float crop_v0,
                                            float crop_u1, float crop_v1,
                                            float box_w, float box_h) noexcept;

// Returns true when UTF-8 text contains RTL/Indic/Thai/CJK/Emoji scripts needing platform shaping.
[[nodiscard]] bool contains_complex_script(std::string_view text) noexcept;

struct ResolvedTexture {
    uint64_t texture_id = 0; // Backend-owned handle (e.g., VkDescriptorSet, id<MTLTexture>, or cache id)
    uint64_t pipeline_tag = 0; // Optional backend pipeline selector (0 = default UI pipeline, e.g. 1 = AHB YCbCr)
    uint32_t width = 0;
    uint32_t height = 0;
    float crop_u0 = 0.0f, crop_v0 = 0.0f, crop_u1 = 1.0f, crop_v1 = 1.0f;
    bool is_premultiplied_rgba = true;
};

struct RenderStep {
    enum class Kind : uint8_t { Quads = 0, Glass };
    Kind kind = Kind::Quads;
    uint32_t first_vertex = 0;
    uint32_t vertex_count = 0;
    bool use_atlas = false;
    uint64_t texture_id = 0; // 0 = white texture (or atlas when use_atlas == true)
    uint64_t pipeline_tag = 0; // 0 = default UI pipeline
    ScissorRect scissor{};
    LiquidGlassUniforms glass{};
    bool backdrop_dirty = true;   // For Kind::Glass: false when static glass reuses cached backdrop
    uint32_t morph_group_id = 0;  // For Kind::Glass: non-zero groups coalesce into one backdrop capture
};

struct CompiledFrame {
    QuadTopology topology = QuadTopology::Triangles6;
    std::vector<UiVertex> vertices;
    std::vector<RenderStep> steps;
    uint32_t glass_passes = 0;
    uint32_t glass_cached_hits = 0;
    uint32_t damage_rect_count = 0;
    uint32_t damage_culled_commands = 0;

    void clear(QuadTopology topo) {
        topology = topo;
        vertices.clear();
        steps.clear();
        glass_passes = 0;
        glass_cached_hits = 0;
        damage_rect_count = 0;
        damage_culled_commands = 0;
    }

    // Topology-normalized deterministic FNV-1a 64-bit hash of the compiled geometry & glass steps.
    // Identical snapshots produce the exact same hash across Triangles6 (Desktop/Metal) and Indexed4 (Android).
    [[nodiscard]] uint64_t geometry_hash() const noexcept;
};

struct FrameCompilerCallbacks {
    // Optional image/video resolver: returns true and fills `out` if texture is ready.
    std::function<bool(const std::string& path, ResolvedTexture& out)> resolve_image;
    // Optional complex-script text texture resolver (Android JNI / iOS CoreText).
    std::function<bool(const std::string& text, uint16_t px_size, bool bold, ResolvedTexture& out)> resolve_complex_text;
    // If true, LiquidGlassPanel emits a RenderStep::Kind::Glass; if false, falls back to RoundedRect quad.
    bool enable_glass_steps = true;
    // If true, snaps glyph positions to integer physical pixels for crisp 1:1 desktop rendering.
    bool snap_glyph_pixels = true;
    // If true and snapshot.damage_rects is non-empty, skips vertex emission for commands outside damage rects.
    bool enable_damage_culling = false;
};

// Compiles a declarative FrameSnapshot into GPU vertices and batched RenderSteps.
void compile_frame_snapshot(const FrameSnapshot& snapshot,
                            uint32_t fb_width,
                            uint32_t fb_height,
                            float dpr,
                            QuadTopology topology,
                            GpuGlyphAtlas& atlas,
                            const FrameCompilerCallbacks& callbacks,
                            CompiledFrame& out);

// Headless IRenderer backed by compile_frame_snapshot + GpuGlyphAtlas + DeferredDestructionQueue.
// Used for parity testing, CI, and non-GPU environments without duplicating backend logic.
class HeadlessRenderer final : public IRenderer {
public:
    explicit HeadlessRenderer(QuadTopology topology = QuadTopology::Triangles6,
                              bool enable_glass_steps = true);
    ~HeadlessRenderer() override;

    [[nodiscard]] RendererType type() const noexcept override { return RendererType::SoftwareHeadless; }
    [[nodiscard]] std::string_view name() const noexcept override { return "Headless (Shared Compiler)"; }
    [[nodiscard]] bool is_ready() const noexcept override { return initialized_ && surface_valid_; }

    Status initialize(const SurfaceHandle& surface) override;
    Status resize(uint32_t width, uint32_t height, float dpr = 1.0f) override;
    Status configure_pacing(const FramePacer& pacer) override;
    Result<RenderFrameStats> render_frame(const FrameSnapshot& snapshot) override;
    void shutdown() override;

    [[nodiscard]] uint32_t configured_hz() const noexcept { return configured_hz_; }
    [[nodiscard]] bool display_link_paused() const noexcept { return display_link_paused_; }
    [[nodiscard]] const CompiledFrame& last_compiled_frame() const noexcept { return compiled_; }
    [[nodiscard]] uint64_t last_geometry_hash() const noexcept { return compiled_.geometry_hash(); }
    [[nodiscard]] const PipelineWarmupStats& warmup_stats() const noexcept { return warmup_stats_; }
    void set_damage_culling_enabled(bool enabled) noexcept { enable_damage_culling_ = enabled; }
    [[nodiscard]] bool damage_culling_enabled() const noexcept { return enable_damage_culling_; }

private:
    QuadTopology topology_;
    bool enable_glass_steps_;
    bool enable_damage_culling_ = false;
    bool initialized_ = false;
    bool surface_valid_ = false;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    float dpr_ = 1.0f;
    uint32_t configured_hz_ = 0;
    bool display_link_paused_ = true;
    GpuGlyphAtlas atlas_;
    CompiledFrame compiled_;
    PipelineWarmupStats warmup_stats_{};
    DeferredDestructionQueue deferred_destroy_;
};

} // namespace pixelzero::render
