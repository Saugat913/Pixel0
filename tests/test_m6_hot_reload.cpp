#include "pixelzero/foundation/hot_reload.hpp"

#include <cassert>
#include <iostream>

using namespace pixelzero;

#if defined(PIXELZERO_DEV_HOT_RELOAD) && PIXELZERO_DEV_HOT_RELOAD
static void fragment_v1(StateSlotTable& slots) {
    int& counter = slots.get_or_init<int>("home.counter", 0);
    counter += 1;
}

static void fragment_v2(StateSlotTable& slots) {
    int& counter = slots.get_or_init<int>("home.counter", 0);
    counter += 10;
}
#endif

int main() {
    StateSlotTable state;
#if defined(PIXELZERO_DEV_HOT_RELOAD) && PIXELZERO_DEV_HOT_RELOAD
    DevFragmentHotReloader reloader;
    assert(reloader.register_fragment("HomeScreen", &fragment_v1).ok());
    assert(reloader.invoke_fragment("HomeScreen", state).ok());
    assert(state.get_or_init<int>("home.counter", 0) == 1);

    // Swap fragment at frame boundary: state MUST be preserved!
    assert(reloader.swap_fragment_at_frame_boundary("HomeScreen", &fragment_v2).ok());
    assert(reloader.reload_generation("HomeScreen") == 2);
    assert(reloader.invoke_fragment("HomeScreen", state).ok());
    assert(state.get_or_init<int>("home.counter", 0) == 11);
    std::cout << "[PASS] M6 Dev Fragment Hot Reload state preservation verified!\n";
#else
    state.get_or_init<int>("release.slot", 99);
    assert(state.get_or_init<int>("release.slot", 0) == 99);
    std::cout << "[PASS] M6 Release mode verified (hot reload strictly stripped)!\n";
#endif
    return 0;
}
