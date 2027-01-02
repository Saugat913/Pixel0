#pragma once

#include "pixelzero/foundation/app.hpp"
#include "pixelzero/foundation/platform/native_modules.hpp"
#include "pixelzero/foundation/platform/platform_capabilities.hpp"
#include "pixelzero/foundation/render/frame_snapshot.hpp"
#include "pixelzero/foundation/render/pacing.hpp"
#include "pixelzero/foundation/render/renderer.hpp"
#include "pixelzero/foundation/render/threaded_renderer.hpp"
#include "pixelzero/foundation/status.hpp"
#include "pixelzero/foundation/ui/layout.hpp"

#include <atomic>
#include <cstdint>
#include <memory>

namespace pixelzero::platform {

enum class FrameStepOutcome : uint8_t {
    Rendered = 0,
    SkippedIdle,
    Suspended,
    NotReady
};

// Thin per-platform adapter plugged into HostCoordinator.
// Desktop (GLFW), Android (ANativeActivity/AChoreographer), and iOS (UIKit/MTKView)
// each implement only their platform-specific hooks while sharing one frame loop.
class HostAdapter {
public:
    virtual ~HostAdapter() = default;

    // Request the platform scheduler (VSync / Choreographer / CADisplayLink / empty event)
    // to wake up for the next frame. Safe to call from any thread.
    virtual void request_vsync() = 0;

    // Optional event-pump hook (Desktop calls wait_events/poll_events; mobile hosts are callback-driven).
    virtual void pump_events(bool is_suspended, bool needs_continuous) {
        (void)is_suspended;
        (void)needs_continuous;
    }

    // Optional surface-change notification after MediaQuery & renderer resize are processed.
    virtual void on_surface_changed(uint32_t logical_w, uint32_t logical_h,
                                    uint32_t phys_w, uint32_t phys_h, float dpr) {
        (void)logical_w; (void)logical_h; (void)phys_w; (void)phys_h; (void)dpr;
    }

    // Optional root widget decoration (e.g., Desktop custom traffic-light title bar).
    virtual Widget decorate_root(Widget root) { return root; }

    // Optional pre-tick hook (e.g., Android periodic hardware media session sync).
    virtual void on_before_tick(uint64_t frame_number) { (void)frame_number; }

    // Returns true if external playback/activity requires continuous VSync even when UI is static.
    [[nodiscard]] virtual bool has_external_activity() const noexcept { return false; }

    // Optional software-render fallback when hardware IRenderer is unavailable.
    virtual bool fallback_software_render(const FrameSnapshot& snapshot) {
        (void)snapshot;
        return false;
    }

    // Optional lifecycle observer invoked whenever HostCoordinator dispatches AppLifecycle.
    virtual void on_lifecycle_changed(native::LifecycleEvent event) { (void)event; }
};

// Unified cross-platform frame & lifecycle coordinator:
// Owns the single shared tick -> pump -> rebuild -> paint -> render loop,
// adaptive idle gating, grace window, theme synchronization, FrameProfiler telemetry,
// and AppLifecycle (Launch / Resume / Pause / Terminate) dispatch.
class HostCoordinator {
public:
    HostCoordinator();
    ~HostCoordinator();

    HostCoordinator(const HostCoordinator&) = delete;
    HostCoordinator& operator=(const HostCoordinator&) = delete;

    // Initializes the coordinator, creates UiPipeline, wires app rebuild callback,
    // optionally spins up a dedicated RenderInstance thread (SPSC frame channel),
    // and dispatches AppLifecycle::Launch.
    Status initialize(App& app,
                      IRenderer* renderer,
                      HostAdapter& adapter,
                      TargetPlatform platform = compile_time_platform(),
                      bool use_render_thread = false);

    // Dispatches AppLifecycle::Terminate, shuts down renderer (if owned/ready), and resets pipeline.
    void shutdown();

    // Lifecycle transitions (all dispatch native::AppLifecycle and notify HostAdapter)
    void on_resume();
    void on_pause();
    void on_window_suspended(bool suspended);

    // Surface / DPI updates (updates MediaQuery, resizes IRenderer, marks dirty)
    void on_surface_changed(uint32_t logical_w, uint32_t logical_h,
                            uint32_t phys_w, uint32_t phys_h, float dpr,
                            const SurfaceHandle* init_surface = nullptr);

