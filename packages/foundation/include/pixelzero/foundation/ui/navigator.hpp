#pragma once

// PixelZero Flutter-Style Navigator & Imperative Modal Overlay System
// Supports: push, pop (with return data), push_replacement, push_and_remove_until,
// showDialog, showModalBottomSheet, showActionSheet, showToast — ZERO manual bool flags!

#include "pixelzero/foundation/promise.hpp"
#include "pixelzero/foundation/ui/components.hpp"
#include "pixelzero/foundation/ui/widgets.hpp"
#include "pixelzero/foundation/debug/profiler.hpp"

#include <any>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace pixelzero {

struct RouteArgs {
    std::string route_name{};
    std::any data{};

    template <typename T>
    [[nodiscard]] const T* as() const noexcept {
        return std::any_cast<T>(&data);
    }
};

using RouteWidgetBuilder = std::function<Widget(const RouteArgs&)>;
using ResultCallback     = std::function<void(std::any)>;

// Hero Shared-Element Transition Registry (records screen-space bounds so 260ms ease-out transitions morph smoothly!)
struct HeroSnapshot {
    Rect bounds{};
    float corner_radius = 0.0f;
};

class HeroRegistry {
public:
    static HeroRegistry& instance() noexcept {
        static HeroRegistry reg{};
        return reg;
    }

    static void record(const std::string& tag, Rect bounds, float corner_radius) {
        if (tag.empty() || bounds.w <= 1.0f || bounds.h <= 1.0f) return;
        instance().live_[tag] = HeroSnapshot{bounds, corner_radius};
    }

    static void snapshot_for_transition() {
        auto& r = instance();
        r.sources_ = r.live_;
    }

    static std::optional<HeroSnapshot> source(const std::string& tag) {
        if (tag.empty()) return std::nullopt;
        const auto& s = instance().sources_;
        auto it = s.find(tag);
        if (it == s.end()) return std::nullopt;
        return it->second;
    }

private:
    std::unordered_map<std::string, HeroSnapshot> live_{};
    std::unordered_map<std::string, HeroSnapshot> sources_{};
};

// Global Flutter-style Navigator managing both Screen Route Stack and Imperative Modal Overlay Stack
// with 260ms ease-out route/sheet transitions and Hero shared-element morphing!
class Navigator {
public:
    struct RouteEntry {
        std::string name{};
        RouteArgs args{};
        RouteWidgetBuilder builder{};
        ResultCallback on_result{};
    };

    struct ModalEntry {
        std::string tag{};
        std::function<Widget()> builder{};
        ResultCallback on_result{};
    };

    static Navigator& instance() noexcept {
        static Navigator nav{};
        return nav;
    }

    static void set_reduced_motion(bool enabled) noexcept {
        auto& n = instance();
        n.reduced_motion_ = enabled;
        if (enabled) n.route_anim_elapsed_ = n.modal_anim_elapsed_ = kTransitionDuration;
    }

    static void set_rebuild_callback(std::function<void()> cb) {
        instance().rebuild_cb_ = std::move(cb);
    }

    static void request_rebuild() {
        instance().notify();
    }

    static void set_routes(std::unordered_map<std::string, RouteWidgetBuilder> routes,
                           std::string initial_route = "/") {
        auto& n = instance();
        n.routes_ = std::move(routes);
        n.stack_.clear();
        n.modals_.clear();
        n.toast_builder_ = nullptr;
        push(std::move(initial_route));
    }

    // Push a named route with optional typed data & return-value callback (260ms ease-out slide + Hero!)
    static void push(std::string route_name, std::any data = {}, ResultCallback on_result = {}) {
        auto& n = instance();
        auto it = n.routes_.find(route_name);
        if (it == n.routes_.end()) return;
        if (!n.stack_.empty()) {
            HeroRegistry::snapshot_for_transition();
            n.route_anim_elapsed_ = n.reduced_motion_ ? kTransitionDuration : 0.0f;
            n.route_anim_dir_ = 1;
        }
        n.stack_.push_back(RouteEntry{
            .name = route_name,
            .args = RouteArgs{.route_name = route_name, .data = std::move(data)},
            .builder = it->second,
            .on_result = std::move(on_result)
        });
        n.notify();
    }

