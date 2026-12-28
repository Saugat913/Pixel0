#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace pixelzero {

struct FrameProfileSample {
    float total_ms = 0.0f;
    float frame_dt_ms = 16.67f;
    float build_ms = 0.0f;
    float layout_ms = 0.0f;
    float paint_ms = 0.0f;
    float gpu_ms = 0.0f;
    uint32_t nodes_total = 0;
    uint32_t nodes_laid_out = 0;
    uint32_t nodes_painted = 0;
    uint32_t nodes_culled = 0;
    uint32_t nodes_occluded = 0;
    uint32_t draw_cmds = 0;
    uint32_t glass_passes = 0;
    uint32_t dynamic_textures = 0;
};

struct FrameProfileSummary {
    float fps = 0.0f;
    float last_total_ms = 0.0f;
    float avg_total_ms = 0.0f;
    float p95_total_ms = 0.0f;
    float build_ms = 0.0f;
    float layout_ms = 0.0f;
    float paint_ms = 0.0f;
    float gpu_ms = 0.0f;
    uint32_t nodes_total = 0;
    uint32_t nodes_laid_out = 0;
    uint32_t nodes_painted = 0;
    uint32_t nodes_culled = 0;
    uint32_t nodes_occluded = 0;
    uint32_t draw_cmds = 0;
    uint32_t glass_passes = 0;
    uint32_t dynamic_textures = 0;
    uint64_t frame_count = 0;
};

// Real-time rolling 120-frame CPU/GPU/P95/Widget-Tree Profiler for PixelZero Debug Mode
class FrameProfiler {
public:
    static constexpr size_t kWindow = 120;

    static FrameProfiler& instance() noexcept {
        static FrameProfiler inst{};
        return inst;
    }

    void set_enabled(bool enabled) noexcept { enabled_ = enabled; }
    [[nodiscard]] bool enabled() const noexcept { return enabled_; }

    void record(const FrameProfileSample& s) noexcept {
        samples_[cursor_] = s;
        cursor_ = (cursor_ + 1) % kWindow;
        if (count_ < kWindow) ++count_;
        ++total_frames_;
        last_ = s;
    }

    void set_display_refresh_hz(float hz) noexcept { display_hz_ = std::clamp(hz, 30.0f, 120.0f); }
    [[nodiscard]] float display_refresh_hz() const noexcept { return display_hz_; }

    [[nodiscard]] FrameProfileSummary summary() const noexcept {
        FrameProfileSummary out{};
        out.frame_count = total_frames_;
        if (count_ == 0) return out;

        std::array<float, kWindow> totals{};
        float sum = 0.0f;
        float dt_sum = 0.0f;
        size_t dt_cnt = 0;
        for (size_t i = 0; i < count_; ++i) {
            totals[i] = samples_[i].total_ms;
            sum += samples_[i].total_ms;
            if (samples_[i].frame_dt_ms > 2.0f && samples_[i].frame_dt_ms < 250.0f) {
                dt_sum += samples_[i].frame_dt_ms;
                ++dt_cnt;
            }
        }
        std::sort(totals.begin(), totals.begin() + static_cast<std::ptrdiff_t>(count_));
        size_t p95_idx = std::min(count_ - 1, static_cast<size_t>(static_cast<float>(count_) * 0.95f));

        out.last_total_ms = last_.total_ms;
        out.avg_total_ms = sum / static_cast<float>(count_);
        out.p95_total_ms = totals[p95_idx];
        float eff_dt = dt_cnt > 0 ? (dt_sum / static_cast<float>(dt_cnt)) : std::max(1000.0f / display_hz_, out.avg_total_ms);
        out.fps = std::min(display_hz_, 1000.0f / std::max(1.0f, eff_dt));
        out.build_ms = last_.build_ms;
        out.layout_ms = last_.layout_ms;
        out.paint_ms = last_.paint_ms;
        out.gpu_ms = last_.gpu_ms;
        out.nodes_total = last_.nodes_total;
        out.nodes_laid_out = last_.nodes_laid_out;
        out.nodes_painted = last_.nodes_painted;
        out.nodes_culled = last_.nodes_culled;
        out.nodes_occluded = last_.nodes_occluded;
        out.draw_cmds = last_.draw_cmds;
        out.glass_passes = last_.glass_passes;
        out.dynamic_textures = last_.dynamic_textures;
        return out;
    }

    // Returns the most recent N frame total_ms values in chronological order (oldest -> newest) for burst graphs
    [[nodiscard]] std::vector<float> recent_frame_ms(size_t max_bars = 40) const {
        std::vector<float> out;
        size_t n = std::min(count_, max_bars);
        out.reserve(n);
        for (size_t i = 0; i < n; ++i) {
            size_t idx = (cursor_ + kWindow - n + i) % kWindow;
            out.push_back(samples_[idx].total_ms);
        }
        return out;
    }

    [[nodiscard]] std::string format_compact() const {
        auto s = summary();
        char buf[320];
        std::snprintf(buf, sizeof(buf),
                      "%.0f FPS | avg %.1fms | P95 %.1fms | B:%.1f L:%.1f P:%.1f G:%.1f | W:%u/%u Culled:%u Occl:%u | C:%u GL:%u Tex:%u",
                      s.fps, s.avg_total_ms, s.p95_total_ms,
                      s.build_ms, s.layout_ms, s.paint_ms, s.gpu_ms,
                      s.nodes_painted, s.nodes_total, s.nodes_culled, s.nodes_occluded,
                      s.draw_cmds, s.glass_passes, s.dynamic_textures);
        return buf;
    }

private:
    bool enabled_ = true;
    float display_hz_ = 60.0f;
    std::array<FrameProfileSample, kWindow> samples_{};
    FrameProfileSample last_{};
    size_t cursor_ = 0;
    size_t count_ = 0;
    uint64_t total_frames_ = 0;
};

} // namespace pixelzero
