#pragma once

#include "ai_worker/privacy_guard.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace hagemi::ai {

struct CancellationToken {
    bool cancelled = false;
    std::uint64_t epoch = 0;
};

struct SuggestRequest {
    std::string request_id;
    std::uint64_t seq = 0;
    std::string preedit;
    std::string minimal_context;
    InputPrivacyContext privacy;
    CancellationToken cancel_token;
};

struct SuggestResponse {
    std::string request_id;
    std::uint64_t seq = 0;
    bool cancelled = false;
    bool blocked_by_privacy = false;
    std::vector<std::string> candidates;
};

struct AgentRequest {
    std::string request_id;
    std::string instruction;
    AgentPermission permission = AgentPermission::ReadOnly;
    bool user_explicitly_approved = false;
    InputPrivacyContext privacy;
};

struct AgentResponse {
    std::string request_id;
    bool executed = false;
    bool requires_approval = false;
    bool blocked_by_privacy = false;
    std::string message;
};

struct AsrChunkResult {
    bool allowed = false;
    std::string transcript;
    std::string status;
};

struct LiveSessionStatus {
    bool allowed = false;
    bool connected = false;
    std::string status;
};

class SuggestProvider {
public:
    virtual ~SuggestProvider() = default;
    virtual SuggestResponse suggest(const SuggestRequest& req) = 0;
};

class AgentProvider {
public:
    virtual ~AgentProvider() = default;
    virtual AgentResponse run_task(const AgentRequest& req) = 0;
};

class AsrProvider {
public:
    virtual ~AsrProvider() = default;
    virtual AsrChunkResult transcribe_stub(const InputPrivacyContext& ctx) = 0;
};

class LiveProvider {
public:
    virtual ~LiveProvider() = default;
    virtual LiveSessionStatus start_session_stub(const InputPrivacyContext& ctx) = 0;
};

} // namespace hagemi::ai
