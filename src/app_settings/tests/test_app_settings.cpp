#include "app_settings_store.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

using namespace hagemi::app_settings;

#define REQUIRE(cond)                                                                 \
    do {                                                                              \
        if (!(cond)) {                                                                \
            std::fprintf(stderr, "REQUIRE failed at %s:%d: %s\n", __FILE__, __LINE__, \
                         #cond);                                                      \
            std::exit(1);                                                             \
        }                                                                             \
    } while (0)

namespace {

struct TempDir {
    std::filesystem::path path;
    explicit TempDir(const std::string& tag) {
        static std::atomic<unsigned> counter{0};
        for (unsigned i = 0; i < 32; ++i) {
            path = std::filesystem::temp_directory_path() / ("hagemi_app_settings_" + tag +
                "_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
                "_" + std::to_string(counter.fetch_add(1)));
            std::error_code ec;
            if (std::filesystem::create_directory(path, ec)) return;
        }
        REQUIRE(false);
    }
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

void write_raw(const std::filesystem::path& p, const std::string& data) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    REQUIRE(out.is_open());
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    out.close();
}

void test_defaults_all_off() {
    const AppSettings d = AppSettings::safe_defaults();
    REQUIRE(d.schema_version == kSchemaVersion);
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
    REQUIRE(!d.effective_cloud_calls());
    REQUIRE(!d.effective_include_context());
    REQUIRE(!d.effective_voice_input());
    REQUIRE(!d.effective_live_companion());
    REQUIRE(!d.effective_screen_capture());
    REQUIRE(!d.effective_doc_capture());
}

void test_valid_round_trip_all_providers() {
    TempDir tmp("roundtrip");
    const auto cfg_path = tmp.path / "settings.cfg";
    AppSettingsStore store(tmp.path, cfg_path);

    for (const auto& pair : std::vector<std::pair<ProviderChoice, std::string>>{
             {ProviderChoice::MockLocal, ""},
             {ProviderChoice::OpenAiCompat, "gpt-4o-mini"},
             {ProviderChoice::GeminiApi, "models/gemini-2.5-flash"}}) {
        AppSettings s = AppSettings::safe_defaults();
        s.ai_features_enabled = true;
        s.cloud_calls_enabled = (pair.first != ProviderChoice::MockLocal);
        s.include_context = true;
        s.provider = pair.first;
        s.model_id = pair.second;
        s.max_context_chars = 128U;

        const auto saved = store.save(s);
        REQUIRE(saved.ok());
        const auto loaded = store.load();
        REQUIRE(loaded.ok());
        REQUIRE(loaded.settings == s);
    }
}

void test_invalid_inputs_fall_back_to_safe_defaults() {
    TempDir tmp("invalid");
    const auto cfg_path = tmp.path / "settings.cfg";
    AppSettingsStore store(tmp.path, cfg_path);

    // 1. Missing file
    {
        const auto r = store.load();
        REQUIRE(r.status == SettingsStatus::MissingFile);
        REQUIRE(r.settings == AppSettings::safe_defaults());
    }

    std::string valid_text;
    AppSettings s = AppSettings::safe_defaults();
    s.ai_features_enabled = true;
    s.provider = ProviderChoice::OpenAiCompat;
    s.model_id = "gpt-4o-mini";
    REQUIRE(encode_settings(s, valid_text));

    // 2. Unknown / forbidden secret field (must not echo raw input)
    {
        const std::string bad = valid_text + "api_key=sk-super-secret\n";
        const auto r = decode_settings(bad);
        REQUIRE(r.status == SettingsStatus::UnknownField);
        REQUIRE(r.settings == AppSettings::safe_defaults());
        REQUIRE(r.error_category.find("sk-super-secret") == std::string::npos);
    }
    {
        const std::string bad = valid_text + "api_key_configured=true\n";
        const auto r = decode_settings(bad);
        REQUIRE(r.status == SettingsStatus::UnknownField);
        REQUIRE(r.settings == AppSettings::safe_defaults());
    }
    {
        const std::string bad = valid_text + "endpoint=https://evil.example.com\n";
        const auto r = decode_settings(bad);
        REQUIRE(r.status == SettingsStatus::UnknownField);
        REQUIRE(r.settings == AppSettings::safe_defaults());
    }

    // 3. Duplicate field
    {
        const std::string bad = valid_text + "provider=gemini_api\n";
        const auto r = decode_settings(bad);
        REQUIRE(r.status == SettingsStatus::DuplicateField);
        REQUIRE(r.settings == AppSettings::safe_defaults());
    }

    // 4. Truncated / missing trailing newline / missing field
    {
        const auto r = decode_settings(valid_text.substr(0U, valid_text.size() - 1U));
        REQUIRE(r.status == SettingsStatus::MalformedFormat);
        REQUIRE(r.settings == AppSettings::safe_defaults());
    }
    {
        const auto r = decode_settings("schema_version=1\nprovider=mock_local\n");
        REQUIRE(r.status == SettingsStatus::MalformedFormat);
        REQUIRE(r.settings == AppSettings::safe_defaults());
    }

    // 5. Unsupported version
    {
        std::string bad = valid_text;
        bad.replace(bad.find("schema_version=1"), 16U, "schema_version=2");
        const auto r = decode_settings(bad);
        REQUIRE(r.status == SettingsStatus::UnsupportedVersion);
        REQUIRE(r.settings == AppSettings::safe_defaults());
    }

    // 6. Oversized file
    {
        write_raw(cfg_path, std::string(kMaxFileBytes + 1U, 'a'));
        const auto r = store.load();
        REQUIRE(r.status == SettingsStatus::FileTooLarge);
        REQUIRE(r.settings == AppSettings::safe_defaults());
    }

    // 7. Invalid provider / model / max_context_chars
    {
        AppSettings bad_s = AppSettings::safe_defaults();
        bad_s.provider = ProviderChoice::GeminiApi;
        bad_s.model_id = "models/a/b";
        std::string out;
        SettingsStatus err = SettingsStatus::Ok;
        REQUIRE(!encode_settings(bad_s, out, &err));
        REQUIRE(err == SettingsStatus::InvalidValue);
    }
    {
        AppSettings bad_s = AppSettings::safe_defaults();
        bad_s.max_context_chars = kMaxContextChars + 1U;
        std::string out;
        SettingsStatus err = SettingsStatus::Ok;
        REQUIRE(!encode_settings(bad_s, out, &err));
        REQUIRE(err == SettingsStatus::InvalidValue);
    }
}

void test_path_escape_and_atomic_replace_failure() {
    TempDir tmp("atomic");
    const auto cfg_path = tmp.path / "settings.cfg";
    AppSettingsStore escape_store(tmp.path, tmp.path / ".." / "outside.cfg");
    REQUIRE(escape_store.save(AppSettings::safe_defaults()).status ==
            SettingsStatus::PathRejected);

    AppSettingsStore store(tmp.path, cfg_path);
    AppSettings v1 = AppSettings::safe_defaults();
    v1.ai_features_enabled = true;
    v1.provider = ProviderChoice::OpenAiCompat;
    v1.model_id = "gpt-4o-mini";
    v1.max_context_chars = 64U;
    REQUIRE(store.save(v1).ok());

    // Simulate replace failure: v2 MUST fail and v1 MUST remain intact.
    AppSettings v2 = v1;
    v2.provider = ProviderChoice::GeminiApi;
    v2.model_id = "gemini-2.5-flash";
    store.set_simulate_replace_failure_for_test(true);
    const auto fail_res = store.save(v2);
    REQUIRE(fail_res.status == SettingsStatus::AtomicReplaceFailed);
    store.set_simulate_replace_failure_for_test(false);

    const auto loaded = store.load();
    REQUIRE(loaded.ok());
    REQUIRE(loaded.settings == v1);
}

void test_links_and_invalid_cloud() {
    TempDir tmp("links");
    std::filesystem::create_directory(tmp.path/"root");
    const auto root=tmp.path/"root";
    const auto target=root/"settings.cfg";
    const auto sentinel=tmp.path/"sentinel.cfg";
    write_raw(sentinel,"SENTINEL");
    std::error_code ec;
    std::filesystem::create_hard_link(sentinel,target,ec);
    REQUIRE(!ec);
    AppSettingsStore store(root,target);
    REQUIRE(!store.load().ok());
    REQUIRE(!store.save(AppSettings::safe_defaults()).ok());
    std::filesystem::remove(target,ec);
    REQUIRE(!ec);
#ifndef _WIN32
    std::filesystem::create_symlink(sentinel,root/"settings.cfg.tmp.1");
    REQUIRE(store.save(AppSettings::safe_defaults()).ok());
    REQUIRE(!std::filesystem::is_symlink(target));
    REQUIRE(std::filesystem::is_symlink(root/"settings.cfg.tmp.1"));
    std::filesystem::remove(target);
    std::filesystem::create_symlink(sentinel,target);
    REQUIRE(!store.load().ok());
    REQUIRE(!store.save(AppSettings::safe_defaults()).ok());
#endif
    std::ifstream in(sentinel);
    std::string value;std::getline(in,value);
    REQUIRE(value=="SENTINEL");
    auto invalid=AppSettings::safe_defaults();
    invalid.ai_features_enabled=true;invalid.cloud_calls_enabled=true;
    REQUIRE(validate_settings(invalid)==SettingsStatus::InvalidValue);
    REQUIRE(!invalid.effective_cloud_calls());
    invalid.provider=ProviderChoice::OpenAiCompat;
    REQUIRE(validate_settings(invalid)==SettingsStatus::InvalidValue);
    REQUIRE(!invalid.effective_cloud_calls());
    invalid.model_id="fixture-openai";
    REQUIRE(validate_settings(invalid)==SettingsStatus::Ok);
    REQUIRE(invalid.effective_cloud_calls());
}

void test_root_trailing_separator_and_dot() {
    TempDir tmp("normalized_root");
    const auto target = tmp.path / "settings.cfg";
    std::filesystem::path checked;
    REQUIRE(!AppSettingsStore::validate_root(tmp.path.root_path(),checked));
    REQUIRE(!AppSettingsStore::validate_root(tmp.path/".."/tmp.path.filename(),checked));
    for (auto root : {tmp.path / "", tmp.path / "."}) {
        REQUIRE(AppSettingsStore::validate_root(root,checked)&&checked==tmp.path);
        AppSettingsStore store(root, root / "settings.cfg");
        REQUIRE(store.save(AppSettings::safe_defaults()).ok());
        REQUIRE(store.load().ok());
        REQUIRE(AppSettingsStore(tmp.path,target).load().ok());
    }
    AppSettingsStore traversal(tmp.path / ".." / tmp.path.filename(),target);
    REQUIRE(traversal.load().status == SettingsStatus::PathRejected);
    AppSettingsStore target_traversal(tmp.path,tmp.path / "child" / ".." / "settings.cfg");
    REQUIRE(target_traversal.load().status == SettingsStatus::PathRejected);
    REQUIRE(target_traversal.save(AppSettings::safe_defaults()).status == SettingsStatus::PathRejected);
#ifndef _WIN32
    const auto sub = tmp.path / "real";
    std::filesystem::create_directory(sub);
    const auto link=tmp.path / "link";
    std::filesystem::create_directory_symlink(sub,link);
    REQUIRE(!AppSettingsStore::validate_root(link/"",checked));
    AppSettingsStore through_link(link / "",link / "settings.cfg");
    REQUIRE(through_link.save(AppSettings::safe_defaults()).status==SettingsStatus::PathRejected);
    REQUIRE(!std::filesystem::exists(sub / "settings.cfg"));
#endif
}

void test_concurrent_save_load() {
    TempDir tmp("concurrent");
    const auto cfg_path = tmp.path / "settings.cfg";
    AppSettingsStore store(tmp.path, cfg_path);
    REQUIRE(store.save(AppSettings::safe_defaults()).ok());

    std::atomic<bool> failed{false};
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&, t]() {
            AppSettingsStore local(tmp.path, cfg_path);
            for (int i = 0; i < 20; ++i) {
                AppSettings s = AppSettings::safe_defaults();
                s.ai_features_enabled = (i % 2 == 0);
                s.provider = (t % 2 == 0) ? ProviderChoice::OpenAiCompat : ProviderChoice::GeminiApi;
                s.model_id = (t % 2 == 0) ? "gpt-4o-mini" : "gemini-2.5-flash";
                s.max_context_chars = static_cast<std::size_t>((i * 5) % 129);
                if (!local.save(s).ok()) {
                    failed.store(true);
                }
                const auto r = local.load();
                if (!r.ok() || r.settings.max_context_chars > kMaxContextChars) {
                    failed.store(true);
                }
            }
        });
    }
    for (auto& th : threads) {
        th.join();
    }
    REQUIRE(!failed.load());
}

}  // namespace

int main() {
    test_defaults_all_off();
    test_valid_round_trip_all_providers();
    test_invalid_inputs_fall_back_to_safe_defaults();
    test_path_escape_and_atomic_replace_failure();
    test_links_and_invalid_cloud();
    test_root_trailing_separator_and_dot();
    test_concurrent_save_load();
    std::printf("test_app_settings: ALL CHECKS PASSED (Release-safe REQUIRE)\n");
    return 0;
}