    // Input forwarding into UiPipeline + dirty/grace scheduling
    void begin_input_batch() noexcept;
    void end_input_batch(bool request_frame = true);
    void dispatch_pointer(PointerEventType type, float x, float y, uint32_t pointer_id = 0,
                          int64_t grace_ms = 500);
    void dispatch_scroll(float x, float y, float dx, float dy, int64_t grace_ms = 550);

    // Thread-safe invalidation & grace extension
    void mark_dirty(bool with_grace = true, int64_t grace_ms = 450);
    void request_rebuild(bool wake_vsync = true, int64_t grace_ms = 450);
    void extend_grace(int64_t duration_ms) noexcept;

    // Executes one unified pump -> tick -> rebuild -> paint -> render step.
    FrameStepOutcome step_frame(float raw_dt_sec);

    // Accessors
    [[nodiscard]] bool is_initialized() const noexcept { return initialized_; }
    [[nodiscard]] bool is_foreground() const noexcept { return foreground_; }
    [[nodiscard]] bool is_suspended() const noexcept { return suspended_; }
    [[nodiscard]] bool is_in_grace() const noexcept;
    [[nodiscard]] bool needs_continuous_frames() const noexcept;
    [[nodiscard]] uint64_t rendered_frames() const noexcept { return rendered_frames_; }
    [[nodiscard]] uint64_t skipped_idle_frames() const noexcept { return skipped_idle_frames_; }
    [[nodiscard]] uint64_t skipped_suspended_frames() const noexcept { return skipped_suspended_frames_; }
    [[nodiscard]] UiPipeline* pipeline() noexcept { return pipeline_.get(); }
    [[nodiscard]] const UiPipeline* pipeline() const noexcept { return pipeline_.get(); }
    [[nodiscard]] FramePacer& pacer() noexcept { return pacer_; }
    [[nodiscard]] const FramePacer& pacer() const noexcept { return pacer_; }
    [[nodiscard]] const FrameSnapshot& last_snapshot() const noexcept { return cached_snapshot_; }

    // Allows hosts to swap the active IRenderer pointer (e.g., surface recreation on mobile)
    void set_renderer(IRenderer* renderer) noexcept { renderer_ = renderer; }

    // Returns the active IRenderer (ThreadedRenderer wrapper when render thread is enabled, else raw backend).
    [[nodiscard]] IRenderer* active_renderer() noexcept {
        return threaded_renderer_ ? static_cast<IRenderer*>(threaded_renderer_.get()) : renderer_;
    }
    [[nodiscard]] bool is_render_thread_active() const noexcept { return threaded_renderer_ != nullptr; }
    [[nodiscard]] std::thread::id render_thread_id() const noexcept {
        return threaded_renderer_ ? threaded_renderer_->render_thread_id() : std::thread::id{};
    }
    void flush_render_thread() {
        if (threaded_renderer_) threaded_renderer_->wait_idle();
    }

private:
    static int64_t monotonic_now_ns() noexcept;

    App* app_ = nullptr;
    IRenderer* renderer_ = nullptr;
    std::unique_ptr<render::ThreadedRenderer> threaded_renderer_;
    HostAdapter* adapter_ = nullptr;
    TargetPlatform platform_ = compile_time_platform();

    std::unique_ptr<UiPipeline> pipeline_;
    FramePacer pacer_{{.min_hz = 10, .max_hz = 120}};
    FrameSnapshot cached_snapshot_{};

    uint32_t logical_w_ = 0;
    uint32_t logical_h_ = 0;
    uint32_t phys_w_ = 0;
    uint32_t phys_h_ = 0;
    float dpr_ = 1.0f;

    bool initialized_ = false;
    bool foreground_ = true;
    bool suspended_ = false;
    bool has_mounted_ = false;
    bool in_render_ = false;
    bool in_input_batch_ = false;

    std::atomic<bool> widget_tree_dirty_{true};
    std::atomic<bool> frame_dirty_{true};
    std::atomic<bool> pending_rebuild_{false};
    std::atomic<int64_t> active_until_ns_{0};

    uint64_t frame_counter_ = 0;
    uint64_t rendered_frames_ = 0;
    uint64_t skipped_idle_frames_ = 0;
    uint64_t skipped_suspended_frames_ = 0;
};

} // namespace pixelzero::platform
