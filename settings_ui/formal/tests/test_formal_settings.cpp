#include "formal_settings_model.hpp"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

// Release-safe assertion macro (never compiled out by -DNDEBUG).
#define REQUIRE(cond)                                                              \
    do {                                                                           \
        if (!(cond)) {                                                             \
            std::cerr << "REQUIRE FAILED at line " << __LINE__ << ": " #cond "\n"; \
            std::exit(1);                                                          \
        }                                                                          \
    } while (0)

namespace {

using hagemi::app_settings::AppSettings;
using hagemi::app_settings::ProviderChoice;
using hagemi::app_settings::SettingsStatus;
using hagemi::settings_ui::formal::ControlStatusCode;
using hagemi::settings_ui::formal::CredentialStatus;
using hagemi::settings_ui::formal::FormalSettingsModel;
using hagemi::settings_ui::formal::ISettingsControlClient;
using hagemi::settings_ui::formal::ReloadResponse;
using hagemi::settings_ui::formal::SaveOutcomeState;
using hagemi::settings_ui::formal::ThemeMode;
using hagemi::settings_ui::formal::credential_status_label_zh;
using hagemi::settings_ui::formal::credential_status_name;
using hagemi::settings_ui::formal::get_disabled_placeholders;
using hagemi::settings_ui::formal::kSettingsFileName;

class FakeControlClient final : public ISettingsControlClient {
public:
    ReloadResponse next_reload{};
    CredentialStatus next_cred = CredentialStatus::Unavailable;
    bool throw_on_reload = false;
    bool throw_on_cred = false;
    int reload_calls = 0;
    mutable int credential_calls = 0;

    ReloadResponse reload() override {
        ++reload_calls;
        if (throw_on_reload) {
            throw std::runtime_error("SENSITIVE_EXCEPTION_DETAIL");
        }
        return next_reload;
    }

    CredentialStatus credential_status(ProviderChoice /*provider*/) const override {
        ++credential_calls;
        if (throw_on_cred) {
            throw std::runtime_error("SENSITIVE_CRED_EXCEPTION");
        }
        return next_cred;
    }
};

// Creates a uniquely named temp directory exclusively (never deletes a shared fixed path).
struct UniqueTempDir {
    std::filesystem::path dir;
    explicit UniqueTempDir(const std::string& tag) {
        static std::atomic<std::uint64_t> seq{1U};
        const auto base = std::filesystem::temp_directory_path();
        const auto now = static_cast<std::uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count());
#ifdef _WIN32
        const auto pid = static_cast<std::uint64_t>(_getpid());
#else
        const auto pid = static_cast<std::uint64_t>(getpid());
#endif
        for (int attempt = 0; attempt < 64; ++attempt) {
            const auto id = seq.fetch_add(1U, std::memory_order_relaxed);
            std::filesystem::path candidate =
                base / ("hagemi_formal_ui_" + tag + "_" + std::to_string(pid) + "_" +
                        std::to_string(now) + "_" + std::to_string(id));
            std::error_code ec;
            if (std::filesystem::create_directory(candidate, ec) && !ec) {
                dir = std::move(candidate);
                return;
            }
        }
        REQUIRE(false && "Failed to exclusively create unique temp directory");
    }
    ~UniqueTempDir() {
        if (!dir.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(dir, ec);
        }
    }
};

