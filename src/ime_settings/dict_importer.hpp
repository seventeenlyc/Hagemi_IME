#pragma once

#include "ime_settings_types.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <map>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace hagemi::ime_settings {

struct DictEntry {
    std::string word;           // UTF-8 word text (no tabs/control chars, <= 128 bytes)
    std::string pinyin;         // Space-separated lowercase ASCII syllables
    std::uint32_t weight = 100U;

    bool operator==(const DictEntry& rhs) const noexcept {
        return word == rhs.word && pinyin == rhs.pinyin && weight == rhs.weight;
    }
};

struct DictImportResult {
    bool ok = false;
    DictSourceFormat detected_format = DictSourceFormat::TextTsv;
    std::string suggested_name;
    std::vector<DictEntry> entries;
    std::vector<CustomPhraseEntry> phrases;
    std::size_t skipped_lines = 0U;
    std::string error_zh;
};

namespace dict_detail {

inline std::uint16_t read_u16_le(const std::string& bytes, std::size_t offset) noexcept {
    const auto b0 = static_cast<unsigned char>(bytes[offset]);
    const auto b1 = static_cast<unsigned char>(bytes[offset + 1U]);
    return static_cast<std::uint16_t>(b0 | (static_cast<std::uint16_t>(b1) << 8U));
}

inline void append_utf8_codepoint(std::uint32_t cp, std::string& out) {
    if (cp <= 0x7FU) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFU) {
        out.push_back(static_cast<char>(0xC0U | ((cp >> 6U) & 0x1FU)));
        out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    } else if (cp <= 0xFFFFU) {
        out.push_back(static_cast<char>(0xE0U | ((cp >> 12U) & 0x0FU)));
        out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    } else if (cp <= 0x10FFFFU) {
        out.push_back(static_cast<char>(0xF0U | ((cp >> 18U) & 0x07U)));
        out.push_back(static_cast<char>(0x80U | ((cp >> 12U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    }
}

// Strict UTF-16LE -> UTF-8 decoder (stops at NUL when stop_at_nul=true).
inline bool utf16le_to_utf8(const std::string& raw, std::size_t offset, std::size_t byte_len,
                            bool stop_at_nul, std::string& out) {
    out.clear();
    if (offset > raw.size() || byte_len > raw.size() - offset || (byte_len % 2U) != 0U) {
        return false;
    }
    const std::size_t end = offset + byte_len;
    std::size_t i = offset;
    while (i < end) {
        const std::uint16_t u1 = read_u16_le(raw, i);
        i += 2U;
        if (u1 == 0U) {
            if (stop_at_nul) break;
            return false;
        }
        if (u1 >= 0xD800U && u1 <= 0xDBFFU) {
            if (i >= end) return false;
            const std::uint16_t u2 = read_u16_le(raw, i);
            i += 2U;
            if (u2 < 0xDC00U || u2 > 0xDFFFU) return false;
            const std::uint32_t cp =
                0x10000U + ((static_cast<std::uint32_t>(u1 - 0xD800U) << 10U) |
                            static_cast<std::uint32_t>(u2 - 0xDC00U));
            append_utf8_codepoint(cp, out);
        } else if (u1 >= 0xDC00U && u1 <= 0xDFFFU) {
            return false;
        } else {
            append_utf8_codepoint(u1, out);
        }
    }
    return true;
}

inline bool is_valid_utf8_bytes(const std::string& s) noexcept {
    std::size_t i = 0U;
    while (i < s.size()) {
        const unsigned char b0 = static_cast<unsigned char>(s[i]);
        if (b0 <= 0x7FU) {
            ++i;
        } else if ((b0 & 0xE0U) == 0xC0U) {
            if (i + 1U >= s.size()) return false;
            const unsigned char b1 = static_cast<unsigned char>(s[i + 1U]);
            if ((b1 & 0xC0U) != 0x80U) return false;
            const std::uint32_t cp = ((b0 & 0x1FU) << 6U) | (b1 & 0x3FU);
            if (cp < 0x80U) return false;
            i += 2U;
        } else if ((b0 & 0xF0U) == 0xE0U) {
            if (i + 2U >= s.size()) return false;
            const unsigned char b1 = static_cast<unsigned char>(s[i + 1U]);
            const unsigned char b2 = static_cast<unsigned char>(s[i + 2U]);
            if ((b1 & 0xC0U) != 0x80U || (b2 & 0xC0U) != 0x80U) return false;
            const std::uint32_t cp = ((b0 & 0x0FU) << 12U) | ((b1 & 0x3FU) << 6U) | (b2 & 0x3FU);
            if (cp < 0x800U || (cp >= 0xD800U && cp <= 0xDFFFU)) return false;
            i += 3U;
        } else if ((b0 & 0xF8U) == 0xF0U) {
            if (i + 3U >= s.size()) return false;
            const unsigned char b1 = static_cast<unsigned char>(s[i + 1U]);
            const unsigned char b2 = static_cast<unsigned char>(s[i + 2U]);
            const unsigned char b3 = static_cast<unsigned char>(s[i + 3U]);
            if ((b1 & 0xC0U) != 0x80U || (b2 & 0xC0U) != 0x80U || (b3 & 0xC0U) != 0x80U) return false;
            const std::uint32_t cp = ((b0 & 0x07U) << 18U) | ((b1 & 0x3FU) << 12U) |
                                     ((b2 & 0x3FU) << 6U) | (b3 & 0x3FU);
            if (cp < 0x10000U || cp > 0x10FFFFU) return false;
            i += 4U;
        } else {
            return false;
        }
    }
    return true;
}

inline std::string trim_ascii(const std::string& s) {
    std::size_t b = 0U;
    while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
    std::size_t e = s.size();
    while (e > b && (s[e - 1U] == ' ' || s[e - 1U] == '\t' || s[e - 1U] == '\r' || s[e - 1U] == '\n')) --e;
    return s.substr(b, e - b);
}

inline std::string sanitize_display_name(const std::string& raw, const std::string& fallback) {
    std::string out;
    for (unsigned char c : raw) {
        if (c < 0x20U || c == 0x7FU || c == '\t' || c == '|' || c == '"' || c == '\\') {
            continue;
        }
        out.push_back(static_cast<char>(c));
        if (out.size() >= 64U) break;
    }
    out = trim_ascii(out);
    if (out.empty() || !is_valid_utf8_bytes(out)) {
        return fallback;
    }
    return out;
}

// Normalizes a pinyin syllable token: converts UTF-8 "ü" to "v", lowercases ASCII,
// and ensures 1..8 lowercase letters.
inline bool normalize_syllable(const std::string& raw, std::string& out) {
    out.clear();
    for (std::size_t i = 0; i < raw.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(raw[i]);
        if (c == 0xC3U && i + 1U < raw.size() && static_cast<unsigned char>(raw[i + 1U]) == 0xBCU) {
            out.push_back('v');
            ++i;
            continue;
        }
        if (c >= 'A' && c <= 'Z') {
            out.push_back(static_cast<char>(c - 'A' + 'a'));
        } else if (c >= 'a' && c <= 'z') {
            out.push_back(static_cast<char>(c));
        } else if (c == '\'') {
            continue;
        } else {
            return false;
        }
    }
    return !out.empty() && out.size() <= 8U;
}

inline bool normalize_pinyin_sequence(const std::string& raw, std::string& out) {
    out.clear();
    std::string token;
    std::size_t count = 0U;
    auto flush = [&]() -> bool {
        if (token.empty()) return true;
        std::string norm;
        if (!normalize_syllable(token, norm)) return false;
        if (!out.empty()) out.push_back(' ');
        out += norm;
        token.clear();
        ++count;
        return count <= 24U;
    };
    for (char c : raw) {
        if (c == ' ' || c == '\'' || c == '\t') {
            if (!flush()) return false;
        } else {
            token.push_back(c);
        }
    }
    if (!flush()) return false;
    return count >= 1U && out.size() <= 160U;
}

inline bool is_safe_dict_word(const std::string& word) noexcept {
    if (word.empty() || word.size() > 128U) return false;
    if (!is_valid_utf8_bytes(word)) return false;
    for (unsigned char c : word) {
        if (c < 0x20U || c == 0x7FU || c == '\t') return false;
    }
    return true;
}

inline bool parse_weight_clamped(const std::string& raw, std::uint32_t& out) noexcept {
    const std::string t = trim_ascii(raw);
    if (t.empty() || t.size() > 12U) return false;
    std::uint64_t v = 0U;
    for (unsigned char c : t) {
        if (c < '0' || c > '9') return false;
        v = v * 10U + static_cast<std::uint64_t>(c - '0');
        if (v > 1000000ULL) v = 1000000ULL;
    }
    out = static_cast<std::uint32_t>(v == 0ULL ? 1ULL : (v > 100000ULL ? 100000ULL : v));
    return true;
}

inline bool is_scel_magic(const std::string& raw) noexcept {
    if (raw.size() < 0x2628U + 8U) return false;
    const auto b0 = static_cast<unsigned char>(raw[0]);
    const auto b1 = static_cast<unsigned char>(raw[1]);
    const auto b2 = static_cast<unsigned char>(raw[2]);
    const auto b3 = static_cast<unsigned char>(raw[3]);
    const auto b5 = static_cast<unsigned char>(raw[5]);
    const auto b6 = static_cast<unsigned char>(raw[6]);
    const auto b7 = static_cast<unsigned char>(raw[7]);
    // Standard Sogou .scel header: 40 15 00 00 {44|45|D2} {43|6D} 53 01
    if (b0 != 0x40U || b1 != 0x15U || b2 != 0x00U || b3 != 0x00U) return false;
    if (b6 != 0x53U || b7 != 0x01U) return false;
    return b5 == 0x43U || b5 == 0x6DU;
}

inline bool decode_text_buffer_to_utf8(const std::string& raw, std::string& utf8_out) {
    utf8_out.clear();
    if (raw.empty() || raw.size() > kMaxImportFileBytes) return false;
    // UTF-16LE BOM
    if (raw.size() >= 2U &&
        static_cast<unsigned char>(raw[0]) == 0xFFU &&
        static_cast<unsigned char>(raw[1]) == 0xFEU) {
        return utf16le_to_utf8(raw, 2U, raw.size() - 2U, false, utf8_out);
    }
    // UTF-8 BOM
    std::size_t start = 0U;
    if (raw.size() >= 3U &&
        static_cast<unsigned char>(raw[0]) == 0xEFU &&
        static_cast<unsigned char>(raw[1]) == 0xBBU &&
        static_cast<unsigned char>(raw[2]) == 0xBFU) {
        start = 3U;
    }
    utf8_out = raw.substr(start);
    return is_valid_utf8_bytes(utf8_out);
}

inline void deduplicate_entries(std::vector<DictEntry>& entries) {
    // Keep highest weight for each (word, pinyin) pair; deterministic order.
    std::map<std::pair<std::string, std::string>, std::uint32_t> best;
    for (const auto& e : entries) {
        auto key = std::make_pair(e.word, e.pinyin);
        auto it = best.find(key);
        if (it == best.end() || e.weight > it->second) {
            best[key] = e.weight;
        }
    }
    entries.clear();
    entries.reserve(best.size());
    for (const auto& kv : best) {
        entries.push_back(DictEntry{kv.first.first, kv.first.second, kv.second});
    }
    std::sort(entries.begin(), entries.end(), [](const DictEntry& a, const DictEntry& b) {
        if (a.weight != b.weight) return a.weight > b.weight;
        if (a.pinyin != b.pinyin) return a.pinyin < b.pinyin;
        return a.word < b.word;
    });
}

inline void deduplicate_phrases(std::vector<CustomPhraseEntry>& phrases) {
    std::map<std::pair<std::string, std::string>, std::uint32_t> best;
    for (const auto& p : phrases) {
        auto key = std::make_pair(p.code, p.text);
        auto it = best.find(key);
        if (it == best.end() || p.weight > it->second) {
            best[key] = p.weight;
        }
    }
    phrases.clear();
    phrases.reserve(best.size());
    for (const auto& kv : best) {
        phrases.push_back(CustomPhraseEntry{kv.first.first, kv.first.second, kv.second});
    }
    std::sort(phrases.begin(), phrases.end(), [](const CustomPhraseEntry& a, const CustomPhraseEntry& b) {
        if (a.code != b.code) return a.code < b.code;
        if (a.weight != b.weight) return a.weight > b.weight;
        return a.text < b.text;
    });
}

}  // namespace dict_detail

// Offline, memory-safe Sogou .scel binary cell dictionary parser.
inline DictImportResult parse_sogou_scel_bytes(const std::string& raw,
                                               const std::string& fallback_name = "搜狗细胞词库") {
    DictImportResult res;
    res.detected_format = DictSourceFormat::SogouScel;
    if (raw.size() > kMaxImportFileBytes) {
        res.error_zh = "词库文件超过 32 MiB 上限，已拒绝导入。";
        return res;
    }
    if (!dict_detail::is_scel_magic(raw)) {
        res.error_zh = "无效的搜狗 .scel 细胞词库文件头或文件被截断。";
        return res;
    }

    // 1. Metadata: title at 0x130..0x338
    std::string raw_title;
    if (dict_detail::utf16le_to_utf8(raw, 0x130U, 0x338U - 0x130U, true, raw_title)) {
        res.suggested_name = dict_detail::sanitize_display_name(raw_title, fallback_name);
    } else {
        res.suggested_name = dict_detail::sanitize_display_name(fallback_name, "搜狗细胞词库");
    }

    // 2. Global pinyin table at 0x1540..0x2628 (first 4 bytes: 9D 01 00 00)
    constexpr std::size_t kPyStart = 0x1540U;
    constexpr std::size_t kWordStart = 0x2628U;
    if (dict_detail::read_u16_le(raw, kPyStart) == 0U) {
        res.error_zh = ".scel 拼音表头异常。";
        return res;
    }

    std::unordered_map<std::uint16_t, std::string> py_table;
    std::size_t pos = kPyStart + 4U;
    while (pos + 4U <= kWordStart) {
        const std::uint16_t idx = dict_detail::read_u16_le(raw, pos);
        const std::uint16_t py_bytes = dict_detail::read_u16_le(raw, pos + 2U);
        pos += 4U;
        if (py_bytes == 0U || (py_bytes % 2U) != 0U || pos + py_bytes > kWordStart) {
            break;
        }
        std::string py_utf8;
        if (dict_detail::utf16le_to_utf8(raw, pos, py_bytes, true, py_utf8)) {
            std::string norm;
            if (dict_detail::normalize_syllable(py_utf8, norm)) {
                py_table[idx] = std::move(norm);
            }
        }
        pos += py_bytes;
    }
    if (py_table.empty()) {
        res.error_zh = ".scel 拼音表为空或损坏。";
        return res;
    }

    // 3. Word groups starting at 0x2628 until EOF or optional DELTBL blacklist trailer
    pos = kWordStart;
    while (pos + 4U <= raw.size()) {
        if (pos + 6U <= raw.size() && raw.compare(pos, 6U, "DELTBL") == 0) {
            break;
        }
        const std::uint16_t same_count = dict_detail::read_u16_le(raw, pos);
        const std::uint16_t py_idx_bytes = dict_detail::read_u16_le(raw, pos + 2U);
        pos += 4U;
        if (same_count == 0U || py_idx_bytes == 0U || (py_idx_bytes % 2U) != 0U ||
            py_idx_bytes > raw.size() - pos) {
            res.error_zh = ".scel 词组块结构越界或损坏。";
            return res;
        }
        const std::size_t syl_count = py_idx_bytes / 2U;
        std::string full_pinyin;
        bool pinyin_valid = (syl_count >= 1U && syl_count <= 24U);
        for (std::size_t s = 0U; s < syl_count; ++s) {
            const std::uint16_t pidx = dict_detail::read_u16_le(raw, pos + s * 2U);
            auto it = py_table.find(pidx);
            if (it == py_table.end()) {
                pinyin_valid = false;
            } else if (pinyin_valid) {
                if (!full_pinyin.empty()) full_pinyin.push_back(' ');
                full_pinyin += it->second;
            }
        }
        pos += py_idx_bytes;

        for (std::uint16_t w = 0U; w < same_count; ++w) {
            if (pos + 2U > raw.size()) {
                res.error_zh = ".scel 词条长度字段截断。";
                return res;
            }
            const std::uint16_t word_bytes = dict_detail::read_u16_le(raw, pos);
            pos += 2U;
            if (word_bytes == 0U || (word_bytes % 2U) != 0U || word_bytes > raw.size() - pos) {
                res.error_zh = ".scel 词条内容越界或损坏。";
                return res;
            }
            std::string word_utf8;
            const bool decoded = dict_detail::utf16le_to_utf8(raw, pos, word_bytes, true, word_utf8);
            pos += word_bytes;

            if (pos + 2U > raw.size()) {
                res.error_zh = ".scel 词条扩展字段长度截断。";
                return res;
            }
            const std::uint16_t ext_bytes = dict_detail::read_u16_le(raw, pos);
            pos += 2U;
            if (ext_bytes > raw.size() - pos) {
                res.error_zh = ".scel 词条扩展数据越界。";
                return res;
            }
            std::uint32_t weight = 100U;
            if (ext_bytes >= 2U) {
                const std::uint16_t raw_freq = dict_detail::read_u16_le(raw, pos);
                weight = raw_freq == 0U ? 100U : (raw_freq > 1000U ? 1000U : static_cast<std::uint32_t>(raw_freq));
            }
            pos += ext_bytes;

            if (pinyin_valid && decoded && dict_detail::is_safe_dict_word(word_utf8)) {
                if (res.entries.size() >= kMaxImportedEntriesPerDict) {
                    res.error_zh = "单个词库超过 100,000 条词条上限。";
                    return res;
                }
                res.entries.push_back(DictEntry{std::move(word_utf8), full_pinyin, weight});
            } else {
                ++res.skipped_lines;
            }
        }
    }

    dict_detail::deduplicate_entries(res.entries);
    if (res.entries.empty()) {
        res.error_zh = ".scel 中未解析出任何有效中文词条。";
        return res;
    }
    res.ok = true;
    return res;
}

// Unified parser for Rime .dict.yaml, TSV/TXT word lists, Sogou/Microsoft/WeChat custom phrases,
// and binary Sogou .scel cell dictionaries.
inline DictImportResult parse_import_bytes(const std::string& raw,
                                           const std::string& filename_utf8 = "imported.txt") {
    if (raw.empty()) {
        DictImportResult res;
        res.error_zh = "导入文件为空。";
        return res;
    }
    if (raw.size() > kMaxImportFileBytes) {
        DictImportResult res;
        res.error_zh = "导入文件超过 32 MiB 上限。";
        return res;
    }

    // Check binary Sogou .scel first
    if (dict_detail::is_scel_magic(raw)) {
        return parse_sogou_scel_bytes(raw, filename_utf8);
    }

    DictImportResult res;
    res.suggested_name = dict_detail::sanitize_display_name(filename_utf8, "导入词库");

    std::string utf8;
    if (!dict_detail::decode_text_buffer_to_utf8(raw, utf8)) {
        res.error_zh = "无法识别文件编码（请提供 UTF-8、UTF-16LE 或标准搜狗 .scel 文件）。";
        return res;
    }

    std::istringstream iss(utf8);
    std::string line;
    bool in_yaml_header = false;
    bool saw_yaml_header = false;
    bool is_stabledb_phrase_file = false;
    std::size_t line_no = 0U;

    while (std::getline(iss, line)) {
        ++line_no;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::string trimmed = dict_detail::trim_ascii(line);
        if (trimmed.empty()) continue;
        if (trimmed[0] == '#') {
            if (trimmed.find("stabledb") != std::string::npos) {
                is_stabledb_phrase_file = true;
            }
            continue;
        }

        if (line_no <= 20U && !saw_yaml_header && trimmed == "---") {
            in_yaml_header = true;
            saw_yaml_header = true;
            res.detected_format = DictSourceFormat::RimeDictYaml;
            continue;
        }
        if (in_yaml_header) {
            if (trimmed == "...") {
                in_yaml_header = false;
            } else if (trimmed.rfind("name:", 0U) == 0U) {
                const std::string nm = dict_detail::trim_ascii(trimmed.substr(5U));
                if (!nm.empty()) {
                    res.suggested_name = dict_detail::sanitize_display_name(nm, res.suggested_name);
                }
            }
            continue;
        }

        // Case 1: Tab-separated (`word\tpinyin[\tweight]`)
        if (line.find('\t') != std::string::npos) {
            std::vector<std::string> cols;
            std::size_t start = 0U;
            while (true) {
                const std::size_t tab = line.find('\t', start);
                if (tab == std::string::npos) {
                    cols.push_back(line.substr(start));
                    break;
                }
                cols.push_back(line.substr(start, tab - start));
                start = tab + 1U;
            }
            if (cols.size() >= 2U) {
                const std::string word = dict_detail::trim_ascii(cols[0]);
                std::string py_norm;
                std::uint32_t weight = 100U;
                if (cols.size() >= 3U && !dict_detail::trim_ascii(cols[2]).empty()) {
                    if (!dict_detail::parse_weight_clamped(cols[2], weight)) {
                        weight = 100U;
                    }
                }
                if (!is_stabledb_phrase_file &&
                    dict_detail::is_safe_dict_word(word) &&
                    dict_detail::normalize_pinyin_sequence(cols[1], py_norm)) {
                    if (res.entries.size() >= kMaxImportedEntriesPerDict) {
                        res.error_zh = "单个词库超过 100,000 条词条上限。";
                        return res;
                    }
                    res.entries.push_back(DictEntry{word, py_norm, weight});
                    continue;
                }
                // Custom phrase format (`phrase\tcode[\tweight]`)
                const std::string code = dict_detail::trim_ascii(cols[1]);
                if (is_safe_phrase_text(word) && is_safe_phrase_code(code)) {
                    if (res.phrases.size() < kMaxCustomPhrases) {
                        res.phrases.push_back(CustomPhraseEntry{code, word, weight});
                        continue;
                    }
                }
            }
            ++res.skipped_lines;
            continue;
        }

        // Case 2: Sogou / Microsoft / WeChat phrase syntax: `code,pos=phrase` or `code=phrase`
        const std::size_t eq = trimmed.find('=');
        if (eq != std::string::npos && eq > 0U && eq + 1U < trimmed.size()) {
            std::string lhs = dict_detail::trim_ascii(trimmed.substr(0U, eq));
            const std::string rhs = dict_detail::trim_ascii(trimmed.substr(eq + 1U));
            std::uint32_t weight = 100U;
            const std::size_t comma = lhs.find(',');
            if (comma != std::string::npos) {
                std::uint32_t rank_pos = 1U;
                if (dict_detail::parse_weight_clamped(lhs.substr(comma + 1U), rank_pos)) {
                    // Position 1 gets higher weight than position 5
                    weight = (rank_pos <= 10U) ? (110U - rank_pos * 10U) : 10U;
                }
                lhs = dict_detail::trim_ascii(lhs.substr(0U, comma));
            }
            // If lhs has spaces or single quotes -> likely `pinyin=word` dictionary entry
            if (lhs.find(' ') != std::string::npos || lhs.find('\'') != std::string::npos) {
                std::string py_norm;
                if (dict_detail::is_safe_dict_word(rhs) &&
                    dict_detail::normalize_pinyin_sequence(lhs, py_norm)) {
                    if (res.entries.size() < kMaxImportedEntriesPerDict) {
                        res.entries.push_back(DictEntry{rhs, py_norm, weight});
                        continue;
                    }
                }
            } else if (is_safe_phrase_code(lhs) && is_safe_phrase_text(rhs)) {
                if (res.phrases.size() < kMaxCustomPhrases) {
                    res.phrases.push_back(CustomPhraseEntry{lhs, rhs, weight});
                    continue;
                }
            }
            ++res.skipped_lines;
            continue;
        }

        // Case 3: Space-separated (`word pinyin [weight]`)
        const std::size_t sp = trimmed.find(' ');
        if (sp != std::string::npos && sp > 0U) {
            const std::string word = trimmed.substr(0U, sp);
            std::string rest = dict_detail::trim_ascii(trimmed.substr(sp + 1U));
            std::uint32_t weight = 100U;
            const std::size_t last_sp = rest.rfind(' ');
            if (last_sp != std::string::npos) {
                std::uint32_t maybe_w = 0U;
                if (dict_detail::parse_weight_clamped(rest.substr(last_sp + 1U), maybe_w)) {
                    weight = maybe_w;
                    rest = dict_detail::trim_ascii(rest.substr(0U, last_sp));
                }
            }
            std::string py_norm;
            if (dict_detail::is_safe_dict_word(word) &&
                dict_detail::normalize_pinyin_sequence(rest, py_norm)) {
                if (res.entries.size() < kMaxImportedEntriesPerDict) {
                    res.entries.push_back(DictEntry{word, py_norm, weight});
                    continue;
                }
            }
        }
        ++res.skipped_lines;
    }

    dict_detail::deduplicate_entries(res.entries);
    dict_detail::deduplicate_phrases(res.phrases);

    if (res.entries.empty() && res.phrases.empty()) {
        res.error_zh = "未解析出任何有效词条或自定义短语，请检查文件格式。";
        return res;
    }
    if (res.entries.empty() && !res.phrases.empty()) {
        res.detected_format = DictSourceFormat::CustomPhraseText;
    } else if (!saw_yaml_header) {
        res.detected_format = DictSourceFormat::TextTsv;
    }
    res.ok = true;
    return res;
}

inline std::string serialize_dict_entries_tsv(const std::vector<DictEntry>& entries) {
    std::string out;
    out.reserve(entries.size() * 28U);
    for (const auto& e : entries) {
        out += e.word + "\t" + e.pinyin + "\t" + std::to_string(e.weight) + "\n";
    }
    return out;
}

inline std::string render_rime_imported_dict_yaml(const std::vector<DictEntry>& entries,
                                                  const std::string& dict_name = "hagemi_user_imported") {
    std::vector<DictEntry> dedup = entries;
    dict_detail::deduplicate_entries(dedup);
    if (dedup.size() > kMaxTotalImportedEntries) {
        dedup.resize(kMaxTotalImportedEntries);
    }
    std::string out;
    out.reserve(dedup.size() * 28U + 256U);
    out += "# Hagemi_IME user-imported aggregated dictionary (auto-generated by HagemiIME-Settings)\n";
    out += "---\n";
    out += "name: " + dict_name + "\n";
    out += "version: \"1.0\"\n";
    out += "sort: by_weight\n";
    out += "use_preset_vocabulary: false\n";
    out += "...\n";
    out += serialize_dict_entries_tsv(dedup);
    return out;
}

inline std::string render_rime_custom_phrases_txt(const std::vector<CustomPhraseEntry>& phrases) {
    std::vector<CustomPhraseEntry> dedup = phrases;
    dict_detail::deduplicate_phrases(dedup);
    if (dedup.size() > kMaxCustomPhrases) {
        dedup.resize(kMaxCustomPhrases);
    }
    std::string out;
    out.reserve(dedup.size() * 32U + 160U);
    out += "# Rime table\n";
    out += "# coding: utf-8\n";
    out += "#@/db_name\thagemi_custom_phrases.txt\n";
    out += "#@/db_type\tstabledb\n";
    for (const auto& p : dedup) {
        out += p.text + "\t" + p.code + "\t" + std::to_string(p.weight) + "\n";
    }
    return out;
}

inline std::vector<CustomPhraseEntry> parse_rime_custom_phrases_txt(const std::string& content) {
    std::vector<CustomPhraseEntry> out;
    std::istringstream iss(content);
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        const std::size_t t1 = line.find('\t');
        if (t1 == std::string::npos) continue;
        const std::size_t t2 = line.find('\t', t1 + 1U);
        const std::string text = line.substr(0U, t1);
        const std::string code =
            (t2 == std::string::npos) ? line.substr(t1 + 1U) : line.substr(t1 + 1U, t2 - t1 - 1U);
        std::uint32_t weight = 100U;
        if (t2 != std::string::npos) {
            dict_detail::parse_weight_clamped(line.substr(t2 + 1U), weight);
        }
        if (is_safe_phrase_text(text) && is_safe_phrase_code(code)) {
            out.push_back(CustomPhraseEntry{code, text, weight});
            if (out.size() >= kMaxCustomPhrases) break;
        }
    }
    dict_detail::deduplicate_phrases(out);
    return out;
}

// Dedicated parser for user custom-phrase import files (`phrase\tcode[\tweight]` or `code,pos=phrase`).
inline DictImportResult parse_phrases_import_bytes(const std::string& raw,
                                                   const std::string& filename_utf8 = "phrases.txt") {
    DictImportResult res;
    res.detected_format = DictSourceFormat::CustomPhraseText;
    res.suggested_name = dict_detail::sanitize_display_name(filename_utf8, "自定义短语");
    std::string utf8;
    if (!dict_detail::decode_text_buffer_to_utf8(raw, utf8)) {
        res.error_zh = "无法识别短语文件编码（请使用 UTF-8 或 UTF-16LE 文本）。";
        return res;
    }
    std::istringstream iss(utf8);
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::string trimmed = dict_detail::trim_ascii(line);
        if (trimmed.empty() || trimmed[0] == '#') continue;
        if (line.find('\t') != std::string::npos) {
            const std::size_t t1 = line.find('\t');
            const std::size_t t2 = line.find('\t', t1 + 1U);
            const std::string text = dict_detail::trim_ascii(line.substr(0U, t1));
            const std::string code = dict_detail::trim_ascii(
                t2 == std::string::npos ? line.substr(t1 + 1U) : line.substr(t1 + 1U, t2 - t1 - 1U));
            std::uint32_t weight = 100U;
            if (t2 != std::string::npos) {
                dict_detail::parse_weight_clamped(line.substr(t2 + 1U), weight);
            }
            if (is_safe_phrase_text(text) && is_safe_phrase_code(code)) {
                if (res.phrases.size() < kMaxCustomPhrases) {
                    res.phrases.push_back(CustomPhraseEntry{code, text, weight});
                    continue;
                }
            }
            ++res.skipped_lines;
            continue;
        }
        const std::size_t eq = trimmed.find('=');
        if (eq != std::string::npos && eq > 0U && eq + 1U < trimmed.size()) {
            std::string lhs = dict_detail::trim_ascii(trimmed.substr(0U, eq));
            const std::string rhs = dict_detail::trim_ascii(trimmed.substr(eq + 1U));
            std::uint32_t weight = 100U;
            const std::size_t comma = lhs.find(',');
            if (comma != std::string::npos) {
                std::uint32_t pos_rank = 1U;
                if (dict_detail::parse_weight_clamped(lhs.substr(comma + 1U), pos_rank)) {
                    weight = (pos_rank <= 10U) ? (110U - pos_rank * 10U) : 10U;
                }
                lhs = dict_detail::trim_ascii(lhs.substr(0U, comma));
            }
            if (is_safe_phrase_code(lhs) && is_safe_phrase_text(rhs)) {
                if (res.phrases.size() < kMaxCustomPhrases) {
                    res.phrases.push_back(CustomPhraseEntry{lhs, rhs, weight});
                    continue;
                }
            }
        }
        ++res.skipped_lines;
    }
    dict_detail::deduplicate_phrases(res.phrases);
    if (res.phrases.empty()) {
        res.error_zh = "未解析出任何有效自定义短语。";
        return res;
    }
    res.ok = true;
    return res;
}

}  // namespace hagemi::ime_settings
