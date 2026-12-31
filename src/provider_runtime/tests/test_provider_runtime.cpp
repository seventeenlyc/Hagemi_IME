#include "provider_runtime_coordinator.hpp"

#include "../config_store/in_memory_config_store.hpp"
#include "../ai_worker/provider_worker_config.hpp"
#include "../ai_worker/provider_worker_session.hpp"

#include <filesystem>
#include <fstream>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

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

class FakeWireCodec final : public IWireCodec {
public:
    using BuildHook = std::function<void()>;

    explicit FakeWireCodec(BuildHook on_build = {}) : on_build_(std::move(on_build)) {}

    pw::WireRequestResult build_request(const pw::WireRequestInput& input) const override {
        if (on_build_) {
            on_build_();
        }
        pw::WireRequestResult res;
        res.request_id = input.request_id;
        res.provider = input.provider;
        res.model_id = input.model_id;
        res.max_output_tokens = input.max_output_tokens;
        const pw::WireError err = pw::validate_request_input(input);
        if (err != pw::WireError::Ok) {
            res.ok = false;
            res.error = err;
            return res;
        }
        res.ok = true;
        res.error = pw::WireError::Ok;
        res.body_json = R"({"pinyin":")" + input.pinyin + R"("})";
        return res;
    }

    pw::WireParseResult parse_response(pw::ProviderKind,
                                       const std::string& request_id,
                                       const std::string& response_body) const override {
        pw::WireParseResult res;
        res.request_id = request_id;
        if (mismatch_request_id) {
            res.request_id = "wrong_req_id";
        }
        if (response_body == "MALFORMED") {
            res.ok = false;
            res.error = pw::WireError::JsonMalformed;
            return res;
        }
        if (response_body == "BAD_CAND") {
            res.ok = true;
            res.error = pw::WireError::Ok;
            res.candidates = {"ok", "bad\x01text"};
            return res;
        }
        if (response_body == "OK_OPENAI") {
            res.ok = true;
            res.error = pw::WireError::Ok;
            res.candidates = {"你好", "你号", "你好"};
            return res;
        }
        if (response_body == "OK_GEMINI") {
            res.ok = true;
            res.error = pw::WireError::Ok;
            res.candidates = {"世界", "视界"};
            return res;
        }
        res.ok = false;
        res.error = pw::WireError::InvalidPayloadSchema;
        return res;
    }

    bool mismatch_request_id = false;

private:
    BuildHook on_build_;
};

class FakeTransport final : public ph::IHttpTransport {
public:
    using Handler = std::function<ph::HttpResponse(const ph::ValidatedHttpRequest&, const ph::CancelToken&)>;

    explicit FakeTransport(Handler handler = {}) : handler_(std::move(handler)) {}

    ph::HttpResponse execute(const ph::ValidatedHttpRequest& req,
                             const ph::CancelToken& cancel) override {
        calls.fetch_add(1, std::memory_order_relaxed);
        last_path = req.path();
        last_timeout_ms = req.timeout_ms();
        REQUIRE(!req.ephemeral_api_key().empty());
        if (handler_) {
            return handler_(req, cancel);
        }
        ph::HttpResponse r;
        r.http_status = 200;
        r.body = (req.host() == ph::ProviderHost::OpenAi) ? "OK_OPENAI" : "OK_GEMINI";
        r.bytes_received = r.body.size();
        return r;
    }

    std::atomic<int> calls{0};
    std::string last_path;
    std::uint32_t last_timeout_ms = 0U;

private:
    Handler handler_;
};

std::shared_ptr<cs::InMemoryConfigStore> make_store_with_keys() {
    auto store = std::make_shared<cs::InMemoryConfigStore>();
    auto write_key = [&](const std::string& svc, const std::string& name, const std::string& val) {
        cs::SecretBuffer buf;
        REQUIRE(cs::SecretBuffer::try_from_bytes(
            reinterpret_cast<const std::uint8_t*>(val.data()), val.size(), buf));
        REQUIRE(store->write(cs::ConfigKey{svc, name}, buf).status == cs::StoreStatus::Ok);
    };
    write_key("openai", "api_key", "synthetic-openai-key-0001");
    write_key("gemini", "api_key", "synthetic-gemini-key-0002");
    return store;
}

RuntimeConfig make_enabled_config() {
    RuntimeConfig cfg;
    cfg.enabled = true;
    cfg.openai_enabled = true;
    cfg.gemini_enabled = true;
    cfg.openai_path = "/v1/chat/completions";
    cfg.limits.max_in_flight = 2U;
    cfg.limits.max_requests_per_session = 8U;
    cfg.limits.max_total_requests = 16U;
    cfg.limits.max_consecutive_failures = 3U;
    cfg.limits.timeout_ms = 500U;
    cfg.limits.candidate_ttl_ms = 2000U;
    return cfg;
}

HostContextSnapshot valid_ctx(std::uint64_t sid = 1U, std::uint64_t rev = 1U) {
    HostContextSnapshot ctx;
    ctx.session_id = sid;
    ctx.revision_id = rev;
    ctx.valid_focus = true;
    ctx.context_auth = pw::ContextAuthState::AuthorizedMinimal;
    return ctx;
}