    // Push an anonymous widget screen directly (like Flutter MaterialPageRoute)
    static void push_widget(std::string name, std::function<Widget()> builder, ResultCallback on_result = {}) {
        auto& n = instance();
        if (!n.stack_.empty()) {
            HeroRegistry::snapshot_for_transition();
            n.route_anim_elapsed_ = n.reduced_motion_ ? kTransitionDuration : 0.0f;
            n.route_anim_dir_ = 1;
        }
        n.stack_.push_back(RouteEntry{
            .name = std::move(name),
            .args = {},
            .builder = [b = std::move(builder)](const RouteArgs&) { return b(); },
            .on_result = std::move(on_result)
        });
        n.notify();
    }

    static void push_replacement(std::string route_name, std::any data = {}, ResultCallback on_result = {}) {
        auto& n = instance();
        auto it = n.routes_.find(route_name);
        if (it == n.routes_.end()) return;
        HeroRegistry::snapshot_for_transition();
        n.route_anim_elapsed_ = n.reduced_motion_ ? kTransitionDuration : 0.0f;
        n.route_anim_dir_ = 1;
        if (!n.stack_.empty()) n.stack_.pop_back();
        n.stack_.push_back(RouteEntry{
            .name = route_name,
            .args = RouteArgs{.route_name = route_name, .data = std::move(data)},
            .builder = it->second,
            .on_result = std::move(on_result)
        });
        n.notify();
    }

    static void push_and_remove_until(std::string route_name,
                                      std::function<bool(const std::string&)> predicate,
                                      std::any data = {}) {
        auto& n = instance();
        auto it = n.routes_.find(route_name);
        if (it == n.routes_.end()) return;
        HeroRegistry::snapshot_for_transition();
        n.route_anim_elapsed_ = n.reduced_motion_ ? kTransitionDuration : 0.0f;
        n.route_anim_dir_ = -1;
        while (!n.stack_.empty() && (!predicate || !predicate(n.stack_.back().name))) {
            n.stack_.pop_back();
        }
        n.stack_.push_back(RouteEntry{
            .name = route_name,
            .args = RouteArgs{.route_name = route_name, .data = std::move(data)},
            .builder = it->second,
            .on_result = {}
        });
        n.notify();
    }

    // Pop top modal if any, otherwise pop top route and pass result data back to caller!
    static bool pop(std::any result = {}) {
        SoftKeyboard::unfocus();
        auto& n = instance();
        if (!n.modals_.empty()) {
            auto cb = std::move(n.modals_.back().on_result);
            n.modals_.pop_back();
            n.modal_anim_elapsed_ = kTransitionDuration;
            n.notify();
            if (cb) cb(std::move(result));
            return true;
        }
        if (n.stack_.size() > 1) {
            HeroRegistry::snapshot_for_transition();
            n.route_anim_elapsed_ = n.reduced_motion_ ? kTransitionDuration : 0.0f;
            n.route_anim_dir_ = -1;
            auto cb = std::move(n.stack_.back().on_result);
            n.stack_.pop_back();
            n.notify();
            if (cb) cb(std::move(result));
            return true;
        }
        return false;
    }

    [[nodiscard]] static bool can_pop() noexcept {
        const auto& n = instance();
        return !n.modals_.empty() || n.stack_.size() > 1;
    }

    // Router system back hook:
    // - Single Back: if any modal or route is on the stack, simply calls Navigator::pop() and returns true.
    // - Double Back to Exit: at the root screen, first Back invokes the hint hook (shows "Press back again to exit"
    //   toast by default) and returns true; second Back within 2.0s returns false to let the OS exit cleanly!
    static void set_double_back_to_exit(bool enabled, std::function<void()> on_first_root_back = {}) {
        auto& n = instance();
        n.double_back_to_exit_ = enabled;
        n.on_first_root_back_ = std::move(on_first_root_back);
    }

