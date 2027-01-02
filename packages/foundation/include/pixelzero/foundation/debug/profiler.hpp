#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace pixelzero {

enum class JankSource : uint8_t {
    None = 0,
    Build,
    Raster,
    Present
};

// Flutter FrameTiming equivalent: per-frame monotonic microsecond timestamps and
// build / raster / present phase durations for jank attribution and trace export.
struct FrameTiming {
    uint64_t frame_number = 0;
    uint64_t vsync_start_us = 0;
    uint64_t build_start_us = 0;
    uint64_t build_finish_us = 0;
    uint64_t paint_finish_us = 0;
    uint64_t raster_start_us = 0;
    uint64_t raster_finish_us = 0;
    uint64_t present_finish_us = 0;

    [[nodiscard]] float build_duration_ms() const noexcept {
        if (paint_finish_us >= build_start_us && build_start_us > 0) {
            return static_cast<float>(paint_finish_us - build_start_us) / 1000.0f;
        }
        if (build_finish_us >= build_start_us) {
            return static_cast<float>(build_finish_us - build_start_us) / 1000.0f;
        }
        return 0.0f;
    }

    [[nodiscard]] float raster_duration_ms() const noexcept {
        return (raster_finish_us >= raster_start_us)
            ? static_cast<float>(raster_finish_us - raster_start_us) / 1000.0f
            : 0.0f;
    }

    [[nodiscard]] float present_duration_ms() const noexcept {
        return (present_finish_us >= raster_finish_us)
            ? static_cast<float>(present_finish_us - raster_finish_us) / 1000.0f
            : 0.0f;
    }

    [[nodiscard]] float total_span_ms() const noexcept {
        if (present_finish_us >= vsync_start_us && vsync_start_us > 0) {
            return static_cast<float>(present_finish_us - vsync_start_us) / 1000.0f;
        }
        return build_duration_ms() + raster_duration_ms() + present_duration_ms();
    }

    [[nodiscard]] bool is_jank(float frame_budget_ms) const noexcept {
        return frame_budget_ms > 0.0f && total_span_ms() > frame_budget_ms;
    }

    [[nodiscard]] JankSource jank_source(float frame_budget_ms) const noexcept {
        if (!is_jank(frame_budget_ms)) return JankSource::None;
        const float b = build_duration_ms();
        const float r = raster_duration_ms();
        const float p = present_duration_ms();
        if (b >= r && b >= p) return JankSource::Build;
        if (r >= p) return JankSource::Raster;
        return JankSource::Present;
    }
};

struct FrameProfileSample {
    float total_ms = 0.0f;
    float frame_dt_ms = 16.67f;
    float build_ms = 0.0f;
    float layout_ms = 0.0f;
    float paint_ms = 0.0f;
    float gpu_ms = 0.0f;
    float raster_ms = 0.0f;
    float present_ms = 0.0f;
    uint32_t nodes_total = 0;
    uint32_t nodes_laid_out = 0;
    uint32_t nodes_painted = 0;
    uint32_t nodes_culled = 0;
    uint32_t nodes_occluded = 0;
    uint32_t draw_cmds = 0;
    uint32_t glass_passes = 0;
    uint32_t dynamic_textures = 0;
    FrameTiming timing{};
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
    float raster_ms = 0.0f;
    float present_ms = 0.0f;
    float avg_build_ms = 0.0f;
    float avg_raster_ms = 0.0f;
    float avg_present_ms = 0.0f;
    uint32_t jank_frames = 0;
    uint32_t build_jank_frames = 0;
    uint32_t raster_jank_frames = 0;
    uint32_t present_jank_frames = 0;
    JankSource last_jank_source = JankSource::None;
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

// Real-time rolling 120-frame Build/Raster/Present Profiler with Chrome Trace (--trace) export
class FrameProfiler {
public:
    static constexpr size_t kWindow = 120;
    using TimingsCallback = std::function<void(const FrameTiming&)>;

    static FrameProfiler& instance() noexcept {
        static FrameProfiler inst{};
        return inst;
    }

