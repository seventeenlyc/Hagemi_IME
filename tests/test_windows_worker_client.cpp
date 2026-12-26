#ifdef _WIN32
#include "ipc/windows_worker_client.hpp"
#include <cassert>
#include <iostream>
#include <thread>
int main(int argc, char** argv) {
    assert(argc == 3);
    using namespace hagemi;
    ipc::WindowsWorkerClient client(std::filesystem::absolute(argv[1]));
    const ai::InputPrivacyContext normal{false, false, false, true};
    const ai::InputPrivacyContext sensitive{true, false, false, true};
    assert(!client.try_submit(1, 1, "secret", {}, true));
    assert(!client.try_submit(2, 1, "secret", sensitive, true));
    assert(!client.try_submit(3, 1, "ni", normal, false));
    assert(!client.try_take());
    bool submitted = false;
    for (int i = 0; i < 100 && !submitted; ++i) {
        submitted = client.try_submit(4, 1, "ni", normal, true);
        if (!submitted) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    assert(submitted);
    std::optional<ipc::WindowsWorkerClient::Result> out;
    for (int i = 0; i < 500 && !out; ++i) {
        out = client.try_take();
        if (!out) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    assert(out && out->seq == 4 && out->epoch == 1 && out->candidates.size() == 2);
    assert(out->candidates[0] == "你好呀");
    for (int i = 0; i < 100; ++i) {
        if (client.try_submit(5, 1, "ni", normal, true)) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    client.cancel();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    assert(!client.try_take());
    // Failed launch is a silent, recoverable no-result; not on a key-event path.
    ipc::WindowsWorkerClient missing(std::filesystem::absolute(argv[1]).parent_path() / "missing-worker.exe");
    (void)missing.try_submit(1, 1, "ni", normal, true);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    assert(!missing.try_take());
    // A hung synthetic child does not block submit and is killed on timeout.
    const auto start = std::chrono::steady_clock::now();
    {
        ipc::WindowsWorkerClient slow(std::filesystem::absolute(argv[2]));
        bool accepted = false;
        for (int i = 0; i < 100 && !accepted; ++i) {
            accepted = slow.try_submit(1, 1, "ni", normal, true);
            if (!accepted) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        assert(accepted);
        assert(std::chrono::steady_clock::now() - start < std::chrono::seconds(1));
        std::this_thread::sleep_for(std::chrono::milliseconds(800));
        assert(!slow.try_take());
    }
    assert(std::chrono::steady_clock::now() - start < std::chrono::seconds(3));
    std::cout << "Windows private worker IPC smoke: PASS\n";
}
#endif