    // Optional back-gesture / OS back-key interceptor (e.g., to protect active transfers).
    // Return true from the callback to consume the back event and prevent automatic pop.
    static void set_back_intercept(std::function<bool()> interceptor) {
        instance().back_intercept_ = std::move(interceptor);
    }

    static void clear_back_intercept() {
        instance().back_intercept_ = nullptr;
    }

    [[nodiscard]] static bool handle_system_back() {
        auto& n = instance();
        if (n.back_intercept_ && n.back_intercept_()) {
            return true;
        }
        if (can_pop()) {
            pop();
            return true;
        }
        if (!n.double_back_to_exit_) {
            return false;
        }
        auto now = std::chrono::steady_clock::now();
        if (n.has_root_back_tap_) {
            float elapsed = std::chrono::duration<float>(now - n.last_root_back_time_).count();
            if (elapsed <= 2.0f) {
                n.has_root_back_tap_ = false;
                return false; // Second back within 2s -> allow clean app exit!
            }
        }
        n.last_root_back_time_ = now;
        n.has_root_back_tap_ = true;
        if (n.on_first_root_back_) {
            n.on_first_root_back_();
        } else {
            set_toast([](float anim_t) {
                return ToastOverlay({
                    .message = "Press back again to exit",
                    .icon = Icons.info,
                    .accent = Color::from_rgb(0x8E8E93),
                    .is_dark = true,
                    .anim_t = anim_t,
                    .on_tap = []() { Navigator::dismiss_toast(); }
                });
            }, 2.0f, Curves::ease_out_back());
        }
        return true;
    }

    [[nodiscard]] static bool has_modal() noexcept {
        return !instance().modals_.empty();
    }

    [[nodiscard]] static std::string current_route() {
        const auto& n = instance();
        return n.stack_.empty() ? "" : n.stack_.back().name;
    }

    static void push_modal(std::string tag, std::function<Widget()> builder, ResultCallback on_result = {}) {
        auto& n = instance();
        HeroRegistry::snapshot_for_transition();
        n.modal_anim_elapsed_ = n.reduced_motion_ ? kTransitionDuration : 0.0f;
        n.modals_.push_back(ModalEntry{std::move(tag), std::move(builder), std::move(on_result)});
        n.notify();
    }

    // Trigger a 260ms ease-out content transition (e.g. when switching tabs or Now Playing modes!)
    static void trigger_tab_transition() {
        auto& n = instance();
        HeroRegistry::snapshot_for_transition();
        n.route_anim_elapsed_ = n.reduced_motion_ ? kTransitionDuration : 0.0f;
        n.route_anim_dir_ = 0; // pure smooth fade + slight upward glide
        n.notify();
    }

    [[nodiscard]] static bool is_transitioning() noexcept {
        const auto& n = instance();
        return n.route_anim_elapsed_ < kTransitionDuration || n.modal_anim_elapsed_ < kTransitionDuration;
    }

    [[nodiscard]] static float transition_eased() noexcept {
        const auto& n = instance();
        float u = 1.0f;
        if (n.modal_anim_elapsed_ < kTransitionDuration) {
            u = std::clamp(n.modal_anim_elapsed_ / kTransitionDuration, 0.0f, 1.0f);
        } else if (n.route_anim_elapsed_ < kTransitionDuration) {
            u = std::clamp(n.route_anim_elapsed_ / kTransitionDuration, 0.0f, 1.0f);
        }
        return Curves::ease_out().transform(u);
    }

    static void set_toast(std::function<Widget(float)> builder, float duration_sec = 2.0f, Curve curve = Curves::ease_out_back()) {
        auto& n = instance();
        n.toast_builder_ = std::move(builder);
        n.toast_curve_ = std::move(curve);
        n.toast_duration_ = std::max(0.4f, duration_sec);
        n.toast_elapsed_ = 0.0f;
        n.notify();
    }