RuntimeRequest make_req(pw::ProviderKind provider,
                        std::uint64_t seq,
                        std::uint64_t sid = 1U,
                        std::uint64_t rev = 1U) {
    RuntimeRequest r;
    r.session_id = sid;
    r.revision_id = rev;
    r.request_seq = seq;
    r.request_id = "req_" + std::to_string(seq);
    r.provider = provider;
    r.model_id = (provider == pw::ProviderKind::OpenAiCompatible)
                     ? "gpt-4o-mini"
                     : "models/gemini-2.5-flash";
    r.pinyin = "nihao";
    return r;
}

void test_openai_path_and_gemini_normalization() {
    auto store = make_store_with_keys();
    auto codec = std::make_shared<FakeWireCodec>();
    auto transport = std::make_shared<FakeTransport>();

    // Reject /v1/responses config (only /v1/chat/completions matches wire contract)
    auto bad_cfg = make_enabled_config();
    bad_cfg.openai_path = "/v1/responses";
    ProviderRuntimeCoordinator rt_bad(store, codec, transport, bad_cfg);
    rt_bad.update_host_context(valid_ctx());
    REQUIRE(rt_bad.execute(make_req(pw::ProviderKind::OpenAiCompatible, 1U)).error ==
            RuntimeError::InvalidConfig);

    // Valid OpenAI uses /v1/chat/completions
    ProviderRuntimeCoordinator rt(store, codec, transport, make_enabled_config());
    rt.update_host_context(valid_ctx());
    auto r1 = rt.execute(make_req(pw::ProviderKind::OpenAiCompatible, 1U));
    REQUIRE(r1.ok);
    REQUIRE(transport->last_path == "/v1/chat/completions");
    REQUIRE(!r1.direct_commit_allowed);
    REQUIRE(rt.can_display_result(r1, detail::steady_now_ms()));
    auto forged = r1;
    forged.candidates[0] = "different";
    REQUIRE(!rt.can_display_result(forged, detail::steady_now_ms()));
    forged = r1;
    ++forged.expires_at_ms;
    REQUIRE(!rt.can_display_result(forged, detail::steady_now_ms()));
    REQUIRE(!rt.can_display_result(r1, r1.expires_at_ms));

    // Gemini "models/gemini-2.5-flash" normalized to single segment
    auto r2 = rt.execute(make_req(pw::ProviderKind::Gemini, 2U));
    REQUIRE(r2.ok);
    REQUIRE(transport->last_path == "/v1beta/models/gemini-2.5-flash:generateContent");
    // Older r1 is no longer displayable after r2 succeeded
    REQUIRE(!rt.can_display_result(r1, detail::steady_now_ms()));
    REQUIRE(rt.can_display_result(r2, detail::steady_now_ms()));
}

void test_aba_config_generation_and_focus_loss_during_build() {
    auto store = make_store_with_keys();
    auto transport = std::make_shared<FakeTransport>();
    ProviderRuntimeCoordinator* rt_ptr = nullptr;

    // QA counterexample 1: config flips 1 -> off -> on during execute; old request MUST be dropped
    auto codec_cfg = std::make_shared<FakeWireCodec>([&]() {
        auto off_cfg = make_enabled_config();
        off_cfg.enabled = false;
        REQUIRE(rt_ptr->update_config(off_cfg));
        auto on_cfg = make_enabled_config();
        on_cfg.enabled = true;
        REQUIRE(rt_ptr->update_config(on_cfg));
    });
    ProviderRuntimeCoordinator rt_cfg(store, codec_cfg, transport, make_enabled_config());
    rt_ptr = &rt_cfg;
    rt_cfg.update_host_context(valid_ctx());
    auto rc = rt_cfg.execute(make_req(pw::ProviderKind::OpenAiCompatible, 1U));
    REQUIRE(!rc.ok && rc.error == RuntimeError::ConfigChangedDropped);
    REQUIRE(transport->calls.load() == 0);

    // QA counterexample 2: focus lost during build; FakeTransport MUST NOT be called
    auto codec_focus = std::make_shared<FakeWireCodec>([&]() {
        rt_ptr->invalidate_host_context();
    });
    ProviderRuntimeCoordinator rt_focus(store, codec_focus, transport, make_enabled_config());
    rt_ptr = &rt_focus;
    rt_focus.update_host_context(valid_ctx());
    auto rf = rt_focus.execute(make_req(pw::ProviderKind::OpenAiCompatible, 1U));
    REQUIRE(!rf.ok && rf.error == RuntimeError::StaleResultDropped);
    REQUIRE(transport->calls.load() == 0);
}

void test_old_failure_does_not_pollute_new_generation() {
    auto store = make_store_with_keys();
    auto codec = std::make_shared<FakeWireCodec>();
    ProviderRuntimeCoordinator* rt_ptr = nullptr;

    int calls = 0;
    auto cfg = make_enabled_config();
    cfg.limits.max_consecutive_failures = 1U;
    auto fail_transport = std::make_shared<FakeTransport>(
        [&](const ph::ValidatedHttpRequest&, const ph::CancelToken&) {
            ph::HttpResponse r;
            if (++calls == 1) {
                REQUIRE(rt_ptr->update_config(cfg));
                r.http_status = 500;
            } else if (calls == 3) {
                REQUIRE(rt_ptr->update_host_context(valid_ctx(1U, 2U)));
                r.http_status = 500;
            } else {
                r.http_status = 200;
                r.body = "OK_OPENAI";
            }
            r.bytes_received = r.body.size();
            return r;
        });
    ProviderRuntimeCoordinator rt(store, codec, fail_transport, cfg);
    rt_ptr = &rt;
    REQUIRE(rt.update_host_context(valid_ctx()));
    REQUIRE(rt.execute(make_req(pw::ProviderKind::OpenAiCompatible, 1U)).error ==
            RuntimeError::ConfigChangedDropped);
    REQUIRE(rt.execute(make_req(pw::ProviderKind::OpenAiCompatible, 2U)).ok);
    REQUIRE(rt.execute(make_req(pw::ProviderKind::OpenAiCompatible, 3U)).error ==
            RuntimeError::StaleResultDropped);
    REQUIRE(rt.execute(make_req(pw::ProviderKind::OpenAiCompatible, 4U, 1U, 2U)).ok);
}

