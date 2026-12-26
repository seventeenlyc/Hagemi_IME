#pragma once

#include "ai_worker/feature_flags.hpp"

#include <cstddef>
#include <string>

namespace hagemi::ai {

struct InputPrivacyContext {
    bool is_password_field = false;
    bool is_sensitive_scope = false;
    bool is_private_window = false;
    // Default/unknown input contexts deny AI until positively classified.
    bool classification_known = false;

    bool should_block_ai() const {
        return !classification_known || is_password_field || is_sensitive_scope || is_private_window;
    }
};

enum class AgentPermission {
    ReadOnly,
    WriteOrSideEffect,
};

struct AgentActionDecision {
    bool allowed = false;
    bool requires_user_approval = false;
    std::string reason;
};

// Enforces all Phase 1 privacy, context-minimization, mic gating, and Agent approval rules.
class PrivacyGuard {
public:
    explicit PrivacyGuard(FeatureFlags flags = {}) : flags_(flags) {}

    bool can_invoke_cloud_suggest(const InputPrivacyContext& ctx) const {
        if (ctx.should_block_ai()) {
            return false;
        }
        return flags_.enable_cloud_ai;
    }

    bool can_invoke_local_mock(const InputPrivacyContext& ctx) const {
        // Even local AI Worker IPC is blocked in password/sensitive fields.
        return !ctx.should_block_ai();
    }

    bool can_activate_mic(const InputPrivacyContext& ctx) const {
        if (ctx.should_block_ai()) {
            return false;
        }
        return flags_.enable_mic;
    }

    bool can_activate_live(const InputPrivacyContext& ctx) const {
        if (ctx.should_block_ai()) {
            return false;
        }
        return flags_.enable_live && flags_.enable_cloud_ai;
    }

    // Trims outgoing context to the minimal trailing window allowed by feature flags.
    std::string trim_minimal_context(const std::string& raw_context) const {
        if (flags_.max_context_chars == 0 || raw_context.empty()) {
            return "";
        }
        if (raw_context.size() <= flags_.max_context_chars) {
            return raw_context;
        }
        // The cap is in UTF-8 bytes: never emit a leading continuation byte.
        std::size_t start = raw_context.size() - flags_.max_context_chars;
        while (start < raw_context.size() &&
               (static_cast<unsigned char>(raw_context[start]) & 0xc0) == 0x80) {
            ++start;
        }
        return raw_context.substr(start);
    }

    // Agent is read-only by default. Any write/side-effect requires explicit user approval.
    AgentActionDecision check_agent_action(AgentPermission permission,
                                           bool user_explicitly_approved) const {
        if (permission == AgentPermission::ReadOnly) {
            return {true, false, "read_only_allowed"};
        }
        if (!flags_.enable_agent_write) {
            return {false, true, "agent_write_disabled_by_default"};
        }
        if (!user_explicitly_approved) {
            return {false, true, "explicit_user_approval_required"};
        }
        return {true, false, "approved_by_user"};
    }

    const FeatureFlags& flags() const {
        return flags_;
    }

private:
    FeatureFlags flags_;
};

} // namespace hagemi::ai
