#pragma once
// Phase A only: deterministic, single-thread-owned offline AI shelf model.
// Does not touch Rime candidates, TSF, system focus, IPC, or any network API.
#include "ai_worker/privacy_guard.hpp"
#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <vector>
#include <utility>
#include <cstddef>

namespace hagemi::shelf {
using Tick = std::uint64_t;
struct SessionKey {
    std::uint64_t instance{}, session{}, revision{}, request{};
    friend bool operator==(const SessionKey& a, const SessionKey& b) {
        return a.instance==b.instance && a.session==b.session &&
               a.revision==b.revision && a.request==b.request;
    }
};
enum class State { Idle, Debouncing, InFlight, Ready, Committing, Degraded };
struct Gate {
    ai::InputPrivacyContext privacy{};
    bool opt_in = false;
    bool secure_or_remote = true; // unknown/secure/remote default deny
    bool app_whitelisted = false;
    bool allows() const {
        return opt_in && app_whitelisted && !secure_or_remote && !privacy.should_block_ai();
    }
};
struct Request {
    SessionKey key;
    std::string preedit;
    Tick deadline;
};
struct Candidate {
    std::string text;
};
struct Ticket {
    SessionKey key;
    std::size_t slot{};
};

// Strict UTF-8, no C0/C1, bidi formatting or invisible text controls.
// Bound byte count well below the transport frame limit.
inline bool safe_candidate(const std::string& text) {
    if (text.empty() || text.size() > 256) return false;
    for (std::size_t i = 0; i < text.size();) {
        const auto c = static_cast<unsigned char>(text[i++]);
        std::uint32_t cp = c;
        unsigned n = 0;
        if (c < 0x80) {}
        else if (c >= 0xc2 && c <= 0xdf) { n = 1; cp = c & 0x1f; }
        else if (c >= 0xe0 && c <= 0xef) { n = 2; cp = c & 0x0f; }
        else if (c >= 0xf0 && c <= 0xf4) { n = 3; cp = c & 7; }
        else return false;
        const unsigned original = n;
        if (i + n > text.size()) return false;
        while (n > 0) {
            --n;
            const auto x = static_cast<unsigned char>(text[i++]);
            if ((x & 0xc0) != 0x80) return false;
            cp = (cp << 6) | (x & 0x3f);
        }
        if ((original == 1 && cp < 0x80) || (original == 2 && cp < 0x800) ||
            (original == 3 && cp < 0x10000) || cp > 0x10ffff ||
            (cp >= 0xd800 && cp <= 0xdfff) || cp < 0x20 ||
            (cp >= 0x7f && cp <= 0x9f) || (cp >= 0x200b && cp <= 0x200f) ||
            (cp >= 0x2028 && cp <= 0x202e) || (cp >= 0x2060 && cp <= 0x206f) ||
            cp == 0xfeff) return false;
    }
    return true;
}

class Session final {
public:
    explicit Session(std::uint64_t instance_nonce) : instance_(instance_nonce) {}
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    State state() const { return state_; }
    // Draw only after revalidating the current focus and policy; caller owns
    // the returned snapshot and must erase it on any subsequent invalidation.
    std::vector<Candidate> visible(std::uint64_t focus, const Gate& gate, Tick now) {
        if (!live(focus, gate, now) || state_ != State::Ready) return {};
        return candidates_;
    }

