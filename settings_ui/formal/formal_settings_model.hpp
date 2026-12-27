#pragma once

#include "app_settings_store.hpp"
#include "formal_settings_theme.hpp"
#include "settings_control_client.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

namespace hagemi::settings_ui::formal {

inline constexpr const char* kSettingsFileName = "settings.cfg";

enum class SaveOutcomeState {
    None = 0,
    DiskSaveFailed = 1,
    SavedDiskNotApplied = 2,
    AppliedConfirmed = 3,
};

inline const char* save_outcome_name(SaveOutcomeState s) noexcept {
    switch (s) {
        case SaveOutcomeState::None: return "none";
        case SaveOutcomeState::DiskSaveFailed: return "disk_save_failed";
        case SaveOutcomeState::SavedDiskNotApplied: return "saved_disk_not_applied";
        case SaveOutcomeState::AppliedConfirmed: return "applied_confirmed";
    }
    return "none";
}

inline const char* save_outcome_label_zh(SaveOutcomeState s) noexcept {
    switch (s) {
        case SaveOutcomeState::None: return "尚未保存";
        case SaveOutcomeState::DiskSaveFailed: return "磁盘保存失败";
        case SaveOutcomeState::SavedDiskNotApplied: return "磁盘保存成功，但后台未应用";
        case SaveOutcomeState::AppliedConfirmed: return "已保存并经后台确认应用";
    }
    return "尚未保存";
}

struct SaveOutcome {
    SaveOutcomeState state = SaveOutcomeState::None;
    hagemi::app_settings::SettingsStatus disk_status =
        hagemi::app_settings::SettingsStatus::Ok;
    ControlStatusCode control_status = ControlStatusCode::Unavailable;
    std::uint64_t active_generation = 0U;
    bool fallback = false;
    // Fixed static message only; NEVER echoes user input or exception strings.
    std::string message_zh;
};

struct DisabledPermissionPlaceholder {
    const char* id;
    const char* label_zh;
    const char* reason_zh;
    bool enabled = false;  // Always false in this offline slice.
};

inline constexpr std::size_t kDisabledPlaceholderCount = 4U;

inline const DisabledPermissionPlaceholder (&get_disabled_placeholders())[kDisabledPlaceholderCount] {
    static constexpr DisabledPermissionPlaceholder kPlaceholders[kDisabledPlaceholderCount] = {
        {"voice_mic_asr", "设备 / 麦克风 / 语音输入 (ASR)", "未接入受控后端，当前阶段禁用占位", false},
        {"agent_control", "Agent 操作与工具权限", "未接入审批与执行链路，当前阶段禁用占位", false},
        {"live_companion", "Live 实时陪伴与屏幕共享", "未接入会话通道，当前阶段禁用占位", false},
        {"doc_capture", "文档上下文采集", "未接入采集授权边界，当前阶段禁用占位", false},
    };
    return kPlaceholders;
}

class FormalSettingsModel {
public:
    // If isolated_root_dir is empty or does not exist as a directory,
    // the model refuses all writes and creates no files.
    // Default client is UnavailableSettingsControlClient (never fakes configured/applied).
    explicit FormalSettingsModel(
        std::filesystem::path isolated_root_dir = {},
        std::shared_ptr<ISettingsControlClient> client = nullptr)
        : root_dir_(std::move(isolated_root_dir)),
          client_(client ? std::move(client)
                         : std::make_shared<UnavailableSettingsControlClient>()) {
        if (has_valid_root_dir()) {
            store_ = std::make_unique<hagemi::app_settings::AppSettingsStore>(
                root_dir_, root_dir_ / kSettingsFileName);
        }
    }

    bool has_valid_root_dir() const noexcept {
        if (root_dir_.empty()) {
            return false;
        }
        std::error_code ec;
        return std::filesystem::exists(root_dir_, ec) && !ec &&
               std::filesystem::is_directory(root_dir_, ec) && !ec;
    }

    std::filesystem::path settings_file_path() const {
        if (!has_valid_root_dir()) {
            return {};
        }
        return root_dir_ / kSettingsFileName;
    }

    // For offline unit tests only: simulates atomic replace failure in AppSettingsStore.
    void set_simulate_replace_failure_for_test(bool fail) noexcept {
        if (store_) {
            store_->set_simulate_replace_failure_for_test(fail);
        }
    }

