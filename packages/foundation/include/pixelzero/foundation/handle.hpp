#pragma once

#include "pixelzero/foundation/status.hpp"

#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace pixelzero {

template <typename Tag>
struct Handle {
    uint32_t index = 0;
    uint32_t generation = 0;

    [[nodiscard]] constexpr bool is_valid() const noexcept {
        return generation != 0;
    }

    [[nodiscard]] explicit constexpr operator bool() const noexcept {
        return is_valid();
    }

    [[nodiscard]] constexpr uint64_t raw() const noexcept {
        return (static_cast<uint64_t>(generation) << 32) | static_cast<uint64_t>(index);
    }

    [[nodiscard]] static constexpr Handle from_raw(uint64_t v) noexcept {
        return Handle{
            static_cast<uint32_t>(v & 0xFFFFFFFFu),
            static_cast<uint32_t>(v >> 32)
        };
    }

    constexpr bool operator==(const Handle& other) const noexcept = default;
    constexpr auto operator<=>(const Handle& other) const noexcept = default;
};

struct AppTag {};
struct WidgetTag {};
struct ElementTag {};
struct TextureTag {};
struct FontTag {};
struct ScreenTag {};
struct BufferTag {};
struct PipelineTag {};

using AppHandle      = Handle<AppTag>;
using WidgetId       = Handle<WidgetTag>;
using ElementId      = Handle<ElementTag>;
using TextureHandle  = Handle<TextureTag>;
using FontHandle     = Handle<FontTag>;
using ScreenHandle   = Handle<ScreenTag>;
using BufferHandle   = Handle<BufferTag>;
using PipelineHandle = Handle<PipelineTag>;

// O(1) generational slot map with safe stale-handle detection.
template <typename T, typename Tag>
class SlotMap {
public:
    using HandleType = Handle<Tag>;

    template <typename... Args>
    HandleType emplace(Args&&... args) {
        if (!free_list_.empty()) {
            uint32_t idx = free_list_.back();
            free_list_.pop_back();
            Slot& slot = slots_[idx];
            slot.value.emplace(std::forward<Args>(args)...);
            slot.occupied = true;
            ++size_;
            return HandleType{idx, slot.generation};
        }
        uint32_t idx = static_cast<uint32_t>(slots_.size());
        Slot slot;
        slot.generation = 1;
        slot.occupied = true;
        slot.value.emplace(std::forward<Args>(args)...);
        slots_.push_back(std::move(slot));
        ++size_;
        return HandleType{idx, 1};
    }

    [[nodiscard]] bool contains(HandleType h) const noexcept {
        if (!h.is_valid() || h.index >= slots_.size()) return false;
        const Slot& slot = slots_[h.index];
        return slot.occupied && slot.generation == h.generation;
    }

    [[nodiscard]] Result<T*> get(HandleType h) noexcept {
        if (!contains(h)) return Err<T*>(Status::InvalidHandle());
        return &(*slots_[h.index].value);
    }

    [[nodiscard]] Result<const T*> get(HandleType h) const noexcept {
        if (!contains(h)) return Err<const T*>(Status::InvalidHandle());
        return &(*slots_[h.index].value);
    }

    Status remove(HandleType h) noexcept {
        if (!contains(h)) return Status::InvalidHandle();
        Slot& slot = slots_[h.index];
        slot.value.reset();
        slot.occupied = false;
        // Increment generation (skip 0 so 0 always means invalid handle)
        slot.generation = (slot.generation + 1 == 0) ? 1u : (slot.generation + 1);
        free_list_.push_back(h.index);
        --size_;
        return Status::Ok();
    }

    [[nodiscard]] size_t size() const noexcept { return size_; }
    [[nodiscard]] bool empty() const noexcept { return size_ == 0; }

    void clear() noexcept {
        for (uint32_t i = 0; i < static_cast<uint32_t>(slots_.size()); ++i) {
            if (slots_[i].occupied) {
                slots_[i].value.reset();
                slots_[i].occupied = false;
                slots_[i].generation = (slots_[i].generation + 1 == 0) ? 1u : (slots_[i].generation + 1);
                free_list_.push_back(i);
            }
        }
        size_ = 0;
    }

private:
    struct Slot {
        uint32_t generation = 1;
        bool occupied = false;
        std::optional<T> value{};
    };

    std::vector<Slot> slots_;
    std::vector<uint32_t> free_list_;
    size_t size_ = 0;
};

} // namespace pixelzero