// Revocation must reach a transport which has already started, not merely
// discard its result on return. No real network or sleeps are necessary:
// the fake transport changes the authoritative state at its exact entry.
void test_transport_observes_revocation_and_supersession() {
    enum class Change { Reload, InvalidConfig, Context, Focus, Superseded, Caller, Rejected, Full };
    for (const auto change : {Change::Reload, Change::InvalidConfig, Change::Context,
                              Change::Focus, Change::Superseded, Change::Caller, Change::Rejected, Change::Full}) {
        auto store = make_store_with_keys();
        auto codec = std::make_shared<FakeWireCodec>();
        auto cfg = make_enabled_config();
        if (change == Change::Full) cfg.limits.max_in_flight = 1U;
        const bool rejected = change == Change::Rejected || change == Change::Full;
        ph::CancelToken caller;
        ProviderRuntimeCoordinator* rt_ptr = nullptr;
        bool nested = false;
        auto transport = std::make_shared<FakeTransport>(
            [&](const ph::ValidatedHttpRequest&, const ph::CancelToken& active) {
                REQUIRE(!active.is_cancelled());
                if (!nested) {
                    nested = true;
                    switch (change) {
                    case Change::Reload:
                        REQUIRE(rt_ptr->update_config(cfg));
                        break;
                    case Change::InvalidConfig: {
                        auto bad = cfg;
                        bad.openai_path = "/v1/responses";
                        REQUIRE(!rt_ptr->update_config(bad));
                        break;
                    }
                    case Change::Context:
                        REQUIRE(rt_ptr->update_host_context(valid_ctx(1U, 2U)));
                        break;
                    case Change::Focus:
                        rt_ptr->invalidate_host_context();
                        break;
                    case Change::Superseded:
                        REQUIRE(rt_ptr->execute(make_req(pw::ProviderKind::OpenAiCompatible, 2U)).ok);
                        break;
                    case Change::Caller:
                        caller.cancel();
                        break;
                    case Change::Rejected:
                        REQUIRE(rt_ptr->execute(make_req(pw::ProviderKind::OpenAiCompatible, 1U)).error ==
                                RuntimeError::StaleResultDropped);
                        break;
                    case Change::Full:
                        REQUIRE(rt_ptr->execute(make_req(pw::ProviderKind::OpenAiCompatible, 2U)).error ==
                                RuntimeError::ConcurrencyLimitExceeded);
                        break;
                    }
                    REQUIRE(active.is_cancelled() == !rejected);
                    REQUIRE(caller.is_cancelled() == (change == Change::Caller));
                }
                ph::HttpResponse response;
                if (active.is_cancelled()) {
                    response.set_error(ph::HttpError::Cancelled);
                } else {
                    response.http_status = 200;
                    response.body = "OK_OPENAI";
                    response.bytes_received = response.body.size();
                }
                return response;
            });
        ProviderRuntimeCoordinator rt(store, codec, transport, cfg);
        rt_ptr = &rt;
        REQUIRE(rt.update_host_context(valid_ctx()));
        auto result = rt.execute(make_req(pw::ProviderKind::OpenAiCompatible, 1U), caller);
        if (change == Change::Reload || change == Change::InvalidConfig)
            REQUIRE(result.error == RuntimeError::ConfigChangedDropped);
        else if (change == Change::Caller)
            REQUIRE(result.error == RuntimeError::Cancelled);
        else if (rejected)
            REQUIRE(result.ok);
        else
            REQUIRE(result.error == RuntimeError::StaleResultDropped);
        REQUIRE(rt.in_flight_count() == 0U);
        if (!rejected) REQUIRE(result.candidates.empty());
        // A new generation is not contaminated by the cancelled old transport.
        REQUIRE(rt.update_config(cfg));
        REQUIRE(rt.update_host_context(valid_ctx(2U, 1U)));
        REQUIRE(rt.execute(make_req(pw::ProviderKind::OpenAiCompatible, 1U, 2U)).ok);
    }
}

void test_concurrent_revocation_releases_cooperative_transport() {
    auto cfg = make_enabled_config();
    cfg.limits.timeout_ms = 5000U;
    std::mutex entered_mutex;
    std::condition_variable entered_cv;
    bool entered = false;
    auto transport = std::make_shared<FakeTransport>(
        [&](const ph::ValidatedHttpRequest&, const ph::CancelToken& active) {
            {
                std::lock_guard<std::mutex> lock(entered_mutex);
                entered = true;
            }
            entered_cv.notify_one();
            // Model a cooperative transport waiting on I/O. It must return on
            // revocation without waiting for the original request deadline.
            const auto watchdog = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (!active.is_cancelled() && std::chrono::steady_clock::now() < watchdog)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            REQUIRE(active.is_cancelled());
            ph::HttpResponse r;
            r.set_error(ph::HttpError::Cancelled);
            return r;
        });
    ProviderRuntimeCoordinator rt(make_store_with_keys(), std::make_shared<FakeWireCodec>(), transport, cfg);
    REQUIRE(rt.update_host_context(valid_ctx()));
    RuntimeResult result;
    std::thread worker([&] { result = rt.execute(make_req(pw::ProviderKind::OpenAiCompatible, 1U)); });
    {
        std::unique_lock<std::mutex> lock(entered_mutex);
        REQUIRE(entered_cv.wait_for(lock, std::chrono::seconds(3), [&] { return entered; }));
    }
    REQUIRE(rt.in_flight_count() == 1U);
    cfg.enabled = false;
    REQUIRE(rt.update_config(cfg));
    worker.join();
    REQUIRE(rt.in_flight_count() == 0U);
    REQUIRE(result.error == RuntimeError::ConfigChangedDropped && result.candidates.empty());
}

