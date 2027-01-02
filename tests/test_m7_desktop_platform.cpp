#include "pixelzero/foundation/audio/audio_player.hpp"
#include "pixelzero/foundation/assets/cache_manager.hpp"
#include "pixelzero/foundation/app.hpp"
#include "pixelzero/foundation/platform/desktop_platform.hpp"
#include "pixelzero/foundation/platform/native_modules.hpp"
#include "pixelzero/foundation/platform/platform_capabilities.hpp"
#include "pixelzero/foundation/ui/ime.hpp"
#include "pixelzero/foundation/ui/widgets.hpp"

#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#define PZ_CHECK(expr)                                                                         \
    do {                                                                                       \
        if (!(expr)) {                                                                         \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << ": " << #expr << "\n";    \
            std::exit(1);                                                                      \
        }                                                                                      \
    } while (0)
#ifdef assert
#  undef assert
#endif
#define assert(expr) PZ_CHECK(expr)

using namespace pixelzero;
using namespace pixelzero::platform;

namespace {

// ---------------------------------------------------------------------------
// Mock DesktopWindow, DesktopPlatform & DesktopRendererSurface (No GPU needed)
// ---------------------------------------------------------------------------
struct LifecycleTrace {
    std::vector<std::string> events;
};

class MockDesktopWindow final : public DesktopWindow {
public:
    MockDesktopWindow(const WindowConfig& cfg, PlatformCapabilities caps, std::shared_ptr<LifecycleTrace> trace)
        : caps_(caps),
          trace_(std::move(trace)),
          title_(cfg.title),
          logical_w_(cfg.width),
          logical_h_(cfg.height),
          fb_w_(cfg.width * 2),
          fb_h_(cfg.height * 2),
          saved_w_(cfg.width),
          saved_h_(cfg.height),
          min_w_(cfg.min_width),
          min_h_(cfg.min_height),
          max_w_(cfg.max_width),
          max_h_(cfg.max_height),
          visible_(cfg.visible),
          mode_(cfg.mode),
          state_(cfg.mode == WindowMode::Windowed ? WindowState::Normal : WindowState::Fullscreen) {
        if (trace_) trace_->events.push_back("window_create");
        native_.type = (caps.window_server == WindowServerKind::Cocoa)
            ? NativeWindowHandleType::Cocoa
            : (caps.window_server == WindowServerKind::Wayland ? NativeWindowHandleType::Wayland : NativeWindowHandleType::Win32);
        native_.native_window = reinterpret_cast<void*>(0x1234);
    }

    ~MockDesktopWindow() override {
        if (trace_) trace_->events.push_back("window_destroy");
    }

    Status set_title(const std::string& t) override { title_ = t; return Status::Ok(); }
    [[nodiscard]] std::string title() const override { return title_; }

    Status resize(uint32_t w, uint32_t h) override {
        if (w == 0 || h == 0) return Status::InvalidArgument("Zero dimension");
        if (min_w_ > 0 && w < min_w_) w = min_w_;
        if (min_h_ > 0 && h < min_h_) h = min_h_;
        if (max_w_ > 0 && w > max_w_) w = max_w_;
        if (max_h_ > 0 && h > max_h_) h = max_h_;
        logical_w_ = w;
        logical_h_ = h;
        fb_w_ = static_cast<uint32_t>(w * scale_x_);
        fb_h_ = static_cast<uint32_t>(h * scale_y_);
        if (events_.on_resize) events_.on_resize(logical_w_, logical_h_);
        if (events_.on_framebuffer_resize) events_.on_framebuffer_resize(fb_w_, fb_h_);
        return Status::Ok();
    }

    Status set_size_limits(uint32_t min_w, uint32_t min_h, uint32_t max_w, uint32_t max_h) override {
        if (max_w > 0 && min_w > max_w) return Status::InvalidArgument("min_w > max_w");
        if (max_h > 0 && min_h > max_h) return Status::InvalidArgument("min_h > max_h");
        min_w_ = min_w; min_h_ = min_h; max_w_ = max_w; max_h_ = max_h;
        return Status::Ok();
    }

    Status minimize() override {
        state_ = WindowState::Minimized;
        fb_w_ = 0; fb_h_ = 0;
        if (events_.on_state_changed) events_.on_state_changed(state_);
        if (events_.on_framebuffer_resize) events_.on_framebuffer_resize(0, 0);
        return Status::Ok();
    }

    Status maximize() override {
        if (mode_ != WindowMode::Windowed) (void)exit_fullscreen();
        state_ = WindowState::Maximized;
        if (events_.on_state_changed) events_.on_state_changed(state_);
        return Status::Ok();
    }

