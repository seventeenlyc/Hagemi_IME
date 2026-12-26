#pragma once

#include <cstdint>
#include <string>

namespace hagemi::settings_ui {

enum class ThemeMode {
    Light,
    Dark,
};

struct ThemePalette {
    std::string id;
    std::string display_name_zh;
    std::uint32_t bg_rgb;             // 0xRRGGBB
    std::uint32_t surface_rgb;        // Panel / group card background
    std::uint32_t border_rgb;         // Accent border
    std::uint32_t primary_rgb;        // Gemini purple accent
    std::uint32_t badge_rgb;          // Pink-purple mock/AI badge
    std::uint32_t text_primary_rgb;   // Main readable text
    std::uint32_t text_muted_rgb;     // Helper / disclaimer text
};

// Converts 0xRRGGBB to Win32 COLORREF (0x00BBGGRR) without requiring windows.h.
inline constexpr std::uint32_t rgb_to_colorref(std::uint32_t rgb) {
    const std::uint32_t r = (rgb >> 16) & 0xFFu;
    const std::uint32_t g = (rgb >> 8) & 0xFFu;
    const std::uint32_t b = rgb & 0xFFu;
    return (b << 16) | (g << 8) | r;
}

// Original Gemini purple placeholder palettes (zero external/copyrighted images).
inline ThemePalette get_theme_palette(ThemeMode mode) {
    if (mode == ThemeMode::Dark) {
        return {
            "hagemi_purple_dark",
            "Gemini 紫系深色（占位）",
            0x1F1830,
            0x2A2140,
            0x8B5CF6,
            0xA855F7,
            0xEC4899,
            0xF5F3FF,
            0xC4B5FD,
        };
    }
    return {
        "hagemi_purple_light",
        "Gemini 紫系浅色（占位）",
        0xF5F3FF,
        0xEDE9FE,
        0x7C3AED,
        0xA855F7,
        0xBE185D,
        0x1F1830,
        0x5B21B6,
    };
}

} // namespace hagemi::settings_ui