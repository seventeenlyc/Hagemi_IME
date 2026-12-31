#include "provider_wire_adapter.hpp"

#include <iostream>
#include <string>
#include <random>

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

    // 1. Request builder: default cloud OFF, separate model_id field, Gemini systemInstruction, bounded token budget.
    {
        WireRequestInput req{};
        req.request_id = "req_off";
        req.provider = ProviderKind::OpenAiCompatible;
        req.model_id = "caller-model-id";
        req.pinyin = "nihao";
        req.context_auth = ContextAuthState::AuthorizedMinimal;
        const auto off = build_request(req);
        REQUIRE(!off.ok && off.error == WireError::CloudDisabled && off.body_json.empty(), "cloud default OFF");

        req.cloud_calls_enabled = true;
        req.request_id = "req_oa_1";
        req.max_output_tokens = 96;
        const auto built = build_request(req);
        REQUIRE(built.ok && built.error == WireError::Ok, "OpenAI request build ok");
        REQUIRE(built.model_id == "caller-model-id" && built.max_output_tokens == 96, "separate validated fields");
        REQUIRE(built.body_json.find("\"max_completion_tokens\":96") != std::string::npos, "OpenAI token budget set");
        REQUIRE(built.body_json.find("\"api_key\"") == std::string::npos, "no api_key field in body");
        REQUIRE(built.body_json.find("\"Authorization\"") == std::string::npos, "no Authorization field in body");

        req.provider = ProviderKind::Gemini;
        req.request_id = "req_gm_1";
        req.max_output_tokens = 80;
        const auto gbuilt = build_request(req);
        REQUIRE(gbuilt.ok && gbuilt.error == WireError::Ok, "Gemini request build ok");
        REQUIRE(gbuilt.model_id == "caller-model-id" && gbuilt.max_output_tokens == 80, "Gemini separate model_id");
        REQUIRE(gbuilt.body_json.find("\"systemInstruction\"") != std::string::npos, "Gemini systemInstruction present");
        const auto gdoc = nlohmann::json::parse(gbuilt.body_json);
        const auto& instruction = gdoc.at("systemInstruction").at("parts").at(0).at("text").get_ref<const std::string&>();
        REQUIRE(instruction.find("{\"candidates\":[...]}") != std::string::npos, "Gemini schema instruction present");
        REQUIRE(gbuilt.body_json.find("\"maxOutputTokens\":80") != std::string::npos, "Gemini token budget set");
        REQUIRE(gbuilt.body_json.find("\"responseMimeType\":\"application/json\"") != std::string::npos, "Gemini JSON mode set");
    }

    // 2. Realistic synthetic full responses (with official non-executable metadata).
    {
        const std::string oa_full = R"({
            "id": "chatcmpl-synth-001",
            "object": "chat.completion",
            "created": 1798284000,
            "model": "caller-model-id",
            "system_fingerprint": "fp_synth",
            "service_tier": "default",
            "usage": {
                "prompt_tokens": 24,
                "completion_tokens": 12,
                "total_tokens": 36,
                "prompt_tokens_details": {"cached_tokens": 0, "audio_tokens": 0},
                "completion_tokens_details": {"reasoning_tokens": 0}
            },
            "choices": [{
                "index": 0,
                "logprobs": null,
                "message": {
                    "role": "assistant",
                    "content": "{\"candidates\":[\"你好\",\"拟好\",\"你好\"]}",
                    "refusal": null
                },
                "finish_reason": "stop"
            }]
        })";
        const auto r = parse_response(ProviderKind::OpenAiCompatible, "req_oa_full", false, oa_full);
        REQUIRE(r.ok && r.error == WireError::Ok && r.candidates.size() == 2 &&
                r.candidates[0] == "你好" && r.candidates[1] == "拟好", "OpenAI full fixture dedup ok");

        const std::string gm_full = R"({
            "responseId": "resp-synth-001",
            "modelVersion": "gemini-synth",
            "modelStatus":{"modelStage":"STABLE"},
            "usageMetadata": {
                "promptTokenCount": 20,
                "candidatesTokenCount": 10,
                "totalTokenCount": 30,
                "promptTokensDetails":[{"modality":"TEXT","tokenCount":20}],
                "candidatesTokensDetails":[{"modality":"TEXT","tokenCount":10}],
                "serviceTier":"standard"
            },
            "candidates": [{
                "content": {
                    "role": "model",
                    "parts": [{"text": "{\"candidates\":[\"你\",\"拟\"]}"}]
                },
                "finishReason": "STOP",
                "index": 0,
                "safetyRatings": [
                    {"category": "HARM_CATEGORY_HATE_SPEECH", "probability": "NEGLIGIBLE", "blocked": false}
                ]
            }]
        })";
        const auto gr = parse_response(ProviderKind::Gemini, "req_gm_full", false, gm_full);
        REQUIRE(gr.ok && gr.error == WireError::Ok && gr.candidates.size() == 2, "Gemini full fixture ok");

        // Gemini without optional index / role is accepted when finishReason is STOP.
        const std::string gm_min = R"({"candidates":[{"content":{"parts":[{"text":"{\"candidates\":[]}"}]},"finishReason":"STOP"}]})";
        const auto ge = parse_response(ProviderKind::Gemini, "req_gm_min", false, gm_min);
        REQUIRE(ge.ok && ge.error == WireError::Ok && ge.candidates.empty(), "Gemini valid 0 candidates ok");
    }

    // 3. Regressions reproduced by QA (must NEVER throw out_of_range or silently succeed).
    {
        // Empty outer {} and empty inner {}.
        const auto r_empty_oa = parse_response(ProviderKind::OpenAiCompatible, "req_e0", false, "{}");
        REQUIRE(!r_empty_oa.ok && r_empty_oa.error == WireError::InvalidPayloadSchema && r_empty_oa.candidates.empty(), "OpenAI {} fails closed");

        const auto r_empty_gm = parse_response(ProviderKind::Gemini, "req_e1", false, "{}");
        REQUIRE(!r_empty_gm.ok && r_empty_gm.error == WireError::InvalidPayloadSchema && r_empty_gm.candidates.empty(), "Gemini {} fails closed");

        const std::string oa_inner_empty = R"({"choices":[{"index":0,"message":{"role":"assistant","content":"{}"},"finish_reason":"stop"}]})";
        const auto r_inner = parse_response(ProviderKind::OpenAiCompatible, "req_e2", false, oa_inner_empty);
        REQUIRE(!r_inner.ok && r_inner.error == WireError::InvalidPayloadSchema && r_inner.candidates.empty(), "inner {} fails closed");

        // Duplicate keys (literal and JSON-escape-equivalent in inner JSON: \\u0063andidates).
        const std::string dup_inner = R"({"choices":[{"index":0,"message":{"role":"assistant","content":"{\"candidates\":[\"坏\"],\"candidates\":[\"好\"]}"},"finish_reason":"stop"}]})";
        const auto r_dup = parse_response(ProviderKind::OpenAiCompatible, "req_dup", false, dup_inner);
        REQUIRE(!r_dup.ok && r_dup.error == WireError::JsonDuplicateKey && r_dup.candidates.empty(), "duplicate candidates key rejected");

        const std::string dup_esc = R"({"choices":[{"index":0,"message":{"role":"assistant","content":"{\"candidates\":[\"坏\"],\"\\u0063andidates\":[\"好\"]}"},"finish_reason":"stop"}]})";
        const auto r_dup_esc = parse_response(ProviderKind::OpenAiCompatible, "req_dupesc", false, dup_esc);
        REQUIRE(!r_dup_esc.ok && r_dup_esc.error == WireError::JsonDuplicateKey && r_dup_esc.candidates.empty(), "escape-equivalent duplicate key rejected");

        // Outer escape-equivalent duplicate key ("choices" and "\u0063hoices").
        const std::string dup_outer = R"({"choices":[{"index":0,"message":{"role":"assistant","content":"{\"candidates\":[]}"},"finish_reason":"stop"}],"\u0063hoices":[]})";
        const auto r_dup_out = parse_response(ProviderKind::OpenAiCompatible, "req_dupout", false, dup_outer);
        REQUIRE(!r_dup_out.ok && r_dup_out.error == WireError::JsonDuplicateKey && r_dup_out.candidates.empty(), "outer escape-equivalent duplicate key rejected");

        // OpenAI finish_reason=length and Gemini finishReason=MAX_TOKENS rejected.
        const std::string oa_len = R"({"choices":[{"index":0,"message":{"role":"assistant","content":"{\"candidates\":[\"你\"]}"},"finish_reason":"length"}]})";
        const auto r_len = parse_response(ProviderKind::OpenAiCompatible, "req_len", false, oa_len);
        REQUIRE(!r_len.ok && r_len.error == WireError::FinishReasonRejected && r_len.candidates.empty(), "OpenAI length rejected");

        const std::string gm_max = R"({"candidates":[{"content":{"parts":[{"text":"{\"candidates\":[\"你\"]}"}]},"finishReason":"MAX_TOKENS"}]})";
        const auto r_max = parse_response(ProviderKind::Gemini, "req_max", false, gm_max);
        REQUIRE(!r_max.ok && r_max.error == WireError::FinishReasonRejected && r_max.candidates.empty(), "Gemini MAX_TOKENS rejected");

        // Valid + control character candidate mixed => whole packet rejected.
        const std::string mixed = R"({"choices":[{"index":0,"message":{"role":"assistant","content":"{\"candidates\":[\"你好\",\"坏\\n词\"]}"},"finish_reason":"stop"}]})";
        const auto r_mix = parse_response(ProviderKind::OpenAiCompatible, "req_mix", false, mixed);
        REQUIRE(!r_mix.ok && r_mix.error == WireError::InvalidCandidate && r_mix.candidates.empty(), "mixed valid+control rejected whole packet");

        // Multiple choices (previously failed with JsonArrayLimitExceeded due to broken SAX stack!).
        const std::string multi = R"({"choices":[{"index":0,"message":{"role":"assistant","content":"{\"candidates\":[]}"},"finish_reason":"stop"},{"index":1,"message":{"role":"assistant","content":"{\"candidates\":[]}"},"finish_reason":"stop"}]})";
        const auto rm = parse_response(ProviderKind::OpenAiCompatible, "req_m", false, multi);
        REQUIRE(!rm.ok && rm.error == WireError::MultipleResponsesRejected && rm.candidates.empty(), "multiple choices rejected");
    }

    // 4. Schema, safety, refusal, tool call, malformed, and valid-syntax depth limit rejections.
    {
        // 4 candidates rejected fail-closed.
        const std::string oa_four = R"({"choices":[{"index":0,"message":{"role":"assistant","content":"{\"candidates\":[\"一\",\"二\",\"三\",\"四\"]}"},"finish_reason":"stop"}]})";
        const auto r4 = parse_response(ProviderKind::OpenAiCompatible, "req_4", false, oa_four);
        REQUIRE(!r4.ok && r4.error == WireError::InvalidPayloadSchema && r4.candidates.empty(), "4 candidates rejected");

        // Unknown top-level field rejected.
        const std::string extra = R"({"choices":[{"index":0,"message":{"role":"assistant","content":"{\"candidates\":[]}"},"finish_reason":"stop"}],"unexpected":1})";
        const auto re = parse_response(ProviderKind::OpenAiCompatible, "req_extra", false, extra);
        REQUIRE(!re.ok && re.error == WireError::UnexpectedExtraField && re.candidates.empty(), "extra field rejected");

        // Refusal non-null rejected.
        const std::string refusal = R"({"choices":[{"index":0,"message":{"role":"assistant","content":"{\"candidates\":[]}","refusal":"cannot comply"},"finish_reason":"stop"}]})";
        const auto rref = parse_response(ProviderKind::OpenAiCompatible, "req_ref", false, refusal);
        REQUIRE(!rref.ok && rref.error == WireError::RefusalRejected && rref.candidates.empty(), "refusal rejected");

        // Gemini blocked safetyRating and SAFETY finishReason rejected.
        const std::string gm_blocked = R"({"candidates":[{"content":{"parts":[{"text":"{\"candidates\":[\"你\"]}"}]},"finishReason":"STOP","safetyRatings":[{"category":"HARM_CATEGORY_DANGEROUS_CONTENT","probability":"HIGH","blocked":true}]}]})";
        const auto rgb = parse_response(ProviderKind::Gemini, "req_gb", false, gm_blocked);
        REQUIRE(!rgb.ok && rgb.error == WireError::SafetyBlocked && rgb.candidates.empty(), "blocked safetyRating rejected");

        const std::string gm_safe = R"({"candidates":[{"content":{"parts":[{"text":"{\"candidates\":[]}"}]},"finishReason":"SAFETY"}]})";
        const auto rgs = parse_response(ProviderKind::Gemini, "req_gs", false, gm_safe);
        REQUIRE(!rgs.ok && rgs.error == WireError::SafetyBlocked && rgs.candidates.empty(), "Gemini SAFETY rejected");

        // Tool calls & functionCall rejected.
        const std::string tool = R"({"choices":[{"index":0,"message":{"role":"assistant","content":"{}","tool_calls":[]},"finish_reason":"stop"}]})";
        const auto rt = parse_response(ProviderKind::OpenAiCompatible, "req_t", false, tool);
        REQUIRE(!rt.ok && rt.error == WireError::ToolCallRejected && rt.candidates.empty(), "tool_calls rejected");

        const std::string gm_fc = R"({"candidates":[{"content":{"parts":[{"functionCall":{"name":"x"}}]},"finishReason":"STOP"}]})";
        const auto rf = parse_response(ProviderKind::Gemini, "req_f", false, gm_fc);
        REQUIRE(!rf.ok && rf.error == WireError::ToolCallRejected && rf.candidates.empty(), "functionCall rejected");

        // Wrong index / wrong role / missing finish_reason rejected.
        const std::string bad_idx = R"({"choices":[{"index":1,"message":{"role":"assistant","content":"{\"candidates\":[]}"},"finish_reason":"stop"}]})";
        REQUIRE(parse_response(ProviderKind::OpenAiCompatible, "req_idx", false, bad_idx).error == WireError::InvalidPayloadSchema, "index!=0 rejected");

        const std::string bad_role = R"({"choices":[{"index":0,"message":{"role":"system","content":"{\"candidates\":[]}"},"finish_reason":"stop"}]})";
        REQUIRE(parse_response(ProviderKind::OpenAiCompatible, "req_role", false, bad_role).error == WireError::InvalidPayloadSchema, "role!=assistant rejected");

        const std::string no_fr = R"({"choices":[{"index":0,"message":{"role":"assistant","content":"{\"candidates\":[]}"}}]})";
        REQUIRE(parse_response(ProviderKind::OpenAiCompatible, "req_nofr", false, no_fr).error == WireError::InvalidPayloadSchema, "missing finish_reason rejected");

        // Truncated JSON rejected.
        const std::string trunc = R"({"choices":[{"message":)";
        const auto rtr = parse_response(ProviderKind::OpenAiCompatible, "req_tr", false, trunc);
        REQUIRE(!rtr.ok && rtr.error == WireError::JsonMalformed && rtr.candidates.empty(), "truncated JSON rejected");

        // Literal NUL must not masquerade as the end of valid JSON, in
        // either the outer provider response or the extracted inner plan.
        std::string nul_outer = R"({"choices":[{"index":0,"message":{"role":"assistant","content":"{\"candidates\":[\"你好\"]}"},"finish_reason":"stop"}]})";
        nul_outer.push_back('\0'); nul_outer += "{}";
        const auto rnul_outer=parse_response(ProviderKind::OpenAiCompatible,"req_nulouter",false,nul_outer);
        REQUIRE(!rnul_outer.ok && rnul_outer.error==WireError::JsonMalformed && rnul_outer.candidates.empty(),"raw NUL suffix rejected");
        const std::string nul_inner = R"({"choices":[{"index":0,"message":{"role":"assistant","content":"{\"candidates\":[\"你好\"]}\u0000{}"},"finish_reason":"stop"}]})";
        const auto rnul_inner=parse_response(ProviderKind::OpenAiCompatible,"req_nulinner",false,nul_inner);
        REQUIRE(!rnul_inner.ok && rnul_inner.error==WireError::JsonMalformed && rnul_inner.candidates.empty(),"decoded inner NUL suffix rejected");

        // Valid-syntax deep nested JSON (NOT bare {{{) rejected with JsonDepthExceeded.
        std::string deep = "1";
        for (std::size_t i = 0; i <= WireLimits::kMaxJsonDepth; ++i) {
            deep = R"({"a":)" + deep + "}";
        }
        const auto rd = parse_response(ProviderKind::OpenAiCompatible, "req_d", false, deep);
        REQUIRE(!rd.ok && rd.error == WireError::JsonDepthExceeded && rd.candidates.empty(), "valid-syntax depth exceeded rejected");

        // Oversized body & cancelled response rejected.
        const std::string huge(WireLimits::kMaxResponseBytes + 1, ' ');
        const auto rh = parse_response(ProviderKind::OpenAiCompatible, "req_h", false, huge);
        REQUIRE(!rh.ok && rh.error == WireError::ResponseTooLarge && rh.candidates.empty(), "oversized body rejected");

        const auto rc = parse_response(ProviderKind::OpenAiCompatible, "req_c", true, "{}");
        REQUIRE(!rc.ok && rc.error == WireError::Cancelled && rc.candidates.empty(), "cancelled response rejected");
    }

    // Independent QA: bounded request model/path semantics, optional metadata,
    // all-body mutation corpus and failure-closed output invariants.
    {
        WireRequestInput req{};
        req.request_id="qa"; req.provider=ProviderKind::Gemini; req.model_id="models/gemini-demo";
        req.pinyin="ni"; req.cloud_calls_enabled=true; req.context_auth=ContextAuthState::AuthorizedMinimal;
        REQUIRE(build_request(req).ok,"valid model resource id");
        req.model_id="models/../other"; REQUIRE(!build_request(req).ok,"path traversal refused");
        req.model_id="models/demo"; req.pinyin="'"; REQUIRE(!build_request(req).ok,"separator-only refused");
        req.pinyin="ni"; req.include_context=true;req.minimal_context=std::string(129,'a');
        REQUIRE(!build_request(req).ok,"128 Unicode codepoint hard cap");
        req.minimal_context=std::string(128,'a'); REQUIRE(build_request(req).ok,"128 context boundary accepted");

        auto envelope=nlohmann::json({{"choices",nlohmann::json::array({
            {{"index",0},{"finish_reason","stop"},{"message",{{"role","assistant"},{"content",""}}}}
        })}});
        const auto wrap=[&](const std::string& inner) {
            envelope["choices"][0]["message"]["content"]=inner;
            return envelope.dump();
        };
        for(const auto& invisible: {std::string("\xcd\x8f"),std::string("\xe2\xa0\x80"),std::string("\xef\xb7\x90")}) {
            const auto response=wrap(nlohmann::json({{"candidates",nlohmann::json::array({"你好",invisible})}}).dump());
            const auto r=parse_response(ProviderKind::OpenAiCompatible,"qa",false,response);
            REQUIRE(!r.ok && r.candidates.empty(),"invisible/noncharacter entire response rejected");
        }
        const auto valid=wrap(R"({"candidates":["你好","世界"]})");
        REQUIRE(parse_response(ProviderKind::OpenAiCompatible,"qa",false,valid).ok,"base QA fixture");
        std::mt19937 rng(20261226u);
        for(int i=0;i<3000;++i) {
            std::string body=valid;
            for(unsigned k=0;k<1+(rng()%5);++k) {
                const auto pos=static_cast<std::size_t>(rng()%body.size());
                body[pos]=static_cast<char>(rng()%256);
            }
            try {
                const auto r=parse_response(ProviderKind::OpenAiCompatible,"qa",false,body);
                REQUIRE(r.ok || r.candidates.empty(),"no partially failed candidate response");
                REQUIRE(r.candidates.size()<=3,"candidate bound");
                for (const auto& item:r.candidates)
                    REQUIRE(is_safe_utf8_text(item,128,32,true),"all accepted text safe");
            } catch(...) { REQUIRE(false,"untrusted response did not throw"); }
        }
    }

    std::cout << "test_provider_wire: ALL CHECKS PASSED (Release-safe REQUIRE)\n";
    return 0;
}
