#pragma once

#include <algorithm>
#include <cstdint>
#include <cstddef>
#include <utility>
#include <limits>
#include <string>
#include <vector>

namespace hagemi::ai_shelf_ui {

enum class ShelfThemeMode {
    Light,
    Dark,
};

struct ShelfThemePalette {
    ShelfThemeMode mode = ShelfThemeMode::Light;
    std::uint32_t bg_rgb = 0xEDE9FE;
    std::uint32_t border_rgb = 0x7C3AED;
    std::uint32_t item_bg_rgb = 0xF5F3FF;
    std::uint32_t badge_bg_rgb = 0xBE185D;
    std::uint32_t badge_text_rgb = 0xFFFFFF;
    std::uint32_t text_rgb = 0x1F1830;
};

// Original Gemini purple dual-theme palettes (zero third-party images).
// Badge background #BE185D achieves 6.04:1 contrast ratio against #FFFFFF text (>= 4.5:1 WCAG AA).
inline ShelfThemePalette get_shelf_palette(ShelfThemeMode mode) {
    if (mode == ShelfThemeMode::Dark) {
        return {
            ShelfThemeMode::Dark,
            0x1F1830, // bg
            0x8B5CF6, // border
            0x2A2140, // item bg
            0xBE185D, // badge bg (6.04:1 vs #FFFFFF)
            0xFFFFFF, // badge text
            0xF5F3FF, // primary text
        };
    }
    return {
        ShelfThemeMode::Light,
        0xEDE9FE, // bg
        0x7C3AED, // border
        0xF5F3FF, // item bg
        0xBE185D, // badge bg (6.04:1 vs #FFFFFF)
        0xFFFFFF, // badge text
        0x1F1830, // primary text
    };
}

inline constexpr std::uint32_t rgb_to_colorref(std::uint32_t rgb) {
    const std::uint32_t r = (rgb >> 16) & 0xFFu;
    const std::uint32_t g = (rgb >> 8) & 0xFFu;
    const std::uint32_t b = rgb & 0xFFu;
    return (b << 16) | (g << 8) | r;
}

struct ShelfRect {
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::int32_t width = 0;
    std::int32_t height = 0;

    bool empty() const {
        return width <= 0 || height <= 0;
    }

    std::int64_t right() const {
        return static_cast<std::int64_t>(x) + static_cast<std::int64_t>(width);
    }

    std::int64_t bottom() const {
        return static_cast<std::int64_t>(y) + static_cast<std::int64_t>(height);
    }

