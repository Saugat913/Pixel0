#pragma once

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <utility>

namespace pixelzero {

enum class ErrorDomain : uint16_t {
    None = 0,
    Runtime,
    Handle,
    Layout,
    Render,
    Router,
    Asset,
    Crypto,
    Localization,
    Native,
    Network,
    Serialization,
    Storage,
    Cancelled,
    InvalidArgument,
    NotFound,
    PermissionDenied,
    Timeout,
    Unsupported,
    Internal
};

struct Status {
    ErrorDomain domain = ErrorDomain::None;
    int32_t code = 0;
    std::string message{};
    int32_t cause_code = 0;

    [[nodiscard]] constexpr bool ok() const noexcept {
        return domain == ErrorDomain::None && code == 0;
    }

    [[nodiscard]] explicit constexpr operator bool() const noexcept {
        return ok();
    }

    [[nodiscard]] static Status Ok() noexcept {
        return Status{};
    }

    [[nodiscard]] static Status Error(ErrorDomain d, int32_t c, std::string_view msg, int32_t cause = 0) {
        return Status{d, c, std::string(msg), cause};
    }

    [[nodiscard]] static Status InvalidHandle(std::string_view msg = "Stale or invalid generational handle") {
        return Error(ErrorDomain::Handle, 1, msg);
    }

    [[nodiscard]] static Status NotFound(std::string_view msg = "Resource not found") {
        return Error(ErrorDomain::NotFound, 404, msg);
    }

    [[nodiscard]] static Status InvalidArgument(std::string_view msg = "Invalid argument") {
        return Error(ErrorDomain::InvalidArgument, 400, msg);
    }

    [[nodiscard]] static Status Cancelled(std::string_view msg = "Operation cancelled") {
        return Error(ErrorDomain::Cancelled, 499, msg);
    }

    [[nodiscard]] static Status Unsupported(std::string_view msg = "Operation unsupported on this platform") {
        return Error(ErrorDomain::Unsupported, 501, msg);
    }

    [[nodiscard]] static Status Internal(std::string_view msg = "Internal error") {
        return Error(ErrorDomain::Internal, 500, msg);
    }
};

template <typename T>
using Result = std::expected<T, Status>;

template <typename T>
[[nodiscard]] inline Result<T> Err(Status status) {
    return std::unexpected<Status>(std::move(status));
}

template <typename T>
[[nodiscard]] inline Result<T> Err(ErrorDomain d, int32_t c, std::string_view msg, int32_t cause = 0) {
    return std::unexpected<Status>(Status::Error(d, c, msg, cause));
}

} // namespace pixelzero
