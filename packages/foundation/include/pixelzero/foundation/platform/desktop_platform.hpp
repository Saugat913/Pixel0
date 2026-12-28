#pragma once

#include "pixelzero/foundation/app.hpp"
#include "pixelzero/foundation/platform/platform_capabilities.hpp"
#include "pixelzero/foundation/render/frame_snapshot.hpp"
#include "pixelzero/foundation/status.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace pixelzero::platform {

enum class WindowMode : uint8_t {
    Windowed = 0,
    BorderlessFullscreen,
    ExclusiveFullscreen
};

enum class WindowState : uint8_t {
    Normal = 0,
    Minimized,
    Maximized,
    Fullscreen
};

enum class NativeWindowHandleType : uint8_t {
    None = 0,
    Win32,
    Cocoa,
    X11,
    Wayland,
    Android,
    UIKit
};

// Platform-neutral opaque native window handle. Never leaks Win32/Cocoa/X11/GLFW headers!
struct NativeWindow {
    NativeWindowHandleType type = NativeWindowHandleType::None;
    void* native_window = nullptr;   // HWND, NSWindow*, Window (X11), wl_surface*, ANativeWindow*, UIWindow*
    void* native_display = nullptr;  // HINSTANCE, Display* (X11), wl_display*, nullptr
    void* metal_layer = nullptr;     // CAMetalLayer* on macOS/iOS
    void* backend_handle = nullptr;  // Opaque GLFWwindow* when created by GLFW backend

    [[nodiscard]] bool is_valid() const noexcept {
        return type != NativeWindowHandleType::None && (native_window != nullptr || backend_handle != nullptr);
    }
};

struct MonitorInfo {
    uint32_t id = 0;
    std::string name;
    int32_t x = 0;
    int32_t y = 0;
    uint32_t width = 1920;
    uint32_t height = 1080;
    int32_t work_x = 0;
    int32_t work_y = 0;
    uint32_t work_width = 1920;
    uint32_t work_height = 1040;
    float content_scale_x = 1.0f;
    float content_scale_y = 1.0f;
    uint32_t refresh_rate_hz = 60;
    bool is_primary = false;
};

struct WindowConfig {
    std::string title = "Pixel0 App";
    uint32_t width = 1280;
    uint32_t height = 800;
    uint32_t min_width = 360;
    uint32_t min_height = 480;
    uint32_t max_width = 0;   // 0 = unconstrained
    uint32_t max_height = 0;  // 0 = unconstrained
    bool resizable = true;
    bool decorated = true;
    bool visible = true;
    bool vsync = true;
    WindowMode mode = WindowMode::Windowed;
    std::optional<int32_t> initial_x{};
    std::optional<int32_t> initial_y{};
};

struct DesktopKeyEvent {
    int32_t key = 0;
    int32_t scancode = 0;
    int32_t action = 0; // 0 = release, 1 = press, 2 = repeat
    int32_t mods = 0;
};

struct DesktopPointerEvent {
    float x = 0.0f;
    float y = 0.0f;
    int32_t button = 0;   // 0 = left, 1 = right, 2 = middle
    bool pressed = false;
    float scroll_dx = 0.0f;
    float scroll_dy = 0.0f;
};

struct DesktopWindowEvents {
    std::function<void(uint32_t logical_w, uint32_t logical_h)> on_resize;
    std::function<void(uint32_t fb_w, uint32_t fb_h)> on_framebuffer_resize;
    std::function<void(float scale_x, float scale_y)> on_content_scale;
    std::function<void(bool focused)> on_focus;
    std::function<void(WindowState state)> on_state_changed;
    std::function<void(bool visible)> on_visibility_changed;
    std::function<void()> on_close_requested;
    std::function<void(const DesktopPointerEvent&)> on_pointer_move;
    std::function<void(const DesktopPointerEvent&)> on_pointer_button;
    std::function<void(const DesktopPointerEvent&)> on_scroll;
    std::function<void(const DesktopKeyEvent&)> on_key;
    std::function<void(uint32_t codepoint)> on_char;
};

// Cross-platform abstract desktop window.
// Maintains WindowState independently from focus state, distinguishes logical vs framebuffer size,
// and gracefully reports Unsupported on restricted platforms (e.g. Wayland positioning, mobile).
class DesktopWindow {
public:
    virtual ~DesktopWindow() = default;

    virtual Status set_title(const std::string& title) = 0;
    [[nodiscard]] virtual std::string title() const = 0;

    virtual Status resize(uint32_t logical_w, uint32_t logical_h) = 0;
    virtual Status set_size_limits(uint32_t min_w, uint32_t min_h, uint32_t max_w, uint32_t max_h) = 0;

    virtual Status minimize() = 0;
    virtual Status maximize() = 0;
    virtual Status restore() = 0;
    virtual Status set_fullscreen(WindowMode mode, uint32_t monitor_id = 0) = 0;
    virtual Status exit_fullscreen() = 0;

    virtual Status set_position(int32_t x, int32_t y) = 0;
    [[nodiscard]] virtual Result<std::pair<int32_t, int32_t>> position() const = 0;

