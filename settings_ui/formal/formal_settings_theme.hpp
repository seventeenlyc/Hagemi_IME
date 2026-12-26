#pragma once

#include <cstdint>
#include <string>

namespace hagemi::settings_ui::formal {

enum class ThemeMode {
    Light = 0,
    Dark = 1,
};

struct ThemePalette {
    std::string id;
    std::string display_name_zh;
    std::uint32_t bg_rgb;             // 0xRRGGBB
    std::uint32_t surface_rgb;        // Card / group background
    std::uint32_t border_rgb;         // Accent border
    std::uint32_t primary_rgb;        // Hagemi purple accent
    std::uint32_t status_ok_rgb;      // Confirmed applied
    std::uint32_t status_warn_rgb;    // Saved on disk, not applied
    std::uint32_t status_err_rgb;     // Disk save failed / rejected
    std::uint32_t text_primary_rgb;   // Main readable text
    std::uint32_t text_muted_rgb;     // Helper / disabled placeholder text
};

// Converts 0xRRGGBB to Win32 COLORREF (0x00BBGGRR) without requiring windows.h.
inline constexpr std::uint32_t rgb_to_colorref(std::uint32_t rgb) noexcept {
    const std::uint32_t r = (rgb >> 16) & 0xFFu;
    const std::uint32_t g = (rgb >> 8) & 0xFFu;
    const std::uint32_t b = rgb & 0xFFu;
    return (b << 16) | (g << 8) | r;
}

inline ThemePalette get_theme_palette(ThemeMode mode) {
    if (mode == ThemeMode::Dark) {
        return {
            "hagemi_purple_dark",
            "哈gemi 紫系深色",
            0x1F1830,
            0x2A2140,
            0x8B5CF6,
            0xA855F7,
            0x34D399,
            0xFBBF24,
            0xF87171,
            0xF5F3FF,
            0xC4B5FD,
        };
    }
    return {
        "hagemi_purple_light",
        "哈gemi 紫系浅色",
        0xF5F3FF,
        0xEDE9FE,
        0x7C3AED,
        0x9333EA,
        0x059669,
        0xB45309,
        0xDC2626,
        0x1F1830,
        0x5B21B6,
    };
}

}  // namespace hagemi::settings_ui::formal