    static void dismiss_toast() {
        auto& n = instance();
        if (n.toast_builder_) {
            n.toast_builder_ = nullptr;
            n.toast_elapsed_ = 0.0f;
            n.notify();
        }
    }

    [[nodiscard]] static bool is_animating() noexcept {
        const auto& n = instance();
        return n.route_anim_elapsed_ < kTransitionDuration ||
               n.modal_anim_elapsed_ < kTransitionDuration ||
               static_cast<bool>(n.toast_builder_);
    }

    // Advances 260ms ease-out route/modal transitions + auto-dismissing toast timer
    static bool tick(float dt_sec) {
        auto& n = instance();
        float clamped_dt = std::clamp(dt_sec, 0.001f, 0.05f);
        bool active = false;
        if (n.route_anim_elapsed_ < kTransitionDuration) {
            n.route_anim_elapsed_ = std::min(kTransitionDuration, n.route_anim_elapsed_ + clamped_dt);
            active = true;
        }
        if (n.modal_anim_elapsed_ < kTransitionDuration) {
            n.modal_anim_elapsed_ = std::min(kTransitionDuration, n.modal_anim_elapsed_ + clamped_dt);
            active = true;
        }
        if (n.toast_builder_) {
            n.toast_elapsed_ += clamped_dt;
            float total_life = 0.26f + n.toast_duration_ + 0.22f;
            if (n.toast_elapsed_ >= total_life) {
                n.toast_builder_ = nullptr;
                n.toast_elapsed_ = 0.0f;
            }
            active = true;
        }
        return active;
    }

    [[nodiscard]] static float current_toast_anim() noexcept {
        const auto& n = instance();
        if (!n.toast_builder_) return 0.0f;
        if (n.toast_elapsed_ < 0.26f) {
            return n.toast_curve_.transform(n.toast_elapsed_ / 0.26f);
        }
        float exit_start = 0.26f + n.toast_duration_;
        if (n.toast_elapsed_ > exit_start) {
            float u = std::clamp((n.toast_elapsed_ - exit_start) / 0.22f, 0.0f, 1.0f);
            return 1.0f - Curves::ease_in().transform(u);
        }
        return 1.0f;
    }

    // Build current active route widget with 260ms ease-out slide/fade transition
    [[nodiscard]] static Widget build_active_route() {
        auto& n = instance();
        if (n.stack_.empty()) {
            return Container({.color = Color::from_rgb(0x000000)});
        }
        const auto& top = n.stack_.back();
        Widget w = top.builder(top.args);
        if (n.route_anim_elapsed_ < kTransitionDuration) {
            float t = Curves::ease_out().transform(
                std::clamp(n.route_anim_elapsed_ / kTransitionDuration, 0.0f, 1.0f));
            if (n.route_anim_dir_ > 0) {
                w.translate_x += (1.0f - t) * 32.0f;
            } else if (n.route_anim_dir_ < 0) {
                w.translate_x -= (1.0f - t) * 22.0f;
            } else {
                w.translate_y += (1.0f - t) * 6.0f;
            }
            w.opacity *= (0.58f + 0.42f * t);
        }
        return w;
    }

