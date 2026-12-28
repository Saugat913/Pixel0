#pragma once

#include <algorithm>
#include <cstdint>

namespace pixelzero {

struct FramePacingConfig {
    uint32_t min_hz = 10;
    uint32_t max_hz = 120;
    uint32_t preferred_frame_latency = 1;
};

struct FrameActivityState {
    bool has_dirty_nodes = false;
    bool has_active_animations = false;
    bool has_settling_scroll_physics = false;
    bool has_pending_input = false;
};

// Adaptive Sync Pacer enforcing Idle = 0 FPS (display link completely paused when idle).
class FramePacer {
public:
    explicit FramePacer(FramePacingConfig cfg = {}) : cfg_(cfg) {}

    void update_activity(const FrameActivityState& state) noexcept {
        activity_ = state;
        const bool active = state.has_dirty_nodes ||
                            state.has_active_animations ||
                            state.has_settling_scroll_physics ||
                            state.has_pending_input;
        display_link_paused_ = !active;

        if (!active) {
            target_hz_ = 0;
        } else if (state.has_active_animations || state.has_settling_scroll_physics || state.has_pending_input) {
            target_hz_ = cfg_.max_hz;
        } else {
            // Single static dirty frame (e.g. state update without animation)
            target_hz_ = std::clamp<uint32_t>(60, cfg_.min_hz, cfg_.max_hz);
        }
    }

    [[nodiscard]] bool is_display_link_paused() const noexcept { return display_link_paused_; }
    [[nodiscard]] uint32_t target_hz() const noexcept { return target_hz_; }
    [[nodiscard]] uint64_t target_frame_budget_ns() const noexcept {
        if (target_hz_ == 0) return 0;
        return 1'000'000'000ULL / static_cast<uint64_t>(target_hz_);
    }
    [[nodiscard]] const FramePacingConfig& config() const noexcept { return cfg_; }

private:
    FramePacingConfig cfg_;
    FrameActivityState activity_{};
    bool display_link_paused_ = true;
    uint32_t target_hz_ = 0;
};

} // namespace pixelzero
