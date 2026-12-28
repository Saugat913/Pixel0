#include "pixelzero/foundation/router.hpp"

#include <sstream>

namespace pixelzero {

namespace {

std::vector<std::string> split_segments(std::string_view path) {
    std::vector<std::string> segs;
    size_t i = 0;
    while (i < path.size()) {
        while (i < path.size() && path[i] == '/') ++i;
        if (i >= path.size()) break;
        size_t j = i;
        while (j < path.size() && path[j] != '/') ++j;
        segs.emplace_back(path.substr(i, j - i));
        i = j;
    }
    return segs;
}

void parse_query(std::string_view query, std::unordered_map<std::string, std::string>& out) {
    size_t i = 0;
    while (i < query.size()) {
        size_t amp = query.find('&', i);
        std::string_view pair = (amp == std::string_view::npos) ? query.substr(i) : query.substr(i, amp - i);
        size_t eq = pair.find('=');
        if (eq != std::string_view::npos) {
            out[std::string(pair.substr(0, eq))] = std::string(pair.substr(eq + 1));
        } else if (!pair.empty()) {
            out[std::string(pair)] = "";
        }
        if (amp == std::string_view::npos) break;
        i = amp + 1;
    }
}

} // namespace

ScreenRegistry& ScreenRegistry::instance() {
    static ScreenRegistry reg;
    return reg;
}

void ScreenRegistry::register_screen(ScreenDescriptor desc) {
    for (auto& existing : descriptors_) {
        if (existing.pattern == desc.pattern) {
            existing = std::move(desc);
            return;
        }
    }
    descriptors_.push_back(std::move(desc));
}

void ScreenRegistry::set_guard(std::string_view pattern, RouteGuardFn guard) {
    for (auto& d : descriptors_) {
        if (d.pattern == pattern) {
            d.guard = std::move(guard);
            return;
        }
    }
}

void ScreenRegistry::set_parent_hint(std::string_view pattern, std::string_view parent_pattern) {
    for (auto& d : descriptors_) {
        if (d.pattern == pattern) {
            d.parent_pattern = std::string(parent_pattern);
            return;
        }
    }
}

std::optional<ScreenRegistry::MatchResult> ScreenRegistry::match(std::string_view uri) const {
    std::string_view path = uri;
    std::string_view query;
    if (auto qpos = uri.find('?'); qpos != std::string_view::npos) {
        path = uri.substr(0, qpos);
        query = uri.substr(qpos + 1);
    }

    auto uri_segs = split_segments(path);

    for (const auto& desc : descriptors_) {
        auto pat_segs = split_segments(desc.pattern);
        if (pat_segs.size() != uri_segs.size()) continue;

        RouteParams params;
        bool ok = true;
        for (size_t i = 0; i < pat_segs.size(); ++i) {
            if (!pat_segs[i].empty() && pat_segs[i][0] == ':') {
                params.path_params[pat_segs[i].substr(1)] = uri_segs[i];
            } else if (pat_segs[i] != uri_segs[i]) {
                ok = false;
                break;
            }
        }
        if (ok) {
            if (!query.empty()) parse_query(query, params.query_params);
            return MatchResult{&desc, std::move(params)};
        }
    }
    return std::nullopt;
}

Router::Router(ScreenRegistry& registry) : registry_(registry) {}

std::vector<std::string> Router::derive_parent_chain(const ScreenDescriptor& desc,
                                                     const RouteParams& /*params*/) const {
    std::vector<std::string> chain;
    if (!desc.parent_pattern.empty()) {
        chain.push_back(desc.parent_pattern);
        return chain;
    }
    // Derive minimal parent chain from route hierarchy: e.g. "/orders/:id" -> "/orders" -> "/"
    auto segs = split_segments(desc.pattern);
    while (!segs.empty()) {
        segs.pop_back();
        std::string candidate = "/";
        for (size_t i = 0; i < segs.size(); ++i) {
            if (i > 0) candidate += "/";
            candidate += segs[i];
        }
        if (candidate != desc.pattern && registry_.match(candidate).has_value()) {
            chain.push_back(candidate);
        }
    }
    return chain;
}

Result<ScreenHandle> Router::mount_matched(std::string_view uri,
                                           const ScreenRegistry::MatchResult& m,
                                           bool clear_stack) {
    auto screen_res = m.descriptor->factory(m.params);
    if (!screen_res.has_value()) {
        return Err<ScreenHandle>(screen_res.error());
    }

    if (clear_stack) {
        while (!stack_.empty()) {
            stack_.back().screen->on_exit();
            handle_map_.remove(stack_.back().handle);
            stack_.pop_back();
        }
    } else if (!stack_.empty()) {
        stack_.back().screen->on_pause();
    }

    ScreenHandle h = handle_map_.emplace(std::string(uri));
    StackEntry entry;
    entry.handle = h;
    entry.uri = std::string(uri);
    entry.pattern = m.descriptor->pattern;
    entry.params = m.params;
    entry.screen = std::move(screen_res.value());
    entry.screen->on_enter(entry.params);
    stack_.push_back(std::move(entry));
    return h;
}

Promise<ScreenHandle> Router::push(std::string_view uri) {
    auto matched = registry_.match(uri);
    if (!matched.has_value()) {
        return Promise<ScreenHandle>::rejected(
            Status::Error(ErrorDomain::Router, 404, "No screen registered for route"));
    }

    if (matched->descriptor->guard) {
        PromiseSource<ScreenHandle> src;
        auto guard_promise = matched->descriptor->guard(matched->params);
        guard_promise
            .then([this, uri_str = std::string(uri), m = *matched, src](const bool& allowed) {
                if (!allowed) {
                    src.reject(Status::Error(ErrorDomain::PermissionDenied, 403, "Route guard rejected navigation"));
                    return;
                }
                src.complete(mount_matched(uri_str, m, false));
            })
            .on_error([src](const Status& st) {
                src.reject(st);
            });
        return src.promise();
    }

    auto res = mount_matched(uri, *matched, false);
    if (!res.has_value()) return Promise<ScreenHandle>::rejected(res.error());
    return Promise<ScreenHandle>::resolved(res.value());
}

Promise<ScreenHandle> Router::open_deep_link(std::string_view uri) {
    auto matched = registry_.match(uri);
    if (!matched.has_value()) {
        return Promise<ScreenHandle>::rejected(
            Status::Error(ErrorDomain::Router, 404, "No screen registered for deep-link route"));
    }

    auto parents = derive_parent_chain(*matched->descriptor, matched->params);

    if (matched->descriptor->guard) {
        PromiseSource<ScreenHandle> src;
        auto guard_promise = matched->descriptor->guard(matched->params);
        guard_promise
            .then([this, uri_str = std::string(uri), m = *matched, parents = std::move(parents), src](const bool& allowed) mutable {
                if (!allowed) {
                    src.reject(Status::Error(ErrorDomain::PermissionDenied, 403, "Deep-link guard rejected navigation"));
                    return;
                }
                lazy_parents_ = std::move(parents);
                src.complete(mount_matched(uri_str, m, true));
            })
            .on_error([src](const Status& st) {
                src.reject(st);
            });
        return src.promise();
    }

    lazy_parents_ = std::move(parents);
    auto res = mount_matched(uri, *matched, true);
    if (!res.has_value()) return Promise<ScreenHandle>::rejected(res.error());
    return Promise<ScreenHandle>::resolved(res.value());
}

Result<bool> Router::pop() {
    if (stack_.empty()) return false;

    if (stack_.size() > 1) {
        stack_.back().screen->on_exit();
        handle_map_.remove(stack_.back().handle);
        stack_.pop_back();
        stack_.back().screen->on_resume();
        return true;
    }

    // Stack has 1 screen: lazily synthesize minimal parent back-stack if available
    if (!lazy_parents_.empty()) {
        std::string parent_uri = lazy_parents_.front();
        lazy_parents_.erase(lazy_parents_.begin());

        auto matched = registry_.match(parent_uri);
        if (!matched.has_value()) {
            return Err<bool>(Status::Error(ErrorDomain::Router, 404, "Lazy parent route not found"));
        }
        auto res = mount_matched(parent_uri, *matched, true);
        if (!res.has_value()) return Err<bool>(res.error());
        stack_.back().synthesized = true;
        return true;
    }

    return false;
}

Screen* Router::current_screen() noexcept {
    return stack_.empty() ? nullptr : stack_.back().screen.get();
}

const Screen* Router::current_screen() const noexcept {
    return stack_.empty() ? nullptr : stack_.back().screen.get();
}

std::string_view Router::current_uri() const noexcept {
    return stack_.empty() ? std::string_view{} : std::string_view(stack_.back().uri);
}

} // namespace pixelzero
