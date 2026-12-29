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

#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <string>
#include <vector>

namespace pixelzero::platform {

namespace {

std::string sh_quote(const std::string& s) {
    std::string out = "'";
    for (char c : s) {
        if (c == '\'') out += "'\\''";
        else out.push_back(c);
    }
    out.push_back('\'');
    return out;
}

bool has_tool(const char* name) {
    std::string cmd = std::string("command -v ") + name + " >/dev/null 2>&1";
    return std::system(cmd.c_str()) == 0;
}

bool run_capture(const std::string& cmd, std::string& out) {
    FILE* p = popen(cmd.c_str(), "r");
    if (!p) return false;
    char buf[1024];
    out.clear();
    while (size_t n = std::fread(buf, 1, sizeof(buf), p)) {
        out.append(buf, n);
    }
    int rc = pclose(p);
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    return rc == 0;
}

void init_linux_native_bridges_once() {
    static bool done = false;
    if (done) return;
    done = true;

    native::UrlLauncher::set_handler([](const std::string& url) -> Status {
        if (url.empty()) return Status::InvalidArgument("Empty URL");
        std::string cmd = "xdg-open " + sh_quote(url) + " >/dev/null 2>&1 &";
        int rc = std::system(cmd.c_str());
        return rc == 0 ? Status::Ok() : Status::Internal("xdg-open failed");
    });

    native::Clipboard::set_backend({
        .set_text = [](const std::string& text) -> Status {
            glfwSetClipboardString(nullptr, text.c_str());
            return Status::Ok();
        },
        .get_text = []() -> Result<std::string> {
            const char* s = glfwGetClipboardString(nullptr);
            return s ? std::string(s) : std::string{};
        }
    });

    native::FilePicker::set_backend({
        .pick_files = [](const std::vector<native::FileFilter>&, bool allow_multiple) -> Result<std::vector<std::string>> {
            std::string raw;
            bool ok = false;
            if (has_tool("zenity")) {
                std::string cmd = "zenity --file-selection";
                if (allow_multiple) cmd += " --multiple --separator='\n'";
                cmd += " 2>/dev/null";
                ok = run_capture(cmd, raw);
            } else if (has_tool("kdialog")) {
                std::string cmd = allow_multiple
                    ? "kdialog --getopenfilename --multiple --separate-output 2>/dev/null"
                    : "kdialog --getopenfilename 2>/dev/null";
                ok = run_capture(cmd, raw);
            } else {
                return Err<std::vector<std::string>>(Status::Unsupported("Install zenity or kdialog for Linux file picker"));
            }
            if (!ok || raw.empty()) return Err<std::vector<std::string>>(Status::Cancelled("Cancelled"));
            std::vector<std::string> paths;
            std::istringstream iss(raw);
            std::string line;
            while (std::getline(iss, line)) {
                while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
                if (!line.empty()) paths.push_back(line);
            }
            if (paths.empty()) return Err<std::vector<std::string>>(Status::Cancelled("Cancelled"));
            return paths;
        },
        .save_file = [](const std::string& default_name, const std::vector<native::FileFilter>&) -> Result<std::string> {
            std::string raw;
            bool ok = false;
            if (has_tool("zenity")) {
                std::string cmd = "zenity --file-selection --save --confirm-overwrite";
                if (!default_name.empty()) cmd += " --filename=" + sh_quote(default_name);
                cmd += " 2>/dev/null";
                ok = run_capture(cmd, raw);
            } else if (has_tool("kdialog")) {
                std::string cmd = "kdialog --getsavefilename " + sh_quote(default_name.empty() ? "." : default_name) + " 2>/dev/null";
                ok = run_capture(cmd, raw);
            } else {
                return Err<std::string>(Status::Unsupported("Install zenity or kdialog for Linux save dialog"));
            }
            if (!ok || raw.empty()) return Err<std::string>(Status::Cancelled("Cancelled"));
            return raw;
        },
        .pick_directory = []() -> Result<std::string> {
            std::string raw;
            bool ok = false;
            if (has_tool("zenity")) {
                ok = run_capture("zenity --file-selection --directory 2>/dev/null", raw);
            } else if (has_tool("kdialog")) {
                ok = run_capture("kdialog --getexistingdirectory 2>/dev/null", raw);
            } else {
                return Err<std::string>(Status::Unsupported("Install zenity or kdialog for Linux folder picker"));
            }
            if (!ok || raw.empty()) return Err<std::string>(Status::Cancelled("Cancelled"));
            return raw;
        }
    });

    native::Notifications::set_backend({
        .show = [](const native::LocalNotification& n) -> Status {
            if (!has_tool("notify-send")) return Status::Unsupported("notify-send not installed");
            std::string cmd = "notify-send " + sh_quote(n.title.empty() ? "Notification" : n.title) +
                              " " + sh_quote(n.body) + " >/dev/null 2>&1 &";
            return std::system(cmd.c_str()) == 0 ? Status::Ok() : Status::Internal("notify-send failed");
        }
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