    // A focus generation is a caller-supplied opaque local ID, not a HWND/path.
    // New composition opens a new session. Caller supplies live verified Gate.
    bool begin(std::uint64_t focus, const Gate& gate, const std::string& preedit, Tick now) {
        cancel();
        if (!clock(now) || !focus || !instance_ || !gate.allows() || !safe_preedit(preedit) ||
            sessions_ == max_value()) return false;
        key_ = {instance_, ++sessions_, 1, 0};
        focus_ = focus;
        input_ = preedit;
        return debounce(now);
    }
    // Called for EVERY composition/caret/context/policy revision, even same text.
    bool revise(std::uint64_t focus, const Gate& gate, const std::string& preedit, Tick now) {
        if (!live(focus, gate, now) || !safe_preedit(preedit) ||
            key_.revision == max_value()) { cancel(); return false; }
        ++key_.revision;
        key_.request = 0;
        input_ = preedit;
        return debounce(now);
    }
    std::optional<Request> due(std::uint64_t focus, const Gate& gate, Tick now) {
        if (!live(focus, gate, now)) return {};
        if (state_ != State::Debouncing || now < due_at_) return {};
        if (requests_ == max_value() || now > max_value() - kDeadline) { cancel(); return {}; }
        key_.request = ++requests_;
        expires_ = now + kDeadline;
        state_ = State::InFlight;
        return Request{key_, std::move(input_), expires_};
    }
    bool accept(const SessionKey& key, const std::vector<Candidate>& rows,
                std::uint64_t focus, const Gate& gate, Tick now) {
        if (!live(focus, gate, now) || state_ != State::InFlight || !(key == key_)) return false;
        if (rows.empty() || rows.size() > 3) { degrade(); return false; }
        for (std::size_t i = 0; i < rows.size(); ++i) {
            if (!safe_candidate(rows[i].text)) { degrade(); return false; }
            for (std::size_t j = 0; j < i; ++j)
                if (rows[i].text == rows[j].text) { degrade(); return false; }
        }
        candidates_ = rows;
        state_ = State::Ready;
        return true;
    }
    void provider_failed(const SessionKey& key, std::uint64_t focus, const Gate& gate, Tick now) {
        if (live(focus, gate, now) && state_ == State::InFlight && key == key_) degrade();
    }
    // Call when processing explicitly configured AI selection, never native number/space.
    std::optional<Ticket> select(std::size_t slot, bool explicit_user_action,
                                 std::uint64_t focus, const Gate& gate, Tick now) {
        if (!live(focus, gate, now) || !explicit_user_action || state_ != State::Ready ||
            slot >= candidates_.size()) return {};
        state_ = State::Committing;
        selected_slot_ = slot;
        return Ticket{key_, slot};
    }
    // Recheck inside actual edit lock immediately before insertion. Ticket never
    // carries text. Only this call can consume it; native integration not yet wired.
    std::optional<std::string> consume(const Ticket& ticket, std::uint64_t focus,
                                       const Gate& gate, Tick now) {
        if (!live(focus, gate, now) || state_ != State::Committing ||
            !(ticket.key == key_) || ticket.slot != selected_slot_ ||
            ticket.slot >= candidates_.size()) return {};
        std::string text = std::move(candidates_[ticket.slot].text);
        cancel();
        return text;
    }
    void tick(std::uint64_t focus, const Gate& gate, Tick now) { (void)live(focus, gate, now); }
    // Native commit, composition end, focus loss, explicit disable or abort.
    void cancel() {
        state_ = State::Idle; focus_ = 0; key_ = {};
        candidates_.clear(); input_.clear(); due_at_ = expires_ = 0; selected_slot_ = 0;
    }
private:
    static constexpr Tick kDebounce = 150, kDeadline = 500; // mock only
    static constexpr Tick max_value() { return (std::numeric_limits<Tick>::max)(); }
    static bool safe_preedit(const std::string& p) {
        return !p.empty() && p.size() <= 64 &&
            std::all_of(p.begin(),p.end(),[](char c){ return c >= 'a' && c <= 'z'; });
    }
    bool clock(Tick now) {
        if (now < last_) { cancel(); return false; }
        last_ = now; return true;
    }
    bool live(std::uint64_t focus, const Gate& gate, Tick now) {
        if (!clock(now) || !focus || focus != focus_ || !gate.allows()) { cancel(); return false; }
        if ((state_ == State::InFlight || state_ == State::Ready || state_ == State::Committing)
            && now >= expires_) { degrade(); return false; }
        return state_ != State::Idle;
    }
    bool debounce(Tick now) {
        if (now > max_value() - kDebounce) { cancel(); return false; }
        candidates_.clear(); selected_slot_ = 0; expires_ = 0;
        due_at_ = now + kDebounce; state_ = State::Debouncing; return true;
    }
    void degrade() {
        candidates_.clear(); input_.clear(); selected_slot_ = 0; state_ = State::Degraded;
    }
    std::uint64_t instance_{}, sessions_{}, requests_{}, focus_{};
    SessionKey key_{};
    Tick last_{}, due_at_{}, expires_{};
    std::size_t selected_slot_{};
    State state_ = State::Idle;
    std::string input_;
    std::vector<Candidate> candidates_;
};
} // namespace hagemi::shelf
