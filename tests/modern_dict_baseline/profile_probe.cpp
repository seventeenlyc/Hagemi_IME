// Test-only persistent synthetic profile. Never accepts an arbitrary user-data directory.
#include <rime_api.h>
#include <windows.h>
#include <io.h>
#include <fcntl.h>
#include <atomic>
#include <cstring>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;
namespace {
constexpr const char* kSchemaId = "luna_pinyin";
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

struct DeployEvidence {
  std::atomic<unsigned> starts{0}, successes{0};
  std::atomic<bool> failed{false};
  bool complete() const {
    return starts.load() == 1 && successes.load() > 0 && !failed.load();
  }
};

void OnNotification(void* object, RimeSessionId session, const char* type,
                    const char* value) {
  if (!object || !type || std::strcmp(type, "deploy") != 0) return;
  auto& evidence = *static_cast<DeployEvidence*>(object);
  if (session != 0 || !value) { evidence.failed = true; return; }
  if (std::strcmp(value, "start") == 0) {
    if (evidence.starts.fetch_add(1) != 0) evidence.failed = true;
  } else if (std::strcmp(value, "success") == 0) {
    if (evidence.starts.load() != 1) evidence.failed = true;
    ++evidence.successes;
  } else {
    // A failure or unknown deployment status stays failed even after success.
    evidence.failed = true;
  }
}

void TestDeployEvidence() {
  DeployEvidence missing, failed, valid, out_of_order;
  OnNotification(&missing, 0, "deploy", "start");
  OnNotification(&failed, 0, "deploy", "start");
  OnNotification(&failed, 0, "deploy", "failure");
  OnNotification(&failed, 0, "deploy", "success");
  OnNotification(&valid, 0, "deploy", "start");
  OnNotification(&valid, 0, "deploy", "success");
  OnNotification(&out_of_order, 0, "deploy", "success");
  OnNotification(&out_of_order, 0, "deploy", "start");
  if (missing.complete() || failed.complete() || !valid.complete() || out_of_order.complete())
    throw std::runtime_error("Deployment terminal evidence self-test failed.");
}

void SetChineseMode(RimeApi* api, RimeSessionId session, bool simplified) {
  api->set_option(session, "ascii_mode", False);
  api->set_option(session, "zh_hant", simplified ? False : True);
  api->set_option(session, "zh_hans", simplified ? True : False);
  api->set_option(session, "zh_hant_hk", False);
  api->set_option(session, "zh_hant_tw", False);
  if (api->get_option(session, "ascii_mode") ||
      bool(api->get_option(session, "zh_hans")) != simplified ||
      bool(api->get_option(session, "zh_hant")) == simplified ||
      api->get_option(session, "zh_hant_hk") || api->get_option(session, "zh_hant_tw"))
    throw std::runtime_error("Luna Chinese mode readback mismatch.");
}


void RequireTree(const fs::path& dir) {
  RequirePlainExisting(dir, true);
  for (const auto& entry : fs::recursive_directory_iterator(dir))
    RequirePlainExisting(entry.path(), entry.is_directory());
}
std::string ReadSmall(const fs::path& p) {
  RequirePlainExisting(p, false);
  if (fs::file_size(p) > 256) throw std::runtime_error("Invalid fixture marker.");
  std::ifstream in(p, std::ios::binary);
  std::string s((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (in.bad()) throw std::runtime_error("Fixture marker read failed.");
  return s;
}
void RequireRoot(const fs::path& root) {
  if (Env(L"GITHUB_ACTIONS") != L"true" || Env(L"HAGEMI_PROFILE_HOSTED") != L"1")
    throw std::runtime_error("Hosted fixture only.");
  fs::path temp(Env(L"RUNNER_TEMP"));
  RequirePlainExisting(temp, true);
  RequirePlainExisting(root, true);
  if (root.parent_path() != temp ||
      root.filename().native().rfind(L"hagemi-rime-profile-", 0) != 0 ||
      ReadSmall(root / L"fixture.marker") != "HAGEMI-IME-096 synthetic profile v1\n")
    throw std::runtime_error("Unexpected fixture root.");
  wchar_t executable[32768] = {};
  const DWORD size = GetModuleFileNameW(nullptr, executable, 32768);
  if (!size || size >= 32768 || fs::path(executable) != root / L"hagemi_profile_probe.exe")
    throw std::runtime_error("Probe must run from its dedicated fixture.");
  RequirePlainExisting(fs::path(executable), false);
  RequireTree(root / L"shared");
  RequireTree(root / L"user");
}

struct Session {
  RimeApi* api;
  RimeSessionId id;
  explicit Session(RimeApi* a) : api(a), id(a->create_session()) {
    if (!id || !api->select_schema(id, kSchemaId))
      throw std::runtime_error("Cannot initialize synthetic session.");
    SetChineseMode(api, id, true);
  }
  ~Session() { if (id) api->destroy_session(id); }
  void Type(const std::string& pinyin) {
    for (unsigned char ch : pinyin)
      if (!api->process_key(id, ch, 0)) throw std::runtime_error("Cannot type synthetic pinyin.");
  }
  std::vector<std::string> Menu() {
    RIME_STRUCT(RimeContext, context);
    if (!api->get_context(id, &context)) throw std::runtime_error("No synthetic context.");
    struct Guard { RimeApi* a; RimeContext* c; ~Guard() { a->free_context(c); } } guard{api, &context};
    if (context.composition.length <= 0 || context.menu.page_size != 10 ||
        context.menu.page_no != 0 || context.menu.num_candidates <= 0 ||
        context.menu.num_candidates > 10 || !context.menu.candidates)
      throw std::runtime_error("Invalid synthetic menu.");
    std::vector<std::string> v;
    for (int i=0; i<context.menu.num_candidates; ++i) {
      const char* t = context.menu.candidates[i].text;
      if (!t || !*t) throw std::runtime_error("Invalid candidate.");
      v.emplace_back(t);
    }
    return v;
  }
  void Commit(size_t index, const std::string& expected) {
    if (!api->select_candidate_on_current_page(id, index))
      throw std::runtime_error("Synthetic selection failed.");
    RIME_STRUCT(RimeCommit, commit);
    if (!api->get_commit(id, &commit)) throw std::runtime_error("No actual commit.");
    const std::string text = commit.text ? commit.text : "";
    if (!api->free_commit(&commit) || text != expected)
      throw std::runtime_error("Actual commit mismatch.");
  }
};

int Rank(const std::vector<std::string>& menu, const std::string& word) {
  for (size_t i=0; i<menu.size(); ++i) if (menu[i] == word) return static_cast<int>(i+1);
  return 0;
}
std::vector<std::string> Query(RimeApi* a, const std::string& pinyin) {
  Session s(a);
  s.Type(pinyin);
  return s.Menu();
}
bool Allowed(const std::string& word) {
  return word == u8"时节" || word == u8"视界" || word == u8"十届" || word == u8"诗界";
}
}  // namespace

int wmain(int argc, wchar_t* argv[]) {
  try {
    if (_setmode(_fileno(stdout), _O_BINARY) == -1) throw std::runtime_error("Binary output failed.");
    if (argc != 3) throw std::runtime_error("Expected fixture root and phase.");
    const fs::path root(argv[1]);
    const std::wstring phase(argv[2]);
    const bool train = phase == L"train";
    if (!train && phase != L"base" && phase != L"pack" && phase != L"curated" && phase != L"rollback")
      throw std::runtime_error("Unknown phase.");
    RequireRoot(root);
    if (phase == L"curated" && Env(L"HAGEMI_CURATED_PROJECTION_HOSTED") != L"1")
      throw std::runtime_error("Curated candidate fixture only.");
    const auto db = root / L"user/luna_pinyin.userdb";
    if (train) {
      if (fs::exists(db) || fs::exists(root / L"user/build") || fs::exists(root / L"learned.txt"))
        throw std::runtime_error("Training fixture must be fresh.");
    } else {
      RequirePlainExisting(db, true);
      RequirePlainExisting(root / L"learned.txt", false);
    }
    auto* api = rime_get_api();
    if (!api || !RIME_API_AVAILABLE(api, select_candidate_on_current_page))
      throw std::runtime_error("Missing Rime API.");
    const auto shared = (root / L"shared").u8string();
    const auto user = (root / L"user").u8string();
    RIME_STRUCT(RimeTraits, traits);
    traits.shared_data_dir = shared.c_str();
    traits.user_data_dir = user.c_str();
    traits.distribution_name = "HagemiIMESyntheticProfile";
    traits.distribution_code_name = "hagemi_profile_probe";
    traits.distribution_version = "1.0";
    traits.app_name = "rime.hagemi_profile_probe";
    traits.min_log_level = 0;
    traits.log_dir = "";
    TestDeployEvidence();
    DeployEvidence evidence;
    api->setup(&traits);
    api->set_notification_handler(OnNotification, &evidence);
    api->initialize(&traits);
    struct Finalizer { RimeApi* api; ~Finalizer() { api->finalize(); api->set_notification_handler(nullptr, nullptr); } } finalizer{api};
    if (!api->start_maintenance(True)) throw std::runtime_error("Cannot launch deployment.");
    api->join_maintenance_thread();
    if (!evidence.complete()) throw std::runtime_error("Deployment terminal evidence missing.");
    // Read the actually deployed schema through Rime, not the editable source file.
    RimeConfig config = {};
    if (!RIME_API_AVAILABLE(api, config_list_size) || !api->schema_open(kSchemaId, &config))
      throw std::runtime_error("Cannot read deployed schema.");
    const auto count = api->config_list_size(&config, "translator/packs");
    char pack_name[128] = {};
    const bool entry = api->config_get_string(&config, "translator/packs/@0", pack_name, sizeof pack_name);
    if (!api->config_close(&config))
      throw std::runtime_error("Schema close failed.");
    const bool packed = phase == L"pack" || phase == L"curated";
    const char* expected_pack = phase == L"curated" ? "hagemi_modern_curated" : "hagemi_modern_experimental";
    if ((packed && (count != 1 || !entry || std::strcmp(pack_name, expected_pack) != 0)) ||
        (!packed && (count != 0 || entry)))
      throw std::runtime_error("Deployed schema pack configuration mismatch.");
    std::cerr << "PROFILE_SCHEMA_PACKS=" << count << '\n';
    std::string word;
    int before = 0, commits = 0;
    if (train) {
      const auto menu = Query(api, "shijie");
      for (size_t i=1; i<menu.size(); ++i) {
        if (Allowed(menu[i])) { word = menu[i]; before = static_cast<int>(i+1); break; }
      }
      if (word.empty()) throw std::runtime_error("No eligible non-first synthetic learning candidate.");
      for (int i=0; i<30; ++i) {
        Session s(api);
        s.Type("shijie");
        const int rank = Rank(s.Menu(), word);
        if (rank < 1) throw std::runtime_error("Learning target disappeared.");
        s.Commit(static_cast<size_t>(rank-1), word);
        ++commits;
      }
    } else {
      word = ReadSmall(root / L"learned.txt");
      if (!Allowed(word)) throw std::runtime_error("Invalid synthetic learning target.");
    }
    const int learned = Rank(Query(api, "shijie"), word);
    const int modern = Rank(Query(api, "zhinengti"), u8"智能体");
    const int old = Rank(Query(api, "zhongguo"), u8"中国");
    if (phase == L"curated") {
      if (modern != 1 || Rank(Query(api, "yunyuansheng"), u8"云原生") != 1 ||
          Rank(Query(api, "rongqihua"), u8"容器化") != 1 ||
          Rank(Query(api, "dayuyanmoxing"), u8"大语言模型") != 1)
        throw std::runtime_error("Curated candidate controls failed.");
      std::cerr << "CURATED_CONTROLS_TOP1=4\n";
    }
    if (learned != 1 || old != 1)
      throw std::runtime_error("Expected learned and legacy Top-1 candidates.");
    std::cout << "PROFILE\t" << word << '\t' << before << '\t' << commits << '\t'
              << learned << '\t' << modern << '\t' << old << '\n';
    if (!std::cout.flush()) throw std::runtime_error("Output failure.");
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "profile error: " << e.what() << '\n';
    return 2;
  }
}
