// HAGEMI-IME-111-IME-SETTINGS
// Hosted real-librime end-to-end verification probe for `src/ime_settings/`:
// Proves that files emitted by ImeSettingsManager (default.custom.yaml,
// hagemi_pinyin_simp.custom.yaml, weasel.custom.yaml, hagemi_user_imported.dict.yaml
// imported from a binary Sogou .scel, and hagemi_custom_phrases.txt) compile cleanly
// and take real effect inside pinned librime 1.19.0.

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

#include <rime_api.h>

#include "rime_config_emitter.hpp"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace hagemi::ime_settings;

namespace {

constexpr const char* kSchemaId = "hagemi_pinyin_simp";

struct DeployEvidence {
  std::atomic<unsigned> starts{0}, successes{0};
  std::atomic<bool> failed{false};
  bool complete() const {
    return starts.load() == 1 && successes.load() > 0 && !failed.load();
  }
};

void OnNotification(void* object, RimeSessionId session, const char* type, const char* value) {
  if (!object || !type || std::strcmp(type, "deploy") != 0) return;
  auto& ev = *static_cast<DeployEvidence*>(object);
  if (session != 0 || !value) { ev.failed = true; return; }
  if (std::strcmp(value, "start") == 0) {
    if (ev.starts.fetch_add(1) != 0) ev.failed = true;
  } else if (std::strcmp(value, "success") == 0) {
    if (ev.starts.load() != 1) ev.failed = true;
    ++ev.successes;
  } else {
    ev.failed = true;
  }
}

void push_u16(std::string& buf, std::uint16_t v) {
  buf.push_back(static_cast<char>(v & 0xFFU));
  buf.push_back(static_cast<char>((v >> 8U) & 0xFFU));
}

std::string utf8_to_utf16le(const std::string& utf8) {
  std::string out;
  std::size_t i = 0U;
  while (i < utf8.size()) {
    const auto b0 = static_cast<unsigned char>(utf8[i]);
    std::uint32_t cp = 0U;
    if (b0 < 0x80U) { cp = b0; ++i; }
    else if ((b0 & 0xE0U) == 0xC0U) {
      cp = ((b0 & 0x1FU) << 6U) | (static_cast<unsigned char>(utf8[i + 1U]) & 0x3FU);
      i += 2U;
    } else if ((b0 & 0xF0U) == 0xE0U) {
      cp = ((b0 & 0x0FU) << 12U) |
           ((static_cast<unsigned char>(utf8[i + 1U]) & 0x3FU) << 6U) |
           (static_cast<unsigned char>(utf8[i + 2U]) & 0x3FU);
      i += 3U;
    } else {
      cp = ((b0 & 0x07U) << 18U) |
           ((static_cast<unsigned char>(utf8[i + 1U]) & 0x3FU) << 12U) |
           ((static_cast<unsigned char>(utf8[i + 2U]) & 0x3FU) << 6U) |
           (static_cast<unsigned char>(utf8[i + 3U]) & 0x3FU);
      i += 4U;
    }
    push_u16(out, static_cast<std::uint16_t>(cp));
  }
  return out;
}

std::string build_probe_scel() {
  std::string raw(0x2628U, '\0');
  raw[0] = 0x40; raw[1] = 0x15; raw[2] = 0x00; raw[3] = 0x00;
  raw[4] = 0x44; raw[5] = 0x43; raw[6] = 0x53; raw[7] = 0x01;
  const std::string title = utf8_to_utf16le(u8"哈基米专属词库");
  raw.replace(0x130U, title.size(), title);
  raw[0x1540U] = static_cast<char>(0x9D);
  raw[0x1541U] = 0x01;

  const std::vector<std::string> pys = {"ha", "ji", "mi", "she", "zhi", "zhong", "xin"};
  std::size_t p = 0x1544U;
  for (std::uint16_t idx = 0U; idx < pys.size(); ++idx) {
    const std::string u = utf8_to_utf16le(pys[idx]);
    std::string rec;
    push_u16(rec, idx);
    push_u16(rec, static_cast<std::uint16_t>(u.size()));
    rec += u;
    raw.replace(p, rec.size(), rec);
    p += rec.size();
  }

  // "ha ji mi she zhi zhong xin" -> "哈基米设置中心" (weight 900)
  push_u16(raw, 1U);
  push_u16(raw, 14U);
  for (std::uint16_t idx = 0U; idx < 7U; ++idx) push_u16(raw, idx);
  const std::string w = utf8_to_utf16le(u8"哈基米设置中心");
  push_u16(raw, static_cast<std::uint16_t>(w.size()));
  raw += w;
  push_u16(raw, 10U);
  push_u16(raw, 900U);
  raw.append(8U, '\0');
  return raw;
}

struct QueryRes {
  int rank = 0;
  int page_size = 0;
  std::string top1;
};

QueryRes QueryWord(RimeApi* api, const std::string& input, const std::string& target) {
  const auto sid = api->create_session();
  if (!sid || !api->select_schema(sid, kSchemaId)) {
    throw std::runtime_error("Cannot select hagemi_pinyin_simp schema.");
  }
  api->set_option(sid, "ascii_mode", False);
  for (unsigned char ch : input) {
    if (!api->process_key(sid, ch, 0)) {
      api->destroy_session(sid);
      throw std::runtime_error("process_key failed on: " + input);
    }
  }
  RIME_STRUCT(RimeContext, ctx);
  if (!api->get_context(sid, &ctx)) {
    api->destroy_session(sid);
    throw std::runtime_error("get_context failed on: " + input);
  }
  QueryRes out;
  out.page_size = ctx.menu.page_size;
  api->free_context(&ctx);

  RimeCandidateListIterator it{0};
  if (api->candidate_list_begin(sid, &it)) {
    int idx = 0;
    while (idx < 10 && api->candidate_list_next(&it)) {
      ++idx;
      const std::string text = it.candidate.text ? it.candidate.text : "";
      if (idx == 1) out.top1 = text;
      if (out.rank == 0 && text == target) out.rank = idx;
    }
    api->candidate_list_end(&it);
  }
  api->destroy_session(sid);
  return out;
}

void RequireEnvHosted() {
  wchar_t buf[64]{};
  if (!GetEnvironmentVariableW(L"GITHUB_ACTIONS", buf, 64) || std::wstring(buf) != L"true") {
    throw std::runtime_error("Hosted CI verification only.");
  }
}

}  // namespace