    ~FrameProfiler() {
        stop_trace();
    }

    void set_enabled(bool enabled) noexcept {
        std::lock_guard<std::mutex> lk(mu_);
        enabled_ = enabled;
    }
    [[nodiscard]] bool enabled() const noexcept {
        std::lock_guard<std::mutex> lk(mu_);
        return enabled_;
    }

    void set_display_refresh_hz(float hz) noexcept {
        std::lock_guard<std::mutex> lk(mu_);
        display_hz_ = std::clamp(hz, 30.0f, 120.0f);
    }
    [[nodiscard]] float display_refresh_hz() const noexcept {
        std::lock_guard<std::mutex> lk(mu_);
        return display_hz_;
    }

    [[nodiscard]] float frame_budget_ms() const noexcept {
        std::lock_guard<std::mutex> lk(mu_);
        return 1000.0f / std::max(30.0f, display_hz_);
    }

    void add_timings_callback(TimingsCallback cb) {
        if (!cb) return;
        std::lock_guard<std::mutex> lk(mu_);
        callbacks_.push_back(std::move(cb));
    }

    void clear_timings_callbacks() {
        std::lock_guard<std::mutex> lk(mu_);
        callbacks_.clear();
    }

    // Opens a Chrome Trace Event Format (chrome://tracing & Perfetto) JSON file
    bool start_trace(const std::string& path) {
        std::lock_guard<std::mutex> lk(mu_);
        stop_trace_locked();
        if (path.empty()) return false;
        trace_file_.open(path, std::ios::out | std::ios::trunc);
        if (!trace_file_.is_open()) return false;
        trace_path_ = path;
        trace_first_event_ = true;
        trace_active_ = true;
        trace_file_ << "[\n";
        trace_file_.flush();
        return true;
    }

    void stop_trace() {
        std::lock_guard<std::mutex> lk(mu_);
        stop_trace_locked();
    }

    [[nodiscard]] bool is_tracing() const noexcept {
        std::lock_guard<std::mutex> lk(mu_);
        return trace_active_;
    }

    [[nodiscard]] std::string trace_path() const {
        std::lock_guard<std::mutex> lk(mu_);
        return trace_path_;
    }

    void reset() {
        std::lock_guard<std::mutex> lk(mu_);
        samples_.fill(FrameProfileSample{});
        last_ = FrameProfileSample{};
        cursor_ = 0;
        count_ = 0;
        total_frames_ = 0;
    }

    void record(const FrameProfileSample& raw_sample) {
        FrameProfileSample s = raw_sample;
        if (s.raster_ms <= 0.0f && s.present_ms <= 0.0f && s.gpu_ms > 0.0f) {
            s.raster_ms = s.gpu_ms;
        }
        if (s.timing.frame_number == 0) {
            s.timing.frame_number = total_frames_ + 1;
        }
        if (s.timing.present_finish_us == 0 && s.timing.vsync_start_us == 0 && s.total_ms > 0.0f) {
            const uint64_t ui_us = static_cast<uint64_t>(std::max(0.0f, s.build_ms + s.layout_ms + s.paint_ms) * 1000.0f);
            const uint64_t rast_us = static_cast<uint64_t>(std::max(0.0f, s.raster_ms) * 1000.0f);
            const uint64_t pres_us = static_cast<uint64_t>(std::max(0.0f, s.present_ms) * 1000.0f);
            const uint64_t base = (total_frames_ + 1) * 16667ULL;
            s.timing.vsync_start_us = base;
            s.timing.build_start_us = base;
            s.timing.build_finish_us = base + static_cast<uint64_t>(std::max(0.0f, s.build_ms) * 1000.0f);
            s.timing.paint_finish_us = base + ui_us;
            s.timing.raster_start_us = s.timing.paint_finish_us;
            s.timing.raster_finish_us = s.timing.raster_start_us + rast_us;
            s.timing.present_finish_us = s.timing.raster_finish_us + pres_us;
        }

        std::vector<TimingsCallback> cbs_copy;
        {
            std::lock_guard<std::mutex> lk(mu_);
            samples_[cursor_] = s;
            cursor_ = (cursor_ + 1) % kWindow;
            if (count_ < kWindow) ++count_;
            ++total_frames_;
            last_ = s;

            if (trace_active_ && trace_file_.is_open()) {
                write_trace_frame_locked(s);
            }
            cbs_copy = callbacks_;
        }

        for (const auto& cb : cbs_copy) {
            if (cb) cb(s.timing);
        }
    }