void test_rejected_requests_do_not_consume_session_slots() {
    auto transport = std::make_shared<FakeTransport>();
    ProviderRuntimeCoordinator rt(make_store_with_keys(), std::make_shared<FakeWireCodec>(), transport,
                                  make_enabled_config());
    for (std::uint64_t sid = 1; sid <= kHardMaxTrackedSessions + 1U; ++sid) {
        REQUIRE(rt.update_host_context(valid_ctx(sid, 1U)));
        auto invalid = make_req(pw::ProviderKind::OpenAiCompatible, 1U, sid);
        invalid.pinyin = "bad?";
        REQUIRE(rt.execute(invalid).error == RuntimeError::InvalidRequest);
    }
    REQUIRE(rt.total_requests_count() == 0U);
    REQUIRE(transport->calls.load() == 0);
    const auto sid = kHardMaxTrackedSessions + 2U;
    REQUIRE(rt.update_host_context(valid_ctx(sid, 1U)));
    REQUIRE(rt.execute(make_req(pw::ProviderKind::OpenAiCompatible, 1U, sid)).ok);
}

void test_scoped_keys_non_resetting_budget_and_mismatch() {
    auto store = make_store_with_keys();
    auto codec = std::make_shared<FakeWireCodec>();
    auto transport = std::make_shared<FakeTransport>();

    // Arbitrary credential key rejected
    auto bad_key_cfg = make_enabled_config();
    bad_key_cfg.openai_key = cs::ConfigKey{"other_service", "secret"};
    ProviderRuntimeCoordinator rt_bad_key(store, codec, transport, bad_key_cfg);
    rt_bad_key.update_host_context(valid_ctx());
    REQUIRE(rt_bad_key.execute(make_req(pw::ProviderKind::OpenAiCompatible, 1U)).error ==
            RuntimeError::InvalidConfig);

    // Budget does NOT reset on config change or returning to same session
    auto cfg = make_enabled_config();
    cfg.limits.max_requests_per_session = 2U;
    cfg.limits.max_total_requests = 3U;
    ProviderRuntimeCoordinator rt(store, codec, transport, cfg);
    rt.update_host_context(valid_ctx(1U, 1U));
    REQUIRE(rt.execute(make_req(pw::ProviderKind::OpenAiCompatible, 1U, 1U, 1U)).ok);
    REQUIRE(rt.update_config(cfg));
    rt.update_host_context(valid_ctx(2U, 1U));
    REQUIRE(rt.execute(make_req(pw::ProviderKind::OpenAiCompatible, 1U, 2U, 1U)).ok);
    rt.update_host_context(valid_ctx(1U, 2U));
    REQUIRE(rt.execute(make_req(pw::ProviderKind::OpenAiCompatible, 1U, 1U, 2U)).ok);
    REQUIRE(rt.execute(make_req(pw::ProviderKind::OpenAiCompatible, 2U, 1U, 2U)).error ==
            RuntimeError::BudgetExceeded);

    // Response request_id mismatch rejected
    codec->mismatch_request_id = true;
    ProviderRuntimeCoordinator rt_mm(store, codec, transport, make_enabled_config());
    rt_mm.update_host_context(valid_ctx());
    REQUIRE(rt_mm.execute(make_req(pw::ProviderKind::OpenAiCompatible, 1U)).error ==
            RuntimeError::WireContractMismatch);
}

void test_remaining_deadline_and_concurrency() {
    auto store = make_store_with_keys();
    auto transport = std::make_shared<FakeTransport>();
    auto slow_build_codec = std::make_shared<FakeWireCodec>([]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    });
    auto cfg = make_enabled_config();
    cfg.limits.timeout_ms = 250U;
    ProviderRuntimeCoordinator rt(store, slow_build_codec, transport, cfg);
    rt.update_host_context(valid_ctx());
    auto r = rt.execute(make_req(pw::ProviderKind::OpenAiCompatible, 1U));
    REQUIRE(r.ok);
    // Remaining wall deadline forwarded to HTTP must be strictly less than initial 250ms
    REQUIRE(transport->last_timeout_ms > 0U && transport->last_timeout_ms < 220U);

    // Concurrency & exception RAII cleanup
    auto ex_transport = std::make_shared<FakeTransport>(
        [](const ph::ValidatedHttpRequest&, const ph::CancelToken&) -> ph::HttpResponse {
            throw std::runtime_error("boom");
        });
    auto fast_codec = std::make_shared<FakeWireCodec>();
    ProviderRuntimeCoordinator rt_ex(store, fast_codec, ex_transport, make_enabled_config());
    rt_ex.update_host_context(valid_ctx());
    REQUIRE(rt_ex.execute(make_req(pw::ProviderKind::OpenAiCompatible, 1U)).error ==
            RuntimeError::HttpFailed);
    REQUIRE(rt_ex.in_flight_count() == 0U);
}

