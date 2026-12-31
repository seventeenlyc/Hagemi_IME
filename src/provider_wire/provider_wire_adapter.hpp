#pragma once

#include "provider_wire_types.hpp"

// Pinned mature JSON library: nlohmann/json v3.12.0 (MIT License, GPL-3.0 compatible)
// Release: https://github.com/nlohmann/json/releases (commit 55f9368, 2025-04-11)
// SHA-256 (json.hpp): aaf127c04cb31c406e5b04a63f1ae89369fccde6d8fa7cdda1ed4f32dfc5de63
#include <nlohmann/json.hpp>

#include <cmath>
#include <string>
#include <unordered_set>
#include <vector>

namespace hagemi::provider_wire {

namespace detail {

// Pre-DOM SAX guard with a true object/array frame stack:
// - Counts each direct array element exactly once (object fields and descendants do NOT count as array elements).
// - Rejects duplicate keys within each object (including JSON-escape-equivalent keys, since SAX decodes keys).
// - Enforces depth, per-array length, per-object member count, total key/value count, string count, and string length limits.
// - Never lets exceptions escape.
struct StrictBoundsSax : public nlohmann::json_sax<nlohmann::json> {
    enum class FrameKind {
        Object,
        Array,
    };

    struct Frame {
        FrameKind kind;
        std::size_t count = 0;                 // direct array elements or object members
        std::unordered_set<std::string> keys;  // only used when kind == Object
    };

    std::vector<Frame> stack;
    std::size_t total_keys = 0;
    std::size_t total_values = 0;
    std::size_t string_count = 0;
    WireError error = WireError::Ok;

    bool fail(WireError e) {
        if (error == WireError::Ok) {
            error = e;
        }
        return false;
    }

    // Registers a value in the enclosing container (if any) and checks total value budget.
    // For Object frames, the member count was already incremented in key().
    bool register_value() {
        ++total_values;
        if (total_values > WireLimits::kMaxTotalValues) {
            return fail(WireError::JsonTotalNodeLimitExceeded);
        }
        if (!stack.empty() && stack.back().kind == FrameKind::Array) {
            ++stack.back().count;
            if (stack.back().count > WireLimits::kMaxArrayElements) {
                return fail(WireError::JsonArrayLimitExceeded);
            }
        }
        return true;
    }

    bool null() override { return register_value(); }
    bool boolean(bool) override { return register_value(); }
    bool number_integer(number_integer_t) override { return register_value(); }
    bool number_unsigned(number_unsigned_t) override { return register_value(); }
    bool number_float(number_float_t val, const string_t&) override {
        if (!std::isfinite(val)) {
            return fail(WireError::JsonMalformed);
        }
        return register_value();
    }

    bool string(string_t& val) override {
        if (!register_value()) return false;
        ++string_count;
        if (string_count > WireLimits::kMaxStringCount || val.size() > WireLimits::kMaxSingleStringBytes) {
            return fail(WireError::JsonStringLimitExceeded);
        }
        return true;
    }

    bool binary(binary_t&) override { return fail(WireError::JsonMalformed); }

    bool start_object(std::size_t) override {
        if (!register_value()) return false;
        if (stack.size() + 1 > WireLimits::kMaxJsonDepth) {
            return fail(WireError::JsonDepthExceeded);
        }
        stack.push_back(Frame{FrameKind::Object, 0, {}});
        return true;
    }

    bool key(string_t& val) override {
        if (stack.empty() || stack.back().kind != FrameKind::Object) {
            return fail(WireError::JsonMalformed);
        }
        if (val.size() > WireLimits::kMaxSingleStringBytes) {
            return fail(WireError::JsonStringLimitExceeded);
        }
        ++total_keys;
        if (total_keys > WireLimits::kMaxTotalKeys) {
            return fail(WireError::JsonTotalNodeLimitExceeded);
        }
        Frame& top = stack.back();
        ++top.count;
        if (top.count > WireLimits::kMaxObjectMembers) {
            return fail(WireError::JsonObjectLimitExceeded);
        }
        // Reject duplicate keys within the same object (including escape-equivalent decoded keys).
        if (!top.keys.insert(val).second) {
            return fail(WireError::JsonDuplicateKey);
        }
        return true;
    }