    [[nodiscard]] FrameTiming last_timing() const noexcept {
        std::lock_guard<std::mutex> lk(mu_);
        return last_.timing;
    }

    [[nodiscard]] FrameProfileSummary summary() const noexcept {
        std::lock_guard<std::mutex> lk(mu_);
        FrameProfileSummary out{};
        out.frame_count = total_frames_;
        if (count_ == 0) return out;

        const float budget_ms = 1000.0f / std::max(30.0f, display_hz_);
        std::array<float, kWindow> totals{};
        float sum = 0.0f;
        float sum_build = 0.0f;
        float sum_raster = 0.0f;
        float sum_present = 0.0f;
        float dt_sum = 0.0f;
        size_t dt_cnt = 0;

        for (size_t i = 0; i < count_; ++i) {
            const auto& sp = samples_[i];
            totals[i] = sp.total_ms;
            sum += sp.total_ms;
            sum_build += (sp.build_ms + sp.layout_ms + sp.paint_ms);
            sum_raster += sp.raster_ms;
            sum_present += sp.present_ms;
            if (sp.frame_dt_ms > 2.0f && sp.frame_dt_ms < 250.0f) {
                dt_sum += sp.frame_dt_ms;
                ++dt_cnt;
            }
            const JankSource js = sp.timing.jank_source(budget_ms);
            if (js != JankSource::None) {
                ++out.jank_frames;
                if (js == JankSource::Build) ++out.build_jank_frames;
                else if (js == JankSource::Raster) ++out.raster_jank_frames;
                else if (js == JankSource::Present) ++out.present_jank_frames;
            }
        }
        std::sort(totals.begin(), totals.begin() + static_cast<std::ptrdiff_t>(count_));
        size_t p95_idx = std::min(count_ - 1, static_cast<size_t>(static_cast<float>(count_) * 0.95f));

        const float inv_n = 1.0f / static_cast<float>(count_);
        out.last_total_ms = last_.total_ms;
        out.avg_total_ms = sum * inv_n;
        out.p95_total_ms = totals[p95_idx];
        out.avg_build_ms = sum_build * inv_n;
        out.avg_raster_ms = sum_raster * inv_n;
        out.avg_present_ms = sum_present * inv_n;
        out.last_jank_source = last_.timing.jank_source(budget_ms);

        float eff_dt = dt_cnt > 0 ? (dt_sum / static_cast<float>(dt_cnt)) : std::max(budget_ms, out.avg_total_ms);
        out.fps = std::min(display_hz_, 1000.0f / std::max(1.0f, eff_dt));
        out.build_ms = last_.build_ms;
        out.layout_ms = last_.layout_ms;
        out.paint_ms = last_.paint_ms;
        out.gpu_ms = last_.gpu_ms;
        out.raster_ms = last_.raster_ms;
        out.present_ms = last_.present_ms;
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
        std::lock_guard<std::mutex> lk(mu_);
        std::vector<float> out;
        size_t n = std::min(count_, max_bars);
        out.reserve(n);
        for (size_t i = 0; i < n; ++i) {
            size_t idx = (cursor_ + kWindow - n + i) % kWindow;
            out.push_back(samples_[idx].total_ms);
        }
        return out;
    }

    [[nodiscard]] std::vector<FrameTiming> recent_timings(size_t max_frames = 60) const {
        std::lock_guard<std::mutex> lk(mu_);
        std::vector<FrameTiming> out;
        size_t n = std::min(count_, max_frames);
        out.reserve(n);
        for (size_t i = 0; i < n; ++i) {
            size_t idx = (cursor_ + kWindow - n + i) % kWindow;
            out.push_back(samples_[idx].timing);
        }
        return out;
    }

