// HAGEMI-IME-093-RIME-BASELINE-PROBE
// Isolated real-librime baseline probe for schema `luna_pinyin`.
//
// Baseline context:
// - Production lock pins rime-luna-pinyin @ f37b542c8cc41e79682e5e3040154ce6e3f17ff8
//   with `use_preset_vocabulary: true` (NOT `pinyin_simp`).
// - Uses official Rime C API (`rime_api.h`) following `tests/librime_rebuild_poc/smoke.cpp`.
// - Hosted test only: accepts a single dedicated runner temporary root containing
//   shared/ and cases.tsv. Creates a fresh user/ and never uses default Rime paths.
// - Fail-closed: aborts with non-zero exit code if input validation, deployment, or
//   candidate enumeration fails. Never records read failures as "miss".

#include <rime_api.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <io.h>
#include <fcntl.h>
#include <cstdio>
#endif

namespace fs = std::filesystem;

namespace {

constexpr const char* kSchemaId = "luna_pinyin";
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

// Only the hosted CI launcher may choose a disposable root. Reject arbitrary
// paths and all links on its ancestor chain; the root is a direct temp child.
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
  if (GetEnvironmentVariableW(name, v.data(), len) != len - 1)
    throw std::runtime_error("Invalid CI environment.");
  v.resize(len - 1);
  return v;
}

void RequireFixtureRoot(const fs::path& root) {
  if (Env(L"GITHUB_ACTIONS") != L"true" || Env(L"HAGEMI_BASELINE_HOSTED") != L"1")
    throw std::runtime_error("Hosted fixture only.");
  fs::path temp(Env(L"RUNNER_TEMP"));
  RequirePlainExisting(temp, true);
  RequirePlainExisting(root, true);
  if (root.parent_path() != temp || root.filename().native().rfind(L"hagemi-rime-baseline-", 0) != 0)
    throw std::runtime_error("Fixture must be a dedicated runner temporary child.");
}

void ValidUtf8Field(const std::string& v) {
  if (v.empty() || v.size() > kMaxFieldBytes ||
      MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, v.data(), static_cast<int>(v.size()), nullptr, 0) <= 0)
    throw std::runtime_error("Invalid UTF-8 field.");
  for (unsigned char c : v) if (c < 32 || c == 127)
    throw std::runtime_error("Invalid control character.");
}

std::string Utf8Path(const fs::path& path) {
  return path.u8string();
}