    bool in_safe_domain() const {
        constexpr auto lo = (std::numeric_limits<std::int32_t>::min)() / 4;
        constexpr auto hi = (std::numeric_limits<std::int32_t>::max)() / 4;
        return !empty() && x >= lo && y >= lo && right() <= hi && bottom() <= hi;
    }
    bool contains(const ShelfRect& child) const {
        if (empty() || child.empty()) return false;
        return static_cast<std::int64_t>(child.x) >= static_cast<std::int64_t>(x) &&
               static_cast<std::int64_t>(child.y) >= static_cast<std::int64_t>(y) &&
               child.right() <= right() &&
               child.bottom() <= bottom();
    }
};

struct AiShelfCandidate {
    std::string text;
    std::string badge = "AI"; // Ignored during layout; renderer always uses fixed trusted "AI" / "AI*"
    bool is_mock = true;
};

struct AiShelfConfig {
    std::int32_t dpi = 96;                // Clamped to [96, 288] (100%=96, 125%=120, 150%=144)
    std::int32_t origin_x = 0;
    std::int32_t origin_y = 0;
    std::int32_t max_width_px_at_96 = 480;
    std::int32_t max_height_px_at_96 = 160;
    std::int32_t max_items = 3;           // Strictly clamped to [0, 3]
    std::size_t max_text_codepoints = 20; // Truncates with "..." when exceeded
    ShelfThemeMode theme = ShelfThemeMode::Light;
};

struct AiShelfLayoutItem {
    std::string badge_text;
    std::string display_text;
    bool truncated = false;
    bool is_mock = true;
    ShelfRect item_rect;
    ShelfRect badge_rect;
    ShelfRect text_rect;
};

struct AiShelfLayoutResult {
    bool visible = false;
    std::int32_t applied_dpi = 96;
    std::int32_t shelf_height = 0;
    ShelfRect outer_rect;
    ShelfThemePalette palette;
    std::vector<AiShelfLayoutItem> items;
};

inline constexpr std::size_t kMaxCandidateInputBytes = 1024;
inline constexpr std::size_t kMaxInspectedCandidates = 64;

inline bool is_disallowed_control_or_bidi(std::uint32_t cp) {
    if (cp < 0x20u || cp == 0x7Fu) return true;                     // ASCII controls
    if (cp >= 0x80u && cp <= 0x9Fu) return true;                    // C1 controls
    if (cp >= 0x200Bu && cp <= 0x200Fu) return true;                // ZWSP/ZWNJ/ZWJ/LRM/RLM
    if (cp >= 0x2028u && cp <= 0x202Eu) return true;                // Bidi embedding/override
    if (cp >= 0x2060u && cp <= 0x206Fu) return true;                // Bidi isolates
    if (cp == 0xFEFFu) return true;                                 // BOM / ZWNBSP
    return false;
}

// Strict RFC-3629 UTF-8 validator & codepoint decoder.
// Rejects: invalid sequences, truncated tails, overlong encodings, surrogates,
// codepoints > U+10FFFF, control chars, and bidi/invisible formatting chars.
inline bool decode_strict_utf8(const std::string& input, std::vector<std::pair<std::size_t, std::size_t>>& out_spans) {
    out_spans.clear();
    if (input.empty() || input.size() > kMaxCandidateInputBytes) {
        return false;
    }

    const auto* bytes = reinterpret_cast<const unsigned char*>(input.data());
    const std::size_t len = input.size();
    bool has_visible_char = false;

    for (std::size_t i = 0; i < len;) {
        const unsigned char b0 = bytes[i];
        std::uint32_t cp = 0;
        std::size_t clen = 0;

        if (b0 < 0x80u) {
            cp = b0;
            clen = 1;
        } else if ((b0 & 0xE0u) == 0xC0u) {
            if (i + 1 >= len) return false;
            const unsigned char b1 = bytes[i + 1];
            if ((b1 & 0xC0u) != 0x80u) return false;
            cp = ((static_cast<std::uint32_t>(b0 & 0x1Fu)) << 6) |
                 static_cast<std::uint32_t>(b1 & 0x3Fu);
            if (cp < 0x80u) return false; // overlong
            clen = 2;
        } else if ((b0 & 0xF0u) == 0xE0u) {
            if (i + 2 >= len) return false;
            const unsigned char b1 = bytes[i + 1];
            const unsigned char b2 = bytes[i + 2];
            if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) return false;
            cp = ((static_cast<std::uint32_t>(b0 & 0x0Fu)) << 12) |
                 ((static_cast<std::uint32_t>(b1 & 0x3Fu)) << 6) |
                 static_cast<std::uint32_t>(b2 & 0x3Fu);
            if (cp < 0x800u) return false;                  // overlong
            if (cp >= 0xD800u && cp <= 0xDFFFu) return false; // surrogate
            clen = 3;
        } else if ((b0 & 0xF8u) == 0xF0u) {
            if (i + 3 >= len) return false;
            const unsigned char b1 = bytes[i + 1];
            const unsigned char b2 = bytes[i + 2];
            const unsigned char b3 = bytes[i + 3];
            if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) return false;
            cp = ((static_cast<std::uint32_t>(b0 & 0x07u)) << 18) |
                 ((static_cast<std::uint32_t>(b1 & 0x3Fu)) << 12) |
                 ((static_cast<std::uint32_t>(b2 & 0x3Fu)) << 6) |
                 static_cast<std::uint32_t>(b3 & 0x3Fu);
            if (cp < 0x10000u || cp > 0x10FFFFu) return false; // overlong / out of range
            clen = 4;
        } else {
            return false; // invalid lead byte (0x80-0xBF or >= 0xF8)
        }

        if (is_disallowed_control_or_bidi(cp)) {
            return false;
        }
        if (cp != 0x20u && cp != 0xA0u && cp != 0x1680u &&
            !(cp >= 0x2000u && cp <= 0x200Au) && cp != 0x202Fu &&
            cp != 0x205Fu && cp != 0x3000u) {
            has_visible_char = true;
        }
        out_spans.emplace_back(i, clen);
        i += clen;
    }
    return has_visible_char;
}

inline std::string truncate_utf8_spans(const std::string& input,
                                       const std::vector<std::pair<std::size_t, std::size_t>>& spans,
                                       std::size_t max_codepoints,
                                       bool& was_truncated) {
    was_truncated = false;
    if (max_codepoints == 0) {
        was_truncated = !spans.empty();
        return "";
    }
    if (spans.size() <= max_codepoints) {
        return input;
    }
    was_truncated = true;
    const std::size_t cut_byte = spans[max_codepoints].first;
    return input.substr(0, cut_byte) + "...";
}

} // namespace hagemi::ai_shelf_ui