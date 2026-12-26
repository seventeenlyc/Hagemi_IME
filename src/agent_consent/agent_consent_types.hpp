#pragma once

#include <cstddef>
#include <cstdint>
#include <iomanip>
#include <limits>
#include <sstream>
#include <string>

namespace hagemi::agent_consent {

// Injectable monotonic clock (milliseconds). Never depends on wall-clock system time.
class IClock {
public:
    virtual ~IClock() = default;
    virtual std::uint64_t now_ms() const noexcept = 0;
};

enum class ActionKind {
    Unspecified,
    ReadOnlySuggestion,
    ExternalMutation,
};

enum class ProposalState {
    Pending,
    Approved,
    Consumed,
    CancelledOrRevoked,
    Expired,
};

enum class ConsentStatus {
    Ok,
    ExecutionDisabled,
    NoHostContext,
    InvalidInput,
    UnknownActionKind,
    CapacityExceeded,
    NotFound,
    AlreadyApproved,
    AlreadyConsumed,
    CancelledOrRevoked,
    Expired,
    ClockRollback,
    PlanDigestMismatch,
    SessionMismatch,
    RevisionMismatch,
    ScopeMismatch,
    FocusChanged,
    PermissionChanged,
    TokenInvalid,
    InvalidStateTransition,
};

inline const char* consent_status_name(ConsentStatus s) {
    switch (s) {
        case ConsentStatus::Ok: return "ok";
        case ConsentStatus::ExecutionDisabled: return "execution_disabled";
        case ConsentStatus::NoHostContext: return "no_host_context";
        case ConsentStatus::InvalidInput: return "invalid_input";
        case ConsentStatus::UnknownActionKind: return "unknown_action_kind";
        case ConsentStatus::CapacityExceeded: return "capacity_exceeded";
        case ConsentStatus::NotFound: return "not_found";
        case ConsentStatus::AlreadyApproved: return "already_approved";
        case ConsentStatus::AlreadyConsumed: return "already_consumed";
        case ConsentStatus::CancelledOrRevoked: return "cancelled_or_revoked";
        case ConsentStatus::Expired: return "expired";
        case ConsentStatus::ClockRollback: return "clock_rollback";
        case ConsentStatus::PlanDigestMismatch: return "plan_digest_mismatch";
        case ConsentStatus::SessionMismatch: return "session_mismatch";
        case ConsentStatus::RevisionMismatch: return "revision_mismatch";
        case ConsentStatus::ScopeMismatch: return "scope_mismatch";
        case ConsentStatus::FocusChanged: return "focus_changed";
        case ConsentStatus::PermissionChanged: return "permission_changed";
        case ConsentStatus::TokenInvalid: return "token_invalid";
        case ConsentStatus::InvalidStateTransition: return "invalid_state_transition";
    }
    return "unknown";
}

struct ConsentLimits {
    static constexpr std::size_t kMaxIdLen = 64;
    static constexpr std::size_t kMaxTokenIdLen = 64;
    static constexpr std::size_t kMaxScopeLen = 128;
    static constexpr std::size_t kMaxSummaryLen = 256;
    static constexpr std::size_t kMaxPayloadLen = 1024;
    static constexpr std::size_t kMaxPendingProposals = 16;
    static constexpr std::size_t kMaxRetainedTerminal = 64;
    static constexpr std::uint64_t kMinTtlMs = 100;
    static constexpr std::uint64_t kDefaultTtlMs = 15000;
    static constexpr std::uint64_t kMaxTtlMs = 30000;
};

struct ExecutionContext {
    std::string session_id;
    std::uint64_t revision = 0;
    std::string scope;
    std::string focus_id;
    std::uint64_t permission_epoch = 0;

    bool operator==(const ExecutionContext& o) const noexcept {
        return session_id == o.session_id &&
               revision == o.revision &&
               scope == o.scope &&
               focus_id == o.focus_id &&
               permission_epoch == o.permission_epoch;
    }

