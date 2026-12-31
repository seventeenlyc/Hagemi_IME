// HAGEMI-IME-110-SMART-CORRECTION
// Isolated real-librime multi-arm probe for smart typo correction & fuzzy pinyin evaluation
// on the full simplified Chinese + curated modern pack + English fallback product stack.
//
// Hosted test only: accepts a dedicated runner temporary root containing shared/ and cases.tsv.
// Creates fresh user/ directories and never reads or writes any real user Rime profile.

#include <rime_api.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <cstdio>
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#endif

namespace fs = std::filesystem;

namespace {

constexpr const char* kSchemaId = "hagemi_pinyin_simp";
constexpr std::size_t kMaxCasesBytes = 1024 * 1024;
constexpr std::size_t kMaxCasesCount = 1024;
constexpr std::size_t kMaxFieldBytes = 256;
constexpr int kTopK = 10;

struct ProbeCase {
  std::string id;
  std::string category;
  std::string pinyin;
  std::string expected_word;
};

struct CategoryStats {
  int total = 0;
  int top1 = 0;
  int top10 = 0;
  int empty = 0;
};

struct QueryOutcome {
  int rank = 0;
  std::string top1;
  std::string top3;
  std::int64_t latency_us = 0;
  bool empty_menu = false;
};

void RequirePlainExisting(const fs::path& p, bool directory) {
  if (!p.is_absolute() || p != p.lexically_normal() ||
      p.root_name().native().size() != 2) {
    throw std::runtime_error("Non-canonical local fixture path.");
  }
  for (fs::path cur = p; !cur.empty(); cur = cur.parent_path()) {
    const DWORD attrs = GetFileAttributesW(cur.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) {
      throw std::runtime_error("Missing or linked fixture path.");
    }
    if (cur == p && bool(attrs & FILE_ATTRIBUTE_DIRECTORY) != directory) {
      throw std::runtime_error("Unexpected fixture path type.");
    }
    if (cur.parent_path() == cur) break;
  }
  if (!directory && fs::hard_link_count(p) != 1) {
    throw std::runtime_error("Linked fixture file.");
  }
}

std::wstring Env(const wchar_t* name) {
  const DWORD len = GetEnvironmentVariableW(name, nullptr, 0);
  if (!len || len > 32768) throw std::runtime_error("Missing CI environment.");
  std::wstring v(len, L'\0');
  if (GetEnvironmentVariableW(name, v.data(), len) != len - 1) {
    throw std::runtime_error("Invalid CI environment.");
  }
  v.resize(len - 1);
  return v;
}

void RequireFixtureRoot(const fs::path& root) {
  if (Env(L"GITHUB_ACTIONS") != L"true" || Env(L"HAGEMI_CORRECTION_AB_HOSTED") != L"1") {
    throw std::runtime_error("Hosted smart-correction fixture only.");
  }
  fs::path temp(Env(L"RUNNER_TEMP"));
  RequirePlainExisting(temp, true);
  RequirePlainExisting(root, true);
  if (root.parent_path() != temp || root.filename().native().rfind(L"hagemi-rime-corr-", 0) != 0) {
    throw std::runtime_error("Fixture must be a dedicated runner temporary child.");
  }
}

void ValidUtf8Field(const std::string& v) {
  if (v.empty() || v.size() > kMaxFieldBytes ||
      MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, v.data(), static_cast<int>(v.size()), nullptr, 0) <= 0) {
    throw std::runtime_error("Invalid UTF-8 field.");
  }
  for (unsigned char c : v) {
    if (c < 32 || c == 127) {
      throw std::runtime_error("Invalid control character.");
    }
  }
}

std::string Utf8Path(const fs::path& path) {
  return path.u8string();
}

bool IsValidInputCode(const std::string& s) {
  if (s.empty() || s.size() > 128) return false;
  for (unsigned char c : s) {
    if (c < 'a' || c > 'z') return false;
  }
  return true;
}

bool IsAllowedCategory(const std::string& cat) {
  return cat == "common_legacy" || cat == "tech_modern" || cat == "polyphone" ||
         cat == "curated" || cat == "adjacent_key" || cat == "transposition" ||
         cat == "omit_extra" || cat == "fuzzy_pinyin" || cat == "clean_guard" ||
         cat == "english_guard";
}

