#include "pixelzero/foundation/runtime.hpp"

#include <algorithm>

namespace pixelzero {

WorkerPool::WorkerPool(size_t thread_count) {
    if (thread_count == 0) {
        thread_count = std::max<size_t>(2, std::thread::hardware_concurrency() / 2);
    }
    workers_.reserve(thread_count);
    for (size_t i = 0; i < thread_count; ++i) {
        workers_.emplace_back([this]() {
            for (;;) {
                std::function<void()> task;
                {
                    std::unique_lock<std::mutex> lock(mutex_);
                    cv_.wait(lock, [this]() { return stop_ || !tasks_.empty(); });
                    if (stop_ && tasks_.empty()) return;
                    task = std::move(tasks_.front());
                    tasks_.pop();
                }
                if (task) task();
            }
        });
    }
}

WorkerPool::~WorkerPool() {
    shutdown();
}

void WorkerPool::enqueue(std::function<void()> task) {
    (void)try_enqueue(std::move(task));
}

bool WorkerPool::try_enqueue(std::function<void()> task) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stop_) return false;
        tasks_.push(std::move(task));
    }
    cv_.notify_one();
    return true;
}

void WorkerPool::shutdown() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stop_) return;
        stop_ = true;
    }
    cv_.notify_all();
    for (auto& w : workers_) {
        if (w.joinable()) w.join();
    }
    workers_.clear();
}

RenderInstance::RenderInstance(FrameConsumer consumer, bool coalesce_stale)
    : consumer_(std::move(consumer)),
      coalesce_stale_(coalesce_stale),
      thread_([this]() { thread_loop(); }) {}

RenderInstance::~RenderInstance() {
    shutdown();
}

bool RenderInstance::submit_snapshot(FrameSnapshotPacket packet) {
    if (!running_.load(std::memory_order_acquire)) return false;
    bool ok = snapshot_queue_.try_push(std::move(packet));
    if (ok) {
        wake_cv_.notify_one();
    }
    return ok;
}

bool RenderInstance::dispatch_sync(std::function<void()> fn) {
    if (!fn) return true;
    if (!running_.load(std::memory_order_acquire)) return false;
    if (std::this_thread::get_id() == render_thread_id_.load(std::memory_order_acquire)) {
        fn();
        return true;
    }

    std::mutex done_mtx;
    std::condition_variable done_cv;
    bool done = false;
    {
        std::lock_guard<std::mutex> lock(wake_mutex_);
        if (!running_.load(std::memory_order_acquire)) return false;
        control_queue_.push([&]() {
            fn();
            {
                std::lock_guard<std::mutex> dl(done_mtx);
                done = true;
            }
            done_cv.notify_one();
        });
    }
    wake_cv_.notify_one();

    std::unique_lock<std::mutex> dl(done_mtx);
    done_cv.wait(dl, [&]() { return done || !running_.load(std::memory_order_acquire); });
    return done;
}

void RenderInstance::shutdown() {
    bool expected = true;
    if (!running_.compare_exchange_strong(expected, false, std::memory_order_acq_rel)) {
        return;
    }
    wake_cv_.notify_all();
    if (thread_.joinable()) {
        thread_.join();
    }
}

void RenderInstance::thread_loop() {
    render_thread_id_.store(std::this_thread::get_id(), std::memory_order_release);
    for (;;) {
        // 1) Drain any synchronous control barriers (initialize / resize / shutdown / flush)
        for (;;) {
            std::function<void()> ctrl;
            {
                std::lock_guard<std::mutex> lock(wake_mutex_);
                if (control_queue_.empty()) break;
                ctrl = std::move(control_queue_.front());
                control_queue_.pop();
            }
            if (ctrl) ctrl();
        }

        // 2) Drain queued FrameSnapshotPackets from lock-free SPSC channel
        while (auto pkt = snapshot_queue_.try_pop()) {
            if (coalesce_stale_) {
                // Keep only the freshest snapshot when multiple queued up (minimizes input->photon latency)
                while (auto newer = snapshot_queue_.try_pop()) {
                    frames_dropped_.fetch_add(1, std::memory_order_release);
                    pkt = std::move(newer);
                }
            }
            if (consumer_) {
                consumer_(*pkt);
            }
            frames_consumed_.fetch_add(1, std::memory_order_release);

            // Yield to urgent control barriers between frames
            bool has_ctrl = false;
            {
                std::lock_guard<std::mutex> lock(wake_mutex_);
                has_ctrl = !control_queue_.empty();
            }
            if (has_ctrl) break;
        }

        if (!running_.load(std::memory_order_acquire)) {
            break;
        }
        std::unique_lock<std::mutex> lock(wake_mutex_);
        wake_cv_.wait(lock, [this]() {
            return !running_.load(std::memory_order_acquire) ||
                   !snapshot_queue_.empty() ||
                   !control_queue_.empty();
        });
    }
}

Runtime::Runtime(size_t worker_threads, RenderInstance::FrameConsumer render_consumer)
    : ui_thread_id_(std::this_thread::get_id()),
      workers_(worker_threads),
      render_(std::move(render_consumer)) {}

Runtime::~Runtime() {
    workers_.shutdown();
    render_.shutdown();
}

void Runtime::post_to_ui(std::function<void()> fn) {
    ui_completions_->push(std::move(fn));
}

size_t Runtime::pump_ui_events() {
    return ui_completions_->drain([](std::function<void()> fn) {
        if (fn) fn();
    });
}

bool Runtime::submit_frame(FrameSnapshotPacket packet) {
    return render_.submit_snapshot(std::move(packet));
}

} // namespace pixelzero