class CountingStore final : public cs::IConfigStore {
public:
    explicit CountingStore(std::shared_ptr<cs::InMemoryConfigStore> inner) : inner_(std::move(inner)) {}
    cs::ConfigOpResult write(const cs::ConfigKey& key, const cs::SecretBuffer& value) override {
        return inner_->write(key, value);
    }
    cs::ConfigReadResult read(const cs::ConfigKey& key) const override {
        ++reads;
        return inner_->read(key);
    }
    cs::ConfigOpResult remove(const cs::ConfigKey& key) override { return inner_->remove(key); }
    cs::ConfigStatusResult query_status(const cs::ConfigKey& key) const override {
        ++queries;
        return inner_->query_status(key);
    }
    mutable std::atomic<unsigned> reads{0};
    mutable std::atomic<unsigned> queries{0};
private:
    std::shared_ptr<cs::InMemoryConfigStore> inner_;
};

void test_bound_worker_authority() {
    auto store = std::make_shared<CountingStore>(make_store_with_keys());
    auto codec = std::make_shared<FakeWireCodec>();
    auto transport = std::make_shared<FakeTransport>();
    auto cfg = make_enabled_config();
    cfg.gemini_enabled = false;
    cfg.require_authority_binding = true;
    cfg.bound_model_id = "gpt-4o-mini";
    ProviderRuntimeCoordinator rt(store, codec, transport, cfg);
    REQUIRE(rt.update_host_context(valid_ctx()));
    auto req = make_req(pw::ProviderKind::OpenAiCompatible, 1U);
    REQUIRE(rt.execute(req).error == RuntimeError::InvalidRequest);
    req.authority = rt.current_authority_stamp();
    auto partial = req;
    partial.authority.context_generation = 0;
    REQUIRE(rt.execute(partial).error == RuntimeError::InvalidRequest);
    auto wrong_model = req;
    wrong_model.model_id = "other-model";
    REQUIRE(rt.execute(wrong_model).error == RuntimeError::InvalidModelId);
    auto context_req = req;
    context_req.include_context = true;
    context_req.minimal_context = "synthetic";
    REQUIRE(rt.execute(context_req).error == RuntimeError::InvalidContext);
    context_req.include_context = false; // even unsolicited context with flag off is rejected
    REQUIRE(rt.execute(context_req).error == RuntimeError::InvalidContext);
    auto wrong_provider = req;
    wrong_provider.provider = pw::ProviderKind::Gemini;
    REQUIRE(rt.execute(wrong_provider).error == RuntimeError::ProviderDisabled);
    auto wrong_instance = req;
    ++wrong_instance.authority.instance_id;
    REQUIRE(rt.execute(wrong_instance).error == RuntimeError::StaleResultDropped);
    auto wrong_context = req;
    ++wrong_context.authority.context_generation;
    REQUIRE(rt.execute(wrong_context).error == RuntimeError::StaleResultDropped);
    // Even a valid request and valid unchanged provider/model must be rejected
    // when authority advanced before execution. No budget or transport call.
    REQUIRE(rt.update_config(cfg));
    REQUIRE(rt.execute(req).error == RuntimeError::ConfigChangedDropped);
    REQUIRE(rt.total_requests_count() == 0 && transport->calls == 0);
    REQUIRE(store->reads == 0 && store->queries == 0);
    req.authority = rt.current_authority_stamp();
    auto result = rt.execute(req);
    REQUIRE(result.ok && transport->calls == 1 && rt.total_requests_count() == 1);
    REQUIRE(store->reads == 1 && store->queries == 0);
    REQUIRE(rt.can_display_result(result, detail::steady_now_ms()));
    REQUIRE(rt.update_host_context(valid_ctx())); // exact same context, newer generation
    req.request_seq = 2U;
    req.request_id = "req_2";
    REQUIRE(rt.execute(req).error == RuntimeError::StaleResultDropped);
    REQUIRE(!rt.can_display_result(result, detail::steady_now_ms()));
    // A trusted-but-buggy reload must not downgrade a once-bound instance.
    REQUIRE(!rt.update_config(make_enabled_config()));
    auto unbound = make_req(pw::ProviderKind::OpenAiCompatible, 2U);
    REQUIRE(!rt.execute(unbound).ok);
    REQUIRE(store->reads == 1 && store->queries == 0 && transport->calls == 1);
    cfg.gemini_enabled = true;
    REQUIRE(!rt.update_config(cfg)); // ambiguous provider selection is invalid
    REQUIRE(rt.total_requests_count() == 1 && transport->calls == 1);

    cfg.openai_enabled = false;
    cfg.bound_model_id = "gemini-2.5-flash"; // canonical single segment
    REQUIRE(rt.update_config(cfg));
    auto gem = make_req(pw::ProviderKind::Gemini, 2U);
    gem.authority = rt.current_authority_stamp();
    REQUIRE(rt.execute(gem).ok);
    REQUIRE(transport->last_path == "/v1beta/models/gemini-2.5-flash:generateContent");
    REQUIRE(store->reads == 2 && store->queries == 0);
}