    Status restore() override {
        if (mode_ != WindowMode::Windowed) return exit_fullscreen();
        state_ = WindowState::Normal;
        fb_w_ = static_cast<uint32_t>(logical_w_ * scale_x_);
        fb_h_ = static_cast<uint32_t>(logical_h_ * scale_y_);
        if (events_.on_state_changed) events_.on_state_changed(state_);
        if (events_.on_framebuffer_resize) events_.on_framebuffer_resize(fb_w_, fb_h_);
        return Status::Ok();
    }

    Status set_fullscreen(WindowMode m, uint32_t = 0) override {
        if (m == WindowMode::Windowed) return exit_fullscreen();
        if (mode_ == WindowMode::Windowed) { saved_w_ = logical_w_; saved_h_ = logical_h_; }
        mode_ = m;
        state_ = WindowState::Fullscreen;
        if (events_.on_state_changed) events_.on_state_changed(state_);
        return Status::Ok();
    }

    Status exit_fullscreen() override {
        mode_ = WindowMode::Windowed;
        state_ = WindowState::Normal;
        logical_w_ = saved_w_;
        logical_h_ = saved_h_;
        fb_w_ = static_cast<uint32_t>(logical_w_ * scale_x_);
        fb_h_ = static_cast<uint32_t>(logical_h_ * scale_y_);
        if (events_.on_state_changed) events_.on_state_changed(state_);
        return Status::Ok();
    }

    Status set_position(int32_t x, int32_t y) override {
        if (!caps_.supports_window_positioning) {
            return Status::Unsupported("Wayland forbids positioning");
        }
        x_ = x; y_ = y;
        return Status::Ok();
    }

    [[nodiscard]] Result<std::pair<int32_t, int32_t>> position() const override {
        if (!caps_.supports_window_positioning) {
            return Err<std::pair<int32_t, int32_t>>(Status::Unsupported("Wayland forbids positioning"));
        }
        return std::pair<int32_t, int32_t>{x_, y_};
    }

    Status show() override {
        visible_ = true;
        if (events_.on_visibility_changed) events_.on_visibility_changed(true);
        return Status::Ok();
    }
    Status hide() override {
        visible_ = false;
        if (events_.on_visibility_changed) events_.on_visibility_changed(false);
        return Status::Ok();
    }
    Status focus() override {
        focused_ = true;
        if (events_.on_focus) events_.on_focus(true);
        return Status::Ok();
    }
    void set_focused_for_test(bool f) {
        focused_ = f;
        if (events_.on_focus) events_.on_focus(f);
    }
    void simulate_framebuffer_resize(uint32_t w, uint32_t h) {
        fb_w_ = w; fb_h_ = h;
        if (events_.on_framebuffer_resize) events_.on_framebuffer_resize(w, h);
    }
    void simulate_char(uint32_t cp) {
        if (events_.on_char) events_.on_char(cp);
    }
    void simulate_key(int32_t key, int32_t action) {
        if (events_.on_key) events_.on_key(DesktopKeyEvent{key, 0, action, 0});
    }

    void request_close() override {
        close_requested_ = true;
        if (events_.on_close_requested) events_.on_close_requested();
    }
    void cancel_close() override { close_requested_ = false; }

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
    [[nodiscard]] bool should_close() const noexcept override { return close_requested_; }
    [[nodiscard]] NativeWindow native_window() const noexcept override { return native_; }
    void set_events(DesktopWindowEvents ev) override { events_ = std::move(ev); }

private:
    PlatformCapabilities caps_{};
    std::shared_ptr<LifecycleTrace> trace_;
    NativeWindow native_{};
    DesktopWindowEvents events_{};
    std::string title_;
    uint32_t logical_w_, logical_h_, fb_w_, fb_h_, saved_w_, saved_h_;
    uint32_t min_w_, min_h_, max_w_, max_h_;
    int32_t x_ = 100, y_ = 100;
    float scale_x_ = 2.0f, scale_y_ = 2.0f;
    bool focused_ = true, visible_ = true, close_requested_ = false;
    WindowMode mode_;
    WindowState state_;
};

class MockDesktopPlatform final : public DesktopPlatform {
public:
    MockDesktopPlatform(TargetPlatform plat, WindowServerKind ws, std::shared_ptr<LifecycleTrace> trace)
        : caps_(capabilities_for_platform(plat, ws)), trace_(std::move(trace)) {}