    // Explicit reconnect / instance reset flow controlled by host IPC layer.
    // Arbitrary reload() responses cannot silently switch the bound worker instance.
    void reset_worker_connection(std::string expected_instance = {}) {
        last_worker_instance_ = std::move(expected_instance);
        last_active_generation_ = 0U;
        clear_applied_state();
        last_outcome_ = {};
    }

    ThemeMode theme() const noexcept { return theme_; }
    void set_theme(ThemeMode mode) noexcept { theme_ = mode; }
    ThemePalette current_palette() const { return get_theme_palette(theme_); }

    // Editable UI draft (unintegrated permissions locked OFF in draft setters).
    const hagemi::app_settings::AppSettings& draft() const noexcept { return draft_; }
    // Exact raw settings last read from disk (NOT silently forced OFF).
    const hagemi::app_settings::AppSettings& persisted() const noexcept { return persisted_; }
    // Effective settings confirmed by the latest valid reload; safe_defaults() when unknown.
    const hagemi::app_settings::AppSettings& applied() const noexcept { return applied_; }
    bool applied_known() const noexcept { return applied_known_; }
    bool has_unintegrated_disk_flags() const noexcept { return has_unintegrated_disk_flags_; }
    bool is_dirty() const noexcept { return dirty_; }

    std::uint64_t last_active_generation() const noexcept { return last_active_generation_; }
    const std::string& last_worker_instance() const noexcept { return last_worker_instance_; }
    const SaveOutcome& last_outcome() const noexcept { return last_outcome_; }

    // Editable controls in this offline slice (all unintegrated permissions stay locked OFF).
    void set_draft_ai_features_enabled(bool enabled) noexcept {
        draft_.ai_features_enabled = enabled;
        recompute_dirty();
    }

    void set_draft_provider(hagemi::app_settings::ProviderChoice provider) noexcept {
        draft_.provider = provider;
        recompute_dirty();
    }

    void set_draft_model_id(std::string model_id) {
        draft_.model_id = std::move(model_id);
        recompute_dirty();
    }

    void set_draft_max_context_chars(std::size_t max_chars) noexcept {
        draft_.max_context_chars = max_chars;
        recompute_dirty();
    }

    // Unintegrated permissions are deliberately locked OFF in this slice.
    // Returns false and keeps draft unintegrated fields OFF.
    bool set_unintegrated_permission_blocked(const char* /*id*/, bool /*requested*/) noexcept {
        enforce_unintegrated_off(draft_);
        recompute_dirty();
        return false;
    }

    // Loads existing settings.cfg from isolated root.
    // Preserves raw disk values truthfully in persisted_ (does NOT pretend forced-off is disk raw).
    // Preserves unsaved edits in draft_ when dirty_ is already true.
    hagemi::app_settings::SettingsResult load_from_disk() {
        clear_applied_state();
        last_outcome_ = {};
        if (!store_) {
            persisted_ = hagemi::app_settings::AppSettings::safe_defaults();
            has_unintegrated_disk_flags_ = false;
            if (!dirty_) {
                draft_ = persisted_;
            }
            recompute_dirty();
            return hagemi::app_settings::SettingsResult::failure(
                hagemi::app_settings::SettingsStatus::PathRejected);
        }

        const auto res = store_->load();
        if (res.ok()) {
            // Keep exact disk values truthfully.
            persisted_ = res.settings;
            has_unintegrated_disk_flags_ = any_unintegrated_enabled(persisted_);
        } else {
            persisted_ = hagemi::app_settings::AppSettings::safe_defaults();
            has_unintegrated_disk_flags_ = false;
        }
        if (!dirty_) {
            draft_ = persisted_;
            enforce_unintegrated_off(draft_);
        }
        recompute_dirty();
        return res;
    }

    // Queries credential status for the given provider from the injected read-only client.
    // Exceptions or invalid enum values safely collapse to Unavailable.
    CredentialStatus query_credential_status(
        hagemi::app_settings::ProviderChoice provider) const {
        if (!client_ || !hagemi::app_settings::is_valid_provider(provider)) {
            return CredentialStatus::Unavailable;
        }
        try {
            return sanitize_credential_status(client_->credential_status(provider));
        } catch (...) {
            return CredentialStatus::Unavailable;
        }
    }

