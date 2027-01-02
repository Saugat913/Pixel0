#include "pixelzero/foundation/platform/desktop_platform.hpp"
#include "pixelzero/foundation/assets/cache_manager.hpp"
#include "pixelzero/foundation/video/video_player.hpp"
#include "pixelzero/foundation/platform/native_modules.hpp"
#include "pixelzero/foundation/ui/ime.hpp"
#include "pixelzero/foundation/ui/layout.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <thread>
#if defined(_WIN32)
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include <shellapi.h>
#elif defined(__APPLE__) && !(defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE)
#  include <mach-o/dyld.h>
#elif defined(__linux__) && !defined(__ANDROID__)
#  include <unistd.h>
#endif

namespace pixelzero::platform {

namespace {
DesktopPlatformFactoryFn g_platform_factory = nullptr;
DesktopRendererFactoryFn g_renderer_factory = nullptr;

std::mutex g_tray_mu;
SystemTray::Backend g_tray_backend{};
std::vector<TrayMenuItem> g_tray_items{};
std::function<void()> g_tray_activate{};
bool g_tray_visible_fallback = false;
std::optional<bool> g_tray_min_on_close_override{};
} // namespace

// ---------------------------------------------------------------------------
// Cross-Platform Desktop SystemTray Controller
// ---------------------------------------------------------------------------
void SystemTray::set_backend(Backend b) {
    std::lock_guard<std::mutex> lk(g_tray_mu);
    g_tray_backend = std::move(b);
}

Status SystemTray::configure(const std::string& tooltip,
                             std::vector<TrayMenuItem> items,
                             std::function<void()> on_activate) {
    std::function<Status(const std::string&, const std::vector<TrayMenuItem>&, std::function<void()>)> fn;
    {
        std::lock_guard<std::mutex> lk(g_tray_mu);
        g_tray_items = items;
        g_tray_activate = on_activate;
        fn = g_tray_backend.configure;
    }
    if (fn) return fn(tooltip, items, std::move(on_activate));
    return Status::Ok();
}

Status SystemTray::show() {
    std::function<Status()> fn;
    {
        std::lock_guard<std::mutex> lk(g_tray_mu);
        fn = g_tray_backend.show;
        g_tray_visible_fallback = true;
    }
    return fn ? fn() : Status::Ok();
}

void SystemTray::set_minimize_to_tray_on_close(bool enabled) {
    std::lock_guard<std::mutex> lk(g_tray_mu);
    g_tray_min_on_close_override = enabled;
}

std::optional<bool> SystemTray::minimize_to_tray_on_close_override() {
    std::lock_guard<std::mutex> lk(g_tray_mu);
    return g_tray_min_on_close_override;
}

void SystemTray::hide() {
    std::function<void()> fn;
    {
        std::lock_guard<std::mutex> lk(g_tray_mu);
        fn = g_tray_backend.hide;
        g_tray_visible_fallback = false;
    }
    if (fn) fn();
}

bool SystemTray::is_visible() {
    std::function<bool()> fn;
    bool fb = false;
    {
        std::lock_guard<std::mutex> lk(g_tray_mu);
        fn = g_tray_backend.is_visible;
        fb = g_tray_visible_fallback;
    }
    return fn ? fn() : fb;
}

std::vector<TrayMenuItem> SystemTray::items() {
    std::lock_guard<std::mutex> lk(g_tray_mu);
    return g_tray_items;
}

bool SystemTray::trigger_menu_item(const std::string& id) {
    std::function<void()> cb;
    {
        std::lock_guard<std::mutex> lk(g_tray_mu);
        for (const auto& it : g_tray_items) {
            if (it.id == id && it.enabled && !it.is_separator) {
                cb = it.on_click;
                break;
            }
        }
    }
    if (cb) {
        cb();
        return true;
    }
    return false;
}

void SystemTray::trigger_activate() {
    std::function<void()> cb;
    {
        std::lock_guard<std::mutex> lk(g_tray_mu);
        cb = g_tray_activate;
    }
    if (cb) cb();
}

void register_desktop_platform_factory(DesktopPlatformFactoryFn fn) noexcept {
    g_platform_factory = fn;
}

void register_desktop_renderer_factory(DesktopRendererFactoryFn fn) noexcept {
    g_renderer_factory = fn;
}

// ---------------------------------------------------------------------------
// MobileUnsupportedDesktopPlatform (safe no-op / Unsupported on Android & iOS)
// ---------------------------------------------------------------------------
MobileUnsupportedDesktopPlatform::MobileUnsupportedDesktopPlatform(TargetPlatform mobile_platform)
    : platform_(mobile_platform) {}

Status MobileUnsupportedDesktopPlatform::initialize() {
    return Status::Unsupported("Desktop platform is unsupported on mobile targets");
}

void MobileUnsupportedDesktopPlatform::shutdown() {}

PlatformCapabilities MobileUnsupportedDesktopPlatform::capabilities() const noexcept {
    return capabilities_for_platform(platform_);
}

Result<std::unique_ptr<DesktopWindow>> MobileUnsupportedDesktopPlatform::create_window(const WindowConfig&) {
    return Err<std::unique_ptr<DesktopWindow>>(
        Status::Unsupported("Desktop windows are unsupported on mobile targets"));
}

Status MobileUnsupportedDesktopPlatform::create_vulkan_surface(const DesktopWindow&, void*, void*) {
    return Status::Unsupported("Desktop Vulkan surface creation is unsupported on mobile targets");
}

#if defined(__ANDROID__) || (defined(__APPLE__) && defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE)
GLFWRuntime::~GLFWRuntime() = default;
Status GLFWRuntime::initialize() {
    return Status::Unsupported("GLFW is not enabled on mobile targets");
}
void GLFWRuntime::shutdown() { active_ = false; }
uint32_t GLFWRuntime::active_ref_count() noexcept { return 0; }
#endif

// ---------------------------------------------------------------------------
// DesktopApplication Lifecycle Manager
// ---------------------------------------------------------------------------
struct DesktopApplication::UiState {
    std::unique_ptr<UiPipeline> pipeline;
    bool has_mounted = false;
    bool left_mouse_down = false;
    float last_mouse_x = 0.0f;
    float last_mouse_y = 0.0f;
    bool hover_traffic_lights = false;
    std::chrono::steady_clock::time_point last_titlebar_click{};
    std::atomic<int64_t> active_until_ns{0};