void test_trusted_settings_worker_config() {
    namespace as = hagemi::app_settings;
    as::AppSettings s;
    auto cfg = hagemi::ai::make_bound_worker_config(s);
    REQUIRE(!cfg.enabled && cfg.require_authority_binding);
    s.ai_features_enabled = true;
    s.cloud_calls_enabled = true;
    s.provider = as::ProviderChoice::GeminiApi;
    s.model_id = "models/gemini-2.5-flash";
    cfg = hagemi::ai::make_bound_worker_config(s);
    REQUIRE(cfg.enabled && cfg.require_authority_binding &&
            cfg.gemini_enabled && !cfg.openai_enabled && cfg.bound_model_id == "gemini-2.5-flash");
    s.model_id = "models/../invalid";
    cfg = hagemi::ai::make_bound_worker_config(s);
    REQUIRE(!cfg.enabled && cfg.bound_model_id.empty() && !cfg.gemini_enabled);
    s.provider = as::ProviderChoice::OpenAiCompat;
    s.model_id = "gpt-4o-mini";
    cfg = hagemi::ai::make_bound_worker_config(s);
    REQUIRE(cfg.enabled && cfg.openai_enabled && !cfg.gemini_enabled && cfg.bound_model_id == "gpt-4o-mini");
    s.ai_features_enabled = false;
    REQUIRE(!hagemi::ai::make_bound_worker_config(s).enabled);
}

