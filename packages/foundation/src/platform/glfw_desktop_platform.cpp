#include "pixelzero/foundation/platform/desktop_platform.hpp"
#include "pixelzero/foundation/platform/native_modules.hpp"
#include "pixelzero/foundation/video/video_player.hpp"
#include "pixelzero/foundation/assets/cache_manager.hpp"

#if defined(PIXELZERO_HAS_GLFW)

#define GLFW_INCLUDE_NONE
#if defined(_WIN32)
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#endif
#if defined(PIXELZERO_DESKTOP_VULKAN)
#  include <vulkan/vulkan.h>
#endif
#include <GLFW/glfw3.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <utility>

namespace pixelzero::platform {

// Native per-OS hooks (implemented in desktop_win32_ext.cpp / desktop_macos_ext.mm / desktop_linux_ext.cpp)
void init_native_desktop_bridges();
NativeWindow extract_native_window_handle(GLFWwindow* win);
void apply_native_window_decorations(GLFWwindow* win, bool dark_titlebar);
Status start_native_window_drag(GLFWwindow* win);
WindowServerKind detect_native_window_server();

namespace {

std::mutex g_glfw_mutex;
uint32_t g_glfw_refcount = 0;

WindowServerKind detect_glfw_window_server() {
#if defined(_WIN32)
    return WindowServerKind::Win32;
#elif defined(__APPLE__)
    return WindowServerKind::Cocoa;
#elif defined(__linux__)
#  if defined(GLFW_PLATFORM_WAYLAND)
    int plat = glfwGetPlatform();
    if (plat == GLFW_PLATFORM_WAYLAND) return WindowServerKind::Wayland;
    if (plat == GLFW_PLATFORM_X11) return WindowServerKind::X11;
#  endif
    return detect_native_window_server();
#else
    return WindowServerKind::Headless;
#endif
}

MonitorInfo query_monitor_info(GLFWmonitor* mon, uint32_t id, GLFWmonitor* primary) {
    MonitorInfo info{};
    info.id = id;
    if (!mon) return info;
    const char* name = glfwGetMonitorName(mon);
    info.name = name ? name : ("Monitor " + std::to_string(id));
    info.is_primary = (mon == primary);

    int mx = 0, my = 0;
    glfwGetMonitorPos(mon, &mx, &my);
    info.x = mx;
    info.y = my;

    int wx = 0, wy = 0, ww = 0, wh = 0;
    glfwGetMonitorWorkarea(mon, &wx, &wy, &ww, &wh);
    info.work_x = wx;
    info.work_y = wy;
    info.work_width = static_cast<uint32_t>(std::max(0, ww));
    info.work_height = static_cast<uint32_t>(std::max(0, wh));

    float sx = 1.0f, sy = 1.0f;
    glfwGetMonitorContentScale(mon, &sx, &sy);
    info.content_scale_x = sx > 0.0f ? sx : 1.0f;
    info.content_scale_y = sy > 0.0f ? sy : 1.0f;

    if (const GLFWvidmode* vm = glfwGetVideoMode(mon)) {
        info.width = static_cast<uint32_t>(std::max(1, vm->width));
        info.height = static_cast<uint32_t>(std::max(1, vm->height));
        info.refresh_rate_hz = static_cast<uint32_t>(std::max(1, vm->refreshRate));
    }
    return info;
}

class GLFWDesktopWindow final : public DesktopWindow {
public:
    GLFWDesktopWindow(GLFWwindow* win, const WindowConfig& cfg, PlatformCapabilities caps)
        : win_(win),
          caps_(caps),
          title_(cfg.title),
          mode_(cfg.mode),
          visible_(cfg.visible),
          decorated_(cfg.decorated) {
        int lw = 0, lh = 0, fbw = 0, fbh = 0;
        glfwGetWindowSize(win_, &lw, &lh);
        glfwGetFramebufferSize(win_, &fbw, &fbh);
        glfwGetWindowContentScale(win_, &scale_x_, &scale_y_);
        if (scale_x_ <= 0.0f) scale_x_ = 1.0f;
        if (scale_y_ <= 0.0f) scale_y_ = 1.0f;
        fb_w_ = static_cast<uint32_t>(std::max(0, fbw));
        fb_h_ = static_cast<uint32_t>(std::max(0, fbh));
        // On Windows/X11, glfwGetWindowSize returns physical pixels == fb_w, so derive true logical dp = fb / scale!
        // On macOS Retina, glfwGetWindowSize already returns logical points == fb / scale.
        win_raw_w_ = static_cast<uint32_t>(std::max(1, lw));
        win_raw_h_ = static_cast<uint32_t>(std::max(1, lh));
        logical_w_ = (fb_w_ > 0) ? static_cast<uint32_t>(std::max(1.0f, std::round(fb_w_ / scale_x_))) : win_raw_w_;
        logical_h_ = (fb_h_ > 0) ? static_cast<uint32_t>(std::max(1.0f, std::round(fb_h_ / scale_y_))) : win_raw_h_;

        saved_w_ = logical_w_;
        saved_h_ = logical_h_;
        if (caps_.supports_window_positioning) {
            int px = 0, py = 0;
            glfwGetWindowPos(win_, &px, &py);
            saved_x_ = px;
            saved_y_ = py;
        }
        focused_ = (glfwGetWindowAttrib(win_, GLFW_FOCUSED) == GLFW_TRUE);
        state_ = (mode_ == WindowMode::Windowed) ? WindowState::Normal : WindowState::Fullscreen;

        apply_native_window_decorations(win_, true);
        native_ = extract_native_window_handle(win_);

#if !defined(_WIN32)
        // On Linux/macOS, set window icon from cached app_logo.png (Windows uses embedded IDI_ICON1 in app.rc)
        {
            std::error_code ec;
            auto tmp_logo = (std::filesystem::temp_directory_path(ec) / "pixel0_cache" / "app_logo.png").string();
            if (!tmp_logo.empty() && std::filesystem::exists(tmp_logo, ec)) {
                auto dec = CacheManager::instance().get_decoded_rgba(tmp_logo);
                if (dec && dec->width > 0 && dec->height > 0 && !dec->rgba.empty()) {
                    GLFWimage gimg{static_cast<int>(dec->width), static_cast<int>(dec->height),
                                   const_cast<unsigned char*>(dec->rgba.data())};
                    glfwSetWindowIcon(win_, 1, &gimg);
                }
            }
        }
#endif

        glfwSetWindowUserPointer(win_, this);
        install_callbacks();

        if (cfg.min_width > 0 || cfg.min_height > 0 || cfg.max_width > 0 || cfg.max_height > 0) {
            (void)set_size_limits(cfg.min_width, cfg.min_height, cfg.max_width, cfg.max_height);
        }
        if (cfg.initial_x.has_value() && cfg.initial_y.has_value() && caps_.supports_window_positioning) {
            (void)set_position(*cfg.initial_x, *cfg.initial_y);
        }
        if (cfg.mode != WindowMode::Windowed) {
            (void)set_fullscreen(cfg.mode, 0);
        }
    }

