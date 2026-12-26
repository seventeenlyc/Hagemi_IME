#pragma once

#include <cstddef>

namespace hagemi::ai {

// Privacy-by-default feature flags for Phase 1.
// Cloud AI, microphone/ASR, Live chat, and Agent writes are ALL disabled by default.
struct FeatureFlags {
    bool enable_cloud_ai = false;
    bool enable_mic = false;
    bool enable_live = false;
    bool enable_agent_write = false;
    std::size_t max_context_chars = 64;
};

} // namespace hagemi::ai
