#pragma once

#include "ime_settings_types.hpp"

#include <cstdint>
#include <string>
#include <unordered_set>
#include <vector>

namespace hagemi::ime_settings {

namespace detail {

inline bool parse_bool_strict(const std::string& raw, bool& out) noexcept {
    if (raw == "true") { out = true; return true; }
    if (raw == "false") { out = false; return true; }
    return false;
}

inline bool parse_u64_strict(const std::string& raw, std::uint64_t& out) noexcept {
    if (raw.empty() || raw.size() > 20U) return false;
    std::uint64_t v = 0U;
    for (unsigned char c : raw) {
        if (c < '0' || c > '9') return false;
        const std::uint64_t d = static_cast<std::uint64_t>(c - '0');
        if (v > (UINT64_MAX - d) / 10U) return false;
        v = v * 10U + d;
    }
    out = v;
    return true;
}

inline bool has_control_chars(const std::string& s) noexcept {
    for (unsigned char c : s) {
        if (c < 0x20U || c == 0x7FU) return true;
    }
    return false;
}

inline std::vector<std::string> split_pipe(const std::string& s) {
    std::vector<std::string> out;
    std::size_t start = 0U;
    while (true) {
        const std::size_t pos = s.find('|', start);
        if (pos == std::string::npos) {
            out.push_back(s.substr(start));
            break;
        }
        out.push_back(s.substr(start, pos - start));
        start = pos + 1U;
    }
    return out;
}

}  // namespace detail

struct ImeSettingsDecodeResult {
    ImeSettingsStatus status = ImeSettingsStatus::Ok;
    ImeSettings settings = ImeSettings::defaults();

    bool ok() const noexcept { return status == ImeSettingsStatus::Ok; }

    static ImeSettingsDecodeResult failure(ImeSettingsStatus s) {
        ImeSettingsDecodeResult r;
        r.status = s;
        r.settings = ImeSettings::defaults();
        return r;
    }