    ~GLFWDesktopWindow() override {
        if (hand_cursor_) {
            glfwDestroyCursor(hand_cursor_);
            hand_cursor_ = nullptr;
        }
        if (win_) {
            glfwSetWindowUserPointer(win_, nullptr);
            glfwDestroyWindow(win_);
            win_ = nullptr;
        }
    }

    Status set_title(const std::string& title) override {
        if (!win_) return Status::InvalidArgument("Window destroyed");
        title_ = title;
        glfwSetWindowTitle(win_, title_.c_str());
        return Status::Ok();
    }
    [[nodiscard]] std::string title() const override { return title_; }

    Status resize(uint32_t logical_w, uint32_t logical_h) override {
        if (!win_) return Status::InvalidArgument("Window destroyed");
        if (logical_w == 0 || logical_h == 0) {
            return Status::InvalidArgument("Window dimensions must be > 0");
        }
        glfwSetWindowSize(win_, static_cast<int>(logical_w), static_cast<int>(logical_h));
        logical_w_ = logical_w;
        logical_h_ = logical_h;
        int fbw = 0, fbh = 0;
        glfwGetFramebufferSize(win_, &fbw, &fbh);
        fb_w_ = static_cast<uint32_t>(std::max(0, fbw));
        fb_h_ = static_cast<uint32_t>(std::max(0, fbh));
        return Status::Ok();
    }

    Status set_size_limits(uint32_t min_w, uint32_t min_h, uint32_t max_w, uint32_t max_h) override {
        if (!win_) return Status::InvalidArgument("Window destroyed");
        if (max_w > 0 && min_w > max_w) return Status::InvalidArgument("min_w > max_w");
        if (max_h > 0 && min_h > max_h) return Status::InvalidArgument("min_h > max_h");
        glfwSetWindowSizeLimits(
            win_,
            min_w > 0 ? static_cast<int>(min_w) : GLFW_DONT_CARE,
            min_h > 0 ? static_cast<int>(min_h) : GLFW_DONT_CARE,
            max_w > 0 ? static_cast<int>(max_w) : GLFW_DONT_CARE,
            max_h > 0 ? static_cast<int>(max_h) : GLFW_DONT_CARE);
        return Status::Ok();
    }

