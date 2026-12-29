#pragma once

#include "pixelzero/foundation/status.hpp"

#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace pixelzero {

class CancellationToken {
public:
    CancellationToken() = default;
    explicit CancellationToken(std::shared_ptr<std::atomic<bool>> flag)
        : cancelled_(std::move(flag)) {}

    [[nodiscard]] bool is_cancelled() const noexcept {
        return cancelled_ && cancelled_->load(std::memory_order_acquire);
    }

private:
    std::shared_ptr<std::atomic<bool>> cancelled_{};
};

class CancellationSource {
public:
    CancellationSource() : flag_(std::make_shared<std::atomic<bool>>(false)) {}

    void cancel() noexcept {
        if (flag_) flag_->store(true, std::memory_order_release);
    }

    [[nodiscard]] bool is_cancelled() const noexcept {
        return flag_ && flag_->load(std::memory_order_acquire);
    }

    [[nodiscard]] CancellationToken token() const noexcept {
        return CancellationToken(flag_);
    }

private:
    std::shared_ptr<std::atomic<bool>> flag_;
};

using MarshalFn = std::function<void(std::function<void()>)>;

template <typename T>
class Promise;

template <typename T>
class PromiseSource;

namespace detail {

template <typename T>
struct PromiseState {
    std::mutex mutex;
    std::condition_variable cv;
    std::optional<Result<T>> result;
    MarshalFn marshal;
    std::vector<std::function<void(const T&)>> then_cbs;
    std::vector<std::function<void(const Status&)>> err_cbs;

    void resolve(Result<T> res) {
        std::vector<std::function<void(const T&)>> thens;
        std::vector<std::function<void(const Status&)>> errs;
        MarshalFn m;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (result.has_value()) return;
            result = std::move(res);
            thens = std::move(then_cbs);
            errs = std::move(err_cbs);
            m = marshal;
        }
        cv.notify_all();

        // wait() users need no copy of the result or empty work on the UI queue.
        if (result->has_value() ? thens.empty() : errs.empty()) return;
        auto dispatch = [r = result.value(), thens = std::move(thens), errs = std::move(errs)]() mutable {
            if (r.has_value()) {
                for (auto& cb : thens) cb(r.value());
            } else {
                for (auto& cb : errs) cb(r.error());
            }
        };
        if (m) {
            m(std::move(dispatch));
        } else {
            dispatch();
        }
    }
};

} // namespace detail

template <typename T>
class Promise {
public:
    Promise() = default;
    explicit Promise(std::shared_ptr<detail::PromiseState<T>> state, CancellationToken cancel = {})
        : state_(std::move(state)), cancel_(std::move(cancel)) {}

    static Promise<T> resolved(T value) {
        auto st = std::make_shared<detail::PromiseState<T>>();
        st->resolve(Result<T>(std::move(value)));
        return Promise<T>(std::move(st));
    }

    static Promise<T> rejected(Status status) {
        auto st = std::make_shared<detail::PromiseState<T>>();
        st->resolve(Err<T>(std::move(status)));
        return Promise<T>(std::move(st));
    }

    Promise<T>& then(std::function<void(const T&)> cb) {
        if (!state_) return *this;
        std::optional<Result<T>> ready;
        MarshalFn m;
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            if (state_->result.has_value()) {
                ready = state_->result;
                m = state_->marshal;
            } else {
                state_->then_cbs.push_back(std::move(cb));
                return *this;
            }
        }
        if (ready->has_value()) {
            auto run = [val = ready->value(), cb = std::move(cb)]() { cb(val); };
            if (m) m(std::move(run));
            else run();
        }
        return *this;
    }

    Promise<T>& on_error(std::function<void(const Status&)> cb) {
        if (!state_) return *this;
        std::optional<Result<T>> ready;
        MarshalFn m;
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            if (state_->result.has_value()) {
                ready = state_->result;
                m = state_->marshal;
            } else {
                state_->err_cbs.push_back(std::move(cb));
                return *this;
            }
        }
        if (!ready->has_value()) {
            auto run = [err = ready->error(), cb = std::move(cb)]() { cb(err); };
            if (m) m(std::move(run));
            else run();
        }
        return *this;
    }

    [[nodiscard]] bool is_ready() const {
        if (!state_) return false;
        std::lock_guard<std::mutex> lock(state_->mutex);
        return state_->result.has_value();
    }

    [[nodiscard]] Result<T> wait() const {
        if (!state_) return Err<T>(Status::Error(ErrorDomain::Runtime, 1, "Empty Promise"));
        std::unique_lock<std::mutex> lock(state_->mutex);
        state_->cv.wait(lock, [&] { return state_->result.has_value(); });
        return state_->result.value();
    }

    [[nodiscard]] const CancellationToken& cancellation() const noexcept { return cancel_; }

private:
    std::shared_ptr<detail::PromiseState<T>> state_;
    CancellationToken cancel_;
};

template <typename T>
class PromiseSource {
public:
    explicit PromiseSource(MarshalFn marshal = {}, CancellationToken cancel = {})
        : state_(std::make_shared<detail::PromiseState<T>>()), cancel_(std::move(cancel)) {
        state_->marshal = std::move(marshal);
    }

    [[nodiscard]] Promise<T> promise() const {
        return Promise<T>(state_, cancel_);
    }

    void resolve(T value) const {
        if (cancel_.is_cancelled()) {
            state_->resolve(Err<T>(Status::Cancelled()));
        } else {
            state_->resolve(Result<T>(std::move(value)));
        }
    }

    void reject(Status status) const {
        state_->resolve(Err<T>(std::move(status)));
    }

    void complete(Result<T> result) const {
        if (cancel_.is_cancelled()) {
            state_->resolve(Err<T>(Status::Cancelled()));
        } else {
            state_->resolve(std::move(result));
        }
    }

private:
    std::shared_ptr<detail::PromiseState<T>> state_;
    CancellationToken cancel_;
};

} // namespace pixelzero
