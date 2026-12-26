#pragma once

#include "ai_worker/privacy_guard.hpp"
#include "ai_worker/provider_interface.hpp"

#include <string>

namespace hagemi::ai {

// Default offline mock provider for Phase 1.
// Makes zero network/paid API calls and enforces PrivacyGuard gates on every method.
class MockProvider final : public SuggestProvider,
                           public AgentProvider,
                           public AsrProvider,
                           public LiveProvider {
public:
    explicit MockProvider(FeatureFlags flags = {}) : guard_(flags) {}

    SuggestResponse suggest(const SuggestRequest& req) override {
        SuggestResponse resp;
        resp.request_id = req.request_id;
        resp.seq = req.seq;

        if (req.cancel_token.cancelled) {
            resp.cancelled = true;
            return resp;
        }
        if (!guard_.can_invoke_local_mock(req.privacy)) {
            resp.blocked_by_privacy = true;
            return resp;
        }

        const std::string trimmed = guard_.trim_minimal_context(req.minimal_context);
        if (req.preedit == "ni" || req.preedit == "nihao") {
            resp.candidates = {"你好呀", "你好，请问"};
        } else if (req.preedit == "ai") {
            resp.candidates = {"AI 助手", "AI 输入法"};
        } else if (!trimmed.empty() || !req.preedit.empty()) {
            resp.candidates = {"[mock联想] " + req.preedit};
        }
        return resp;
    }

    AgentResponse run_task(const AgentRequest& req) override {
        AgentResponse resp;
        resp.request_id = req.request_id;

        if (req.privacy.should_block_ai()) {
            resp.blocked_by_privacy = true;
            resp.message = "blocked_in_sensitive_context";
            return resp;
        }

        const auto decision = guard_.check_agent_action(
            req.permission, req.user_explicitly_approved);
        if (!decision.allowed) {
            resp.executed = false;
            resp.requires_approval = decision.requires_user_approval;
            resp.message = decision.reason;
            return resp;
        }

        resp.executed = true;
        resp.requires_approval = false;
        resp.message = "[mock_agent] " + decision.reason + ": " + req.instruction;
        return resp;
    }

    AsrChunkResult transcribe_stub(const InputPrivacyContext& ctx) override {
        if (!guard_.can_activate_mic(ctx)) {
            return {false, "", "mic_disabled_or_sensitive_context"};
        }
        return {true, "[mock_asr_transcript]", "ok"};
    }

    LiveSessionStatus start_session_stub(const InputPrivacyContext& ctx) override {
        if (!guard_.can_activate_live(ctx)) {
            return {false, false, "live_disabled_by_default_or_cloud_off"};
        }
        return {true, true, "mock_live_session_ready"};
    }

    const PrivacyGuard& guard() const {
        return guard_;
    }

private:
    PrivacyGuard guard_;
};

} // namespace hagemi::ai
