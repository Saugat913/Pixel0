#pragma once

#include "pixelzero/foundation/handle.hpp"
#include "pixelzero/foundation/promise.hpp"
#include "pixelzero/foundation/status.hpp"

#include <any>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace pixelzero {

struct RouteParams {
    std::unordered_map<std::string, std::string> path_params;
    std::unordered_map<std::string, std::string> query_params;

    [[nodiscard]] std::optional<std::string_view> get(std::string_view key) const {
        auto it = path_params.find(std::string(key));
        if (it != path_params.end()) return it->second;
        auto qit = query_params.find(std::string(key));
        if (qit != query_params.end()) return qit->second;
        return std::nullopt;
    }
};

// Base interface for all routeable Screens
class Screen {
public:
    virtual ~Screen() = default;
    virtual std::string_view screen_name() const noexcept = 0;
    virtual void on_enter(const RouteParams& /*params*/) {}
    virtual void on_exit() {}
    virtual void on_pause() {}
    virtual void on_resume() {}
};

// Default params type for parameterless screens
struct EmptyParams {
    static Result<EmptyParams> parse(const RouteParams&) { return EmptyParams{}; }
};

using RouteGuardFn = std::function<Promise<bool>(const RouteParams&)>;
using ScreenFactoryFn = std::function<Result<std::unique_ptr<Screen>>(const RouteParams&)>;

struct ScreenDescriptor {
    std::string pattern;          // e.g., "/orders/:id"
    std::string parent_pattern;   // optional explicit parent hint, or derived lazily
    std::string name;
    ScreenFactoryFn factory;
    RouteGuardFn guard;           // optional async guard/resolver
    const char* dev_fragment_symbol = nullptr;
};

// Global static linker registration table populated by PIXELZERO_SCREEN(...)
class ScreenRegistry {
public:
    static ScreenRegistry& instance();

    void register_screen(ScreenDescriptor desc);
    void set_guard(std::string_view pattern, RouteGuardFn guard);
    void set_parent_hint(std::string_view pattern, std::string_view parent_pattern);

    [[nodiscard]] const std::vector<ScreenDescriptor>& descriptors() const noexcept {
        return descriptors_;
    }

    struct MatchResult {
        const ScreenDescriptor* descriptor = nullptr;
        RouteParams params;
    };

    [[nodiscard]] std::optional<MatchResult> match(std::string_view uri) const;

private:
    std::vector<ScreenDescriptor> descriptors_;
};

// Router with Direct Deep-Link Entry & Lazy Parent Back-Stack Synthesis
class Router {
public:
    struct StackEntry {
        ScreenHandle handle{};
        std::string uri;
        std::string pattern;
        RouteParams params;
        std::unique_ptr<Screen> screen;
        bool synthesized = false;
    };

    explicit Router(ScreenRegistry& registry = ScreenRegistry::instance());

    // Push a route onto the stack (runs async guard if present)
    Promise<ScreenHandle> push(std::string_view uri);

    // Direct deep-link entry: jumps straight to target without instantiating parent screens.
    // Records lazy parent hints so pop() synthesizes the minimal parent on Back.
    Promise<ScreenHandle> open_deep_link(std::string_view uri);

    // Pops top screen; if stack would become empty and a lazy parent route exists,
    // synthesizes and mounts the parent screen lazily.
    Result<bool> pop();

    [[nodiscard]] Screen* current_screen() noexcept;
    [[nodiscard]] const Screen* current_screen() const noexcept;
    [[nodiscard]] std::string_view current_uri() const noexcept;
    [[nodiscard]] size_t stack_depth() const noexcept { return stack_.size(); }
    [[nodiscard]] size_t pending_lazy_parents() const noexcept { return lazy_parents_.size(); }

private:
    std::vector<std::string> derive_parent_chain(const ScreenDescriptor& desc, const RouteParams& params) const;
    Result<ScreenHandle> mount_matched(std::string_view uri, const ScreenRegistry::MatchResult& m, bool clear_stack);

    ScreenRegistry& registry_;
    SlotMap<std::string, ScreenTag> handle_map_;
    std::vector<StackEntry> stack_;
    std::vector<std::string> lazy_parents_;
};

namespace detail {

template <typename ScreenT, typename ParamsT>
struct ScreenRegistrar {
    ScreenRegistrar(const char* pattern, const char* name, const char* parent_hint = "") {
        ScreenDescriptor desc;
        desc.pattern = pattern;
        desc.parent_pattern = parent_hint ? parent_hint : "";
        desc.name = name;
        desc.dev_fragment_symbol = name;
        desc.factory = [](const RouteParams& rp) -> Result<std::unique_ptr<Screen>> {
            auto parsed = ParamsT::parse(rp);
            if (!parsed.has_value()) {
                return Err<std::unique_ptr<Screen>>(parsed.error());
            }
            if constexpr (std::is_constructible_v<ScreenT, ParamsT>) {
                return std::make_unique<ScreenT>(std::move(parsed.value()));
            } else {
                return std::make_unique<ScreenT>();
            }
        };
        ScreenRegistry::instance().register_screen(std::move(desc));
    }
};

} // namespace detail

#define PIXELZERO_CONCAT_INNER(a, b) a##b
#define PIXELZERO_CONCAT(a, b) PIXELZERO_CONCAT_INNER(a, b)

// Canonical macro contract (SRS 3.5):
// PIXELZERO_SCREEN("/orders/:id", OrderDetailScreen, OrderParams);
#define PIXELZERO_SCREEN(pattern, ScreenType, ParamsType) \
    static ::pixelzero::detail::ScreenRegistrar<ScreenType, ParamsType> \
        PIXELZERO_CONCAT(_pixelzero_screen_reg_, __LINE__)(pattern, #ScreenType)

#define PIXELZERO_SCREEN_WITH_PARENT(pattern, parent_pattern, ScreenType, ParamsType) \
    static ::pixelzero::detail::ScreenRegistrar<ScreenType, ParamsType> \
        PIXELZERO_CONCAT(_pixelzero_screen_reg_, __LINE__)(pattern, #ScreenType, parent_pattern)

} // namespace pixelzero
