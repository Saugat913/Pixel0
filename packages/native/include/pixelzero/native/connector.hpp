#pragma once

#include "pixelzero/foundation/promise.hpp"
#include "pixelzero/foundation/runtime.hpp"
#include "pixelzero/foundation/status.hpp"

#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>

namespace pixelzero::connector {

// Canonical extern "C" connector function signature:
// Writes result bytes into out_buf (up to out_cap), returns byte count >= 0 on success or < 0 on error.
using RawConnectorFn = int32_t (*)(const char* input, char* out_buf, int32_t out_cap);

class BridgeRegistry {
public:
    static BridgeRegistry& instance();

    void register_symbol(std::string_view name, RawConnectorFn fn);
    [[nodiscard]] RawConnectorFn lookup(std::string_view name) const;

private:
    mutable std::mutex mutex_;
    std::unordered_map<std::string, RawConnectorFn> symbols_;
};

// Invokes a registered extern "C" native connector off the UI thread by default
// and marshals Result<std::string> back to the UI/Input Instance.
Promise<std::string> invoke(Runtime& rt, std::string_view symbol_name,
                            std::string payload = {},
                            CancellationToken cancel = {});

} // namespace pixelzero::connector
