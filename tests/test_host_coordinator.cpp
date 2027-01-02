#include "pixelzero/foundation/platform/host_coordinator.hpp"
#include "pixelzero/foundation/render/vulkan_common.hpp"
#include "pixelzero/foundation/ui/components.hpp"

#include <cassert>
#include <iostream>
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

} // namespace

int main() {
    test_lifecycle_and_frame_loop();
    test_software_fallback_when_no_gpu_renderer();
    std::cout << "[PASS] HostCoordinator & HostAdapter unified loop + AppLifecycle tests passed!\n";
    return 0;
}
