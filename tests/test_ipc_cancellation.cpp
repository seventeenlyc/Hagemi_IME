#include "ipc/client_stub.hpp"
#include "ipc/protocol.hpp"
#include "platform_win_tsf/tsf_adapter.hpp"

#include <cassert>
#include <iostream>

int main() {
    using namespace hagemi::ipc;

    // 1. Worker offline never blocks typing in TSF adapter.
    hagemi::platform_win_tsf::TsfAdapter adapter(/*worker_online=*/false);
    adapter.set_privacy_context({false, false, false, true});
    assert(adapter.on_key_char('n'));
    assert(adapter.on_key_char('i'));
    assert(adapter.engine().state().preedit == "ni");
    assert(adapter.on_select_candidate(0) == "你");
    assert(adapter.ipc_client().inflight_count() == 0);

    // 2. Out-of-order response and stale seq cancellation.
    AsyncClientStub client(/*worker_online=*/true);
    SuggestFrameRequest req1{"r1", 1, 0, 120, "n", "", false, false};
    SuggestFrameRequest req2{"r2", 2, 0, 120, "ni", "", false, false};
    assert(client.submit_request(req1));
    assert(client.submit_request(req2));
    assert(client.inflight_count() == 1);

    // User types next char -> cancels older seq < 3.
    const CancelFrame cancel = client.cancel_older_than(3, 1);
    assert(cancel.up_to_seq == 3);
    assert(cancel.cancel_epoch == 1);
    assert(client.inflight_count() == 0);

    SuggestFrameResponse resp1{"r1", 1, 0, false, false, {"旧联想"}};
    assert(client.handle_response(resp1) == ResponseAcceptStatus::DroppedStaleEpoch);

    // 3. Timeout and worker_unavailable frames are dropped cleanly.
    SuggestFrameRequest req3{"r3", 3, 1, 120, "nihao", "", false, false};
    req3.seq = 4;
    assert(client.submit_request(req3));
    SuggestFrameResponse resp_timeout{"r3", 4, 1, true, false, {}};
    assert(client.handle_response(resp_timeout) == ResponseAcceptStatus::DroppedTimedOut);

    SuggestFrameRequest req4{"r4", 5, 1, 120, "nihao", "", false, false};
    assert(client.submit_request(req4));
    SuggestFrameResponse resp_down{"r4", 5, 1, false, true, {}};
    assert(client.handle_response(resp_down) == ResponseAcceptStatus::DroppedWorkerUnavailable);

    // 4. Fresh matching response is accepted; JSON serialization works.
    SuggestFrameRequest req5{"r5", 6, 1, 120, "ai", "hello", false, false};
    assert(req5.to_json_line().find("\"request_id\":\"r5\"") != std::string::npos);
    assert(client.submit_request(req5));
    SuggestFrameResponse resp5{"r5", 6, 1, false, false, {"AI 助手"}};
    assert(client.handle_response(resp5) == ResponseAcceptStatus::Accepted);

    // Reject a forged future seq/epoch without consuming the real request.
    SuggestFrameRequest req6{"r6", 7, 1, 120, "ni", "", false, false};
    assert(client.submit_request(req6));
    assert(client.handle_response({"r6", 8, 1, false, false, {}}) == ResponseAcceptStatus::DroppedMismatchedResponse);
    assert(client.handle_response({"r6", 7, 2, false, false, {}}) == ResponseAcceptStatus::DroppedMismatchedResponse);
    assert(client.handle_response({"r6", 7, 1, false, false, {}}) == ResponseAcceptStatus::Accepted);
    const auto t = std::chrono::steady_clock::now();
    assert(client.submit_request({"r7", 8, 1, 120, "ni", "", false, false}, t));
    assert(client.handle_response({"r7", 8, 1, false, false, {}}, t + std::chrono::milliseconds(121)) == ResponseAcceptStatus::DroppedTimedOut);
    for (std::uint64_t i = 9; i < 10000; ++i)
        assert(client.submit_request({"r" + std::to_string(i), i, 1, 120, "ni", "", false, false}));
    assert(client.inflight_count() == 1);
    client.set_worker_online(false);
    assert(client.inflight_count() == 0);
    assert(SuggestFrameRequest::escape_json(std::string(1, '\x01')) == "\\u0001");
    hagemi::platform_win_tsf::TsfAdapter privacy_adapter(true);
    assert(!privacy_adapter.on_key_char('n'));
    assert(privacy_adapter.engine().state().preedit.empty());
    assert(privacy_adapter.ipc_client().inflight_count() == 0); // unknown context
    privacy_adapter.set_privacy_context({false, false, false, true});
    assert(privacy_adapter.on_key_char('n'));
    assert(privacy_adapter.ipc_client().inflight_count() == 1);
    privacy_adapter.set_privacy_context({true, false, false, true});
    assert(privacy_adapter.ipc_client().inflight_count() == 0);
    assert(!privacy_adapter.on_key_char('n'));
    assert(privacy_adapter.engine().state().preedit.empty());
    assert(privacy_adapter.ipc_client().inflight_count() == 0);

    std::cout << "test_ipc_cancellation: ALL ASSERTIONS PASSED\n";
    return 0;
}