void test_defaults_and_no_root_writes_nothing() {
    FormalSettingsModel no_root;
    REQUIRE(!no_root.has_valid_root_dir());
    REQUIRE(no_root.settings_file_path().empty());
    REQUIRE(!no_root.applied_known());

    const auto& d = no_root.draft();
    REQUIRE(!d.ai_features_enabled);
    REQUIRE(!d.cloud_calls_enabled);
    REQUIRE(!d.include_context);
    REQUIRE(!d.voice_input_enabled);
    REQUIRE(!d.live_companion_enabled);
    REQUIRE(!d.screen_capture_enabled);
    REQUIRE(!d.doc_capture_enabled);
    REQUIRE(d.provider == ProviderChoice::MockLocal);
    REQUIRE(d.model_id.empty());
    REQUIRE(d.max_context_chars == 0U);

    // Default injected client MUST report unavailable (never fakes configured).
    REQUIRE(no_root.current_credential_status() == CredentialStatus::Unavailable);

    // Refuses to save when root dir is unspecified.
    const auto out = no_root.save_and_apply();
    REQUIRE(out.state == SaveOutcomeState::DiskSaveFailed);
    REQUIRE(out.disk_status == SettingsStatus::PathRejected);

    // Non-existent child under a unique temp dir refuses to create or write files.
    UniqueTempDir parent("missing_child_parent");
    const std::filesystem::path missing_root = parent.dir / "does_not_exist";
    FormalSettingsModel bad_root(missing_root);
    REQUIRE(!bad_root.has_valid_root_dir());
    const auto out2 = bad_root.save_and_apply();
    REQUIRE(out2.state == SaveOutcomeState::DiskSaveFailed);
    std::error_code ec;
    REQUIRE(!std::filesystem::exists(missing_root, ec));
}

void test_save_readback_and_apply_confirmed() {
    UniqueTempDir tmp("apply_ok");
    auto fake = std::make_shared<FakeControlClient>();
    FormalSettingsModel model(tmp.dir, fake);

    model.set_draft_ai_features_enabled(true);
    model.set_draft_provider(ProviderChoice::GeminiApi);
    model.set_draft_model_id("models/gemini-test");
    model.set_draft_max_context_chars(64U);
    REQUIRE(model.is_dirty());

    AppSettings expected = model.draft();
    fake->next_reload.ok = true;
    fake->next_reload.active_generation = 10U;
    fake->next_reload.worker_instance = "worker-a";
    fake->next_reload.effective_settings = expected;
    fake->next_reload.fallback = false;
    fake->next_reload.status_code = ControlStatusCode::Ok;

    const auto out = model.save_and_apply();
    REQUIRE(out.state == SaveOutcomeState::AppliedConfirmed);
    REQUIRE(out.disk_status == SettingsStatus::Ok);
    REQUIRE(out.control_status == ControlStatusCode::Ok);
    REQUIRE(out.active_generation == 10U);
    REQUIRE(!model.is_dirty());
    REQUIRE(model.applied_known());
    REQUIRE(model.persisted() == expected);
    REQUIRE(model.applied() == expected);
    REQUIRE(fake->reload_calls == 1);

    // Fixed filename settings.cfg only (no automatic .bak expected).
    REQUIRE(std::filesystem::exists(tmp.dir / kSettingsFileName));
    REQUIRE(!std::filesystem::exists(tmp.dir / (std::string(kSettingsFileName) + ".bak")));
}

