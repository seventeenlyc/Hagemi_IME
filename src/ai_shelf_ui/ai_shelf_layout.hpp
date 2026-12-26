#pragma once

#include "ai_shelf_types.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <vector>

namespace hagemi::ai_shelf_ui {

namespace detail {

inline constexpr std::int32_t kSafeCoordMin = (std::numeric_limits<std::int32_t>::min)() / 4;
inline constexpr std::int32_t kSafeCoordMax = (std::numeric_limits<std::int32_t>::max)() / 4;

inline std::int32_t clamp_safe_coord(std::int32_t val) {
    return std::clamp<std::int32_t>(val, kSafeCoordMin, kSafeCoordMax);
}

// Overflow-safe DPI scaling using int64 intermediate math and int32 clamping.
inline std::int32_t scale_px_safe(std::int32_t px_at_96, std::int32_t dpi) {
    if (px_at_96 <= 0) {
        return 0;
    }
    const std::int64_t safe_dpi = std::clamp<std::int64_t>(dpi, 96, 288);
    const std::int64_t scaled = (static_cast<std::int64_t>(px_at_96) * safe_dpi + 48) / 96;
    const std::int64_t clamped = std::clamp<std::int64_t>(scaled, 0, kSafeCoordMax);
    return static_cast<std::int32_t>(clamped);
}

inline std::int32_t clamp_add_non_negative(std::int32_t a, std::int32_t b) {
    const std::int64_t sum = static_cast<std::int64_t>(a) + static_cast<std::int64_t>(b);
    return static_cast<std::int32_t>(std::clamp<std::int64_t>(sum, 0, kSafeCoordMax));
}

inline std::int32_t safe_offset_coord(std::int32_t base_clamped, std::int32_t non_neg_offset) {
    const std::int64_t sum = static_cast<std::int64_t>(base_clamped) + static_cast<std::int64_t>(non_neg_offset);
    return static_cast<std::int32_t>(std::clamp<std::int64_t>(sum, kSafeCoordMin, kSafeCoordMax));
}

} // namespace detail

// Pure deterministic AI Shelf layout engine (no OS/GUI dependency).
// Guarantees:
//   - Strict RFC-3629 UTF-8 validation (rejects malformed, truncated, overlong, surrogates, controls, bidi).
//   - Fixed trusted badges ("AI*" for mock, "AI" otherwise); ignores untrusted caller badge strings.
//   - Caps visible items to [0, 3] and inspects at most kMaxInspectedCandidates inputs.
//   - All rects share the unified safe coordinate domain [kSafeCoordMin, kSafeCoordMax] with zero int32 overflow.
//   - Returns truly hidden (visible=false, shelf_height=0, empty outer_rect & items) if < 1 FULL row fits.
inline AiShelfLayoutResult compute_ai_shelf_layout(
    const std::vector<AiShelfCandidate>& raw_candidates,
    const AiShelfConfig& config) {
    AiShelfLayoutResult result;
    result.applied_dpi = std::clamp<std::int32_t>(config.dpi, 96, 288);
    result.palette = get_shelf_palette(config.theme);

    const std::int32_t effective_max_items = std::clamp<std::int32_t>(config.max_items, 0, 3);
    if (effective_max_items == 0 || config.max_text_codepoints == 0 ||
        config.max_width_px_at_96 <= 0 || config.max_height_px_at_96 <= 0) {
        return result;
    }

    struct ValidCandidate {
        std::string text;
        std::vector<std::pair<std::size_t, std::size_t>> spans;
        bool is_mock = true;
    };

    std::vector<ValidCandidate> filtered;
    filtered.reserve(static_cast<std::size_t>(effective_max_items));
    const std::size_t inspect_limit = (std::min)(raw_candidates.size(), kMaxInspectedCandidates);
    for (std::size_t idx = 0; idx < inspect_limit; ++idx) {
        const auto& cand = raw_candidates[idx];
        std::vector<std::pair<std::size_t, std::size_t>> spans;
        if (!decode_strict_utf8(cand.text, spans)) {
            continue;
        }
        filtered.push_back({cand.text, std::move(spans), cand.is_mock});
        if (static_cast<std::int32_t>(filtered.size()) >= effective_max_items) {
            break;
        }
    }

    if (filtered.empty()) {
        return result;
    }

    const std::int32_t pad_x = detail::scale_px_safe(8, result.applied_dpi);
    const std::int32_t pad_y = detail::scale_px_safe(6, result.applied_dpi);
    const std::int32_t row_height = detail::scale_px_safe(28, result.applied_dpi);
    const std::int32_t row_gap = detail::scale_px_safe(4, result.applied_dpi);
    const std::int32_t badge_width = detail::scale_px_safe(36, result.applied_dpi);
    const std::int32_t badge_gap = detail::scale_px_safe(6, result.applied_dpi);
    const std::int32_t min_text_width = detail::scale_px_safe(16, result.applied_dpi);

    const std::int32_t max_w = detail::scale_px_safe(config.max_width_px_at_96, result.applied_dpi);
    const std::int32_t max_h = detail::scale_px_safe(config.max_height_px_at_96, result.applied_dpi);

    // Must fit at least ONE complete row with positive badge & text widths.
    const std::int64_t min_required_w = static_cast<std::int64_t>(pad_x) * 2 +
                                        static_cast<std::int64_t>(badge_width) +
                                        static_cast<std::int64_t>(badge_gap) +
                                        static_cast<std::int64_t>(min_text_width);
    const std::int64_t min_required_h = static_cast<std::int64_t>(pad_y) * 2 +
                                        static_cast<std::int64_t>(row_height);

    if (static_cast<std::int64_t>(max_w) < min_required_w ||
        static_cast<std::int64_t>(max_h) < min_required_h) {
        return result;
    }

    // Determine how many FULL rows fit inside max_h.
    std::int32_t fitting_rows = 0;
    std::int64_t content_h = static_cast<std::int64_t>(pad_y) * 2;
    for (std::size_t i = 0; i < filtered.size(); ++i) {
        const std::int64_t next_h = content_h + row_height + (fitting_rows > 0 ? row_gap : 0);
        if (next_h > static_cast<std::int64_t>(max_h)) {
            break;
        }
        content_h = next_h;
        ++fitting_rows;
    }

    if (fitting_rows == 0) {
        return result;
    }

    const std::int32_t total_height = static_cast<std::int32_t>(content_h);
    const std::int32_t inner_w = max_w - (pad_x * 2);
    const std::int32_t text_offset_x = badge_width + badge_gap;
    const std::int32_t text_w = inner_w - text_offset_x;
    if (inner_w <= 0 || text_w <= 0) {
        return result;
    }

    // Clamp origin into the safe domain FIRST, ensuring outer_rect.right()/bottom() never overflow.
    std::int32_t safe_ox = detail::clamp_safe_coord(config.origin_x);
    std::int32_t safe_oy = detail::clamp_safe_coord(config.origin_y);
    if (static_cast<std::int64_t>(safe_ox) + max_w > detail::kSafeCoordMax) {
        safe_ox = detail::kSafeCoordMax - max_w;
    }
    if (static_cast<std::int64_t>(safe_oy) + total_height > detail::kSafeCoordMax) {
        safe_oy = detail::kSafeCoordMax - total_height;
    }

    result.visible = true;
    result.shelf_height = total_height;
    result.outer_rect = {safe_ox, safe_oy, max_w, total_height};

    std::int32_t y_offset = pad_y;
    for (std::int32_t i = 0; i < fitting_rows; ++i) {
        const auto& cand = filtered[static_cast<std::size_t>(i)];

        AiShelfLayoutItem item;
        // Fixed trusted badge label; caller-supplied badge text is never trusted.
        item.badge_text = cand.is_mock ? "AI*" : "AI";
        item.display_text = truncate_utf8_spans(
            cand.text, cand.spans, std::min<std::size_t>(config.max_text_codepoints, 128), item.truncated);
        item.is_mock = cand.is_mock;

        const std::int32_t item_x = detail::safe_offset_coord(safe_ox, pad_x);
        const std::int32_t item_y = detail::safe_offset_coord(safe_oy, y_offset);
        item.item_rect = {item_x, item_y, inner_w, row_height};
        item.badge_rect = {item_x, item_y, badge_width, row_height};
        item.text_rect = {detail::safe_offset_coord(item_x, text_offset_x), item_y, text_w, row_height};

        result.items.push_back(std::move(item));
        y_offset = detail::clamp_add_non_negative(y_offset, row_height + row_gap);
    }

    return result;
}

} // namespace hagemi::ai_shelf_ui