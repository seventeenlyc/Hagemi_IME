#pragma once

#include "provider_http_types.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>

namespace hagemi::provider_http::detail {

enum class AsyncStage { Send, Headers, Read };
struct AsyncCompletion {
    AsyncStage stage = AsyncStage::Send;
    HttpError error = HttpError::None;
    std::size_t size = 0;
};

// Exactly one outstanding operation. No callback borrows the caller/token or
// invokes another transport API. An early (inline) completion is retained.
// Cancellation is monotonic and applies even if completion races the deadline.
class AsyncHttpWait {
public:
    void complete(AsyncCompletion value) noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        if (ready_) {
            // An unexpected second completion is never a successful response.
            completion_.error = HttpError::InvalidState;
        } else {
            completion_ = value;
            ready_ = true;
        }
        cv_.notify_one();
    }

    AsyncCompletion wait(AsyncStage expected, const CancelToken& cancel,
                         std::chrono::steady_clock::time_point deadline) {
        std::unique_lock<std::mutex> lock(mutex_);
        for (;;) {
            if (cancel.is_cancelled()) return {expected, HttpError::Cancelled, 0};
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) return {expected, HttpError::Timeout, 0};
            if (ready_) {
                ready_ = false;
                if (completion_.error == HttpError::None && completion_.stage != expected)
                    return {expected, HttpError::InvalidState, 0};
                return completion_;
            }
            // Observe linked caller/coordinator tokens without registering or
            // keeping a pointer in a callback. Never wait beyond the deadline.
            cv_.wait_until(lock, std::min(deadline, now + std::chrono::milliseconds(5)));
        }
    }

private:
    std::mutex mutex_;
    std::condition_variable cv_;
    AsyncCompletion completion_{};
    bool ready_ = false;
};

inline HttpError check_abort(const CancelToken& cancel,
                             std::chrono::steady_clock::time_point deadline) noexcept {
    if (cancel.is_cancelled()) return HttpError::Cancelled;
    return std::chrono::steady_clock::now() >= deadline ? HttpError::Timeout : HttpError::None;
}

}  // namespace hagemi::provider_http::detail