    bool operator!=(const ExecutionContext& o) const noexcept {
        return !(*this == o);
    }
};

struct ActionProposalInput {
    ActionKind action_kind = ActionKind::Unspecified;
    ExecutionContext context;
    std::string summary;
    std::string immutable_payload;
    std::uint64_t ttl_ms = ConsentLimits::kDefaultTtlMs;
};

// Safe read-only plan returned BEFORE approval. Includes exact immutable payload
// so confirmation UI displays the exact action content (not just a summary and hash).
struct DisplayPlan {
    std::uint64_t instance_id = 0;
    ExecutionContext context;
    std::string proposal_id;
    ActionKind action_kind = ActionKind::Unspecified;
    bool requires_consent = true;
    std::string summary;
    std::string immutable_payload;
    std::string payload_digest_hex; // Display reference only; authoritative check is byte-for-byte
    std::string scope;
    std::uint64_t expires_at_ms = 0;
};

// Single-use in-memory consent token strictly bound to model instance_id,
// exact proposal, action kind, full context, summary, digest, and expiry.
// NOT a cross-process cryptographic token.
struct ConsentToken {
    std::uint64_t instance_id = 0;
    std::string token_id;
    std::string proposal_id;
    ActionKind action_kind = ActionKind::Unspecified;
    ExecutionContext context;
    std::string summary;
    std::string payload_digest_hex;
    std::uint64_t expires_at_ms = 0;
};

struct ProposalResult {
    ConsentStatus status = ConsentStatus::InvalidInput;
    DisplayPlan display_plan;
};

struct ApprovalResult {
    ConsentStatus status = ConsentStatus::InvalidInput;
    ConsentToken token;
};

struct AuthResult {
    ConsentStatus status = ConsentStatus::InvalidInput;
    std::string proposal_id;
    std::string authorized_payload;
    std::string authorized_payload_digest_hex;
};

// --- Validation & deterministic digest helpers ---

inline bool is_safe_bounded_ascii_id(const std::string& s, std::size_t max_len) {
    if (s.empty() || s.size() > max_len) {
        return false;
    }
    for (unsigned char c : s) {
        const bool ok =
            (c >= 'a' && c <= 'z') ||
            (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') ||
            c == '.' || c == '_' || c == ':' || c == '-' || c == '/';
        if (!ok) {
            return false;
        }
    }
    return true;
}

inline bool is_disallowed_control_or_invisible(std::uint32_t cp) {
    if (cp < 0x20u || cp == 0x7Fu) return true;       // ASCII controls
    if (cp >= 0x80u && cp <= 0x9Fu) return true;      // C1 controls
    if (cp == 0x00ADu) return true;                   // Soft hyphen
    if (cp == 0x061Cu) return true;                   // Arabic letter mark
    if (cp == 0x180Eu) return true;                   // Mongolian vowel separator
    if (cp >= 0x200Bu && cp <= 0x200Fu) return true;  // ZWSP/ZWNJ/ZWJ/LRM/RLM
    if (cp >= 0x2028u && cp <= 0x202Eu) return true;  // Line/para sep & BiDi controls
    if (cp >= 0x2060u && cp <= 0x206Fu) return true;  // Word joiner, invisible ops, BiDi isolates
    if (cp == 0x034Fu || cp == 0x115Fu || cp == 0x1160u ||
        cp == 0x17B4u || cp == 0x17B5u || cp == 0x3164u || cp == 0xFFA0u ||
        (cp >= 0x180Bu && cp <= 0x180Fu) || (cp >= 0xFE00u && cp <= 0xFE0Fu) ||
        (cp >= 0x1BCA0u && cp <= 0x1BCA3u) || (cp >= 0x1D173u && cp <= 0x1D17Au) ||
        (cp >= 0xE0000u && cp <= 0xE0FFFu) || (cp >= 0xFDD0u && cp <= 0xFDEFu) ||
        (cp & 0xFFFFu) >= 0xFFFEu) return true;
    if (cp == 0xFEFFu) return true;                   // BOM / ZWNBSP
    if (cp >= 0xFFF9u && cp <= 0xFFFBu) return true;  // Interlinear annotation controls
    return false;
}

inline bool is_whitespace_codepoint(std::uint32_t cp) {
    if (cp == 0x20u || cp == 0x00A0u || cp == 0x1680u || cp == 0x202Fu || cp == 0x205Fu || cp == 0x3000u) {
        return true;
    }
    return (cp >= 0x2000u && cp <= 0x200Au);
}

// Strict RFC-3629 UTF-8 validator rejecting invalid sequences, controls, BiDi/invisible format chars,
// and (when require_visible=true) whitespace-only text.
inline bool is_strict_utf8_text(const std::string& input,
                                std::size_t max_bytes,
                                bool allow_empty,
                                bool require_visible) {
    if (input.empty()) {
        return allow_empty;
    }
    if (input.size() > max_bytes) {
        return false;
    }
    const auto* bytes = reinterpret_cast<const unsigned char*>(input.data());
    const std::size_t len = input.size();
    bool has_visible = false;

    for (std::size_t i = 0; i < len;) {
        const unsigned char b0 = bytes[i];
        std::uint32_t cp = 0;
        std::size_t clen = 0;

        if (b0 < 0x80u) {
            cp = b0;
            clen = 1;
        } else if ((b0 & 0xE0u) == 0xC0u) {
            if (i + 1 >= len) return false;
            const unsigned char b1 = bytes[i + 1];
            if ((b1 & 0xC0u) != 0x80u) return false;
            cp = ((static_cast<std::uint32_t>(b0 & 0x1Fu)) << 6) |
                 static_cast<std::uint32_t>(b1 & 0x3Fu);
            if (cp < 0x80u) return false;
            clen = 2;
        } else if ((b0 & 0xF0u) == 0xE0u) {
            if (i + 2 >= len) return false;
            const unsigned char b1 = bytes[i + 1];
            const unsigned char b2 = bytes[i + 2];
            if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) return false;
            cp = ((static_cast<std::uint32_t>(b0 & 0x0Fu)) << 12) |
                 ((static_cast<std::uint32_t>(b1 & 0x3Fu)) << 6) |
                 static_cast<std::uint32_t>(b2 & 0x3Fu);
            if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) return false;
            clen = 3;
        } else if ((b0 & 0xF8u) == 0xF0u) {
            if (i + 3 >= len) return false;
            const unsigned char b1 = bytes[i + 1];
            const unsigned char b2 = bytes[i + 2];
            const unsigned char b3 = bytes[i + 3];
            if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) return false;
            cp = ((static_cast<std::uint32_t>(b0 & 0x07u)) << 18) |
                 ((static_cast<std::uint32_t>(b1 & 0x3Fu)) << 12) |
                 ((static_cast<std::uint32_t>(b2 & 0x3Fu)) << 6) |
                 static_cast<std::uint32_t>(b3 & 0x3Fu);
            if (cp < 0x10000u || cp > 0x10FFFFu) return false;
            clen = 4;
        } else {
            return false;
        }