std::vector<ProbeCase> LoadCases(const fs::path& cases_path) {
  RequirePlainExisting(cases_path, false);
  std::error_code ec;
  const auto fsize = fs::file_size(cases_path, ec);
  if (ec || fsize == 0 || fsize > kMaxCasesBytes) {
    throw std::runtime_error("Cases TSV file invalid or exceeds size bound.");
  }

  std::ifstream in(cases_path, std::ios::binary);
  if (!in) throw std::runtime_error("Failed to open cases TSV file.");
  std::string content(static_cast<std::size_t>(fsize), '\0');
  in.read(content.data(), static_cast<std::streamsize>(content.size()));
  if (!in || in.peek() != std::char_traits<char>::eof() || content.size() != fsize) {
    throw std::runtime_error("Incomplete or growing TSV.");
  }
  if (content.size() >= 3 &&
      static_cast<unsigned char>(content[0]) == 0xEF &&
      static_cast<unsigned char>(content[1]) == 0xBB &&
      static_cast<unsigned char>(content[2]) == 0xBF) {
    throw std::runtime_error("UTF-8 BOM rejected in cases TSV.");
  }
  if (content.back() != '\n' || content.find('\r') != std::string::npos) {
    throw std::runtime_error("CRLF rejected in cases TSV; require LF.");
  }

  std::vector<ProbeCase> cases;
  std::set<std::string> seen_ids;
  std::istringstream ss(content);
  std::string line;
  std::size_t lineno = 0;
  while (std::getline(ss, line)) {
    ++lineno;
    if (lineno == 1) {
      if (line != "id\tcategory\tpinyin\texpected_word") {
        throw std::runtime_error("Invalid TSV header: " + line);
      }
      continue;
    }
    if (line.empty()) throw std::runtime_error("Blank case row.");
    if (cases.size() >= kMaxCasesCount) throw std::runtime_error("Cases count exceeds kMaxCasesCount.");
    std::vector<std::string> cols;
    std::size_t start = 0;
    while (true) {
      const std::size_t pos = line.find('\t', start);
      if (pos == std::string::npos) {
        cols.push_back(line.substr(start));
        break;
      }
      cols.push_back(line.substr(start, pos - start));
      start = pos + 1;
    }
    if (cols.size() != 4) throw std::runtime_error("Invalid column count at line " + std::to_string(lineno));
    for (const auto& col : cols) ValidUtf8Field(col);
    if (!IsAllowedCategory(cols[1])) {
      throw std::runtime_error("Unexpected category: " + cols[1]);
    }
    if (!std::all_of(cols[0].begin(), cols[0].end(), [](unsigned char c) {
          return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
        })) {
      throw std::runtime_error("Invalid case ID.");
    }
    if (!seen_ids.insert(cols[0]).second) throw std::runtime_error("Duplicate case id: " + cols[0]);
    if (!IsValidInputCode(cols[2])) {
      throw std::runtime_error("Invalid input code at line " + std::to_string(lineno) + ": " + cols[2]);
    }
    cases.push_back(ProbeCase{cols[0], cols[1], cols[2], cols[3]});
  }

  std::map<std::string, int> counts;
  for (const auto& c : cases) ++counts[c.category];
  if (counts["common_legacy"] != 30 || counts["tech_modern"] != 30 ||
      counts["polyphone"] != 30 || counts["curated"] != 225 ||
      counts["adjacent_key"] != 20 || counts["transposition"] != 15 ||
      counts["omit_extra"] != 10 || counts["fuzzy_pinyin"] != 15 ||
      counts["clean_guard"] != 10 || counts["english_guard"] != 10 ||
      cases.size() != 395) {
    throw std::runtime_error("Incomplete 395-case smart-correction evaluation strata.");
  }
  return cases;
}

std::uint64_t ComputeDirBytes(const fs::path& dir) {
  std::uint64_t total = 0;
  for (const auto& entry : fs::recursive_directory_iterator(dir)) {
    RequirePlainExisting(entry.path(), entry.is_directory());
    if (entry.is_regular_file()) total += entry.file_size();
  }
  return total;
}

std::string SanitizeTsvField(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (char c : s) {
    out.push_back((c == '\t' || c == '\r' || c == '\n' || c == '|') ? ' ' : c);
  }
  return out;
}

struct DeployEvidence {
  std::atomic<unsigned> starts{0}, successes{0};
  std::atomic<bool> failed{false};
  bool complete() const {
    return starts.load() == 1 && successes.load() > 0 && !failed.load();
  }
};