    void extend_active(int64_t ms) noexcept {
        int64_t target = std::chrono::duration_cast<std::chrono::nanoseconds>(
            (std::chrono::steady_clock::now() + std::chrono::milliseconds(ms)).time_since_epoch()).count();
        int64_t cur = active_until_ns.load(std::memory_order_relaxed);
        while (cur < target && !active_until_ns.compare_exchange_weak(cur, target, std::memory_order_release)) {}
    }
    [[nodiscard]] bool is_in_grace() const noexcept {
        int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        return now < active_until_ns.load(std::memory_order_acquire);
    }
};

namespace {

SurfaceHandle make_desktop_surface(const DesktopWindow& w) noexcept {
    return SurfaceHandle{
        const_cast<DesktopWindow*>(&w),
        w.framebuffer_width(),
        w.framebuffer_height(),
        std::max(0.5f, w.content_scale_x())
    };
}

} // namespace

DesktopApplication::DesktopApplication(std::unique_ptr<DesktopPlatform> platform,
                                       std::unique_ptr<IRenderer> renderer)
    : platform_(std::move(platform)),
      renderer_(std::move(renderer)),
      ui_state_(std::make_unique<UiState>()) {}

DesktopApplication::~DesktopApplication() {
    shutdown();
}

void DesktopApplication::wire_window_events() {
    if (!window_) return;

    DesktopWindowEvents ev{};
    ev.on_resize = [this](uint32_t lw, uint32_t lh) {
        if (!window_) return;
        float dpr = std::max(0.5f, window_->content_scale_x());
        MediaQuery::update(static_cast<float>(lw), static_cast<float>(lh), dpr,
                           platform_ ? platform_->capabilities().platform : compile_time_platform(),
                           static_cast<float>(window_->framebuffer_width()),
                           static_cast<float>(window_->framebuffer_height()));
        widget_tree_dirty_ = true;
    };

    ev.on_framebuffer_resize = [this](uint32_t fb_w, uint32_t fb_h) {
        last_fb_w_ = fb_w;
        last_fb_h_ = fb_h;
        if (fb_w == 0 || fb_h == 0) {
            render_suspended_ = true;
            return;
        }
        render_suspended_ = window_ ? window_->is_minimized() : false;
        float dpr = window_ ? std::max(0.5f, window_->content_scale_x()) : 1.0f;
        if (window_) {
            MediaQuery::update(static_cast<float>(window_->logical_width()),
                               static_cast<float>(window_->logical_height()),
                               dpr,
                               platform_ ? platform_->capabilities().platform : compile_time_platform(),
                               static_cast<float>(fb_w), static_cast<float>(fb_h));
        }
        if (renderer_) {
            if (!renderer_->is_ready() && window_) {
                (void)renderer_->initialize(make_desktop_surface(*window_));
            } else {
                (void)renderer_->resize(fb_w, fb_h, dpr);
            }
        }
        widget_tree_dirty_ = true;
    };

    ev.on_content_scale = [this](float sx, float) {
        if (!window_) return;
        float dpr = std::max(0.5f, sx);
        MediaQuery::update(static_cast<float>(window_->logical_width()),
                           static_cast<float>(window_->logical_height()),
                           dpr,
                           platform_ ? platform_->capabilities().platform : compile_time_platform(),
                           static_cast<float>(window_->framebuffer_width()),
                           static_cast<float>(window_->framebuffer_height()));
        if (renderer_ && renderer_->is_ready() && window_->framebuffer_width() > 0 && window_->framebuffer_height() > 0) {
            (void)renderer_->resize(window_->framebuffer_width(), window_->framebuffer_height(), dpr);
        }
        widget_tree_dirty_ = true;
    };

    ev.on_state_changed = [this](WindowState st) {
        render_suspended_ = (st == WindowState::Minimized) || (last_fb_w_ == 0 || last_fb_h_ == 0);
        if (!render_suspended_) {
            widget_tree_dirty_ = true;
        }
    };

    ev.on_visibility_changed = [this](bool visible) {
        if (!visible) {
            render_suspended_ = true;
        } else if (window_ && !window_->is_minimized() && last_fb_w_ > 0 && last_fb_h_ > 0) {
            render_suspended_ = false;
            widget_tree_dirty_ = true;
        }
    };

    ev.on_focus = [this](bool) {
        widget_tree_dirty_ = true;
    };

    ev.on_close_requested = [this]() {
        handle_close_action();
    };

    ev.on_pointer_move = [this](const DesktopPointerEvent& pe) {
        ui_state_->last_mouse_x = pe.x;
        ui_state_->last_mouse_y = pe.y;

        // Track hover over custom title bar traffic-light cluster -> reveal min/max/close symbols + hand cursor!
        if (active_title_bar_ == TitleBarStyle::CustomDefault && window_) {
            const float lw = static_cast<float>(window_->logical_width());
            const TargetPlatform plat = platform_ ? platform_->capabilities().platform : compile_time_platform();
            const bool lights_left = traffic_lights_on_left(plat);
            const bool over_lights = (pe.y >= 4.0f && pe.y <= 36.0f) &&
                                     (lights_left ? (pe.x >= 8.0f && pe.x <= 88.0f) : (pe.x >= lw - 88.0f && pe.x <= lw - 8.0f));
            if (over_lights != ui_state_->hover_traffic_lights) {
                ui_state_->hover_traffic_lights = over_lights;
                window_->set_cursor_hand(over_lights);
                widget_tree_dirty_.store(true, std::memory_order_release);
                ui_state_->extend_active(200);
            }
        }

        if (ui_state_->pipeline && ui_state_->left_mouse_down) {
            auto now_ms = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count());
            ui_state_->pipeline->dispatch_pointer(PointerEvent{
                .type = PointerEventType::Move, .x = pe.x, .y = pe.y, .timestamp_ms = now_ms});
            widget_tree_dirty_.store(true, std::memory_order_release);
            ui_state_->extend_active(450);
        }
    };

