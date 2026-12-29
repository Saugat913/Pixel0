#include "pixelzero/networking/networking.hpp"

#include <chrono>
#include <utility>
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

std::vector<SseEvent> SseParser::feed(std::string_view bytes) {
    std::vector<SseEvent> events;
    for (char ch : bytes) {
        if (std::exchange(skip_lf_, false) && ch == '\n') continue;
        if (ch == '\n' || ch == '\r') {
            skip_lf_ = ch == '\r';
            process_line(pending_, events);
            pending_.clear();
        } else {
            pending_.push_back(ch);
        }
    }
    return events;
}

void SseParser::process_line(std::string_view line, std::vector<SseEvent>& events) {
    if (std::exchange(first_line_, false) && line.starts_with("\xEF\xBB\xBF"))
        line.remove_prefix(3);
    if (line.empty()) {
        if (has_data_) {
            events.push_back({event_.empty() ? "message" : event_, last_id_, std::move(data_)});
            data_.clear();
            has_data_ = false;
        }
        event_.clear();
        return;
    }
    const auto colon = line.find(':');
    const auto field = line.substr(0, colon);
    auto value = colon == std::string_view::npos ? std::string_view{} : line.substr(colon + 1);
    if (value.starts_with(' ')) value.remove_prefix(1);
    if (field == "event") {
        event_ = value;
    } else if (field == "id" && value.find('\0') == std::string_view::npos) {
        last_id_ = value;
    } else if (field == "data") {
        if (has_data_) data_.push_back('\n');
        data_ += value;
        has_data_ = true;
    }
}

std::vector<SseEvent> parse_sse_chunk(std::string_view chunk) {
    SseParser parser;
    auto events = parser.feed(chunk);
    for (auto& event : parser.feed("\n\n")) events.push_back(std::move(event));
    return events;
}

} // namespace pixelzero::networking