    Status initialize() override {
        initialized_ = true;
        ++init_count;
        if (trace_) trace_->events.push_back("platform_init");
        return Status::Ok();
    }
    void shutdown() override {
        if (!initialized_) return;
        initialized_ = false;
        ++shutdown_count;
        if (trace_) trace_->events.push_back("platform_shutdown");
    }
    [[nodiscard]] bool is_initialized() const noexcept override { return initialized_; }
    [[nodiscard]] PlatformCapabilities capabilities() const noexcept override { return caps_; }

    Result<std::unique_ptr<DesktopWindow>> create_window(const WindowConfig& cfg) override {
        if (!initialized_) return Err<std::unique_ptr<DesktopWindow>>(Status::Internal("Not init"));
        auto w = std::make_unique<MockDesktopWindow>(cfg, caps_, trace_);
        last_window = w.get();
        return std::unique_ptr<DesktopWindow>(std::move(w));
    }

    [[nodiscard]] std::vector<MonitorInfo> monitors() const override {
        return {MonitorInfo{.id = 0, .name = "Primary", .width = 2560, .height = 1440, .content_scale_x = 2.0f, .content_scale_y = 2.0f, .refresh_rate_hz = 120, .is_primary = true}};
    }
    [[nodiscard]] std::optional<MonitorInfo> primary_monitor() const override { return monitors().front(); }
    void poll_events() override { ++poll_count; }
    void wait_events(double) override { ++wait_count; }
    void post_empty_event() override {}
    Status create_vulkan_surface(const DesktopWindow&, void*, void*) override { return Status::Ok(); }
    [[nodiscard]] std::vector<std::string> required_vulkan_instance_extensions() const override { return {"VK_KHR_surface"}; }

    int init_count = 0;
    int shutdown_count = 0;
    int poll_count = 0;
    int wait_count = 0;
    MockDesktopWindow* last_window = nullptr;

private:
    PlatformCapabilities caps_{};
    std::shared_ptr<LifecycleTrace> trace_;
    bool initialized_ = false;
};

class MockRendererSurface final : public IRenderer {
public:
    MockRendererSurface(RendererBackendKind kind, std::shared_ptr<LifecycleTrace> trace)
        : kind_(kind), trace_(std::move(trace)) {}

    [[nodiscard]] RendererType type() const noexcept override {
        return (kind_ == RendererBackendKind::Metal) ? RendererType::MetalDesktop : RendererType::VulkanDesktop;
    }
    [[nodiscard]] std::string_view name() const noexcept override { return "MockRenderer"; }
    Status initialize(const SurfaceHandle& s) override {
        ready_ = (s.width > 0 && s.height > 0);
        last_w = s.width;
        last_h = s.height;
        last_dpr = s.dpr;
        if (ready_ && trace_) trace_->events.push_back("renderer_init");
        return Status::Ok();
    }
    Status resize(uint32_t w, uint32_t h, float dpr) override {
        last_w = w; last_h = h; last_dpr = dpr;
        ++resize_count;
        return Status::Ok();
    }
    Status configure_pacing(const FramePacer& pacer) override {
        configured_hz = pacer.is_display_link_paused() ? 0 : pacer.target_hz();
        return Status::Ok();
    }
    Result<RenderFrameStats> render_frame(const FrameSnapshot& snap) override {
        assert(last_w > 0 && last_h > 0 && "Must never render into 0x0 framebuffer");
        ++render_count;
        RenderFrameStats stats{};
        stats.frame_index = snap.frame_index;
        stats.draw_calls = 1;
        return stats;
    }
    void shutdown() override {
        if (!ready_) return;
        ready_ = false;
        if (trace_) trace_->events.push_back("renderer_shutdown");
    }
    [[nodiscard]] bool is_ready() const noexcept override { return ready_; }

