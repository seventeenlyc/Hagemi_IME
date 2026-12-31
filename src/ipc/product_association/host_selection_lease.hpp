#pragma once
#include "association_wire.hpp"
#include <memory>
#include <optional>

namespace hagemi::ipc::product_association {

// In-process facts supplied by the serialized trusted host owner, NOT
// obtained from the Worker reply, the display, or the selection ticket.
struct HostSelectionAuthority {
    pr::RuntimeAuthorityStamp stamp;
    std::uint64_t session = 0, revision = 0, sequence = 0;
    // Borrowed; backing storage must survive this call. Never retain this
    // observation or use it across asynchronous edits.
    std::string_view request_id;
    bool focus_and_permission = false;
};

// One request, one reply, at most one selection and consumption. The
// owning host must serialize this object with its current request, focus
// invalidation and final edit lock. No direct insertion or UI call site.
class HostSelectionLease final {
    struct Marker {};
public:
    class DisplayTicket {
        friend class HostSelectionLease;
        explicit DisplayTicket(std::shared_ptr<const Marker> marker) : marker_(std::move(marker)) {}
        std::shared_ptr<const Marker> marker_;
    };
    class Ticket {
        friend class HostSelectionLease;
        Ticket(std::shared_ptr<const Marker> marker, std::size_t slot)
            : marker_(std::move(marker)), slot_(slot) {}
        std::shared_ptr<const Marker> marker_;
        std::size_t slot_;
    };

    HostSelectionLease(const Request& r, std::uint64_t start, std::uint64_t deadline)
        : reply_gate_(std::make_unique<ReplyGate>(r,start,deadline)), stamp_(r.stamp), session_(r.session_id),
          revision_(r.revision_id), sequence_(r.request_seq), id_(r.request_id),
          last_(start), marker_(std::make_shared<Marker>()) {}
    HostSelectionLease(const HostSelectionLease&) = delete;
    HostSelectionLease& operator=(const HostSelectionLease&) = delete;
    ~HostSelectionLease() { cancel(); }

    bool receive(std::string_view frame, const HostSelectionAuthority& current,
                 std::uint64_t now) {
        if (state_ != State::Waiting || !check(current,now)) {
            cancel(); return false;
        }
        if (!reply_gate_->receive(frame,current.stamp,current.session,current.revision,
                                  current.sequence,current.request_id,now,reply_) ||
            reply_.candidates.empty()) {
            cancel(); return false;
        }
        reply_gate_.reset(); // erase the retained request when decoding ends
        state_ = State::Ready;
        return true;
    }

    // The caller must erase any copied display snapshot on invalidation.
    std::optional<DisplayTicket> visible(const HostSelectionAuthority& current, std::uint64_t now,
                 std::vector<std::string>& out) {
        detail::wipe_candidates(out);
        if (!check(current,now) || state_ != State::Ready) return {};
        try { out = reply_.candidates; return DisplayTicket(marker_); }
        catch (...) { detail::wipe_candidates(out); cancel(); return {}; }
    }

    // Only a host-confirmed, explicit configured AI selection gesture may
    // create a ticket. Native number/space and direct provider output cannot.
    std::optional<Ticket> select(const DisplayTicket& display, std::size_t slot, bool explicit_gesture,
                                 const HostSelectionAuthority& current,
                                 std::uint64_t now) {
        if (!check(current,now) || state_ != State::Ready ||
            !explicit_gesture || display.marker_ != marker_ || slot >= reply_.candidates.size()) return {};
        state_ = State::Selected;
        slot_ = slot;
        return Ticket(marker_,slot);
    }

    // Must be called while holding the actual host edit lock, with newly
    // sampled authority. Output is text for that edit only, not a direct
    // commit capability. Never insert it later outside the serialized edit.
    bool consume(const Ticket& ticket,const HostSelectionAuthority& current,
                 std::uint64_t now,std::string& text) {
        ph::wipe_string(text);
        if (!check(current,now) || state_ != State::Selected ||
            ticket.marker_ != marker_ || ticket.slot_ != slot_ ||
            slot_ >= reply_.candidates.size()) {
            cancel(); return false;
        }
        try { text=reply_.candidates[slot_]; }
        catch (...) { ph::wipe_string(text); cancel(); return false; }
        cancel(); // ticket cannot be consumed again, even if edit fails
        return true;
    }

    // Effective host-monotonic expiry from ReplyGate, including the
    // worker-reported shorter TTL. Capture before any consuming operation.
    std::uint64_t effective_expiry_ms() const noexcept {
        return state_==State::Ready || state_==State::Selected ? reply_.expires_at_host_ms : 0;
    }

    void cancel() noexcept {
        reply_gate_.reset();
        reply_.clear();
        state_=State::Closed;
    }

private:
    enum class State { Waiting, Ready, Selected, Closed };
    bool check(const HostSelectionAuthority& a,std::uint64_t now) {
        if (state_==State::Closed) return false;
        const bool expiry = state_ != State::Waiting &&
            now >= reply_.expires_at_host_ms;
        if (now < last_ || expiry || !a.focus_and_permission ||
            !same_authority(stamp_,a.stamp) || a.session!=session_ ||
            a.revision!=revision_ || a.sequence!=sequence_ ||
            a.request_id!=id_) {
            cancel(); return false;
        }
        last_=now;
        return true;
    }
    std::unique_ptr<ReplyGate> reply_gate_;
    pr::RuntimeAuthorityStamp stamp_;
    std::uint64_t session_, revision_, sequence_;
    std::string id_;
    std::uint64_t last_;
    std::shared_ptr<const Marker> marker_;
    Reply reply_;
    State state_=State::Waiting;
    std::size_t slot_=0;
};
} // namespace hagemi::ipc::product_association