int wmain(int argc, wchar_t* argv[]) {
  try {
    RequireEnvHosted();
    if (argc != 4) {
      throw std::runtime_error("Usage: hagemi_settings_rime_probe <shared_dir> <user_dir> <--full-enabled|--toggles-off>");
    }
    const fs::path shared_dir(argv[1]);
    const fs::path user_dir(argv[2]);
    const std::wstring mode(argv[3]);
    const bool full_enabled = (mode == L"--full-enabled");
    if (!full_enabled && mode != L"--toggles-off") {
      throw std::runtime_error("Invalid mode.");
    }

    fs::create_directories(user_dir);
    ImeSettingsManager mgr(user_dir);
    auto& s = mgr.mutable_settings();
    s.enable_user_dict = false;  // Keep deterministic probe
    if (full_enabled) {
      s.page_size = 7U;
      s.enable_smart_correction = true;
      s.fuzzy_enabled = true;
      s.fuzzy_zh_z = true;
      s.fuzzy_in_ing = true;
      s.enable_english_fallback = true;
      s.enable_custom_phrases = true;

      const fs::path scel_file = user_dir / L"sample_cell.scel";
      {
        std::ofstream out(scel_file, std::ios::binary);
        const std::string scel = build_probe_scel();
        out.write(scel.data(), static_cast<std::streamsize>(scel.size()));
      }
      const auto imp = mgr.import_dictionary_file(scel_file);
      if (!imp.ok || imp.entries.size() != 1U) {
        throw std::runtime_error("Sogou .scel import failed: " + imp.error_zh);
      }
      if (!mgr.upsert_custom_phrase("hmver", "HagemiIME-v1", 500U)) {
        throw std::runtime_error("Custom phrase insert failed.");
      }
    } else {
      s.page_size = 5U;
      s.enable_smart_correction = false;
      s.fuzzy_enabled = false;
      s.enable_english_fallback = false;
      s.enable_custom_phrases = false;
    }

    const auto applied = mgr.save_and_emit_rime_files();
    if (!applied.ok) {
      throw std::runtime_error("save_and_emit_rime_files failed: " + applied.message_zh);
    }

    RimeApi* rime = rime_get_api();
    if (!rime) throw std::runtime_error("rime_get_api() null.");

    const std::string shared_str = shared_dir.u8string();
    const std::string user_str = user_dir.u8string();
    RIME_STRUCT(RimeTraits, traits);
    traits.shared_data_dir = shared_str.c_str();
    traits.user_data_dir = user_str.c_str();
    traits.distribution_name = "HagemiIME-SettingsProbe";
    traits.distribution_code_name = "hagemi_settings_probe";
    traits.distribution_version = "0.1.0";
    traits.app_name = "rime.hagemi_settings_probe";
    traits.min_log_level = 0;
    traits.log_dir = "";

    DeployEvidence ev;
    rime->setup(&traits);
    rime->set_notification_handler(OnNotification, &ev);
    rime->initialize(&traits);
    struct Fin {
      RimeApi* api;
      ~Fin() { api->finalize(); api->set_notification_handler(nullptr, nullptr); }
    } fin{rime};

    if (!rime->start_maintenance(True)) throw std::runtime_error("start_maintenance failed.");
    rime->join_maintenance_thread();
    if (!ev.complete()) throw std::runtime_error("Rime deploy failed.");

    if (full_enabled) {
      const auto scel_q = QueryWord(rime, "hajimishezhizhongxin", u8"哈基米设置中心");
      const auto phrase_q = QueryWord(rime, "hmver", "HagemiIME-v1");
      const auto jaixin_q = QueryWord(rime, "jaixin", u8"开心");
      const auto zenjin_q = QueryWord(rime, "zenjin", u8"震惊");
      const auto en_q = QueryWord(rime, "python", "Python");

      std::cout << "FULL_ENABLED page_size=" << scel_q.page_size
                << " scel_rank=" << scel_q.rank << " scel_top1=" << scel_q.top1
                << " phrase_rank=" << phrase_q.rank << " phrase_top1=" << phrase_q.top1
                << " jaixin_rank=" << jaixin_q.rank
                << " zenjin_rank=" << zenjin_q.rank
                << " english_rank=" << en_q.rank << "\n";

      if (scel_q.page_size != 7) throw std::runtime_error("Expected page_size=7 from default.custom.yaml.");
      if (scel_q.rank != 1) throw std::runtime_error("Sogou .scel imported word not Top-1: got " + scel_q.top1);
      if (phrase_q.rank != 1) throw std::runtime_error("Custom phrase not Top-1: got " + phrase_q.top1);
      if (jaixin_q.rank == 0 || jaixin_q.rank > 10) throw std::runtime_error("Smart correction jaixin->开心 failed.");
      if (zenjin_q.rank == 0 || zenjin_q.rank > 10) throw std::runtime_error("Fuzzy pinyin zenjin->震惊 failed.");
      if (en_q.rank != 1) throw std::runtime_error("English fallback Python not Top-1.");
    } else {
      const auto jaixin_q = QueryWord(rime, "jaixin", u8"开心");
      const auto zenjin_q = QueryWord(rime, "zenjin", u8"震惊");
      const auto en_q = QueryWord(rime, "python", "Python");

      std::cout << "TOGGLES_OFF page_size=" << en_q.page_size
                << " jaixin_rank=" << jaixin_q.rank
                << " zenjin_rank=" << zenjin_q.rank
                << " english_rank=" << en_q.rank << "\n";

      if (en_q.page_size != 5) throw std::runtime_error("Expected page_size=5 when toggles-off.");
      if (jaixin_q.rank != 0) throw std::runtime_error("Smart correction should be OFF.");
      if (zenjin_q.rank != 0) throw std::runtime_error("Fuzzy pinyin should be OFF.");
      if (en_q.rank != 0) throw std::runtime_error("English fallback should be OFF.");
    }
    return 0;
  } catch (const std::exception& exc) {
    std::cerr << "error: " << exc.what() << "\n";
    return 2;
  }
}