void OnNotification(void* object, RimeSessionId session, const char* type, const char* value) {
  if (!object || !type || std::strcmp(type, "deploy") != 0) return;
  auto& evidence = *static_cast<DeployEvidence*>(object);
  if (session != 0 || !value) {
    evidence.failed = true;
    return;
  }
  if (std::strcmp(value, "start") == 0) {
    if (evidence.starts.fetch_add(1) != 0) evidence.failed = true;
  } else if (std::strcmp(value, "success") == 0) {
    if (evidence.starts.load() != 1) evidence.failed = true;
    ++evidence.successes;
  } else {
    evidence.failed = true;
  }
}

void EnsureNativeChineseMode(RimeApi* api, RimeSessionId session) {
  api->set_option(session, "ascii_mode", False);
  if (api->get_option(session, "ascii_mode")) {
    throw std::runtime_error("Simplified Chinese mode readback mismatch.");
  }
}

QueryOutcome QueryInput(RimeApi* api, const std::string& code, const std::string& expected_word) {
  const auto t0 = std::chrono::steady_clock::now();
  const RimeSessionId session = api->create_session();
  if (!session) throw std::runtime_error("create_session() failed for " + code);
  if (!api->select_schema(session, kSchemaId)) {
    api->destroy_session(session);
    throw std::runtime_error("select_schema(hagemi_pinyin_simp) failed for " + code);
  }
  EnsureNativeChineseMode(api, session);
  for (unsigned char key : code) {
    if (!api->process_key(session, key, 0)) {
      api->destroy_session(session);
      throw std::runtime_error("process_key() failed for " + code);
    }
  }

  RIME_STRUCT(RimeContext, context);
  if (!api->get_context(session, &context)) {
    api->destroy_session(session);
    throw std::runtime_error("Cannot read actual composition for " + code);
  }
  const int page_count = context.menu.num_candidates;
  const bool last_page = context.menu.is_last_page;
  const bool has_valid_page = context.composition.length > 0 &&
                              context.menu.page_size == kTopK &&
                              page_count >= 0 && page_count <= kTopK &&
                              context.menu.page_no == 0 &&
                              (page_count == 0 || context.menu.candidates != nullptr);
  std::vector<std::string> visible;
  if (has_valid_page) {
    for (int i = 0; i < page_count; ++i) {
      visible.emplace_back(context.menu.candidates[i].text ? context.menu.candidates[i].text : "");
    }
  }
  if (!api->free_context(&context)) {
    api->destroy_session(session);
    throw std::runtime_error("Context release failed.");
  }
  if (!has_valid_page) {
    api->destroy_session(session);
    throw std::runtime_error("Invalid menu structure for " + code);
  }

  QueryOutcome out;
  if (page_count == 0) {
    out.empty_menu = true;
    if (!api->destroy_session(session)) throw std::runtime_error("Session destruction failed.");
    const auto t1 = std::chrono::steady_clock::now();
    out.latency_us = std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count();
    return out;
  }

  RimeCandidateListIterator iter = {0};
  if (!api->candidate_list_begin(session, &iter)) {
    api->destroy_session(session);
    throw std::runtime_error("candidate_list_begin() failed for " + code);
  }
  struct IteratorGuard {
    RimeApi* api;
    RimeCandidateListIterator* iterator;
    ~IteratorGuard() { if (iterator) api->candidate_list_end(iterator); }
  } guard{api, &iter};

  int idx = 0;
  std::vector<std::string> top3_items;
  while (idx < kTopK && api->candidate_list_next(&iter)) {
    ++idx;
    const std::string cand = iter.candidate.text ? iter.candidate.text : "";
    ValidUtf8Field(cand);
    if (idx > page_count || cand != visible.at(static_cast<std::size_t>(idx - 1))) {
      throw std::runtime_error("Iterator disagrees with visible menu.");
    }
    if (idx == 1) out.top1 = cand;
    if (idx <= 3) top3_items.push_back(SanitizeTsvField(cand));
    if (out.rank == 0 && cand == expected_word) out.rank = idx;
  }
  api->candidate_list_end(&iter);
  guard.iterator = nullptr;
  if (!api->destroy_session(session)) throw std::runtime_error("Session destruction failed.");
  if (idx != page_count || (idx < kTopK && !last_page)) {
    throw std::runtime_error("Incomplete candidate list for " + code);
  }

  for (std::size_t i = 0; i < top3_items.size(); ++i) {
    if (i > 0) out.top3.push_back('|');
    out.top3 += top3_items[i];
  }
  const auto t1 = std::chrono::steady_clock::now();
  out.latency_us = std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count();
  return out;
}

