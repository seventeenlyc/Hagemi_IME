#include "provider_wire_types.hpp"

#include <iostream>
#include <string>
#include <vector>

// Release-safe check macro: NEVER skipped by -DNDEBUG and evaluates cond exactly once.
#define REQUIRE(cond, msg)                                                      \
    do {                                                                        \
        const bool hagemi_req_ok_ = static_cast<bool>(cond);                    \
        if (!hagemi_req_ok_) {                                                  \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " -> "     \
                      << (msg) << "\n";                                         \
            return 1;                                                           \
        }                                                                       \
    } while (0)

int main() {
    using namespace hagemi::provider_wire;

    // 1. Cloud calls default OFF (fail-closed).
    {
        WireRequestInput def{};
        REQUIRE(!def.cloud_calls_enabled, "cloud_calls_enabled must default to false");
        def.request_id = "req_0";
        def.provider = ProviderKind::OpenAiCompatible;
        def.model_id = "example-model-id";
        def.pinyin = "ni";
        def.context_auth = ContextAuthState::AuthorizedMinimal;
        REQUIRE(validate_request_input(def) == WireError::CloudDisabled, "default OFF refused");
    }

    // 2. Valid request gating (1 and 64 ASCII pinyin chars, explicit token budget bounds).
    {
        WireRequestInput r1{"req_1", ProviderKind::OpenAiCompatible, "example-model-id", "a", true, false, "", ContextAuthState::AuthorizedMinimal, 128, false};
        REQUIRE(validate_request_input(r1) == WireError::Ok, "1-char pinyin valid");

        WireRequestInput r64 = r1;
        r64.pinyin = std::string(64, 'z');
        r64.provider = ProviderKind::Gemini;
        r64.max_output_tokens = WireLimits::kMinOutputTokens;
        REQUIRE(validate_request_input(r64) == WireError::Ok, "64-char pinyin + min token budget valid");

        WireRequestInput rmax = r1;
        rmax.max_output_tokens = WireLimits::kMaxOutputTokens;
        REQUIRE(validate_request_input(rmax) == WireError::Ok, "max token budget valid");
    }

    // 3. Boundary & negative request gating.
    {
        WireRequestInput base{"req_2", ProviderKind::OpenAiCompatible, "example-model-id", "ni", true, false, "", ContextAuthState::AuthorizedMinimal, 128, false};

        WireRequestInput empty_py = base; empty_py.pinyin = "";
        REQUIRE(validate_request_input(empty_py) == WireError::InvalidPinyin, "0-char pinyin rejected");

        WireRequestInput long_py = base; long_py.pinyin = std::string(65, 'a');
        REQUIRE(validate_request_input(long_py) == WireError::InvalidPinyin, "65-char pinyin rejected");

        WireRequestInput non_ascii = base; non_ascii.pinyin = "你好";
        REQUIRE(validate_request_input(non_ascii) == WireError::InvalidPinyin, "non-ASCII pinyin rejected");

        WireRequestInput bad_prov = base; bad_prov.provider = ProviderKind::Unspecified;
        REQUIRE(validate_request_input(bad_prov) == WireError::InvalidProvider, "unspecified provider rejected");

        WireRequestInput bad_model = base; bad_model.model_id = "bad model\nkey=val";
        REQUIRE(validate_request_input(bad_model) == WireError::InvalidModelId, "invalid model_id rejected");

        WireRequestInput low_tok = base; low_tok.max_output_tokens = WireLimits::kMinOutputTokens - 1;
        REQUIRE(validate_request_input(low_tok) == WireError::InvalidTokenBudget, "below-min token budget rejected");

        WireRequestInput high_tok = base; high_tok.max_output_tokens = WireLimits::kMaxOutputTokens + 1;
        REQUIRE(validate_request_input(high_tok) == WireError::InvalidTokenBudget, "above-max token budget rejected");

        WireRequestInput unauth = base; unauth.context_auth = ContextAuthState::Unauthorized;
        REQUIRE(validate_request_input(unauth) == WireError::ContextDeniedOrUnknown, "unauthorized context rejected");

        WireRequestInput sens = base; sens.context_auth = ContextAuthState::SensitiveBlocked;
        REQUIRE(validate_request_input(sens) == WireError::ContextDeniedOrUnknown, "sensitive context rejected");

        WireRequestInput unk = base; unk.context_auth = ContextAuthState::Unknown;
        REQUIRE(validate_request_input(unk) == WireError::ContextDeniedOrUnknown, "unknown context rejected");

        WireRequestInput canc = base; canc.cancelled = true;
        REQUIRE(validate_request_input(canc) == WireError::Cancelled, "cancelled request gated");
    }

    // 4. Whole-packet fail-closed candidate validation:
    //    ANY invalid candidate rejects the entire packet with 0 candidates.
    {
        std::vector<std::string> out;

        // Valid empty array.
        REQUIRE(validate_and_dedup_candidates({}, out) == WireError::Ok && out.empty(), "empty list ok with 0");

        // Valid deduplication preserving order.
        REQUIRE(validate_and_dedup_candidates({"你好", "你好", "世界"}, out) == WireError::Ok &&
                out.size() == 2 && out[0] == "你好" && out[1] == "世界", "stable dedup");

        // Valid 3 candidates.
        REQUIRE(validate_and_dedup_candidates({"你好", "世界", "第三"}, out) == WireError::Ok &&
                out.size() == 3, "3 valid candidates ok");

        // 4 candidates rejected fail-closed.
        REQUIRE(validate_and_dedup_candidates({"你好", "世界", "第三", "第四"}, out) == WireError::InvalidPayloadSchema &&
                out.empty(), "4 candidates rejected");

        // Mixed valid + control char rejects ENTIRE packet.
        const std::string ctrl("hello\nworld");
        REQUIRE(validate_and_dedup_candidates({"你好", ctrl}, out) == WireError::InvalidCandidate &&
                out.empty(), "valid + control rejected whole packet");

        // Invalid UTF-8 (truncated / overlong / surrogate).
        const std::string truncated("\xF0\x80", 2);
        const std::string overlong("\xC0\xAF", 2);
        REQUIRE(validate_and_dedup_candidates({"你好", truncated}, out) == WireError::InvalidCandidate &&
                out.empty(), "truncated UTF-8 rejected whole packet");
        REQUIRE(validate_and_dedup_candidates({overlong}, out) == WireError::InvalidCandidate &&
                out.empty(), "overlong UTF-8 rejected whole packet");

        // BiDi & invisible characters & whitespace-only rejected.
        const std::string bidi("abc\xE2\x80\xAE" "def");
        const std::string zwsp("abc\xE2\x80\x8B" "def");
        REQUIRE(validate_and_dedup_candidates({"你好", bidi}, out) == WireError::InvalidCandidate &&
                out.empty(), "BiDi rejected whole packet");
        REQUIRE(validate_and_dedup_candidates({"你好", zwsp}, out) == WireError::InvalidCandidate &&
                out.empty(), "ZWSP rejected whole packet");
        REQUIRE(validate_and_dedup_candidates({"   \u3000  "}, out) == WireError::InvalidCandidate &&
                out.empty(), "whitespace-only rejected");

        // Overlong codepoint count rejected.
        REQUIRE(validate_and_dedup_candidates({std::string(WireLimits::kMaxCandidateCodepoints + 1, 'a')}, out) ==
                WireError::InvalidCandidate && out.empty(), "overlong candidate rejected");
    }

    std::cout << "test_provider_wire_core: ALL CHECKS PASSED (Release-safe REQUIRE)\n";
    return 0;
}