    [[nodiscard]] std::string format_compact() const {
        auto s = summary();
        char buf[384];
        std::snprintf(buf, sizeof(buf),
                      "%.0f FPS | avg %.1fms | P95 %.1fms | Build:%.1f (Rbd:%.1f L:%.1f P:%.1f) | Raster:%.1f | Pres:%.1f | Jank:%u | W:%u/%u | C:%u GL:%u Tex:%u",
                      s.fps, s.avg_total_ms, s.p95_total_ms,
                      s.build_ms + s.layout_ms + s.paint_ms, s.build_ms, s.layout_ms, s.paint_ms,
                      s.raster_ms, s.present_ms, s.jank_frames,
                      s.nodes_painted, s.nodes_total,
                      s.draw_cmds, s.glass_passes, s.dynamic_textures);
        return buf;
    }

private:
    void stop_trace_locked() {
        if (trace_active_ && trace_file_.is_open()) {
            trace_file_ << "\n]\n";
            trace_file_.flush();
            trace_file_.close();
        }
        trace_active_ = false;
        trace_first_event_ = true;
    }

    void emit_trace_event_locked(const char* name, const char* cat, int tid,
                                 uint64_t ts_us, uint64_t dur_us,
                                 const FrameProfileSample& s, bool is_jank) {
        if (!trace_first_event_) {
            trace_file_ << ",\n";
        }
        trace_first_event_ = false;
        char line[512];
        std::snprintf(line, sizeof(line),
                      "  {\"name\":\"%s\",\"cat\":\"%s\",\"ph\":\"X\",\"pid\":1,\"tid\":%d,"
                      "\"ts\":%llu,\"dur\":%llu,"
                      "\"args\":{\"frame\":%llu,\"draw_cmds\":%u,\"glass_passes\":%u,\"jank\":%s}}",
                      name, cat, tid,
                      static_cast<unsigned long long>(ts_us),
                      static_cast<unsigned long long>(dur_us),
                      static_cast<unsigned long long>(s.timing.frame_number),
                      s.draw_cmds, s.glass_passes, is_jank ? "true" : "false");
        trace_file_ << line;
    }

    void write_trace_frame_locked(const FrameProfileSample& s) {
        const auto& t = s.timing;
        const float budget = 1000.0f / std::max(30.0f, display_hz_);
        const bool jank = t.is_jank(budget);

        const uint64_t build_dur = (t.build_finish_us >= t.build_start_us) ? (t.build_finish_us - t.build_start_us) : 0;
        const uint64_t paint_dur = (t.paint_finish_us >= t.build_finish_us) ? (t.paint_finish_us - t.build_finish_us) : 0;
        const uint64_t raster_dur = (t.raster_finish_us >= t.raster_start_us) ? (t.raster_finish_us - t.raster_start_us) : 0;
        const uint64_t present_dur = (t.present_finish_us >= t.raster_finish_us) ? (t.present_finish_us - t.raster_finish_us) : 0;

        emit_trace_event_locked("Frame::Build", "ui", 1, t.build_start_us, build_dur, s, jank);
        emit_trace_event_locked("Frame::LayoutPaint", "ui", 1, t.build_finish_us, paint_dur, s, jank);
        emit_trace_event_locked("Frame::Raster", "gpu", 2, t.raster_start_us, raster_dur, s, jank);
        emit_trace_event_locked("Frame::Present", "gpu", 2, t.raster_finish_us, present_dur, s, jank);
    }

    mutable std::mutex mu_;
    bool enabled_ = true;
    float display_hz_ = 60.0f;
    std::array<FrameProfileSample, kWindow> samples_{};
    FrameProfileSample last_{};
    size_t cursor_ = 0;
    size_t count_ = 0;
    uint64_t total_frames_ = 0;
    std::vector<TimingsCallback> callbacks_;
    std::ofstream trace_file_;
    std::string trace_path_;
    bool trace_active_ = false;
    bool trace_first_event_ = true;
};

} // namespace pixelzero