    Status minimize() override {
        if (!win_) return Status::InvalidArgument("Window destroyed");
        glfwIconifyWindow(win_);
        update_state(WindowState::Minimized);
        return Status::Ok();
    }

    Status maximize() override {
        if (!win_) return Status::InvalidArgument("Window destroyed");
        if (glfwGetWindowAttrib(win_, GLFW_RESIZABLE) == GLFW_FALSE) {
            return Status::Unsupported("Window is not resizable");
        }
        if (mode_ != WindowMode::Windowed) {
            (void)exit_fullscreen();
        }
        if (state_ == WindowState::Normal) {
            int wx = 100, wy = 100, ww = 1280, wh = 800;
            glfwGetWindowPos(win_, &wx, &wy);
            glfwGetWindowSize(win_, &ww, &wh);
            saved_x_ = wx;
            saved_y_ = wy;
            saved_w_ = static_cast<uint32_t>(std::max(1, ww));
            saved_h_ = static_cast<uint32_t>(std::max(1, wh));
        }
#if defined(__APPLE__)
        if (!decorated_) {
            GLFWmonitor* mon = glfwGetPrimaryMonitor();
            if (mon) {
                int ax = 0, ay = 0, aw = 1280, ah = 800;
                glfwGetMonitorWorkarea(mon, &ax, &ay, &aw, &ah);
                if (aw > 0 && ah > 0) {
                    glfwSetWindowPos(win_, ax, ay);
                    glfwSetWindowSize(win_, aw, ah);
                    update_state(WindowState::Maximized);
                    return Status::Ok();
                }
            }
        }
#endif
        glfwMaximizeWindow(win_);
        update_state(WindowState::Maximized);
        return Status::Ok();
    }

    Status restore() override {
        if (!win_) return Status::InvalidArgument("Window destroyed");
        if (mode_ != WindowMode::Windowed) {
            return exit_fullscreen();
        }
#if defined(__APPLE__)
        if (!decorated_ && state_ == WindowState::Maximized) {
            glfwSetWindowPos(win_, saved_x_, saved_y_);
            glfwSetWindowSize(win_, static_cast<int>(saved_w_), static_cast<int>(saved_h_));
            update_state(WindowState::Normal);
            return Status::Ok();
        }
#endif
        glfwRestoreWindow(win_);
        update_state(WindowState::Normal);
        return Status::Ok();
    }

    Status set_fullscreen(WindowMode target_mode, uint32_t monitor_id) override {
        if (!win_) return Status::InvalidArgument("Window destroyed");
        if (target_mode == WindowMode::Windowed) return exit_fullscreen();

        // Save windowed bounds before entering fullscreen
        if (mode_ == WindowMode::Windowed) {
            int lw = 0, lh = 0;
            glfwGetWindowSize(win_, &lw, &lh);
            if (lw > 0 && lh > 0) {
                saved_w_ = static_cast<uint32_t>(lw);
                saved_h_ = static_cast<uint32_t>(lh);
            }
            if (caps_.supports_window_positioning) {
                glfwGetWindowPos(win_, &saved_x_, &saved_y_);
            }
        }

        int count = 0;
        GLFWmonitor** mons = glfwGetMonitors(&count);
        GLFWmonitor* mon = glfwGetPrimaryMonitor();
        if (mons && count > 0 && monitor_id < static_cast<uint32_t>(count)) {
            mon = mons[monitor_id];
        }
        if (!mon) return Status::Internal("No monitor available for fullscreen");

        const GLFWvidmode* vm = glfwGetVideoMode(mon);
        if (!vm) return Status::Internal("No video mode available");

        if (target_mode == WindowMode::BorderlessFullscreen) {
            int mx = 0, my = 0;
            glfwGetMonitorPos(mon, &mx, &my);
            glfwSetWindowAttrib(win_, GLFW_DECORATED, GLFW_FALSE);
            glfwSetWindowMonitor(win_, nullptr, mx, my, vm->width, vm->height, vm->refreshRate);
        } else {
            glfwSetWindowMonitor(win_, mon, 0, 0, vm->width, vm->height, vm->refreshRate);
        }

        mode_ = target_mode;
        update_state(WindowState::Fullscreen);
        return Status::Ok();
    }

