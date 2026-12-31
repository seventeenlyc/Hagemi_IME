#include "../windows_worker_channel.hpp"
#include "persistent_session_fixture.hpp"
#include <fstream>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <aclapi.h>
#include <string>
#include <vector>

using namespace hagemi::ipc::worker_channel;

#define REQUIRE(e) do { if (!(e)) { std::fprintf(stderr, "REQUIRE at %d: %s (Win32 %lu)\n", \
    __LINE__, #e, static_cast<unsigned long>(GetLastError())); std::exit(1); } } while (0)

Handle start_child(const std::wstring& name, const wchar_t* mode, const std::wstring& root = {}) {
    std::vector<wchar_t> path(32768);
    const DWORD size = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    REQUIRE(size != 0 && size < path.size());
    std::wstring exe(path.data(), size);
    std::wstring line = L"\"" + exe + (root.empty() ? L"\" --client \"" : L"\" --broker \"") +
        name + L"\" " + std::to_wstring(GetCurrentProcessId()) + L" " +
        (root.empty() ? std::wstring(mode) : L"\"" + root + L"\"");
    STARTUPINFOW startup{}; startup.cb = sizeof(startup);
    PROCESS_INFORMATION info{};
    REQUIRE(CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, FALSE,
        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &info));
    Handle thread(info.hThread);
    return Handle(info.hProcess);
}

void wait_child(Handle& child, DWORD expected) {
    if (WaitForSingleObject(child.get(), 10000) != WAIT_OBJECT_0) {
        // Only terminate the exact process launched by this isolated test.
        (void)TerminateProcess(child.get(), 250);
        REQUIRE(false);
    }
    DWORD code = 255;
    REQUIRE(GetExitCodeProcess(child.get(), &code) && code == expected);
}

int child_run(const std::wstring& name, DWORD parent_pid, std::wstring_view mode) {
    Handle parent(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, parent_pid));
    if (!parent) return 2;
    if (mode == L"oversized") {
        Handle raw(CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
            OPEN_EXISTING, SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr));
        if (!raw || !matches_peer(raw.get(), false, parent.get())) return 9;
        std::string oversized(kMaxMessageBytes + 1, '!');
        DWORD written = 0;
        const BOOL ok = WriteFile(raw.get(), oversized.data(), static_cast<DWORD>(oversized.size()),
                                  &written, nullptr);
        const DWORD err = ok ? ERROR_SUCCESS : GetLastError();
        if (!ok && err != ERROR_BROKEN_PIPE && err != ERROR_NO_DATA &&
            err != ERROR_PIPE_NOT_CONNECTED) return 10;
        if (ok) {
            // Hold the tested peer live until the rejecting server closes it.
            char unexpected = 0; DWORD read = 0;
            if (ReadFile(raw.get(), &unexpected, 1, &read, nullptr) && read != 0) return 11;
        }
        return 0;
    }
    if (mode == L"wrong-server") {
        ConnectStatus status{};
        auto pipe = connect_peer(name, GetCurrentProcess(), &status);
        return !pipe && status == ConnectStatus::PeerRejected ? 0 : 3;
    }
    auto pipe = connect_peer(name, parent.get());
    if (!pipe) return mode == L"expect-close" ? 0 : 4;
    if (mode == L"normal") {
        // Binary framing preserves embedded NUL bytes; it does NOT parse a
        // provider request or accept a caller's identity claim.
        const std::string expected("ping\0request", 12);
        if (!pipe.write(expected, 3000)) return 5;
        std::string reply;
        if (!pipe.read(reply, 3000) || reply.size() != kMaxMessageBytes ||
            reply != std::string(kMaxMessageBytes, 'x')) return 6;
        return 0;
    }
    if (mode == L"idle") {
        Sleep(3000);
        return 0;
    }
    if (mode == L"expect-close") {
        std::string reply;
        return pipe.read(reply, 3000) ? 7 : 0;
    }
    return 8;
}

int broker_run(const std::wstring& name, DWORD parent_pid, const std::filesystem::path& root) {
    Handle parent(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, parent_pid));
    if (!parent) return 20;
    auto channel = connect_peer(name, parent.get());
    if (!channel) return 21;
    test::PersistentFixture fixture(root);
    std::string message;
    for (unsigned i = 0; i < 48; ++i) {
        if (!channel.read(message, 5000)) return 22;
        if (message == "STOP") return 0;
        if (!channel.write(fixture.handle(message), 3000)) return 23;
    }
    return 24;
}

