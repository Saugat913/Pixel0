#pragma once

#include "pixelzero/foundation/platform/system_chrome.hpp"
#include "pixelzero/foundation/ui/navigator.hpp"
#include "pixelzero/foundation/ui/theme.hpp"
#include "pixelzero/foundation/ui/widgets.hpp"

#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

namespace pixelzero {

// Strictly ONE title bar is active on desktop at any time:
// - CustomDefault: Frameless window with Pixel0's built-in macOS-style traffic-light title bar
//                  (traffic lights on right for Windows/Linux, left for macOS).
// - NativeOS:      Standard OS window frame & title bar.
// - UserCustom:    Frameless window with user-provided custom_title_bar widget (falls back to CustomDefault if null).
enum class TitleBarStyle : uint8_t {
    CustomDefault = 0,
    NativeOS,
    UserCustom
};

struct TrayMenuItem {
    std::string id;
    std::string label;
    bool is_separator = false;
    bool enabled = true;
    std::function<void()> on_click{};
};

// Cross-platform desktop window configuration (ignored harmlessly on Android/iOS).
struct DesktopWindowOptions {
    uint32_t width = 1280;
    uint32_t height = 800;
    uint32_t min_width = 400;
    uint32_t min_height = 560;
    uint32_t max_width = 0;  // 0 = unconstrained
    uint32_t max_height = 0; // 0 = unconstrained
    bool fullscreen = false;
    bool borderless_fullscreen = false;
    bool maximized = false;
    bool resizable = true;
    bool decorated = false; // Automatically synced from title_bar (true only for TitleBarStyle::NativeOS)
    bool dark_titlebar = true;

    // Title bar mode (mutually exclusive; at least one bar is always active)
    TitleBarStyle title_bar = TitleBarStyle::CustomDefault;
    std::string title_bar_title{};     // Optional custom title text (clamped to max 64 chars; defaults to app title)
    std::string title_bar_icon_path{}; // Optional image path (PNG/JPEG/WebP) rendered beside the title
    std::function<Widget()> custom_title_bar{};

    // Close / Minimize & System Tray policies
    bool minimize_on_close = false;
    bool minimize_to_tray_on_close = false;
    bool minimize_to_tray_on_minimize = false;
    bool enable_system_tray = false;
    std::string tray_tooltip{};
    std::vector<TrayMenuItem> tray_menu{};
};

// Flutter/Zero1-style declarative App builder — user code NEVER writes platform boilerplate!
class App {
public:
    using RootBuilderFn = std::function<Widget()>;
    using LiveTickFn    = std::function<bool(float dt_sec)>; // returns true if another live frame is needed

    App& name(std::string app_name) {
        name_ = std::move(app_name);
        return *this;
    }

    App& theme(ExpressiveTheme t) {
        theme_ = std::move(t);
        return *this;
    }

    App& system_chrome(SystemChromeConfig cfg) {
        chrome_ = std::move(cfg);
        SystemChrome::apply_config(chrome_);
        return *this;
    }

    App& window_options(DesktopWindowOptions opts) {
        window_opts_ = opts;
        return *this;
    }

    App& root(RootBuilderFn builder) {
        root_builder_ = std::move(builder);
        return *this;
    }

    App& on_tick(LiveTickFn tick_fn) {
        tick_fn_ = std::move(tick_fn);
        return *this;
    }

    void request_rebuild() {
        if (rebuild_cb_) rebuild_cb_();
    }

    void set_rebuild_callback(std::function<void()> cb) {
        rebuild_cb_ = std::move(cb);
    }

