#include "pixelzero/foundation/platform/desktop_platform.hpp"

#if defined(__linux__) && !defined(__ANDROID__) && defined(PIXELZERO_HAS_GLFW)

#define GLFW_INCLUDE_NONE
#if defined(PIXELZERO_LINUX_X11)
#  define GLFW_EXPOSE_NATIVE_X11
#endif
#if defined(PIXELZERO_LINUX_WAYLAND)
#  define GLFW_EXPOSE_NATIVE_WAYLAND
#endif
#include <GLFW/glfw3.h>
#include <GLFW/glfw3native.h>

#include "pixelzero/foundation/platform/native_modules.hpp"

#include <cstdlib>
#include <string>

namespace pixelzero::platform {

namespace {
void init_linux_native_bridges_once() {
    static bool done = false;
    if (done) return;
    done = true;

    native::UrlLauncher::set_handler([](const std::string& url) -> Status {
        if (url.empty()) return Status::InvalidArgument("Empty URL");
        std::string cmd = "xdg-open '" + url + "' >/dev/null 2>&1 &";
        int rc = std::system(cmd.c_str());
        return rc == 0 ? Status::Ok() : Status::Internal("xdg-open failed");
    });
}
} // namespace

WindowServerKind detect_native_window_server() {
    if (const char* xdg = std::getenv("XDG_SESSION_TYPE"); xdg && std::string(xdg) == "wayland") {
        return WindowServerKind::Wayland;
    }
    if (const char* wd = std::getenv("WAYLAND_DISPLAY"); wd && *wd) {
        return WindowServerKind::Wayland;
    }
    return WindowServerKind::X11;
}

void init_native_desktop_bridges() {
    init_linux_native_bridges_once();
}

NativeWindow extract_native_window_handle(GLFWwindow* win) {
    init_linux_native_bridges_once();
    NativeWindow nw{};
    if (!win) return nw;
    nw.backend_handle = static_cast<void*>(win);

#if defined(GLFW_PLATFORM_WAYLAND)
    int plat = glfwGetPlatform();
    if (plat == GLFW_PLATFORM_WAYLAND) {
        nw.type = NativeWindowHandleType::Wayland;
#  if defined(GLFW_EXPOSE_NATIVE_WAYLAND)
        nw.native_display = static_cast<void*>(glfwGetWaylandDisplay());
        nw.native_window = static_cast<void*>(glfwGetWaylandWindow(win));
#  endif
        return nw;
    }
#endif

    nw.type = NativeWindowHandleType::X11;
#if defined(GLFW_EXPOSE_NATIVE_X11)
    nw.native_display = static_cast<void*>(glfwGetX11Display());
    nw.native_window = reinterpret_cast<void*>(static_cast<uintptr_t>(glfwGetX11Window(win)));
#endif
    return nw;
}

void apply_native_window_decorations(GLFWwindow*, bool) {
    // Compositor/window manager handles native decorations on X11/Wayland
}

Status start_native_window_drag(GLFWwindow*) {
    return Status::Unsupported("Native window drag is compositor-managed on Linux");
}

} // namespace pixelzero::platform

#endif // __linux__ && !__ANDROID__ && PIXELZERO_HAS_GLFW
