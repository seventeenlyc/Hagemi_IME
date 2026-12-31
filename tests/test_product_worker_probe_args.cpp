#include "HagemiProductWorkerProbe.hpp"
#include <cstdlib>
#include <iostream>
using hagemi::native_worker_probe::classify;
using hagemi::native_worker_probe::Mode;
#define REQUIRE(e) do { if (!(e)) { std::cerr << "require failed at " << __LINE__ << "\n"; std::abort(); } } while (false)
int main() {
    const wchar_t* normal[] = {L"WeaselServer.exe"};
    const wchar_t* existing[] = {L"WeaselServer.exe", L"/userdir"};
    const wchar_t* valid[] = {L"WeaselServer.exe", L"--hagemi-ai-worker-status"};
    const wchar_t* uppercase[] = {L"WeaselServer.exe", L"--HAGEMI-AI-WORKER-STATUS"};
    const wchar_t* extra[] = {L"WeaselServer.exe", L"--hagemi-ai-worker-status", L"/q"};
    const wchar_t* extra_first[] = {L"WeaselServer.exe", L"/q", L"--hagemi-ai-worker-status"};
    const wchar_t* suffix[] = {L"WeaselServer.exe", L"--hagemi-ai-worker-status=anything"};
    const wchar_t* null_arg[] = {L"WeaselServer.exe", nullptr};
    REQUIRE(classify(1, normal) == Mode::NormalServer);
    REQUIRE(classify(2, existing) == Mode::NormalServer);
    REQUIRE(classify(2, valid) == Mode::Status);
    REQUIRE(classify(2, uppercase) == Mode::Status);
    REQUIRE(classify(3, extra) == Mode::Reject);
    REQUIRE(classify(3, extra_first) == Mode::Reject);
    REQUIRE(classify(2, suffix) == Mode::Reject);
    REQUIRE(classify(2, null_arg) == Mode::Reject);
    REQUIRE(classify(0, nullptr) == Mode::Reject);
    std::cout << "Native worker probe exact zero-input argument gate PASS\n";
}