void test_strict_generation_conflicting_status_and_fallback_watermark() {
    UniqueTempDir tmp("gen_rules");
    auto fake = std::make_shared<FakeControlClient>();
    FormalSettingsModel model(tmp.dir, fake);

    // Baseline gen = 5, instance = "worker-x", AI = true.
    model.set_draft_ai_features_enabled(true);
    model.set_draft_max_context_chars(16U);
    fake->next_reload.ok = true;
    fake->next_reload.active_generation = 5U;
    fake->next_reload.worker_instance = "worker-x";
    fake->next_reload.effective_settings = model.draft();
    fake->next_reload.fallback = false;
    fake->next_reload.status_code = ControlStatusCode::Ok;
    REQUIRE(model.save_and_apply().state == SaveOutcomeState::AppliedConfirmed);
    REQUIRE(model.applied_known());
    REQUIRE(model.applied().ai_features_enabled);

    // Regression 1: equal generation (5 == 5) after config change MUST be rejected & clear applied_.
    model.set_draft_max_context_chars(24U);
    fake->next_reload.active_generation = 5U;
    fake->next_reload.effective_settings = model.draft();
    const auto out_eq_gen = model.save_and_apply();
    REQUIRE(out_eq_gen.state == SaveOutcomeState::SavedDiskNotApplied);
    REQUIRE(out_eq_gen.control_status == ControlStatusCode::StaleGeneration);
    REQUIRE(!model.applied_known());
    REQUIRE(!model.applied().ai_features_enabled);

    // Regression 2: ok = true with status_code = Unavailable MUST be rejected as InvalidResponse.
    model.set_draft_max_context_chars(28U);
    fake->next_reload.ok = true;
    fake->next_reload.status_code = ControlStatusCode::Unavailable;
    fake->next_reload.active_generation = 6U;
    fake->next_reload.effective_settings = model.draft();
    const auto out_conflict = model.save_and_apply();
    REQUIRE(out_conflict.state == SaveOutcomeState::SavedDiskNotApplied);
    REQUIRE(out_conflict.control_status == ControlStatusCode::InvalidResponse);
    REQUIRE(!model.applied_known());
    // Conflicting response must NOT advance watermark beyond 5.
    REQUIRE(model.last_active_generation() == 5U);

    // Regression 3: out-of-range invalid enum status_code rejected cleanly.
    fake->next_reload.status_code = static_cast<ControlStatusCode>(999);
    const auto out_bad_enum = model.save_and_apply();
    REQUIRE(out_bad_enum.state == SaveOutcomeState::SavedDiskNotApplied);
    REQUIRE(out_bad_enum.control_status == ControlStatusCode::InvalidResponse);
    REQUIRE(model.last_active_generation() == 5U);

    // Regression 4: contradictory success+fallback must not establish an authority watermark.
    model.set_draft_max_context_chars(32U);
    fake->next_reload.ok = true;
    fake->next_reload.status_code = ControlStatusCode::Ok;
    fake->next_reload.fallback = true;
    fake->next_reload.active_generation = 7U;
    fake->next_reload.effective_settings = model.draft();
    const auto out_fb = model.save_and_apply();
    REQUIRE(out_fb.state == SaveOutcomeState::SavedDiskNotApplied);
    REQUIRE(out_fb.control_status == ControlStatusCode::InvalidResponse);
    REQUIRE(!model.applied_known());
    REQUIRE(model.last_active_generation() == 5U);

    fake->next_reload.fallback = false;
    fake->next_reload.active_generation = 6U;
    const auto out_older_after_fb = model.save_and_apply();
    REQUIRE(out_older_after_fb.state == SaveOutcomeState::AppliedConfirmed);
    REQUIRE(out_older_after_fb.control_status == ControlStatusCode::Ok);

    fake->next_reload.active_generation = 7U;
    const auto out_equal_after_fb = model.save_and_apply();
    REQUIRE(out_equal_after_fb.state == SaveOutcomeState::AppliedConfirmed);
    REQUIRE(out_equal_after_fb.control_status == ControlStatusCode::Ok);

    // Actual control process reports failed reload + fallback safe defaults.
    fake->next_reload.ok = false;
    fake->next_reload.status_code = ControlStatusCode::FallbackActive;
    fake->next_reload.fallback = true;
    fake->next_reload.active_generation = 8U;
    fake->next_reload.effective_settings = AppSettings::safe_defaults();
    REQUIRE(model.save_and_apply().control_status == ControlStatusCode::FallbackActive);
    REQUIRE(model.last_active_generation() == 8U);
    REQUIRE(!model.applied_known());
    fake->next_reload.ok = true;
    fake->next_reload.status_code = ControlStatusCode::Ok;
    fake->next_reload.fallback = false;
    fake->next_reload.effective_settings = model.draft();
    REQUIRE(model.save_and_apply().control_status == ControlStatusCode::StaleGeneration);

    // Gen = 9 succeeds!
    fake->next_reload.active_generation = 9U;
    fake->next_reload.effective_settings = model.draft();
    REQUIRE(model.save_and_apply().state == SaveOutcomeState::AppliedConfirmed);
    REQUIRE(model.applied_known());
    REQUIRE(model.last_active_generation() == 9U);

    // Regression 5: disabling AI on disk while reload fails MUST clear previously confirmed AI=true.
    model.set_draft_ai_features_enabled(false);
    fake->next_reload.ok = false;
    fake->next_reload.status_code = ControlStatusCode::Unavailable;
    const auto out_off_fail = model.save_and_apply();
    REQUIRE(out_off_fail.state == SaveOutcomeState::SavedDiskNotApplied);
    REQUIRE(!model.persisted().ai_features_enabled);
    REQUIRE(!model.applied_known());
    REQUIRE(!model.applied().ai_features_enabled);
}

