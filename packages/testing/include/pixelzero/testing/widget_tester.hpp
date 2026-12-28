#pragma once

#include "pixelzero/foundation/render/frame_snapshot.hpp"
#include "pixelzero/foundation/ui/widgets.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace pixelzero::testing {

// Deterministic Headless Software Renderer for pixel-exact golden screenshot tests
class SoftwareRenderer {
public:
    SoftwareRenderer(uint32_t logical_width, uint32_t logical_height, float dpr = 1.0f);
    ~SoftwareRenderer();
    SoftwareRenderer(const SoftwareRenderer&) = delete;
    SoftwareRenderer& operator=(const SoftwareRenderer&) = delete;

    void set_touch_bloom(Vec2 logical_pos, float glow) noexcept {
        touch_pos_ = logical_pos;
        touch_glow_ = glow;
    }

    void render(const FrameSnapshot& snapshot);

    [[nodiscard]] Color pixel_at(uint32_t x, uint32_t y) const noexcept;
    [[nodiscard]] uint64_t framebuffer_hash() const noexcept;
    [[nodiscard]] uint32_t width() const noexcept { return width_; }
    [[nodiscard]] uint32_t height() const noexcept { return height_; }
    [[nodiscard]] uint32_t logical_width() const noexcept { return logical_width_; }
    [[nodiscard]] uint32_t logical_height() const noexcept { return logical_height_; }
    [[nodiscard]] float dpr() const noexcept { return dpr_; }
    [[nodiscard]] const std::vector<uint8_t>& rgba() const noexcept { return rgba_; }

    // Compare two RGBA framebuffers; returns fraction of differing pixels in [0, 1]
    [[nodiscard]] double diff_ratio(const SoftwareRenderer& other) const noexcept;

    // Export PPM P6 image for visual inspection / golden baselines
    Status write_ppm(const std::string& path) const;

private:
    void blend_pixel(int x, int y, Color src, float alpha_mul = 1.0f);
    void draw_rounded_rect(const Rect& r, float radius, Color fill, Color border, float border_w, float opacity,
                           bool has_gradient = false, Color grad_end = {}, float grad_angle_deg = 135.0f);
    void draw_liquid_glass(const Rect& r, float radius, const GlassStyle& glass, float opacity,
                           Vec2 local_touch_pos, float local_touch_glow);
    void draw_vector_icon(const Rect& r, uint16_t icon_id, float stroke_width, Color color, float opacity);
    void draw_circular_arc(const Rect& r, float progress, float stroke_width, Color active_color, Color track_color, float opacity);

    uint32_t logical_width_;
    uint32_t logical_height_;
    float dpr_ = 1.0f;
    uint32_t width_;
    uint32_t height_;
    Rect active_clip_{};
    std::vector<Rect> clip_stack_;
    Vec2 touch_pos_{0.0f, 0.0f};
    float touch_glow_ = 0.0f;
    std::vector<uint8_t> rgba_;
    void* ft_lib_ = nullptr;
    void* ft_regular_ = nullptr;
    void* ft_bold_ = nullptr;
};

// Widget Test Harness: mounts UI, simulates gestures, asserts layout & frame budgets
class WidgetTester {
public:
    WidgetTester(uint32_t width = 390, uint32_t height = 844, ExpressiveTheme theme = ExpressiveTheme::light())
        : width_(width), height_(height), pipeline_(std::move(theme)), renderer_(width, height) {}

    FrameSnapshot pump(const Widget& root) {
        pipeline_.mount_or_update(root);
        auto snap = pipeline_.build_frame(width_, height_);
        renderer_.render(snap);
        return snap;
    }

    FrameSnapshot pump_existing() {
        auto snap = pipeline_.build_frame(width_, height_);
        renderer_.render(snap);
        return snap;
    }

    void tap(float x, float y, uint64_t ts_ms = 100) {
        pipeline_.dispatch_pointer(PointerEvent{.type = PointerEventType::Down, .x = x, .y = y, .timestamp_ms = ts_ms});
        pipeline_.dispatch_pointer(PointerEvent{.type = PointerEventType::Up, .x = x, .y = y, .timestamp_ms = ts_ms + 30});
    }

    void drag(float x0, float y0, float x1, float y1, uint64_t ts_ms = 100) {
        pipeline_.dispatch_pointer(PointerEvent{.type = PointerEventType::Down, .x = x0, .y = y0, .timestamp_ms = ts_ms});
        pipeline_.dispatch_pointer(PointerEvent{.type = PointerEventType::Move, .x = (x0 + x1) * 0.5f, .y = (y0 + y1) * 0.5f, .timestamp_ms = ts_ms + 16});
        pipeline_.dispatch_pointer(PointerEvent{.type = PointerEventType::Move, .x = x1, .y = y1, .timestamp_ms = ts_ms + 32});
        pipeline_.dispatch_pointer(PointerEvent{.type = PointerEventType::Up, .x = x1, .y = y1, .timestamp_ms = ts_ms + 48});
    }

    [[nodiscard]] UiPipeline& pipeline() noexcept { return pipeline_; }
    [[nodiscard]] SoftwareRenderer& renderer() noexcept { return renderer_; }

private:
    uint32_t width_;
    uint32_t height_;
    Rect active_clip_{};
    std::vector<Rect> clip_stack_;
    UiPipeline pipeline_;
    SoftwareRenderer renderer_;
};

} // namespace pixelzero::testing