std::int64_t Percentile(std::vector<std::int64_t> values, double pct) {
  if (values.empty()) return 0;
  std::sort(values.begin(), values.end());
  const std::size_t idx = (std::min)<std::size_t>(
      values.size() - 1,
      static_cast<std::size_t>((pct / 100.0) * static_cast<double>(values.size() - 1) + 0.5));
  return values[idx];
}

void WriteTextFile(const fs::path& path, const char* content) {
  std::ofstream out(path, std::ios::binary);
  if (!out || !(out << content) || !(out.flush())) {
    throw std::runtime_error("Cannot write isolated user patch: " + path.string());
  }
}

int RunCustomFuzzyIncludeCheck(RimeApi* rime, const fs::path& shared_dir, const fs::path& custom_user_dir) {
  RequirePlainExisting(shared_dir / L"hagemi_fuzzy_pinyin.yaml", false);
  if (fs::exists(custom_user_dir) || !fs::create_directory(custom_user_dir)) {
    throw std::runtime_error("Custom fuzzy user dir must be fresh.");
  }
  RequirePlainExisting(custom_user_dir, true);
  WriteTextFile(custom_user_dir / L"default.custom.yaml", "patch:\n  menu/page_size: 10\n");
  WriteTextFile(
      custom_user_dir / L"hagemi_pinyin_simp.custom.yaml",
      "patch:\n"
      "  translator/enable_user_dict: false\n"
      "  __include: hagemi_fuzzy_pinyin:/patch_common_fuzzy\n");

  const std::string shared_str = Utf8Path(shared_dir);
  const std::string user_str = Utf8Path(custom_user_dir);
  RIME_STRUCT(RimeTraits, traits);
  traits.shared_data_dir = shared_str.c_str();
  traits.user_data_dir = user_str.c_str();
  traits.distribution_name = "HagemiIME-CustomFuzzyCheck";
  traits.distribution_code_name = "hagemi_custom_fuzzy_check";
  traits.distribution_version = "0.1.0";
  traits.app_name = "rime.hagemi_custom_fuzzy_check";
  traits.min_log_level = 0;
  traits.log_dir = "";

  DeployEvidence ev;
  rime->setup(&traits);
  rime->set_notification_handler(OnNotification, &ev);
  rime->initialize(&traits);
  struct Finalizer {
    RimeApi* api;
    ~Finalizer() {
      api->finalize();
      api->set_notification_handler(nullptr, nullptr);
    }
  } fin{rime};
  if (!rime->start_maintenance(True)) {
    throw std::runtime_error("Custom fuzzy include deploy start failed.");
  }
  rime->join_maintenance_thread();
  if (!ev.complete()) {
    throw std::runtime_error("Custom fuzzy include deploy failed.");
  }

  const QueryOutcome zenjin = QueryInput(rime, "zenjin", u8"震惊");
  const QueryOutcome jaixin = QueryInput(rime, "jaixin", u8"开心");
  if (zenjin.rank <= 0 || zenjin.rank > kTopK) {
    throw std::runtime_error("Custom fuzzy preset include did not recover zenjin->震惊 in top-10 (top1=" +
                             zenjin.top1 + ").");
  }
  std::cerr << "CONTROL custom_fuzzy_include=1 zenjin_rank=" << zenjin.rank
            << " jaixin_rank=" << jaixin.rank << "\n";
  std::cout << "custom_fuzzy_include\tzenjin_rank\tzenjin_top1\tjaixin_rank\tjaixin_top1\n"
            << "1\t" << zenjin.rank << '\t' << SanitizeTsvField(zenjin.top1) << '\t'
            << jaixin.rank << '\t' << SanitizeTsvField(jaixin.top1) << '\n';
  if (!std::cout.flush() || !std::cerr.flush()) throw std::runtime_error("Output stream failed.");
  return 0;
}

}  // namespace

