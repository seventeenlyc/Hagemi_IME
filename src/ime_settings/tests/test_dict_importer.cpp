#include "dict_importer.hpp"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {

using namespace hagemi::ime_settings;

void fail_check(const char* expr, int line) {
    std::cerr << "CHECK FAILED at line " << line << ": " << expr << "\n";
    std::exit(1);
}

#define CHECK(expr) do { if (!(expr)) fail_check(#expr, __LINE__); } while (0)

void push_u16(std::string& buf, std::uint16_t v) {
    buf.push_back(static_cast<char>(v & 0xFFU));
    buf.push_back(static_cast<char>((v >> 8U) & 0xFFU));
}

std::string utf8_to_utf16le_test(const std::string& utf8) {
    std::string out;
    std::size_t i = 0U;
    while (i < utf8.size()) {
        const auto b0 = static_cast<unsigned char>(utf8[i]);
        std::uint32_t cp = 0U;
        if (b0 < 0x80U) {
            cp = b0;
            ++i;
        } else if ((b0 & 0xE0U) == 0xC0U) {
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
        if (cp <= 0xFFFFU) {
            push_u16(out, static_cast<std::uint16_t>(cp));
        } else {
            cp -= 0x10000U;
            push_u16(out, static_cast<std::uint16_t>(0xD800U + (cp >> 10U)));
            push_u16(out, static_cast<std::uint16_t>(0xDC00U + (cp & 0x3FFU)));
        }
    }
    return out;
}

// Builds a synthetic valid Sogou .scel binary cell dictionary with title, pinyin table,
// multi-homophone word group, and trailing DELTBL blacklist marker.
std::string build_synthetic_scel() {
    std::string raw(0x2628U, '\0');
    // Standard magic header: 40 15 00 00 44 43 53 01
    raw[0] = 0x40; raw[1] = 0x15; raw[2] = 0x00; raw[3] = 0x00;
    raw[4] = 0x44; raw[5] = 0x43; raw[6] = 0x53; raw[7] = 0x01;

    // Title at 0x130
    const std::string title_u16 = utf8_to_utf16le_test("哈基米测试细胞词库");
    raw.replace(0x130U, title_u16.size(), title_u16);

    // Pinyin table header at 0x1540: 9D 01 00 00
    raw[0x1540U] = static_cast<char>(0x9D);
    raw[0x1541U] = 0x01;

    const std::vector<std::string> pys = {"ha", "ji", "mi", "ce", "shi", "lv", "xing"};
    std::size_t py_pos = 0x1544U;
    for (std::uint16_t idx = 0U; idx < pys.size(); ++idx) {
        const std::string py_u16 = utf8_to_utf16le_test(pys[idx]);
        std::string rec;
        push_u16(rec, idx);
        push_u16(rec, static_cast<std::uint16_t>(py_u16.size()));
        rec += py_u16;
        raw.replace(py_pos, rec.size(), rec);
        py_pos += rec.size();
    }

    // Group 1 at 0x2628: "ha ji mi" -> 2 homophones: "哈基米" (freq 600), "哈吉米" (freq 200)
    push_u16(raw, 2U);  // same_count
    push_u16(raw, 6U);  // py_idx_bytes (3 syllables * 2)
    push_u16(raw, 0U);  // ha
    push_u16(raw, 1U);  // ji
    push_u16(raw, 2U);  // mi

    {
        const std::string w1 = utf8_to_utf16le_test("哈基米");
        push_u16(raw, static_cast<std::uint16_t>(w1.size()));
        raw += w1;
        push_u16(raw, 10U);  // ext_bytes
        push_u16(raw, 600U); // freq
        raw.append(8U, '\0');
    }
    {
        const std::string w2 = utf8_to_utf16le_test("哈吉米");
        push_u16(raw, static_cast<std::uint16_t>(w2.size()));
        raw += w2;
        push_u16(raw, 10U);
        push_u16(raw, 200U);
        raw.append(8U, '\0');
    }

    // Group 2: "lv xing" -> "旅行测试" (freq 5000 -> clamped to 1000)
    push_u16(raw, 1U);
    push_u16(raw, 4U);
    push_u16(raw, 5U);  // lv
    push_u16(raw, 6U);  // xing
    {
        const std::string w3 = utf8_to_utf16le_test("旅行测试");
        push_u16(raw, static_cast<std::uint16_t>(w3.size()));
        raw += w3;
        push_u16(raw, 10U);
        push_u16(raw, 5000U);
        raw.append(8U, '\0');
    }

    // Trailing DELTBL blacklist section must terminate cleanly without error
    raw += "DELTBL";
    raw.append(12U, '\0');
    return raw;
}

void test_sogou_scel_valid_and_malformed() {
    const std::string scel = build_synthetic_scel();
    const auto res = parse_import_bytes(scel, "cell.scel");
    CHECK(res.ok);
    CHECK(res.detected_format == DictSourceFormat::SogouScel);
    CHECK(res.suggested_name == "哈基米测试细胞词库");
    CHECK(res.entries.size() == 3U);
    CHECK(res.entries[0].word == "旅行测试");
    CHECK(res.entries[0].pinyin == "lv xing");
    CHECK(res.entries[0].weight == 1000U);  // Clamped safely
    CHECK(res.entries[1].word == "哈基米");
    CHECK(res.entries[1].pinyin == "ha ji mi");
    CHECK(res.entries[1].weight == 600U);
    CHECK(res.entries[2].word == "哈吉米");

    // Truncated .scel must fail cleanly without OOB
    const std::string truncated = scel.substr(0U, 0x2634U);
    const auto bad1 = parse_sogou_scel_bytes(truncated);
    CHECK(!bad1.ok);

    // Corrupted magic header must fail
    std::string bad_magic = scel;
    bad_magic[0] = 0x00;
    CHECK(!parse_sogou_scel_bytes(bad_magic).ok);

    // Bogus huge word_bytes inside .scel must fail safely
    std::string bad_len = scel;
    bad_len[0x2628U + 10U] = static_cast<char>(0xFE);
    bad_len[0x2628U + 11U] = static_cast<char>(0xFF);
    CHECK(!parse_sogou_scel_bytes(bad_len).ok);
}

void test_rime_yaml_tsv_and_utf16le_import() {
    // Rime .dict.yaml with duplicate entry + higher weight wins + ü -> v normalization
    const std::string yaml =
        "# comment\n"
        "---\n"
        "name: dev_lexicon\n"
        "version: '1.0'\n"
        "...\n"
        "量子计算\tliang zi ji suan\t120\n"
        "量子计算\tliang zi ji suan\t450\n"
        "绿茶\tlü cha\t80\n"
        "bad_line_without_pinyin\n";
    const auto r1 = parse_import_bytes(yaml, "dev.dict.yaml");
    CHECK(r1.ok);
    CHECK(r1.detected_format == DictSourceFormat::RimeDictYaml);
    CHECK(r1.suggested_name == "dev_lexicon");
    CHECK(r1.entries.size() == 2U);
    CHECK(r1.entries[0].word == "量子计算");
    CHECK(r1.entries[0].weight == 450U);
    CHECK(r1.entries[1].word == "绿茶");
    CHECK(r1.entries[1].pinyin == "lv cha");
    CHECK(r1.skipped_lines == 1U);

    // UTF-16LE BOM text file (common Windows Notepad / Sogou export)
    std::string u16;
    u16.push_back(static_cast<char>(0xFF));
    u16.push_back(static_cast<char>(0xFE));
    u16 += utf8_to_utf16le_test("神经网络\tshen jing wang luo\t320\r\n");
    const auto r2 = parse_import_bytes(u16, "u16.txt");
    CHECK(r2.ok);
    CHECK(r2.entries.size() == 1U);
    CHECK(r2.entries[0].word == "神经网络");
    CHECK(r2.entries[0].pinyin == "shen jing wang luo");
}

void test_custom_phrases_formats() {
    const std::string sogou_phrases =
        "# Sogou / WeChat custom phrases\n"
        "email,1=cat@hagemi.dev\n"
        "email,2=backup@hagemi.dev\n"
        "addr=上海市浦东新区\n";
    const auto r1 = parse_import_bytes(sogou_phrases, "sogou_phrases.txt");
    CHECK(r1.ok);
    CHECK(r1.detected_format == DictSourceFormat::CustomPhraseText);
    CHECK(r1.entries.empty());
    CHECK(r1.phrases.size() == 3U);
    CHECK(r1.phrases[0].code == "addr");
    CHECK(r1.phrases[1].code == "email");
    CHECK(r1.phrases[1].text == "cat@hagemi.dev");
    CHECK(r1.phrases[1].weight == 100U);
    CHECK(r1.phrases[2].weight == 90U);

    // Roundtrip Rime stabledb custom_phrases.txt
    const std::string stabledb = render_rime_custom_phrases_txt(r1.phrases);
    const auto r2 = parse_import_bytes(stabledb, "hagemi_custom_phrases.txt");
    CHECK(r2.ok);
    CHECK(r2.entries.empty());
    CHECK(r2.phrases == r1.phrases);
}

}  // namespace

int main() {
    test_sogou_scel_valid_and_malformed();
    test_rime_yaml_tsv_and_utf16le_import();
    test_custom_phrases_formats();
    std::cout << "test_dict_importer: ALL CHECKS PASSED\n";
    return 0;
}