    ev.on_pointer_button = [this](const DesktopPointerEvent& pe) {
        if (pe.button != 0) return;
        ui_state_->left_mouse_down = pe.pressed;
        ui_state_->last_mouse_x = pe.x;
        ui_state_->last_mouse_y = pe.y;

        // Native OS drag & double-click maximize on custom title bar strip (y < 40dp, outside traffic-light cluster)
        if (pe.pressed && active_title_bar_ != TitleBarStyle::NativeOS && window_ && pe.y >= 0.0f && pe.y <= 40.0f) {
            const float lw = static_cast<float>(window_->logical_width());
            const TargetPlatform plat = platform_ ? platform_->capabilities().platform : compile_time_platform();
            const bool lights_left = traffic_lights_on_left(plat);
            const bool on_lights = (active_title_bar_ == TitleBarStyle::CustomDefault) &&
                                   (lights_left ? (pe.x <= 90.0f) : (pe.x >= lw - 90.0f));
            if (!on_lights) {
                auto now = std::chrono::steady_clock::now();
                auto since_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - ui_state_->last_titlebar_click).count();
                ui_state_->last_titlebar_click = now;
                if (since_ms > 0 && since_ms < 350) {
                    handle_toggle_maximize();
                    return;
                }
                if (window_->start_window_drag().ok()) {
                    ui_state_->left_mouse_down = false;
                    return;
                }
            }
        }

        if (ui_state_->pipeline) {
            auto now_ms = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count());
            ui_state_->pipeline->dispatch_pointer(PointerEvent{
                .type = pe.pressed ? PointerEventType::Down : PointerEventType::Up,
                .x = pe.x, .y = pe.y, .timestamp_ms = now_ms});
            widget_tree_dirty_.store(true, std::memory_order_release);
            ui_state_->extend_active(500);
        }
    };

    ev.on_scroll = [this](const DesktopPointerEvent& pe) {
        if (!ui_state_->pipeline) return;
        ui_state_->pipeline->dispatch_scroll(ui_state_->last_mouse_x, ui_state_->last_mouse_y, pe.scroll_dx, pe.scroll_dy);
        widget_tree_dirty_.store(true, std::memory_order_release);
        ui_state_->extend_active(550);
    };

    ev.on_key = [this](const DesktopKeyEvent& ke) {
        if (ke.action == 0) return; // press (1) or repeat (2)
        const bool shift = (ke.mods & 1) != 0;
        const bool ctrl  = (ke.mods & 2) != 0 || (ke.mods & 8) != 0; // Ctrl or macOS Cmd
        // GLFW key codes: Escape=256, Enter=257, Backspace=259, Delete=261, Right=262, Left=263, Home=268, End=269
        if (ke.key == 256) { // Escape -> unfocus keyboard or system back (respects Transfer Screen intercept!)
            if (SoftKeyboard::is_active()) {
                SoftKeyboard::unfocus();
            } else {
                (void)Navigator::handle_system_back();
            }
            widget_tree_dirty_ = true;
        } else if (SoftKeyboard::is_active()) {
            if (ctrl && ke.key == 65) { // Ctrl+A: Select All
                SoftKeyboard::select_all();
                widget_tree_dirty_ = true;
            } else if (ctrl && ke.key == 67) { // Ctrl+C: Copy selection
                std::string sel = SoftKeyboard::selected_text();
                if (!sel.empty()) (void)native::Clipboard::copy(sel);
            } else if (ctrl && ke.key == 88) { // Ctrl+X: Cut selection
                std::string sel = SoftKeyboard::selected_text();
                if (!sel.empty()) {
                    (void)native::Clipboard::copy(sel);
                    SoftKeyboard::backspace();
                    widget_tree_dirty_ = true;
                }
            } else if (ctrl && ke.key == 86) { // Ctrl+V: Paste
                auto clip = native::Clipboard::paste();
                if (clip.has_value() && !clip->empty()) {
                    SoftKeyboard::commit_text(*clip);
                    widget_tree_dirty_ = true;
                }
            } else if (ke.key == 259) { // Backspace (Ctrl+Backspace = delete word)
                if (ctrl) SoftKeyboard::delete_word_backward();
                else SoftKeyboard::backspace();
                widget_tree_dirty_ = true;
            } else if (ke.key == 261) { // Delete forward
                SoftKeyboard::delete_forward();
                widget_tree_dirty_ = true;
            } else if (ke.key == 257 || ke.key == 335) { // Enter
                SoftKeyboard::commit_text("\n");
                widget_tree_dirty_ = true;
            } else if (ke.key == 263) { // Left
                SoftKeyboard::move_cursor_left(shift);
                widget_tree_dirty_ = true;
            } else if (ke.key == 262) { // Right
                SoftKeyboard::move_cursor_right(shift);
                widget_tree_dirty_ = true;
            } else if (ke.key == 268) { // Home
                SoftKeyboard::move_cursor_home(shift);
                widget_tree_dirty_ = true;
            } else if (ke.key == 269) { // End
                SoftKeyboard::move_cursor_end(shift);
                widget_tree_dirty_ = true;
            }
        }
    };

    ev.on_char = [this](uint32_t cp) {
        if (!SoftKeyboard::is_active() || cp < 32) return;
        std::string utf8;
        if (cp < 0x80) {
            utf8.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            utf8.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            utf8.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            utf8.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            utf8.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            utf8.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            utf8.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            utf8.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            utf8.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            utf8.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
        SoftKeyboard::commit_text(utf8);
        widget_tree_dirty_ = true;
    };

    window_->set_events(std::move(ev));
}