int wmain(int argc, wchar_t* argv[]) {
  try {
    if (_setmode(_fileno(stdout), _O_BINARY) == -1) throw std::runtime_error("Cannot set binary output.");
    if (argc == 3 && std::wstring(argv[2]) == L"--custom-fuzzy-check") {
      const fs::path root(argv[1]);
      RequireFixtureRoot(root);
      const auto shared_dir = root / L"shared";
      RequirePlainExisting(shared_dir, true);
      for (const auto& entry : fs::recursive_directory_iterator(shared_dir)) {
        RequirePlainExisting(entry.path(), entry.is_directory());
      }
      RimeApi* rime = rime_get_api();
      if (!rime || !RIME_API_AVAILABLE(rime, candidate_list_begin) ||
          !RIME_API_AVAILABLE(rime, candidate_list_next) || !RIME_API_AVAILABLE(rime, candidate_list_end)) {
        throw std::runtime_error("rime_get_api() returned null.");
      }
      return RunCustomFuzzyIncludeCheck(rime, shared_dir, root / L"user_custom_fuzzy");
    }
    if (argc != 4 || std::wstring(argv[2]) != L"--arm") {
      throw std::runtime_error(
          "Usage: hagemi_correction_probe <root> --arm <baseline|smart|smart_fuzzy|smart_fuzzy_strict> "
          "| <root> --custom-fuzzy-check");
    }
    const fs::path root(argv[1]);
    const std::wstring arm_w(argv[3]);
    std::string arm;
    if (arm_w == L"baseline") arm = "baseline";
    else if (arm_w == L"smart") arm = "smart";
    else if (arm_w == L"smart_fuzzy") arm = "smart_fuzzy";
    else if (arm_w == L"smart_fuzzy_strict") arm = "smart_fuzzy_strict";
    else throw std::runtime_error("Unsupported correction evaluation arm.");

    RequireFixtureRoot(root);
    const auto shared_dir = root / L"shared";
    const auto user_dir = root / L"user";
    const auto cases_path = root / L"cases.tsv";
    RequirePlainExisting(shared_dir, true);
    for (const auto& entry : fs::recursive_directory_iterator(shared_dir)) {
      RequirePlainExisting(entry.path(), entry.is_directory());
    }
    RequirePlainExisting(shared_dir / L"zh-hans-t-essay-bgw.gram", false);
    RequirePlainExisting(shared_dir / L"essay-zh-hans.txt", false);
    RequirePlainExisting(shared_dir / L"pinyin_simp.dict.yaml", false);
    RequirePlainExisting(shared_dir / L"hagemi_pinyin_simp.dict.yaml", false);
    RequirePlainExisting(shared_dir / L"hagemi_pinyin_simp.schema.yaml", false);
    RequirePlainExisting(shared_dir / L"hagemi_modern_curated.dict.yaml", false);
    RequirePlainExisting(shared_dir / L"hagemi_english.dict.yaml", false);
    RequirePlainExisting(shared_dir / L"hagemi_english.schema.yaml", false);

    const std::vector<ProbeCase> cases = LoadCases(cases_path);
    if (fs::exists(user_dir) || !fs::create_directory(user_dir)) {
      throw std::runtime_error("User fixture must be fresh.");
    }
    RequirePlainExisting(user_dir, true);

    WriteTextFile(user_dir / L"default.custom.yaml", "patch:\n  menu/page_size: 10\n");
    WriteTextFile(user_dir / L"hagemi_pinyin_simp.custom.yaml",
                  "patch:\n  translator/enable_user_dict: false\n");
    const auto seed_bytes = ComputeDirBytes(user_dir);

    RimeApi* rime = rime_get_api();
    if (!rime || !RIME_API_AVAILABLE(rime, candidate_list_begin) ||
        !RIME_API_AVAILABLE(rime, candidate_list_next) || !RIME_API_AVAILABLE(rime, candidate_list_end)) {
      throw std::runtime_error("rime_get_api() returned null.");
    }

    const std::string shared_str = Utf8Path(shared_dir);
    const std::string user_str = Utf8Path(user_dir);
    RIME_STRUCT(RimeTraits, traits);
    traits.shared_data_dir = shared_str.c_str();
    traits.user_data_dir = user_str.c_str();
    traits.distribution_name = "HagemiIME-CorrectionProbe";
    traits.distribution_code_name = "hagemi_correction_probe";
    traits.distribution_version = "0.1.0";
    traits.app_name = "rime.hagemi_correction_probe";
    traits.min_log_level = 0;
    traits.log_dir = "";

    DeployEvidence deploy_evidence;
    const auto deploy_start = std::chrono::steady_clock::now();
    rime->setup(&traits);
    rime->set_notification_handler(OnNotification, &deploy_evidence);
    rime->initialize(&traits);
    {
      struct Finalizer {
        RimeApi* api;
        ~Finalizer() {
          api->finalize();
          api->set_notification_handler(nullptr, nullptr);
        }
      } finalizer{rime};

      if (!rime->start_maintenance(True)) {
        throw std::runtime_error("rime->start_maintenance(True) failed.");
      }
      rime->join_maintenance_thread();
      if (!deploy_evidence.complete()) {
        throw std::runtime_error("Missing or failed deployment terminal notification.");
      }
      const auto deploy_end = std::chrono::steady_clock::now();
      const auto deploy_ms =
          std::chrono::duration_cast<std::chrono::milliseconds>(deploy_end - deploy_start).count();

      const auto main_table = user_dir / L"build/hagemi_pinyin_simp.table.bin";
      const auto main_prism = user_dir / L"build/hagemi_pinyin_simp.prism.bin";
      const auto pack_table = user_dir / L"build/hagemi_modern_curated.table.bin";
      const auto en_table = user_dir / L"build/hagemi_english.table.bin";
      const auto en_prism = user_dir / L"build/hagemi_english.prism.bin";
      for (const auto& art : {main_table, main_prism, pack_table, en_table, en_prism}) {
        RequirePlainExisting(art, false);
        if (fs::file_size(art) == 0) throw std::runtime_error("Empty built Rime artifact.");
      }
      const auto table_bytes = fs::file_size(main_table);
      const auto prism_bytes = fs::file_size(main_prism);
      const auto deployed_bytes = ComputeDirBytes(user_dir);
      if (deployed_bytes < seed_bytes) throw std::runtime_error("Deployment footprint underflow.");
      const auto generated_bytes = deployed_bytes - seed_bytes;

      const QueryOutcome ctrl = QueryInput(rime, "zhongguo", u8"中国");
      if (ctrl.top1 != u8"中国") {
        throw std::runtime_error("Native simplified Chinese positive control failed: got '" + ctrl.top1 + "'");
      }
      std::cerr << "CONTROL deploy_success=1 native_zh_hans=1 arm=" << arm << "\n";

      std::cout << "id\tcategory\tpinyin\texpected_word\trank\ttop1\ttop3\tlatency_us\n";
      std::map<std::string, CategoryStats> stats;
      std::vector<std::int64_t> latencies;
      latencies.reserve(cases.size());

      for (const auto& tc : cases) {
        const QueryOutcome res = QueryInput(rime, tc.pinyin, tc.expected_word);
        latencies.push_back(res.latency_us);
        auto& st = stats[tc.category];
        st.total += 1;
        if (res.rank == 1) st.top1 += 1;
        if (res.rank >= 1 && res.rank <= kTopK) st.top10 += 1;
        if (res.empty_menu) st.empty += 1;

        std::cout << tc.id << '\t'
                  << tc.category << '\t'
                  << tc.pinyin << '\t'
                  << SanitizeTsvField(tc.expected_word) << '\t'
                  << res.rank << '\t'
                  << (res.empty_menu ? "<empty>" : SanitizeTsvField(res.top1)) << '\t'
                  << (res.empty_menu ? "<empty>" : res.top3) << '\t'
                  << res.latency_us << '\n';
      }

      const std::int64_t p50_us = Percentile(latencies, 50.0);
      const std::int64_t p95_us = Percentile(latencies, 95.0);
      const std::int64_t p99_us = Percentile(latencies, 99.0);
      std::cerr << "METRIC deploy_ms=" << deploy_ms
                << " table_bytes=" << table_bytes
                << " prism_bytes=" << prism_bytes
                << " generated_bytes=" << generated_bytes
                << " p50_us=" << p50_us
                << " p95_us=" << p95_us
                << " p99_us=" << p99_us
                << " schema=" << kSchemaId
                << " arm=" << arm
                << " cases=" << cases.size() << '\n';
      for (const auto& kv : stats) {
        std::cerr << "SUMMARY category=" << kv.first
                  << " total=" << kv.second.total
                  << " top1=" << kv.second.top1
                  << " top10=" << kv.second.top10
                  << " empty=" << kv.second.empty << '\n';
      }
    }

    if (!std::cout.flush() || !std::cerr.flush()) throw std::runtime_error("Output stream failed.");
    return 0;
  } catch (const std::exception& exc) {
    std::cerr << "error: " << exc.what() << '\n';
    return 2;
  }
}
