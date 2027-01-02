#include "pixelzero/foundation/platform/host_coordinator.hpp"
#include "pixelzero/foundation/render/vulkan_common.hpp"
#include "pixelzero/foundation/ui/components.hpp"

#include <cassert>
#include <chrono>
#include <iostream>
#include <thread>
#include <vector>

using namespace pixelzero;
using namespace pixelzero::platform;
using namespace pixelzero::render;

namespace {

class TestHostAdapter final : public HostAdapter {
public:
    void request_vsync() override { ++vsync_requests; }
    void pump_events(bool is_suspended, bool needs_continuous) override {
        ++pump_calls;
        last_pump_suspended = is_suspended;
        last_pump_continuous = needs_continuous;
    }
    void on_surface_changed(uint32_t lw, uint32_t lh, uint32_t pw, uint32_t ph, float dpr) override {
        ++surface_changes;
        last_lw = lw; last_lh = lh; last_pw = pw; last_ph = ph; last_dpr = dpr;
    }
    Widget decorate_root(Widget root) override {
        ++decorate_calls;
        return root;
    }
    void on_before_tick(uint64_t frame_number) override {
        ++before_tick_calls;
        last_before_tick_frame = frame_number;
    }
    [[nodiscard]] bool has_external_activity() const noexcept override {
        return external_activity;
    }
    bool fallback_software_render(const FrameSnapshot&) override {
        ++fallback_renders;
        return true;
    }
    void on_lifecycle_changed(native::LifecycleEvent ev) override {
        lifecycle_events.push_back(ev);
    }

