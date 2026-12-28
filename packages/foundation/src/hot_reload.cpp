#include "pixelzero/foundation/hot_reload.hpp"

namespace pixelzero {

#if defined(PIXELZERO_DEV_HOT_RELOAD) && PIXELZERO_DEV_HOT_RELOAD

Status DevFragmentHotReloader::register_fragment(std::string_view screen_id, FragmentRenderFn fn) {
    if (!fn) return Status::InvalidArgument("Fragment function pointer cannot be null");
    fragments_[std::string(screen_id)] = Entry{fn, 1};
    return Status::Ok();
}

Status DevFragmentHotReloader::swap_fragment_at_frame_boundary(std::string_view screen_id, FragmentRenderFn new_fn) {
    if (!new_fn) return Status::InvalidArgument("New fragment function pointer cannot be null");
    auto& e = fragments_[std::string(screen_id)];
    e.fn = new_fn;
    ++e.generation;
    return Status::Ok();
}

Status DevFragmentHotReloader::invoke_fragment(std::string_view screen_id, StateSlotTable& state) const {
    auto it = fragments_.find(std::string(screen_id));
    if (it == fragments_.end() || !it->second.fn) {
        return Status::NotFound("Fragment not registered");
    }
    it->second.fn(state);
    return Status::Ok();
}

uint32_t DevFragmentHotReloader::reload_generation(std::string_view screen_id) const {
    auto it = fragments_.find(std::string(screen_id));
    return (it == fragments_.end()) ? 0 : it->second.generation;
}

#endif // PIXELZERO_DEV_HOT_RELOAD

} // namespace pixelzero
