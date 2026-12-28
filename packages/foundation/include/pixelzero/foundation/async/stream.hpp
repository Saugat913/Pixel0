#pragma once

// PixelZero Async & Reactive Architecture (Flutter-style Stream<T>, Compute worker pool, ChangeNotifier & Provider<T>)

#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <thread>
#include <vector>

namespace pixelzero {

// Broadcast reactive StreamController<T> (like Dart StreamController.broadcast)
template <typename T>
class StreamController {
public:
    using Listener = std::function<void(const T&)>;

    void add(T value) {
        std::vector<Listener> snapshot;
        {
            std::lock_guard<std::mutex> lk(mu_);
            last_ = value;
            snapshot = listeners_;
        }
        for (const auto& cb : snapshot) {
            if (cb) cb(value);
        }
    }

    size_t listen(Listener cb) {
        std::lock_guard<std::mutex> lk(mu_);
        listeners_.push_back(std::move(cb));
        return listeners_.size() - 1;
    }

    [[nodiscard]] std::optional<T> last_value() const {
        std::lock_guard<std::mutex> lk(mu_);
        return last_;
    }

private:
    mutable std::mutex mu_;
    std::optional<T> last_{};
    std::vector<Listener> listeners_;
};

// Native Worker Thread Pool (Flutter `compute(...)` equivalent — offloads HTTP/JSON/image decoding off UI thread)
class Compute {
public:
    static Compute& pool() {
        static Compute instance{};
        return instance;
    }

    // Offload a background job; invokes optional `on_done` when finished
    static void run(std::function<void()> task) {
        pool().enqueue(std::move(task));
    }

    template <typename T>
    static void run_async(std::function<T()> work, std::function<void(T)> on_result) {
        pool().enqueue([w = std::move(work), cb = std::move(on_result)]() {
            T res = w();
            if (cb) cb(std::move(res));
        });
    }

    ~Compute() {
        {
            std::lock_guard<std::mutex> lk(mu_);
            stopping_ = true;
        }
        cv_.notify_all();
        for (auto& t : workers_) {
            if (t.joinable()) t.join();
        }
    }

private:
    Compute() {
        unsigned n = std::max(2u, std::min(4u, std::thread::hardware_concurrency()));
        workers_.reserve(n);
        for (unsigned i = 0; i < n; ++i) {
            workers_.emplace_back([this]() { worker_loop(); });
        }
    }

    void enqueue(std::function<void()> job) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            queue_.push(std::move(job));
        }
        cv_.notify_one();
    }

    void worker_loop() {
        while (true) {
            std::function<void()> job;
            {
                std::unique_lock<std::mutex> lk(mu_);
                cv_.wait(lk, [this]() { return stopping_ || !queue_.empty(); });
                if (stopping_ && queue_.empty()) return;
                job = std::move(queue_.front());
                queue_.pop();
            }
            if (job) job();
        }
    }

    std::mutex mu_;
    std::condition_variable cv_;
    std::queue<std::function<void()>> queue_;
    std::vector<std::thread> workers_;
    bool stopping_ = false;
};

// Flutter-style ChangeNotifier & Provider<T> for cross-screen reactive state (e.g., AudioPlayerProvider)
class ChangeNotifier {
public:
    virtual ~ChangeNotifier() = default;

    void add_listener(std::function<void()> cb) {
        std::lock_guard<std::mutex> lk(mu_);
        listeners_.push_back(std::move(cb));
    }

    void notify_listeners() {
        std::vector<std::function<void()>> snap;
        {
            std::lock_guard<std::mutex> lk(mu_);
            snap = listeners_;
        }
        for (const auto& cb : snap) {
            if (cb) cb();
        }
    }

private:
    std::mutex mu_;
    std::vector<std::function<void()>> listeners_;
};

template <typename T>
class Provider {
public:
    static std::shared_ptr<T>& instance_ptr() {
        static std::shared_ptr<T> ptr = std::make_shared<T>();
        return ptr;
    }

    static T& of() {
        return *instance_ptr();
    }

    static void provide(std::shared_ptr<T> value) {
        instance_ptr() = std::move(value);
    }
};

} // namespace pixelzero
