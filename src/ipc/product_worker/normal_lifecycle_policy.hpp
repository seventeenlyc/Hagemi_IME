#pragma once
#include "worker_protocol.hpp"

namespace hagemi::ipc::product_worker {
// No authority to make requests: only admit one OFF-only backend startup
// per valid ON stretch. An unavailable read stops the backend but never
// clears the attempt latch. A valid OFF read re-arms the next ON.
enum class LifecycleAction { Stop, Start, Keep };
class NormalLifecyclePolicy {
public:
    LifecycleAction observe(SettingsIntent intent) noexcept {
        if (intent == SettingsIntent::Disabled) attempted_ = false;
        if (intent != SettingsIntent::Requested) return LifecycleAction::Stop;
        if (attempted_) return LifecycleAction::Keep;
        attempted_ = true;
        return LifecycleAction::Start;
    }
private:
    bool attempted_ = false;
};
} // namespace hagemi::ipc::product_worker