    Status exit_fullscreen() override {
        if (!win_) return Status::InvalidArgument("Window destroyed");
        if (mode_ == WindowMode::Windowed) return Status::Ok();
        glfwSetWindowAttrib(win_, GLFW_DECORATED, decorated_ ? GLFW_TRUE : GLFW_FALSE);
        glfwSetWindowMonitor(win_, nullptr, saved_x_, saved_y_,
                             static_cast<int>(saved_w_), static_cast<int>(saved_h_), 0);
        mode_ = WindowMode::Windowed;
        update_state(WindowState::Normal);
        return Status::Ok();
    }

    Status set_position(int32_t x, int32_t y) override {
        if (!win_) return Status::InvalidArgument("Window destroyed");
        if (!caps_.supports_window_positioning) {
            return Status::Unsupported("Window positioning is unsupported on Wayland");
        }
        glfwSetWindowPos(win_, x, y);
        saved_x_ = x;
        saved_y_ = y;
        return Status::Ok();
    }

    [[nodiscard]] Result<std::pair<int32_t, int32_t>> position() const override {
        if (!win_) return Err<std::pair<int32_t, int32_t>>(Status::InvalidArgument("Window destroyed"));
        if (!caps_.supports_window_positioning) {
            return Err<std::pair<int32_t, int32_t>>(Status::Unsupported("Window positioning is unsupported on Wayland"));
        }
        int x = 0, y = 0;
        glfwGetWindowPos(win_, &x, &y);
        return std::pair<int32_t, int32_t>{x, y};
    }

    Status show() override {
        if (!win_) return Status::InvalidArgument("Window destroyed");
        glfwShowWindow(win_);
        visible_ = true;
        if (events_.on_visibility_changed) events_.on_visibility_changed(true);
        return Status::Ok();
    }

    Status hide() override {
        if (!win_) return Status::InvalidArgument("Window destroyed");
        glfwHideWindow(win_);
        visible_ = false;
        if (events_.on_visibility_changed) events_.on_visibility_changed(false);
        return Status::Ok();
    }

    Status focus() override {
        if (!win_) return Status::InvalidArgument("Window destroyed");
        glfwFocusWindow(win_);
        return Status::Ok();
    }

    Status start_window_drag() override {
        if (!win_) return Status::InvalidArgument("Window destroyed");
        return start_native_window_drag(win_);
    }

    void set_cursor_hand(bool hand) override {
        if (!win_ || cursor_is_hand_ == hand) return;
        cursor_is_hand_ = hand;
        if (hand) {
            if (!hand_cursor_) hand_cursor_ = glfwCreateStandardCursor(GLFW_HAND_CURSOR);
            glfwSetCursor(win_, hand_cursor_);
        } else {
            glfwSetCursor(win_, nullptr);
        }
    }

    void request_close() override {
        if (win_) glfwSetWindowShouldClose(win_, GLFW_TRUE);
    }

    void cancel_close() override {
        if (win_) glfwSetWindowShouldClose(win_, GLFW_FALSE);
    }

    [[nodiscard]] uint32_t logical_width() const noexcept override { return logical_w_; }
    [[nodiscard]] uint32_t logical_height() const noexcept override { return logical_h_; }
    [[nodiscard]] uint32_t framebuffer_width() const noexcept override { return fb_w_; }
    [[nodiscard]] uint32_t framebuffer_height() const noexcept override { return fb_h_; }
    [[nodiscard]] float content_scale_x() const noexcept override { return scale_x_; }
    [[nodiscard]] float content_scale_y() const noexcept override { return scale_y_; }
    [[nodiscard]] WindowState state() const noexcept override { return state_; }
    [[nodiscard]] WindowMode mode() const noexcept override { return mode_; }
    [[nodiscard]] bool is_focused() const noexcept override { return focused_; }
    [[nodiscard]] bool is_visible() const noexcept override { return visible_; }
    [[nodiscard]] bool should_close() const noexcept override {
        return !win_ || (glfwWindowShouldClose(win_) == GLFW_TRUE);
    }
    [[nodiscard]] NativeWindow native_window() const noexcept override { return native_; }
    void set_events(DesktopWindowEvents events) override { events_ = std::move(events); }

private:
    void update_state(WindowState next) {
        if (state_ == next) return;
        state_ = next;
        if (events_.on_state_changed) events_.on_state_changed(state_);
    }

