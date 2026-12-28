#pragma once

#include "pixelzero/foundation/status.hpp"

#include <any>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace pixelzero {

// Engine-owned versioned state slot table preserved across UI updates and dev fragment reloads
class StateSlotTable {
public:
    template <typename T>
    T& get_or_init(std::string_view slot_key, T initial_value) {
        std::string k(slot_key);
        auto it = slots_.find(k);
        if (it == slots_.end() || it->second.value.type() != typeid(T)) {
            slots_[k] = Slot{1, std::any(std::move(initial_value))};
        }
        return std::any_cast<T&>(slots_[k].value);
    }

    [[nodiscard]] bool contains(std::string_view slot_key) const {
        return slots_.find(std::string(slot_key)) != slots_.end();
    }

    void clear() { slots_.clear(); }

private:
    struct Slot {
        uint32_t schema_version = 1;
        std::any value;
    };
    std::unordered_map<std::string, Slot> slots_;
};

#if defined(PIXELZERO_DEV_HOT_RELOAD) && PIXELZERO_DEV_HOT_RELOAD

// Dev-Only Fragment Hot Reload Manager (STRICTLY COMPILED OUT IN RELEASE BUILDS)
class DevFragmentHotReloader {
public:
    using FragmentRenderFn = void (*)(StateSlotTable&);

    Status register_fragment(std::string_view screen_id, FragmentRenderFn fn);
    Status swap_fragment_at_frame_boundary(std::string_view screen_id, FragmentRenderFn new_fn);
    Status invoke_fragment(std::string_view screen_id, StateSlotTable& state) const;
    [[nodiscard]] uint32_t reload_generation(std::string_view screen_id) const;

private:
    struct Entry {
        FragmentRenderFn fn = nullptr;
        uint32_t generation = 0;
    };
    std::unordered_map<std::string, Entry> fragments_;
};

#endif // PIXELZERO_DEV_HOT_RELOAD

} // namespace pixelzero
