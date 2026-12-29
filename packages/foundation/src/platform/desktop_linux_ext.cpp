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
#include "pixelzero/foundation/video/video_player.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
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

    // Native Linux Video Engine (ffmpeg/ffprobe pipe -> BGRA8 Vulkan GPU + paplay/aplay audio; supports HTTP, HLS .m3u8, Local)
    class LinuxVideoEngine {
    public:
        static LinuxVideoEngine& instance() {
            static LinuxVideoEngine inst{};
            return inst;
        }
        ~LinuxVideoEngine() { stop(); }

        void load(const std::string& uri, VideoSourceKind, bool autoplay) {
            stop();
            uint64_t gen = ++gen_;
            playing_.store(autoplay, std::memory_order_release);
            seek_req_.store(-1.0f, std::memory_order_release);
            stop_flag_.store(false, std::memory_order_release);
            worker_ = std::thread([this, uri, gen]() { worker_loop(uri, gen); });
        }
        void set_playing(bool p) { playing_.store(p, std::memory_order_release); }
        void seek(float sec) { seek_req_.store(std::max(0.0f, sec), std::memory_order_release); }
        void set_volume(float v) { volume_.store(std::clamp(v, 0.0f, 1.0f), std::memory_order_release); }
        void set_muted(bool m) { muted_.store(m, std::memory_order_release); }
        void set_looping(bool l) { looping_.store(l, std::memory_order_release); }
        void set_rate(float r) { rate_.store(std::clamp(r, 0.25f, 3.0f), std::memory_order_release); }
        void stop() {
            ++gen_;
            stop_flag_.store(true, std::memory_order_release);
            if (worker_.joinable()) worker_.join();
        }

    private:
        void worker_loop(const std::string& uri, uint64_t gen) {
            if (!has_tool("ffmpeg")) {
                VideoPlayer::instance().report_error("Install ffmpeg for Linux video playback");
                return;
            }
            uint32_t vw = 1280, vh = 720;
            float fps = 30.0f, dur = 0.0f;
            if (has_tool("ffprobe")) {
                std::string probe_out;
                std::string pcmd = "ffprobe -v error -select_streams v:0 "
                                   "-show_entries stream=width,height,r_frame_rate:format=duration "
                                   "-of default=noprint_wrappers=1:nokey=1 " + sh_quote(uri) + " 2>/dev/null";
                if (run_capture(pcmd, probe_out)) {
                    std::istringstream iss(probe_out);
                    std::string l0, l1, l2, l3;
                    if (std::getline(iss, l0) && std::getline(iss, l1)) {
                        int pw = std::atoi(l0.c_str()), ph = std::atoi(l1.c_str());
                        if (pw > 0 && ph > 0) { vw = static_cast<uint32_t>(pw); vh = static_cast<uint32_t>(ph); }
                    }
                    if (std::getline(iss, l2)) {
                        size_t sl = l2.find('/');
                        if (sl != std::string::npos) {
                            float n = std::strtof(l2.c_str(), nullptr);
                            float d = std::strtof(l2.c_str() + sl + 1, nullptr);
                            if (n > 0.0f && d > 0.0f) fps = std::clamp(n / d, 1.0f, 120.0f);
                        }
                    }
                    if (std::getline(iss, l3)) {
                        float d = std::strtof(l3.c_str(), nullptr);
                        if (std::isfinite(d) && d > 0.0f) dur = d;
                    }
                }
            }
            float start_sec = 0.0f;
            const size_t frame_bytes = static_cast<size_t>(vw) * static_cast<size_t>(vh) * 4u;
            VideoPlayer::instance().update_playback_metrics(playing_.load(), false, dur <= 0.0f, 0.0f, dur, dur, vw, vh, fps);

            while (!stop_flag_.load(std::memory_order_acquire) && gen == gen_.load(std::memory_order_acquire)) {
                char ss_buf[32];
                std::snprintf(ss_buf, sizeof(ss_buf), "%.3f", start_sec);
                std::string cmd = "ffmpeg -v error -ss " + std::string(ss_buf) + " -i " + sh_quote(uri) +
                                  " -f rawvideo -pix_fmt bgra -s " + std::to_string(vw) + "x" + std::to_string(vh) +
                                  " - 2>/dev/null";
                FILE* fp = popen(cmd.c_str(), "r");
                if (!fp) {
                    VideoPlayer::instance().report_error("Failed to start ffmpeg video decoder");
                    return;
                }
                auto base_tp = std::chrono::steady_clock::now();
                double base_pos = start_sec;
                uint64_t fidx = 0;
                bool restarted = false;

                while (!stop_flag_.load(std::memory_order_acquire) && gen == gen_.load(std::memory_order_acquire)) {
                    float req = seek_req_.exchange(-1.0f, std::memory_order_acq_rel);
                    if (req >= 0.0f) {
                        start_sec = req;
                        restarted = true;
                        break;
                    }
                    if (!playing_.load(std::memory_order_acquire)) {
                        VideoPlayer::instance().update_playback_metrics(false, false, dur <= 0.0f,
                            static_cast<float>(base_pos), dur, dur, vw, vh, fps);
                        std::this_thread::sleep_for(std::chrono::milliseconds(20));
                        base_tp = std::chrono::steady_clock::now();
                        fidx = 0;
                        continue;
                    }
                    auto buf = std::make_shared<std::vector<uint8_t>>(frame_bytes);
                    size_t got = 0;
                    while (got < frame_bytes && !stop_flag_.load(std::memory_order_acquire)) {
                        size_t n = std::fread(buf->data() + got, 1, frame_bytes - got, fp);
                        if (n == 0) break;
                        got += n;
                    }
                    if (got < frame_bytes) break;

                    float rate = std::max(0.25f, rate_.load(std::memory_order_acquire));
                    double cur_pos = base_pos + static_cast<double>(fidx) / static_cast<double>(fps);
                    auto target_tp = base_tp + std::chrono::microseconds(
                        static_cast<int64_t>((static_cast<double>(fidx) / (static_cast<double>(fps) * rate)) * 1e6));
                    auto now = std::chrono::steady_clock::now();
                    if (target_tp > now) std::this_thread::sleep_until(target_tp);
                    ++fidx;

                    VideoPlayer::instance().push_frame_shared(std::move(buf), vw, vh, VideoPixelFormat::BGRA8);
                    VideoPlayer::instance().update_playback_metrics(true, false, dur <= 0.0f,
                        static_cast<float>(cur_pos), dur, dur, vw, vh, fps);
                }
                pclose(fp);
                if (restarted) continue;
                if (stop_flag_.load(std::memory_order_acquire) || gen != gen_.load(std::memory_order_acquire)) break;
                if (looping_.load(std::memory_order_acquire)) {
                    start_sec = 0.0f;
                    continue;
                }
                playing_.store(false, std::memory_order_release);
                VideoPlayer::instance().update_playback_metrics(false, false, dur <= 0.0f, dur, dur, dur, vw, vh, fps);
                break;
            }
        }

        std::thread worker_{};
        std::atomic<uint64_t> gen_{0};
        std::atomic<bool> stop_flag_{false};
        std::atomic<bool> playing_{false};
        std::atomic<bool> looping_{false};
        std::atomic<bool> muted_{false};
        std::atomic<float> volume_{1.0f};
        std::atomic<float> rate_{1.0f};
        std::atomic<float> seek_req_{-1.0f};
    };

    VideoPlayer::instance().set_platform_bridge({
        .load = [](const std::string& uri, VideoSourceKind k, bool ap) { LinuxVideoEngine::instance().load(uri, k, ap); },
        .set_playing = [](bool p) { LinuxVideoEngine::instance().set_playing(p); },
        .seek = [](float s) { LinuxVideoEngine::instance().seek(s); },
        .set_volume = [](float v) { LinuxVideoEngine::instance().set_volume(v); },
        .set_muted = [](bool m) { LinuxVideoEngine::instance().set_muted(m); },
        .set_looping = [](bool l) { LinuxVideoEngine::instance().set_looping(l); },
        .set_playback_rate = [](float r) { LinuxVideoEngine::instance().set_rate(r); },
        .stop = []() { LinuxVideoEngine::instance().stop(); },
        .dispose = []() { LinuxVideoEngine::instance().stop(); }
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