    int vsync_requests = 0;
    int pump_calls = 0;
    bool last_pump_suspended = false;
    bool last_pump_continuous = false;
    int surface_changes = 0;
    uint32_t last_lw = 0, last_lh = 0, last_pw = 0, last_ph = 0;
    float last_dpr = 1.0f;
    int decorate_calls = 0;
    int before_tick_calls = 0;
    uint64_t last_before_tick_frame = 0;
    bool external_activity = false;
    int fallback_renders = 0;
    std::vector<native::LifecycleEvent> lifecycle_events;
};

void test_lifecycle_and_frame_loop() {
    std::vector<native::LifecycleEvent> global_events;
    uint64_t tok = native::AppLifecycle::add_listener([&](native::LifecycleEvent ev) {
        global_events.push_back(ev);
    });

    int build_count = 0;
    int tick_count = 0;
    App app;
    app.theme(ExpressiveTheme::dark());
    app.root([&]() {
        ++build_count;
        return Container({
            .width = 200.0f,
            .height = 80.0f,
            .color = Color::from_rgb(0x1E293B),
            .children = { Text("Hello Coordinator") }
        });
    });
    app.on_tick([&](float dt) {
        assert(dt >= 0.001f && dt <= 0.05f);
        ++tick_count;
        return false;
    });

    HeadlessRenderer renderer(QuadTopology::Triangles6, true);
    TestHostAdapter adapter;
    HostCoordinator coord;

    assert(coord.initialize(app, &renderer, adapter, TargetPlatform::Android).ok());
    assert(coord.is_initialized());
    assert(coord.is_foreground());
    assert(global_events.size() == 1 && global_events.back() == native::LifecycleEvent::Launch);
    assert(adapter.lifecycle_events.size() == 1 && adapter.lifecycle_events.back() == native::LifecycleEvent::Launch);

    // Surface setup initializes IRenderer and updates MediaQuery
    SurfaceHandle surf{nullptr, 780, 1688, 2.0f};
    coord.on_surface_changed(390, 844, 780, 1688, 2.0f, &surf);
    assert(renderer.is_ready());
    assert(adapter.surface_changes == 1);
    assert(MediaQuery::width() == 390.0f);
    assert(MediaQuery::height() == 844.0f);

    // First frame renders through pump -> tick -> rebuild -> paint -> render
    auto out1 = coord.step_frame(0.016f);
    assert(out1 == FrameStepOutcome::Rendered);
    assert(coord.rendered_frames() == 1);
    assert(build_count == 1);
    assert(tick_count == 1);
    assert(adapter.decorate_calls == 1);
    assert(adapter.before_tick_calls == 1);
    assert(adapter.pump_calls == 1);
    assert(renderer.last_geometry_hash() != 0);

    // Pause dispatches AppLifecycle::Pause and suspends rendering
    coord.on_pause();
    assert(!coord.is_foreground());
    assert(global_events.back() == native::LifecycleEvent::Pause);
    assert(adapter.lifecycle_events.back() == native::LifecycleEvent::Pause);

    auto out_paused = coord.step_frame(0.016f);
    assert(out_paused == FrameStepOutcome::Suspended);
    assert(coord.skipped_suspended_frames() == 1);
    assert(coord.rendered_frames() == 1);

    // Resume dispatches AppLifecycle::Resume and resumes rendering
    coord.on_resume();
    assert(coord.is_foreground());
    assert(global_events.back() == native::LifecycleEvent::Resume);
    assert(adapter.lifecycle_events.back() == native::LifecycleEvent::Resume);

    auto out_resumed = coord.step_frame(0.016f);
    assert(out_resumed == FrameStepOutcome::Rendered);
    assert(coord.rendered_frames() == 2);

    // Window suspension (e.g., desktop minimize) also dispatches Pause/Resume
    coord.on_window_suspended(true);
    assert(coord.is_suspended());
    assert(global_events.back() == native::LifecycleEvent::Pause);
    assert(coord.step_frame(0.016f) == FrameStepOutcome::Suspended);

    coord.on_window_suspended(false);
    assert(!coord.is_suspended());
    assert(global_events.back() == native::LifecycleEvent::Resume);
    assert(coord.step_frame(0.016f) == FrameStepOutcome::Rendered);

    // Theme change on App automatically syncs UiPipeline and forces rebuild
    int prev_builds = build_count;
    app.theme(ExpressiveTheme::light());
    coord.mark_dirty(true, 100);
    assert(coord.step_frame(0.016f) == FrameStepOutcome::Rendered);
    assert(build_count == prev_builds + 1);
    assert(coord.pipeline()->theme().colors.surface == ExpressiveTheme::light().colors.surface);

    // Input batching coalesces multiple pointer events into a single VSync request
    int vsync_before = adapter.vsync_requests;
    coord.begin_input_batch();
    coord.dispatch_pointer(PointerEventType::Down, 50.0f, 30.0f);
    coord.dispatch_pointer(PointerEventType::Move, 60.0f, 35.0f);
    coord.dispatch_pointer(PointerEventType::Up, 65.0f, 35.0f);
    assert(adapter.vsync_requests == vsync_before);
    coord.end_input_batch(true);
    assert(adapter.vsync_requests == vsync_before + 1);

    // Shutdown dispatches AppLifecycle::Terminate and shuts down renderer
    coord.shutdown();
    assert(!coord.is_initialized());
    assert(!renderer.is_ready());
    assert(global_events.back() == native::LifecycleEvent::Terminate);
    assert(adapter.lifecycle_events.back() == native::LifecycleEvent::Terminate);

    native::AppLifecycle::remove_listener(tok);
}

void test_software_fallback_when_no_gpu_renderer() {
    App app;
    app.root([]() {
        return Container({.width = 100.0f, .height = 50.0f, .color = Color::from_rgb(0x10B981)});
    });

    TestHostAdapter adapter;
    HostCoordinator coord;
    assert(coord.initialize(app, nullptr, adapter, TargetPlatform::Android).ok());
    coord.on_surface_changed(390, 844, 780, 1688, 2.0f, nullptr);

    auto out = coord.step_frame(0.016f);
    assert(out == FrameStepOutcome::Rendered);
    assert(adapter.fallback_renders == 1);
    assert(coord.rendered_frames() == 1);

    coord.shutdown();
}

// Slow GPU renderer mock that verifies all GPU calls run exclusively on the render thread
// and that a 20ms raster pass never stalls UI/input frame submission on the UI thread.
class SlowThreadCheckingRenderer final : public IRenderer {
public:
    explicit SlowThreadCheckingRenderer(std::thread::id ui_tid, int sleep_ms)
        : ui_tid_(ui_tid), sleep_ms_(sleep_ms) {}

    [[nodiscard]] RendererType type() const noexcept override { return RendererType::VulkanDesktop; }
    [[nodiscard]] std::string_view name() const noexcept override { return "SlowThreadCheck"; }
    [[nodiscard]] bool is_ready() const noexcept override { return ready_.load(std::memory_order_acquire); }