void test_instance_binding_explicit_reset_and_exceptions() {
    UniqueTempDir tmp("inst_exc");
    auto fake = std::make_shared<FakeControlClient>();
    FormalSettingsModel model(tmp.dir, fake);

    model.set_draft_ai_features_enabled(true);
    model.set_draft_max_context_chars(10U);
    fake->next_reload.ok = true;
    fake->next_reload.status_code = ControlStatusCode::Ok;
    fake->next_reload.worker_instance = "worker-1";
    fake->next_reload.active_generation = 3U;
    fake->next_reload.effective_settings = model.draft();
    REQUIRE(model.save_and_apply().state == SaveOutcomeState::AppliedConfirmed);

    // Different worker_instance rejected without explicit reset.
    model.set_draft_max_context_chars(12U);
    fake->next_reload.worker_instance = "worker-2";
    fake->next_reload.active_generation = 10U;
    fake->next_reload.effective_settings = model.draft();
    const auto out_diff_inst = model.save_and_apply();
    REQUIRE(out_diff_inst.state == SaveOutcomeState::SavedDiskNotApplied);
    REQUIRE(out_diff_inst.control_status == ControlStatusCode::StaleInstance);
    REQUIRE(model.last_worker_instance() == "worker-1");
    REQUIRE(model.last_active_generation() == 3U);
    REQUIRE(!model.applied_known());

    // Explicit host reset allows binding to the new worker instance cleanly.
    model.reset_worker_connection("worker-2");
    REQUIRE(model.last_worker_instance() == "worker-2");
    REQUIRE(model.last_active_generation() == 0U);
    fake->next_reload.worker_instance = "worker-2";
    fake->next_reload.active_generation = 1U;
    fake->next_reload.effective_settings = model.draft();
    REQUIRE(model.save_and_apply().state == SaveOutcomeState::AppliedConfirmed);

    // Throwing client must never crash or leak exception message.
    fake->throw_on_reload = true;
    fake->throw_on_cred = true;
    model.set_draft_max_context_chars(20U);
    const auto out_exc = model.save_and_apply();
    REQUIRE(out_exc.state == SaveOutcomeState::SavedDiskNotApplied);
    REQUIRE(out_exc.control_status == ControlStatusCode::ApplyFailed);
    REQUIRE(out_exc.message_zh.find("SENSITIVE_EXCEPTION_DETAIL") == std::string::npos);
    REQUIRE(!model.applied_known());
    REQUIRE(model.query_credential_status(ProviderChoice::GeminiApi) ==
            CredentialStatus::Unavailable);
}

void test_load_from_disk_preserves_raw_and_unsaved_draft() {
    UniqueTempDir tmp("raw_load");
    // Write a settings.cfg using the formal AppSettingsStore with an unintegrated flag = 1.
    {
        AppSettings raw_disk = AppSettings::safe_defaults();
        raw_disk.ai_features_enabled = true;
        raw_disk.cloud_calls_enabled = true;
        raw_disk.provider = ProviderChoice::OpenAiCompat;
        raw_disk.model_id = "fixture-openai";
        raw_disk.max_context_chars = 16U;
        hagemi::app_settings::AppSettingsStore raw_store(tmp.dir, tmp.dir / kSettingsFileName);
        REQUIRE(raw_store.save(raw_disk).ok());
    }

    FormalSettingsModel model(tmp.dir);
    REQUIRE(model.load_from_disk().ok());
    // persisted() MUST reflect raw disk truth (cloud_calls_enabled == true).
    REQUIRE(model.persisted().cloud_calls_enabled);
    REQUIRE(model.has_unintegrated_disk_flags());
    // Editable draft keeps unintegrated controls locked OFF.
    REQUIRE(!model.draft().cloud_calls_enabled);

    // User edits draft without saving, then load_from_disk() runs again:
    // unsaved draft edit MUST be preserved.
    model.set_draft_max_context_chars(99U);
    REQUIRE(model.is_dirty());
    REQUIRE(model.load_from_disk().ok());
    REQUIRE(model.draft().max_context_chars == 99U);
    REQUIRE(model.persisted().max_context_chars == 16U);
}

