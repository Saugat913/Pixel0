#pragma once

#include "pixelzero/foundation/handle.hpp"
#include "pixelzero/foundation/render/frame_snapshot.hpp"

#include <cmath>
#include <cstdint>
#include <functional>
#include <vector>

namespace pixelzero {

enum class PointerEventType : uint8_t {
    Down = 0,
    Move,
    Up,
    Cancel,
    Scroll
};

struct PointerEvent {
    PointerEventType type = PointerEventType::Down;
    uint32_t pointer_id = 0;
    float x = 0.0f;
    float y = 0.0f;
    float scroll_dx = 0.0f;
    float scroll_dy = 0.0f;
    uint64_t timestamp_ms = 0;
    bool is_wheel = false;
};

enum class GestureKind : uint8_t {
    Tap = 0,
    DoubleTap,
    LongPress,
    Pan,
    HorizontalDrag,
    VerticalDrag,
    Pinch,
    Scroll
};

struct GestureCallbacks {
    std::function<void()> on_tap;
    std::function<void()> on_double_tap;
    std::function<void()> on_long_press;
    std::function<void(Vec2 delta)> on_pan;
    std::function<void(float dx)> on_horizontal_drag;
    std::function<void(float dy)> on_vertical_drag;
    std::function<void(float dy)> on_scroll;
};

// First-class Gesture Arena resolving competing recognizers (e.g., Button inside ScrollView)
class GestureArena {
public:
    static constexpr float kTouchSlop = 8.0f;
    static constexpr uint64_t kLongPressMs = 500;
    static constexpr uint64_t kDoubleTapMs = 300;

    struct Competitor {
        ElementId target{};
        GestureCallbacks callbacks;
        bool accepts_tap = false;
        bool accepts_drag = false;
        bool accepts_scroll = false;
    };

    void begin_pointer(const PointerEvent& ev, std::vector<Competitor> hit_chain) {
        active_ = true;
        down_x_ = last_x_ = ev.x;
        down_y_ = last_y_ = ev.y;
        down_time_ms_ = ev.timestamp_ms;
        winner_ = std::nullopt;
        competitors_ = std::move(hit_chain);
    }

    void update_pointer(const PointerEvent& ev) {
        if (ev.type == PointerEventType::Scroll) {
            for (auto& c : competitors_) {
                if (c.accepts_scroll && c.callbacks.on_scroll) {
                    c.callbacks.on_scroll(ev.scroll_dy);
                    return;
                }
            }
            return;
        }
        if (!active_) return;

        float dx = ev.x - last_x_;
        float dy = ev.y - last_y_;
        float total_dx = ev.x - down_x_;
        float total_dy = ev.y - down_y_;
        float dist = std::hypot(total_dx, total_dy);

        if (ev.type == PointerEventType::Move) {
            if (!winner_.has_value() && dist >= kTouchSlop) {
                // Drag / Scroll beats Tap once touch slop is exceeded!
                for (size_t i = 0; i < competitors_.size(); ++i) {
                    if (competitors_[i].accepts_drag || competitors_[i].accepts_scroll) {
                        winner_ = i;
                        break;
                    }
                }
            }
            if (winner_.has_value()) {
                auto& w = competitors_[*winner_];
                if (w.callbacks.on_pan) w.callbacks.on_pan({dx, dy});
                if (std::abs(total_dx) > std::abs(total_dy) && w.callbacks.on_horizontal_drag) {
                    w.callbacks.on_horizontal_drag(dx);
                } else if (w.callbacks.on_vertical_drag) {
                    w.callbacks.on_vertical_drag(dy);
                }
                if (w.callbacks.on_scroll) w.callbacks.on_scroll(dy);
            }
            last_x_ = ev.x;
            last_y_ = ev.y;
        } else if (ev.type == PointerEventType::Up) {
            if (!winner_.has_value()) {
                // Innermost tap target wins if no drag claimed the arena
                uint64_t held_ms = (ev.timestamp_ms >= down_time_ms_) ? (ev.timestamp_ms - down_time_ms_) : 0;
                for (auto& c : competitors_) {
                    if (held_ms >= kLongPressMs && c.callbacks.on_long_press) {
                        c.callbacks.on_long_press();
                        break;
                    }
                    if (c.accepts_tap && c.callbacks.on_tap) {
                        if (last_tap_target_ == c.target &&
                            ev.timestamp_ms - last_tap_ms_ <= kDoubleTapMs &&
                            c.callbacks.on_double_tap) {
                            c.callbacks.on_double_tap();
                            last_tap_ms_ = 0;
                        } else {
                            c.callbacks.on_tap();
                            last_tap_target_ = c.target;
                            last_tap_ms_ = ev.timestamp_ms;
                        }
                        break;
                    }
                }
            }
            active_ = false;
            winner_ = std::nullopt;
        } else if (ev.type == PointerEventType::Cancel) {
            active_ = false;
            winner_ = std::nullopt;
        }
    }

    [[nodiscard]] bool has_winner() const noexcept { return winner_.has_value(); }

private:
    bool active_ = false;
    float down_x_ = 0.0f, down_y_ = 0.0f;
    float last_x_ = 0.0f, last_y_ = 0.0f;
    uint64_t down_time_ms_ = 0;
    ElementId last_tap_target_{};
    uint64_t last_tap_ms_ = 0;
    std::optional<size_t> winner_;
    std::vector<Competitor> competitors_;
};

} // namespace pixelzero
