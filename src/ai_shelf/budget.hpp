#pragma once
// Phase A deterministic fake-provider budget/circuit model.
// Estimated token counts are NOT actual money or billing guarantees.
#include <cstdint>
#include <limits>
#include <optional>

namespace hagemi::shelf {
struct BudgetLimits {
    std::uint64_t calls_per_day = 0, tokens_per_day = 0;
    std::uint64_t interval_ms = 1000;
};
class Budget final {
public:
    explicit Budget(BudgetLimits limits) : limits_(limits) {}
    // One in-flight reservation. Cancellation also counts (no refunds);
    // authenticated monotonic day/time must be supplied by the future owner.
    std::optional<std::uint64_t> reserve(std::uint64_t day, std::uint64_t now, std::uint64_t tokens) {
        if (!observe(now) || !day || day < day_ || pending_ || !tokens) return {};
        if (day > day_) { day_ = day; calls_ = used_ = 0; }
        if (now < next_ || now < open_until_ || calls_ >= limits_.calls_per_day ||
            tokens > limits_.tokens_per_day - used_ || seq_ == max_value() ||
            now > max_value() - limits_.interval_ms) return {};
        ++calls_; used_ += tokens; next_ = now + limits_.interval_ms;
        pending_ = ++seq_;
        return pending_;
    }
    enum class Outcome { Success, Failure, Cancelled };
    bool finish(std::uint64_t reservation, std::uint64_t now, Outcome outcome) {
        if (!observe(now) || !pending_ || reservation != pending_) return false;
        pending_ = 0;
        if (outcome == Outcome::Success) failures_ = 0;
        else if (outcome == Outcome::Failure && ++failures_ >= 3) {
            open_until_ = now > max_value() - 60000 ? max_value() : now + 60000;
            failures_ = 0;
        }
        return true;
    }
    std::uint64_t calls() const { return calls_; }
    std::uint64_t tokens() const { return used_; }
private:
    static constexpr std::uint64_t max_value() { return (std::numeric_limits<std::uint64_t>::max)(); }
    bool observe(std::uint64_t now) {
        if (now < last_) return false;
        last_ = now;
        return true;
    }
    BudgetLimits limits_;
    std::uint64_t day_{}, last_{}, next_{}, calls_{}, used_{}, open_until_{}, pending_{}, seq_{};
    unsigned failures_{};
};
} // namespace hagemi::shelf