void test_disk_save_failure_preserves_draft_and_no_echo() {
    UniqueTempDir tmp("disk_fail");
    auto fake = std::make_shared<FakeControlClient>();
    FormalSettingsModel model(tmp.dir, fake);

    model.set_draft_ai_features_enabled(true);
    model.set_draft_provider(ProviderChoice::OpenAiCompat);
    model.set_draft_model_id("valid-model");
    model.set_draft_max_context_chars(32U);
    fake->next_reload.ok = true;
    fake->next_reload.status_code = ControlStatusCode::Ok;
    fake->next_reload.active_generation = 1U;
    fake->next_reload.worker_instance = "worker-b";
    fake->next_reload.effective_settings = model.draft();
    REQUIRE(model.save_and_apply().state == SaveOutcomeState::AppliedConfirmed);

    const std::string sentinel = "SENSITIVE_TOKEN_ECHO_CHECK";
    model.set_draft_model_id("bad model " + sentinel);
    const auto invalid_out = model.save_and_apply();
    REQUIRE(invalid_out.state == SaveOutcomeState::DiskSaveFailed);
    REQUIRE(invalid_out.disk_status == SettingsStatus::InvalidValue);
    REQUIRE(invalid_out.message_zh.find(sentinel) == std::string::npos);
    REQUIRE(model.is_dirty());
    REQUIRE(model.draft().model_id == "bad model " + sentinel);
    REQUIRE(fake->reload_calls == 1);

    model.set_draft_model_id("valid-model-2");
    model.set_draft_max_context_chars(129U);
    REQUIRE(model.save_and_apply().disk_status == SettingsStatus::InvalidValue);

    model.set_draft_max_context_chars(80U);
    model.set_simulate_replace_failure_for_test(true);
    const auto rep_out = model.save_and_apply();
    REQUIRE(rep_out.state == SaveOutcomeState::DiskSaveFailed);
    REQUIRE(rep_out.disk_status == SettingsStatus::AtomicReplaceFailed);
    REQUIRE(model.draft().max_context_chars == 80U);
    model.set_simulate_replace_failure_for_test(false);
}

void test_contradictory_fallback_never_binds_uninitialized_worker() {
    UniqueTempDir tmp("bad_initial_fallback");
    auto fake=std::make_shared<FakeControlClient>();
    FormalSettingsModel model(tmp.dir, fake);
    fake->next_reload.ok=true;
    fake->next_reload.fallback=true;
    fake->next_reload.worker_instance="untrusted";
    fake->next_reload.active_generation=100;
    fake->next_reload.status_code=ControlStatusCode::Ok;
    fake->next_reload.effective_settings=model.draft();
    const auto rejected=model.save_and_apply();
    REQUIRE(rejected.control_status==ControlStatusCode::InvalidResponse);
    REQUIRE(rejected.active_generation==0U);
    REQUIRE(model.last_worker_instance().empty());
    REQUIRE(model.last_active_generation()==0U);
    fake->next_reload.fallback=false;
    fake->next_reload.worker_instance="actual";
    fake->next_reload.active_generation=1;
    REQUIRE(model.save_and_apply().state==SaveOutcomeState::AppliedConfirmed);
    REQUIRE(model.last_worker_instance()=="actual");
}