        if (is_disallowed_control_or_invisible(cp)) {
            return false;
        }
        if (!is_whitespace_codepoint(cp)) {
            has_visible = true;
        }
        i += clen;
    }

    return require_visible ? has_visible : true;
}

inline bool is_valid_context(const ExecutionContext& ctx) {
    return is_safe_bounded_ascii_id(ctx.session_id, ConsentLimits::kMaxIdLen) &&
           is_safe_bounded_ascii_id(ctx.scope, ConsentLimits::kMaxScopeLen) &&
           is_safe_bounded_ascii_id(ctx.focus_id, ConsentLimits::kMaxIdLen);
}

inline bool constant_time_equal_str(const std::string& a, const std::string& b) noexcept {
    if (a.size() != b.size()) {
        return false;
    }
    unsigned char diff = 0u;
    for (std::size_t i = 0; i < a.size(); ++i) {
        diff |= static_cast<unsigned char>(static_cast<unsigned char>(a[i]) ^
                                           static_cast<unsigned char>(b[i]));
    }
    return diff == 0u;
}

inline void fnv1a_feed_bytes(std::uint64_t& hash, const void* data, std::size_t len) noexcept {
    const auto* bytes = static_cast<const unsigned char*>(data);
    for (std::size_t i = 0; i < len; ++i) {
        hash ^= static_cast<std::uint64_t>(bytes[i]);
        hash *= 1099511628211ull;
    }
}

inline void fnv1a_feed_str(std::uint64_t& hash, const std::string& s) noexcept {
    const std::uint64_t len = static_cast<std::uint64_t>(s.size());
    fnv1a_feed_bytes(hash, &len, sizeof(len));
    if (!s.empty()) {
        fnv1a_feed_bytes(hash, s.data(), s.size());
    }
}

// Display-reference digest only. Authoritative consumption checks full byte-for-byte payload equality.
inline std::string compute_plan_digest_hex(ActionKind kind,
                                           const ExecutionContext& ctx,
                                           const std::string& summary,
                                           const std::string& payload) {
    std::uint64_t h = 14695981039346656037ull;
    const std::uint64_t k = static_cast<std::uint64_t>(kind);
    fnv1a_feed_bytes(h, &k, sizeof(k));
    fnv1a_feed_str(h, ctx.session_id);
    fnv1a_feed_bytes(h, &ctx.revision, sizeof(ctx.revision));
    fnv1a_feed_str(h, ctx.scope);
    fnv1a_feed_str(h, ctx.focus_id);
    fnv1a_feed_bytes(h, &ctx.permission_epoch, sizeof(ctx.permission_epoch));
    fnv1a_feed_str(h, summary);
    fnv1a_feed_str(h, payload);

    std::ostringstream oss;
    oss << std::hex << std::setw(16) << std::setfill('0') << h;
    return oss.str();
}

} // namespace hagemi::agent_consent