struct WorkerTempDir {
    std::filesystem::path path;
    WorkerTempDir() {
        static std::atomic<unsigned> counter{0};
        for (unsigned i = 0; i < 32; ++i) {
            path = std::filesystem::temp_directory_path() /
                ("hagemi_worker_authority_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())
                 + "_" + std::to_string(counter.fetch_add(1)));
            std::error_code ec;
            if (std::filesystem::create_directory(path, ec)) return;
        }
        REQUIRE(false);
    }
    ~WorkerTempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

void test_initially_disabled_bound_mode_cannot_downgrade() {
    auto creds = std::make_shared<CountingStore>(make_store_with_keys());
    auto codec = std::make_shared<FakeWireCodec>();
    auto transport = std::make_shared<FakeTransport>();
    RuntimeConfig disabled;
    disabled.require_authority_binding = true;
    auto invalid = make_enabled_config(); // two enabled providers, missing model
    invalid.require_authority_binding = true;
    for (auto initial : {disabled, invalid}) {
        ProviderRuntimeCoordinator rt(creds, codec, transport, initial);
        REQUIRE(rt.update_host_context(valid_ctx()));
        REQUIRE(!rt.update_config(make_enabled_config()));
        REQUIRE(!rt.execute(make_req(pw::ProviderKind::OpenAiCompatible, 1)).ok);
    }
    REQUIRE(creds->reads == 0 && transport->calls == 0);
}

void test_persistent_worker_session() {
    namespace ai = hagemi::ai;
    namespace as = hagemi::app_settings;
    using namespace std::chrono;
    WorkerTempDir temp;
    const auto file = temp.path / "settings.cfg";
    as::AppSettingsStore settings(temp.path, file);
    auto credentials = std::make_shared<CountingStore>(make_store_with_keys());
    auto wire = std::make_shared<FakeWireCodec>();
    auto transport = std::make_shared<FakeTransport>();
    ai::ProviderWorkerSession session(settings, credentials, wire, transport);
    REQUIRE(!session.current_view().enabled);
    REQUIRE(session.update_host_context(valid_ctx()));
    ai::WorkerSuggestionRequest req{{}, 1, 1, 1, "req_1", "nihao"};
    REQUIRE(session.execute(req).error == RuntimeError::DisabledByDefault);
    REQUIRE(session.reload() == ai::WorkerReloadStatus::SettingsUnavailable);
    REQUIRE(credentials->reads == 0 && transport->calls == 0);
    as::AppSettings config;
    config.ai_features_enabled = true;
    config.cloud_calls_enabled = true;
    config.provider = as::ProviderChoice::OpenAiCompat;
    config.model_id = "gpt-4o-mini";
    REQUIRE(settings.save(config).ok());
    REQUIRE(session.reload() == ai::WorkerReloadStatus::Applied);
    auto view = session.current_view();
    REQUIRE(view.enabled && view.stamp.complete() && view.model_id == "gpt-4o-mini");
    req.stamp = view.stamp;
    auto first = session.execute(req);
    REQUIRE(first.ok && session.can_display_result(first, detail::steady_now_ms()));
    REQUIRE(credentials->reads == 1 && transport->calls == 1);
    // Same profile save/reload still revokes the prior generation.
    REQUIRE(session.reload() == ai::WorkerReloadStatus::Applied);
    REQUIRE(!session.can_display_result(first, detail::steady_now_ms()));
    req.request_seq = 2;
    req.request_id = "req_2";
    REQUIRE(session.execute(req).error == RuntimeError::ConfigChangedDropped);
    REQUIRE(credentials->reads == 1 && transport->calls == 1);
    config.provider = as::ProviderChoice::GeminiApi;
    config.model_id = "models/gemini-2.5-flash";
    REQUIRE(settings.save(config).ok());
    REQUIRE(session.reload() == ai::WorkerReloadStatus::Applied);
    view = session.current_view();
    REQUIRE(view.model_id == "gemini-2.5-flash" && view.provider == pw::ProviderKind::Gemini);
    req.stamp = view.stamp;
    auto second = session.execute(req);
    REQUIRE(second.ok && transport->last_path == "/v1beta/models/gemini-2.5-flash:generateContent");
    REQUIRE(credentials->reads == 2 && transport->calls == 2);
    REQUIRE(session.can_display_result(second, detail::steady_now_ms()));
    REQUIRE(session.revoke());
    REQUIRE(!session.current_view().enabled && !session.can_display_result(second, detail::steady_now_ms()));
    REQUIRE(session.execute(req).error == RuntimeError::DisabledByDefault);
    REQUIRE(session.reload() == ai::WorkerReloadStatus::Applied);
    REQUIRE(!session.can_display_result(second, detail::steady_now_ms()));
    REQUIRE(session.execute(req).error == RuntimeError::ConfigChangedDropped);
    req.stamp = session.current_view().stamp;
    session.invalidate_host_context();
    REQUIRE(session.execute(req).error == RuntimeError::StaleResultDropped);
    REQUIRE(session.update_host_context(valid_ctx()));
    req.stamp = session.current_view().stamp;
    req.request_seq = 3;
    req.request_id = "req_3";
    auto third = session.execute(req);
    REQUIRE(third.ok && session.can_display_result(third, detail::steady_now_ms()));
    REQUIRE(credentials->reads == 3 && transport->calls == 3);
    // A failed disk load revokes an already-produced candidate and profile.
    { std::ofstream bad(file, std::ios::binary | std::ios::trunc); bad << "not settings"; REQUIRE(bad.good()); }
    REQUIRE(session.reload() == ai::WorkerReloadStatus::SettingsUnavailable);
    REQUIRE(!session.current_view().enabled && !session.can_display_result(third, detail::steady_now_ms()));
    REQUIRE(session.execute(req).error == RuntimeError::DisabledByDefault);
    REQUIRE(credentials->reads == 3 && transport->calls == 3);
    // Master OFF remains off; no credential reads.
    config.ai_features_enabled = false;
    REQUIRE(settings.save(config).ok());
    REQUIRE(session.reload() == ai::WorkerReloadStatus::Disabled);
    REQUIRE(!session.current_view().enabled);
    REQUIRE(credentials->reads == 3 && transport->calls == 3);
}

using WorkerSettings = hagemi::app_settings::AppSettingsStore;
using WorkerSession = hagemi::ai::ProviderWorkerSession;
static_assert(std::is_constructible_v<WorkerSession, const WorkerSettings&,
    std::shared_ptr<cs::IConfigStore>, std::shared_ptr<IWireCodec>, std::shared_ptr<ph::IHttpTransport>>);
static_assert(!std::is_constructible_v<WorkerSession, WorkerSettings&&,
    std::shared_ptr<cs::IConfigStore>, std::shared_ptr<IWireCodec>, std::shared_ptr<ph::IHttpTransport>>);
static_assert(!std::is_constructible_v<WorkerSession, const WorkerSettings&&,
    std::shared_ptr<cs::IConfigStore>, std::shared_ptr<IWireCodec>, std::shared_ptr<ph::IHttpTransport>,
    RuntimeLimits>);

void test_persistent_worker_reload_keeps_budget() {
    namespace ai = hagemi::ai;
    namespace as = hagemi::app_settings;
    WorkerTempDir temp;
    as::AppSettingsStore settings(temp.path, temp.path / "settings.cfg");
    as::AppSettings config;
    config.ai_features_enabled = true;
    config.cloud_calls_enabled = true;
    config.provider = as::ProviderChoice::OpenAiCompat;
    config.model_id = "gpt-4o-mini";
    REQUIRE(settings.save(config).ok());
    auto credentials = std::make_shared<CountingStore>(make_store_with_keys());
    auto wire = std::make_shared<FakeWireCodec>();
    auto transport = std::make_shared<FakeTransport>();
    RuntimeLimits limits;
    limits.max_requests_per_session = 1;
    limits.max_total_requests = 2;
    ai::ProviderWorkerSession session(settings, credentials, wire, transport, limits);
    REQUIRE(session.reload() == ai::WorkerReloadStatus::Applied);
    REQUIRE(session.update_host_context(valid_ctx()));
    ai::WorkerSuggestionRequest req{session.current_view().stamp, 1, 1, 1, "req_1", "ni"};
    REQUIRE(session.execute(req).ok);
    REQUIRE(credentials->reads == 1 && transport->calls == 1);
    req.request_seq = 2;
    req.request_id = "req_2";
    REQUIRE(session.execute(req).error == RuntimeError::BudgetExceeded);
    REQUIRE(session.reload() == ai::WorkerReloadStatus::Applied);
    req.stamp = session.current_view().stamp;
    REQUIRE(session.execute(req).error == RuntimeError::BudgetExceeded);
    REQUIRE(credentials->reads == 1 && transport->calls == 1);
    // A genuinely different session gets its own allowance, but not a
    // fresh global allowance. Switching provider cannot reset either budget.
    config.provider = as::ProviderChoice::GeminiApi;
    config.model_id = "gemini-2.5-flash";
    REQUIRE(settings.save(config).ok());
    REQUIRE(session.reload() == ai::WorkerReloadStatus::Applied);
    REQUIRE(session.update_host_context(valid_ctx(2, 1)));
    req = {session.current_view().stamp, 2, 1, 1, "req_3", "ni"};
    REQUIRE(session.execute(req).ok);
    REQUIRE(session.reload() == ai::WorkerReloadStatus::Applied);
    REQUIRE(session.update_host_context(valid_ctx(3, 1)));
    req = {session.current_view().stamp, 3, 1, 1, "req_4", "ni"};
    REQUIRE(session.execute(req).error == RuntimeError::BudgetExceeded);
    REQUIRE(credentials->reads == 2 && transport->calls == 2);
}

void test_persistent_worker_reload_cancels_active() {
    namespace ai = hagemi::ai;
    namespace as = hagemi::app_settings;
    using namespace std::chrono;
    WorkerTempDir temp;
    as::AppSettingsStore settings(temp.path, temp.path / "settings.cfg");
    as::AppSettings config;
    config.ai_features_enabled = true;
    config.cloud_calls_enabled = true;
    config.provider = as::ProviderChoice::OpenAiCompat;
    config.model_id = "gpt-4o-mini";
    REQUIRE(settings.save(config).ok());
    auto credentials = std::make_shared<CountingStore>(make_store_with_keys());
    auto wire = std::make_shared<FakeWireCodec>();
    std::atomic<bool> entered{false}, saw_cancel{false};
    auto transport = std::make_shared<FakeTransport>([&](const ph::ValidatedHttpRequest&,
                                                       const ph::CancelToken& active) {
        entered.store(true);
        const auto limit = steady_clock::now() + seconds(2);
        while (!active.is_cancelled() && steady_clock::now() < limit)
            std::this_thread::sleep_for(milliseconds(2));
        saw_cancel.store(active.is_cancelled());
        ph::HttpResponse response;
        response.set_error(active.is_cancelled() ? ph::HttpError::Cancelled : ph::HttpError::Timeout);
        return response;
    });
    RuntimeLimits limits;
    limits.timeout_ms = 3000;
    ai::ProviderWorkerSession session(settings, credentials, wire, transport, limits);
    REQUIRE(session.reload() == ai::WorkerReloadStatus::Applied);
    REQUIRE(session.update_host_context(valid_ctx()));
    ai::WorkerSuggestionRequest req{session.current_view().stamp, 1, 1, 1, "req_1", "ni"};
    RuntimeResult result;
    std::thread caller([&] { result = session.execute(req); });
    auto limit = steady_clock::now() + seconds(1);
    while (!entered.load() && steady_clock::now() < limit)
        std::this_thread::sleep_for(milliseconds(2));
    REQUIRE(entered.load());
    config.ai_features_enabled = false;
    REQUIRE(settings.save(config).ok());
    REQUIRE(session.reload() == ai::WorkerReloadStatus::Disabled);
    caller.join();
    REQUIRE(saw_cancel.load() && !result.ok && result.candidates.empty());
    REQUIRE(!session.can_display_result(result, detail::steady_now_ms()));
    REQUIRE(credentials->reads == 1 && transport->calls == 1);
    REQUIRE(session.execute(req).error == RuntimeError::DisabledByDefault);
    REQUIRE(credentials->reads == 1 && transport->calls == 1);
}

}  // namespace

