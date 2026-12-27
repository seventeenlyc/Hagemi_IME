#include "broker_snapshot_bridge.hpp"

#include <atomic>
#include <chrono>
#include <type_traits>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <string>
#include <thread>
#include <vector>

// Release-safe assertion macro (never skipped under -DNDEBUG).
#define REQUIRE(cond)                                                              \
    do {                                                                           \
        if (!(cond)) {                                                             \
            std::cerr << "REQUIRE FAILED at line " << __LINE__ << ": " #cond "\n"; \
            std::exit(1);                                                          \
        }                                                                          \
    } while (0)

namespace hagemi::settings_broker::snapshot {
struct BrokerSnapshotBridgeTestAccess {
    static BridgeResult apply(BrokerSnapshotBridge& b, const std::string& token,
                              std::uint64_t instance,
                              const settings_control::Snapshot& snap) {
        std::lock_guard<std::mutex> lock(b.mutex_);
        const auto status = b.check_token(token);
        if (status != BridgeStatus::Ok) return BridgeResult::make(status);
        if (instance != b.local_instance_id_) return BridgeResult::make(BridgeStatus::InvalidServiceToken);
        return b.apply_snapshot_locked(snap);
    }
};
} // namespace hagemi::settings_broker::snapshot

namespace {

using namespace hagemi::app_settings;
using namespace hagemi::config_store;
using namespace hagemi::settings_control;
using namespace hagemi::settings_broker::contract;
using namespace hagemi::settings_broker::snapshot;

constexpr const char* kTokenA = "0123456789abcdef0123456789abcdef";
constexpr const char* kTokenB = "0123456789abcdef0123456789abcdee";
constexpr const char* kTokenC = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";

class FakeClock final : public IMonotonicClock {
public:
    std::atomic<std::uint64_t> ms{1000U};
    std::uint64_t now_ms() const noexcept override { return ms.load(); }
    void advance(std::uint64_t d) noexcept { ms.fetch_add(d); }
};

class DummyCredQuery final : public IConfigStatusQuery {
public:
    ConfigStatusResult query_status(const ConfigKey& /*key*/) const override {
        ConfigStatusResult r;
        r.status = StoreStatus::Ok;
        r.configured = false;
        return r;
    }
};

struct TempDir {
    std::filesystem::path path;
    explicit TempDir(const std::string& tag) {
        static std::atomic<unsigned> serial{0U};
        const auto timestamp = std::chrono::steady_clock::now().time_since_epoch().count();
        for (unsigned attempt = 0; attempt < 64U; ++attempt) {
            const auto candidate = std::filesystem::temp_directory_path() /
                ("hagemi_009_" + tag + "_" + std::to_string(timestamp) + "_" +
                 std::to_string(serial.fetch_add(1U)));
            std::error_code ec;
            if (std::filesystem::create_directory(candidate, ec)) {
                path = candidate;
                return;
            }
            REQUIRE(!ec || ec == std::errc::file_exists);
        }
        REQUIRE(false);
    }
    ~TempDir() {
        std::error_code ec;
        if (!path.empty()) std::filesystem::remove_all(path, ec);
    }
};

AppSettings make_mock_enabled() {
    AppSettings s = AppSettings::safe_defaults();
    s.ai_features_enabled = true;
    s.cloud_calls_enabled = false;
    s.provider = ProviderChoice::MockLocal;
    return s;
}

void test_valid_mock_local_and_bad_settings_fail_closed() {
    TempDir tmp("valid_bad");
    AppSettingsStore store(tmp.path, tmp.path / "settings.cfg");
    DummyCredQuery creds;
    FakeClock clock;
    BrokerSnapshotBridge bridge(store, creds, clock, 5000U);

    // Default OFF before bind & reload.
    REQUIRE(!bridge.is_effective_enabled());

    REQUIRE(bridge.begin_service_instance(kTokenA).ok());
    // Missing file -> fail closed.
    REQUIRE(bridge.reload(kTokenA).status == BridgeStatus::SettingsLoadFailed);
    REQUIRE(!bridge.is_effective_enabled());
    REQUIRE(!bridge.current_view().authority.available);
    REQUIRE(bridge.current_view().authority.expires_at_ms == 0U);

    // Save valid MockLocal enabled settings -> reload enables authority.
    REQUIRE(store.save(make_mock_enabled()).ok());
    REQUIRE(bridge.reload(kTokenA).ok());
    REQUIRE(bridge.is_effective_enabled());

    // Issue request, register candidate, consume once.
    BoundRequestId req;
    REQUIRE(bridge.issue_request(kTokenA, 1U, 1U, 2000U, req).ok());
    REQUIRE(bridge.register_candidate(kTokenA, req, "mock_candidate").ok());
    std::string out;
    REQUIRE(bridge.verify_and_consume_candidate(kTokenA, req, out).ok());
    REQUIRE(out == "mock_candidate");

    // Corrupt settings file -> reload immediately fails closed.
    {
        std::ofstream f(tmp.path / "settings.cfg", std::ios::trunc);
        f << "not_valid_settings_data\n";
    }
    REQUIRE(bridge.reload(kTokenA).status == BridgeStatus::SettingsLoadFailed);
    REQUIRE(!bridge.is_effective_enabled());
    REQUIRE(!bridge.current_view().authority.available);
    REQUIRE(bridge.current_view().authority.expires_at_ms == 0U);
}

void test_non_mock_and_enable_disable_transitions() {
    TempDir tmp("non_mock");
    AppSettingsStore store(tmp.path, tmp.path / "settings.cfg");
    DummyCredQuery creds;
    FakeClock clock;
    BrokerSnapshotBridge bridge(store, creds, clock, 5000U);
    REQUIRE(bridge.begin_service_instance(kTokenA).ok());

    // Valid MockLocal but ai_features_enabled = false -> AuthorityDisabled (OFF).
    AppSettings off = AppSettings::safe_defaults();
    REQUIRE(store.save(off).ok());
    REQUIRE(bridge.reload(kTokenA).status == BridgeStatus::AuthorityDisabled);
    REQUIRE(!bridge.is_effective_enabled());
    REQUIRE(bridge.current_view().authority.available);

    // Turn ON -> works.
    REQUIRE(store.save(make_mock_enabled()).ok());
    REQUIRE(bridge.reload(kTokenA).ok());
    REQUIRE(bridge.is_effective_enabled());

    // OpenAiCompat provider rejected -> OFF.
    AppSettings openai = make_mock_enabled();
    openai.provider = ProviderChoice::OpenAiCompat;
    openai.model_id = "gpt-test";
    REQUIRE(store.save(openai).ok());
    REQUIRE(bridge.reload(kTokenA).status == BridgeStatus::NonMockProviderRejected);
    REQUIRE(!bridge.is_effective_enabled());
    REQUIRE(!bridge.current_view().authority.available);

    // GeminiApi provider rejected -> OFF.
    AppSettings gemini = make_mock_enabled();
    gemini.provider = ProviderChoice::GeminiApi;
    gemini.model_id = "models/gemini-test";
    REQUIRE(store.save(gemini).ok());
    REQUIRE(bridge.reload(kTokenA).status == BridgeStatus::NonMockProviderRejected);
    REQUIRE(!bridge.is_effective_enabled());
    REQUIRE(!bridge.current_view().authority.available);

    // Back to MockLocal enabled -> works again.
    REQUIRE(store.save(make_mock_enabled()).ok());
    REQUIRE(bridge.reload(kTokenA).ok());
    REQUIRE(bridge.is_effective_enabled());
}

void test_token_identity_boundary_and_restart() {
    TempDir tmp("tokens");
    AppSettingsStore store(tmp.path, tmp.path / "settings.cfg");
    REQUIRE(store.save(make_mock_enabled()).ok());
    DummyCredQuery creds;
    FakeClock clock;
    BrokerSnapshotBridge bridge(store, creds, clock, 5000U);

    // Reject invalid tokens (short, uppercase, non-hex).
    REQUIRE(bridge.begin_service_instance("abcd").status == BridgeStatus::InvalidServiceToken);
    REQUIRE(bridge.begin_service_instance("0123456789ABCDEF0123456789ABCDEF").status ==
            BridgeStatus::InvalidServiceToken);
    REQUIRE(bridge.begin_service_instance("0123456789abcdef0123456789abcdeg").status ==
            BridgeStatus::InvalidServiceToken);

    // Bind TokenA & enable.
    REQUIRE(bridge.begin_service_instance(kTokenA).ok());
    REQUIRE(bridge.reload(kTokenA).ok());
    const auto view1 = bridge.current_view();
    REQUIRE(view1.local_instance_id == 1U);
    REQUIRE(view1.service_instance_token == kTokenA);

    BoundRequestId old_req;
    REQUIRE(bridge.issue_request(kTokenA, 1U, 1U, 2000U, old_req).ok());
    REQUIRE(bridge.register_candidate(kTokenA, old_req, "before_restart").ok());

    // Restart with TokenB -> strictly increasing local_instance_id, old req/token rejected.
    REQUIRE(bridge.begin_service_instance(kTokenB).ok());
    REQUIRE(!bridge.is_effective_enabled());
    REQUIRE(bridge.reload(kTokenB).ok());
    const auto view2 = bridge.current_view();
    REQUIRE(view2.local_instance_id == 2U);
    REQUIRE(view2.service_instance_token == kTokenB);

    std::string out = "sentinel";
    REQUIRE(bridge.verify_and_consume_candidate(kTokenA, old_req, out).status ==
            BridgeStatus::InvalidServiceToken);
    REQUIRE(out.empty());
    REQUIRE(!bridge.verify_and_consume_candidate(kTokenB, old_req, out).ok());
    REQUIRE(out.empty());

    // Reusing historical TokenA is rejected.
    REQUIRE(bridge.begin_service_instance(kTokenA).status == BridgeStatus::ServiceTokenReused);
    REQUIRE(!bridge.is_effective_enabled());
    REQUIRE(!bridge.current_view().authority.available);
}

void test_generation_conflict_expiry_no_cache_renewal_and_overflow() {
    TempDir tmp("gen_exp");
    AppSettingsStore store(tmp.path, tmp.path / "settings.cfg");
    REQUIRE(store.save(make_mock_enabled()).ok());
    DummyCredQuery creds;
    FakeClock clock;
    BrokerSnapshotBridge bridge(store, creds, clock, 2000U);
    REQUIRE(bridge.begin_service_instance(kTokenC).ok());

    Snapshot s1;
    s1.generation = 5U;
    s1.ok = true;
    s1.fallback = false;
    s1.settings = make_mock_enabled();
    s1.error = SettingsStatus::Ok;
    REQUIRE(BrokerSnapshotBridgeTestAccess::apply(bridge, kTokenC, 1U, s1).ok());
    REQUIRE(bridge.is_effective_enabled());

    // Same-generation conflict fails closed.
    Snapshot conflict = s1;
    conflict.settings.ai_features_enabled = false;
    REQUIRE(BrokerSnapshotBridgeTestAccess::apply(bridge, kTokenC, 1U, conflict).status == BridgeStatus::GenerationConflict);
    REQUIRE(!bridge.is_effective_enabled());
    REQUIRE(!bridge.current_view().authority.available);
    REQUIRE(BrokerSnapshotBridgeTestAccess::apply(bridge, kTokenC, 1U, s1).status ==
            BridgeStatus::GenerationConflict);
    REQUIRE(!bridge.is_effective_enabled());

    // Out-of-order older generation rejected.
    Snapshot older = s1;
    older.generation = 4U;
    REQUIRE(BrokerSnapshotBridgeTestAccess::apply(bridge, kTokenC, 1U, older).status == BridgeStatus::GenerationOutOfOrder);
    REQUIRE(!bridge.is_effective_enabled());

    // Advance to gen 6, let TTL expire; replaying identical gen 6 must NOT renew from cache.
    Snapshot s6 = s1;
    s6.generation = 6U;
    REQUIRE(BrokerSnapshotBridgeTestAccess::apply(bridge, kTokenC, 1U, s6).ok());
    REQUIRE(bridge.is_effective_enabled());
    clock.advance(2000U);
    REQUIRE(!bridge.is_effective_enabled());
    REQUIRE(BrokerSnapshotBridgeTestAccess::apply(bridge, kTokenC, 1U, s6).status == BridgeStatus::SnapshotExpired);
    REQUIRE(!bridge.is_effective_enabled());

    Snapshot inconsistent = s1;
    inconsistent.generation = 7U;
    inconsistent.error = SettingsStatus::InternalError;
    REQUIRE(BrokerSnapshotBridgeTestAccess::apply(bridge, kTokenC, 1U, inconsistent).status ==
            BridgeStatus::SettingsLoadFailed);
    REQUIRE(!bridge.is_effective_enabled());

    // Overflow ceiling (UINT64_MAX) halts fail-closed instead of wrapping.
    Snapshot s_max = s1;
    s_max.generation = std::numeric_limits<std::uint64_t>::max();
    REQUIRE(BrokerSnapshotBridgeTestAccess::apply(bridge, kTokenC, 1U, s_max).status == BridgeStatus::OverflowHalted);
    REQUIRE(!bridge.is_effective_enabled());
    REQUIRE(!bridge.current_view().authority.available);
    REQUIRE(bridge.current_view().authority.expires_at_ms == 0U);
    REQUIRE(bridge.reload(kTokenC).status == BridgeStatus::OverflowHalted);
}

void test_revocation_and_concurrent_readers() {
    TempDir tmp("concurrency");
    AppSettingsStore store(tmp.path, tmp.path / "settings.cfg");
    REQUIRE(store.save(make_mock_enabled()).ok());
    DummyCredQuery creds;
    FakeClock clock;
    BrokerSnapshotBridge bridge(store, creds, clock, 5000U);
    REQUIRE(bridge.begin_service_instance(kTokenA).ok());
    REQUIRE(bridge.reload(kTokenA).ok());

    BoundRequestId req;
    REQUIRE(bridge.issue_request(kTokenA, 1U, 1U, 3000U, req).ok());
    REQUIRE(bridge.register_candidate(kTokenA, req, "to_revoke").ok());

    bridge.revoke_all();
    std::string out = "sentinel";
    REQUIRE(!bridge.verify_and_consume_candidate(kTokenA, req, out).ok());
    REQUIRE(out.empty());

    // Re-enable and verify concurrent readers observe consistent, non-torn views.
    REQUIRE(bridge.reload(kTokenA).ok());
    BoundRequestId race;
    REQUIRE(bridge.issue_request(kTokenA, 1U, 2U, 3000U, race).ok());
    REQUIRE(bridge.register_candidate(kTokenA, race, "race").ok());
    std::atomic<unsigned> winners{0U};
    std::atomic<unsigned> ready{0U};
    std::atomic<bool> go{false};
    const auto consume = [&]() {
        ready.fetch_add(1U);
        while (!go.load()) std::this_thread::yield();
        std::string result = "not_empty";
        if (bridge.verify_and_consume_candidate(kTokenA, race, result).ok()) {
            REQUIRE(result == "race");
            winners.fetch_add(1U);
        } else {
            REQUIRE(result.empty());
        }
    };
    std::thread a(consume), b(consume);
    while (ready.load() != 2U) std::this_thread::yield();
    go.store(true);
    a.join(); b.join();
    REQUIRE(winners.load() == 1U);
    std::atomic<bool> stop{false};
    std::vector<std::thread> readers;
    for (int i = 0; i < 4; ++i) {
        readers.emplace_back([&]() {
            while (!stop.load()) {
                const auto v = bridge.current_view();
                REQUIRE(v.initialized);
                REQUIRE(v.service_instance_token == kTokenA);
                REQUIRE(v.local_instance_id == 1U);
            }
        });
    }
    for (int i = 0; i < 20; ++i) {
        REQUIRE(bridge.reload(kTokenA).ok());
    }
    stop.store(true);
    for (auto& t : readers) {
        t.join();
    }
}

// Public callers cannot supply a mutable authority or inject snapshot objects.
template <typename T, typename = void> struct has_snapshot_input : std::false_type {};
template <typename T> struct has_snapshot_input<T, std::void_t<
    decltype(std::declval<T&>().apply_trusted_snapshot(std::declval<const Snapshot&>()))
>> : std::true_type {};
static_assert(!has_snapshot_input<BrokerSnapshotBridge>::value, "no raw snapshot input API");
static_assert(!std::is_constructible_v<BrokerSnapshotBridge, ControlSession&, BrokerAuthorityContract&>,
              "no mutable external contract or control owner");

void test_stale_reload_and_snapshot_from_previous_instance() {
    TempDir tmp("stale_instance");
    AppSettingsStore store(tmp.path, tmp.path / "settings.cfg");
    REQUIRE(store.save(make_mock_enabled()).ok());
    DummyCredQuery creds;
    FakeClock clock;
    BrokerSnapshotBridge bridge(store, creds, clock, 2000U);
    REQUIRE(bridge.begin_service_instance(kTokenA).ok());
    REQUIRE(bridge.reload(kTokenA).ok());
    Snapshot stale;
    stale.generation = bridge.current_view().control_generation;
    stale.ok = true;
    stale.fallback = false;
    stale.settings = make_mock_enabled();
    stale.error = SettingsStatus::Ok;
    BoundRequestId request;
    REQUIRE(bridge.issue_request(kTokenA, 1U, 1U, 1000U, request).ok());
    REQUIRE(bridge.register_candidate(kTokenA, request, "old").ok());
    REQUIRE(store.save(AppSettings::safe_defaults()).ok());
    REQUIRE(bridge.begin_service_instance(kTokenB).ok());
    REQUIRE(!bridge.is_effective_enabled());
    REQUIRE(bridge.reload(kTokenA).status == BridgeStatus::InvalidServiceToken);
    REQUIRE(BrokerSnapshotBridgeTestAccess::apply(bridge, kTokenA, 1U, stale).status ==
            BridgeStatus::InvalidServiceToken);
    REQUIRE(BrokerSnapshotBridgeTestAccess::apply(bridge, kTokenB, 1U, stale).status ==
            BridgeStatus::InvalidServiceToken);
    // Even a fixture replay using the new epoch cannot renew an old control generation.
    REQUIRE(BrokerSnapshotBridgeTestAccess::apply(bridge, kTokenB, 2U, stale).status ==
            BridgeStatus::GenerationOutOfOrder);
    REQUIRE(!bridge.is_effective_enabled());
    REQUIRE(bridge.reload(kTokenB).status == BridgeStatus::AuthorityDisabled);
    REQUIRE(!bridge.is_effective_enabled());
    REQUIRE(store.save(make_mock_enabled()).ok());
    REQUIRE(bridge.reload(kTokenB).ok());
    // Stale-token calls do not interfere with an now-active new instance.
    REQUIRE(bridge.reload(kTokenA).status == BridgeStatus::InvalidServiceToken);
    REQUIRE(BrokerSnapshotBridgeTestAccess::apply(bridge, kTokenB, 1U, stale).status ==
            BridgeStatus::InvalidServiceToken);
    REQUIRE(bridge.is_effective_enabled());
    std::string out = "sentinel";
    REQUIRE(!bridge.verify_and_consume_candidate(kTokenB, request, out).ok());
    REQUIRE(out.empty());
}

class StepClock final : public IMonotonicClock {
public:
    mutable std::atomic<std::uint64_t> ms{1000U};
    std::atomic<bool> step{false};
    std::uint64_t now_ms() const noexcept override { return step.load() ? ms.fetch_add(1U) : ms.load(); }
};

void test_atomic_view_at_expiry_boundary_and_bad_ttl() {
    TempDir tmp("view_boundary");
    AppSettingsStore store(tmp.path, tmp.path / "settings.cfg");
    REQUIRE(store.save(make_mock_enabled()).ok());
    DummyCredQuery creds;
    StepClock clock;
    BrokerSnapshotBridge invalid(store, creds, clock, 0U);
    REQUIRE(invalid.begin_service_instance(kTokenA).status == BridgeStatus::InvalidTtl);
    REQUIRE(!invalid.is_effective_enabled());
    BrokerSnapshotBridge invalid_high(store, creds, clock, ContractLimits::kMaxAuthorityTtlMs + 1U);
    REQUIRE(invalid_high.begin_service_instance(kTokenA).status == BridgeStatus::InvalidTtl);
    REQUIRE(!invalid_high.is_effective_enabled());
    BrokerSnapshotBridge bridge(store, creds, clock, 2U);
    REQUIRE(bridge.begin_service_instance(kTokenA).ok());
    REQUIRE(bridge.reload(kTokenA).ok());
    const auto before = bridge.current_view();
    clock.ms = before.authority.expires_at_ms - 1U;
    clock.step = true;
    const auto boundary = bridge.current_view();
    REQUIRE(boundary.authority.effective_enabled == boundary.effective_enabled);
    REQUIRE(boundary.effective_enabled);
    const auto expired = bridge.current_view();
    REQUIRE(!expired.effective_enabled);
    REQUIRE(!expired.authority.effective_enabled);
    REQUIRE(!expired.authority.available);
    REQUIRE(expired.authority.expires_at_ms == 0U);
}

void test_token_history_capacity_latches_off() {
    TempDir tmp("token_capacity");
    AppSettingsStore store(tmp.path, tmp.path / "settings.cfg");
    REQUIRE(store.save(make_mock_enabled()).ok());
    DummyCredQuery creds;
    FakeClock clock;
    BrokerSnapshotBridge bridge(store, creds, clock, 2000U);
    for (std::size_t i=0; i<BridgeLimits::kMaxRememberedTokens; ++i) {
        std::string token(32U, '0');
        token[30] = "0123456789abcdef"[(i >> 4U) & 15U];
        token[31] = "0123456789abcdef"[i & 15U];
        REQUIRE(bridge.begin_service_instance(token).ok());
        REQUIRE(bridge.reload(token).ok());
    }
    REQUIRE(bridge.begin_service_instance(kTokenC).status == BridgeStatus::OverflowHalted);
    REQUIRE(!bridge.is_effective_enabled());
    REQUIRE(!bridge.current_view().authority.available);
    REQUIRE(bridge.begin_service_instance(kTokenB).status == BridgeStatus::OverflowHalted);
}


Snapshot fixture(std::uint64_t generation, const AppSettings& settings = make_mock_enabled()) {
    Snapshot s;
    s.generation = generation;
    s.ok = true;
    s.fallback = false;
    s.settings = settings;
    s.error = SettingsStatus::Ok;
    return s;
}

void require_unavailable(BrokerSnapshotBridge& bridge, const char* token = kTokenA) {
    const auto v = bridge.current_view();
    REQUIRE(!v.effective_enabled);
    REQUIRE(!v.authority.available);
    REQUIRE(!v.authority.effective_enabled);
    REQUIRE(v.authority.expires_at_ms == 0U);
    BoundRequestId id{1U, 1U, 1U, 1U, 1U};
    const auto r = bridge.issue_request(token, 1U, 1U, 100U, id);
    REQUIRE(r.status == BridgeStatus::ContractError);
    REQUIRE(r.contract_status == ContractStatus::AuthorityUnavailable);
    REQUIRE(!id.is_well_formed());
}

void test_cloud_permission_and_invalid_settings_fail_closed() {
    TempDir tmp("permission_gate");
    AppSettingsStore store(tmp.path, tmp.path / "settings.cfg");
    REQUIRE(store.save(make_mock_enabled()).ok());
    DummyCredQuery creds;
    FakeClock clock;
    BrokerSnapshotBridge bridge(store, creds, clock, 5000U);
    REQUIRE(bridge.begin_service_instance(kTokenA).ok());
    REQUIRE(bridge.reload(kTokenA).ok());

    // Valid persisted cloud settings must hit the explicit policy rejection,
    // not the generic non-Mock provider rejection.
    AppSettings cloud = make_mock_enabled();
    cloud.provider = ProviderChoice::OpenAiCompat;
    cloud.model_id = "model-test";
    cloud.cloud_calls_enabled = true;
    REQUIRE(store.save(cloud).ok());
    REQUIRE(bridge.reload(kTokenA).status == BridgeStatus::CloudCallsRejected);
    require_unavailable(bridge);

    // Each previously unrepresented capability is rejected in the offline
    // bridge even if the master switch is OFF (no implied authorization).
    constexpr bool AppSettings::* flags[] = {
        &AppSettings::include_context, &AppSettings::voice_input_enabled,
        &AppSettings::live_companion_enabled, &AppSettings::screen_capture_enabled,
        &AppSettings::doc_capture_enabled
    };
    for (const auto flag : flags) {
        for (const bool enabled : {false, true}) {
            AppSettings settings = make_mock_enabled();
            settings.ai_features_enabled = enabled;
            settings.*flag = true;
            REQUIRE(store.save(settings).ok());
            REQUIRE(bridge.reload(kTokenA).status ==
                    BridgeStatus::UnsupportedPermissionsRejected);
            require_unavailable(bridge);
        }
    }

    // Detached fixtures cover impossible decoded snapshots and exact replay.
    auto invalid = fixture(100U);
    invalid.settings.schema_version = 99U;
    REQUIRE(BrokerSnapshotBridgeTestAccess::apply(bridge, kTokenA, 1U, invalid).status ==
            BridgeStatus::SettingsInvalid);
    REQUIRE(BrokerSnapshotBridgeTestAccess::apply(bridge, kTokenA, 1U, invalid).status ==
            BridgeStatus::SettingsInvalid);
    require_unavailable(bridge);
    auto mock_cloud = fixture(101U);
    mock_cloud.settings.cloud_calls_enabled = true;
    REQUIRE(BrokerSnapshotBridgeTestAccess::apply(bridge, kTokenA, 1U, mock_cloud).status ==
            BridgeStatus::CloudCallsRejected);
    REQUIRE(BrokerSnapshotBridgeTestAccess::apply(bridge, kTokenA, 1U, mock_cloud).status ==
            BridgeStatus::CloudCallsRejected);
    require_unavailable(bridge);
}

void test_replay_preserves_disabled_failure_revoke_and_clock_status() {
    TempDir tmp("replay_status");
    AppSettingsStore store(tmp.path, tmp.path / "settings.cfg");
    REQUIRE(store.save(make_mock_enabled()).ok());
    DummyCredQuery creds;
    FakeClock clock;
    BrokerSnapshotBridge bridge(store, creds, clock, 5000U);
    REQUIRE(bridge.begin_service_instance(kTokenA).ok());

    auto off = fixture(5U, AppSettings::safe_defaults());
    REQUIRE(BrokerSnapshotBridgeTestAccess::apply(bridge, kTokenA, 1U, off).status ==
            BridgeStatus::AuthorityDisabled);
    REQUIRE(BrokerSnapshotBridgeTestAccess::apply(bridge, kTokenA, 1U, off).status ==
            BridgeStatus::AuthorityDisabled);
    REQUIRE(bridge.current_view().authority.available);

    auto failed = fixture(6U);
    failed.ok = false;
    failed.fallback = true;
    REQUIRE(BrokerSnapshotBridgeTestAccess::apply(bridge, kTokenA, 1U, failed).status ==
            BridgeStatus::SettingsLoadFailed);
    REQUIRE(BrokerSnapshotBridgeTestAccess::apply(bridge, kTokenA, 1U, failed).status ==
            BridgeStatus::SettingsLoadFailed);
    require_unavailable(bridge);

    auto active = fixture(7U);
    REQUIRE(BrokerSnapshotBridgeTestAccess::apply(bridge, kTokenA, 1U, active).ok());
    bridge.revoke_all();
    REQUIRE(BrokerSnapshotBridgeTestAccess::apply(bridge, kTokenA, 1U, active).status ==
            BridgeStatus::AuthorityDisabled);
    REQUIRE(bridge.current_view().authority.available);

    active.generation = 8U;
    REQUIRE(BrokerSnapshotBridgeTestAccess::apply(bridge, kTokenA, 1U, active).ok());
    clock.ms = 900U;  // actual contract check observes clock rollback
    const auto v = bridge.current_view();
    REQUIRE(!v.effective_enabled);
    REQUIRE(!v.authority.available);
    const auto replay = BrokerSnapshotBridgeTestAccess::apply(bridge, kTokenA, 1U, active);
    REQUIRE(replay.status == BridgeStatus::ContractError);
    REQUIRE(replay.contract_status == ContractStatus::ClockAnomaly);
    require_unavailable(bridge);

    // Clock recovery does not renew a cached generation; fresh publication
    // is required, which can recover a known reversible failure.
    clock.ms = 1100U;
    REQUIRE(BrokerSnapshotBridgeTestAccess::apply(bridge, kTokenA, 1U, active).contract_status ==
            ContractStatus::ClockAnomaly);
    require_unavailable(bridge);
    active.generation = 9U;
    REQUIRE(BrokerSnapshotBridgeTestAccess::apply(bridge, kTokenA, 1U, active).ok());
    REQUIRE(bridge.is_effective_enabled());

    // Exercise clock failure during a request rather than via a view.
    clock.ms = 0U;
    BoundRequestId id;
    const auto issue = bridge.issue_request(kTokenA, 1U, 1U, 100U, id);
    REQUIRE(issue.contract_status == ContractStatus::ClockAnomaly);
    REQUIRE(!id.is_well_formed());
    require_unavailable(bridge);
    REQUIRE(BrokerSnapshotBridgeTestAccess::apply(bridge, kTokenA, 1U, active).contract_status ==
            ContractStatus::ClockAnomaly);
}

void test_disabled_or_revoked_publication_observes_expiry_and_rollback() {
    for (bool revoked : {false, true}) {
        for (bool rollback : {false, true}) {
            for (bool observe_first : {false, true}) {
                TempDir tmp("disabled_observation");
                AppSettingsStore store(tmp.path, tmp.path / "settings.cfg");
                DummyCredQuery creds;
                FakeClock clock;
                BrokerSnapshotBridge bridge(store, creds, clock, 2000U);
                REQUIRE(bridge.begin_service_instance(kTokenA).ok());
                const auto snap = fixture(5U, revoked ? make_mock_enabled() : AppSettings::safe_defaults());
                REQUIRE(BrokerSnapshotBridgeTestAccess::apply(bridge, kTokenA, 1U, snap).status ==
                        (revoked ? BridgeStatus::Ok : BridgeStatus::AuthorityDisabled));
                if (revoked) bridge.revoke_all();
                REQUIRE(bridge.current_view().authority.available);
                if (rollback) clock.ms = 900U;
                else clock.advance(2000U);
                if (observe_first) bridge.revoke_all(); // cannot overwrite a fault with disabled
                const auto replay = BrokerSnapshotBridgeTestAccess::apply(bridge, kTokenA, 1U, snap);
                REQUIRE(replay.status == (rollback ? BridgeStatus::ContractError : BridgeStatus::SnapshotExpired));
                REQUIRE(replay.contract_status == (rollback ? ContractStatus::ClockAnomaly : ContractStatus::SnapshotExpired));
                require_unavailable(bridge);
                REQUIRE(BrokerSnapshotBridgeTestAccess::apply(bridge, kTokenA, 1U, snap).status == replay.status);
            }
        }
    }
}

}  // namespace

int main() {
    test_valid_mock_local_and_bad_settings_fail_closed();
    test_non_mock_and_enable_disable_transitions();
    test_token_identity_boundary_and_restart();
    test_generation_conflict_expiry_no_cache_renewal_and_overflow();
    test_revocation_and_concurrent_readers();
    test_stale_reload_and_snapshot_from_previous_instance();
    test_atomic_view_at_expiry_boundary_and_bad_ttl();
    test_token_history_capacity_latches_off();
    test_cloud_permission_and_invalid_settings_fail_closed();
    test_replay_preserves_disabled_failure_revoke_and_clock_status();
    test_disabled_or_revoked_publication_observes_expiry_and_rollback();
    std::cout << "test_broker_snapshot: ALL CHECKS PASSED (Release-safe REQUIRE)\n";
    return 0;
}