TitleBarStyle DesktopApplication::resolve_title_bar_style(const DesktopWindowOptions& opts) noexcept {
    if (opts.title_bar == TitleBarStyle::NativeOS) return TitleBarStyle::NativeOS;
    if (opts.title_bar == TitleBarStyle::UserCustom && opts.custom_title_bar) {
        return TitleBarStyle::UserCustom;
    }
    // Enforce invariant: at least ONE title bar is always present!
    return TitleBarStyle::CustomDefault;
}

bool DesktopApplication::traffic_lights_on_left(TargetPlatform platform) noexcept {
    return platform == TargetPlatform::MacOS;
}

void DesktopApplication::handle_close_action() {
    if (!window_) {
        running_ = false;
        return;
    }
    const auto opts = app_ ? app_->app_window_options() : DesktopWindowOptions{};
    const bool min_to_tray = SystemTray::minimize_to_tray_on_close_override().value_or(opts.minimize_to_tray_on_close);
    if (min_to_tray) {
        window_->cancel_close();
        (void)window_->hide();
        (void)SystemTray::show();
        render_suspended_ = true;
        return;
    }
    if (opts.minimize_on_close) {
        window_->cancel_close();
        (void)window_->minimize();
        render_suspended_ = true;
        return;
    }
    if (!running_) return;
    running_ = false;
    if (!window_->should_close()) {
        window_->request_close();
    }
}

void DesktopApplication::handle_minimize_action() {
    if (!window_) return;
    const auto opts = app_ ? app_->app_window_options() : DesktopWindowOptions{};
    if (opts.minimize_to_tray_on_minimize) {
        (void)window_->hide();
        (void)SystemTray::show();
        render_suspended_ = true;
        return;
    }
    (void)window_->minimize();
}

void DesktopApplication::handle_toggle_maximize() {
    if (!window_) return;
    const auto opts = app_ ? app_->app_window_options() : DesktopWindowOptions{};
    if (!opts.resizable) return;
    if (window_->is_maximized() || window_->is_fullscreen()) {
        (void)window_->restore();
    } else {
        (void)window_->maximize();
    }
    widget_tree_dirty_.store(true, std::memory_order_release);
    if (ui_state_) ui_state_->extend_active(400);
}

void DesktopApplication::restore_from_tray() {
    if (!window_) return;
    (void)window_->show();
    if (window_->is_minimized()) (void)window_->restore();
    (void)window_->focus();
    render_suspended_ = false;
    widget_tree_dirty_.store(true, std::memory_order_release);
    if (ui_state_) ui_state_->extend_active(500);
    if (platform_) platform_->post_empty_event();
}

void DesktopApplication::force_quit() {
    running_ = false;
    SystemTray::hide();
    if (window_) window_->request_close();
    if (platform_) platform_->post_empty_event();
}

