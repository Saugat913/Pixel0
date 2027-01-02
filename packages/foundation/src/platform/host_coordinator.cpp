#include "pixelzero/foundation/platform/host_coordinator.hpp"

#include "pixelzero/foundation/debug/profiler.hpp"
#include "pixelzero/foundation/render/glass.hpp"
#include "pixelzero/foundation/ui/navigator.hpp"

#include <algorithm>
#include <chrono>

namespace pixelzero::platform {

HostCoordinator::HostCoordinator() = default;

HostCoordinator::~HostCoordinator() {
    shutdown();
}

int64_t HostCoordinator::monotonic_now_ns() noexcept {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void HostCoordinator::extend_grace(int64_t duration_ms) noexcept {
    if (duration_ms <= 0) return;
    const int64_t target = monotonic_now_ns() + duration_ms * 1'000'000LL;
    int64_t cur = active_until_ns_.load(std::memory_order_acquire);
    while (cur < target && !active_until_ns_.compare_exchange_weak(cur, target, std::memory_order_release)) {}
}

bool HostCoordinator::is_in_grace() const noexcept {
    return monotonic_now_ns() < active_until_ns_.load(std::memory_order_acquire);
}

bool HostCoordinator::needs_continuous_frames() const noexcept {
    if (!initialized_ || suspended_ || !foreground_) return false;
    if (widget_tree_dirty_.load(std::memory_order_acquire)) return true;
    if (frame_dirty_.load(std::memory_order_acquire)) return true;
    if (pending_rebuild_.load(std::memory_order_acquire)) return true;
    if (!has_mounted_) return true;
    if (is_in_grace()) return true;
    if (pipeline_ && pipeline_->has_active_animations()) return true;
    if (Navigator::is_animating()) return true;
    if (adapter_ && adapter_->has_external_activity()) return true;
    return false;
}

Status HostCoordinator::initialize(App& app,
                                   IRenderer* renderer,
                                   HostAdapter& adapter,
                                   TargetPlatform platform,
                                   bool use_render_thread) {
    if (initialized_) return Status::Ok();

    app_ = &app;
    renderer_ = renderer;
    adapter_ = &adapter;
    platform_ = platform;
    if (use_render_thread && renderer_) {
        threaded_renderer_ = std::make_unique<render::ThreadedRenderer>(renderer_, true);
    } else {
        threaded_renderer_.reset();
    }

    pipeline_ = std::make_unique<UiPipeline>(app.app_theme());
    has_mounted_ = false;
    foreground_ = true;
    suspended_ = false;
    in_render_ = false;
    in_input_batch_ = false;
    widget_tree_dirty_.store(true, std::memory_order_release);
    frame_dirty_.store(true, std::memory_order_release);
    pending_rebuild_.store(false, std::memory_order_release);
    extend_grace(1000);

    app.set_rebuild_callback([this]() {
        request_rebuild(true, 600);
    });

    initialized_ = true;
    native::AppLifecycle::dispatch(native::LifecycleEvent::Launch);
    if (adapter_) adapter_->on_lifecycle_changed(native::LifecycleEvent::Launch);
    return Status::Ok();
}

void HostCoordinator::shutdown() {
    if (!initialized_) return;
    initialized_ = false;

    native::AppLifecycle::dispatch(native::LifecycleEvent::Terminate);
    if (adapter_) adapter_->on_lifecycle_changed(native::LifecycleEvent::Terminate);

    if (app_) {
        app_->set_rebuild_callback(nullptr);
    }
    if (threaded_renderer_) {
        threaded_renderer_->shutdown();
        threaded_renderer_.reset();
    } else if (renderer_) {
        renderer_->shutdown();
    }
    pipeline_.reset();
    app_ = nullptr;
    renderer_ = nullptr;
    adapter_ = nullptr;
    has_mounted_ = false;
    foreground_ = false;
    suspended_ = true;
}

void HostCoordinator::on_resume() {
    if (!initialized_) return;
    foreground_ = true;
    if (phys_w_ > 0 && phys_h_ > 0) {
        suspended_ = false;
    }
    native::AppLifecycle::dispatch(native::LifecycleEvent::Resume);
    if (adapter_) adapter_->on_lifecycle_changed(native::LifecycleEvent::Resume);
    mark_dirty(true, 450);
    if (adapter_) adapter_->request_vsync();
}

void HostCoordinator::on_pause() {
    if (!initialized_) return;
    foreground_ = false;
    pacer_.update_activity({.has_dirty_nodes = false, .has_active_animations = false});
    if (auto* r = active_renderer(); r && r->is_ready()) {
        (void)r->configure_pacing(pacer_);
    }
    native::AppLifecycle::dispatch(native::LifecycleEvent::Pause);
    if (adapter_) adapter_->on_lifecycle_changed(native::LifecycleEvent::Pause);
}

void HostCoordinator::on_window_suspended(bool suspended) {
    if (!initialized_) return;
    const bool was_suspended = suspended_;
    suspended_ = suspended || (phys_w_ == 0 || phys_h_ == 0);
    if (suspended_ && !was_suspended) {
        pacer_.update_activity({.has_dirty_nodes = false, .has_active_animations = false});
        if (renderer_ && renderer_->is_ready()) {
            (void)renderer_->configure_pacing(pacer_);
        }
        native::AppLifecycle::dispatch(native::LifecycleEvent::Pause);
        if (adapter_) adapter_->on_lifecycle_changed(native::LifecycleEvent::Pause);
    } else if (!suspended_ && was_suspended) {
        native::AppLifecycle::dispatch(native::LifecycleEvent::Resume);
        if (adapter_) adapter_->on_lifecycle_changed(native::LifecycleEvent::Resume);
        mark_dirty(true, 450);
        if (adapter_) adapter_->request_vsync();
    }
}

void HostCoordinator::on_surface_changed(uint32_t logical_w, uint32_t logical_h,
                                         uint32_t phys_w, uint32_t phys_h, float dpr,
                                         const SurfaceHandle* init_surface) {
    dpr_ = std::max(0.5f, dpr);
    logical_w_ = logical_w;
    logical_h_ = logical_h;
    phys_w_ = phys_w;
    phys_h_ = phys_h;

    if (phys_w == 0 || phys_h == 0) {
        suspended_ = true;
        return;
    }

    MediaQuery::update(static_cast<float>(std::max<uint32_t>(1, logical_w)),
                       static_cast<float>(std::max<uint32_t>(1, logical_h)),
                       dpr_,
                       platform_,
                       static_cast<float>(phys_w),
                       static_cast<float>(phys_h));

    if (auto* r = active_renderer()) {
        if (!r->is_ready() && init_surface) {
            (void)r->initialize(*init_surface);
        } else if (r->is_ready()) {
            (void)r->resize(phys_w, phys_h, dpr_);
        }
    }

    if (adapter_) {
        adapter_->on_surface_changed(logical_w, logical_h, phys_w, phys_h, dpr_);
    }
    widget_tree_dirty_.store(true, std::memory_order_release);
    frame_dirty_.store(true, std::memory_order_release);
    extend_grace(500);
}

void HostCoordinator::begin_input_batch() noexcept {
    in_input_batch_ = true;
}

void HostCoordinator::end_input_batch(bool request_frame) {
    in_input_batch_ = false;
    if (request_frame) {
        mark_dirty(true, 450);
        if (adapter_) adapter_->request_vsync();
    }
}

void HostCoordinator::dispatch_pointer(PointerEventType type, float x, float y,
                                       uint32_t pointer_id, int64_t grace_ms) {
    if (!initialized_ || !pipeline_) return;
    const uint64_t now_ms = static_cast<uint64_t>(monotonic_now_ns() / 1'000'000LL);
    pipeline_->dispatch_pointer(PointerEvent{
        .type = type, .pointer_id = pointer_id, .x = x, .y = y, .timestamp_ms = now_ms});
    widget_tree_dirty_.store(true, std::memory_order_release);
    frame_dirty_.store(true, std::memory_order_release);
    extend_grace(grace_ms);
    if (!in_input_batch_ && adapter_) {
        adapter_->request_vsync();
    }
}

void HostCoordinator::dispatch_scroll(float x, float y, float dx, float dy, int64_t grace_ms) {
    if (!initialized_ || !pipeline_) return;
    pipeline_->dispatch_scroll(x, y, dx, dy);
    widget_tree_dirty_.store(true, std::memory_order_release);
    frame_dirty_.store(true, std::memory_order_release);
    extend_grace(grace_ms);
    if (!in_input_batch_ && adapter_) {
        adapter_->request_vsync();
    }
}

void HostCoordinator::mark_dirty(bool with_grace, int64_t grace_ms) {
    frame_dirty_.store(true, std::memory_order_release);
    if (with_grace) extend_grace(grace_ms);
}

void HostCoordinator::request_rebuild(bool wake_vsync, int64_t grace_ms) {
    widget_tree_dirty_.store(true, std::memory_order_release);
    frame_dirty_.store(true, std::memory_order_release);
    if (in_render_) {
        pending_rebuild_.store(true, std::memory_order_release);
    }
    extend_grace(grace_ms);
    if (wake_vsync && !in_input_batch_ && adapter_) {
        adapter_->request_vsync();
    }
}

FrameStepOutcome HostCoordinator::step_frame(float raw_dt_sec) {
    if (!initialized_ || !pipeline_ || !app_ || !adapter_) {
        return FrameStepOutcome::NotReady;
    }
    if (in_render_) {
        pending_rebuild_.store(true, std::memory_order_release);
        return FrameStepOutcome::NotReady;
    }

    // 1) Pump platform events (Desktop wait_events / poll_events; no-op on callback-driven mobile)
    adapter_->pump_events(suspended_ || !foreground_, needs_continuous_frames());

    // 2) Suspended / background / zero-surface gate
    if (suspended_ || !foreground_ || phys_w_ == 0 || phys_h_ == 0) {
        ++skipped_suspended_frames_;
        return FrameStepOutcome::Suspended;
    }

    // 3) Adaptive idle gate (0% GPU burn when static)
    const bool dirty = frame_dirty_.exchange(false, std::memory_order_acq_rel);
    const bool tree_dirty = widget_tree_dirty_.load(std::memory_order_acquire);
    const bool pending = pending_rebuild_.load(std::memory_order_acquire);
    const bool anims = pipeline_->has_active_animations() || Navigator::is_animating();
    const bool ext_active = adapter_->has_external_activity();
    const bool in_grace = is_in_grace();

    if (!dirty && !tree_dirty && !pending && !anims && !ext_active && !in_grace && has_mounted_) {
        pacer_.update_activity({.has_dirty_nodes = false, .has_active_animations = false});
        if (renderer_ && renderer_->is_ready()) {
            (void)renderer_->configure_pacing(pacer_);
        }
        ++skipped_idle_frames_;
        return FrameStepOutcome::SkippedIdle;
    }

    in_render_ = true;
    bool did_render = false;

    do {
        pending_rebuild_.store(false, std::memory_order_release);
        const auto frame_start = std::chrono::steady_clock::now();
        ++frame_counter_;

        // 4) Tick phase (clamped dt across all platforms)
        const float dt = std::clamp(raw_dt_sec, 0.001f, 0.05f);
        adapter_->on_before_tick(frame_counter_);

        const bool app_tick = app_->tick_fn() ? app_->tick_fn()(dt) : false;
        const bool nav_tick = Navigator::tick(dt);
        const bool spring_tick = pipeline_->step_animations(dt);
        const bool has_anims = pipeline_->has_active_animations();

        // 5) Theme synchronization (uniform across Desktop, Android, iOS)
        if (pipeline_->theme().colors.surface != app_->app_theme().colors.surface) {
            pipeline_->set_theme(app_->app_theme());
            widget_tree_dirty_.store(true, std::memory_order_release);
        }

        const bool w_dirty = widget_tree_dirty_.exchange(false, std::memory_order_acq_rel);
        if (app_tick || nav_tick || spring_tick || has_anims || w_dirty) {
            extend_grace(450);
        }

        // 6) Rebuild phase
        const auto t_build0 = std::chrono::steady_clock::now();
        const bool do_rebuild = w_dirty || app_tick || nav_tick || spring_tick || !has_mounted_;
        if (do_rebuild && app_->root_builder()) {
            Widget root = adapter_->decorate_root(app_->root_builder()());
            pipeline_->mount_or_update(std::move(root));
            has_mounted_ = true;
        }
        const auto t_build1 = std::chrono::steady_clock::now();

        // 7) Pacing update
        const bool fast_anim = nav_tick || spring_tick || has_anims;
        pacer_.update_activity({
            .has_dirty_nodes = do_rebuild,
            .has_active_animations = fast_anim || app_tick
        });
        if (auto* r = active_renderer(); r && r->is_ready()) {
            (void)r->configure_pacing(pacer_);
        }

        // 8) Layout & Paint phase
        pipeline_->build_frame_into(
            std::max<uint32_t>(1, logical_w_),
            std::max<uint32_t>(1, logical_h_),
            cached_snapshot_);
        const auto t_paint_end = std::chrono::steady_clock::now();

        // 9) Render phase
        const auto t_gpu0 = std::chrono::steady_clock::now();
        uint32_t glass_passes = 0;
        uint32_t dyn_textures = 0;
        double backend_raster_ms = -1.0;
        double backend_present_ms = -1.0;
        bool rendered_ok = false;

        if (auto* r = active_renderer(); r && r->is_ready()) {
            auto res = r->render_frame(cached_snapshot_);
            if (res.has_value()) {
                rendered_ok = true;
                glass_passes = res->glass_blur_passes;
                dyn_textures = res->dynamic_texture_count;
                if (res->raster_ms > 0.0 || res->present_ms > 0.0) {
                    backend_raster_ms = res->raster_ms;
                    backend_present_ms = res->present_ms;
                }
            }
        }
        if (!rendered_ok) {
            rendered_ok = adapter_->fallback_software_render(cached_snapshot_);
        }
        const auto t_gpu1 = std::chrono::steady_clock::now();

        if (rendered_ok) {
            did_render = true;
            ++rendered_frames_;

            const auto to_us = [](std::chrono::steady_clock::time_point tp) noexcept -> uint64_t {
                return static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::microseconds>(tp.time_since_epoch()).count());
            };

            const auto& m = pipeline_->last_metrics();
            const float gpu_wall_ms = std::chrono::duration<float, std::milli>(t_gpu1 - t_gpu0).count();
            const float raster_ms = (backend_raster_ms >= 0.0)
                ? static_cast<float>(backend_raster_ms)
                : gpu_wall_ms;
            const float present_ms = (backend_present_ms >= 0.0)
                ? static_cast<float>(backend_present_ms)
                : 0.0f;
            const float total_ms = std::chrono::duration<float, std::milli>(t_gpu1 - frame_start).count();

            const uint64_t raster_start_us = to_us(t_gpu0);
            const uint64_t raster_dur_us = static_cast<uint64_t>(std::max(0.0f, raster_ms) * 1000.0f);
            const uint64_t present_dur_us = static_cast<uint64_t>(std::max(0.0f, present_ms) * 1000.0f);
            const uint64_t present_end_us = std::max(to_us(t_gpu1), raster_start_us + raster_dur_us + present_dur_us);

            FrameTiming timing{
                .frame_number = frame_counter_,
                .vsync_start_us = to_us(frame_start),
                .build_start_us = to_us(t_build0),
                .build_finish_us = to_us(t_build1),
                .paint_finish_us = to_us(t_paint_end),
                .raster_start_us = raster_start_us,
                .raster_finish_us = raster_start_us + raster_dur_us,
                .present_finish_us = present_end_us
            };

            FrameProfileSample prof{
                .total_ms = total_ms,
                .frame_dt_ms = raw_dt_sec * 1000.0f,
                .build_ms = std::chrono::duration<float, std::milli>(t_build1 - t_build0).count(),
                .layout_ms = m.layout_ms,
                .paint_ms = m.paint_ms,
                .gpu_ms = gpu_wall_ms,
                .raster_ms = raster_ms,
                .present_ms = present_ms,
                .nodes_total = m.total_elements,
                .nodes_laid_out = m.nodes_laid_out,
                .nodes_painted = m.nodes_painted,
                .nodes_culled = m.nodes_culled,
                .nodes_occluded = m.nodes_occluded,
                .draw_cmds = static_cast<uint32_t>(cached_snapshot_.commands.size()),
                .glass_passes = glass_passes,
                .dynamic_textures = dyn_textures,
                .timing = timing
            };
            FrameProfiler::instance().record(prof);
            GlassSystemConfig::report_frame_time_ms(total_ms);
        }
    } while (pending_rebuild_.load(std::memory_order_acquire) && !suspended_ && foreground_);

    in_render_ = false;

    if (needs_continuous_frames()) {
        adapter_->request_vsync();
    }

    return did_render ? FrameStepOutcome::Rendered : FrameStepOutcome::NotReady;
}

} // namespace pixelzero::platform