    static ImeSettingsDecodeResult success(ImeSettings s) {
        ImeSettingsDecodeResult r;
        r.status = ImeSettingsStatus::Ok;
        r.settings = std::move(s);
        return r;
    }
};

inline bool encode_ime_settings(const ImeSettings& s, std::string& out_text,
                                ImeSettingsStatus* err_out = nullptr) {
    const auto st = validate_ime_settings(s);
    if (st != ImeSettingsStatus::Ok) {
        out_text.clear();
        if (err_out) *err_out = st;
        return false;
    }

    auto bstr = [](bool v) -> const char* { return v ? "true" : "false"; };
    std::string buf;
    buf.reserve(2048U);
    buf += "schema_version=" + std::to_string(s.schema_version) + "\n";
    buf += std::string("default_ascii_mode=") + bstr(s.default_ascii_mode) + "\n";
    buf += std::string("default_full_shape=") + bstr(s.default_full_shape) + "\n";
    buf += std::string("default_ascii_punct=") + bstr(s.default_ascii_punct) + "\n";
    buf += std::string("shift_l_action=") + shift_action_to_rime(s.shift_l_action) + "\n";
    buf += std::string("shift_r_action=") + shift_action_to_rime(s.shift_r_action) + "\n";
    buf += std::string("enable_user_dict=") + bstr(s.enable_user_dict) + "\n";
    buf += std::string("enable_completion=") + bstr(s.enable_completion) + "\n";
    buf += std::string("contextual_suggestions=") + bstr(s.contextual_suggestions) + "\n";
    buf += std::string("enable_english_fallback=") + bstr(s.enable_english_fallback) + "\n";

    buf += std::string("enable_smart_correction=") + bstr(s.enable_smart_correction) + "\n";
    buf += std::string("fuzzy_enabled=") + bstr(s.fuzzy_enabled) + "\n";
    buf += std::string("fuzzy_zh_z=") + bstr(s.fuzzy_zh_z) + "\n";
    buf += std::string("fuzzy_ch_c=") + bstr(s.fuzzy_ch_c) + "\n";
    buf += std::string("fuzzy_sh_s=") + bstr(s.fuzzy_sh_s) + "\n";
    buf += std::string("fuzzy_en_eng=") + bstr(s.fuzzy_en_eng) + "\n";
    buf += std::string("fuzzy_in_ing=") + bstr(s.fuzzy_in_ing) + "\n";
    buf += std::string("fuzzy_an_ang=") + bstr(s.fuzzy_an_ang) + "\n";
    buf += std::string("fuzzy_n_l=") + bstr(s.fuzzy_n_l) + "\n";
    buf += std::string("fuzzy_f_h=") + bstr(s.fuzzy_f_h) + "\n";
    buf += std::string("fuzzy_r_l=") + bstr(s.fuzzy_r_l) + "\n";
    buf += std::string("fuzzy_ian_iang=") + bstr(s.fuzzy_ian_iang) + "\n";
    buf += std::string("fuzzy_uan_uang=") + bstr(s.fuzzy_uan_uang) + "\n";
    buf += std::string("fuzzy_phrase_only_strict=") + bstr(s.fuzzy_phrase_only_strict) + "\n";

    buf += std::string("theme=") + theme_to_string(s.theme) + "\n";
    buf += std::string("horizontal_candidates=") + bstr(s.horizontal_candidates) + "\n";
    buf += "page_size=" + std::to_string(s.page_size) + "\n";
    buf += "font_face=" + s.font_face + "\n";
    buf += "font_point=" + std::to_string(s.font_point) + "\n";
    buf += "corner_radius=" + std::to_string(s.corner_radius) + "\n";
    buf += std::string("inline_preedit=") + bstr(s.inline_preedit) + "\n";
    buf += std::string("paging_on_scroll=") + bstr(s.paging_on_scroll) + "\n";
    buf += std::string("display_tray_icon=") + bstr(s.display_tray_icon) + "\n";

    buf += std::string("paging_minus_equal=") + bstr(s.paging_minus_equal) + "\n";
    buf += std::string("paging_comma_period=") + bstr(s.paging_comma_period) + "\n";
    buf += std::string("paging_brackets=") + bstr(s.paging_brackets) + "\n";
    buf += std::string("enable_custom_phrases=") + bstr(s.enable_custom_phrases) + "\n";
    buf += std::string("ai_preview_master_enabled=") + bstr(s.ai_preview_master_enabled) + "\n";

    for (const auto& rec : s.imported_dicts) {
        buf += "imported_dict=" + rec.id + "|" + rec.display_name + "|" +
               dict_format_to_string(rec.format) + "|" + std::to_string(rec.entry_count) + "|" +
               bstr(rec.enabled) + "\n";
    }

    if (buf.size() > kMaxSettingsFileBytes) {
        out_text.clear();
        if (err_out) *err_out = ImeSettingsStatus::FileTooLarge;
        return false;
    }

    out_text = std::move(buf);
    if (err_out) *err_out = ImeSettingsStatus::Ok;
    return true;
}

inline ImeSettingsDecodeResult decode_ime_settings(const std::string& text) {
    if (text.empty()) {
        return ImeSettingsDecodeResult::failure(ImeSettingsStatus::MalformedFormat);
    }
    if (text.size() > kMaxSettingsFileBytes) {
        return ImeSettingsDecodeResult::failure(ImeSettingsStatus::FileTooLarge);
    }

    static constexpr std::size_t kExpectedScalarKeys = 38U;
    std::unordered_set<std::string> seen_scalars;
    ImeSettings parsed = ImeSettings::defaults();

    std::size_t pos = 0U;
    while (pos < text.size()) {
        const std::size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) {
            return ImeSettingsDecodeResult::failure(ImeSettingsStatus::MalformedFormat);
        }
        const std::size_t line_len = nl - pos;
        if (line_len == 0U || line_len > kMaxLineBytes) {
            return ImeSettingsDecodeResult::failure(ImeSettingsStatus::MalformedFormat);
        }
        const std::string line = text.substr(pos, line_len);
        pos = nl + 1U;
        if (detail::has_control_chars(line)) {
            return ImeSettingsDecodeResult::failure(ImeSettingsStatus::MalformedFormat);
        }
        const std::size_t eq = line.find('=');
        if (eq == std::string::npos || eq == 0U) {
            return ImeSettingsDecodeResult::failure(ImeSettingsStatus::MalformedFormat);
        }
        const std::string key = line.substr(0U, eq);
        const std::string val = line.substr(eq + 1U);

        if (key == "imported_dict") {
            if (parsed.imported_dicts.size() >= kMaxImportedDicts) {
                return ImeSettingsDecodeResult::failure(ImeSettingsStatus::LimitExceeded);
            }
            const auto cols = detail::split_pipe(val);
            if (cols.size() != 5U) {
                return ImeSettingsDecodeResult::failure(ImeSettingsStatus::MalformedFormat);
            }
            ImportedDictRecord rec;
            rec.id = cols[0];
            rec.display_name = cols[1];
            std::uint64_t cnt = 0U;
            if (!parse_dict_format(cols[2], rec.format) ||
                !detail::parse_u64_strict(cols[3], cnt) ||
                cnt > kMaxImportedEntriesPerDict ||
                !detail::parse_bool_strict(cols[4], rec.enabled)) {
                return ImeSettingsDecodeResult::failure(ImeSettingsStatus::InvalidValue);
            }
            rec.entry_count = static_cast<std::size_t>(cnt);
            parsed.imported_dicts.push_back(std::move(rec));
            continue;
        }

        if (!seen_scalars.insert(key).second) {
            return ImeSettingsDecodeResult::failure(ImeSettingsStatus::DuplicateField);
        }

        auto parse_b = [&](bool& dst) -> bool { return detail::parse_bool_strict(val, dst); };
        auto parse_u32 = [&](std::uint32_t& dst, std::uint32_t max_v) -> bool {
            std::uint64_t tmp = 0U;
            if (!detail::parse_u64_strict(val, tmp) || tmp > max_v) return false;
            dst = static_cast<std::uint32_t>(tmp);
            return true;
        };

        if (key == "schema_version") {
            std::uint64_t ver = 0U;
            if (!detail::parse_u64_strict(val, ver)) {
                return ImeSettingsDecodeResult::failure(ImeSettingsStatus::InvalidValue);
            }
            if (ver != kImeSettingsSchemaVersion) {
                return ImeSettingsDecodeResult::failure(ImeSettingsStatus::UnsupportedVersion);
            }
            parsed.schema_version = static_cast<std::uint32_t>(ver);
        } else if (key == "default_ascii_mode") {
            if (!parse_b(parsed.default_ascii_mode)) return ImeSettingsDecodeResult::failure(ImeSettingsStatus::InvalidValue);
        } else if (key == "default_full_shape") {
            if (!parse_b(parsed.default_full_shape)) return ImeSettingsDecodeResult::failure(ImeSettingsStatus::InvalidValue);
        } else if (key == "default_ascii_punct") {
            if (!parse_b(parsed.default_ascii_punct)) return ImeSettingsDecodeResult::failure(ImeSettingsStatus::InvalidValue);
        } else if (key == "shift_l_action") {
            if (!parse_shift_action(val, parsed.shift_l_action)) return ImeSettingsDecodeResult::failure(ImeSettingsStatus::InvalidValue);
        } else if (key == "shift_r_action") {
            if (!parse_shift_action(val, parsed.shift_r_action)) return ImeSettingsDecodeResult::failure(ImeSettingsStatus::InvalidValue);
        } else if (key == "enable_user_dict") {
            if (!parse_b(parsed.enable_user_dict)) return ImeSettingsDecodeResult::failure(ImeSettingsStatus::InvalidValue);
        } else if (key == "enable_completion") {
            if (!parse_b(parsed.enable_completion)) return ImeSettingsDecodeResult::failure(ImeSettingsStatus::InvalidValue);
        } else if (key == "contextual_suggestions") {
            if (!parse_b(parsed.contextual_suggestions)) return ImeSettingsDecodeResult::failure(ImeSettingsStatus::InvalidValue);
        } else if (key == "enable_english_fallback") {
            if (!parse_b(parsed.enable_english_fallback)) return ImeSettingsDecodeResult::failure(ImeSettingsStatus::InvalidValue);
        } else if (key == "enable_smart_correction") {
            if (!parse_b(parsed.enable_smart_correction)) return ImeSettingsDecodeResult::failure(ImeSettingsStatus::InvalidValue);
        } else if (key == "fuzzy_enabled") {
            if (!parse_b(parsed.fuzzy_enabled)) return ImeSettingsDecodeResult::failure(ImeSettingsStatus::InvalidValue);
        } else if (key == "fuzzy_zh_z") {
            if (!parse_b(parsed.fuzzy_zh_z)) return ImeSettingsDecodeResult::failure(ImeSettingsStatus::InvalidValue);
        } else if (key == "fuzzy_ch_c") {
            if (!parse_b(parsed.fuzzy_ch_c)) return ImeSettingsDecodeResult::failure(ImeSettingsStatus::InvalidValue);
        } else if (key == "fuzzy_sh_s") {
            if (!parse_b(parsed.fuzzy_sh_s)) return ImeSettingsDecodeResult::failure(ImeSettingsStatus::InvalidValue);
        } else if (key == "fuzzy_en_eng") {
            if (!parse_b(parsed.fuzzy_en_eng)) return ImeSettingsDecodeResult::failure(ImeSettingsStatus::InvalidValue);
        } else if (key == "fuzzy_in_ing") {
            if (!parse_b(parsed.fuzzy_in_ing)) return ImeSettingsDecodeResult::failure(ImeSettingsStatus::InvalidValue);
        } else if (key == "fuzzy_an_ang") {
            if (!parse_b(parsed.fuzzy_an_ang)) return ImeSettingsDecodeResult::failure(ImeSettingsStatus::InvalidValue);
        } else if (key == "fuzzy_n_l") {
            if (!parse_b(parsed.fuzzy_n_l)) return ImeSettingsDecodeResult::failure(ImeSettingsStatus::InvalidValue);
        } else if (key == "fuzzy_f_h") {
            if (!parse_b(parsed.fuzzy_f_h)) return ImeSettingsDecodeResult::failure(ImeSettingsStatus::InvalidValue);
        } else if (key == "fuzzy_r_l") {
            if (!parse_b(parsed.fuzzy_r_l)) return ImeSettingsDecodeResult::failure(ImeSettingsStatus::InvalidValue);
        } else if (key == "fuzzy_ian_iang") {
            if (!parse_b(parsed.fuzzy_ian_iang)) return ImeSettingsDecodeResult::failure(ImeSettingsStatus::InvalidValue);
        } else if (key == "fuzzy_uan_uang") {
            if (!parse_b(parsed.fuzzy_uan_uang)) return ImeSettingsDecodeResult::failure(ImeSettingsStatus::InvalidValue);
        } else if (key == "fuzzy_phrase_only_strict") {
            if (!parse_b(parsed.fuzzy_phrase_only_strict)) return ImeSettingsDecodeResult::failure(ImeSettingsStatus::InvalidValue);
        } else if (key == "theme") {
            if (!parse_theme(val, parsed.theme)) return ImeSettingsDecodeResult::failure(ImeSettingsStatus::InvalidValue);
        } else if (key == "horizontal_candidates") {
            if (!parse_b(parsed.horizontal_candidates)) return ImeSettingsDecodeResult::failure(ImeSettingsStatus::InvalidValue);
        } else if (key == "page_size") {
            if (!parse_u32(parsed.page_size, kMaxPageSize)) return ImeSettingsDecodeResult::failure(ImeSettingsStatus::InvalidValue);
        } else if (key == "font_face") {
            parsed.font_face = val;
        } else if (key == "font_point") {
            if (!parse_u32(parsed.font_point, kMaxFontPoint)) return ImeSettingsDecodeResult::failure(ImeSettingsStatus::InvalidValue);
        } else if (key == "corner_radius") {
            if (!parse_u32(parsed.corner_radius, kMaxCornerRadius)) return ImeSettingsDecodeResult::failure(ImeSettingsStatus::InvalidValue);
        } else if (key == "inline_preedit") {
            if (!parse_b(parsed.inline_preedit)) return ImeSettingsDecodeResult::failure(ImeSettingsStatus::InvalidValue);
        } else if (key == "paging_on_scroll") {
            if (!parse_b(parsed.paging_on_scroll)) return ImeSettingsDecodeResult::failure(ImeSettingsStatus::InvalidValue);
        } else if (key == "display_tray_icon") {
            if (!parse_b(parsed.display_tray_icon)) return ImeSettingsDecodeResult::failure(ImeSettingsStatus::InvalidValue);
        } else if (key == "paging_minus_equal") {
            if (!parse_b(parsed.paging_minus_equal)) return ImeSettingsDecodeResult::failure(ImeSettingsStatus::InvalidValue);
        } else if (key == "paging_comma_period") {
            if (!parse_b(parsed.paging_comma_period)) return ImeSettingsDecodeResult::failure(ImeSettingsStatus::InvalidValue);
        } else if (key == "paging_brackets") {
            if (!parse_b(parsed.paging_brackets)) return ImeSettingsDecodeResult::failure(ImeSettingsStatus::InvalidValue);
        } else if (key == "enable_custom_phrases") {
            if (!parse_b(parsed.enable_custom_phrases)) return ImeSettingsDecodeResult::failure(ImeSettingsStatus::InvalidValue);
        } else if (key == "ai_preview_master_enabled") {
            if (!parse_b(parsed.ai_preview_master_enabled)) return ImeSettingsDecodeResult::failure(ImeSettingsStatus::InvalidValue);
        } else {
            return ImeSettingsDecodeResult::failure(ImeSettingsStatus::UnknownField);
        }
    }

    if (seen_scalars.size() != kExpectedScalarKeys) {
        return ImeSettingsDecodeResult::failure(ImeSettingsStatus::MalformedFormat);
    }
    const auto vs = validate_ime_settings(parsed);
    if (vs != ImeSettingsStatus::Ok) {
        return ImeSettingsDecodeResult::failure(vs);
    }
    return ImeSettingsDecodeResult::success(std::move(parsed));
}

}  // namespace hagemi::ime_settings