Widget DesktopApplication::wrap_with_title_bar(Widget content) {
    if (active_title_bar_ == TitleBarStyle::NativeOS ||
        (window_ && window_->mode() != WindowMode::Windowed)) {
        return content;
    }

    Widget bar{};
    if (active_title_bar_ == TitleBarStyle::UserCustom && app_ && app_->app_window_options().custom_title_bar) {
        bar = app_->app_window_options().custom_title_bar();
    } else {
        // Built-in Pixel0 macOS-style traffic-light custom title bar (40dp)
        // Left on macOS (Close, Minimize, Maximize); Right on Windows & Linux (Minimize, Maximize, Close)
        const TargetPlatform plat = platform_ ? platform_->capabilities().platform : compile_time_platform();
        const bool lights_left = traffic_lights_on_left(plat);
        const auto wopt = app_ ? app_->app_window_options() : DesktopWindowOptions{};
        const bool can_max = wopt.resizable;
        const bool show_symbols = ui_state_ && ui_state_->hover_traffic_lights;

        std::string title_txt = !wopt.title_bar_title.empty()
            ? wopt.title_bar_title
            : ((window_ && !window_->title().empty()) ? window_->title() : (app_ ? app_->app_name() : "Pixel0"));
        if (title_txt.size() > 64) title_txt.resize(64);

        auto make_dot = [show_symbols](const char* key, Color col, IconData sym, std::function<void()> on_tap) -> Widget {
            std::vector<Widget> kids;
            if (show_symbols) {
                kids.push_back(Center(Icon(sym, {
                    .size = 9.5f,
                    .stroke_width = 2.3f,
                    .color = Color{0, 0, 0, 200}
                })));
            }
            Widget dot = GestureDetector(
                GestureCallbacks{.on_tap = std::move(on_tap)},
                Container({
                    .key = key,
                    .width = 15.0f,
                    .height = 15.0f,
                    .corner_radius = 7.5f,
                    .border_width = 0.5f,
                    .color = col,
                    .border_color = Color{0, 0, 0, 60},
                    .children = std::move(kids)
                })
            );
            dot.jelly_press = true;
            return dot;
        };

        Widget close_dot = make_dot("pz_tb_close", Color::from_rgb(0xFF5F57), Icons.close, [this]() { handle_close_action(); });
        Widget min_dot   = make_dot("pz_tb_min",   Color::from_rgb(0xFEBC2E), Icons.minus, [this]() { handle_minimize_action(); });
        Widget max_dot   = make_dot("pz_tb_max",   can_max ? Color::from_rgb(0x28C840) : Color::from_rgb(0x4A4A4F), Icons.plus,
                                    [this]() { handle_toggle_maximize(); });

        std::vector<Widget> dot_kids;
        if (lights_left) {
            dot_kids.push_back(std::move(close_dot));
            dot_kids.push_back(std::move(min_dot));
            dot_kids.push_back(std::move(max_dot));
        } else {
            dot_kids.push_back(std::move(min_dot));
            dot_kids.push_back(std::move(max_dot));
            dot_kids.push_back(std::move(close_dot));
        }

        Widget dots = Row({
            .gap = 9.0f,
            .cross_axis = CrossAxisAlignment::Center,
            .children = std::move(dot_kids)
        });

        std::vector<Widget> brand_kids;
        if (!wopt.title_bar_icon_path.empty()) {
            brand_kids.push_back(Widget{
                .kind = WidgetKind::Container,
                .width = 20.0f,
                .height = 20.0f,
                .corner_radius = 5.0f,
                .background_color = Color{0, 0, 0, 0},
                .image_path = wopt.title_bar_icon_path
            });
        }
        brand_kids.push_back(Text(title_txt, {
            .font_size = 13.5f,
            .weight = FontWeight::SemiBold,
            .color = Color::from_rgb(0xFFFFFF),
            .overflow = TextOverflow::Clip,
            .max_lines = 1
        }));
        Widget brand = Row({
            .gap = 8.0f,
            .cross_axis = CrossAxisAlignment::Center,
            .children = std::move(brand_kids)
        });

        std::vector<Widget> row_kids;
        if (lights_left) {
            row_kids.push_back(std::move(dots));
            row_kids.push_back(Spacer());
            row_kids.push_back(std::move(brand));
            row_kids.push_back(Spacer());
            row_kids.push_back(SizedBox({.width = 64.0f}));
        } else {
            row_kids.push_back(std::move(brand));
            row_kids.push_back(Spacer());
            row_kids.push_back(std::move(dots));
        }

        bar = Container({
            .key = "pz_custom_titlebar",
            .height = 40.0f,
            .padding = EdgeInsets::symmetric(14.0f, 0.0f),
            .border_width = 0.6f,
            .color = Color::from_rgb(0x0B0B0D),
            .border_color = Color{255, 255, 255, 16},
            .children = {
                Row({
                    .cross_axis = CrossAxisAlignment::Center,
                    .children = std::move(row_kids)
                })
            }
        });
    }

    return Column({
        .key = "pz_window_chrome_root",
        .cross_axis = CrossAxisAlignment::Stretch,
        .children = {
            std::move(bar),
            Expanded({
                .flex = 1.0f,
                .children = {std::move(content)}
            })
        }
    });
}