    bool end_object() override {
        if (stack.empty() || stack.back().kind != FrameKind::Object) {
            return fail(WireError::JsonMalformed);
        }
        stack.pop_back();
        return true;
    }

    bool start_array(std::size_t) override {
        if (!register_value()) return false;
        if (stack.size() + 1 > WireLimits::kMaxJsonDepth) {
            return fail(WireError::JsonDepthExceeded);
        }
        stack.push_back(Frame{FrameKind::Array, 0, {}});
        return true;
    }

    bool end_array() override {
        if (stack.empty() || stack.back().kind != FrameKind::Array) {
            return fail(WireError::JsonMalformed);
        }
        stack.pop_back();
        return true;
    }

    bool parse_error(std::size_t, const std::string&, const nlohmann::detail::exception&) override {
        return fail(WireError::JsonMalformed);
    }
};

inline bool has_only_keys(const nlohmann::json& obj, const std::unordered_set<std::string>& allowed) {
    if (!obj.is_object()) return false;
    for (auto it = obj.begin(); it != obj.end(); ++it) {
        if (allowed.find(it.key()) == allowed.end()) {
            return false;
        }
    }
    return true;
}

inline const nlohmann::json* find_field(const nlohmann::json& obj, const char* key) {
    if (!obj.is_object()) return nullptr;
    const auto it = obj.find(key);
    if (it == obj.end()) return nullptr;
    return &(*it);
}

inline bool is_non_negative_int(const nlohmann::json& val) {
    if (val.is_boolean()) return false;
    if (val.is_number_unsigned()) return true;
    if (val.is_number_integer()) {
        return val.get<std::int64_t>() >= 0;
    }
    return false;
}

inline bool is_bounded_metadata_string(const nlohmann::json& val) {
    return val.is_string() && val.get_ref<const std::string&>().size() <= WireLimits::kMaxMetadataStringBytes;
}

inline bool is_zero_index(const nlohmann::json& val) {
    if (val.is_boolean()) return false;
    if (val.is_number_unsigned()) return val.get<std::uint64_t>() == 0u;
    if (val.is_number_integer()) return val.get<std::int64_t>() == 0;
    return false;
}

inline bool validate_int_map_object(const nlohmann::json& obj,
                                    const std::unordered_set<std::string>& allowed_keys) {
    if (!has_only_keys(obj, allowed_keys)) return false;
    for (auto it = obj.begin(); it != obj.end(); ++it) {
        if (!is_non_negative_int(it.value())) return false;
    }
    return true;
}

// Strict validation for optional OpenAI-compatible usage metadata.
inline bool validate_openai_usage(const nlohmann::json& usage) {
    static const std::unordered_set<std::string> kUsageKeys = {
        "prompt_tokens", "completion_tokens", "total_tokens",
        "prompt_tokens_details", "completion_tokens_details"
    };
    static const std::unordered_set<std::string> kPromptDetailsKeys = {
        "cached_tokens", "audio_tokens"
    };
    static const std::unordered_set<std::string> kCompletionDetailsKeys = {
        "reasoning_tokens", "audio_tokens",
        "accepted_prediction_tokens", "rejected_prediction_tokens"
    };
    if (!has_only_keys(usage, kUsageKeys)) return false;
    for (auto it = usage.begin(); it != usage.end(); ++it) {
        if (it.key() == "prompt_tokens_details") {
            if (!validate_int_map_object(it.value(), kPromptDetailsKeys)) return false;
        } else if (it.key() == "completion_tokens_details") {
            if (!validate_int_map_object(it.value(), kCompletionDetailsKeys)) return false;
        } else {
            if (!is_non_negative_int(it.value())) return false;
        }
    }
    return true;
}

// Strict validation for optional Gemini usageMetadata.
inline bool validate_gemini_usage_metadata(const nlohmann::json& usage) {
    static const std::unordered_set<std::string> kCountKeys = {
        "promptTokenCount", "candidatesTokenCount", "totalTokenCount",
        "cachedContentTokenCount", "thoughtsTokenCount", "toolUsePromptTokenCount"
    };
    static const std::unordered_set<std::string> kDetailKeys = {
        "promptTokensDetails", "cacheTokensDetails", "candidatesTokensDetails", "toolUsePromptTokensDetails"
    };
    if (!usage.is_object()) return false;
    for (auto it=usage.begin(); it!=usage.end(); ++it) {
        if (kCountKeys.count(it.key())) {
            if (!is_non_negative_int(it.value())) return false;
        } else if (kDetailKeys.count(it.key())) {
            if (!it.value().is_array()) return false;
            for (const auto& entry : it.value()) {
                if (!has_only_keys(entry, {"modality", "tokenCount"})) return false;
                const auto* modality=find_field(entry,"modality");
                const auto* count=find_field(entry,"tokenCount");
                if (!modality || !is_bounded_metadata_string(*modality) ||
                    !count || !is_non_negative_int(*count)) return false;
            }
        } else if (it.key()=="serviceTier") {
            if (!is_bounded_metadata_string(it.value())) return false;
        } else return false;
    }
    return true;
}

// Strict validation for optional Gemini safetyRatings; returns SafetyBlocked if blocked == true.
inline WireError validate_gemini_safety_ratings(const nlohmann::json& ratings) {
    static const std::unordered_set<std::string> kRatingKeys = {
        "category", "probability", "severity", "blocked"
    };
    if (!ratings.is_array() || ratings.size() > WireLimits::kMaxArrayElements) {
        return WireError::InvalidPayloadSchema;
    }
    for (const auto& entry : ratings) {
        if (!has_only_keys(entry, kRatingKeys)) {
            return WireError::UnexpectedExtraField;
        }
        if (const auto* cat = find_field(entry, "category")) {
            if (!is_bounded_metadata_string(*cat)) return WireError::InvalidPayloadSchema;
        }
        if (const auto* prob = find_field(entry, "probability")) {
            if (!is_bounded_metadata_string(*prob)) return WireError::InvalidPayloadSchema;
        }
        if (const auto* sev = find_field(entry, "severity")) {
            if (!is_bounded_metadata_string(*sev)) return WireError::InvalidPayloadSchema;
        }
        if (const auto* blocked = find_field(entry, "blocked")) {
            if (!blocked->is_boolean()) return WireError::InvalidPayloadSchema;
            if (blocked->get<bool>()) return WireError::SafetyBlocked;
        }
    }
    return WireError::Ok;
}

inline WireError parse_strict_json(const std::string& text, nlohmann::json& out_doc) {
    // nlohmann 3.12.0 treats a raw zero byte as input end. An untrusted
    // response may not hide trailing bytes after a valid JSON object.
    if (text.find('\0') != std::string::npos) return WireError::JsonMalformed;
    StrictBoundsSax sax;
    bool sax_ok = false;
    try {
        sax_ok = nlohmann::json::sax_parse(text, &sax);
    } catch (...) {
        return WireError::JsonMalformed;
    }
    if (!sax_ok || !sax.stack.empty()) {
        return (sax.error != WireError::Ok) ? sax.error : WireError::JsonMalformed;
    }
    try {
        out_doc = nlohmann::json::parse(text, nullptr, false);
    } catch (...) {
        return WireError::JsonMalformed;
    }
    if (out_doc.is_discarded() || !out_doc.is_object()) {
        return WireError::JsonMalformed;
    }
    return WireError::Ok;
}

inline WireError parse_candidate_list_json(const std::string& inner_json_text,
                                           std::vector<std::string>& out_candidates) {
    out_candidates.clear();
    if (inner_json_text.size() > WireLimits::kMaxSingleStringBytes) {
        return WireError::JsonStringLimitExceeded;
    }
    nlohmann::json doc;
    const WireError jerr = parse_strict_json(inner_json_text, doc);
    if (jerr != WireError::Ok) {
        return jerr;
    }
    if (!has_only_keys(doc, {"candidates"})) {
        return WireError::UnexpectedExtraField;
    }
    const auto* arr = find_field(doc, "candidates");
    if (!arr || !arr->is_array()) {
        return WireError::InvalidPayloadSchema;
    }
    if (arr->size() > WireLimits::kMaxCandidates) {
        return WireError::InvalidPayloadSchema;
    }
    std::vector<std::string> raw;
    raw.reserve(arr->size());
    for (const auto& elem : *arr) {
        if (!elem.is_string()) {
            return WireError::InvalidPayloadSchema;
        }
        raw.push_back(elem.get<std::string>());
    }
    return validate_and_dedup_candidates(raw, out_candidates);
}

} // namespace detail

// Pure offline request builder (default cloud_calls_enabled = false; zero HTTP; no credential fields).
// model_id is validated and returned in a separate field so callers do not concatenate untrusted paths.
// Official API references reviewed 2026-12-26:
//   - OpenAI Chat Completions: https://developers.openai.com/api/reference/resources/chat
//   - Gemini generateContent:  https://aistudio.google.com/api-reference/generate-content
inline WireRequestResult build_request(const WireRequestInput& req) {
    WireRequestResult result;
    result.request_id = req.request_id;
    result.provider = req.provider;

    const WireError verr = validate_request_input(req);
    if (verr != WireError::Ok) {
        result.ok = false;
        result.error = verr;
        return result;
    }

    static constexpr const char* kSystemPrompt =
        "Return strict JSON {\"candidates\":[...]} with 0 to 3 short plain-text Chinese IME suggestions. "
        "Do not output explanations, markdown, tool calls, or extra fields.";

    std::string prompt = "pinyin=" + req.pinyin;
    if (req.include_context && !req.minimal_context.empty()) {
        prompt += "\ncontext=" + req.minimal_context;
    }

    if (req.provider == ProviderKind::OpenAiCompatible) {
        nlohmann::json body = {
            {"model", req.model_id},
            {"n", 1},
            {"temperature", 0},
            {"max_completion_tokens", req.max_output_tokens},
            {"response_format", {{"type", "json_object"}}},
            {"messages", nlohmann::json::array({
                {{"role", "system"}, {"content", kSystemPrompt}},
                {{"role", "user"}, {"content", prompt}}
            })}
        };
        result.body_json = body.dump();
    } else {
        nlohmann::json body = {
            {"systemInstruction", {
                {"parts", nlohmann::json::array({{{"text", kSystemPrompt}}})}
            }},
            {"contents", nlohmann::json::array({
                {{"role", "user"}, {"parts", nlohmann::json::array({{{"text", prompt}}})}}
            })},
            {"generationConfig", {
                {"candidateCount", 1},
                {"temperature", 0},
                {"maxOutputTokens", req.max_output_tokens},
                {"responseMimeType", "application/json"}
            }}
        };
        result.body_json = body.dump();
    }

    result.model_id = req.model_id;
    result.max_output_tokens = req.max_output_tokens;
    result.ok = true;
    result.error = WireError::Ok;
    return result;
}

// Strict offline response parser treating all model output as untrusted plain text.
// Fail-closed: returns 0 candidates on ANY error, refusal, safety block, or cancellation.
// Never lets exceptions escape. Never logs raw response text or secrets.
inline WireParseResult parse_response(ProviderKind provider,
                                      const std::string& request_id,
                                      bool cancelled,
                                      const std::string& raw_response_body) {
    WireParseResult out;
    out.request_id = request_id;
    out.cancelled = cancelled;

    if (cancelled) {
        out.error = WireError::Cancelled;
        return out;
    }
    if (!is_valid_identifier(request_id, WireLimits::kMaxRequestIdLen)) {
        out.error = WireError::InvalidRequestId;
        return out;
    }
    if (provider != ProviderKind::OpenAiCompatible && provider != ProviderKind::Gemini) {
        out.error = WireError::InvalidProvider;
        return out;
    }
    if (raw_response_body.empty() || raw_response_body.size() > WireLimits::kMaxResponseBytes) {
        out.error = WireError::ResponseTooLarge;
        return out;
    }

    nlohmann::json root;
    const WireError rerr = detail::parse_strict_json(raw_response_body, root);
    if (rerr != WireError::Ok) {
        out.error = rerr;
        return out;
    }

    std::string inner_content;
    if (provider == ProviderKind::OpenAiCompatible) {
        static const std::unordered_set<std::string> kRootAllowed = {
            "choices", "id", "object", "created", "model",
            "system_fingerprint", "service_tier", "usage"
        };
        if (!detail::has_only_keys(root, kRootAllowed)) {
            out.error = WireError::UnexpectedExtraField;
            return out;
        }
        if (const auto* id = detail::find_field(root, "id")) {
            if (!detail::is_bounded_metadata_string(*id)) {
                out.error = WireError::InvalidPayloadSchema;
                return out;
            }
        }
        if (const auto* obj = detail::find_field(root, "object")) {
            if (!obj->is_string() || obj->get_ref<const std::string&>() != "chat.completion") {
                out.error = WireError::InvalidPayloadSchema;
                return out;
            }
        }
        if (const auto* created = detail::find_field(root, "created")) {
            if (!detail::is_non_negative_int(*created)) {
                out.error = WireError::InvalidPayloadSchema;
                return out;
            }
        }
        if (const auto* model = detail::find_field(root, "model")) {
            if (!detail::is_bounded_metadata_string(*model)) {
                out.error = WireError::InvalidPayloadSchema;
                return out;
            }
        }
        if (const auto* fp = detail::find_field(root, "system_fingerprint")) {
            if (!fp->is_null() && !detail::is_bounded_metadata_string(*fp)) {
                out.error = WireError::InvalidPayloadSchema;
                return out;
            }
        }
        if (const auto* tier = detail::find_field(root, "service_tier")) {
            if (!tier->is_null() && !detail::is_bounded_metadata_string(*tier)) {
                out.error = WireError::InvalidPayloadSchema;
                return out;
            }
        }
        if (const auto* usage = detail::find_field(root, "usage")) {
            if (!detail::validate_openai_usage(*usage)) {
                out.error = WireError::InvalidPayloadSchema;
                return out;
            }
        }

        const auto* choices = detail::find_field(root, "choices");
        if (!choices || !choices->is_array()) {
            out.error = WireError::InvalidPayloadSchema;
            return out;
        }
        if (choices->size() != 1) {
            out.error = WireError::MultipleResponsesRejected;
            return out;
        }
        const auto& choice = (*choices)[0];
        static const std::unordered_set<std::string> kChoiceAllowed = {
            "index", "message", "finish_reason", "logprobs"
        };
        if (!detail::has_only_keys(choice, kChoiceAllowed)) {
            out.error = WireError::UnexpectedExtraField;
            return out;
        }
        const auto* index = detail::find_field(choice, "index");
        if (!index || !detail::is_zero_index(*index)) {
            out.error = WireError::InvalidPayloadSchema;
            return out;
        }
        if (const auto* logprobs = detail::find_field(choice, "logprobs")) {
            if (!logprobs->is_null()) {
                out.error = WireError::InvalidPayloadSchema;
                return out;
            }
        }
        const auto* finish_reason = detail::find_field(choice, "finish_reason");
        if (!finish_reason || !finish_reason->is_string()) {
            out.error = WireError::InvalidPayloadSchema;
            return out;
        }
        const std::string& fr = finish_reason->get_ref<const std::string&>();
        if (fr == "tool_calls" || fr == "function_call") {
            out.error = WireError::ToolCallRejected;
            return out;
        }
        if (fr == "content_filter") {
            out.error = WireError::SafetyBlocked;
            return out;
        }
        if (fr != "stop") {
            out.error = WireError::FinishReasonRejected;
            return out;
        }

        const auto* msg = detail::find_field(choice, "message");
        if (!msg || !msg->is_object()) {
            out.error = WireError::InvalidPayloadSchema;
            return out;
        }
        if (detail::find_field(*msg, "tool_calls") || detail::find_field(*msg, "function_call")) {
            out.error = WireError::ToolCallRejected;
            return out;
        }
        if (const auto* refusal = detail::find_field(*msg, "refusal")) {
            if (!refusal->is_null()) {
                out.error = WireError::RefusalRejected;
                return out;
            }
        }
        static const std::unordered_set<std::string> kMsgAllowed = {"role", "content", "refusal"};
        if (!detail::has_only_keys(*msg, kMsgAllowed)) {
            out.error = WireError::UnexpectedExtraField;
            return out;
        }
        const auto* role = detail::find_field(*msg, "role");
        if (!role || !role->is_string() || role->get_ref<const std::string&>() != "assistant") {
            out.error = WireError::InvalidPayloadSchema;
            return out;
        }
        const auto* content = detail::find_field(*msg, "content");
        if (!content || !content->is_string()) {
            out.error = WireError::InvalidPayloadSchema;
            return out;
        }
        inner_content = content->get<std::string>();
    } else {
        // Gemini generateContent contract:
        // - index on candidates[0] may be omitted for single-candidate responses; if present, must be integer 0.
        // - content.role may be omitted; if present, must be "model".
        // - finishReason is required and must strictly equal "STOP".
        static const std::unordered_set<std::string> kRootAllowed = {
            "candidates", "usageMetadata", "modelVersion", "responseId", "promptFeedback", "modelStatus"
        };
        if (!detail::has_only_keys(root, kRootAllowed)) {
            out.error = WireError::UnexpectedExtraField;
            return out;
        }
        if (const auto* mv = detail::find_field(root, "modelVersion")) {
            if (!detail::is_bounded_metadata_string(*mv)) {
                out.error = WireError::InvalidPayloadSchema;
                return out;
            }
        }
        if (const auto* rid = detail::find_field(root, "responseId")) {
            if (!detail::is_bounded_metadata_string(*rid)) {
                out.error = WireError::InvalidPayloadSchema;
                return out;
            }
        }
        if (const auto* ms = detail::find_field(root,"modelStatus")) {
            if (!detail::has_only_keys(*ms,{"modelStage","retirementTime"})) {
                out.error=WireError::UnexpectedExtraField; return out;
            }
            for (auto it=ms->begin();it!=ms->end();++it) {
                if(!detail::is_bounded_metadata_string(it.value())) {
                    out.error=WireError::InvalidPayloadSchema; return out;
                }
            }
        }
        if (const auto* usage = detail::find_field(root, "usageMetadata")) {
            if (!detail::validate_gemini_usage_metadata(*usage)) {
                out.error = WireError::InvalidPayloadSchema;
                return out;
            }
        }
        if (const auto* pf = detail::find_field(root, "promptFeedback")) {
            static const std::unordered_set<std::string> kPfAllowed = {"blockReason", "safetyRatings"};
            if (!detail::has_only_keys(*pf, kPfAllowed)) {
                out.error = WireError::UnexpectedExtraField;
                return out;
            }
            if (const auto* br = detail::find_field(*pf, "blockReason")) {
                if (!br->is_string()) {
                    out.error = WireError::InvalidPayloadSchema;
                    return out;
                }
                const std::string& brs = br->get_ref<const std::string&>();
                if (!brs.empty() && brs != "BLOCK_REASON_UNSPECIFIED") {
                    out.error = WireError::SafetyBlocked;
                    return out;
                }
            }
            if (const auto* sr = detail::find_field(*pf, "safetyRatings")) {
                const WireError sr_err = detail::validate_gemini_safety_ratings(*sr);
                if (sr_err != WireError::Ok) {
                    out.error = sr_err;
                    return out;
                }
            }
        }

        const auto* cands = detail::find_field(root, "candidates");
        if (!cands || !cands->is_array()) {
            out.error = WireError::InvalidPayloadSchema;
            return out;
        }
        if (cands->size() != 1) {
            out.error = WireError::MultipleResponsesRejected;
            return out;
        }
        const auto& cand = (*cands)[0];
        static const std::unordered_set<std::string> kCandAllowed = {
            "content", "finishReason", "index", "safetyRatings", "avgLogprobs", "tokenCount"
        };
        if (!detail::has_only_keys(cand, kCandAllowed)) {
            out.error = WireError::UnexpectedExtraField;
            return out;
        }
        if (const auto* index = detail::find_field(cand, "index")) {
            if (!detail::is_zero_index(*index)) {
                out.error = WireError::InvalidPayloadSchema;
                return out;
            }
        }
        if (const auto* avg_lp = detail::find_field(cand, "avgLogprobs")) {
            if (!avg_lp->is_number() || avg_lp->is_boolean() || !std::isfinite(avg_lp->get<double>())) {
                out.error = WireError::InvalidPayloadSchema;
                return out;
            }
        }
        if (const auto* tc = detail::find_field(cand, "tokenCount")) {
            if (!detail::is_non_negative_int(*tc)) {
                out.error = WireError::InvalidPayloadSchema;
                return out;
            }
        }
        if (const auto* sr = detail::find_field(cand, "safetyRatings")) {
            const WireError sr_err = detail::validate_gemini_safety_ratings(*sr);
            if (sr_err != WireError::Ok) {
                out.error = sr_err;
                return out;
            }
        }
        const auto* finish_reason = detail::find_field(cand, "finishReason");
        if (!finish_reason || !finish_reason->is_string()) {
            out.error = WireError::InvalidPayloadSchema;
            return out;
        }
        const std::string& fr = finish_reason->get_ref<const std::string&>();
        if (fr == "SAFETY" || fr == "RECITATION" || fr == "BLOCKLIST" ||
            fr == "PROHIBITED_CONTENT" || fr == "SPII") {
            out.error = WireError::SafetyBlocked;
            return out;
        }
        if (fr != "STOP") {
            out.error = WireError::FinishReasonRejected;
            return out;
        }

        const auto* content = detail::find_field(cand, "content");
        if (!content || !content->is_object()) {
            out.error = WireError::InvalidPayloadSchema;
            return out;
        }
        if (!detail::has_only_keys(*content, {"parts", "role"})) {
            out.error = WireError::UnexpectedExtraField;
            return out;
        }
        if (const auto* role = detail::find_field(*content, "role")) {
            if (!role->is_string() || role->get_ref<const std::string&>() != "model") {
                out.error = WireError::InvalidPayloadSchema;
                return out;
            }
        }
        const auto* parts = detail::find_field(*content, "parts");
        if (!parts || !parts->is_array() || parts->size() != 1) {
            out.error = WireError::InvalidPayloadSchema;
            return out;
        }
        const auto& part = (*parts)[0];
        if (!part.is_object()) {
            out.error = WireError::InvalidPayloadSchema;
            return out;
        }
        if (detail::find_field(part, "functionCall") ||
            detail::find_field(part, "functionResponse") ||
            detail::find_field(part, "executableCode") ||
            detail::find_field(part, "codeExecutionResult")) {
            out.error = WireError::ToolCallRejected;
            return out;
        }
        if (const auto* thought=detail::find_field(part,"thought")) {
            if (!thought->is_boolean() || thought->get<bool>()) {
                out.error=WireError::InvalidPayloadSchema; return out;
            }
        }
        if (const auto* signature=detail::find_field(part,"thoughtSignature")) {
            // Opaque optional metadata from a single non-thought part. Never retain it.
            if (!signature->is_string() ||
                signature->get_ref<const std::string&>().size()>WireLimits::kMaxSingleStringBytes) {
                out.error=WireError::InvalidPayloadSchema; return out;
            }
        }
        const auto* text = detail::find_field(part, "text");
        if (!detail::has_only_keys(part, {"text","thought","thoughtSignature"}) || !text || !text->is_string()) {
            out.error = WireError::UnexpectedExtraField;
            return out;
        }
        inner_content = text->get<std::string>();
    }

    const WireError perr = detail::parse_candidate_list_json(inner_content, out.candidates);
    if (perr != WireError::Ok) {
        out.candidates.clear();
        out.error = perr;
        return out;
    }

    out.ok = true;
    out.error = WireError::Ok;
    return out;
}

} // namespace hagemi::provider_wire
