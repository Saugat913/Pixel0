#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <stdexcept>
#include <new>
#include <type_traits>
#include <utility>
#include <vector>

namespace pixelzero {

// Per-frame bump allocator for immutable Widget descriptions & transient frame data.
// Zero heap allocations per frame once warmed up; reset() rewinds all slabs in O(slabs).
class FrameArena {
public:
    explicit FrameArena(size_t initial_slab_bytes = 64 * 1024)
        : slab_size_(std::max<size_t>(initial_slab_bytes, 4096)) {
        slabs_.push_back(make_slab(slab_size_));
    }

    ~FrameArena() {
        run_destructors();
    }

    FrameArena(const FrameArena&) = delete;
    FrameArena& operator=(const FrameArena&) = delete;
    FrameArena(FrameArena&& other) noexcept : slab_size_(other.slab_size_) {
        *this = std::move(other);
    }

    FrameArena& operator=(FrameArena&& other) noexcept {
        if (this != &other) {
            // Destroy live objects before releasing their backing storage.
            reset();
            slab_size_ = other.slab_size_;
            slabs_.swap(other.slabs_);
            destructors_.swap(other.destructors_);
            current_slab_ = std::exchange(other.current_slab_, 0);
            total_allocated_ = std::exchange(other.total_allocated_, 0);
        }
        return *this;
    }

    [[nodiscard]] void* allocate(size_t bytes, size_t alignment = alignof(std::max_align_t)) {
        if (bytes == 0) bytes = 1;
        if (alignment == 0 || (alignment & (alignment - 1)) != 0)
            throw std::invalid_argument("FrameArena alignment must be a power of two");
        alignment = std::max(alignment, alignof(void*));
        const auto limit = std::numeric_limits<size_t>::max();
        if (bytes > limit - (alignment - 1) || bytes > limit - total_allocated_)
            throw std::bad_alloc();

        // Keep used slabs in a prefix. Reuse a later large slab even when
        // a smaller one comes first, without moving any live allocations.
        for (size_t i = current_slab_; i < slabs_.size(); ++i) {
            auto& slab = slabs_[i];
            void* ptr = slab.data.get() + slab.offset;
            size_t available = slab.capacity - slab.offset;
            if (!std::align(alignment, bytes, ptr, available)) continue;
            slab.offset = slab.capacity - available + bytes;
            if (i != current_slab_) {
                ++current_slab_;
                if (i != current_slab_) std::swap(slabs_[i], slabs_[current_slab_]);
            }
            total_allocated_ += bytes;
            return ptr;
        }

        slabs_.push_back(make_slab(std::max(slab_size_, bytes + (alignment - 1))));
        current_slab_ = slabs_.size() - 1;
        auto& slab = slabs_.back();
        void* ptr = slab.data.get();
        size_t available = slab.capacity;
        std::align(alignment, bytes, ptr, available);
        slab.offset = slab.capacity - available + bytes;
        total_allocated_ += bytes;
        return ptr;
    }

    template <typename T, typename... Args>
    [[nodiscard]] T* create(Args&&... args) {
        void* mem = allocate(sizeof(T), alignof(T));
        T* obj = ::new (mem) T(std::forward<Args>(args)...);
        if constexpr (!std::is_trivially_destructible_v<T>) {
            // If growing the registry throws, the constructed object still owns resources.
            auto destroy = [](T* p) { std::destroy_at(p); };
            std::unique_ptr<T, decltype(destroy)> guard(obj, destroy);
            destructors_.push_back({obj, [](void* p) { std::destroy_at(static_cast<T*>(p)); }});
            guard.release();
        }
        return obj;
    }

    void reset() noexcept {
        run_destructors();
        for (auto& s : slabs_) {
            s.offset = 0;
        }
        current_slab_ = 0;
        total_allocated_ = 0;
    }

    [[nodiscard]] size_t bytes_used() const noexcept { return total_allocated_; }
    [[nodiscard]] size_t slab_count() const noexcept { return slabs_.size(); }

private:
    struct Slab {
        std::unique_ptr<std::byte[]> data;
        size_t capacity = 0;
        size_t offset = 0;
    };

    struct DestructorEntry {
        void* ptr;
        void (*fn)(void*);
    };

    static Slab make_slab(size_t cap) {
        return Slab{std::make_unique<std::byte[]>(cap), cap, 0};
    }

    void run_destructors() noexcept {
        for (auto it = destructors_.rbegin(); it != destructors_.rend(); ++it) {
            it->fn(it->ptr);
        }
        destructors_.clear();
    }

    size_t slab_size_;
    std::vector<Slab> slabs_;
    std::vector<DestructorEntry> destructors_;
    size_t current_slab_ = 0;
    size_t total_allocated_ = 0;
};

} // namespace pixelzero
