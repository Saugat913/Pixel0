#include "pixelzero/foundation/app.hpp"

#include <iostream>

namespace pixelzero {

namespace {
AppEntryFn g_app_entry = nullptr;
}

void register_app_entry(AppEntryFn fn) {
    g_app_entry = fn;
}

AppEntryFn registered_app_entry() {
    return g_app_entry;
}

int run_headless_app() {
    if (!g_app_entry) {
        std::cerr << "[PixelZero] No app entry registered via PIXELZERO_APP(...).\n";
        return 1;
    }
    App app;
    g_app_entry(app);
    UiPipeline ui(app.app_theme());
    if (app.root_builder()) {
        ui.mount_or_update(app.root_builder()());
        auto snap = ui.build_frame(390, 844);
        std::cout << "[PixelZero] App '" << app.app_name()
                  << "' booted (draw_commands=" << snap.commands.size()
                  << ", glass_regions=" << snap.glass_regions.size()
#if defined(PIXELZERO_DEV_HOT_RELOAD) && PIXELZERO_DEV_HOT_RELOAD
                  << ", mode=DEBUG_HOT_RELOAD)\n";
#else
                  << ", mode=RELEASE_SEALED)\n";
#endif
    }
    return 0;
}

} // namespace pixelzero
