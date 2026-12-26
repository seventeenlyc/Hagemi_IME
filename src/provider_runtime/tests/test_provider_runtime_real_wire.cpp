#include "provider_runtime_coordinator.hpp"

#include "../config_store/in_memory_config_store.hpp"
#include "../provider_wire/provider_wire_adapter.hpp"

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>

using namespace hagemi::provider_runtime;
namespace pw = hagemi::provider_wire;
namespace ph = hagemi::provider_http;
namespace cs = hagemi::config_store;

#define REQUIRE(cond)                                                                 \
    do {                                                                              \
        if (!(cond)) {                                                                \
            std::fprintf(stderr, "REQUIRE failed at %s:%d: %s\n", __FILE__, __LINE__, \
                         #cond);                                                      \
            std::exit(1);                                                             \
        }                                                                             \
    } while (0)

namespace {

class RealWireCodec final : public IWireCodec {
public:
    pw::WireRequestResult build_request(const pw::WireRequestInput& input) const override {
        return pw::build_request(input);
    }

    pw::WireParseResult parse_response(pw::ProviderKind provider,
                                       const std::string& request_id,
                                       const std::string& response_body) const override {
        return pw::parse_response(provider, request_id, false, response_body);
    }
};

class SyntheticTransport final : public ph::IHttpTransport {
public:
    ph::HttpResponse execute(const ph::ValidatedHttpRequest& req,
                             const ph::CancelToken&) override {
        ph::HttpResponse resp;
        resp.http_status = 200;
        if (req.host() == ph::ProviderHost::OpenAi) {
            REQUIRE(req.path() == "/v1/chat/completions");
            resp.body = R"({"id":"chatcmpl-1","object":"chat.completion","choices":[{"index":0,"message":{"role":"assistant","content":"{\"candidates\":[\"你好\",\"你号\"]}"},"finish_reason":"stop"}],"usage":{"prompt_tokens":10,"completion_tokens":8,"total_tokens":18}})";
        } else {
            REQUIRE(req.path() == "/v1beta/models/gemini-2.5-flash:generateContent");
            resp.body = R"({"candidates":[{"index":0,"content":{"role":"model","parts":[{"text":"{\"candidates\":[\"世界\",\"视界\"]}"}]},"finishReason":"STOP"}],"usageMetadata":{"promptTokenCount":10,"candidatesTokenCount":8,"totalTokenCount":18}})";
        }
        resp.bytes_received = resp.body.size();
        return resp;
    }
};

}  // namespace

int main() {
    auto store = std::make_shared<cs::InMemoryConfigStore>();
    auto write_key = [&](const std::string& svc, const std::string& name, const std::string& val) {
        cs::SecretBuffer buf;
        REQUIRE(cs::SecretBuffer::try_from_bytes(
            reinterpret_cast<const std::uint8_t*>(val.data()), val.size(), buf));
        REQUIRE(store->write(cs::ConfigKey{svc, name}, buf).status == cs::StoreStatus::Ok);
    };
    write_key("openai", "api_key", "synthetic-openai-key-real-wire");
    write_key("gemini", "api_key", "synthetic-gemini-key-real-wire");

    RuntimeConfig cfg;
    cfg.enabled = true;
    cfg.openai_enabled = true;
    cfg.gemini_enabled = true;
    cfg.openai_path = "/v1/chat/completions";
    cfg.limits.timeout_ms = 1000U;

    ProviderRuntimeCoordinator rt(
        store, std::make_shared<RealWireCodec>(), std::make_shared<SyntheticTransport>(), cfg);

    HostContextSnapshot ctx;
    ctx.session_id = 1U;
    ctx.revision_id = 1U;
    ctx.valid_focus = true;
    ctx.context_auth = pw::ContextAuthState::AuthorizedMinimal;
    REQUIRE(rt.update_host_context(ctx));

    RuntimeRequest oa;
    oa.session_id = 1U;
    oa.revision_id = 1U;
    oa.request_seq = 1U;
    oa.request_id = "req_oa_1";
    oa.provider = pw::ProviderKind::OpenAiCompatible;
    oa.model_id = "gpt-4o-mini";
    oa.pinyin = "nihao";
    const auto r_oa = rt.execute(oa);
    REQUIRE(r_oa.ok && !r_oa.direct_commit_allowed);
    REQUIRE(r_oa.candidates == (std::vector<std::string>{"你好","你号"}));
    REQUIRE(rt.can_display_result(r_oa, detail::steady_now_ms()));

    RuntimeRequest gem;
    gem.session_id = 1U;
    gem.revision_id = 1U;
    gem.request_seq = 2U;
    gem.request_id = "req_gem_2";
    gem.provider = pw::ProviderKind::Gemini;
    gem.model_id = "models/gemini-2.5-flash";
    gem.pinyin = "shijie";
    const auto r_gem = rt.execute(gem);
    REQUIRE(r_gem.ok && !r_gem.direct_commit_allowed);
    REQUIRE(r_gem.candidates == (std::vector<std::string>{"世界","视界"}));
    REQUIRE(rt.can_display_result(r_gem, detail::steady_now_ms()));
    REQUIRE(!rt.can_display_result(r_oa, detail::steady_now_ms()));

    std::printf("test_provider_runtime_real_wire: ALL CHECKS PASSED\n");
    return 0;
}