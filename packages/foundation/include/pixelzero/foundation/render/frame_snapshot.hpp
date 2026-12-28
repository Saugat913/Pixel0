#pragma once

#include "pixelzero/foundation/handle.hpp"
#include "pixelzero/foundation/render/glass.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace pixelzero {

struct Vec2 {
    float x = 0.0f;
    float y = 0.0f;
};

struct Rect {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;

    [[nodiscard]] constexpr float right() const noexcept { return x + w; }
    [[nodiscard]] constexpr float bottom() const noexcept { return y + h; }
    [[nodiscard]] constexpr bool empty() const noexcept { return w <= 0.0f || h <= 0.0f; }

    [[nodiscard]] constexpr bool contains(float px, float py) const noexcept {
        return px >= x && py >= y && px <= right() && py <= bottom();
    }

    [[nodiscard]] constexpr Rect unite(const Rect& other) const noexcept {
        if (empty()) return other;
        if (other.empty()) return *this;
        float nx = std::min(x, other.x);
        float ny = std::min(y, other.y);
        float nr = std::max(right(), other.right());
        float nb = std::max(bottom(), other.bottom());
        return Rect{nx, ny, nr - nx, nb - ny};
    }

    [[nodiscard]] constexpr Rect intersect(const Rect& other) const noexcept {
        float nx = std::max(x, other.x);
        float ny = std::max(y, other.y);
        float nr = std::min(right(), other.right());
        float nb = std::min(bottom(), other.bottom());
        if (nr <= nx || nb <= ny) return Rect{};
        return Rect{nx, ny, nr - nx, nb - ny};
    }
};

struct CornerRadii {
    float tl = 0.0f;
    float tr = 0.0f;
    float br = 0.0f;
    float bl = 0.0f;

    static constexpr CornerRadii all(float r) noexcept { return CornerRadii{r, r, r, r}; }
};

struct ShapedGlyphQuad {
    uint32_t codepoint = 0;
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
    float u0 = 0.0f, v0 = 0.0f, u1 = 0.0f, v1 = 0.0f;
};

enum class DrawCommandType : uint8_t {
    RoundedRect = 0,
    LiquidGlassPanel,
    GlyphRun,
    VectorIcon,
    CircularArc,
    ImageQuad,
    PushClip,
    PopClip,
    PushOpacity,
    PopOpacity,
    PushRotation,
    PopRotation
};

struct DrawCommand {
    DrawCommandType type = DrawCommandType::RoundedRect;
    Rect bounds{};
    CornerRadii radii{};
    Color fill_color{};
    Color gradient_end_color{};
    bool has_gradient = false;
    float gradient_angle_deg = 135.0f;
    Color border_color{};
    float border_width = 0.0f;
    float opacity = 1.0f;
    float elevation = 0.0f;
    GlassStyle glass{};
    Vec2 local_touch_pos{};                // Local pointer pos ONLY when this glass element is pressed
    float local_touch_glow = 0.0f;         // Per-element spring-animated glow in [0, 1]
    TextureHandle texture{};
    std::string image_path{};              // Local cached image path for GPU RGBA8 ImageQuad
    std::string text;                      // For GlyphRun / software renderer
    float font_size = 16.0f;
    float glyph_scale = 1.0f;              // GPU vertex scale (zero FreeType/HarfBuzz re-rasterization on animate!)
    bool font_bold = false;                // Google Sans Bold vs Regular
    uint16_t icon_id = 0;                  // For VectorIcon (Lucide SystemIcons)
    float stroke_width = 2.0f;             // For VectorIcon / CircularArc
    float icon_rotation = 0.0f;            // Radians rotation around icon center for VectorIcon
    float progress = 0.0f;                 // For CircularArc in [0, 1]
    std::vector<ShapedGlyphQuad> glyphs;
};

struct GlassBackdropRegion {
    Rect capture_rect{};
    float blur_radius = 0.0f;
    uint32_t morph_group_id = 0;
    bool backdrop_dirty = true;            // False when static glass over static content
};

// Immutable snapshot passed from UI/Input Instance -> Render Instance
struct FrameSnapshot {
    uint64_t frame_index = 0;
    uint32_t viewport_width = 0;
    uint32_t viewport_height = 0;
    Color clear_color = Color::from_rgb(0xF8F9FA);
    std::vector<Rect> damage_rects;
    std::vector<GlassBackdropRegion> glass_regions;
    std::vector<DrawCommand> commands;
};

// 3-frame deferred destruction ring queue for GPU resources (textures, buffers, pipelines)
class DeferredDestructionQueue {
public:
    static constexpr size_t kFramesInFlight = 3;

    void defer(uint64_t current_frame, std::function<void()> destroyer) {
        size_t slot = static_cast<size_t>(current_frame % kFramesInFlight);
        rings_[slot].push_back({current_frame, std::move(destroyer)});
    }

    // Releases any resource deferred at least kFramesInFlight frames ago
    size_t collect(uint64_t completed_frame) {
        size_t released = 0;
        for (auto& bucket : rings_) {
            size_t write_idx = 0;
            for (size_t i = 0; i < bucket.size(); ++i) {
                if (completed_frame >= bucket[i].frame_index + kFramesInFlight) {
                    if (bucket[i].destroyer) bucket[i].destroyer();
                    ++released;
                } else {
                    if (write_idx != i) bucket[write_idx] = std::move(bucket[i]);
                    ++write_idx;
                }
            }
            bucket.resize(write_idx);
        }
        return released;
    }

    void flush_all() {
        for (auto& bucket : rings_) {
            for (auto& item : bucket) {
                if (item.destroyer) item.destroyer();
            }
            bucket.clear();
        }
    }

    [[nodiscard]] size_t pending_count() const noexcept {
        size_t n = 0;
        for (const auto& b : rings_) n += b.size();
        return n;
    }

private:
    struct Entry {
        uint64_t frame_index = 0;
        std::function<void()> destroyer;
    };
    std::array<std::vector<Entry>, kFramesInFlight> rings_;
};

} // namespace pixelzero