    uint32_t last_w = 0, last_h = 0;
    float last_dpr = 1.0f;
    uint32_t configured_hz = 0;
    int resize_count = 0;
    int render_count = 0;

private:
    RendererBackendKind kind_;
    std::shared_ptr<LifecycleTrace> trace_;
    bool ready_ = false;
};

// ---------------------------------------------------------------------------
// 1. Platform Abstraction & MediaQuery Tests
// ---------------------------------------------------------------------------
void test_platform_capabilities_and_mobile_unsupported() {
    auto win = capabilities_for_platform(TargetPlatform::Windows);
    assert(win.is_desktop && !win.is_mobile);
    assert(win.default_renderer == RendererBackendKind::Vulkan);
    assert(win.window_server == WindowServerKind::Win32);
    assert(win.supports_window_management && win.supports_window_positioning);

    auto mac = capabilities_for_platform(TargetPlatform::MacOS);
    assert(mac.is_desktop && mac.default_renderer == RendererBackendKind::Metal);
    assert(mac.window_server == WindowServerKind::Cocoa);

    auto lin_x11 = capabilities_for_platform(TargetPlatform::Linux, WindowServerKind::X11);
    assert(lin_x11.is_desktop && lin_x11.default_renderer == RendererBackendKind::Vulkan);
    assert(lin_x11.supports_window_positioning);

    auto lin_wl = capabilities_for_platform(TargetPlatform::Linux, WindowServerKind::Wayland);
    assert(lin_wl.is_desktop && !lin_wl.supports_window_positioning);

    // Mobile targets MUST report desktop functionality as unsupported and never invoke desktop code
    for (auto mob_p : {TargetPlatform::Android, TargetPlatform::IOS}) {
        MobileUnsupportedDesktopPlatform mob(mob_p);
        auto mcaps = mob.capabilities();
        assert(mcaps.is_mobile && !mcaps.is_desktop);
        assert(!mcaps.supports_window_management);
        assert(mob.initialize().domain == ErrorDomain::Unsupported);
        assert(!mob.is_initialized());
        auto wres = mob.create_window(WindowConfig{});
        assert(!wres.has_value() && wres.error().domain == ErrorDomain::Unsupported);
        assert(mob.monitors().empty());
        assert(!mob.primary_monitor().has_value());
        mob.poll_events();
        mob.wait_events(0.01);
        mob.shutdown();
    }

    // MediaQuery responsive breakpoints (Phone, Tablet, Desktop)
    MediaQuery::update(390.0f, 844.0f, 3.0f, TargetPlatform::Android);
    assert(MediaQuery::is_mobile() && !MediaQuery::is_tablet() && !MediaQuery::is_desktop());
    assert(MediaQuery::is_compact() && MediaQuery::responsive_columns(2, 3, 4) == 2);

    MediaQuery::update(820.0f, 1180.0f, 2.0f, TargetPlatform::IOS);
    assert(MediaQuery::is_mobile() && MediaQuery::is_tablet() && MediaQuery::is_medium());
    assert(MediaQuery::responsive_columns(2, 3, 4) == 3);

    MediaQuery::update(1440.0f, 900.0f, 2.0f, TargetPlatform::MacOS, 2880.0f, 1800.0f);
    assert(MediaQuery::is_desktop() && MediaQuery::is_expanded() && MediaQuery::is_landscape());
    assert(MediaQuery::responsive_columns(2, 3, 4) == 4);
    assert(MediaQuery::of().framebuffer_width == 2880.0f);
}

// ---------------------------------------------------------------------------
// 2. Window Management & State Independence Tests
// ---------------------------------------------------------------------------
void test_window_state_transitions_and_wayland() {
    auto trace = std::make_shared<LifecycleTrace>();
    MockDesktopPlatform plat(TargetPlatform::Linux, WindowServerKind::Wayland, trace);
    assert(plat.initialize().ok());

    WindowConfig cfg{.title = "Pixel0", .width = 1000, .height = 700, .min_width = 400, .min_height = 300, .max_width = 1600, .max_height = 1200};
    auto wres = plat.create_window(cfg);
    assert(wres.has_value());
    auto* win = static_cast<MockDesktopWindow*>(wres.value().get());

    // Title & size limits clamping
    assert(win->set_title("Updated Title").ok());
    assert(win->title() == "Updated Title");
    assert(win->set_size_limits(900, 300, 400, 1200).domain == ErrorDomain::InvalidArgument);
    assert(win->resize(200, 100).ok());
    assert(win->logical_width() == 400 && win->logical_height() == 300); // clamped to min
    assert(win->resize(2000, 1500).ok());
    assert(win->logical_width() == 1600 && win->logical_height() == 1200); // clamped to max

    // Wayland gracefully rejects positioning
    assert(win->set_position(50, 50).domain == ErrorDomain::Unsupported);
    assert(!win->position().has_value() && win->position().error().domain == ErrorDomain::Unsupported);

    // State independence from focus
    assert(win->maximize().ok() && win->is_maximized());
    win->set_focused_for_test(false);
    assert(!win->is_focused() && win->is_maximized()); // focus change did NOT clobber maximized state!
    assert(win->minimize().ok() && win->is_minimized());
    assert(win->restore().ok() && win->state() == WindowState::Normal);

    // Fullscreen transitions & restored windowed dimensions
    assert(win->resize(1024, 640).ok());
    assert(win->set_fullscreen(WindowMode::BorderlessFullscreen).ok());
    assert(win->is_fullscreen() && win->mode() == WindowMode::BorderlessFullscreen);
    assert(win->set_fullscreen(WindowMode::ExclusiveFullscreen).ok());
    assert(win->is_fullscreen() && win->mode() == WindowMode::ExclusiveFullscreen);
    assert(win->exit_fullscreen().ok());
    assert(win->mode() == WindowMode::Windowed && win->logical_width() == 1024 && win->logical_height() == 640);

    // Close request & cancel
    assert(!win->should_close());
    win->request_close();
    assert(win->should_close());
    win->cancel_close();
    assert(!win->should_close());
}

// ---------------------------------------------------------------------------
// 3. Application Lifecycle, Minimized Suspension & Renderer Integration Tests
// ---------------------------------------------------------------------------
void test_desktop_application_lifecycle_and_renderer() {
    auto trace = std::make_shared<LifecycleTrace>();
    auto plat = std::make_unique<MockDesktopPlatform>(TargetPlatform::Windows, WindowServerKind::Win32, trace);
    auto* plat_raw = plat.get();
    auto rend = std::make_unique<MockRendererSurface>(RendererBackendKind::Vulkan, trace);
    auto* rend_raw = rend.get();

    App app;
    app.name("TestDesk").root([]() {
        return Center(Text("Hello Desktop"));
    });

    DesktopApplication desk(std::move(plat), std::move(rend));
    assert(desk.initialize(app, WindowConfig{.width = 1280, .height = 720}).ok());
    assert(desk.is_running() && !desk.is_render_suspended());
    assert(rend_raw->type() == RendererType::VulkanDesktop);
    assert(rend_raw->is_ready() && rend_raw->last_w == 2560 && rend_raw->last_h == 1440);

    // Normal frame renders
    assert(desk.step(0.016f));
    assert(desk.rendered_frames() == 1 && rend_raw->render_count == 1);

    // Minimizing suspends rendering & uses wait_events
    auto* win = plat_raw->last_window;
    assert(win->minimize().ok());
    assert(desk.is_render_suspended());
    assert(desk.step(0.016f));
    assert(desk.skipped_minimized_frames() == 1);
    assert(desk.rendered_frames() == 1 && rend_raw->render_count == 1); // no GPU render while minimized!
    assert(plat_raw->wait_count >= 1);

    // Zero-sized framebuffer never invokes render_snapshot
    win->simulate_framebuffer_resize(0, 0);
    assert(desk.step(0.016f));
    assert(rend_raw->render_count == 1);

    // Restoring resumes rendering & resizes swapchain
    assert(win->restore().ok());
    assert(win->resize(1400, 900).ok());
    assert(desk.step(0.016f));
    assert(!desk.is_render_suspended());
    assert(rend_raw->last_w == 2800 && rend_raw->last_h == 1800);
    assert(desk.rendered_frames() == 2 && rend_raw->render_count == 2);

    // Desktop keyboard & char event dispatch into SoftKeyboard
    std::string typed;
    SoftKeyboard::focus("desk_field", "", [&](const std::string& v) { typed = v; });
    win->simulate_char('H');
    win->simulate_char('i');
    assert(typed == "Hi");
    win->simulate_key(259 /* Backspace */, 1);
    assert(typed == "H");
    SoftKeyboard::unfocus();

    // Close request ends loop cleanly & strict teardown order: renderer -> window -> platform
    win->request_close();
    assert(!desk.step(0.016f));
    desk.shutdown();
    desk.shutdown(); // idempotent second shutdown!

    assert(trace->events.size() >= 6);
    assert(trace->events[0] == "platform_init");
    assert(trace->events[1] == "window_create");
    assert(trace->events[2] == "renderer_init");
    // Last 3 teardown events must be strictly ordered:
    size_t n = trace->events.size();
    assert(trace->events[n - 3] == "renderer_shutdown");
    assert(trace->events[n - 2] == "window_destroy");
    assert(trace->events[n - 1] == "platform_shutdown");
}

// ---------------------------------------------------------------------------
// 4. Optional Live GLFW Integration Test (skipped safely in headless CI)
// ---------------------------------------------------------------------------
void test_live_glfw_integration_if_available() {
#if defined(PIXELZERO_HAS_GLFW)
    GLFWRuntime rt1, rt2;
    auto st = rt1.initialize();
    if (!st.ok()) {
        std::cout << "[M7] Skipping live GLFW window integration (no desktop display: " << st.message << ")\n";
        return;
    }
    assert(GLFWRuntime::active_ref_count() == 1);
    assert(rt2.initialize().ok());
    assert(GLFWRuntime::active_ref_count() == 2);

    auto plat = create_default_desktop_platform();
    assert(plat && plat->capabilities().is_desktop);
    assert(plat->initialize().ok());

    auto wres = plat->create_window(WindowConfig{
        .title = "Pixel0 GLFW Test",
        .width = 640,
        .height = 480,
        .visible = false // Hidden window for clean non-intrusive CI testing!
    });
    assert(wres.has_value());
    auto& win = *wres.value();
    assert(win.native_window().is_valid());
    assert(win.set_title("Pixel0 GLFW Renamed").ok());
    assert(win.title() == "Pixel0 GLFW Renamed");
    assert(win.resize(800, 600).ok());
    assert(win.set_size_limits(320, 240, 1920, 1080).ok());
    assert(win.content_scale_x() > 0.0f && win.content_scale_y() > 0.0f);
    plat->poll_events();

    wres.value().reset();
    plat->shutdown();
    rt2.shutdown();
    assert(GLFWRuntime::active_ref_count() == 1);
    rt1.shutdown();
    assert(GLFWRuntime::active_ref_count() == 0);
    std::cout << "[M7] Live GLFW window integration PASSED\n";
#endif
}

} // namespace

