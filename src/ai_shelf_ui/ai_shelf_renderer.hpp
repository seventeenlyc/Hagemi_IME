#pragma once

#include "ai_shelf_types.hpp"

#include <string>
#include <climits>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace hagemi::ai_shelf_ui {

// Abstract draw backend decoupled from Win32 GDI/D2D for headless Linux testing.
class IShelfDrawBackend {
public:
    virtual ~IShelfDrawBackend() = default;
    virtual void draw_filled_rect(const ShelfRect& rect, std::uint32_t fill_rgb, std::uint32_t border_rgb) = 0;
    virtual void draw_text(const ShelfRect& rect, const std::string& text, std::uint32_t color_rgb, bool is_badge) = 0;
};

struct DrawCommandRecord {
    std::string op; // "rect" | "badge_text" | "text"
    ShelfRect rect;
    std::string text;
    std::uint32_t color_rgb = 0;
};

// Headless recorder used by unit tests to assert zero commands when hidden.
class RecordingDrawBackend final : public IShelfDrawBackend {
public:
    void draw_filled_rect(const ShelfRect& rect, std::uint32_t fill_rgb, std::uint32_t /*border_rgb*/) override {
        commands.push_back({"rect", rect, "", fill_rgb});
    }

    void draw_text(const ShelfRect& rect, const std::string& text, std::uint32_t color_rgb, bool is_badge) override {
        commands.push_back({is_badge ? "badge_text" : "text", rect, text, color_rgb});
    }

    std::vector<DrawCommandRecord> commands;
};

// Renders a precomputed layout result. Guarantees ZERO draw calls when visible == false.
inline void render_ai_shelf(const AiShelfLayoutResult& layout, IShelfDrawBackend& backend) {
    if (!layout.visible || !layout.outer_rect.in_safe_domain() || layout.items.empty() ||
        layout.items.size() > 3 || layout.shelf_height != layout.outer_rect.height) {
        return;
    }

    // The layout object is public; preflight every row before emitting any
    // commands, even if a caller bypasses the normal layout calculation.
    for (const auto& item : layout.items) {
        std::vector<std::pair<std::size_t, std::size_t>> spans;
        if (!layout.outer_rect.contains(item.item_rect) ||
            !item.item_rect.contains(item.badge_rect) ||
            !item.item_rect.contains(item.text_rect) ||
            item.badge_text != (item.is_mock ? "AI*" : "AI") ||
            !decode_strict_utf8(item.display_text, spans)) return;
    }
    backend.draw_filled_rect(layout.outer_rect, layout.palette.bg_rgb, layout.palette.border_rgb);
    for (const auto& item : layout.items) {
        backend.draw_filled_rect(item.item_rect, layout.palette.item_bg_rgb, layout.palette.border_rgb);
        backend.draw_filled_rect(item.badge_rect, layout.palette.badge_bg_rgb, layout.palette.badge_bg_rgb);
        backend.draw_text(item.badge_rect, item.badge_text, layout.palette.badge_text_rgb, true);
        backend.draw_text(item.text_rect, item.display_text, layout.palette.text_rgb, false);
    }
}

#ifdef _WIN32
// Non-activating Win32 GDI draw backend (no focus stealing, no global hooks, no input capture).
// Safely validates GDI resource creation, uses MB_ERR_INVALID_CHARS, clamps coordinates via int64,
// and restores original HDC pen, brush, text color, and background mode.
class Win32GdiShelfBackend final : public IShelfDrawBackend {
public:
    explicit Win32GdiShelfBackend(HDC hdc) : hdc_(hdc) {}

    void draw_filled_rect(const ShelfRect& rect, std::uint32_t fill_rgb, std::uint32_t border_rgb) override {
        if (!hdc_ || !rect.in_safe_domain()) return;
        const std::int64_t r = rect.right();
        const std::int64_t b = rect.bottom();
        if (r > static_cast<std::int64_t>(INT_MAX) || b > static_cast<std::int64_t>(INT_MAX)) {
            return;
        }

        HBRUSH brush = CreateSolidBrush(static_cast<COLORREF>(rgb_to_colorref(fill_rgb)));
        if (!brush) return;
        HPEN pen = CreatePen(PS_SOLID, 1, static_cast<COLORREF>(rgb_to_colorref(border_rgb)));
        if (!pen) {
            DeleteObject(brush);
            return;
        }

        HGDIOBJ old_brush = SelectObject(hdc_, brush);
        HGDIOBJ old_pen = SelectObject(hdc_, pen);
        if (old_brush && old_brush != HGDI_ERROR && old_pen && old_pen != HGDI_ERROR) {
            (void)Rectangle(hdc_, rect.x, rect.y, static_cast<int>(r), static_cast<int>(b));
        }
        if (old_pen && old_pen != HGDI_ERROR) {
            (void)SelectObject(hdc_, old_pen);
        }
        if (old_brush && old_brush != HGDI_ERROR) {
            (void)SelectObject(hdc_, old_brush);
        }
        DeleteObject(pen);
        DeleteObject(brush);
    }

    void draw_text(const ShelfRect& rect, const std::string& text, std::uint32_t color_rgb, bool is_badge) override {
        if (!hdc_ || !rect.in_safe_domain() || text.empty() || text.size() > kMaxCandidateInputBytes) return;
        const std::int64_t r = rect.right();
        const std::int64_t b = rect.bottom();
        if (r > static_cast<std::int64_t>(INT_MAX) || b > static_cast<std::int64_t>(INT_MAX)) {
            return;
        }

        const int needed = MultiByteToWideChar(
            CP_UTF8, MB_ERR_INVALID_CHARS, text.c_str(), static_cast<int>(text.size()), nullptr, 0);
        if (needed <= 0) return;

        std::wstring wide(static_cast<std::size_t>(needed), L'\0');
        const int written = MultiByteToWideChar(
            CP_UTF8, MB_ERR_INVALID_CHARS, text.c_str(), static_cast<int>(text.size()), wide.data(), needed);
        if (written != needed) return;

        const int old_bk_mode = SetBkMode(hdc_, TRANSPARENT);
        const COLORREF old_text_color = SetTextColor(hdc_, static_cast<COLORREF>(rgb_to_colorref(color_rgb)));

        RECT rc{rect.x + 2, rect.y, static_cast<int>(r) - 2, static_cast<int>(b)};
        if (rc.right > rc.left && rc.bottom > rc.top) {
            const UINT flags = is_badge
                ? (DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX)
                : (DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
            (void)DrawTextW(hdc_, wide.c_str(), written, &rc, flags);
        }

        if (old_text_color != CLR_INVALID) {
            (void)SetTextColor(hdc_, old_text_color);
        }
        if (old_bk_mode != 0) {
            (void)SetBkMode(hdc_, old_bk_mode);
        }
    }

private:
    HDC hdc_ = nullptr;
};
#endif

} // namespace hagemi::ai_shelf_ui