Status DesktopApplication::initialize(App& app, const WindowConfig& window_cfg) {
    if (initialized_) return Status::Ok();
    if (!platform_) {
        return Status::InvalidArgument("DesktopPlatform is null");
    }

    auto init_st = platform_->initialize();
    if (!init_st.ok()) return init_st;

    const auto& wopt = app.app_window_options();
    active_title_bar_ = resolve_title_bar_style(wopt);

    WindowConfig cfg = window_cfg;
    if (cfg.title.empty() && !app.app_name().empty()) {
        cfg.title = app.app_name();
    }
    // Enforce strictly ONE bar: OS native decorations ON only for TitleBarStyle::NativeOS!
    cfg.decorated = (active_title_bar_ == TitleBarStyle::NativeOS);

    auto win_res = platform_->create_window(cfg);
    if (!win_res.has_value()) {
        platform_->shutdown();
        return win_res.error();
    }
    window_ = std::move(win_res.value());
    app_ = &app;

    // Configure native System Tray if enabled or requested by tray policies
    if (wopt.enable_system_tray || wopt.minimize_to_tray_on_close || wopt.minimize_to_tray_on_minimize || !wopt.tray_menu.empty()) {
        std::string tip = wopt.tray_tooltip.empty() ? cfg.title : wopt.tray_tooltip;
        std::vector<TrayMenuItem> menu = wopt.tray_menu;
        if (menu.empty()) {
            menu.push_back(TrayMenuItem{.id = "pz_show", .label = "Show " + cfg.title, .on_click = [this]() { restore_from_tray(); }});
            menu.push_back(TrayMenuItem{.id = "pz_sep", .is_separator = true});
            menu.push_back(TrayMenuItem{.id = "pz_quit", .label = "Quit", .on_click = [this]() { force_quit(); }});
        }
        (void)SystemTray::configure(tip, std::move(menu), [this]() { restore_from_tray(); });
        if (wopt.enable_system_tray) {
            (void)SystemTray::show();
        }
    }

    auto mark_active = [this]() {
        widget_tree_dirty_.store(true, std::memory_order_release);
        ui_state_->extend_active(600);
        if (platform_) platform_->post_empty_event();
    };

    // Wake desktop event loop whenever CacheManager or VideoPlayer delivers new content
    CacheManager::instance().set_on_cache_updated(mark_active);
    VideoPlayer::instance().set_on_frame_ready(mark_active);

    // Wire SystemChrome fullscreen / restore to the native GLFW desktop window
    SystemChrome::set_platform_handler([this, mark_active](const SystemChromeConfig& cfg) {
        if (!window_) return;
        const auto mode = cfg.ui_mode.value_or(SystemUiMode::EdgeToEdge);
        const bool want_fs = (mode == SystemUiMode::ImmersiveSticky ||
                              mode == SystemUiMode::Immersive ||
                              mode == SystemUiMode::LeanBack);
        if (want_fs) {
            if (window_->mode() == WindowMode::Windowed) {
                (void)window_->set_fullscreen(WindowMode::BorderlessFullscreen, 0);
            }
        } else {
            if (window_->mode() != WindowMode::Windowed) {
                (void)window_->exit_fullscreen();
            }
        }
        mark_active();
    });

    // Configure persistent user-mode cache directory cleanly (never %TEMP%!)
    {
        std::string cache_root = native::FileSystem::app_cache_dir();
        if (!cache_root.empty()) {
            std::error_code ec;
            std::filesystem::create_directories(cache_root, ec);
            CacheManager::instance().configure(cache_root);
        }
    }

    // Desktop has zero hardware notch/home-indicator insets
    PlatformInsets::set(SystemInsets{.top = 0.0f, .bottom = 0.0f, .left = 0.0f, .right = 0.0f, .keyboard_height = 0.0f});
    PlatformInsets::set_keyboard_height(0.0f);

    last_fb_w_ = window_->framebuffer_width();
    last_fb_h_ = window_->framebuffer_height();
    float dpr = std::max(0.5f, window_->content_scale_x());
    MediaQuery::update(static_cast<float>(window_->logical_width()),
                       static_cast<float>(window_->logical_height()),
                       dpr,
                       platform_->capabilities().platform,
                       static_cast<float>(last_fb_w_),
                       static_cast<float>(last_fb_h_));

    ui_state_->pipeline = std::make_unique<UiPipeline>(app.app_theme());
    ui_state_->has_mounted = false;
    ui_state_->extend_active(1000);
    app.set_rebuild_callback(mark_active);

    wire_window_events();

    render_suspended_ = window_->is_minimized() || !window_->is_visible() || (last_fb_w_ == 0 || last_fb_h_ == 0);
    if (renderer_ && !render_suspended_) {
        auto rst = renderer_->initialize(make_desktop_surface(*window_));
        if (!rst.ok()) {
            window_.reset();
            platform_->shutdown();
            return rst;
        }
    }

    initialized_ = true;
    running_ = true;
    widget_tree_dirty_ = true;
    return Status::Ok();
}