    CredentialStatus current_credential_status() const {
        return query_credential_status(draft_.provider);
    }

    // An explicit failed status query on a valid provider invalidates any
    // previous runtime confirmation, without changing the persisted settings
    // or resetting the trusted instance/generation watermark.
    void note_worker_unavailable() {
        if (!applied_known_) return;
        clear_applied_state();
        if (last_outcome_.state == SaveOutcomeState::AppliedConfirmed) {
            last_outcome_.state = SaveOutcomeState::SavedDiskNotApplied;
            last_outcome_.control_status = ControlStatusCode::Unavailable;
            last_outcome_.active_generation = 0U;
            last_outcome_.message_zh = "已保存到磁盘，但后台目前不可用，生效状态未知。";
        }
    }

    // Full save flow:
    // 1. Validate draft (preserves unsaved edits on failure; never echoes raw input)
    // 2. Atomic write to settings.cfg via AppSettingsStore
    // 3. Read-back verification from disk (truthful error if readback fails)
    // 4. Call client_->reload() and verify:
    //    - No thrown exception, valid enum status codes
    //    - Trusted worker_instance (never silently switched)
    //    - Strictly increasing active_generation (> last_active_generation_)
    //    - Update watermark on trusted newer response even if fallback/mismatch
    //    - Fail closed: clear applied_ on any failure/fallback/stale/mismatch
    SaveOutcome save_and_apply() {
        SaveOutcome out;
        out.control_status = ControlStatusCode::Unavailable;

        if (!store_) {
            out.state = SaveOutcomeState::DiskSaveFailed;
            out.disk_status = hagemi::app_settings::SettingsStatus::PathRejected;
            out.message_zh = "未指定有效隔离根目录，已拒绝写入任何文件。";
            last_outcome_ = out;
            return out;
        }

        // Keep unintegrated permissions locked OFF when saving from the formal UI slice.
        hagemi::app_settings::AppSettings to_save = draft_;
        enforce_unintegrated_off(to_save);

        const auto val_status = hagemi::app_settings::validate_settings(to_save);
        if (val_status != hagemi::app_settings::SettingsStatus::Ok) {
            out.state = SaveOutcomeState::DiskSaveFailed;
            out.disk_status = val_status;
            out.message_zh = static_validation_error_zh(val_status);
            // Unsaved user edits in draft_ are intentionally preserved.
            last_outcome_ = out;
            return out;
        }

        const auto write_res = store_->save(to_save);
        if (!write_res.ok()) {
            out.state = SaveOutcomeState::DiskSaveFailed;
            out.disk_status = write_res.status;
            out.message_zh = static_disk_error_zh(write_res.status);
            // Unsaved user edits in draft_ are intentionally preserved.
            last_outcome_ = out;
            return out;
        }

        const auto readback_res = store_->load();
        if (!readback_res.ok() || readback_res.settings != to_save) {
            clear_applied_state();
            out.state = SaveOutcomeState::DiskSaveFailed;
            out.disk_status = readback_res.ok()
                ? hagemi::app_settings::SettingsStatus::InternalError
                : readback_res.status;
            out.message_zh = "磁盘保存后读回校验失败，无法确认当前落盘内容或旧配置状态。";
            last_outcome_ = out;
            return out;
        }

        // Disk persistence is now verified.
        persisted_ = readback_res.settings;
        has_unintegrated_disk_flags_ = any_unintegrated_enabled(persisted_);
        draft_ = readback_res.settings;
        dirty_ = false;
        out.disk_status = hagemi::app_settings::SettingsStatus::Ok;

        if (!client_) {
            clear_applied_state();
            out.state = SaveOutcomeState::SavedDiskNotApplied;
            out.control_status = ControlStatusCode::Unavailable;
            out.message_zh = "已保存到磁盘，但后台控制端不可用，生效状态未知。";
            last_outcome_ = out;
            return out;
        }

        ReloadResponse resp;
        try {
            resp = client_->reload();
        } catch (...) {
            clear_applied_state();
            out.state = SaveOutcomeState::SavedDiskNotApplied;
            out.control_status = ControlStatusCode::ApplyFailed;
            out.message_zh = "已保存到磁盘，但后台控制端调用异常，生效状态未知。";
            last_outcome_ = out;
            return out;
        }

        // Validate response status enum first.
        if (!is_valid_control_status_code(resp.status_code)) {
            clear_applied_state();
            out.state = SaveOutcomeState::SavedDiskNotApplied;
            out.control_status = ControlStatusCode::InvalidResponse;
            out.message_zh = "已保存到磁盘，但后台返回非法状态码，已拒绝。";
            last_outcome_ = out;
            return out;
        }

        // Validate effective_settings enums/values before trusting response.
        if (hagemi::app_settings::validate_settings(resp.effective_settings) !=
            hagemi::app_settings::SettingsStatus::Ok) {
            clear_applied_state();
            out.state = SaveOutcomeState::SavedDiskNotApplied;
            out.control_status = ControlStatusCode::InvalidResponse;
            out.message_zh = "已保存到磁盘，但后台返回非法生效配置字段，已拒绝。";
            last_outcome_ = out;
            return out;
        }

        // Success cannot also describe a fallback; reject before binding an instance or generation.
        if (resp.ok && (resp.status_code != ControlStatusCode::Ok || resp.fallback)) {
            clear_applied_state();
            out.state = SaveOutcomeState::SavedDiskNotApplied;
            out.control_status = ControlStatusCode::InvalidResponse;
            out.message_zh = "已保存到磁盘，但后台响应状态字段冲突，已拒绝。";
            last_outcome_ = out;
            return out;
        }

        // Only an authenticated fresh, explicitly marked fallback may advance
        // the watermark on a failed response; ordinary transport failure has no
        // authoritative generation.
        const bool trusted_fallback = !resp.ok && resp.fallback &&
            resp.status_code == ControlStatusCode::FallbackActive &&
            resp.effective_settings == hagemi::app_settings::AppSettings::safe_defaults();
        if (!resp.ok && !trusted_fallback) {
            clear_applied_state();
            out.state = SaveOutcomeState::SavedDiskNotApplied;
            out.control_status = (resp.status_code == ControlStatusCode::Ok)
                ? ControlStatusCode::InvalidResponse
                : resp.status_code;
            out.message_zh = static_control_error_zh(out.control_status);
            last_outcome_ = out;
            return out;
        }

        // Require non-empty worker_instance and positive generation.
        if (resp.worker_instance.empty() || resp.active_generation == 0U) {
            clear_applied_state();
            out.state = SaveOutcomeState::SavedDiskNotApplied;
            out.control_status = ControlStatusCode::InvalidResponse;
            out.message_zh = "已保存到磁盘，但后台响应缺少实例标识或代次，已拒绝。";
            last_outcome_ = out;
            return out;
        }

        // Instance switching is ONLY allowed via explicit reset_worker_connection().
        if (!last_worker_instance_.empty() &&
            resp.worker_instance != last_worker_instance_) {
            clear_applied_state();
            out.state = SaveOutcomeState::SavedDiskNotApplied;
            out.control_status = ControlStatusCode::StaleInstance;
            out.message_zh = "已保存到磁盘，但收到非当前绑定实例响应，已拒绝应用确认。";
            last_outcome_ = out;
            return out;
        }

        // Strictly newer generation required within the trusted instance.
        if (resp.active_generation <= last_active_generation_) {
            clear_applied_state();
            out.state = SaveOutcomeState::SavedDiskNotApplied;
            out.control_status = ControlStatusCode::StaleGeneration;
            out.message_zh = "已保存到磁盘，但收到旧代次或重复代次响应，已拒绝应用确认。";
            last_outcome_ = out;
            return out;
        }

        // Validated trusted instance + strictly newer generation:
        // Advance watermark even if fallback or content mismatch, so older responses stay rejected.
        if (last_worker_instance_.empty()) {
            last_worker_instance_ = resp.worker_instance;
        }
        last_active_generation_ = resp.active_generation;
        out.active_generation = resp.active_generation;
        out.fallback = resp.fallback;

        if (resp.fallback) {
            clear_applied_state();
            out.state = SaveOutcomeState::SavedDiskNotApplied;
            out.control_status = ControlStatusCode::FallbackActive;
            out.message_zh = "已保存到磁盘，但后台处于 fallback 状态，生效配置未确认。";
            last_outcome_ = out;
            return out;
        }

        // Confirm applied ONLY when the same reload reply exactly matches read-back settings.
        if (resp.effective_settings != persisted_) {
            clear_applied_state();
            out.state = SaveOutcomeState::SavedDiskNotApplied;
            out.control_status = ControlStatusCode::ApplyFailed;
            out.message_zh = "已保存到磁盘，但后台生效内容与读回不一致，未确认应用。";
            last_outcome_ = out;
            return out;
        }

        applied_ = resp.effective_settings;
        applied_known_ = true;

        out.state = SaveOutcomeState::AppliedConfirmed;
        out.control_status = ControlStatusCode::Ok;
        out.message_zh = "已保存到磁盘并经隔离设置控制端确认读回（未启用真实服务）。";
        last_outcome_ = out;
        return out;
    }

private:
    void clear_applied_state() noexcept {
        applied_ = hagemi::app_settings::AppSettings::safe_defaults();
        applied_known_ = false;
    }