    void install_callbacks() {
        glfwSetWindowSizeCallback(win_, [](GLFWwindow* w, int width, int height) {
            auto* self = static_cast<GLFWDesktopWindow*>(glfwGetWindowUserPointer(w));
            if (!self) return;
            self->win_raw_w_ = static_cast<uint32_t>(std::max(1, width));
            self->win_raw_h_ = static_cast<uint32_t>(std::max(1, height));
            int fbw = 0, fbh = 0;
            glfwGetFramebufferSize(w, &fbw, &fbh);
            self->fb_w_ = static_cast<uint32_t>(std::max(0, fbw));
            self->fb_h_ = static_cast<uint32_t>(std::max(0, fbh));
            if (self->fb_w_ > 0 && self->fb_h_ > 0) {
                self->logical_w_ = static_cast<uint32_t>(std::max(1.0f, std::round(self->fb_w_ / self->scale_x_)));
                self->logical_h_ = static_cast<uint32_t>(std::max(1.0f, std::round(self->fb_h_ / self->scale_y_)));
            }
            if (self->events_.on_resize) self->events_.on_resize(self->logical_w_, self->logical_h_);
        });

        glfwSetFramebufferSizeCallback(win_, [](GLFWwindow* w, int width, int height) {
            auto* self = static_cast<GLFWDesktopWindow*>(glfwGetWindowUserPointer(w));
            if (!self) return;
            self->fb_w_ = static_cast<uint32_t>(std::max(0, width));
            self->fb_h_ = static_cast<uint32_t>(std::max(0, height));
            if (self->fb_w_ > 0 && self->fb_h_ > 0) {
                self->logical_w_ = static_cast<uint32_t>(std::max(1.0f, std::round(self->fb_w_ / self->scale_x_)));
                self->logical_h_ = static_cast<uint32_t>(std::max(1.0f, std::round(self->fb_h_ / self->scale_y_)));
            }
            if (self->events_.on_framebuffer_resize) {
                self->events_.on_framebuffer_resize(self->fb_w_, self->fb_h_);
            }
        });

        glfwSetWindowContentScaleCallback(win_, [](GLFWwindow* w, float sx, float sy) {
            auto* self = static_cast<GLFWDesktopWindow*>(glfwGetWindowUserPointer(w));
            if (!self) return;
            self->scale_x_ = sx > 0.0f ? sx : 1.0f;
            self->scale_y_ = sy > 0.0f ? sy : 1.0f;
            if (self->fb_w_ > 0 && self->fb_h_ > 0) {
                self->logical_w_ = static_cast<uint32_t>(std::max(1.0f, std::round(self->fb_w_ / self->scale_x_)));
                self->logical_h_ = static_cast<uint32_t>(std::max(1.0f, std::round(self->fb_h_ / self->scale_y_)));
            }
            if (self->events_.on_content_scale) self->events_.on_content_scale(self->scale_x_, self->scale_y_);
        });

        glfwSetWindowFocusCallback(win_, [](GLFWwindow* w, int focused) {
            auto* self = static_cast<GLFWDesktopWindow*>(glfwGetWindowUserPointer(w));
            if (!self) return;
            self->focused_ = (focused == GLFW_TRUE);
            if (self->events_.on_focus) self->events_.on_focus(self->focused_);
        });

        glfwSetWindowIconifyCallback(win_, [](GLFWwindow* w, int iconified) {
            auto* self = static_cast<GLFWDesktopWindow*>(glfwGetWindowUserPointer(w));
            if (!self) return;
            if (iconified == GLFW_TRUE) {
                self->update_state(WindowState::Minimized);
            } else {
                if (self->mode_ != WindowMode::Windowed) self->update_state(WindowState::Fullscreen);
                else if (glfwGetWindowAttrib(w, GLFW_MAXIMIZED) == GLFW_TRUE) self->update_state(WindowState::Maximized);
                else self->update_state(WindowState::Normal);
            }
        });

        glfwSetWindowMaximizeCallback(win_, [](GLFWwindow* w, int maximized) {
            auto* self = static_cast<GLFWDesktopWindow*>(glfwGetWindowUserPointer(w));
            if (!self) return;
            if (maximized == GLFW_TRUE) {
                self->update_state(WindowState::Maximized);
            } else if (self->mode_ == WindowMode::Windowed) {
                self->update_state(WindowState::Normal);
            }
        });

        glfwSetWindowCloseCallback(win_, [](GLFWwindow* w) {
            auto* self = static_cast<GLFWDesktopWindow*>(glfwGetWindowUserPointer(w));
            if (self && self->events_.on_close_requested) self->events_.on_close_requested();
        });

        glfwSetCursorPosCallback(win_, [](GLFWwindow* w, double xpos, double ypos) {
            auto* self = static_cast<GLFWDesktopWindow*>(glfwGetWindowUserPointer(w));
            if (self && self->events_.on_pointer_move) {
                float mx = static_cast<float>(xpos) * (static_cast<float>(self->logical_w_) / std::max(1.0f, static_cast<float>(self->win_raw_w_)));
                float my = static_cast<float>(ypos) * (static_cast<float>(self->logical_h_) / std::max(1.0f, static_cast<float>(self->win_raw_h_)));
                self->events_.on_pointer_move(DesktopPointerEvent{.x = mx, .y = my});
            }
        });

        glfwSetMouseButtonCallback(win_, [](GLFWwindow* w, int button, int action, int) {
            auto* self = static_cast<GLFWDesktopWindow*>(glfwGetWindowUserPointer(w));
            if (!self || !self->events_.on_pointer_button) return;
            double xpos = 0.0, ypos = 0.0;
            glfwGetCursorPos(w, &xpos, &ypos);
            float mx = static_cast<float>(xpos) * (static_cast<float>(self->logical_w_) / std::max(1.0f, static_cast<float>(self->win_raw_w_)));
            float my = static_cast<float>(ypos) * (static_cast<float>(self->logical_h_) / std::max(1.0f, static_cast<float>(self->win_raw_h_)));
            self->events_.on_pointer_button(DesktopPointerEvent{
                .x = mx,
                .y = my,
                .button = button,
                .pressed = (action == GLFW_PRESS)
            });
        });

        glfwSetScrollCallback(win_, [](GLFWwindow* w, double xoff, double yoff) {
            auto* self = static_cast<GLFWDesktopWindow*>(glfwGetWindowUserPointer(w));
            if (self && self->events_.on_scroll) {
                self->events_.on_scroll(DesktopPointerEvent{
                    .scroll_dx = static_cast<float>(xoff),
                    .scroll_dy = static_cast<float>(yoff)
                });
            }
        });

        glfwSetKeyCallback(win_, [](GLFWwindow* w, int key, int scancode, int action, int mods) {
            auto* self = static_cast<GLFWDesktopWindow*>(glfwGetWindowUserPointer(w));
            if (!self) return;
            // Ensure Cmd+Q (macOS), Alt+F4 (Windows/Linux), and Escape (fullscreen exit) work cleanly
            if (action == GLFW_PRESS) {
                if (key == GLFW_KEY_ESCAPE) {
                    if (VideoPlayer::instance().is_fullscreen()) {
                        VideoPlayer::instance().set_fullscreen(false);
                        return;
                    }
                    if (self->mode_ != WindowMode::Windowed) {
                        (void)self->exit_fullscreen();
                        return;
                    }
                }
#if defined(__APPLE__)
                if (key == GLFW_KEY_Q && (mods & GLFW_MOD_SUPER)) {
                    glfwSetWindowShouldClose(w, GLFW_TRUE);
                    if (self->events_.on_close_requested) self->events_.on_close_requested();
                    return;
                }
#else
                if (key == GLFW_KEY_F4 && (mods & GLFW_MOD_ALT)) {
                    glfwSetWindowShouldClose(w, GLFW_TRUE);
                    if (self->events_.on_close_requested) self->events_.on_close_requested();
                    return;
                }
#endif
            }
            if (self->events_.on_key) {
                self->events_.on_key(DesktopKeyEvent{key, scancode, action, mods});
            }
        });

        glfwSetCharCallback(win_, [](GLFWwindow* w, unsigned int codepoint) {
            auto* self = static_cast<GLFWDesktopWindow*>(glfwGetWindowUserPointer(w));
            if (self && self->events_.on_char) {
                self->events_.on_char(static_cast<uint32_t>(codepoint));
            }
        });

        glfwSetDropCallback(win_, [](GLFWwindow*, int count, const char** paths) {
            if (count <= 0 || !paths) return;
            std::vector<std::string> files;
            files.reserve(static_cast<size_t>(count));
            for (int i = 0; i < count; ++i) {
                if (paths[i] && *paths[i]) files.emplace_back(paths[i]);
            }
            if (!files.empty()) {
                native::Share::dispatch_incoming_files(files);
            }
        });
    }

