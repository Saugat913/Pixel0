#pragma once

#include "pixelzero/foundation/render/frame_snapshot.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

namespace pixelzero {

enum class TextDirection : uint8_t {
    Ltr = 0,
    Rtl
};

enum class MainAxisAlignment : uint8_t {
    Start = 0,
    Center,
    End,
    SpaceBetween,
    SpaceEvenly
};

enum class CrossAxisAlignment : uint8_t {
    Start = 0,
    Center,
    End,
    Stretch,
    Baseline
};

enum class IntrinsicAxis : uint8_t {
    Width = 0,
    Height
};

enum class IntrinsicMode : uint8_t {
    Min = 0,
    Max
};

enum class Alignment : uint8_t {
    TopLeft = 0,
    TopCenter,
    TopRight,
    CenterLeft,
    Center,
    CenterRight,
    BottomLeft,
    BottomCenter,
    BottomRight
};

struct EdgeInsets {
    float left = 0.0f;
    float top = 0.0f;
    float right = 0.0f;
    float bottom = 0.0f;

    static constexpr EdgeInsets all(float v) noexcept { return {v, v, v, v}; }
    static constexpr EdgeInsets symmetric(float horizontal, float vertical) noexcept {
        return {horizontal, vertical, horizontal, vertical};
    }
    [[nodiscard]] constexpr float horizontal() const noexcept { return left + right; }
    [[nodiscard]] constexpr float vertical() const noexcept { return top + bottom; }
};

struct Size {
    float width = 0.0f;
    float height = 0.0f;

    constexpr bool operator==(const Size&) const noexcept = default;
};

struct BoxConstraints {
    float min_width = 0.0f;
    float max_width = std::numeric_limits<float>::infinity();
    float min_height = 0.0f;
    float max_height = std::numeric_limits<float>::infinity();

    static constexpr BoxConstraints tight(float w, float h) noexcept {
        return {w, w, h, h};
    }

    static constexpr BoxConstraints loose(float w, float h) noexcept {
        return {0.0f, w, 0.0f, h};
    }

    [[nodiscard]] Size constrain(Size s) const noexcept {
        return Size{
            std::clamp(s.width, min_width, max_width),
            std::clamp(s.height, min_height, max_height)
        };
    }

    [[nodiscard]] BoxConstraints deflate(EdgeInsets pad) const noexcept {
        float h = pad.horizontal();
        float v = pad.vertical();
        float mw = std::max(0.0f, min_width - h);
        float xw = std::isinf(max_width) ? max_width : std::max(0.0f, max_width - h);
        float mh = std::max(0.0f, min_height - v);
        float xh = std::isinf(max_height) ? max_height : std::max(0.0f, max_height - v);
        return BoxConstraints{mw, std::max(mw, xw), mh, std::max(mh, xh)};
    }

    constexpr bool operator==(const BoxConstraints&) const noexcept = default;
};

// Sliver Protocol: lazy, scroll-driven linear layout geometry (RenderSliver equivalent)
enum class ScrollAxis : uint8_t {
    Vertical = 0,
    Horizontal
};

struct SliverConstraints {
    ScrollAxis axis = ScrollAxis::Vertical;
    float scroll_offset = 0.0f;           // Pixels of this sliver scrolled past leading viewport edge
    float preceding_scroll_extent = 0.0f; // Cumulative scroll_extent of all preceding slivers
    float overlap = 0.0f;                 // Overlap from preceding pinned/floating slivers
    float remaining_paint_extent = 0.0f;  // Remaining visible viewport extent for this sliver
    float cross_axis_extent = 0.0f;       // Viewport cross-axis extent
    float viewport_main_axis_extent = 0.0f;
    float cache_extent = 250.0f;          // Pre-layout cache margin beyond visible viewport
};

struct SliverGeometry {
    float scroll_extent = 0.0f;           // Total scrollable extent of this sliver
    float paint_extent = 0.0f;            // Visible painted extent within viewport
    float paint_origin = 0.0f;            // Offset from nominal paint cursor
    float layout_extent = 0.0f;           // Extent consumed for advancing subsequent slivers
    float max_paint_extent = 0.0f;        // Maximum possible painted extent
    float cache_extent = 0.0f;            // Cache extent consumed
    float scroll_offset_correction = 0.0f;
    float first_progress = 0.0f;          // [0..1] fraction scrolled past leading edge (e.g. header collapse)
    size_t first_visible_index = 0;       // First child index visible in viewport
    size_t visible_count = 0;             // Count of children visible in viewport
    bool has_visual_overflow = false;
    bool visible = true;
};

struct ChildVicinity {
    size_t x_index = 0; // Column index
    size_t y_index = 0; // Row index

    constexpr bool operator==(const ChildVicinity&) const noexcept = default;
};

struct TwoDimensionalViewportGeometry {
    SliverGeometry horizontal{};
    SliverGeometry vertical{};
    size_t first_visible_row = 0;
    size_t visible_row_count = 0;
    size_t first_visible_col = 0;
    size_t visible_col_count = 0;
    size_t materialized_cell_count = 0;
};

// Granular Invalidation Flags (SRS 3.4)
enum DirtyFlags : uint8_t {
    DirtyNone           = 0,
    DirtyNeedsBuild     = 1 << 0,
    DirtyNeedsLayout    = 1 << 1,
    DirtyNeedsPaint     = 1 << 2,
    DirtyNeedsComposite = 1 << 3,
    DirtyNeedsSemantics = 1 << 4,
    DirtyAll            = DirtyNeedsBuild | DirtyNeedsLayout | DirtyNeedsPaint | DirtyNeedsComposite | DirtyNeedsSemantics
};

} // namespace pixelzero