    Status initialize(const SurfaceHandle& s) override {
        auto tid = std::this_thread::get_id();
        assert(tid != ui_tid_ && "initialize() must execute on dedicated render thread");
        owner_tid_ = tid;
        ready_.store(s.width > 0 && s.height > 0, std::memory_order_release);
        ++init_calls;
        return Status::Ok();
    }

    Status resize(uint32_t w, uint32_t h, float) override {
        assert(std::this_thread::get_id() == owner_tid_ && "resize() must execute on render thread");
        ready_.store(w > 0 && h > 0, std::memory_order_release);
        ++resize_calls;
        return Status::Ok();
    }

    Status configure_pacing(const FramePacer&) override {
        assert(std::this_thread::get_id() == owner_tid_ && "configure_pacing() must execute on render thread");
        return Status::Ok();
    }

    Result<RenderFrameStats> render_frame(const FrameSnapshot& snap) override {
        assert(std::this_thread::get_id() == owner_tid_ && "render_frame() must execute on render thread");
        if (sleep_ms_ > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(sleep_ms_));
        }
        last_rendered_frame_idx.store(snap.frame_index, std::memory_order_release);
        render_calls.fetch_add(1, std::memory_order_release);
        RenderFrameStats st{};
        st.frame_index = snap.frame_index;
        st.draw_calls = 1;
        return st;
    }

    void shutdown() override {
        if (owner_tid_ != std::thread::id{}) {
            assert(std::this_thread::get_id() == owner_tid_ && "shutdown() must execute on render thread");
        }
        ready_.store(false, std::memory_order_release);
        ++shutdown_calls;
    }

    std::atomic<int> init_calls{0};
    std::atomic<int> resize_calls{0};
    std::atomic<int> render_calls{0};
    std::atomic<int> shutdown_calls{0};
    std::atomic<uint64_t> last_rendered_frame_idx{0};

private:
    std::thread::id ui_tid_;
    std::thread::id owner_tid_{};
    int sleep_ms_ = 0;
    std::atomic<bool> ready_{false};
};

void test_render_thread_pipelining_and_isolation() {
    const auto ui_tid = std::this_thread::get_id();
    SlowThreadCheckingRenderer slow_gpu(ui_tid, 20);

    App app;
    app.theme(ExpressiveTheme::dark());
    app.root([]() {
        return Container({.width = 300.0f, .height = 120.0f, .color = Color::from_rgb(0x2563EB)});
    });

    TestHostAdapter adapter;
    HostCoordinator coord;
    assert(coord.initialize(app, &slow_gpu, adapter, TargetPlatform::Windows, true).ok());
    assert(coord.is_render_thread_active());

    SurfaceHandle surf{nullptr, 1280, 800, 1.0f};
    coord.on_surface_changed(1280, 800, 1280, 800, 1.0f, &surf);
    assert(slow_gpu.init_calls.load() == 1);
    assert(coord.render_thread_id() != std::thread::id{});
    assert(coord.render_thread_id() != ui_tid);

    // Submit 6 frames back-to-back on UI thread while render thread takes 20ms/frame.
    // UI thread must NOT stall for 6 * 20ms = 120ms!
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 6; ++i) {
        coord.mark_dirty(true, 200);
        assert(coord.step_frame(0.016f) == FrameStepOutcome::Rendered);
    }
    const auto ui_elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();
    assert(ui_elapsed_ms < 80 && "Slow render thread must not stall UI/input thread!");

    // Resize executes synchronously on render thread with zero data races
    coord.on_surface_changed(1440, 900, 1440, 900, 1.0f, nullptr);
    assert(slow_gpu.resize_calls.load() == 1);

    // Flush ensures all submitted work completes cleanly on render thread
    coord.flush_render_thread();
    assert(slow_gpu.render_calls.load() >= 1);
    assert(slow_gpu.render_calls.load() <= 6); // Stale coalescing may drop intermediate queued snapshots

    // Shutdown executes on render thread and joins cleanly
    coord.shutdown();
    assert(slow_gpu.shutdown_calls.load() == 1);
    assert(!coord.is_render_thread_active());
}

} // namespace

int main() {
    test_lifecycle_and_frame_loop();
    test_software_fallback_when_no_gpu_renderer();
    test_render_thread_pipelining_and_isolation();
    std::cout << "[PASS] HostCoordinator, HostAdapter, AppLifecycle & Render-Thread Runtime tests passed!\n";
    return 0;
}
