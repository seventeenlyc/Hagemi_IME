#include "rime_config_emitter.hpp"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace {

using namespace hagemi::ime_settings;

void fail_check(const char* expr, int line) {
    std::cerr << "CHECK FAILED at line " << line << ": " << expr << "\n";
    std::exit(1);
}

#define CHECK(expr) do { if (!(expr)) fail_check(#expr, __LINE__); } while (0)

std::filesystem::path make_unique_temp_dir(const std::string& prefix) {
    static std::atomic<std::uint64_t> counter{0U};
    const auto base = std::filesystem::temp_directory_path();
    const auto stamp = static_cast<std::uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    for (int attempt = 0; attempt < 128; ++attempt) {
        const auto dir = base / (prefix + std::to_string(stamp) + "_" +
                                 std::to_string(counter.fetch_add(1U)));
        std::error_code ec;
        if (std::filesystem::create_directory(dir, ec) && !ec) {
            return dir;
        }
    }
    std::cerr << "Failed to create unique temp directory\n";
    std::exit(2);
}

struct TempDirGuard {
    std::filesystem::path dir;
    ~TempDirGuard() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};

std::string read_all(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    CHECK(in.good());
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void test_defaults_and_codec_roundtrip() {
    const auto d = ImeSettings::defaults();
    CHECK(validate_ime_settings(d) == ImeSettingsStatus::Ok);
    CHECK(d.enable_smart_correction == true);
    CHECK(d.fuzzy_enabled == false);
    CHECK(d.page_size == 9U);
    CHECK(d.ai_preview_master_enabled == false);
    CHECK(get_ai_feature_placeholders().size() == 6U);
    for (const auto& ph : get_ai_feature_placeholders()) {
        CHECK(ph.implemented == false);
    }

    ImeSettings custom = d;
    custom.default_ascii_mode = true;
    custom.shift_l_action = ShiftAction::CommitText;
    custom.shift_r_action = ShiftAction::Noop;
    custom.enable_english_fallback = false;
    custom.fuzzy_enabled = true;
    custom.fuzzy_n_l = true;
    custom.fuzzy_phrase_only_strict = true;
    custom.theme = CandidateTheme::HagemiPurpleDark;
    custom.horizontal_candidates = false;
    custom.page_size = 7U;
    custom.font_face = "Microsoft YaHei";
    custom.font_point = 16U;
    custom.corner_radius = 12U;
    custom.paging_comma_period = false;
    custom.imported_dicts.push_back(ImportedDictRecord{
        "dict_tech_pack", "科技扩展词库", DictSourceFormat::SogouScel, 1234U, true});

    std::string encoded;
    ImeSettingsStatus err = ImeSettingsStatus::Ok;
    CHECK(encode_ime_settings(custom, encoded, &err));
    CHECK(err == ImeSettingsStatus::Ok);

    const auto decoded = decode_ime_settings(encoded);
    CHECK(decoded.ok());
    CHECK(decoded.settings == custom);
}

void test_codec_negative_fail_closed() {
    // Reject unknown field (e.g. secret injection)
    std::string valid;
    CHECK(encode_ime_settings(ImeSettings::defaults(), valid));
    CHECK(decode_ime_settings(valid + "api_key=sk-secret\n").status == ImeSettingsStatus::UnknownField);

    // Reject AI master switch forced ON
    ImeSettings bad_ai = ImeSettings::defaults();
    bad_ai.ai_preview_master_enabled = true;
    CHECK(validate_ime_settings(bad_ai) == ImeSettingsStatus::InvalidValue);

    // Reject out-of-range page_size & font_point & unsafe font_face
    ImeSettings bad_page = ImeSettings::defaults();
    bad_page.page_size = 12U;
    CHECK(validate_ime_settings(bad_page) == ImeSettingsStatus::InvalidValue);

    ImeSettings bad_font = ImeSettings::defaults();
    bad_font.font_face = "YaHei\"\n  evil: true";
    CHECK(validate_ime_settings(bad_font) == ImeSettingsStatus::InvalidValue);

    // Reject truncated write without trailing newline
    std::string trunc = valid;
    trunc.pop_back();
    CHECK(decode_ime_settings(trunc).status == ImeSettingsStatus::MalformedFormat);

    // Reject duplicate scalar key
    CHECK(decode_ime_settings(valid + "page_size=5\n").status == ImeSettingsStatus::DuplicateField);

    // Reject unsupported schema version
    const auto vpos = valid.find("schema_version=1");
    CHECK(vpos != std::string::npos);
    std::string v2 = valid;
    v2.replace(vpos, 16U, "schema_version=2");
    CHECK(decode_ime_settings(v2).status == ImeSettingsStatus::UnsupportedVersion);
}

void test_yaml_emit_and_manager_lifecycle() {
    TempDirGuard tmp{make_unique_temp_dir("hagemi_ime_settings_test_")};
    ImeSettingsManager mgr(tmp.dir);
    CHECK(mgr.has_valid_dir());
    CHECK(mgr.load() == ImeSettingsStatus::MissingFile);

    // Configure smart correction + selective fuzzy + purple dark theme + custom phrase
    auto& s = mgr.mutable_settings();
    s.enable_smart_correction = true;
    s.fuzzy_enabled = true;
    s.fuzzy_zh_z = true;
    s.fuzzy_in_ing = true;
    s.fuzzy_n_l = true;
    s.theme = CandidateTheme::HagemiPurpleDark;
    s.horizontal_candidates = false;
    s.page_size = 6U;
    s.paging_brackets = false;
    s.enable_english_fallback = false;

    CHECK(mgr.upsert_custom_phrase("email", "hagemi@example.com", 200U));
    CHECK(mgr.upsert_custom_phrase("hmver", "HagemiIME-v1", 300U));

    // Import a text dictionary file
    const auto src_dict = tmp.dir / "source_tech.dict.yaml";
    {
        std::ofstream out(src_dict, std::ios::binary);
        out << "---\nname: my_custom_tech\n...\n"
            << "哈基米设置中心\tha ji mi she zhi zhong xin\t500\n"
            << "极速纠错\tji su jiu cuo\t300\n";
    }
    const auto imp = mgr.import_dictionary_file(src_dict);
    CHECK(imp.ok);
    CHECK(imp.detected_format == DictSourceFormat::RimeDictYaml);
    CHECK(imp.entries.size() == 2U);
    CHECK(mgr.settings().imported_dicts.size() == 1U);

    const auto applied = mgr.save_and_emit_rime_files();
    CHECK(applied.ok);
    CHECK(applied.active_imported_entries == 2U);
    CHECK(applied.active_custom_phrases == 2U);

    // Verify emitted YAML contents
    const std::string def_yaml = read_all(tmp.dir / kDefaultCustomYamlName);
    CHECK(def_yaml.find("menu/page_size: 6") != std::string::npos);
    CHECK(def_yaml.find("bracketleft") == std::string::npos);
    CHECK(def_yaml.find("paging_with_minus_equal") != std::string::npos);

    const std::string schema_yaml = read_all(tmp.dir / kSchemaCustomYamlName);
    CHECK(schema_yaml.find("translator/enable_correction: true") != std::string::npos);
    CHECK(schema_yaml.find("derive/^([jqxln])iu$/$1ui/") != std::string::npos);
    CHECK(schema_yaml.find("fuzz/^zh([aeiou])/z$1/") != std::string::npos);
    CHECK(schema_yaml.find("fuzz/in$/ing/") != std::string::npos);
    CHECK(schema_yaml.find("fuzz/^n([aeiou])/l$1/") != std::string::npos);
    CHECK(schema_yaml.find("table_translator@custom_phrase") != std::string::npos);
    CHECK(schema_yaml.find("table_translator@english") == std::string::npos);
    CHECK(schema_yaml.find("- hagemi_user_imported") != std::string::npos);

    const std::string weasel_yaml = read_all(tmp.dir / kWeaselCustomYamlName);
    CHECK(weasel_yaml.find("style/color_scheme: hagemi_purple_placeholder") != std::string::npos);
    CHECK(weasel_yaml.find("style/horizontal: false") != std::string::npos);
    CHECK(weasel_yaml.find("style/layout/type: vertical") != std::string::npos);

    const std::string agg_dict = read_all(tmp.dir / kImportedDictYamlName);
    CHECK(agg_dict.find("name: hagemi_user_imported") != std::string::npos);
    CHECK(agg_dict.find("哈基米设置中心\tha ji mi she zhi zhong xin\t500") != std::string::npos);

    const std::string phrases_txt = read_all(tmp.dir / kCustomPhrasesTxtName);
    CHECK(phrases_txt.find("#@/db_type\tstabledb") != std::string::npos);
    CHECK(phrases_txt.find("hagemi@example.com\temail\t200") != std::string::npos);

    // Reload into a fresh manager and verify state persistence
    ImeSettingsManager reloaded(tmp.dir);
    CHECK(reloaded.load() == ImeSettingsStatus::Ok);
    CHECK(reloaded.settings() == mgr.settings());
    CHECK(reloaded.custom_phrases().size() == 2U);

    // Export dictionary pack backup and verify
    const std::string dict_id = reloaded.settings().imported_dicts[0].id;
    const auto exported = tmp.dir / "backup_export.dict.yaml";
    CHECK(reloaded.export_imported_dict(dict_id, exported));
    CHECK(read_all(exported).find("极速纠错") != std::string::npos);

    // Disable dict pack -> aggregated dict removed & packs/+ omitted
    CHECK(reloaded.toggle_imported_dict(dict_id, false));
    const auto after_disable = reloaded.save_and_emit_rime_files();
    CHECK(after_disable.ok);
    CHECK(after_disable.active_imported_entries == 0U);
    CHECK(!std::filesystem::exists(tmp.dir / kImportedDictYamlName));
    CHECK(read_all(tmp.dir / kSchemaCustomYamlName).find("hagemi_user_imported") == std::string::npos);

    // Remove dict pack cleanly
    CHECK(reloaded.remove_imported_dict(dict_id));
    CHECK(reloaded.settings().imported_dicts.empty());
    CHECK(!std::filesystem::exists(tmp.dir / kUserDictsSubdirName / (dict_id + ".tsv")));
}

void test_reject_unsafe_paths() {
    ImeSettingsManager relative_mgr("relative_dir_only");
    CHECK(!relative_mgr.has_valid_dir());
    CHECK(relative_mgr.load() == ImeSettingsStatus::PathRejected);
    CHECK(!relative_mgr.save_and_emit_rime_files().ok);
}

}  // namespace

int main() {
    test_defaults_and_codec_roundtrip();
    test_codec_negative_fail_closed();
    test_yaml_emit_and_manager_lifecycle();
    test_reject_unsafe_paths();
    std::cout << "test_ime_settings: ALL CHECKS PASSED\n";
    return 0;
}
