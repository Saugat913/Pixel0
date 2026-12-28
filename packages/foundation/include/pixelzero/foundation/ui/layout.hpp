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
    Stretch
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
