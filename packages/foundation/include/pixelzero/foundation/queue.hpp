#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <optional>
#include <utility>

namespace pixelzero {

// Lock-free Single-Producer Single-Consumer ring buffer (UI -> Render FrameSnapshot channel).
// Capacity must be a power of 2.
template <typename T, size_t Capacity>
class SpscQueue {
    static_assert((Capacity & (Capacity - 1)) == 0 && Capacity >= 2,
                  "SpscQueue Capacity must be a power of 2 >= 2");

public:
    bool try_push(T item) {
        const size_t head = head_.load(std::memory_order_relaxed);
        const size_t next = (head + 1) & kMask;
        if (next == tail_.load(std::memory_order_acquire)) {
            return false;
        }
        buffer_[head] = std::move(item);
        head_.store(next, std::memory_order_release);
        return true;
    }

    std::optional<T> try_pop() {
        const size_t tail = tail_.load(std::memory_order_relaxed);
        if (tail == head_.load(std::memory_order_acquire)) {
            return std::nullopt;
        }
        T item = std::move(buffer_[tail]);
        tail_.store((tail + 1) & kMask, std::memory_order_release);
        return item;
    }

    [[nodiscard]] bool empty() const noexcept {
        return tail_.load(std::memory_order_acquire) == head_.load(std::memory_order_acquire);
    }

    [[nodiscard]] size_t size() const noexcept {
        const size_t h = head_.load(std::memory_order_acquire);
        const size_t t = tail_.load(std::memory_order_acquire);
        return (h - t) & kMask;
    }

private:
    static constexpr size_t kMask = Capacity - 1;
    std::array<T, Capacity> buffer_{};
    alignas(64) std::atomic<size_t> head_{0};
    alignas(64) std::atomic<size_t> tail_{0};
};

// Lock-free Multi-Producer Single-Consumer queue (Workers -> UI completion channel).
template <typename T>
class MpscQueue {
public:
    MpscQueue() {
        Node* stub = new Node{};
        head_.store(stub, std::memory_order_relaxed);
        tail_ = stub;
    }

    ~MpscQueue() {
        while (try_pop().has_value()) {}
        delete tail_;
    }

    MpscQueue(const MpscQueue&) = delete;
    MpscQueue& operator=(const MpscQueue&) = delete;

    void push(T value) {
        Node* node = new Node{std::move(value), nullptr};
        Node* prev = head_.exchange(node, std::memory_order_acq_rel);
        prev->next.store(node, std::memory_order_release);
    }

    std::optional<T> try_pop() {
        Node* tail = tail_;
        Node* next = tail->next.load(std::memory_order_acquire);
        if (!next) {
            return std::nullopt;
        }
        T val = std::move(*next->value);
        next->value.reset();
        tail_ = next;
        delete tail;
        return val;
    }

    template <typename Fn>
    size_t drain(Fn&& fn) {
        size_t count = 0;
        while (auto item = try_pop()) {
            fn(std::move(*item));
            ++count;
        }
        return count;
    }

private:
    struct Node {
        std::optional<T> value{};
        std::atomic<Node*> next{nullptr};
    };

    alignas(64) std::atomic<Node*> head_{nullptr};
    alignas(64) Node* tail_{nullptr};
};

} // namespace pixelzero
