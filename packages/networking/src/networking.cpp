#include "pixelzero/networking/networking.hpp"

#include <chrono>
#include <sstream>
#include <thread>

namespace pixelzero::networking {

HttpClient::HttpClient(HttpTransportFn transport) : transport_(std::move(transport)) {}

void HttpClient::add_request_interceptor(RequestInterceptor fn) {
    req_interceptors_.push_back(std::move(fn));
}

void HttpClient::add_response_interceptor(ResponseInterceptor fn) {
    resp_interceptors_.push_back(std::move(fn));
}

void HttpClient::set_transport(HttpTransportFn transport) {
    transport_ = std::move(transport);
}

Promise<HttpResponse> HttpClient::send(Runtime& rt, HttpRequest req, CancellationToken cancel) const {
    auto req_ints = req_interceptors_;
    auto resp_ints = resp_interceptors_;
    auto transport = transport_;

    return rt.run_async<HttpResponse>([req = std::move(req), req_ints, resp_ints, transport, cancel]() mutable -> Result<HttpResponse> {
        for (auto& interceptor : req_ints) interceptor(req);

        if (!transport) {
            return Err<HttpResponse>(Status::Error(ErrorDomain::Network, 1, "No HTTP transport configured"));
        }

        uint32_t max_attempts = 1 + req.retry.max_retries;
        uint32_t backoff_ms = req.retry.initial_backoff_ms;

        for (uint32_t attempt = 1; attempt <= max_attempts; ++attempt) {
            if (cancel.is_cancelled()) return Err<HttpResponse>(Status::Cancelled());
            auto res = transport(req);
            if (res.has_value()) {
                res->attempts = attempt;
                for (auto& interceptor : resp_ints) interceptor(*res);
                return res;
            }
            if (attempt < max_attempts) {
                std::this_thread::sleep_for(std::chrono::milliseconds(backoff_ms));
                backoff_ms *= 2;
            } else {
                return res;
            }
        }
        return Err<HttpResponse>(Status::Error(ErrorDomain::Network, 2, "Request exhausted retries"));
    }, cancel);
}

std::vector<SseEvent> parse_sse_chunk(std::string_view chunk) {
    std::vector<SseEvent> events;
    SseEvent cur;
    bool has_data = false;

    std::istringstream iss{std::string(chunk)};
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) {
            if (has_data) {
                events.push_back(cur);
                cur = SseEvent{};
                has_data = false;
            }
            continue;
        }
        if (line.rfind("event:", 0) == 0) {
            cur.event = line.substr(6);
            while (!cur.event.empty() && cur.event.front() == ' ') cur.event.erase(cur.event.begin());
        } else if (line.rfind("id:", 0) == 0) {
            cur.id = line.substr(3);
            while (!cur.id.empty() && cur.id.front() == ' ') cur.id.erase(cur.id.begin());
        } else if (line.rfind("data:", 0) == 0) {
            std::string d = line.substr(5);
            if (!d.empty() && d.front() == ' ') d.erase(d.begin());
            if (has_data) cur.data.push_back('\n');
            cur.data += d;
            has_data = true;
        }
    }
    if (has_data) events.push_back(cur);
    return events;
}

} // namespace pixelzero::networking