    virtual Status show() = 0;
    virtual Status hide() = 0;
    virtual Status focus() = 0;
    virtual Status start_window_drag() { return Status::Unsupported("Window drag unsupported"); }
    virtual void set_cursor_hand(bool hand) { (void)hand; }
    virtual void request_close() = 0;
    virtual void cancel_close() = 0;

    [[nodiscard]] virtual uint32_t logical_width() const noexcept = 0;
    [[nodiscard]] virtual uint32_t logical_height() const noexcept = 0;
    [[nodiscard]] virtual uint32_t framebuffer_width() const noexcept = 0;
    [[nodiscard]] virtual uint32_t framebuffer_height() const noexcept = 0;
    [[nodiscard]] virtual float content_scale_x() const noexcept = 0;
    [[nodiscard]] virtual float content_scale_y() const noexcept = 0;

    [[nodiscard]] virtual WindowState state() const noexcept = 0;
    [[nodiscard]] virtual WindowMode mode() const noexcept = 0;
    [[nodiscard]] virtual bool is_focused() const noexcept = 0;
    [[nodiscard]] virtual bool is_visible() const noexcept = 0;
    [[nodiscard]] virtual bool is_minimized() const noexcept { return state() == WindowState::Minimized; }
    [[nodiscard]] virtual bool is_maximized() const noexcept { return state() == WindowState::Maximized; }
    [[nodiscard]] virtual bool is_fullscreen() const noexcept { return state() == WindowState::Fullscreen; }
    [[nodiscard]] virtual bool should_close() const noexcept = 0;

    [[nodiscard]] virtual NativeWindow native_window() const noexcept = 0;
    virtual void set_events(DesktopWindowEvents events) = 0;
};

// Abstract renderer surface hook used by DesktopApplication to stay decoupled from Vulkan/Metal/GLFW.
class DesktopRendererSurface {
public:
    virtual ~DesktopRendererSurface() = default;

    [[nodiscard]] virtual RendererBackendKind backend_kind() const noexcept = 0;
    virtual Status initialize(const DesktopWindow& window) = 0;
    virtual void resize(uint32_t fb_w, uint32_t fb_h, float dpr) = 0;
    virtual bool render_snapshot(const FrameSnapshot& snapshot) = 0;
    virtual void shutdown() = 0;
    [[nodiscard]] virtual bool is_ready() const noexcept = 0;
};

// Cross-platform desktop platform factory & event pump.
// On mobile platforms (Android/iOS), returns Unsupported / no-ops safely.
class DesktopPlatform {
public:
    virtual ~DesktopPlatform() = default;

    virtual Status initialize() = 0;
    virtual void shutdown() = 0;
    [[nodiscard]] virtual bool is_initialized() const noexcept = 0;

    [[nodiscard]] virtual PlatformCapabilities capabilities() const noexcept = 0;
    virtual Result<std::unique_ptr<DesktopWindow>> create_window(const WindowConfig& config) = 0;

    [[nodiscard]] virtual std::vector<MonitorInfo> monitors() const = 0;
    [[nodiscard]] virtual std::optional<MonitorInfo> primary_monitor() const = 0;

    virtual void poll_events() = 0;
    virtual void wait_events(double timeout_sec) = 0;
    virtual void post_empty_event() = 0;

    // Opaque Vulkan surface creation (avoids leaking <vulkan/vulkan.h> or GLFW headers).
    // vk_instance is VkInstance, out_vk_surface is VkSurfaceKHR*.
    virtual Status create_vulkan_surface(const DesktopWindow& window, void* vk_instance, void* out_vk_surface) = 0;
    [[nodiscard]] virtual std::vector<std::string> required_vulkan_instance_extensions() const = 0;
};

// RAII runtime guard for GLFW (centralized, safe across multiple initialize/shutdown calls).
class GLFWRuntime {
public:
    GLFWRuntime() = default;
    ~GLFWRuntime();

    GLFWRuntime(const GLFWRuntime&) = delete;
    GLFWRuntime& operator=(const GLFWRuntime&) = delete;

    Status initialize();
    void shutdown();
    [[nodiscard]] bool is_initialized() const noexcept { return active_; }
    [[nodiscard]] static uint32_t active_ref_count() noexcept;

private:
    bool active_ = false;
};

// Safe mobile fallback implementation: all desktop operations return StatusCode::Unsupported or no-op.
class MobileUnsupportedDesktopPlatform final : public DesktopPlatform {
public:
    explicit MobileUnsupportedDesktopPlatform(TargetPlatform mobile_platform = compile_time_platform());

    Status initialize() override;
    void shutdown() override;
    [[nodiscard]] bool is_initialized() const noexcept override { return false; }

    [[nodiscard]] PlatformCapabilities capabilities() const noexcept override;
    Result<std::unique_ptr<DesktopWindow>> create_window(const WindowConfig& config) override;
    [[nodiscard]] std::vector<MonitorInfo> monitors() const override { return {}; }
    [[nodiscard]] std::optional<MonitorInfo> primary_monitor() const override { return std::nullopt; }
    void poll_events() override {}
    void wait_events(double) override {}
    void post_empty_event() override {}
    Status create_vulkan_surface(const DesktopWindow&, void*, void*) override;
    [[nodiscard]] std::vector<std::string> required_vulkan_instance_extensions() const override { return {}; }

private:
    TargetPlatform platform_;
};

