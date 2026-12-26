#include "ai_worker/credential_store.hpp"
#include "ai_worker/feature_flags.hpp"
#include "ai_worker/mock_provider.hpp"
#include "ai_worker/privacy_guard.hpp"

#include <cassert>
#include <iostream>
#include <string>

int main() {
    using namespace hagemi::ai;

    // 1. Default flags are strictly privacy-first (everything sensitive OFF).
    FeatureFlags defaults;
    assert(!defaults.enable_cloud_ai);
    assert(!defaults.enable_mic);
    assert(!defaults.enable_live);
    assert(!defaults.enable_agent_write);
    assert(defaults.max_context_chars == 64);

    MockProvider provider(defaults);
    InputPrivacyContext normal_ctx{false, false, false, true};
    InputPrivacyContext password_ctx{true, false, false, true};
    InputPrivacyContext sensitive_ctx{false, true, false, true};

    assert(InputPrivacyContext{}.should_block_ai());
    assert(!provider.guard().can_invoke_local_mock(InputPrivacyContext{}));
    assert(!provider.guard().can_invoke_local_mock({false, false, true, true}));
    // 2. Cloud AI, Mic, and Live are OFF by default even in normal context.
    assert(!provider.guard().can_invoke_cloud_suggest(normal_ctx));
    assert(!provider.transcribe_stub(normal_ctx).allowed);
    assert(!provider.start_session_stub(normal_ctx).allowed);

    // 3. Password & sensitive fields unconditionally block even local mock suggest & Agent.
    SuggestRequest blocked_req{"s1", 1, "nihao", "secret", password_ctx, {}};
    const auto blocked_resp = provider.suggest(blocked_req);
    assert(blocked_resp.blocked_by_privacy);
    assert(blocked_resp.candidates.empty());

    AgentRequest blocked_agent{"a1", "summarize", AgentPermission::ReadOnly, false, sensitive_ctx};
    const auto blocked_agent_resp = provider.run_task(blocked_agent);
    assert(blocked_agent_resp.blocked_by_privacy);
    assert(!blocked_agent_resp.executed);

    // 4. Normal context allows offline mock suggest and trims context window.
    const std::string long_ctx(200, 'x');
    assert(provider.guard().trim_minimal_context(long_ctx).size() == 64);

    SuggestRequest ok_req{"s2", 2, "ni", "hello", normal_ctx, {}};
    const auto ok_resp = provider.suggest(ok_req);
    assert(!ok_resp.blocked_by_privacy);
    assert(!ok_resp.candidates.empty());

    // 5. Agent is read-only by default; writes are rejected without approval.
    AgentRequest ro_req{"a2", "list notes", AgentPermission::ReadOnly, false, normal_ctx};
    const auto ro_resp = provider.run_task(ro_req);
    assert(ro_resp.executed);
    assert(!ro_resp.requires_approval);

    AgentRequest write_denied{"a3", "edit file", AgentPermission::WriteOrSideEffect, false, normal_ctx};
    const auto write_denied_resp = provider.run_task(write_denied);
    assert(!write_denied_resp.executed);
    assert(write_denied_resp.requires_approval);

    // Even when flag is enabled, missing explicit user approval still blocks execution.
    FeatureFlags write_flag;
    write_flag.enable_agent_write = true;
    MockProvider write_provider(write_flag);
    assert(!write_provider.run_task(write_denied).executed);

    AgentRequest write_approved{"a4", "edit file", AgentPermission::WriteOrSideEffect, true, normal_ctx};
    assert(write_provider.run_task(write_approved).executed);

    // 6. OS credential store holds no hardcoded keys by default.
    MockCredentialStore creds;
    assert(!creds.has_secret("openai_api_key"));
    assert(!creds.get_secret("gemini_api_key").has_value());

    std::cout << "test_privacy_guard: ALL ASSERTIONS PASSED\n";
    return 0;
}