void test_real_persistent_session() {
    namespace as = hagemi::app_settings;
    const auto name = new_address();
    const auto dir = std::filesystem::temp_directory_path() /
        (L"HagemiWorkerChannelTest-" + name.substr(name.size() - 32));
    // Only delete a uniquely created directory owned by this test.
    REQUIRE(std::filesystem::create_directory(dir));
    struct Cleanup {
        const std::filesystem::path path;
        ~Cleanup() { std::error_code ec; std::filesystem::remove_all(path, ec); }
    } cleanup{dir};
    as::AppSettingsStore settings(dir, dir / "settings.cfg");
    as::AppSettings config;
    config.ai_features_enabled = config.cloud_calls_enabled = true;
    config.provider = as::ProviderChoice::OpenAiCompat;
    config.model_id = "fixture-openai";
    REQUIRE(settings.save(config).ok());
    auto server = create_server(name); REQUIRE(server);
    auto child = start_child(name, L"", dir.wstring());
    AcceptStatus status{};
    auto channel = accept_peer(server, child.get(), 3000, status);
    REQUIRE(channel && status == AcceptStatus::Authenticated);
    const auto call = [&](const std::string& message) {
        std::string response;
        REQUIRE(channel.write(message, 3000));
        REQUIRE(channel.read(response, 3000));
        return response;
    };
    REQUIRE(call("STAMP") == "OFF");
    REQUIRE(call("RELOAD") == "APPLIED");
    REQUIRE(call("FOCUS") == "FOCUS OK");
    const auto first = call("STAMP");
    REQUIRE(first != "OFF");
    REQUIRE(call("S " + first + " 1 1 1 req_1 nihao") == "OK 2\t你好呀\t你好，请问");
    REQUIRE(call("CALLS") == "1");
    REQUIRE(call("RELOAD") == "APPLIED");
    REQUIRE(call("S " + first + " 1 1 2 req_2 nihao") == "ERR config_changed_dropped");
    REQUIRE(call("CALLS") == "1");
    config.provider = as::ProviderChoice::GeminiApi;
    config.model_id = "fixture-gemini";
    REQUIRE(settings.save(config).ok());
    REQUIRE(call("RELOAD") == "APPLIED");
    const auto second = call("STAMP");
    REQUIRE(second != first && second != "OFF");
    REQUIRE(call("S " + second + " 1 1 2 req_2 ai") == "OK 2\tAI 助手\tAI 输入法");
    REQUIRE(call("CALLS") == "2");
    REQUIRE(call("INVALIDATE") == "INVALIDATED");
    REQUIRE(call("S " + second + " 1 1 3 req_3 ai") == "ERR stale_result_dropped");
    REQUIRE(call("CALLS") == "2");
    // The same child must retain its session and refuse old authorization.
    REQUIRE(call("FOCUS") == "FOCUS OK");
    config.ai_features_enabled = false;
    REQUIRE(settings.save(config).ok());
    REQUIRE(call("RELOAD") == "DISABLED");
    REQUIRE(call("S " + second + " 1 1 3 req_3 ai") == "ERR disabled_by_default");
    REQUIRE(call("CALLS") == "2");
    // Re-enable, then corrupt the isolated settings file while the child is
    // alive. A distinct status proves this is not just a disabled fixture.
    config.ai_features_enabled = true;
    REQUIRE(settings.save(config).ok());
    REQUIRE(call("RELOAD") == "APPLIED");
    const auto third = call("STAMP");
    REQUIRE(third != "OFF" && third != second);
    {
        std::ofstream bad(dir / "settings.cfg", std::ios::binary | std::ios::trunc);
        REQUIRE(bad.is_open());
        bad << "malformed settings\n";
        bad.close();
        REQUIRE(bad.good());
    }
    REQUIRE(call("RELOAD") == "SETTINGS_UNAVAILABLE");
    REQUIRE(call("STAMP") == "OFF");
    REQUIRE(call("S " + third + " 1 1 3 req_3 ai") == "ERR disabled_by_default");
    REQUIRE(call("CALLS") == "2");
    REQUIRE(channel.write("STOP", 3000));
    wait_child(child, 0);
    std::printf("persistent actual offline Worker session over authenticated cross-process pipe PASS\n");
}

void verify_server_acl(HANDLE pipe, const LocalScope& scope) {
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    PACL dacl = nullptr;
    REQUIRE(GetSecurityInfo(pipe, SE_KERNEL_OBJECT, DACL_SECURITY_INFORMATION,
                           nullptr, nullptr, &dacl, nullptr, &descriptor) == ERROR_SUCCESS);
    REQUIRE(descriptor && dacl && dacl->AceCount == 1);
    SECURITY_DESCRIPTOR_CONTROL control = 0; DWORD revision = 0;
    REQUIRE(GetSecurityDescriptorControl(descriptor, &control, &revision));
    REQUIRE((control & SE_DACL_PROTECTED) != 0);
    void* raw_ace = nullptr;
    REQUIRE(GetAce(dacl, 0, &raw_ace));
    const auto* ace = static_cast<ACCESS_ALLOWED_ACE*>(raw_ace);
    REQUIRE(ace->Header.AceType == ACCESS_ALLOWED_ACE_TYPE);
    PSID expected = nullptr;
    REQUIRE(ConvertStringSidToSidW(scope.sid.c_str(), &expected));
    REQUIRE(EqualSid(expected, const_cast<DWORD*>(&ace->SidStart)));
    LocalFree(expected);
    LocalFree(descriptor);
    DWORD flags = 0;
    REQUIRE(GetHandleInformation(pipe, &flags) && !(flags & HANDLE_FLAG_INHERIT));
}