    static bool any_unintegrated_enabled(const hagemi::app_settings::AppSettings& s) noexcept {
        return s.cloud_calls_enabled || s.include_context || s.voice_input_enabled ||
               s.live_companion_enabled || s.screen_capture_enabled || s.doc_capture_enabled;
    }

    static void enforce_unintegrated_off(hagemi::app_settings::AppSettings& s) noexcept {
        s.cloud_calls_enabled = false;
        s.include_context = false;
        s.voice_input_enabled = false;
        s.live_companion_enabled = false;
        s.screen_capture_enabled = false;
        s.doc_capture_enabled = false;
    }

    void recompute_dirty() noexcept {
        dirty_ = (draft_ != persisted_);
    }

    static const char* static_validation_error_zh(
        hagemi::app_settings::SettingsStatus s) noexcept {
        switch (s) {
            case hagemi::app_settings::SettingsStatus::UnsupportedVersion:
                return "校验失败：不支持的配置版本，未写入磁盘。";
            case hagemi::app_settings::SettingsStatus::InvalidValue:
                return "校验失败：模型标识或上下文长度不合法（max_context_chars <= 128）。";
            default:
                return "校验失败：设置项不合法，未写入磁盘。";
        }
    }

    static const char* static_disk_error_zh(
        hagemi::app_settings::SettingsStatus s) noexcept {
        switch (s) {
            case hagemi::app_settings::SettingsStatus::PathRejected:
                return "磁盘保存失败：目标路径不在隔离根目录内。";
            case hagemi::app_settings::SettingsStatus::AtomicReplaceFailed:
                return "磁盘保存失败：原子替换失败，无法确认新配置是否生效。";
            case hagemi::app_settings::SettingsStatus::IoError:
                return "磁盘保存失败：文件读写错误。";
            default:
                return "磁盘保存失败：写入异常。";
        }
    }

