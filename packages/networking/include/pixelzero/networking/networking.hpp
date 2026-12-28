#pragma once

#include "pixelzero/foundation/promise.hpp"
#include "pixelzero/foundation/runtime.hpp"
#include "pixelzero/foundation/status.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace pixelzero::networking {

enum class HttpMethod : uint8_t { Get = 0, Post, Put, Patch, Delete, Head };

struct RetryPolicy {
    uint32_t max_retries = 0;
    uint32_t initial_backoff_ms = 50;
};

struct TlsPinningConfig {
    std::vector<std::string> sha256_spki_pins;
    bool enforce = false;
};

struct HttpRequest {
    HttpMethod method = HttpMethod::Get;
    std::string url;
    std::map<std::string, std::string> headers;
    std::string body;
    RetryPolicy retry{};
    TlsPinningConfig tls_pinning{};
};

struct HttpResponse {
    int32_t status_code = 200;
    std::map<std::string, std::string> headers;
    std::string body;
    uint32_t attempts = 1;
};

using RequestInterceptor  = std::function<void(HttpRequest&)>;
using ResponseInterceptor = std::function<void(HttpResponse&)>;
using HttpTransportFn     = std::function<Result<HttpResponse>(const HttpRequest&)>;

// Non-blocking HTTP/1.1 & HTTP/2 client with interceptors, retry backoff, TLS pinning, cancellation
class HttpClient {
public:
    explicit HttpClient(HttpTransportFn transport = {});

    void add_request_interceptor(RequestInterceptor fn);
    void add_response_interceptor(ResponseInterceptor fn);
    void set_transport(HttpTransportFn transport);

    Promise<HttpResponse> send(Runtime& rt, HttpRequest req, CancellationToken cancel = {}) const;

private:
    HttpTransportFn transport_;
    std::vector<RequestInterceptor> req_interceptors_;
    std::vector<ResponseInterceptor> resp_interceptors_;
};

// Server-Sent Events (SSE) parser helper
struct SseEvent {
    std::string event = "message";
    std::string id;
    std::string data;
};

std::vector<SseEvent> parse_sse_chunk(std::string_view chunk);

} // namespace pixelzero::networking