    [[nodiscard]] const std::string& app_name() const noexcept { return name_; }
    [[nodiscard]] const ExpressiveTheme& app_theme() const noexcept { return theme_; }
    [[nodiscard]] const SystemChromeConfig& app_chrome() const noexcept { return chrome_; }
    [[nodiscard]] const DesktopWindowOptions& app_window_options() const noexcept { return window_opts_; }
    [[nodiscard]] const RootBuilderFn& root_builder() const noexcept { return root_builder_; }
    [[nodiscard]] const LiveTickFn& tick_fn() const noexcept { return tick_fn_; }

private:
    std::string name_ = "PixelZeroApp";
    ExpressiveTheme theme_ = ExpressiveTheme::dark();
    SystemChromeConfig chrome_{};
    DesktopWindowOptions window_opts_{};
    RootBuilderFn root_builder_{};
    LiveTickFn tick_fn_{};
    std::function<void()> rebuild_cb_{};
};

using AppEntryFn = void (*)(App&);

void register_app_entry(AppEntryFn fn);
AppEntryFn registered_app_entry();

// Headless runner used when executing without a GUI host
int run_headless_app();

// Cross-platform desktop runner (GLFW + Vulkan on Windows/Linux, GLFW + Metal on macOS;
// gracefully falls back to run_headless_app() when no desktop host is available).
int run_desktop_app(int argc = 0, char** argv = nullptr);

namespace detail {
struct AppAutoRegistrar {
    explicit AppAutoRegistrar(AppEntryFn fn) { register_app_entry(fn); }
};
} // namespace detail

// Flutter-style declarative ExpressiveApp descriptor:
//   runApp(ExpressiveApp{ .title = "Aeri", .routes = ..., .builder = ... });
struct ExpressiveApp {
    std::string title = "PixelZeroApp";
    ExpressiveTheme theme = ExpressiveTheme::dark();
    SystemChromeConfig system_chrome{
        .ui_mode = SystemUiMode::EdgeToEdge,
        .overlay_style = SystemUiOverlayStyle::light()
    };
    DesktopWindowOptions window{};
    std::string initial_route = "/";
    std::unordered_map<std::string, RouteWidgetBuilder> routes{};
    std::function<Widget(Widget)> builder{}; // Optional persistent shell wrapper (e.g. MiniPlayer + BottomNav)
    App::LiveTickFn on_tick{};
};

inline void mount_expressive_app(App& app, ExpressiveApp cfg) {
    app.name(std::move(cfg.title))
       .theme(std::move(cfg.theme))
       .system_chrome(std::move(cfg.system_chrome))
       .window_options(cfg.window);
    if (cfg.on_tick) app.on_tick(std::move(cfg.on_tick));

    Navigator::set_reduced_motion(app.app_theme().reduced_motion());
    Navigator::set_rebuild_callback([&app]() { app.request_rebuild(); });
    if (!cfg.routes.empty()) {
        Navigator::set_routes(std::move(cfg.routes), std::move(cfg.initial_route));
    }
    auto shell_builder = std::move(cfg.builder);
    app.root([shell_builder]() {
        Widget route_view = Navigator::build_active_route();
        Widget shelled = shell_builder ? shell_builder(std::move(route_view)) : std::move(route_view);
        return Navigator::wrap_with_overlays(std::move(shelled));
    });
}

#if defined(__ANDROID__) || (defined(__APPLE__) && defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE)
#define PIXELZERO_APP(configure_fn) \
    static ::pixelzero::detail::AppAutoRegistrar _pixelzero_app_registrar(configure_fn)
#define PIXELZERO_RUN_APP(expressive_app_factory) \
    static ::pixelzero::detail::AppAutoRegistrar _pixelzero_app_registrar( \
        [](::pixelzero::App& _pz_app) { ::pixelzero::mount_expressive_app(_pz_app, (expressive_app_factory)()); })
#else
#define PIXELZERO_APP(configure_fn) \
    static ::pixelzero::detail::AppAutoRegistrar _pixelzero_app_registrar(configure_fn); \
    int main(int argc, char** argv) { return ::pixelzero::run_desktop_app(argc, argv); }
#define PIXELZERO_RUN_APP(expressive_app_factory) \
    static ::pixelzero::detail::AppAutoRegistrar _pixelzero_app_registrar( \
        [](::pixelzero::App& _pz_app) { ::pixelzero::mount_expressive_app(_pz_app, (expressive_app_factory)()); }); \
    int main(int argc, char** argv) { return ::pixelzero::run_desktop_app(argc, argv); }
#endif

} // namespace pixelzero