void test_essential_native_modules() {
    using namespace pixelzero::native;

    // 1. Device capabilities gracefully report Unsupported when no hardware backend is registered
    assert(Camera::take_photo().error().domain == ErrorDomain::Unsupported);
    assert(Microphone::start_recording("out.m4a").domain == ErrorDomain::Unsupported);
    assert(Location::current_position().error().domain == ErrorDomain::Unsupported);
    assert(Notifications::show(LocalNotification{.id = "1", .title = "Hi"}).domain == ErrorDomain::Unsupported);
    assert(Vibration::haptic(HapticStyle::Medium).domain == ErrorDomain::Unsupported);
    assert(Sensors::watch_accelerometer([](const Vec3Sample&) {}).domain == ErrorDomain::Unsupported);

    // 2. Storage & Files (FileSystem + Preferences)
    std::string test_dir = FileSystem::temp_dir() + "/pixel0_native_test";
    assert(FileSystem::create_dir(test_dir).ok());
    std::string fpath = test_dir + "/hello.txt";
    assert(FileSystem::write_text(fpath, "Pixel0 Native!").ok());
    assert(FileSystem::exists(fpath));
    auto txt = FileSystem::read_text(fpath);
    assert(txt.has_value() && *txt == "Pixel0 Native!");
    auto listing = FileSystem::list_dir(test_dir);
    assert(listing.has_value() && !listing->empty());

    Preferences::configure_path(test_dir + "/prefs.tsv");
    assert(Preferences::clear().ok());
    assert(Preferences::set_string("user", "kuro").ok());
    assert(Preferences::set_int("volume", 85).ok());
    assert(Preferences::set_bool("dark", true).ok());
    assert(Preferences::get_string("user").value_or("") == "kuro");
    assert(Preferences::get_int("volume").value_or(0) == 85);
    assert(Preferences::get_bool("dark").value_or(false) == true);
#if defined(__APPLE__) || (defined(__linux__) && !defined(__ANDROID__))
    const auto previous_cache = CacheManager::instance().cache_dir();
    const auto data_root = FileSystem::app_data_dir();
    CacheManager::instance().configure(test_dir + "/cache");
    assert(FileSystem::app_data_dir() == data_root);
    CacheManager::instance().configure(previous_cache);
#endif
    assert(FileSystem::remove(test_dir).ok());

    // 3. OS Integration (AppLifecycle, DeepLinks, AppInfo, DeviceInfo, SystemTheme, Permissions)
    int lifecycle_hits = 0;
    auto ltok = AppLifecycle::add_listener([&](LifecycleEvent ev) {
        if (ev == LifecycleEvent::Resume) ++lifecycle_hits;
    });
    AppLifecycle::dispatch(LifecycleEvent::Resume);
    assert(lifecycle_hits == 1 && AppLifecycle::current_state() == LifecycleEvent::Resume);
    AppLifecycle::remove_listener(ltok);

    std::string got_link;
    auto dtok = DeepLinks::on_link([&](const std::string& u) { got_link = u; });
    DeepLinks::dispatch("pixel0://track/123");
    assert(got_link == "pixel0://track/123" && DeepLinks::initial_link().value_or("") == "pixel0://track/123");
    DeepLinks::remove_listener(dtok);

    AppInfo::configure(AppInfoData{.name = "Music", .package_id = "com.pixelzero.pixel0music", .version = "1.0.0", .build_number = 1});
    assert(AppInfo::get().name == "Music" && AppInfo::get().version == "1.0.0");
    assert(!DeviceInfo::get().os_name.empty());
    assert(Permissions::check(Permission::Camera) != PermissionState::PermanentlyDenied);

    // 4. Networking (WebSocket + URL validation)
    WebSocket ws;
    assert(!ws.is_connected());
    assert(ws.connect("wss://example.com", [](const std::string&, bool) {}).domain == ErrorDomain::Unsupported);
    assert(HttpClient::get("").error().domain == ErrorDomain::InvalidArgument);

    // 5. Connectivity & Hardware (NFC, WiFi, Bluetooth / BLE, mDNS)
    assert(!Nfc::is_available() && !Nfc::is_enabled());
    assert(Nfc::start_reading([](const NfcTag&) {}).domain == ErrorDomain::Unsupported);
    assert(Nfc::write_ndef(NdefRecord{.type = "text/plain", .payload = {'o', 'k'}}).domain == ErrorDomain::Unsupported);
    assert(WiFi::current_network().error().domain == ErrorDomain::Unsupported);
    assert(WiFi::scan_networks().error().domain == ErrorDomain::Unsupported);
    assert(!Bluetooth::is_available() && Bluetooth::paired_devices().empty());
    assert(Bluetooth::start_scan([](const BluetoothDeviceInfo&) {}).domain == ErrorDomain::Unsupported);
    assert(!FileSystem::downloads_dir().empty());
    assert(!Mdns::local_ipv4().empty());
    assert(Mdns::browse("_pixel0._tcp.local.", [](const MdnsService&, bool) {}).ok());
    assert(Mdns::publish(MdnsService{.name = "MusicNode", .service_type = "_pixel0._tcp.local.", .port = 8080}).ok());
    assert(Mdns::unpublish("MusicNode").ok());
    Mdns::stop_browse();
}