    GLFWwindow* win_ = nullptr;
    PlatformCapabilities caps_{};
    NativeWindow native_{};
    DesktopWindowEvents events_{};

    std::string title_;
    WindowState state_ = WindowState::Normal;
    WindowMode mode_ = WindowMode::Windowed;
    uint32_t logical_w_ = 1280;
    uint32_t logical_h_ = 800;
    uint32_t win_raw_w_ = 1280;
    uint32_t win_raw_h_ = 800;
    uint32_t fb_w_ = 1280;
    uint32_t fb_h_ = 800;
    uint32_t saved_w_ = 1280;
    uint32_t saved_h_ = 800;
    int32_t saved_x_ = 100;
    int32_t saved_y_ = 100;
    float scale_x_ = 1.0f;
    float scale_y_ = 1.0f;
    bool focused_ = false;
    bool visible_ = true;
    bool decorated_ = true;
    bool cursor_is_hand_ = false;
    GLFWcursor* hand_cursor_ = nullptr;
};

class GLFWDesktopPlatform final : public DesktopPlatform {
public:
    GLFWDesktopPlatform() = default;
    ~GLFWDesktopPlatform() override { shutdown(); }

    Status initialize() override {
        init_native_desktop_bridges();
        if (runtime_.is_initialized()) return Status::Ok();
        auto st = runtime_.initialize();
        if (!st.ok()) return st;
        caps_ = capabilities_for_platform(compile_time_platform(), detect_glfw_window_server());
        return Status::Ok();
    }

