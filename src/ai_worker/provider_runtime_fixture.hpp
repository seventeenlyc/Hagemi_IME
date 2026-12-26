// Explicit compile-time test fixture for the real Worker process. This file
// contains no network transport or platform credential access.
#pragma once
#include "provider_runtime/provider_runtime_coordinator.hpp"
#include "provider_wire/provider_wire_adapter.hpp"
#include "config_store/in_memory_config_store.hpp"
#include "app_settings/app_settings_store.hpp"

namespace hagemi::ai::fixture {
namespace pw = hagemi::provider_wire;
namespace ph = hagemi::provider_http;
namespace cs = hagemi::config_store;
namespace pr = hagemi::provider_runtime;
namespace settings = hagemi::app_settings;

class RealWire final : public pr::IWireCodec {
public:
    pw::WireRequestResult build_request(const pw::WireRequestInput& req) const override {
        return pw::build_request(req);
    }
    pw::WireParseResult parse_response(pw::ProviderKind provider, const std::string& id,
                                      const std::string& body) const override {
        return pw::parse_response(provider, id, false, body);
    }
};

inline constexpr char kOpenAiFixtureKey[] = "fixture-openai-no-service";
inline constexpr char kGeminiFixtureKey[] = "fixture-gemini-no-service";

// Exercise the actual request JSON and return the genuine response envelope
// shape, with strictly synthetic, deterministic candidates. No socket or
// credential-store backend is included. Reject unexpected request shapes.
class FixtureTransport final : public ph::IHttpTransport {
public:
    explicit FixtureTransport(unsigned* calls = nullptr) : calls_(calls) {}
    ph::HttpResponse execute(const ph::ValidatedHttpRequest& req,
                             const ph::CancelToken& cancel) override {
        ph::HttpResponse out;
        if (calls_) ++*calls_;
        if (cancel.is_cancelled()) { out.set_error(ph::HttpError::Cancelled); return out; }
        try {
            const auto body = nlohmann::json::parse(req.body());
            const bool gemini = req.host() == ph::ProviderHost::Gemini;
            std::string prompt;
            if (gemini && req.path() == "/v1beta/models/fixture-gemini:generateContent" &&
                req.ephemeral_api_key() == kGeminiFixtureKey) {
                prompt = body.at("contents").at(0).at("parts").at(0).at("text").get<std::string>();
                if (body.at("generationConfig").at("candidateCount") != 1) throw 0;
            } else if (!gemini && req.host() == ph::ProviderHost::OpenAi &&
                       req.path() == "/v1/chat/completions" &&
                       req.ephemeral_api_key() == kOpenAiFixtureKey &&
                       body.at("model") == "fixture-openai") {
                prompt = body.at("messages").at(1).at("content").get<std::string>();
                if (body.at("n") != 1) throw 0;
            } else { throw 0; }
            // No arbitrary user context reaches this fixture.
            if (prompt.compare(0, 7, "pinyin=") != 0 ||
                !pw::is_valid_ascii_pinyin(prompt.substr(7))) throw 0;
            std::vector<std::string> candidates;
            if (!gemini && (prompt == "pinyin=ni" || prompt == "pinyin=nihao"))
                candidates = {"你好呀", "你好，请问"};
            if (gemini && prompt == "pinyin=ai")
                candidates = {"AI 助手", "AI 输入法"};
            const auto inner = nlohmann::json{{"candidates", candidates}}.dump();
            if (gemini) {
                out.body = nlohmann::json{{"candidates", nlohmann::json::array({
                    {{"index",0}, {"content",{{"role","model"},{"parts",nlohmann::json::array({{{"text",inner}}})}}},
                     {"finishReason","STOP"}}
                })}}.dump();
            } else {
                out.body = nlohmann::json{{"choices", nlohmann::json::array({
                    {{"index",0},{"message",{{"role","assistant"},{"content",inner}}},{"finish_reason","stop"}}
                })}}.dump();
            }
            out.http_status = 200;
            out.bytes_received = out.body.size();
        } catch (...) { out.set_error(ph::HttpError::InvalidState); }
        return out;
    }
private:
    unsigned* calls_;
};

inline std::vector<std::string> suggest(const std::string& id, std::uint64_t seq,
                                        std::uint64_t epoch, const std::string& pinyin,
                                        const settings::AppSettingsStore* configured = nullptr,
                                        unsigned* calls = nullptr) {
    if (seq == 0U || epoch == 0U || !pw::is_valid_ascii_pinyin(pinyin)) return {};
    bool gemini = pinyin == "ai"; // compatibility selector for the legacy hosted native fixture
    std::string model = gemini ? "fixture-gemini" : "fixture-openai";
    if (configured) {
        const auto loaded = configured->load();
        if (!loaded.ok() || !loaded.settings.effective_cloud_calls()) return {};
        gemini = loaded.settings.provider == settings::ProviderChoice::GeminiApi;
        model = loaded.settings.model_id;
        // Only known synthetic model profiles are valid for this fixture.
        // The selected provider comes from the decoded settings, not the pinyin.
        if (gemini) {
            std::string normalized;
            if (!pr::normalize_gemini_model_id(model, normalized) ||
                normalized != "fixture-gemini") return {};
        } else if (loaded.settings.provider != settings::ProviderChoice::OpenAiCompat ||
                   model != "fixture-openai") return {};
        // Configuration preferences do not authorize reading any surrounding text.
    }
    auto store = std::make_shared<cs::InMemoryConfigStore>();
    cs::SecretBuffer secret;
    const std::string key = gemini ? kGeminiFixtureKey : kOpenAiFixtureKey;
    if (!cs::SecretBuffer::try_from_bytes(reinterpret_cast<const std::uint8_t*>(key.data()),
                                          key.size(), secret) ||
        store->write({gemini ? "gemini" : "openai","api_key"}, secret).status != cs::StoreStatus::Ok)
        return {};
    secret.clear();
    pr::RuntimeConfig config;
    config.enabled = true;  // compile-time synthetic transport only
    config.gemini_enabled = gemini;
    config.openai_enabled = !gemini;
    config.limits.max_requests_per_session = 1;
    config.limits.max_total_requests = 1;
    config.limits.timeout_ms = 300;
    config.limits.candidate_ttl_ms = 250;
    pr::ProviderRuntimeCoordinator runtime(store, std::make_shared<RealWire>(),
                                           std::make_shared<FixtureTransport>(calls), config);
    if (!runtime.update_host_context({epoch,seq,true,pw::ContextAuthState::AuthorizedMinimal})) return {};
    pr::RuntimeRequest request;
    request.session_id = epoch;
    request.revision_id = seq;
    request.request_seq = seq;
    request.request_id = id;
    request.provider = gemini ? pw::ProviderKind::Gemini : pw::ProviderKind::OpenAiCompatible;
    request.model_id = model;
    request.pinyin = pinyin;
    const auto result = runtime.execute(request);
    return runtime.can_display_result(result, pr::detail::steady_now_ms()) ? result.candidates : std::vector<std::string>{};
}
}  // namespace hagemi::ai::fixture