// Long synthetic data (beyond SSO) in both successful and exceptional guard
// paths. Guard clears directly owned logical buffers, not allocator history.
void test_wire_input_wiper() {
    hagemi::provider_wire::WireRequestInput input;
    input.provider = pw::ProviderKind::Gemini;
    input.request_id = "synthetic_guard";
    input.model_id = "gemini-2.5-flash";
    input.cloud_calls_enabled = true;
    input.context_auth = pw::ContextAuthState::AuthorizedMinimal;
    input.include_context = true;
    {
        hagemi::provider_runtime::detail::WireInputWiper guard(input);
        input.pinyin = std::string(32, 'a');
        input.minimal_context = std::string(64, 'b');
        REQUIRE(pw::validate_request_input(input) == pw::WireError::Ok);
        guard.wipe();
        REQUIRE(input.pinyin.empty() && input.minimal_context.empty());
        input.pinyin = std::string(128, 'c');
        input.minimal_context = std::string(64, 'd');
        REQUIRE(pw::validate_request_input(input) == pw::WireError::InvalidPinyin);
    }
    REQUIRE(input.pinyin.empty() && input.minimal_context.empty());
    {
        hagemi::provider_runtime::detail::WireInputWiper guard(input);
        input.pinyin = std::string(32, 'a');
        input.minimal_context = std::string(64, 'b');
        input.cancelled = true;
        REQUIRE(pw::validate_request_input(input) == pw::WireError::Cancelled);
    }
    REQUIRE(input.pinyin.empty() && input.minimal_context.empty());
    try {
        hagemi::provider_runtime::detail::WireInputWiper guard(input);
        input.pinyin = std::string(128, 'e');
        input.minimal_context = std::string(128, 'f');
        throw 1;
    } catch (int) {}
    REQUIRE(input.pinyin.empty() && input.minimal_context.empty());
}

int main() {
    test_wire_input_wiper();
    test_openai_path_and_gemini_normalization();
    test_aba_config_generation_and_focus_loss_during_build();
    test_old_failure_does_not_pollute_new_generation();
    test_transport_observes_revocation_and_supersession();
    test_concurrent_revocation_releases_cooperative_transport();
    test_rejected_requests_do_not_consume_session_slots();
    test_scoped_keys_non_resetting_budget_and_mismatch();
    test_remaining_deadline_and_concurrency();
    test_bound_worker_authority();
    test_trusted_settings_worker_config();
    test_initially_disabled_bound_mode_cannot_downgrade();
    test_persistent_worker_session();
    test_persistent_worker_reload_cancels_active();
    test_persistent_worker_reload_keeps_budget();
    std::printf("test_provider_runtime: ALL CHECKS PASSED (Release-safe REQUIRE)\n");
    return 0;
}