int wmain(int argc, wchar_t** argv) {
    if (argc == 5 && std::wstring_view(argv[1]) == L"--client") {
        const DWORD pid = std::wcstoul(argv[3], nullptr, 10);
        return child_run(argv[2], pid, argv[4]);
    }
    if (argc == 5 && std::wstring_view(argv[1]) == L"--broker") {
        const DWORD pid = std::wcstoul(argv[3], nullptr, 10);
        return broker_run(argv[2], pid, argv[4]);
    }
    REQUIRE(argc == 1);
    const auto name = new_address();
    REQUIRE(!name.empty() && name != new_address());
    LocalScope scope;
    REQUIRE(process_scope(GetCurrentProcess(), scope));
    REQUIRE(valid_address(name, scope));
    auto foreign = scope; foreign.session = scope.session ^ 1U;
    REQUIRE(!valid_address(name, foreign));
    REQUIRE(!valid_address(L"\\\\remote\\pipe\\HagemiIME", scope));
    REQUIRE(!create_server(name + L"x"));
    REQUIRE(!create_server(L"\\\\.\\pipe\\WrongName"));

    // Actual Windows cross-process same-SID/session exchange.
    auto server = create_server(name);
    REQUIRE(server);
    verify_server_acl(server.get(), scope);
    REQUIRE(!create_server(name)); // first and sole pipe instance
    auto child = start_child(name, L"normal");
    AcceptStatus status{};
    auto channel = accept_peer(server, child.get(), 3000, status);
    REQUIRE(channel && !server && status == AcceptStatus::Authenticated);
    std::string bytes;
    REQUIRE(channel.read(bytes, 3000) && bytes == std::string("ping\0request", 12));
    REQUIRE(!channel.write(std::string(kMaxMessageBytes + 1, 'y'), 3000));
    REQUIRE(channel.write(std::string(kMaxMessageBytes, 'x'), 3000));
    wait_child(child, 0);
    channel.close();

    // A different actual process must not authenticate as the expected peer.
    const auto name2 = new_address();
    server = create_server(name2); REQUIRE(server);
    child = start_child(name2, L"expect-close");
    REQUIRE(!accept_peer(server, GetCurrentProcess(), 3000, status));
    REQUIRE(status == AcceptStatus::PeerRejected);
    REQUIRE(!server);
    wait_child(child, 0);

    // The connect side must authenticate its expected server, too.
    const auto name3 = new_address();
    server = create_server(name3); REQUIRE(server);
    child = start_child(name3, L"wrong-server");
    wait_child(child, 0);
    server.reset();

    // An authenticated peer sending an oversized message must not deliver a
    // truncated prefix or allow the stream to be reused.
    const auto name4 = new_address();
    server = create_server(name4); REQUIRE(server);
    child = start_child(name4, L"oversized");
    channel = accept_peer(server, child.get(), 3000, status);
    REQUIRE(channel && status == AcceptStatus::Authenticated);
    bytes = "stale";
    ReadStatus read_status{};
    REQUIRE(!channel.read(bytes, 3000, &read_status) && !channel && bytes.empty());
    REQUIRE(read_status == ReadStatus::Oversized);
    wait_child(child, 0);

    const auto name5 = new_address();
    server = create_server(name5); REQUIRE(server);
    child = start_child(name5, L"idle");
    channel = accept_peer(server, child.get(), 3000, status);
    REQUIRE(channel && status == AcceptStatus::Authenticated);
    const auto read_before = GetTickCount64();
    REQUIRE(!channel.read(bytes, 50, &read_status) && !channel && bytes.empty());
    const auto read_elapsed = GetTickCount64() - read_before;
    REQUIRE(read_status == ReadStatus::TimedOut);
    REQUIRE(read_elapsed >= 30 && read_elapsed < 2000);
    REQUIRE(WaitForSingleObject(child.get(), 0) == WAIT_TIMEOUT);
    wait_child(child, 0);

    // No connected client: timeout closes the channel, not a hanging waiter.
    server = create_server(new_address()); REQUIRE(server);
    const auto before = GetTickCount64();
    REQUIRE(!accept_peer(server, GetCurrentProcess(), 75, status));
    REQUIRE(status == AcceptStatus::TimedOut);
    const auto elapsed = GetTickCount64() - before;
    REQUIRE(!server && elapsed >= 50 && elapsed < 3000);
    test_real_persistent_session();
    std::printf("native Worker channel: actual cross-process peer binding, bounds and timeout PASS\n");
    return 0;
}
