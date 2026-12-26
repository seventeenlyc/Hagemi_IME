#include "in_memory_config_store.hpp"
#include "win_credential_store.hpp"

#include <cstdlib>
#include <cstring>
#include <ctime>
#include <iostream>
#include <string>

// Release-safe check macro: NEVER skipped by -DNDEBUG and evaluates cond exactly once.
#define REQUIRE(cond, msg)                                                      \
    do {                                                                        \
        const bool hagemi_req_ok_ = static_cast<bool>(cond);                    \
        if (!hagemi_req_ok_) {                                                  \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " -> "     \
                      << (msg) << "\n";                                         \
            return 1;                                                           \
        }                                                                       \
    } while (0)

#if defined(_WIN32)
static std::string read_env_var(const char* name) {
    char buf[256] = {};
    std::size_t len = 0;
    if (getenv_s(&len, buf, sizeof(buf), name) != 0 || len == 0) {
        return {};
    }
    return std::string(buf);
}

// RAII cleanup guard: removes ONLY the synthetic entry created by this run, even on assertion failure.
struct IsolatedCredCleanup {
    hagemi::config_store::WinCredentialStore& store;
    hagemi::config_store::ConfigKey key;
    bool created = false;
    ~IsolatedCredCleanup() {
        if (created) {
            const auto deleted=store.remove(key);
            const auto status=store.query_status(key);
            if(deleted.status!=hagemi::config_store::StoreStatus::Ok ||
               status.status!=hagemi::config_store::StoreStatus::Ok || status.configured)
                std::cerr << "[FAIL] synthetic credential cleanup could not be confirmed\n";
        }
    }
};
#endif