void test_worker_unavailable_invalidates_prior_confirmation() {
    UniqueTempDir tmp("worker_unavailable");
    auto fake=std::make_shared<FakeControlClient>();
    FormalSettingsModel model(tmp.dir, fake);
    model.set_draft_ai_features_enabled(true);
    fake->next_reload.ok = true;
    fake->next_reload.worker_instance = "worker-1";
    fake->next_reload.active_generation = 1;
    fake->next_reload.status_code = ControlStatusCode::Ok;
    fake->next_reload.effective_settings = model.draft();
    const auto result=model.save_and_apply();
    REQUIRE(result.state == SaveOutcomeState::AppliedConfirmed);
    REQUIRE(model.applied_known());
    model.note_worker_unavailable();
    REQUIRE(!model.applied_known());
    REQUIRE(model.persisted().ai_features_enabled);
    REQUIRE(model.last_active_generation()==1U);
    REQUIRE(model.last_outcome().state==SaveOutcomeState::SavedDiskNotApplied);
    REQUIRE(model.last_outcome().control_status==ControlStatusCode::Unavailable);
    REQUIRE(model.last_outcome().active_generation==0U);
}

void test_credential_status_enums_and_placeholders_and_themes() {
    auto fake = std::make_shared<FakeControlClient>();
    FormalSettingsModel model({}, fake);

    const CredentialStatus statuses[] = {
        CredentialStatus::Configured,
        CredentialStatus::NotConfigured,
        CredentialStatus::NotRequired,
        CredentialStatus::StoreError,
        CredentialStatus::Unavailable,
    };
    for (CredentialStatus s : statuses) {
        fake->next_cred = s;
        REQUIRE(model.query_credential_status(ProviderChoice::GeminiApi) == s);
        REQUIRE(std::string(credential_status_name(s)).size() > 0U);
        REQUIRE(std::string(credential_status_label_zh(s)).size() > 0U);
    }
    const auto before_invalid = fake->credential_calls;
    REQUIRE(model.query_credential_status(static_cast<ProviderChoice>(-1)) == CredentialStatus::Unavailable);
    REQUIRE(fake->credential_calls == before_invalid);
    // Out-of-range enum collapses safely to Unavailable.
    fake->next_cred = static_cast<CredentialStatus>(42);
    REQUIRE(model.query_credential_status(ProviderChoice::GeminiApi) ==
            CredentialStatus::Unavailable);

    // Unintegrated permissions must stay locked OFF.
    REQUIRE(!model.set_unintegrated_permission_blocked("voice_mic_asr", true));
    REQUIRE(!model.draft().voice_input_enabled);
    REQUIRE(!model.draft().live_companion_enabled);
    REQUIRE(!model.draft().screen_capture_enabled);
    REQUIRE(!model.draft().doc_capture_enabled);
    REQUIRE(!model.draft().cloud_calls_enabled);
    REQUIRE(!model.draft().include_context);

    const auto& ph = get_disabled_placeholders();
    for (std::size_t i = 0; i < hagemi::settings_ui::formal::kDisabledPlaceholderCount; ++i) {
        REQUIRE(!ph[i].enabled);
    }

    model.set_theme(ThemeMode::Light);
    REQUIRE(model.current_palette().id == "hagemi_purple_light");
    model.set_theme(ThemeMode::Dark);
    REQUIRE(model.current_palette().id == "hagemi_purple_dark");
}

}  // namespace

int main() {
    test_defaults_and_no_root_writes_nothing();
    test_save_readback_and_apply_confirmed();
    test_strict_generation_conflicting_status_and_fallback_watermark();
    test_instance_binding_explicit_reset_and_exceptions();
    test_load_from_disk_preserves_raw_and_unsaved_draft();
    test_disk_save_failure_preserves_draft_and_no_echo();
    test_worker_unavailable_invalidates_prior_confirmation();
    test_contradictory_fallback_never_binds_uninitialized_worker();
    test_credential_status_enums_and_placeholders_and_themes();
    std::cout << "test_formal_settings: ALL CHECKS PASSED (Release-safe REQUIRE)\n";
    return 0;
}