bool DesktopApplication::step(float dt_sec) {
    if (!initialized_ || !running_ || !window_) return false;

    const bool in_grace = ui_state_->is_in_grace();
    const bool needs_continuous = widget_tree_dirty_.load(std::memory_order_acquire) || !ui_state_->has_mounted || in_grace ||
                                  (ui_state_->pipeline && ui_state_->pipeline->has_active_animations());

    if (render_suspended_) {
        platform_->wait_events(0.1);
    } else if (!needs_continuous) {
        // Adaptive idle gating: wait cleanly for OS input/cache/rebuild wakeup (0% GPU burn when static!)
        platform_->wait_events(0.05);
    } else {
        platform_->poll_events();
    }

    if (!running_ || window_->should_close()) {
        running_ = false;
        return false;
    }

    // Check minimized or zero-sized framebuffer
    const uint32_t fb_w = window_->framebuffer_width();
    const uint32_t fb_h = window_->framebuffer_height();
    if (window_->is_minimized() || !window_->is_visible() || fb_w == 0 || fb_h == 0) {
        render_suspended_ = true;
        ++skipped_minimized_frames_;
        return true;
    }
    render_suspended_ = false;

    if (fb_w != last_fb_w_ || fb_h != last_fb_h_) {
        last_fb_w_ = fb_w;
        last_fb_h_ = fb_h;
        float dpr = std::max(0.5f, window_->content_scale_x());
        if (renderer_) {
            if (!renderer_->is_ready()) (void)renderer_->initialize(make_desktop_surface(*window_));
            else renderer_->resize(fb_w, fb_h, dpr);
        }
        widget_tree_dirty_.store(true, std::memory_order_release);
        ui_state_->extend_active(500);
    }

    float dt = std::clamp(dt_sec, 0.001f, 0.05f);
    bool app_tick = (app_ && app_->tick_fn()) ? app_->tick_fn()(dt) : false;
    bool nav_tick = Navigator::tick(dt);
    bool spring_tick = ui_state_->pipeline ? ui_state_->pipeline->step_animations(dt) : false;
    bool has_anims = ui_state_->pipeline && ui_state_->pipeline->has_active_animations();
    bool dirty = widget_tree_dirty_.exchange(false, std::memory_order_acq_rel);

    if (app_tick || nav_tick || spring_tick || has_anims || dirty) {
        ui_state_->extend_active(450);
    }

    // Always render AND rebuild widget tree when dirty or animating (matches AndroidHost::render_now!)
    // Skipping mount_or_update during nav_tick/app_tick/spring_tick froze transitions on frame 1!
    const bool do_rebuild = dirty || app_tick || nav_tick || spring_tick || !ui_state_->has_mounted;
    const bool should_render = do_rebuild || has_anims || ui_state_->is_in_grace();

    if (should_render && ui_state_->pipeline && app_ && app_->root_builder()) {
        if (do_rebuild) {
            ui_state_->pipeline->mount_or_update(wrap_with_title_bar(app_->root_builder()()));
            ui_state_->has_mounted = true;
        }
        const auto& snap = ui_state_->pipeline->build_frame(
            std::max<uint32_t>(1, window_->logical_width()),
            std::max<uint32_t>(1, window_->logical_height()));
        if (renderer_) {
            if (!renderer_->is_ready()) {
                (void)renderer_->initialize(make_desktop_surface(*window_));
            }
            if (renderer_->is_ready()) {
                (void)renderer_->render_frame(snap);
            }
        }
        ++rendered_frames_;
    }

    return running_ && !window_->should_close();
}

int DesktopApplication::run(App& app, const WindowConfig& window_cfg) {
    auto st = initialize(app, window_cfg);
    if (!st.ok()) return 1;

    auto last = std::chrono::steady_clock::now();
    while (running_) {
        auto now = std::chrono::steady_clock::now();
        float dt = std::chrono::duration<float>(now - last).count();
        last = now;
        if (!step(dt)) break;
        if (render_suspended_) {
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
        }
    }

    shutdown();
    return 0;
}

void DesktopApplication::request_shutdown() {
    running_ = false;
    if (window_) window_->request_close();
    if (platform_) platform_->post_empty_event();
}

void DesktopApplication::shutdown() {
    running_ = false;
    if (!initialized_) return;
    initialized_ = false;

    // Notify app listeners (network engines, sockets, timers) to close cleanly BEFORE tearing down UI/GPU
    native::AppLifecycle::dispatch(native::LifecycleEvent::Terminate);

    // Strict teardown order: tray -> renderer surface -> window -> platform runtime
    SystemTray::hide();
    if (renderer_) {
        renderer_->shutdown();
    }
    ui_state_->pipeline.reset();
    window_.reset();
    if (platform_) {
        platform_->shutdown();
    }
    app_ = nullptr;
}

// ---------------------------------------------------------------------------
// Default platform & renderer factories
// ---------------------------------------------------------------------------
std::unique_ptr<DesktopPlatform> create_default_desktop_platform() {
#if defined(__ANDROID__) || (defined(__APPLE__) && defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE)
    return std::make_unique<MobileUnsupportedDesktopPlatform>(compile_time_platform());
#else
    if (g_platform_factory) return g_platform_factory();
    return std::make_unique<MobileUnsupportedDesktopPlatform>(compile_time_platform());
#endif
}

std::unique_ptr<IRenderer> create_default_desktop_renderer(DesktopPlatform& platform) {
#if defined(__ANDROID__) || (defined(__APPLE__) && defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE)
    (void)platform;
    return nullptr;
#else
    if (g_renderer_factory) return g_renderer_factory(platform);
    (void)platform;
    return nullptr;
#endif
}

#if defined(_WIN32)
extern std::vector<std::string> collect_winrt_share_target_files();
#endif