bool IsValidTonelessPinyin(const std::string& s) {
  if (s.empty() || s.size() > 128) {
    return false;
  }
  for (unsigned char c : s) {
    if (c < 'a' || c > 'z') {
      return false;
    }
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
  if (!in) {
    throw std::runtime_error("Failed to open cases TSV file.");
  }
  std::string content(static_cast<std::size_t>(fsize), '\0');
  in.read(content.data(), static_cast<std::streamsize>(content.size()));
  if (!in || in.peek() != std::char_traits<char>::eof()) throw std::runtime_error("Incomplete or growing TSV.");
  if (content.size() != fsize) {
    throw std::runtime_error("Incomplete read of cases TSV file.");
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
    if (cases.size() >= kMaxCasesCount) {
      throw std::runtime_error("Cases count exceeds kMaxCasesCount.");
    }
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
    if (cols.size() != 4) {
      throw std::runtime_error("Invalid column count at line " + std::to_string(lineno));
    }
    for (const auto& col : cols) {
      ValidUtf8Field(col);
    }
    if (cols[1] != "common_legacy" && cols[1] != "tech_modern" && cols[1] != "polyphone")
      throw std::runtime_error("Unexpected category.");
    if (!std::all_of(cols[0].begin(), cols[0].end(), [](unsigned char c) {
          return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'; }))
      throw std::runtime_error("Invalid case ID.");
    if (!seen_ids.insert(cols[0]).second) {
      throw std::runtime_error("Duplicate case id: " + cols[0]);
    }
    if (!IsValidTonelessPinyin(cols[2])) {
      throw std::runtime_error("Invalid toneless pinyin at line " + std::to_string(lineno) + ": " + cols[2]);
    }
    cases.push_back(ProbeCase{cols[0], cols[1], cols[2], cols[3]});
  }
  std::map<std::string, int> counts;
  for (const auto& c : cases) ++counts[c.category];
  if (counts.size() != 3 || counts["common_legacy"] < 15 ||
      counts["tech_modern"] < 15 || counts["polyphone"] < 15)
    throw std::runtime_error("Incomplete evaluation strata.");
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
    if (c == '\t' || c == '\r' || c == '\n') {
      out.push_back(' ');
    } else {
      out.push_back(c);
    }
  }
  return out;
}

}  // namespace

int wmain(int argc, wchar_t* argv[]) {
  try {
    if (_setmode(_fileno(stdout), _O_BINARY) == -1) throw std::runtime_error("Cannot set binary output.");
    if (argc != 2) throw std::runtime_error("Expected one hosted fixture root.");
    const fs::path root(argv[1]);
    RequireFixtureRoot(root);
    const auto shared_dir = root / L"shared";
    const auto user_dir = root / L"user";
    const auto cases_path = root / L"cases.tsv";
    RequirePlainExisting(shared_dir, true);
    for (const auto& entry : fs::recursive_directory_iterator(shared_dir))
      RequirePlainExisting(entry.path(), entry.is_directory());
    const std::vector<ProbeCase> cases = LoadCases(cases_path);
    if (!fs::create_directory(user_dir)) throw std::runtime_error("User fixture must be fresh.");
    RequirePlainExisting(user_dir, true);
    // Force a fixed menu size and disable user dictionary learning explicitly.
    const auto write_patch = [&](const wchar_t* name, const char* content) {
      std::ofstream out(user_dir / name, std::ios::binary);
      if (!out || !(out << content) || !(out.flush())) throw std::runtime_error("Cannot write isolated patch.");
    };
    write_patch(L"default.custom.yaml", "patch:\n  menu/page_size: 10\n");
    write_patch(L"luna_pinyin.custom.yaml",
                "patch:\n  translator/enable_user_dict: false\n  switches/@2/reset: 1\n");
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
    traits.distribution_name = "HagemiIME-BaselineProbe";
    traits.distribution_code_name = "hagemi_probe";
    traits.distribution_version = "0.1.0";
    traits.app_name = "rime.hagemi_baseline_probe";
    traits.min_log_level = 2;

    const auto deploy_start = std::chrono::steady_clock::now();
    rime->setup(&traits);
    rime->initialize(&traits);
    struct Finalizer { RimeApi* api; ~Finalizer() { api->finalize(); } } finalizer{rime};
    if (!rime->start_maintenance(True)) {
      throw std::runtime_error("rime->start_maintenance(True) failed.");
    }
    rime->join_maintenance_thread();
    const auto deploy_end = std::chrono::steady_clock::now();
    const auto deploy_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(deploy_end - deploy_start).count();
    if (!fs::is_regular_file(user_dir / L"build/luna_pinyin.table.bin") ||
        !fs::is_regular_file(user_dir / L"build/luna_pinyin.prism.bin") ||
        fs::file_size(user_dir / L"build/luna_pinyin.table.bin") == 0 ||
        fs::file_size(user_dir / L"build/luna_pinyin.prism.bin") == 0)
      throw std::runtime_error("Missing deployed Luna dictionary products.");
    const auto deployed_bytes = ComputeDirBytes(user_dir);
    if (deployed_bytes < seed_bytes) throw std::runtime_error("Deployment footprint underflow.");
    const auto generated_bytes = deployed_bytes - seed_bytes;

    std::cout << "id\tcategory\texpected_word\trank\ttop1\n";
    std::map<std::string, CategoryStats> stats;

    for (const auto& tc : cases) {
      // Fresh session per case to avoid cross-case pollution or user learning drift.
      RimeSessionId session = rime->create_session();
      if (!session) {
        throw std::runtime_error("create_session() failed for case " + tc.id);
      }
      if (!rime->select_schema(session, kSchemaId)) {
        rime->destroy_session(session);
        throw std::runtime_error("select_schema(luna_pinyin) failed for case " + tc.id);
      }
      // Explicit simplification readback; no candidate is selected or committed.
      rime->set_option(session, "simplification", True);
      rime->set_option(session, "ascii_mode", False);

      if (!rime->get_option(session, "simplification") || rime->get_option(session, "ascii_mode"))
        throw std::runtime_error("Session option readback mismatch.");
      bool consumed = true;
      for (unsigned char key : tc.pinyin)
        if (!rime->process_key(session, key, 0)) { consumed = false; break; }
      if (!consumed) {
        rime->destroy_session(session);
        throw std::runtime_error("process_key() failed for case " + tc.id);
      }

      RIME_STRUCT(RimeContext, context);
      if (!rime->get_context(session, &context))
        throw std::runtime_error("Cannot read actual composition.");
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
        if (idx > page_count || cand != visible.at(static_cast<std::size_t>(idx - 1)))
          throw std::runtime_error("Iterator disagrees with visible menu.");
        if (idx == 1) {
          top1 = cand;
        }
        if (rank == 0 && cand == tc.expected_word) {
          rank = idx;
        }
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


    // Emit machine-readable metrics on stderr so stdout stays pure TSV.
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