// ---------------------------------------------------------------------------
// 5. Custom Title Bar (Single-Bar Invariant), Close/Minimize Policies & System Tray Tests
// ---------------------------------------------------------------------------
void test_custom_title_bar_window_policies_and_tray() {
    // 5a. Strictly ONE bar active invariant + platform traffic-light placement
    {
        DesktopWindowOptions def_opts{};
        assert(DesktopApplication::resolve_title_bar_style(def_opts) == TitleBarStyle::CustomDefault);

        DesktopWindowOptions native_opts{.title_bar = TitleBarStyle::NativeOS};
        assert(DesktopApplication::resolve_title_bar_style(native_opts) == TitleBarStyle::NativeOS);

        // UserCustom with null builder MUST fall back to CustomDefault so at least one bar is always present!
        DesktopWindowOptions empty_custom{.title_bar = TitleBarStyle::UserCustom, .custom_title_bar = nullptr};
        assert(DesktopApplication::resolve_title_bar_style(empty_custom) == TitleBarStyle::CustomDefault);

        // UserCustom with valid builder resolves to UserCustom
        DesktopWindowOptions valid_custom{
            .title_bar = TitleBarStyle::UserCustom,
            .custom_title_bar = []() { return Container({.height = 36.0f}); }
        };
        assert(DesktopApplication::resolve_title_bar_style(valid_custom) == TitleBarStyle::UserCustom);

        // macOS places traffic lights on LEFT; Windows & Linux place them on RIGHT
        assert(DesktopApplication::traffic_lights_on_left(TargetPlatform::MacOS) == true);
        assert(DesktopApplication::traffic_lights_on_left(TargetPlatform::Windows) == false);
        assert(DesktopApplication::traffic_lights_on_left(TargetPlatform::Linux) == false);
    }

    // 5b. Minimize-on-close policy (keeps app alive and minimizes window instead of exiting)
    {
        auto trace = std::make_shared<LifecycleTrace>();
        auto plat = std::make_unique<MockDesktopPlatform>(TargetPlatform::Windows, WindowServerKind::Win32, trace);
        auto rend = std::make_unique<MockRendererSurface>(RendererBackendKind::Vulkan, trace);
        DesktopApplication dapp(std::move(plat), std::move(rend));

        App app;
        app.name("MinOnClose")
           .window_options(DesktopWindowOptions{
               .title_bar = TitleBarStyle::CustomDefault,
               .minimize_on_close = true
           })
           .root([]() { return Container({.children = {Text("Body")}}); });

        assert(dapp.initialize(app, WindowConfig{.title = "MinOnClose"}).ok());
        assert(dapp.active_title_bar_style() == TitleBarStyle::CustomDefault);
        assert(dapp.step(0.016f));

        dapp.handle_close_action();
        assert(dapp.is_running()); // Did NOT quit!
        assert(dapp.window()->is_minimized());
        assert(!dapp.window()->should_close());

        // Toggle maximize respects resizable flag
        dapp.handle_toggle_maximize();
        assert(dapp.window()->is_maximized());
        dapp.handle_toggle_maximize();
        assert(dapp.window()->state() == WindowState::Normal);

        dapp.force_quit();
        assert(!dapp.is_running());
        dapp.shutdown();
    }

    // 5c. Minimize-to-tray on close & on minimize + Right-Click System Tray Menu Dispatch
    {
        auto trace = std::make_shared<LifecycleTrace>();
        auto plat = std::make_unique<MockDesktopPlatform>(TargetPlatform::Linux, WindowServerKind::X11, trace);
        auto rend = std::make_unique<MockRendererSurface>(RendererBackendKind::Vulkan, trace);
        DesktopApplication dapp(std::move(plat), std::move(rend));

        bool tray_visible = false;
        SystemTray::set_backend({
            .configure = [](const std::string&, const std::vector<TrayMenuItem>&, std::function<void()>) { return Status::Ok(); },
            .show = [&]() { tray_visible = true; return Status::Ok(); },
            .hide = [&]() { tray_visible = false; },
            .is_visible = [&]() { return tray_visible; }
        });

        std::string last_action;
        App app;
        app.name("TrayApp")
           .window_options(DesktopWindowOptions{
               .title_bar = TitleBarStyle::UserCustom,
               .custom_title_bar = []() { return Container({.key = "my_bar", .height = 32.0f}); },
               .minimize_to_tray_on_close = true,
               .minimize_to_tray_on_minimize = true,
               .enable_system_tray = true,
               .tray_menu = {
                   TrayMenuItem{.id = "go_search", .label = "Search", .on_click = [&]() { last_action = "search"; }},
                   TrayMenuItem{.id = "sep", .is_separator = true},
                   TrayMenuItem{.id = "disabled_item", .label = "Disabled", .enabled = false, .on_click = [&]() { last_action = "bad"; }},
                   TrayMenuItem{.id = "quit_app", .label = "Quit", .on_click = [&]() { last_action = "quit"; dapp.force_quit(); }}
               }
           })
           .root([]() { return Container({.children = {Text("TrayBody")}}); });

        assert(dapp.initialize(app, WindowConfig{.title = "TrayApp"}).ok());
        assert(dapp.active_title_bar_style() == TitleBarStyle::UserCustom);
        assert(SystemTray::is_visible());

        // Close hides to tray instead of quitting
        dapp.handle_close_action();
        assert(dapp.is_running());
        assert(!dapp.window()->is_visible());

        // Activating tray restores & focuses window
        SystemTray::trigger_activate();
        assert(dapp.window()->is_visible());

        // Minimize also hides to tray when minimize_to_tray_on_minimize is enabled
        dapp.handle_minimize_action();
        assert(!dapp.window()->is_visible());

        // Right-click menu items dispatch cleanly (disabled & separator items ignored)
        assert(!SystemTray::trigger_menu_item("disabled_item"));
        assert(last_action.empty());
        assert(SystemTray::trigger_menu_item("go_search"));
        assert(last_action == "search");
        assert(SystemTray::trigger_menu_item("quit_app"));
        assert(last_action == "quit" && !dapp.is_running());

        dapp.shutdown();
        assert(!SystemTray::is_visible());
        SystemTray::set_backend({}); // reset mock backend
    }
}

static void test_audio_device_selection() {
    auto& player = AudioPlayer::instance();
    player.set_device_bridge({}, [](const std::string& id) { return id == "speakers"; }, {});
    assert(player.set_output_device("speakers"));
    assert(!player.set_output_device("unavailable"));
    assert(player.active_output_device_id() == "speakers");
    player.set_device_bridge({}, {}, {});
    assert(!player.set_output_device("missing"));
    assert(player.set_output_device("default"));
}

int main() {
    test_audio_device_selection();
    test_platform_capabilities_and_mobile_unsupported();
    test_window_state_transitions_and_wayland();
    test_desktop_application_lifecycle_and_renderer();
    test_essential_native_modules();
    test_custom_title_bar_window_policies_and_tray();
    test_live_glfw_integration_if_available();
    std::cout << "[M7] Desktop platform abstraction, windowing, lifecycle, renderer, titlebar, tray & native modules PASSED!\n";
    return 0;
}
