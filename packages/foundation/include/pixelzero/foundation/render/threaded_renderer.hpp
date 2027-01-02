#pragma once

#include "pixelzero/foundation/render/renderer.hpp"
#include "pixelzero/foundation/runtime.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>

namespace pixelzero::render {

// Render-Thread Runtime wrapper implementing IRenderer:
// - Routes render_frame() non-blockingly through RenderInstance's SpscQueue<FrameSnapshotPacket, 16>
//   so slow GPU rasterization never stalls UI/input handling on the main thread.
// - Owns/executes all GPU backend calls (initialize, resize, configure_pacing, render_frame, shutdown)
//   exclusively on the dedicated render thread via synchronous control barriers.
class ThreadedRenderer final : public IRenderer {
public:
    explicit ThreadedRenderer(IRenderer* backend, bool coalesce_stale = true);
    ~ThreadedRenderer() override;

    ThreadedRenderer(const ThreadedRenderer&) = delete;
    ThreadedRenderer& operator=(const ThreadedRenderer&) = delete;

    [[nodiscard]] RendererType type() const noexcept override;
    [[nodiscard]] std::string_view name() const noexcept override;
    [[nodiscard]] bool is_ready() const noexcept override {
        return ready_.load(std::memory_order_acquire);
    }

    Status initialize(const SurfaceHandle& surface) override;
    Status resize(uint32_t width, uint32_t height, float dpr = 1.0f) override;
    Status configure_pacing(const FramePacer& pacer) override;
    Result<RenderFrameStats> render_frame(const FrameSnapshot& snapshot) override;
    void shutdown() override;

    // Waits until all previously submitted frames have been consumed by the render thread.
    void wait_idle();

    [[nodiscard]] uint64_t submitted_frames() const noexcept {
        return submitted_frames_.load(std::memory_order_acquire);
    }
    [[nodiscard]] uint64_t completed_frames() const noexcept {
        return completed_frames_.load(std::memory_order_acquire);
    }
    [[nodiscard]] uint64_t dropped_stale_frames() const noexcept {
        return render_ ? render_->frames_dropped() : 0;
    }
    [[nodiscard]] std::thread::id render_thread_id() const noexcept {
        return render_ ? render_->thread_id() : std::thread::id{};
    }
    [[nodiscard]] RenderFrameStats last_completed_stats() const;

private:
    void ensure_thread_started();
    void consume_packet(const FrameSnapshotPacket& pkt);

    IRenderer* backend_ = nullptr;
    bool coalesce_stale_ = true;
    std::unique_ptr<RenderInstance> render_;

    std::atomic<bool> ready_{false};
    std::atomic<bool> backend_initialized_{false};
    std::atomic<uint64_t> submitted_frames_{0};
    std::atomic<uint64_t> completed_frames_{0};
    std::atomic<uint32_t> pending_pacing_hz_{0};
    std::atomic<bool> pending_pacing_paused_{false};
    std::atomic<bool> pacing_dirty_{false};

    mutable std::mutex stats_mtx_;
    RenderFrameStats last_stats_{};
};

} // namespace pixelzero::render
