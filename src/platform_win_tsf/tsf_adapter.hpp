#pragma once

#include "ai_worker/privacy_guard.hpp"
#include "core/ime_engine.hpp"
#include "ipc/client_stub.hpp"

#include <string>

namespace hagemi::platform_win_tsf {

// Thin Windows 11 x64 TSF (Text Services Framework) adapter skeleton.
// Decouples Windows COM/TSF callbacks from cross-platform core/ and ipc/.
//
// IMPORTANT: Phase 1 does NOT install or register a system-wide TSF DLL.
// This adapter provides a compilable, testable bridge mirroring ITfKeyEventSink
// and ITfInputProcessorProfile boundaries without GPL-3.0 / Weasel dependencies.
class TsfAdapter {
public:
    TsfAdapter(bool worker_online = false)
        : ipc_client_(worker_online) {}

    void set_privacy_context(const ai::InputPrivacyContext& ctx) {
        // Any focus or privacy classification update invalidates prior composition/AI work.
        engine_.cancel_composition();
        const auto& st = engine_.state();
        (void)ipc_client_.cancel_older_than(st.seq, st.cancel_epoch);
        privacy_ctx_ = ctx;
    }

    // Mirrors ITfKeyEventSink::OnKeyDown for ASCII letters.
    // Returns immediately using offline PinyinEngine; AI suggestion IPC is best-effort.
    bool on_key_char(char ch) {
        // Unknown or sensitive contexts are not captured even by this mock
        // composing adapter. Real TSF will pass through ordinary keys.
        if (privacy_ctx_.should_block_ai()) return false;
        const bool handled = engine_.handle_char(ch);
        if (!handled) {
            return false;
        }
        const auto& st = engine_.state();
        ipc::SuggestFrameRequest req;
        req.request_id = "req_" + std::to_string(st.cancel_epoch) + "_" + std::to_string(st.seq);
        req.seq = st.seq;
        req.cancel_epoch = st.cancel_epoch;
        req.sensitive_input = privacy_ctx_.should_block_ai();
        if (!req.sensitive_input) req.preedit = st.preedit;
        (void)ipc_client_.submit_request(req);
        return true;
    }

    bool on_backspace() {
        const bool handled = engine_.handle_backspace();
        if (handled) {
            const auto& st = engine_.state();
            (void)ipc_client_.cancel_older_than(st.seq, st.cancel_epoch);
        }
        return handled;
    }

    std::string on_select_candidate(std::size_t index_in_page) {
        std::string committed = engine_.commit_candidate(index_in_page);
        const auto& st = engine_.state();
        (void)ipc_client_.cancel_older_than(st.seq, st.cancel_epoch);
        return committed;
    }

    void on_cancel() {
        engine_.cancel_composition();
        const auto& st = engine_.state();
        (void)ipc_client_.cancel_older_than(st.seq, st.cancel_epoch);
    }

    const core::PinyinEngine& engine() const {
        return engine_;
    }

    ipc::AsyncClientStub& ipc_client() {
        return ipc_client_;
    }

private:
    core::PinyinEngine engine_;
    ipc::AsyncClientStub ipc_client_;
    ai::InputPrivacyContext privacy_ctx_;
};

} // namespace hagemi::platform_win_tsf