// Cross-platform Desktop System Tray (Win32 Shell_NotifyIconW, macOS NSStatusItem, mockable in unit tests).
// Safe no-op / Unsupported on mobile platforms.
class SystemTray {
public:
    struct Backend {
        std::function<Status(const std::string& tooltip, const std::vector<TrayMenuItem>& items, std::function<void()> on_activate)> configure;
        std::function<Status()> show;
        std::function<void()> hide;
        std::function<bool()> is_visible;
    };
    static void set_backend(Backend b);
    static Status configure(const std::string& tooltip,
                            std::vector<TrayMenuItem> items,
                            std::function<void()> on_activate = {});
    static Status show();
    static void hide();
    [[nodiscard]] static bool is_visible();
    [[nodiscard]] static std::vector<TrayMenuItem> items();
    static bool trigger_menu_item(const std::string& id);
    static void trigger_activate();
    static void set_minimize_to_tray_on_close(bool enabled);
    [[nodiscard]] static std::optional<bool> minimize_to_tray_on_close_override();
};

// Dedicated desktop application lifecycle manager.
// Coordinates platform init/shutdown, window lifecycle, event dispatch, MediaQuery updates,
// renderer surface lifecycle, and minimized-state render suspension.
class DesktopApplication {
public:
    DesktopApplication(std::unique_ptr<DesktopPlatform> platform,
                       std::unique_ptr<DesktopRendererSurface> renderer);
    ~DesktopApplication();

    DesktopApplication(const DesktopApplication&) = delete;
    DesktopApplication& operator=(const DesktopApplication&) = delete;

    Status initialize(App& app, const WindowConfig& window_cfg);
    // Execute a single frame/event tick (returns false when app should exit).
    bool step(float dt_sec);
    // Run the full blocking desktop event loop until close requested.
    int run(App& app, const WindowConfig& window_cfg);
    void request_shutdown();
    void shutdown();

    [[nodiscard]] bool is_running() const noexcept { return running_; }
    [[nodiscard]] bool is_render_suspended() const noexcept { return render_suspended_; }
    [[nodiscard]] uint64_t rendered_frames() const noexcept { return rendered_frames_; }
    [[nodiscard]] uint64_t skipped_minimized_frames() const noexcept { return skipped_minimized_frames_; }
    [[nodiscard]] DesktopPlatform* platform() const noexcept { return platform_.get(); }
    [[nodiscard]] DesktopWindow* window() const noexcept { return window_.get(); }
    [[nodiscard]] DesktopRendererSurface* renderer() const noexcept { return renderer_.get(); }

    // Title bar mode resolution & window action handlers (enforces strictly ONE bar active at a time!)
    [[nodiscard]] static TitleBarStyle resolve_title_bar_style(const DesktopWindowOptions& opts) noexcept;
    [[nodiscard]] static bool traffic_lights_on_left(TargetPlatform platform) noexcept;
    [[nodiscard]] TitleBarStyle active_title_bar_style() const noexcept { return active_title_bar_; }
    void handle_close_action();
    void handle_minimize_action();
    void handle_toggle_maximize();
    void restore_from_tray();
    void force_quit();

private:
    void wire_window_events();
    Widget wrap_with_title_bar(Widget content);

    std::unique_ptr<DesktopPlatform> platform_;
    std::unique_ptr<DesktopRendererSurface> renderer_;
    std::unique_ptr<DesktopWindow> window_;
    App* app_ = nullptr;
    struct UiState;
    std::unique_ptr<UiState> ui_state_;

    TitleBarStyle active_title_bar_ = TitleBarStyle::CustomDefault;
    bool initialized_ = false;
    bool running_ = false;
    bool render_suspended_ = false;
    std::atomic<bool> widget_tree_dirty_{true};
    uint32_t last_fb_w_ = 0;
    uint32_t last_fb_h_ = 0;
    uint64_t rendered_frames_ = 0;
    uint64_t skipped_minimized_frames_ = 0;
};

// Factory helpers (automatically select GLFW+Vulkan on Win/Linux, GLFW+Metal on macOS,
// and MobileUnsupportedDesktopPlatform on Android/iOS).
using DesktopPlatformFactoryFn = std::unique_ptr<DesktopPlatform>(*)();
using DesktopRendererFactoryFn = std::unique_ptr<DesktopRendererSurface>(*)(DesktopPlatform&);

void register_desktop_platform_factory(DesktopPlatformFactoryFn fn) noexcept;
void register_desktop_renderer_factory(DesktopRendererFactoryFn fn) noexcept;

std::unique_ptr<DesktopPlatform> create_default_desktop_platform();
std::unique_ptr<DesktopRendererSurface> create_default_desktop_renderer(DesktopPlatform& platform);

// Desktop runner invoked by PIXELZERO_APP / PIXELZERO_RUN_APP on Windows/Linux/macOS.
int run_desktop_app(int argc = 0, char** argv = nullptr);

} // namespace pixelzero::platform
