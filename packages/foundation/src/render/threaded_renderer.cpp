#include "pixelzero/foundation/render/threaded_renderer.hpp"

#include <chrono>

namespace pixelzero::render {

ThreadedRenderer::ThreadedRenderer(IRenderer* backend, bool coalesce_stale)
    : backend_(backend), coalesce_stale_(coalesce_stale) {}

ThreadedRenderer::~ThreadedRenderer() {
    shutdown();
}

RendererType ThreadedRenderer::type() const noexcept {
    return backend_ ? backend_->type() : RendererType::SoftwareHeadless;
}

std::string_view ThreadedRenderer::name() const noexcept {
    return backend_ ? backend_->name() : "ThreadedRenderer (Null)";
}

void ThreadedRenderer::ensure_thread_started() {
    if (render_) return;
    render_ = std::make_unique<RenderInstance>(
        [this](const FrameSnapshotPacket& pkt) { consume_packet(pkt); },
        coalesce_stale_);
}

Status ThreadedRenderer::initialize(const SurfaceHandle& surface) {
    if (!backend_) {
        return Status::InvalidArgument("ThreadedRenderer has no underlying IRenderer backend");
    }
    ensure_thread_started();

    Status st = Status::Internal("Render thread unavailable");
    bool dispatched = render_->dispatch_sync([&]() {
        st = backend_->initialize(surface);
        const bool ok = st.ok() && backend_->is_ready();
        ready_.store(ok, std::memory_order_release);
        if (st.ok()) backend_initialized_.store(true, std::memory_order_release);
    });
    if (!dispatched) {
        return Status::Internal("Failed to dispatch initialize to render thread");
    }
    return st;
}

Status ThreadedRenderer::resize(uint32_t width, uint32_t height, float dpr) {
    if (!backend_) {
        return Status::InvalidArgument("ThreadedRenderer has no underlying IRenderer backend");
    }
    if (!render_) {
        return Status::Error(ErrorDomain::Render, 1, "ThreadedRenderer not initialized");
    }
    Status st = Status::Internal("Render thread unavailable");
    bool dispatched = render_->dispatch_sync([&]() {
        st = backend_->resize(width, height, dpr);
        ready_.store(backend_->is_ready(), std::memory_order_release);
    });
    if (!dispatched) {
        return Status::Internal("Failed to dispatch resize to render thread");
    }
    return st;
}

Status ThreadedRenderer::configure_pacing(const FramePacer& pacer) {
    pending_pacing_paused_.store(pacer.is_display_link_paused(), std::memory_order_release);
    pending_pacing_hz_.store(pacer.target_hz(), std::memory_order_release);
    pacing_dirty_.store(true, std::memory_order_release);
    return Status::Ok();
}

Result<RenderFrameStats> ThreadedRenderer::render_frame(const FrameSnapshot& snapshot) {
    if (!backend_ || !render_ || !ready_.load(std::memory_order_acquire)) {
        return Err<RenderFrameStats>(Status::Error(ErrorDomain::Render, 2, "ThreadedRenderer not ready"));
    }

    auto immutable_snap = std::make_shared<FrameSnapshot>(snapshot);
    const uint64_t now_ns = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());

    FrameSnapshotPacket pkt{
        .frame_index = snapshot.frame_index,
        .timestamp_ns = now_ns,
        .viewport_width = snapshot.viewport_width,
        .viewport_height = snapshot.viewport_height,
        .payload = std::move(immutable_snap)
    };

    if (!render_->submit_snapshot(std::move(pkt))) {
        return Err<RenderFrameStats>(Status::Error(ErrorDomain::Render, 4, "Render thread SPSC queue full"));
    }
    submitted_frames_.fetch_add(1, std::memory_order_release);
    return last_completed_stats();
}

void ThreadedRenderer::consume_packet(const FrameSnapshotPacket& pkt) {
    if (!backend_ || !pkt.payload) return;

    if (pacing_dirty_.exchange(false, std::memory_order_acq_rel)) {
        const uint32_t hz = pending_pacing_hz_.load(std::memory_order_acquire);
        const bool paused = pending_pacing_paused_.load(std::memory_order_acquire);
        FramePacer p({.min_hz = 10, .max_hz = std::max<uint32_t>(60, hz)});
        p.update_activity({.has_dirty_nodes = !paused, .has_active_animations = !paused && hz > 60});
        (void)backend_->configure_pacing(p);
    }

    const auto* snap = static_cast<const FrameSnapshot*>(pkt.payload.get());
    auto res = backend_->render_frame(*snap);
    ready_.store(backend_->is_ready(), std::memory_order_release);
    if (res.has_value()) {
        std::lock_guard<std::mutex> lock(stats_mtx_);
        last_stats_ = *res;
    }
    completed_frames_.fetch_add(1, std::memory_order_release);
}

void ThreadedRenderer::wait_idle() {
    if (!render_) return;
    (void)render_->dispatch_sync([]() {});
}

void ThreadedRenderer::shutdown() {
    ready_.store(false, std::memory_order_release);
    if (render_) {
        if (backend_ && backend_initialized_.exchange(false, std::memory_order_acq_rel)) {
            (void)render_->dispatch_sync([this]() {
                backend_->shutdown();
            });
        }
        render_->shutdown();
        render_.reset();
    } else if (backend_ && backend_initialized_.exchange(false, std::memory_order_acq_rel)) {
        backend_->shutdown();
    }
}

RenderFrameStats ThreadedRenderer::last_completed_stats() const {
    std::lock_guard<std::mutex> lock(stats_mtx_);
    return last_stats_;
}

} // namespace pixelzero::render
