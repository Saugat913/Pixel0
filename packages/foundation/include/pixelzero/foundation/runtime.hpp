#pragma once

#include "pixelzero/foundation/arena.hpp"
#include "pixelzero/foundation/handle.hpp"
#include "pixelzero/foundation/promise.hpp"
#include "pixelzero/foundation/queue.hpp"
#include "pixelzero/foundation/status.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <exception>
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
    // Returns false when shutdown has stopped accepting work.
    [[nodiscard]] bool try_enqueue(std::function<void()> task);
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

    explicit RenderInstance(FrameConsumer consumer = {}, bool coalesce_stale = false);
    ~RenderInstance();

    RenderInstance(const RenderInstance&) = delete;
    RenderInstance& operator=(const RenderInstance&) = delete;

    // Called from UI/Input Instance: lock-free SPSC submit
    bool submit_snapshot(FrameSnapshotPacket packet);

    // Executes a control barrier (initialize/resize/shutdown/flush) synchronously on the render thread.
    // Ensures the render thread exclusively owns all GPU state with zero cross-thread races.
    bool dispatch_sync(std::function<void()> fn);

    [[nodiscard]] uint64_t frames_consumed() const noexcept {
        return frames_consumed_.load(std::memory_order_acquire);
    }

    [[nodiscard]] uint64_t frames_dropped() const noexcept {
        return frames_dropped_.load(std::memory_order_acquire);
    }

    [[nodiscard]] size_t pending_snapshots() const noexcept {
        return snapshot_queue_.size();
    }

    [[nodiscard]] std::thread::id thread_id() const noexcept {
        return render_thread_id_.load(std::memory_order_acquire);
    }

    void shutdown();

private:
    void thread_loop();

    FrameConsumer consumer_;
    bool coalesce_stale_ = false;
    SpscQueue<FrameSnapshotPacket, 16> snapshot_queue_;
    std::queue<std::function<void()>> control_queue_;
    std::atomic<bool> running_{true};
    std::atomic<uint64_t> frames_consumed_{0};
    std::atomic<uint64_t> frames_dropped_{0};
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
        // A promise may outlive its Runtime. Keep the result available to wait()
        // but never dispatch late UI callbacks through a destroyed runtime.
        PromiseSource<T> source([queue = std::weak_ptr{ui_completions_}](std::function<void()> fn) {
            if (auto ui = queue.lock()) ui->push(std::move(fn));
        }, cancel);
        Promise<T> promise = source.promise();

        auto task = [src = source, fn = std::forward<Fn>(work), cancel]() mutable {
            if (cancel.is_cancelled()) {
                src.reject(Status::Cancelled());
                return;
            }
#if defined(__cpp_exceptions)
            try {
                src.complete(fn());
            } catch (const std::exception& e) {
                src.reject(Status::Internal(e.what()));
            } catch (...) {
                src.reject(Status::Internal("Async task threw an exception"));
            }
#else
            src.complete(fn());
#endif
        };
        if (!workers_.try_enqueue(std::move(task))) {
            source.reject(Status::Cancelled("Worker pool stopped"));
        }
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
    using UiQueue = MpscQueue<std::function<void()>>;
    std::shared_ptr<UiQueue> ui_completions_ = std::make_shared<UiQueue>();
    WorkerPool workers_;
    RenderInstance render_;
};

} // namespace pixelzero