int main() {
    using namespace hagemi::config_store;

    // 1. SecretBuffer null-safety, pre-allocation bounds, move & wipe semantics.
    {
        SecretBuffer one = SecretBuffer::from_string("x");
        REQUIRE(one.size() == 1, "1-byte buffer created");
        // Regression: must NOT trigger UBSan null-pointer read!
        REQUIRE(!one.equals_bytes(nullptr, 1), "equals_bytes(nullptr,1) safe false on 1-byte buffer");
        REQUIRE(!one.equals_bytes(nullptr, 0), "equals_bytes(nullptr,0) false on non-empty buffer");

        SecretBuffer empty;
        REQUIRE(empty.equals_bytes(nullptr, 0), "equals_bytes(nullptr,0) true on empty buffer");
        REQUIRE(!empty.equals_bytes(nullptr, 1), "equals_bytes(nullptr,1) false on empty buffer");

        // Pre-allocation bounds: 4096 bytes & nullptr must fail cleanly without allocating.
        SecretBuffer out;
        const std::string huge(4096, 'z');
        REQUIRE(!SecretBuffer::try_from_string(huge, out) && out.empty(), "try_from_string(4096) rejected");
        REQUIRE(!SecretBuffer::try_from_bytes(nullptr, 5, out) && out.empty(), "try_from_bytes(nullptr,5) rejected");
        REQUIRE(!SecretBuffer::try_from_bytes(nullptr, 0, out) && out.empty(), "try_from_bytes(nullptr,0) rejected");
        REQUIRE(SecretBuffer::from_string(huge).empty(), "from_string(4096) returns empty");
        REQUIRE(SecretBuffer::from_bytes(nullptr, 4096).empty(), "from_bytes(nullptr,4096) returns empty");

        SecretBuffer b = SecretBuffer::from_string("synthetic-placeholder-001");
        REQUIRE(b.size() == 25 && b.equals_string("synthetic-placeholder-001"), "buffer initialized");
        SecretBuffer moved = std::move(b);
        REQUIRE(b.empty(), "moved-from buffer empty");
        REQUIRE(moved.equals_string("synthetic-placeholder-001"), "moved-to buffer matches");
        REQUIRE(SecretBuffer::try_from_bytes(moved.data(),moved.size(),moved) &&
                moved.equals_string("synthetic-placeholder-001"), "self-source replacement is safe");
        REQUIRE(SecretBuffer::try_from_bytes(moved.data()+10,11,moved) &&
                moved.equals_string("placeholder"), "aliased slice preserved");
        moved.clear();
        REQUIRE(moved.empty(), "cleared buffer empty");
    }

    // 2. Namespace & strict lowercase key validation (matches Windows CREDENTIALW case-insensitivity).
    {
        std::string target;
        REQUIRE(build_namespaced_target({"openai", "api_key"}, target) &&
                target == "hagemi_ime/v1/openai/api_key", "fixed lowercase namespace prefix enforced");

        // Uppercase rejected on BOTH service and name to prevent case-folding collisions.
        REQUIRE(!build_namespaced_target({"OpenAI", "api_key"}, target), "uppercase service rejected");
        REQUIRE(!build_namespaced_target({"openai", "API_KEY"}, target), "uppercase name rejected");
        REQUIRE(!build_namespaced_target({"openai", "Foo"}, target), "mixed-case Foo rejected");
        REQUIRE(build_namespaced_target({"openai", "foo"}, target), "lowercase foo accepted");

        REQUIRE(!build_namespaced_target({"", "api_key"}, target), "empty service rejected");
        REQUIRE(!build_namespaced_target({"openai/evil", "api_key"}, target), "slash in service rejected");
        REQUIRE(!build_namespaced_target({std::string(StoreLimits::kMaxServiceLen + 1, 'a'), "k"}, target), "overlong service rejected");
        REQUIRE(!build_namespaced_target({"openai", ""}, target), "empty name rejected");
        REQUIRE(!build_namespaced_target({"openai", ".."}, target), "dot-dot name rejected");
        REQUIRE(!build_namespaced_target({"openai", "a\\b"}, target), "backslash in name rejected");
        REQUIRE(!build_namespaced_target({"openai", std::string(StoreLimits::kMaxNameLen + 1, 'k')}, target), "overlong name rejected");

        REQUIRE(!is_valid_value(SecretBuffer{}), "empty value rejected");
        REQUIRE(is_valid_value(SecretBuffer::from_string("a")), "1-byte value valid");
        REQUIRE(is_valid_value(SecretBuffer::from_string(std::string(StoreLimits::kMaxValueBytes, 'x'))), "max-byte value valid");
        REQUIRE(!is_valid_value(SecretBuffer::from_string(std::string(StoreLimits::kMaxValueBytes + 1, 'x'))), "overlong value rejected");
        REQUIRE(!is_valid_value(SecretBuffer::from_string("bad\nvalue")), "control char value rejected");
        REQUIRE(!is_valid_value(SecretBuffer::from_string(" ")), "whitespace-only token rejected");
        REQUIRE(!is_valid_value(SecretBuffer::from_string("a b")), "embedded whitespace rejected");
        REQUIRE(!is_valid_value(SecretBuffer::from_string(std::string(1,static_cast<char>(0x80)))), "non-ASCII byte rejected");
    }

    // 3. Portable unit tests for Windows live-test environment gate logic.
    {
        REQUIRE(std::strcmp(evaluate_win_live_test_gate(nullptr, nullptr, nullptr, nullptr), "skip") == 0, "unset flag skips");
        REQUIRE(std::strcmp(evaluate_win_live_test_gate("0", "true", "github-hosted", "seventeenlyc/Hagemi_IME"), "skip") == 0, "flag=0 skips");
        REQUIRE(std::strcmp(evaluate_win_live_test_gate("1", "true", "github-hosted", "seventeenlyc/Hagemi_IME"), "allow") == 0, "exact hosted CI allows");
        REQUIRE(std::strcmp(evaluate_win_live_test_gate("1", "false", "github-hosted", "seventeenlyc/Hagemi_IME"), "reject") == 0, "GITHUB_ACTIONS!=true rejects");
        REQUIRE(std::strcmp(evaluate_win_live_test_gate("1", "true", "self-hosted", "seventeenlyc/Hagemi_IME"), "reject") == 0, "self-hosted runner rejects");
        REQUIRE(std::strcmp(evaluate_win_live_test_gate("1", "true", "github-hosted", "other/repo"), "reject") == 0, "other repo rejects");
    }

    // 4. InMemoryConfigStore: CRUD, overwrite, idempotent delete, service isolation, lowercase consistency, UI boolean-only status.
    {
        InMemoryConfigStore store;
        const IConfigStatusQuery& ui_view = store;

        const ConfigKey k_oa{"openai_compat", "endpoint_token"};
        const ConfigKey k_gm{"gemini", "endpoint_token"};

        // Case-folding parity check: Foo/foo uppercase rejected identically to Windows contract.
        REQUIRE(store.write({"openai_compat", "Foo"}, SecretBuffer::from_string("synth")).status == StoreStatus::InvalidInput, "Foo rejected in memory");
        REQUIRE(store.read({"openai_compat", "Foo"}).status == StoreStatus::InvalidInput, "read Foo rejected in memory");

        // Initially absent.
        const auto s0 = ui_view.query_status(k_oa);
        REQUIRE(s0.status == StoreStatus::Ok && !s0.configured, "initial status not configured");
        const auto r0 = store.read(k_oa);
        REQUIRE(r0.status == StoreStatus::NotFound && r0.value.empty(), "initial read NotFound");

        // Write synthetic value for service A only.
        REQUIRE(store.write(k_oa, SecretBuffer::from_string("synth-token-alpha")).status == StoreStatus::Ok, "write ok");

        // UI sees configured=true for A, false for B (service isolation).
        const auto sa1 = ui_view.query_status(k_oa);
        const auto sb1 = ui_view.query_status(k_gm);
        REQUIRE(sa1.status == StoreStatus::Ok && sa1.configured, "service A configured");
        REQUIRE(sb1.status == StoreStatus::Ok && !sb1.configured, "service B isolated");

        // Worker reads A, gets NotFound for B.
        const auto ra1 = store.read(k_oa);
        REQUIRE(ra1.status == StoreStatus::Ok && ra1.value.equals_string("synth-token-alpha"), "read A ok");
        REQUIRE(store.read(k_gm).status == StoreStatus::NotFound, "read B NotFound");

        // Explicit overwrite semantics.
        REQUIRE(store.write(k_oa, SecretBuffer::from_string("synth-token-beta")).status == StoreStatus::Ok, "overwrite ok");
        const auto ra2 = store.read(k_oa);
        REQUIRE(ra2.status == StoreStatus::Ok && ra2.value.equals_string("synth-token-beta"), "overwrite persisted");

        // Invalid input returns InvalidInput.
        REQUIRE(store.write({"bad/svc", "k"}, SecretBuffer::from_string("v")).status == StoreStatus::InvalidInput, "invalid write rejected");
        REQUIRE(store.read({"bad/svc", "k"}).status == StoreStatus::InvalidInput, "invalid read rejected");
        REQUIRE(store.remove({"bad/svc", "k"}).status == StoreStatus::InvalidInput, "invalid remove rejected");
        REQUIRE(ui_view.query_status({"bad/svc", "k"}).status == StoreStatus::InvalidInput, "invalid status rejected");

        // Idempotent delete (twice).
        REQUIRE(store.remove(k_oa).status == StoreStatus::Ok, "first delete ok");
        REQUIRE(store.remove(k_oa).status == StoreStatus::Ok, "second idempotent delete ok");
        const auto s_after = ui_view.query_status(k_oa);
        REQUIRE(s_after.status == StoreStatus::Ok && !s_after.configured, "status false after delete");
        REQUIRE(store.read(k_oa).status == StoreStatus::NotFound, "read NotFound after delete");
    }

    // 5. WinCredentialStore: Unsupported on non-Windows; strictly gated live isolated test on Windows.
    {
        WinCredentialStore win_store;
#if !defined(_WIN32)
        const ConfigKey k{"qa_synth", "placeholder"};
        REQUIRE(win_store.query_status(k).status == StoreStatus::Unsupported, "non-Windows status Unsupported");
        REQUIRE(win_store.read(k).status == StoreStatus::Unsupported, "non-Windows read Unsupported");
        REQUIRE(win_store.write(k, SecretBuffer::from_string("synth")).status == StoreStatus::Unsupported, "non-Windows write Unsupported");
        REQUIRE(win_store.remove(k).status == StoreStatus::Unsupported, "non-Windows remove Unsupported");
#else
        const std::string flag = read_env_var("HAGEMI_ALLOW_ISOLATED_WIN_CRED_TEST");
        const std::string gh_actions = read_env_var("GITHUB_ACTIONS");
        const std::string runner_env = read_env_var("RUNNER_ENVIRONMENT");
        const std::string gh_repo = read_env_var("GITHUB_REPOSITORY");
        const std::string decision = evaluate_win_live_test_gate(
            flag.c_str(), gh_actions.c_str(), runner_env.c_str(), gh_repo.c_str());

        if (decision == "reject") {
            std::cerr << "[FAIL] HAGEMI_ALLOW_ISOLATED_WIN_CRED_TEST=1 refused: requires "
                      << "GITHUB_ACTIONS=true, RUNNER_ENVIRONMENT=github-hosted, "
                      << "GITHUB_REPOSITORY=seventeenlyc/Hagemi_IME\n";
            return 2;
        }
        if (decision == "allow") {
            const std::string uniq = "run_" + std::to_string(static_cast<unsigned long long>(std::time(nullptr))) +
                "_" + std::to_string(GetCurrentProcessId()) + "_" + std::to_string(GetTickCount64());
            const ConfigKey k{"qa_isolated", uniq};
            // Confirm absent before creating.
            REQUIRE(win_store.read(k).status == StoreStatus::NotFound, "pre-write entry must not exist");
            const ConfigKey second{"qa_isolated_b",uniq};
            REQUIRE(win_store.read(second).status == StoreStatus::NotFound, "other test service absent");
            IsolatedCredCleanup cleanup{win_store, k, false};
            REQUIRE(win_store.write(k, SecretBuffer::from_string("synth-win-placeholder")).status == StoreStatus::Ok, "win write ok");
            cleanup.created = true;
            const auto st1 = win_store.query_status(k);
            REQUIRE(st1.status == StoreStatus::Ok && st1.configured, "win status true");
            const auto rd1 = win_store.read(k);
            REQUIRE(rd1.status == StoreStatus::Ok && rd1.value.equals_string("synth-win-placeholder"), "win read ok");
            REQUIRE(win_store.read(second).status==StoreStatus::NotFound,"win service isolation");
            REQUIRE(win_store.write(k,SecretBuffer::from_string("synth-win-overwrite")).status==StoreStatus::Ok,"win overwrite");
            REQUIRE(win_store.read(k).value.equals_string("synth-win-overwrite"),"win overwrite readback");
            REQUIRE(win_store.remove(k).status == StoreStatus::Ok, "win remove ok");
            cleanup.created = false;
            REQUIRE(win_store.read(k).status == StoreStatus::NotFound, "win read NotFound after remove");
            const auto st2 = win_store.query_status(k);
            REQUIRE(st2.status == StoreStatus::Ok && !st2.configured, "win status false after remove");
            REQUIRE(win_store.remove(k).status==StoreStatus::Ok,"win idempotent removal");
            // Deliberately malformed, synthetic-only OS record verifies that
            // read/status reject an invalid stored value as well as invalid writes.
            const ConfigKey malformed{"qa_isolated", uniq+"_bad"};
            REQUIRE(win_store.read(malformed).status==StoreStatus::NotFound,"malformed fixture absent");
            std::string full; REQUIRE(build_namespaced_target(malformed,full),"fixture target");
            std::wstring wtarget(full.begin(),full.end());
            BYTE blob[1]{0x0a};
            CREDENTIALW fixture{}; fixture.Type=CRED_TYPE_GENERIC; fixture.TargetName=wtarget.data();
            fixture.CredentialBlobSize=sizeof(blob); fixture.CredentialBlob=blob; fixture.Persist=CRED_PERSIST_LOCAL_MACHINE;
            IsolatedCredCleanup malformed_cleanup{win_store,malformed,false};
            REQUIRE(CredWriteW(&fixture,0)!=FALSE,"write malformed synthetic fixture");
            malformed_cleanup.created=true;
            const auto bad_status=win_store.query_status(malformed);
            REQUIRE(bad_status.status==StoreStatus::BackendError && !bad_status.configured,"malformed status denies");
            const auto bad_value=win_store.read(malformed);
            REQUIRE(bad_value.status==StoreStatus::BackendError && bad_value.value.empty(),"malformed read denies");
            REQUIRE(win_store.remove(malformed).status==StoreStatus::Ok,"remove malformed test fixture");
            malformed_cleanup.created=false;
            REQUIRE(win_store.read(malformed).status==StoreStatus::NotFound,"malformed fixture removed");
            std::cout << "Hosted isolated WinCredentialStore actual save/read/overwrite/status/remove/malformed rejection PASS\n";
        } else {
            std::cout << "Hosted isolated Windows credential runtime test skipped (explicit opt-in absent)\n";
        }
#endif
    }

    std::cout << "test_config_store: ALL CHECKS PASSED (Release-safe REQUIRE)\n";
    return 0;
}