    void shutdown() override {
        runtime_.shutdown();
    }

    [[nodiscard]] bool is_initialized() const noexcept override {
        return runtime_.is_initialized();
    }

    [[nodiscard]] PlatformCapabilities capabilities() const noexcept override {
        if (runtime_.is_initialized()) return caps_;
        return capabilities_for_platform(compile_time_platform(), detect_native_window_server());
    }

    Result<std::unique_ptr<DesktopWindow>> create_window(const WindowConfig& config) override {
        if (!runtime_.is_initialized()) {
            return Err<std::unique_ptr<DesktopWindow>>(
                Status::Internal("GLFWDesktopPlatform::initialize() must be called first"));
        }
        glfwDefaultWindowHints();
        glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API); // Vulkan / Metal renders directly
        glfwWindowHint(GLFW_RESIZABLE, config.resizable ? GLFW_TRUE : GLFW_FALSE);
        glfwWindowHint(GLFW_DECORATED, config.decorated ? GLFW_TRUE : GLFW_FALSE);
        glfwWindowHint(GLFW_VISIBLE, config.visible ? GLFW_TRUE : GLFW_FALSE);
        glfwWindowHint(GLFW_SCALE_TO_MONITOR, GLFW_TRUE);
#if defined(__APPLE__)
        glfwWindowHint(GLFW_COCOA_RETINA_FRAMEBUFFER, GLFW_TRUE);
#endif

        GLFWwindow* raw = glfwCreateWindow(
            static_cast<int>(std::max<uint32_t>(1, config.width)),
            static_cast<int>(std::max<uint32_t>(1, config.height)),
            config.title.c_str(),
            nullptr,
            nullptr);
        if (!raw) {
            return Err<std::unique_ptr<DesktopWindow>>(Status::Internal("glfwCreateWindow failed"));
        }
        return std::unique_ptr<DesktopWindow>(std::make_unique<GLFWDesktopWindow>(raw, config, caps_));
    }

    [[nodiscard]] std::vector<MonitorInfo> monitors() const override {
        std::vector<MonitorInfo> out;
        if (!runtime_.is_initialized()) return out;
        int count = 0;
        GLFWmonitor** mons = glfwGetMonitors(&count);
        GLFWmonitor* primary = glfwGetPrimaryMonitor();
        if (!mons || count <= 0) return out;
        out.reserve(static_cast<size_t>(count));
        for (int i = 0; i < count; ++i) {
            out.push_back(query_monitor_info(mons[i], static_cast<uint32_t>(i), primary));
        }
        return out;
    }

    [[nodiscard]] std::optional<MonitorInfo> primary_monitor() const override {
        if (!runtime_.is_initialized()) return std::nullopt;
        GLFWmonitor* primary = glfwGetPrimaryMonitor();
        if (!primary) return std::nullopt;
        return query_monitor_info(primary, 0, primary);
    }

    void poll_events() override {
        if (runtime_.is_initialized()) glfwPollEvents();
    }

