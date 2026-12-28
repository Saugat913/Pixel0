#pragma once

#include "pixelzero/foundation/arena.hpp"
#include "pixelzero/foundation/handle.hpp"
#include "pixelzero/foundation/promise.hpp"
#include "pixelzero/foundation/queue.hpp"
#include "pixelzero/foundation/status.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <queue>
#include <thread>
#include <vector>

namespace pixelzero {

struct FrameSnapshotPacket {
    uint64_t frame_index = 0;
    uint64_t timestamp_ns = 0;
    uint32_t viewport_width = 0;
    uint32_t viewport_height = 0;
    std::shared_ptr<const void> payload; // Immutable render command list
};

// Dedicated Worker Pool (Worker Instances 1..N)
class WorkerPool {
public:
    explicit WorkerPool(size_t thread_count = 0);
    ~WorkerPool();

    WorkerPool(const WorkerPool&) = delete;
    WorkerPool& operator=(const WorkerPool&) = delete;

    void enqueue(std::function<void()> task);
    [[nodiscard]] size_t worker_count() const noexcept { return workers_.size(); }
    void shutdown();

private:
    std::vector<std::thread> workers_;
    std::queue<std::function<void()>> tasks_;
    std::mutex mutex_;
    std::condition_variable cv_;
    bool stop_ = false;
};

// Dedicated GPU Render Instance Thread
class RenderInstance {
public:
    using FrameConsumer = std::function<void(const FrameSnapshotPacket&)>;

    explicit RenderInstance(FrameConsumer consumer = {});
    ~RenderInstance();

    RenderInstance(const RenderInstance&) = delete;
    RenderInstance& operator=(const RenderInstance&) = delete;

    // Called from UI/Input Instance: lock-free SPSC submit
    bool submit_snapshot(FrameSnapshotPacket packet);

    [[nodiscard]] uint64_t frames_consumed() const noexcept {
        return frames_consumed_.load(std::memory_order_acquire);
    }

    [[nodiscard]] std::thread::id thread_id() const noexcept {
        return render_thread_id_.load(std::memory_order_acquire);
    }

    void shutdown();

private:
    void thread_loop();

    FrameConsumer consumer_;
    SpscQueue<FrameSnapshotPacket, 16> snapshot_queue_;
    std::atomic<bool> running_{true};
    std::atomic<uint64_t> frames_consumed_{0};
    std::atomic<std::thread::id> render_thread_id_{};
    std::mutex wake_mutex_;
    std::condition_variable wake_cv_;
    std::thread thread_;
};

// 3-Instance Runtime Coordinator (OS/Input Main Thread + Render Instance + Worker Pool)
class Runtime {
public:
    explicit Runtime(size_t worker_threads = 2, RenderInstance::FrameConsumer render_consumer = {});
    ~Runtime();

    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    // Posts a callback to run on the OS/Input (UI) thread via lock-free MPSC queue
    void post_to_ui(std::function<void()> fn);

    // Drains all pending Worker -> UI completion events on the OS/Input thread
    size_t pump_ui_events();

    // Runs work on Worker Pool and marshals Result<T> completion back to the UI thread
    template <typename T, typename Fn>
    Promise<T> run_async(Fn&& work, CancellationToken cancel = {}) {
        PromiseSource<T> source([this](std::function<void()> fn) {
            post_to_ui(std::move(fn));
        }, cancel);
        Promise<T> promise = source.promise();

        workers_.enqueue([src = std::move(source), fn = std::forward<Fn>(work), cancel]() mutable {
            if (cancel.is_cancelled()) {
                src.reject(Status::Cancelled());
                return;
            }
            src.complete(fn());
        });
        return promise;
    }

    // Submits immutable frame snapshot to Render Instance
    bool submit_frame(FrameSnapshotPacket packet);

    [[nodiscard]] FrameArena& frame_arena() noexcept { return frame_arena_; }
    [[nodiscard]] WorkerPool& workers() noexcept { return workers_; }
    [[nodiscard]] RenderInstance& render_instance() noexcept { return render_; }
    [[nodiscard]] std::thread::id ui_thread_id() const noexcept { return ui_thread_id_; }

private:
    std::thread::id ui_thread_id_;
    FrameArena frame_arena_;
    MpscQueue<std::function<void()>> ui_completions_;
    WorkerPool workers_;
    RenderInstance render_;
};

} // namespace pixelzero
