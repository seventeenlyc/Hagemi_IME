// HAGEMI-IME-105-SIMP-BASE-CANDIDATE
// Isolated real-librime probe for the native simplified Chinese candidate schema `hagemi_pinyin_simp`.
//
// Stack under measurement:
// - rime/rime-pinyin-simp (Apache-2.0)
// - rime/rime-essay-simp (LGPL-3.0, essay-zh-hans.txt)
// - lotem/rime-octagram-data hans (LGPL-3.0, zh-hans-t-essay-bgw.gram via bundled librime-octagram)
// - optional independent pack: hagemi_modern_curated (GPL-3.0)
//
// Hosted test only: accepts a dedicated runner temporary root containing shared/ and cases.tsv.
// Creates a fresh user/ directory and never reads or writes any real user Rime profile.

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
#include <cstdio>
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#endif

namespace fs = std::filesystem;

namespace {

constexpr const char* kSchemaId = "hagemi_pinyin_simp";
constexpr std::size_t kMaxCasesBytes = 1024 * 1024;
constexpr std::size_t kMaxCasesCount = 512;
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
  if (Env(L"GITHUB_ACTIONS") != L"true" || Env(L"HAGEMI_SIMP_BASELINE_HOSTED") != L"1") {
    throw std::runtime_error("Hosted simplified fixture only.");
  }
  fs::path temp(Env(L"RUNNER_TEMP"));
  RequirePlainExisting(temp, true);
  RequirePlainExisting(root, true);
  if (root.parent_path() != temp || root.filename().native().rfind(L"hagemi-rime-simp-", 0) != 0) {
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

bool IsValidTonelessPinyin(const std::string& s) {
  if (s.empty() || s.size() > 128) return false;
  for (unsigned char c : s) {
    if (c < 'a' || c > 'z') return false;
  }
  return true;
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
    if (cols[1] != "common_legacy" && cols[1] != "tech_modern" &&
        cols[1] != "polyphone" && cols[1] != "curated") {
      throw std::runtime_error("Unexpected category.");
    }
    if (!std::all_of(cols[0].begin(), cols[0].end(), [](unsigned char c) {
          return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
        })) {
      throw std::runtime_error("Invalid case ID.");
    }
    if (!seen_ids.insert(cols[0]).second) throw std::runtime_error("Duplicate case id: " + cols[0]);
    if (!IsValidTonelessPinyin(cols[2])) {
      throw std::runtime_error("Invalid toneless pinyin at line " + std::to_string(lineno) + ": " + cols[2]);
    }
    cases.push_back(ProbeCase{cols[0], cols[1], cols[2], cols[3]});
  }
  std::map<std::string, int> counts;
  for (const auto& c : cases) ++counts[c.category];
  if (counts.size() != 4 || counts["common_legacy"] != 30 ||
      counts["tech_modern"] != 30 || counts["polyphone"] != 30 ||
      counts["curated"] != 225) {
    throw std::runtime_error("Incomplete 315-case evaluation strata.");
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
    out.push_back((c == '\t' || c == '\r' || c == '\n') ? ' ' : c);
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

std::string QueryTop1(RimeApi* api, const std::string& pinyin) {
  const auto session = api->create_session();
  if (!session || !api->select_schema(session, kSchemaId)) {
    throw std::runtime_error("Cannot initialize simplified control session.");
  }
  EnsureNativeChineseMode(api, session);
  for (char key : pinyin) {
    if (!api->process_key(session, key, 0)) {
      api->destroy_session(session);
      throw std::runtime_error("Cannot type simplified control: " + pinyin);
    }
  }
  RIME_STRUCT(RimeContext, context);
  if (!api->get_context(session, &context)) {
    api->destroy_session(session);
    throw std::runtime_error("Cannot read simplified control: " + pinyin);
  }
  std::string result;
  if (context.menu.num_candidates > 0 && context.menu.candidates && context.menu.candidates[0].text) {
    result = context.menu.candidates[0].text;
  }
  if (!api->free_context(&context) || !api->destroy_session(session)) {
    throw std::runtime_error("Simplified control cleanup failed.");
  }
  return result;
}

std::size_t VerifyDemotionControls(RimeApi* api) {
  // Representative controls across chapter_noise, web_noise, variant_archaic,
  // geo_archaic, fragment_noise, archaic_rare, and polyphone_fix.
  const std::vector<std::pair<std::string, std::string>> controls = {
      {"daode", u8"道德"},
      {"shizhang", u8"市长"},
      {"bazhang", u8"巴掌"},
      {"qiwen", u8"气温"},
      {"chongwen", u8"重温"},
      {"chongzuo", u8"重做"},
      {"jiujie", u8"纠结"},
      {"shimo", u8"石墨"},
      {"yiye", u8"一夜"},
      {"hangyun", u8"航运"},
      {"pianzhang", u8"篇章"},
      {"deli", u8"得力"},
  };
  for (const auto& [pinyin, expected] : controls) {
    const std::string actual = QueryTop1(api, pinyin);
    if (actual != expected) {
      throw std::runtime_error("Demotion control failed for '" + pinyin +
                               "': expected '" + expected + "', got '" + actual + "'");
    }
  }
  return controls.size();
}

}  // namespace

int wmain(int argc, wchar_t* argv[]) {
  try {
    if (_setmode(_fileno(stdout), _O_BINARY) == -1) throw std::runtime_error("Cannot set binary output.");
    if (argc != 3 || (std::wstring(argv[2]) != L"--simp-base" && std::wstring(argv[2]) != L"--simp-pack")) {
      throw std::runtime_error("Expected hosted fixture root and explicit arm (--simp-base or --simp-pack).");
    }
    const bool packed = std::wstring(argv[2]) == L"--simp-pack";
    const fs::path root(argv[1]);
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
    const auto pack_source = shared_dir / L"hagemi_modern_curated.dict.yaml";
    if (packed) {
      RequirePlainExisting(pack_source, false);
    } else if (fs::exists(pack_source)) {
      throw std::runtime_error("Unexpected curated pack source in base arm.");
    }

    const std::vector<ProbeCase> cases = LoadCases(cases_path);
    if (fs::exists(user_dir) || !fs::create_directory(user_dir)) {
      throw std::runtime_error("User fixture must be fresh.");
    }
    RequirePlainExisting(user_dir, true);

    const auto write_patch = [&](const wchar_t* name, const char* content) {
      std::ofstream out(user_dir / name, std::ios::binary);
      if (!out || !(out << content) || !(out.flush())) {
        throw std::runtime_error("Cannot write isolated user patch.");
      }
    };
    write_patch(L"default.custom.yaml", "patch:\n  menu/page_size: 10\n");
    write_patch(
        L"hagemi_pinyin_simp.custom.yaml",
        packed
            ? "patch:\n  translator/enable_user_dict: false\n  translator/packs: [hagemi_modern_curated]\n"
            : "patch:\n  translator/enable_user_dict: false\n");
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
    traits.distribution_name = "HagemiIME-SimplifiedProbe";
    traits.distribution_code_name = "hagemi_simp_probe";
    traits.distribution_version = "0.1.0";
    traits.app_name = "rime.hagemi_simp_baseline_probe";
    traits.min_log_level = 0;  // Emit INFO/ERROR to stderr for essay-zh-hans, octagram, and pack verification.
    traits.log_dir = "";

    DeployEvidence deploy_evidence;
    const auto deploy_start = std::chrono::steady_clock::now();
    rime->setup(&traits);
    rime->set_notification_handler(OnNotification, &deploy_evidence);
    rime->initialize(&traits);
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

    if (!fs::is_regular_file(user_dir / L"build/hagemi_pinyin_simp.table.bin") ||
        !fs::is_regular_file(user_dir / L"build/hagemi_pinyin_simp.prism.bin") ||
        fs::file_size(user_dir / L"build/hagemi_pinyin_simp.table.bin") == 0 ||
        fs::file_size(user_dir / L"build/hagemi_pinyin_simp.prism.bin") == 0) {
      throw std::runtime_error("Missing deployed simplified base dictionary products.");
    }
    const auto pack_table = user_dir / L"build/hagemi_modern_curated.table.bin";
    if (packed) {
      RequirePlainExisting(pack_table, false);
      if (fs::file_size(pack_table) == 0) throw std::runtime_error("Empty curated pack table.");
    } else if (fs::exists(pack_table)) {
      throw std::runtime_error("Unexpected curated pack table in base arm.");
    }

    const auto deployed_bytes = ComputeDirBytes(user_dir);
    if (deployed_bytes < seed_bytes) throw std::runtime_error("Deployment footprint underflow.");
    const auto generated_bytes = deployed_bytes - seed_bytes;

    if (QueryTop1(rime, "zhongguo") != u8"中国") {
      throw std::runtime_error("Native simplified Chinese positive control failed.");
    }
    const std::size_t demotions_verified = VerifyDemotionControls(rime);
    std::cerr << "CONTROL deploy_success=1 native_zh_hans=1 demotions_verified=" << demotions_verified << "\n";

    std::cout << "id\tcategory\texpected_word\trank\ttop1\n";
    std::map<std::string, CategoryStats> stats;

    for (const auto& tc : cases) {
      RimeSessionId session = rime->create_session();
      if (!session) throw std::runtime_error("create_session() failed for case " + tc.id);
      if (!rime->select_schema(session, kSchemaId)) {
        rime->destroy_session(session);
        throw std::runtime_error("select_schema(hagemi_pinyin_simp) failed for case " + tc.id);
      }
      EnsureNativeChineseMode(rime, session);
      bool consumed = true;
      for (unsigned char key : tc.pinyin) {
        if (!rime->process_key(session, key, 0)) {
          consumed = false;
          break;
        }
      }
      if (!consumed) {
        rime->destroy_session(session);
        throw std::runtime_error("process_key() failed for case " + tc.id);
      }

      RIME_STRUCT(RimeContext, context);
      if (!rime->get_context(session, &context)) {
        throw std::runtime_error("Cannot read actual composition.");
      }
      const bool valid_context = context.composition.length > 0 &&
          context.menu.page_size == kTopK && context.menu.num_candidates > 0 &&
          context.menu.num_candidates <= kTopK && context.menu.page_no == 0 &&
          context.menu.candidates;
      const int page_count = context.menu.num_candidates;
      const bool last_page = context.menu.is_last_page;
      std::vector<std::string> visible;
      if (valid_context) {
        for (int i = 0; i < page_count; ++i) {
          visible.emplace_back(context.menu.candidates[i].text ? context.menu.candidates[i].text : "");
        }
      }
      if (!rime->free_context(&context)) throw std::runtime_error("Context release failed.");
      if (!valid_context) throw std::runtime_error("Unexpected empty or invalid menu.");

      RimeCandidateListIterator iter = {0};
      if (!rime->candidate_list_begin(session, &iter)) {
        rime->destroy_session(session);
        throw std::runtime_error("candidate_list_begin() failed for case " + tc.id);
      }
      struct IteratorGuard {
        RimeApi* api;
        RimeCandidateListIterator* iterator;
        ~IteratorGuard() { if (iterator) api->candidate_list_end(iterator); }
      } guard{rime, &iter};

      int rank = 0;
      int idx = 0;
      std::string top1;
      while (idx < kTopK && rime->candidate_list_next(&iter)) {
        ++idx;
        const std::string cand = iter.candidate.text ? iter.candidate.text : "";
        ValidUtf8Field(cand);
        if (idx > page_count || cand != visible.at(static_cast<std::size_t>(idx - 1))) {
          throw std::runtime_error("Iterator disagrees with visible menu.");
        }
        if (idx == 1) top1 = cand;
        if (rank == 0 && cand == tc.expected_word) rank = idx;
      }
      rime->candidate_list_end(&iter);
      guard.iterator = nullptr;
      if (!rime->destroy_session(session)) throw std::runtime_error("Session destruction failed.");
      if (idx == 0 || idx != page_count || (idx < kTopK && !last_page)) {
        throw std::runtime_error("Empty or incomplete candidate list for case " + tc.id);
      }

      auto& st = stats[tc.category];
      st.total += 1;
      if (rank == 1) st.top1 += 1;
      if (rank >= 1 && rank <= kTopK) st.top10 += 1;

      std::cout << tc.id << '\t'
                << tc.category << '\t'
                << SanitizeTsvField(tc.expected_word) << '\t'
                << rank << '\t'
                << SanitizeTsvField(top1) << '\n';
    }

    std::cerr << "METRIC deploy_ms=" << deploy_ms
              << " generated_bytes=" << generated_bytes
              << " schema=" << kSchemaId
              << " cases=" << cases.size() << '\n';
    for (const auto& kv : stats) {
      std::cerr << "SUMMARY category=" << kv.first
                << " total=" << kv.second.total
                << " top1=" << kv.second.top1
                << " top10=" << kv.second.top10 << '\n';
    }
    if (!std::cout.flush() || !std::cerr.flush()) throw std::runtime_error("Output stream failed.");
    return 0;
  } catch (const std::exception& exc) {
    std::cerr << "error: " << exc.what() << '\n';
    return 2;
  }
}
