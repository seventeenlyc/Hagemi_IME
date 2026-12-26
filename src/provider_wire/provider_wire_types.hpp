#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <unordered_set>
#include <vector>

namespace hagemi::provider_wire {

enum class ProviderKind {
    Unspecified,
    OpenAiCompatible,
    Gemini,
};

enum class ContextAuthState {
    Unknown,
    Unauthorized,
    SensitiveBlocked,
    AuthorizedMinimal,
};

enum class WireError {
    Ok,
    Cancelled,
    CloudDisabled,
    InvalidProvider,
    InvalidModelId,
    InvalidPinyin,
    InvalidTokenBudget,
    ContextDeniedOrUnknown,
    ContextTooLong,
    InvalidRequestId,
    ResponseTooLarge,
    JsonDepthExceeded,
    JsonArrayLimitExceeded,
    JsonObjectLimitExceeded,
    JsonTotalNodeLimitExceeded,
    JsonDuplicateKey,
    JsonStringLimitExceeded,
    JsonMalformed,
    UnexpectedExtraField,
    MultipleResponsesRejected,
    ToolCallRejected,
    FinishReasonRejected,
    RefusalRejected,
    SafetyBlocked,
    InvalidCandidate,
    InvalidPayloadSchema,
};

inline const char* wire_error_name(WireError err) {
    switch (err) {
        case WireError::Ok: return "ok";
        case WireError::Cancelled: return "cancelled";
        case WireError::CloudDisabled: return "cloud_disabled";
        case WireError::InvalidProvider: return "invalid_provider";
        case WireError::InvalidModelId: return "invalid_model_id";
        case WireError::InvalidPinyin: return "invalid_pinyin";
        case WireError::InvalidTokenBudget: return "invalid_token_budget";
        case WireError::ContextDeniedOrUnknown: return "context_denied_or_unknown";
        case WireError::ContextTooLong: return "context_too_long";
        case WireError::InvalidRequestId: return "invalid_request_id";
        case WireError::ResponseTooLarge: return "response_too_large";
        case WireError::JsonDepthExceeded: return "json_depth_exceeded";
        case WireError::JsonArrayLimitExceeded: return "json_array_limit_exceeded";
        case WireError::JsonObjectLimitExceeded: return "json_object_limit_exceeded";
        case WireError::JsonTotalNodeLimitExceeded: return "json_total_node_limit_exceeded";
        case WireError::JsonDuplicateKey: return "json_duplicate_key";
        case WireError::JsonStringLimitExceeded: return "json_string_limit_exceeded";
        case WireError::JsonMalformed: return "json_malformed";
        case WireError::UnexpectedExtraField: return "unexpected_extra_field";
        case WireError::MultipleResponsesRejected: return "multiple_responses_rejected";
        case WireError::ToolCallRejected: return "tool_call_rejected";
        case WireError::FinishReasonRejected: return "finish_reason_rejected";
        case WireError::RefusalRejected: return "refusal_rejected";
        case WireError::SafetyBlocked: return "safety_blocked";
        case WireError::InvalidCandidate: return "invalid_candidate";
        case WireError::InvalidPayloadSchema: return "invalid_payload_schema";
    }
    return "unknown_error";
}

// Strict resource & protocol limits for untrusted model responses.
struct WireLimits {
    static constexpr std::size_t kMinPinyinLen = 1;
    static constexpr std::size_t kMaxPinyinLen = 64;
    static constexpr std::size_t kMaxModelIdLen = 128;
    static constexpr std::size_t kMaxRequestIdLen = 128;
    static constexpr std::size_t kMaxContextBytes = 256;
    static constexpr std::size_t kMaxContextCodepoints = 128;
    static constexpr std::size_t kMinOutputTokens = 16;
    static constexpr std::size_t kDefaultOutputTokens = 128;
    static constexpr std::size_t kMaxOutputTokens = 256;
    static constexpr std::size_t kMaxCandidates = 3;
    static constexpr std::size_t kMaxCandidateBytes = 128;
    static constexpr std::size_t kMaxCandidateCodepoints = 32;
    static constexpr std::size_t kMaxResponseBytes = 16384;
    static constexpr std::size_t kMaxJsonDepth = 8;
    static constexpr std::size_t kMaxArrayElements = 16;
    static constexpr std::size_t kMaxObjectMembers = 24;
    static constexpr std::size_t kMaxTotalKeys = 128;
    static constexpr std::size_t kMaxTotalValues = 256;
    static constexpr std::size_t kMaxStringCount = 96;
    static constexpr std::size_t kMaxSingleStringBytes = 2048;
    static constexpr std::size_t kMaxMetadataStringBytes = 256;
};

struct WireRequestInput {
    std::string request_id;
    ProviderKind provider = ProviderKind::Unspecified;
    std::string model_id;                                   // Explicit caller-provided; never hardcoded or concatenated into URLs here
    std::string pinyin;                                     // 1..64 ASCII letters/apostrophe
    bool cloud_calls_enabled = false;                       // Default OFF: fail-closed unless explicitly enabled
    bool include_context = false;                           // Default OFF
    std::string minimal_context;                            // Never sent unless include_context && AuthorizedMinimal
    ContextAuthState context_auth = ContextAuthState::Unknown;
    std::size_t max_output_tokens = WireLimits::kDefaultOutputTokens; // Bounded [kMinOutputTokens, kMaxOutputTokens]
    bool cancelled = false;
};

struct WireRequestResult {
    bool ok = false;
    WireError error = WireError::Ok;
    std::string request_id;
    ProviderKind provider = ProviderKind::Unspecified;
    std::string model_id;  // Validated identifier kept separate so upper layer never trusts raw URL concatenation
    std::size_t max_output_tokens = 0;
    std::string body_json; // Contains no credential fields; this adapter never reads credential stores or logs raw text
};

struct WireParseResult {
    bool ok = false;
    WireError error = WireError::Ok;
    std::string request_id;
    bool cancelled = false;
    std::vector<std::string> candidates; // 0..3 strictly validated, deduplicated plain-text strings; empty on any error
};

// --- Validation helpers ---

inline bool is_valid_ascii_pinyin(const std::string& pinyin) {
    if (pinyin.size() < WireLimits::kMinPinyinLen || pinyin.size() > WireLimits::kMaxPinyinLen) {
        return false;
    }
    bool previous_separator = true;
    for (unsigned char c : pinyin) {
        if (c == '\'' && previous_separator) return false;
        previous_separator = (c == '\'');
        const bool ok =
            (c >= 'a' && c <= 'z') ||
            (c >= 'A' && c <= 'Z') ||
            (c == '\'');
        if (!ok) {
            return false;
        }
    }
    return !previous_separator;
}

inline bool is_valid_identifier(const std::string& id, std::size_t max_len) {
    if (id.empty() || id.size() > max_len) {
        return false;
    }
    for (unsigned char c : id) {
        const bool ok =
            (c >= 'a' && c <= 'z') ||
            (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') ||
            c == '.' || c == '_' || c == ':' || c == '/' || c == '-';
        if (!ok) {
            return false;
        }
    }
    return true;
}

// Gemini path ID is a single segment (optional documented models/ prefix).
// OpenAI-compatible IDs are body-only and may contain provider namespaces.
inline bool is_valid_gemini_model(const std::string& id) {
    if (!is_valid_identifier(id, WireLimits::kMaxModelIdLen)) return false;
    const std::size_t offset = id.compare(0,7,"models/")==0 ? 7 : 0;
    if (id.size()==offset || id[offset]=='.' || id.find("..",offset)!=std::string::npos) return false;
    for (std::size_t i=offset;i<id.size();++i) {
        if(id[i]=='/' || id[i]==':') return false;
    }
    return true;
}

// Rejects ASCII/C1 controls, invisible format characters, line/paragraph separators, and BiDi controls.
inline bool is_disallowed_control_or_invisible(std::uint32_t cp) {
    if (cp < 0x20u || cp == 0x7Fu) return true;       // ASCII controls
    if (cp >= 0x80u && cp <= 0x9Fu) return true;      // C1 controls
    if (cp == 0x00ADu) return true;                   // Soft hyphen
    if (cp == 0x061Cu) return true;                   // Arabic letter mark
    if (cp == 0x180Eu) return true;                   // Mongolian vowel separator
    if (cp >= 0x200Bu && cp <= 0x200Fu) return true;  // ZWSP/ZWNJ/ZWJ/LRM/RLM
    if (cp >= 0x2028u && cp <= 0x202Eu) return true;  // Line/para sep & BiDi embedding/overrides
    if (cp >= 0x2060u && cp <= 0x206Fu) return true;  // Word joiner, invisible ops, BiDi isolates
    if (cp == 0xFEFFu) return true;                   // BOM / ZWNBSP
    if (cp >= 0xFFF9u && cp <= 0xFFFBu) return true;
    if (cp == 0x034Fu || cp == 0x115Fu || cp == 0x1160u || cp == 0x3164u ||
        cp == 0x2800u || cp == 0xFFA0u) return true;  // joiner / blank presentation
    if ((cp >= 0xFE00u && cp <= 0xFE0Fu) || (cp >= 0xE0100u && cp <= 0xE01EFu) ||
        (cp >= 0xE0000u && cp <= 0xE007Fu)) return true; // invisible selectors/tags
    if ((cp >= 0xFDD0u && cp <= 0xFDEFu) || (cp & 0xFFFFu) >= 0xFFFEu) return true; // noncharacters  // Interlinear annotation controls
    return false;
}

inline bool is_whitespace_codepoint(std::uint32_t cp) {
    if (cp == 0x20u || cp == 0x00A0u || cp == 0x1680u || cp == 0x202Fu || cp == 0x205Fu || cp == 0x3000u) {
        return true;
    }
    return (cp >= 0x2000u && cp <= 0x200Au);
}

// Strict RFC-3629 UTF-8 validator. Rejects overlongs, surrogates, >U+10FFFF, truncated sequences,
// control/BiDi/invisible format codepoints, and (when require_visible=true) whitespace-only strings.
inline bool is_safe_utf8_text(const std::string& input,
                              std::size_t max_bytes,
                              std::size_t max_codepoints,
                              bool require_visible = true) {
    if (input.empty() || input.size() > max_bytes) {
        return false;
    }

    const auto* bytes = reinterpret_cast<const unsigned char*>(input.data());
    const std::size_t len = input.size();
    std::size_t codepoints = 0;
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
        ++codepoints;
        if (codepoints > max_codepoints) {
            return false;
        }
        i += clen;
    }

    return require_visible ? has_visible : true;
}

inline WireError validate_request_input(const WireRequestInput& req) {
    if (req.cancelled) {
        return WireError::Cancelled;
    }
    if (!req.cloud_calls_enabled) {
        return WireError::CloudDisabled;
    }
    if (!is_valid_identifier(req.request_id, WireLimits::kMaxRequestIdLen)) {
        return WireError::InvalidRequestId;
    }
    if (req.provider != ProviderKind::OpenAiCompatible && req.provider != ProviderKind::Gemini) {
        return WireError::InvalidProvider;
    }
    if (!is_valid_identifier(req.model_id, WireLimits::kMaxModelIdLen) ||
        (req.provider==ProviderKind::Gemini && !is_valid_gemini_model(req.model_id))) {
        return WireError::InvalidModelId;
    }
    if (!is_valid_ascii_pinyin(req.pinyin)) {
        return WireError::InvalidPinyin;
    }
    if (req.max_output_tokens < WireLimits::kMinOutputTokens ||
        req.max_output_tokens > WireLimits::kMaxOutputTokens) {
        return WireError::InvalidTokenBudget;
    }
    // Fail-closed: if context is unauthorized, sensitive, or unknown, refuse request generation.
    if (req.context_auth != ContextAuthState::AuthorizedMinimal) {
        return WireError::ContextDeniedOrUnknown;
    }
    if (req.include_context) {
        if (!is_safe_utf8_text(req.minimal_context, WireLimits::kMaxContextBytes, WireLimits::kMaxContextCodepoints, false)) {
            return WireError::ContextTooLong;
        }
    }
    return WireError::Ok;
}

// Fail-closed whole-packet candidate validation:
// - If ANY element is invalid (bad UTF-8, control/BiDi/invisible, whitespace-only, overlong),
//   clears out_candidates and returns WireError::InvalidCandidate.
// - Valid duplicates are stably deduplicated (first occurrence kept).
// - Valid empty input returns WireError::Ok with 0 candidates.
inline WireError validate_and_dedup_candidates(const std::vector<std::string>& raw,
                                               std::vector<std::string>& out_candidates) {
    out_candidates.clear();
    if (raw.size() > WireLimits::kMaxCandidates) {
        return WireError::InvalidPayloadSchema;
    }
    std::unordered_set<std::string> seen;
    for (const auto& s : raw) {
        if (!is_safe_utf8_text(s, WireLimits::kMaxCandidateBytes, WireLimits::kMaxCandidateCodepoints, true)) {
            out_candidates.clear();
            return WireError::InvalidCandidate;
        }
        if (seen.insert(s).second) {
            out_candidates.push_back(s);
        }
    }
    return WireError::Ok;
}

} // namespace hagemi::provider_wire