    void wait_events(double timeout_sec) override {
        if (!runtime_.is_initialized()) return;
        if (timeout_sec > 0.0) glfwWaitEventsTimeout(timeout_sec);
        else glfwWaitEvents();
    }

    void post_empty_event() override {
        if (runtime_.is_initialized()) glfwPostEmptyEvent();
    }

    Status create_vulkan_surface(const DesktopWindow& window, void* vk_instance, void* out_vk_surface) override {
#if defined(PIXELZERO_DESKTOP_VULKAN)
        if (!runtime_.is_initialized()) {
            return Status::Internal("GLFW is not initialized");
        }
        auto* raw_win = static_cast<GLFWwindow*>(window.native_window().backend_handle);
        if (!raw_win || !vk_instance || !out_vk_surface) {
            return Status::InvalidArgument("Invalid window/instance/surface pointer");
        }
        VkResult res = glfwCreateWindowSurface(
            static_cast<VkInstance>(vk_instance),
            raw_win,
            nullptr,
            static_cast<VkSurfaceKHR*>(out_vk_surface));
        if (res != VK_SUCCESS) {
            return Status::Internal("glfwCreateWindowSurface failed");
        }
        return Status::Ok();
#else
        (void)window; (void)vk_instance; (void)out_vk_surface;
        return Status::Unsupported("Vulkan surface creation is not enabled on this platform");
#endif
    }

    [[nodiscard]] std::vector<std::string> required_vulkan_instance_extensions() const override {
        std::vector<std::string> exts;
        if (!runtime_.is_initialized()) return exts;
        uint32_t count = 0;
        const char** names = glfwGetRequiredInstanceExtensions(&count);
        if (names && count > 0) {
            exts.reserve(count);
            for (uint32_t i = 0; i < count; ++i) {
                exts.emplace_back(names[i]);
            }
        }
        return exts;
    }

private:
    GLFWRuntime runtime_{};
    PlatformCapabilities caps_{};
};

} // namespace

// ---------------------------------------------------------------------------
// Centralized RAII GLFWRuntime
// ---------------------------------------------------------------------------
GLFWRuntime::~GLFWRuntime() {
    shutdown();
}

Status GLFWRuntime::initialize() {
    if (active_) return Status::Ok();
    std::lock_guard<std::mutex> lk(g_glfw_mutex);
    if (g_glfw_refcount == 0) {
#if defined(_WIN32)
        // Enable true Per-Monitor V2 DPI Awareness BEFORE glfwInit() so Windows DWM never bitmap-stretches our window!
        if (HMODULE u32 = GetModuleHandleW(L"user32.dll")) {
            using SetDpiCtxFn = BOOL(WINAPI*)(HANDLE);
            if (auto fn = reinterpret_cast<SetDpiCtxFn>(GetProcAddress(u32, "SetProcessDpiAwarenessContext"))) {
                fn(reinterpret_cast<HANDLE>(-4)); // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
            }
        }
#endif
#if defined(__linux__) && defined(GLFW_WAYLAND_LIBDECOR)
        // Avoid libdecor-gtk/Pango colliding with PixelZero's vendored FreeType/HarfBuzz symbols.
        glfwInitHint(GLFW_WAYLAND_LIBDECOR, GLFW_WAYLAND_DISABLE_LIBDECOR);
#endif
        if (glfwInit() != GLFW_TRUE) {
            return Status::Internal("glfwInit() failed (no display or GLFW backend unavailable)");
        }
    }
    ++g_glfw_refcount;
    active_ = true;
    return Status::Ok();
}

void GLFWRuntime::shutdown() {
    if (!active_) return;
    std::lock_guard<std::mutex> lk(g_glfw_mutex);
    active_ = false;
    if (g_glfw_refcount > 0) {
        --g_glfw_refcount;
        if (g_glfw_refcount == 0) {
            glfwTerminate();
        }
    }
}

uint32_t GLFWRuntime::active_ref_count() noexcept {
    std::lock_guard<std::mutex> lk(g_glfw_mutex);
    return g_glfw_refcount;
}

std::unique_ptr<DesktopPlatform> create_glfw_desktop_platform() {
    return std::make_unique<GLFWDesktopPlatform>();
}

namespace {
struct GlfwFactoryAutoReg {
    GlfwFactoryAutoReg() {
        register_desktop_platform_factory(&create_glfw_desktop_platform);
    }
};
static GlfwFactoryAutoReg g_glfw_factory_autoreg{};
} // namespace

} // namespace pixelzero::platform

#endif // PIXELZERO_HAS_GLFW