    static const char* static_control_error_zh(ControlStatusCode c) noexcept {
        switch (c) {
            case ControlStatusCode::Unavailable:
                return "已保存到磁盘，但后台不可用，生效状态未知。";
            case ControlStatusCode::StaleGeneration:
                return "已保存到磁盘，但收到旧代次或重复代次响应，已拒绝。";
            case ControlStatusCode::StaleInstance:
                return "已保存到磁盘，但收到旧实例响应，已拒绝。";
            case ControlStatusCode::FallbackActive:
                return "已保存到磁盘，但后台处于 fallback 状态，生效状态未知。";
            case ControlStatusCode::InvalidResponse:
                return "已保存到磁盘，但后台响应无效，生效状态未知。";
            default:
                return "已保存到磁盘，但后台未确认应用。";
        }
    }

    std::filesystem::path root_dir_;
    std::shared_ptr<ISettingsControlClient> client_;
    std::unique_ptr<hagemi::app_settings::AppSettingsStore> store_;

    ThemeMode theme_ = ThemeMode::Light;
    hagemi::app_settings::AppSettings persisted_ =
        hagemi::app_settings::AppSettings::safe_defaults();
    hagemi::app_settings::AppSettings draft_ =
        hagemi::app_settings::AppSettings::safe_defaults();
    hagemi::app_settings::AppSettings applied_ =
        hagemi::app_settings::AppSettings::safe_defaults();
    bool applied_known_ = false;
    bool has_unintegrated_disk_flags_ = false;
    bool dirty_ = false;

    std::string last_worker_instance_;
    std::uint64_t last_active_generation_ = 0U;
    SaveOutcome last_outcome_;
};

}  // namespace hagemi::settings_ui::formal