    // Build active modal overlays & toasts on top of the app chrome (260ms ease-out sheet rise!)
    // IMPORTANT: Always keep a stable Stack("navigator_overlay_host") root so showing/dismissing
    // toasts or modals NEVER changes the root WidgetKind and NEVER resets screen scroll/element state!
    [[nodiscard]] static Widget wrap_with_overlays(Widget base) {
        auto& n = instance();
        std::vector<Widget> layers;
        layers.push_back(std::move(base));
        for (size_t i = 0; i < n.modals_.size(); ++i) {
            Widget mw = n.modals_[i].builder();
            if (i + 1 == n.modals_.size() && n.modal_anim_elapsed_ < kTransitionDuration) {
                float t = Curves::ease_out().transform(
                    std::clamp(n.modal_anim_elapsed_ / kTransitionDuration, 0.0f, 1.0f));
                mw.opacity *= std::clamp(0.15f + 0.85f * t, 0.0f, 1.0f);
                // Slide the sheet child smoothly up from bottom while keeping scrim pinned!
                if (mw.kind == WidgetKind::Stack && mw.children.size() >= 2) {
                    mw.children.back().translate_y += (1.0f - t) * 56.0f;
                } else {
                    mw.translate_y += (1.0f - t) * 40.0f;
                }
            }
            layers.push_back(std::move(mw));
        }
        // Always paint Toast on the very top layer so it's visible above Now Playing & modals too!
        if (n.toast_builder_) {
            layers.push_back(n.toast_builder_(current_toast_anim()));
        }
        // Framework Performance Profiler HUD (counted as widgets, rendered on top when enabled!)
        if (FrameProfiler::instance().enabled()) {
            const auto s = FrameProfiler::instance().summary();
            const auto bars = FrameProfiler::instance().recent_frame_ms(36);
            Color fps_c = (s.fps >= 54.0f) ? Color::from_rgb(0x30D158)
                        : (s.fps >= 35.0f) ? Color::from_rgb(0xFF9F0A)
                                           : Color::from_rgb(0xFF453A);
            char l1[96], l2[112], l3[112];
            std::snprintf(l1, sizeof(l1), "%.0f FPS  |  %.1fms (P95 %.1fms)", s.fps, s.last_total_ms, s.p95_total_ms);
            std::snprintf(l2, sizeof(l2), "B:%.1f  L:%.1f  P:%.1f  GPU:%.1f ms", s.build_ms, s.layout_ms, s.paint_ms, s.gpu_ms);
            std::snprintf(l3, sizeof(l3), "W:%u/%u  Cull:%u  Occl:%u  DC:%u  GL:%u  Tex:%u",
                          s.nodes_painted, s.nodes_total, s.nodes_culled, s.nodes_occluded,
                          s.draw_cmds, s.glass_passes, s.dynamic_textures);

            std::vector<Widget> graph_bars;
            graph_bars.reserve(bars.size());
            for (float ms : bars) {
                float h = std::clamp((ms / 33.3f) * 26.0f, 2.0f, 26.0f);
                Color bc = (ms <= 16.7f) ? Color::from_rgb(0x30D158)
                         : (ms <= 24.0f) ? Color::from_rgb(0xFF9F0A)
                                         : Color::from_rgb(0xFF453A);
                graph_bars.push_back(Container({
                    .width = 4.5f,
                    .height = h,
                    .corner_radius = 1.5f,
                    .color = bc
                }));
            }

            layers.push_back(Align({
                .alignment = Alignment::TopCenter,
                .children = {
                    Padding({
                        .padding = EdgeInsets{.left = 10.0f, .top = PlatformInsets::get().top + 4.0f, .right = 10.0f},
                        .children = {
                            Container({
                                .key = "pz_profiler_hud",
                                .padding = EdgeInsets{.left = 10.0f, .top = 7.0f, .right = 10.0f, .bottom = 7.0f},
                                .corner_radius = 12.0f,
                                .border_width = 0.8f,
                                .color = Color{12, 12, 16, 224},
                                .border_color = fps_c.with_alpha(140),
                                .children = {
                                    Column({
                                        .gap = 3.0f,
                                        .cross_axis = CrossAxisAlignment::Stretch,
                                        .children = {
                                            Text(l1, {.font_size = 11.5f, .weight = FontWeight::Bold, .color = fps_c}),
                                            Text(l2, {.font_size = 10.5f, .color = Color::from_rgb(0xE5E5EA)}),
                                            Text(l3, {.font_size = 10.0f, .color = Color::from_rgb(0xAEAEB2)}),
                                            Container({
                                                .height = 28.0f,
                                                .padding = EdgeInsets{.top = 2.0f},
                                                .children = {
                                                    Row({
                                                        .gap = 2.0f,
                                                        .cross_axis = CrossAxisAlignment::End,
                                                        .children = std::move(graph_bars)
                                                    })
                                                }
                                            })
                                        }
                                    })
                                }
                            })
                        }
                    })
                }
            }));
        }
        return Stack(std::move(layers), "navigator_overlay_host");
    }

private:
    static constexpr float kTransitionDuration = 0.26f;
    bool reduced_motion_ = false;

