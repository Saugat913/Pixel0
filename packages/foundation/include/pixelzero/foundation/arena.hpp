#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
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
    FrameArena(FrameArena&&) noexcept = default;
    FrameArena& operator=(FrameArena&&) noexcept = default;

    [[nodiscard]] void* allocate(size_t bytes, size_t alignment = alignof(std::max_align_t)) {
        if (bytes == 0) bytes = 1;
        if (alignment < alignof(void*)) alignment = alignof(void*);

        Slab& cur = slabs_[current_slab_];
        uintptr_t base = reinterpret_cast<uintptr_t>(cur.data.get());
        uintptr_t ptr = (base + cur.offset + alignment - 1) & ~(alignment - 1);
        size_t new_offset = static_cast<size_t>(ptr - base) + bytes;

        if (new_offset <= cur.capacity) {
            cur.offset = new_offset;
            total_allocated_ += bytes;
            return reinterpret_cast<void*>(ptr);
        }

        // Advance to next pre-allocated slab or allocate a new one
        if (current_slab_ + 1 < slabs_.size() && slabs_[current_slab_ + 1].capacity >= bytes + alignment) {
            ++current_slab_;
            slabs_[current_slab_].offset = 0;
        } else {
            size_t cap = std::max(slab_size_, bytes + alignment);
            slabs_.push_back(make_slab(cap));
            current_slab_ = slabs_.size() - 1;
        }

        Slab& next = slabs_[current_slab_];
        uintptr_t nbase = reinterpret_cast<uintptr_t>(next.data.get());
        uintptr_t nptr = (nbase + alignment - 1) & ~(alignment - 1);
        next.offset = static_cast<size_t>(nptr - nbase) + bytes;
        total_allocated_ += bytes;
        return reinterpret_cast<void*>(nptr);
    }

    template <typename T, typename... Args>
    [[nodiscard]] T* create(Args&&... args) {
        void* mem = allocate(sizeof(T), alignof(T));
        T* obj = ::new (mem) T(std::forward<Args>(args)...);
        if constexpr (!std::is_trivially_destructible_v<T>) {
            destructors_.push_back({obj, [](void* p) { static_cast<T*>(p)->~T(); }});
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
