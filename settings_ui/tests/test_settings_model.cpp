#include "settings_model.hpp"
#include "settings_theme.hpp"

#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>

// Always executes condition and side effects even in Release (-DNDEBUG) builds.
#define REQUIRE(cond, msg)                                                      \
    do {                                                                        \
        if (!(cond)) {                                                          \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " -> "     \
                      << (msg) << "\n";                                         \
            return 1;                                                           \
        }                                                                       \
    } while (0)

int main() {
    using namespace hagemi::settings_ui;

    // 1. Default safety policy: ALL cloud capabilities and mic OFF.
    SettingsConfig defaults;
    REQUIRE(!defaults.enable_ai_suggest, "enable_ai_suggest must default false");
    REQUIRE(!defaults.enable_mic_asr, "enable_mic_asr must default false");
    REQUIRE(!defaults.enable_live_mode, "enable_live_mode must default false");
    REQUIRE(!defaults.api_key_configured, "api_key_configured must default false");
    REQUIRE(defaults.enable_agent_read, "enable_agent_read must default true");
    REQUIRE(!defaults.enable_agent_write, "enable_agent_write must default false");
    REQUIRE(defaults.agent_confirm_every_action, "agent_confirm_every_action must default true");
    REQUIRE(api_key_status_label_zh(defaults) == "未设置", "key status label must be 未设置");

    // 2. Dual Gemini purple placeholder themes.
    const auto light = get_theme_palette(ThemeMode::Light);
    const auto dark = get_theme_palette(ThemeMode::Dark);
    REQUIRE(light.bg_rgb != dark.bg_rgb, "light and dark themes must differ");
    REQUIRE(rgb_to_colorref(0x1F1830) == 0x0030181F, "RGB->COLORREF conversion mismatch");

    // 3. Newline / key injection regression test (exact QA repro probe).
    SettingsConfig injected;
    injected.model_name = "model\nenable_ai_suggest=1\ncandidate_page_size=9";
    injected.enable_ai_suggest = false;
    injected.candidate_page_size = 5;
    const std::string serialized_injected = serialize_mock_config(injected);
    SettingsConfig parsed_injected;
    const auto inj_rep = deserialize_mock_config(serialized_injected, parsed_injected);
    (void)inj_rep;
    REQUIRE(!parsed_injected.enable_ai_suggest, "injection must NOT flip enable_ai_suggest true");
    REQUIRE(parsed_injected.candidate_page_size == 5, "injection must NOT change candidate_page_size");
    REQUIRE(parsed_injected.model_name == "mock-suggest-v1", "invalid model_name must reset");

    // Also test direct deserialization of invalid whitespace model_name.
    SettingsConfig raw_inj;
    const auto raw_rep = deserialize_mock_config(
        "model_name=bad model\nenable_ai_suggest=1\ncandidate_page_size=9\n", raw_inj);
    REQUIRE(raw_rep.modified_by_clamp, "invalid model_name should trigger validation warnings");
    REQUIRE(raw_inj.model_name == "mock-suggest-v1", "invalid model_name must reset");
    REQUIRE(!raw_inj.enable_ai_suggest, "invalid model_name must disable AI");

    // Model name with '=' or spaces must fail closed and disable AI/Live.
    SettingsConfig eq_name;
    eq_name.model_name = "gpt=4";
    eq_name.enable_ai_suggest = true;
    eq_name.enable_live_mode = true;
    const auto eq_rep = validate_and_normalize(eq_name);
    REQUIRE(eq_rep.modified_by_clamp, "model_name with '=' must be rejected");
    REQUIRE(eq_name.model_name == "mock-suggest-v1", "model_name with '=' must reset");
    REQUIRE(!eq_name.enable_ai_suggest, "invalid model_name must disable AI");
    REQUIRE(!eq_name.enable_live_mode, "invalid model_name must disable Live");

    // 4. Duplicate permission keys fail closed.
    SettingsConfig dup;
    const auto dup_rep = deserialize_mock_config(
        "enable_ai_suggest=1\nenable_ai_suggest=0\n"
        "enable_mic_asr=1\nenable_mic_asr=1\n"
        "agent_confirm_every_action=0\nagent_confirm_every_action=0\n",
        dup);
    REQUIRE(dup_rep.modified_by_clamp, "duplicate keys must be flagged");
    REQUIRE(!dup.enable_ai_suggest, "duplicate enable_ai_suggest must fail closed");
    REQUIRE(!dup.enable_mic_asr, "duplicate enable_mic_asr must fail closed");
    REQUIRE(dup.agent_confirm_every_action, "agent_confirm_every_action must stay true");

    // 5. Invalid boolean values fail closed.
    SettingsConfig bad_bool;
    const auto bb_rep = deserialize_mock_config(
        "enable_ai_suggest=yes\nenable_mic_asr=2\nenable_agent_write=maybe\n"
        "agent_confirm_every_action=nope\n",
        bad_bool);
    REQUIRE(bb_rep.modified_by_clamp, "invalid booleans must be flagged");
    REQUIRE(!bad_bool.enable_ai_suggest, "invalid bool must fail closed for AI");
    REQUIRE(!bad_bool.enable_mic_asr, "invalid bool must fail closed for mic");
    REQUIRE(!bad_bool.enable_agent_write, "invalid bool must fail closed for agent write");
    REQUIRE(bad_bool.agent_confirm_every_action, "invalid bool must keep confirmation true");

    // 6. Unknown provider fails closed (disables AI/Live).
    SettingsConfig bad_prov;
    const auto bp_rep = deserialize_mock_config(
        "model_provider=untrusted_provider\nenable_ai_suggest=1\nenable_live_mode=1\n",
        bad_prov);
    REQUIRE(bp_rep.modified_by_clamp, "unknown provider must be flagged");
    REQUIRE(bad_prov.model_provider == "mock_local", "unknown provider must reset to mock_local");
    REQUIRE(!bad_prov.enable_ai_suggest, "unknown provider must disable AI");
    REQUIRE(!bad_prov.enable_live_mode, "unknown provider must disable Live");

    // 7. Non-mock cloud provider without configured API key fails closed.
    SettingsConfig cloud_no_key;
    cloud_no_key.enable_ai_suggest = true;
    cloud_no_key.model_provider = "gemini_api";
    cloud_no_key.api_key_configured = false;
    cloud_no_key.enable_live_mode = true;
    (void)validate_and_normalize(cloud_no_key);
    REQUIRE(!cloud_no_key.enable_ai_suggest, "cloud provider without key must disable AI");
    REQUIRE(!cloud_no_key.enable_live_mode, "cloud provider without key must disable Live");

    // 8. Normal persistence round-trip (Release-safe, no side effects hidden inside assert).
    SettingsConfig saved;
    saved.candidate_page_size = 7;
    saved.default_english_mode = true;
    saved.fuzzy_pinyin = true;
    saved.theme_mode = ThemeMode::Dark;
    saved.api_key_configured = true;
    saved.model_provider = "gemini_api";
    saved.model_name = "gemini-2.5-flash";
    saved.enable_ai_suggest = true;
    saved.enable_mic_asr = true;
    REQUIRE(api_key_status_label_zh(saved) == "已设置", "key status label must be 已设置");

    const std::string path = "test_settings_mock.cfg";
    const bool did_save = save_mock_config_to_file(path, saved);
    REQUIRE(did_save, "save_mock_config_to_file must succeed");

    SettingsConfig reloaded;
    (void)load_mock_config_from_file(path, reloaded);
    REQUIRE(reloaded.candidate_page_size == 7, "roundtrip candidate_page_size");
    REQUIRE(reloaded.default_english_mode, "roundtrip default_english_mode");
    REQUIRE(reloaded.fuzzy_pinyin, "roundtrip fuzzy_pinyin");
    REQUIRE(reloaded.theme_mode == ThemeMode::Dark, "roundtrip theme_mode");
    REQUIRE(reloaded.api_key_configured, "roundtrip api_key_configured");
    REQUIRE(reloaded.model_provider == "gemini_api", "roundtrip model_provider");
    REQUIRE(reloaded.model_name == "gemini-2.5-flash", "roundtrip model_name");
    REQUIRE(reloaded.enable_ai_suggest, "roundtrip enable_ai_suggest");
    REQUIRE(reloaded.enable_mic_asr, "roundtrip enable_mic_asr");
    std::remove(path.c_str());

    // 9. Plaintext secret keys ignored on deserialize.
    SettingsConfig stripped;
    (void)deserialize_mock_config("api_key=sk-should-be-ignored\napi_key_configured=0\n", stripped);
    REQUIRE(!stripped.api_key_configured, "plaintext api_key must be ignored");

    // 10. Non-existent directory write fails cleanly without crashing.
    const bool bad_save = save_mock_config_to_file("/nonexistent_dir_hagemi/settings_mock.cfg", saved);
    REQUIRE(!bad_save, "save to invalid directory must return false");

    // Duplicate or invalid context limit may never expand the granted scope.
    SettingsConfig limited;
    (void)deserialize_mock_config("max_context_chars=0\nmax_context_chars=256\n", limited);
    REQUIRE(limited.max_context_chars == 0, "duplicate context limit must fail closed");
    (void)deserialize_mock_config("max_context_chars=bogus\n", limited);
    REQUIRE(limited.max_context_chars == 0, "invalid context limit must fail closed");

    // An oversized mock config must not apply a valid-looking leading permission.
    {
        std::ofstream oversized(path);
        oversized << "enable_mic_asr=1\n" << std::string(4096, 'x');
        oversized.close();
        REQUIRE(!oversized.fail(), "oversize fixture must be written");
    }
    const auto oversized_rep = load_mock_config_from_file(path, limited);
    REQUIRE(oversized_rep.modified_by_clamp, "oversize config must be reported");
    REQUIRE(!limited.enable_mic_asr, "oversize config must not enable mic");
    std::remove(path.c_str());

    std::cout << "test_settings_model: ALL CHECKS PASSED (Release-safe REQUIRE)\n";
    return 0;
}