    void notify() {
        if (rebuild_cb_) rebuild_cb_();
    }

    std::unordered_map<std::string, RouteWidgetBuilder> routes_;
    std::vector<RouteEntry> stack_;
    std::vector<ModalEntry> modals_;
    float route_anim_elapsed_ = kTransitionDuration;
    int route_anim_dir_ = 1;
    float modal_anim_elapsed_ = kTransitionDuration;
    std::function<Widget(float)> toast_builder_{};
    Curve toast_curve_ = Curves::ease_out_back();
    float toast_duration_ = 2.0f;
    float toast_elapsed_ = 0.0f;
    bool double_back_to_exit_ = true;
    bool has_root_back_tap_ = false;
    std::chrono::steady_clock::time_point last_root_back_time_{};
    std::function<void()> on_first_root_back_{};
    std::function<bool()> back_intercept_{};
    std::function<void()> rebuild_cb_{};
};

// ============================================================================
// Flutter-Style Imperative Modal Helpers (ZERO manual bools in user code!)
// ============================================================================

inline void showPopup(std::function<Widget()> builder, ResultCallback on_result = {}) {
    Navigator::push_modal("popup", std::move(builder), std::move(on_result));
}

inline void showDialog(AlertDialogProps props, ResultCallback on_result = {}) {
    auto shared_p = std::make_shared<AlertDialogProps>(std::move(props));
    auto user_cancel = shared_p->on_cancel;
    auto user_confirm = shared_p->on_confirm;
    shared_p->on_cancel = [user_cancel]() {
        if (user_cancel) user_cancel();
        Navigator::pop(false);
    };
    shared_p->on_confirm = [user_confirm]() {
        if (user_confirm) user_confirm();
        Navigator::pop(true);
    };
    Navigator::push_modal("alert_dialog", [shared_p]() {
        return AlertDialog(*shared_p);
    }, std::move(on_result));
}

inline void showModalBottomSheet(std::function<Widget()> builder, ResultCallback on_result = {}) {
    Navigator::push_modal("bottom_sheet", std::move(builder), std::move(on_result));
}

inline void showActionSheet(ActionSheetProps props, ResultCallback on_result = {}) {
    auto shared_p = std::make_shared<ActionSheetProps>(std::move(props));
    auto user_cancel = shared_p->on_cancel;
    shared_p->on_cancel = [user_cancel]() {
        if (user_cancel) user_cancel();
        Navigator::pop(std::string("cancel"));
    };
    for (auto& act : shared_p->actions) {
        auto cb = act.on_tap;
        std::string lbl = act.label;
        act.on_tap = [cb, lbl]() {
            // Pop the ActionSheet FIRST so callbacks that open another sheet (e.g. Add to Playlist)
            // or push a route (e.g. Go to Artist) are NOT immediately popped!
            Navigator::pop(lbl);
            if (cb) cb();
        };
    }
    Navigator::push_modal("action_sheet", [shared_p]() {
        return ActionSheet(*shared_p);
    }, std::move(on_result));
}

inline void showToast(std::string message,
                      IconData icon = Icons.check_circle,
                      Color accent = Color::from_rgb(0x30D158),
                      bool is_dark = true,
                      float duration_sec = 2.0f) {
    Navigator::set_toast([msg = std::move(message), icon, accent, is_dark](float anim_t) {
        return ToastOverlay({
            .message = msg,
            .icon = icon,
            .accent = accent,
            .is_dark = is_dark,
            .anim_t = anim_t,
            .on_tap = []() { Navigator::dismiss_toast(); }
        });
    }, duration_sec, Curves::ease_out_back());
}

} // namespace pixelzero