int run_desktop_app(int argc, char** argv) {
    auto entry = registered_app_entry();
    if (!entry) return 0;

    // Collect any file paths passed via OS "Open With" / "Send To" / Windows Share Sheet / CLI arguments
    {
        std::vector<std::string> incoming_files;
        std::error_code ec;
#if defined(_WIN32)
        // Check Windows 11 Share Sheet activation first
        for (auto& sf : collect_winrt_share_target_files()) {
            if (!sf.empty()) incoming_files.push_back(std::move(sf));
        }
        int wargc = 0;
        LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
        if (wargv) {
            for (int i = 1; i < wargc; ++i) {
                std::filesystem::path p(wargv[i]);
                if (std::filesystem::is_regular_file(p, ec)) {
                    int n = WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, nullptr, 0, nullptr, nullptr);
                    if (n > 1) {
                        std::string u8(static_cast<size_t>(n - 1), '\0');
                        WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, u8.data(), n, nullptr, nullptr);
                        incoming_files.push_back(std::move(u8));
                    }
                }
            }
            LocalFree(wargv);
        }
        (void)argc; (void)argv;
#else
        for (int i = 1; i < argc && argv; ++i) {
            if (!argv[i] || argv[i][0] == '-') continue;
            std::filesystem::path p(argv[i]);
            if (std::filesystem::is_regular_file(p, ec)) {
                incoming_files.emplace_back(argv[i]);
            }
        }
#endif
        if (!incoming_files.empty()) {
            native::Share::dispatch_incoming_files(incoming_files);
        }
    }

    auto platform = create_default_desktop_platform();
    if (!platform || !platform->capabilities().is_desktop) {
        return run_headless_app();
    }

    // Derive isolated per-app storage folder from executable name (e.g. "Music_win_x86_64.exe" -> "Music")
    // so multiple Pixel0 apps never share/collide cache or preferences!
    {
        std::string app_folder = "Pixel0App";
#if defined(_WIN32)
        wchar_t exe_buf[MAX_PATH]{};
        if (GetModuleFileNameW(nullptr, exe_buf, MAX_PATH) > 0) {
            std::string stem = std::filesystem::path(exe_buf).stem().string();
            auto us = stem.find('_');
            if (us != std::string::npos && us > 0) stem.resize(us);
            if (!stem.empty()) app_folder = stem;
        }
#elif defined(__APPLE__) && !(defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE)
        char exe_buf[1024]{};
        uint32_t sz = sizeof(exe_buf);
        if (_NSGetExecutablePath(exe_buf, &sz) == 0) {
            std::string stem = std::filesystem::path(exe_buf).stem().string();
            auto us = stem.find('_');
            if (us != std::string::npos && us > 0) stem.resize(us);
            if (!stem.empty()) app_folder = stem;
        }
#elif defined(__linux__) && !defined(__ANDROID__)
        char exe_buf[1024]{};
        ssize_t n = readlink("/proc/self/exe", exe_buf, sizeof(exe_buf) - 1);
        if (n > 0) {
            exe_buf[n] = '\0';
            std::string stem = std::filesystem::path(exe_buf).stem().string();
            auto us = stem.find('_');
            if (us != std::string::npos && us > 0) stem.resize(us);
            if (!stem.empty()) app_folder = stem;
        }
#endif
        native::FileSystem::set_app_name(app_folder);
        std::string cache_root = native::FileSystem::app_cache_dir();
        if (!cache_root.empty()) {
            std::error_code ec;
            std::filesystem::create_directories(cache_root, ec);
            CacheManager::instance().configure(cache_root);
        }
        // Initialize platform native bridges (HTTP, image decoder, audio, native modules) BEFORE entry(app)
        // so initial home-feed & thumbnail fetches never fire before the HTTP/decoder bridge is ready!
        (void)platform->initialize();
    }

    App app;
    entry(app);

    auto renderer = create_default_desktop_renderer(*platform);
    DesktopApplication desktop_app(std::move(platform), std::move(renderer));

    const auto& wopt = app.app_window_options();
    WindowConfig cfg{};
    cfg.title = app.app_name().empty() ? "Pixel0 App" : app.app_name();
    cfg.width = wopt.width > 0 ? wopt.width : 1280;
    cfg.height = wopt.height > 0 ? wopt.height : 800;
    cfg.min_width = wopt.min_width;
    cfg.min_height = wopt.min_height;
    cfg.max_width = wopt.max_width;
    cfg.max_height = wopt.max_height;
    cfg.resizable = wopt.resizable;
    cfg.decorated = wopt.decorated;
    cfg.visible = true;
    if (wopt.fullscreen) {
        cfg.mode = WindowMode::ExclusiveFullscreen;
    } else if (wopt.borderless_fullscreen) {
        cfg.mode = WindowMode::BorderlessFullscreen;
    } else {
        cfg.mode = WindowMode::Windowed;
    }

    if (wopt.maximized && cfg.mode == WindowMode::Windowed) {
        auto init_st = desktop_app.initialize(app, cfg);
        if (!init_st.ok()) return 1;
        if (auto* win = desktop_app.window()) (void)win->maximize();
        auto last = std::chrono::steady_clock::now();
        while (desktop_app.is_running()) {
            auto now = std::chrono::steady_clock::now();
            float dt = std::chrono::duration<float>(now - last).count();
            last = now;
            if (!desktop_app.step(dt)) break;
            if (desktop_app.is_render_suspended()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(16));
            }
        }
        desktop_app.shutdown();
        return 0;
    }
    return desktop_app.run(app, cfg);
}

} // namespace pixelzero::platform

namespace pixelzero {

int run_desktop_app(int argc, char** argv) {
    return pixelzero::platform::run_desktop_app(argc, argv);
}

} // namespace pixelzero
