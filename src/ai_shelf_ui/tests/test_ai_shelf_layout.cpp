#include "ai_shelf_layout.hpp"
#include "ai_shelf_renderer.hpp"
#include "ai_shelf_types.hpp"

#include <cmath>
#include <iostream>
#include <limits>
#include <string>
#include <vector>
#include <random>

// Release-safe check macro: NEVER skipped by -DNDEBUG.
#define REQUIRE(cond, msg)                                                      \
    do {                                                                        \
        if (!(cond)) {                                                          \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " -> "     \
                      << (msg) << "\n";                                         \
            return 1;                                                           \
        }                                                                       \
    } while (0)

static double relative_luminance(std::uint32_t rgb) {
    auto ch = [](std::uint32_t c) -> double {
        const double s = static_cast<double>(c) / 255.0;
        return (s <= 0.03928) ? (s / 12.92) : std::pow((s + 0.055) / 1.055, 2.4);
    };
    const double r = ch((rgb >> 16) & 0xFFu);
    const double g = ch((rgb >> 8) & 0xFFu);
    const double b = ch(rgb & 0xFFu);
    return 0.2126 * r + 0.7152 * g + 0.0722 * b;
}

static double contrast_ratio(std::uint32_t rgb1, std::uint32_t rgb2) {
    const double l1 = relative_luminance(rgb1);
    const double l2 = relative_luminance(rgb2);
    const double hi = (l1 > l2) ? l1 : l2;
    const double lo = (l1 > l2) ? l2 : l1;
    return (hi + 0.05) / (lo + 0.05);
}

static bool verify_invariants(const hagemi::ai_shelf_ui::AiShelfLayoutResult& layout) {
    if (!layout.visible) {
        return layout.shelf_height == 0 && layout.outer_rect.empty() && layout.items.empty();
    }
    if (layout.items.empty() || layout.shelf_height <= 0 || layout.outer_rect.empty()) {
        return false;
    }
    if (layout.outer_rect.right() > static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::max())) {
        return false;
    }
    if (layout.outer_rect.bottom() > static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::max())) {
        return false;
    }
    for (const auto& item : layout.items) {
        if (!layout.outer_rect.contains(item.item_rect)) return false;
        if (!item.item_rect.contains(item.badge_rect)) return false;
        if (!item.item_rect.contains(item.text_rect)) return false;
        if (item.text_rect.width <= 0 || item.text_rect.height <= 0) return false;
        if (item.badge_text != "AI" && item.badge_text != "AI*") return false;
    }
    return true;
}

int main() {
    using namespace hagemi::ai_shelf_ui;

    AiShelfConfig cfg;
    cfg.dpi = 96;

    // 1. Empty list -> hidden, zero height, zero draw commands.
    {
        const auto layout = compute_ai_shelf_layout({}, cfg);
        REQUIRE(verify_invariants(layout), "empty list invariants");
        REQUIRE(!layout.visible, "empty list must be hidden");
        RecordingDrawBackend backend;
        render_ai_shelf(layout, backend);
        REQUIRE(backend.commands.empty(), "hidden shelf must emit zero draw commands");
    }

    // 2. Tiny / narrow bounds (exact QA repro: max_height=1) -> truly hidden!
    {
        AiShelfConfig tiny_h = cfg;
        tiny_h.max_height_px_at_96 = 1;
        const auto lh = compute_ai_shelf_layout({{"你好", "AI", true}}, tiny_h);
        REQUIRE(verify_invariants(lh), "tiny height invariants");
        REQUIRE(!lh.visible && lh.shelf_height == 0 && lh.items.empty(), "max_height=1 must be truly hidden");

        AiShelfConfig tiny_w = cfg;
        tiny_w.max_width_px_at_96 = 40; // smaller than pad*2 + badge + gap + min_text
        const auto lw = compute_ai_shelf_layout({{"你好", "AI", true}}, tiny_w);
        REQUIRE(verify_invariants(lw), "tiny width invariants");
        REQUIRE(!lw.visible && lw.shelf_height == 0 && lw.items.empty(), "tiny width must be truly hidden");
    }

    // 3. Extreme positive & negative origin coordinates -> zero overflow, strict containment.
    {
        AiShelfConfig extreme_pos = cfg;
        extreme_pos.origin_x = std::numeric_limits<std::int32_t>::max();
        extreme_pos.origin_y = std::numeric_limits<std::int32_t>::max();
        const auto lp = compute_ai_shelf_layout({{"overflow_pos", "AI", true}}, extreme_pos);
        REQUIRE(lp.visible && verify_invariants(lp), "extreme positive origin invariants");

        AiShelfConfig extreme_neg = cfg;
        extreme_neg.origin_x = std::numeric_limits<std::int32_t>::min();
        extreme_neg.origin_y = std::numeric_limits<std::int32_t>::min();
        const auto ln = compute_ai_shelf_layout({{"overflow_neg", "AI", true}}, extreme_neg);
        REQUIRE(ln.visible && verify_invariants(ln), "extreme negative origin invariants");

        AiShelfConfig extreme_all = cfg;
        extreme_all.dpi = std::numeric_limits<std::int32_t>::max();
        extreme_all.origin_x = std::numeric_limits<std::int32_t>::max();
        extreme_all.origin_y = std::numeric_limits<std::int32_t>::max();
        extreme_all.max_width_px_at_96 = std::numeric_limits<std::int32_t>::max();
        extreme_all.max_height_px_at_96 = std::numeric_limits<std::int32_t>::max();
        const auto la = compute_ai_shelf_layout({{"extreme_all", "AI", true}}, extreme_all);
        REQUIRE(la.visible && la.applied_dpi == 288 && verify_invariants(la), "extreme all invariants");
    }

    // 4. Strict UTF-8 validation (exact QA repro: truncated F0 80, overlong, surrogate, control/bidi).
    {
        const std::string truncated_seq("\xF0\x80", 2);
        const std::string overlong_seq("\xC0\xAF", 2);
        const std::string surrogate_seq("\xED\xA0\x80", 3);
        const std::string ascii_ctrl("hello\nworld");
        const std::string bidi_rlm("abc\xE2\x80\xAE" "def");
        std::vector<AiShelfCandidate> bad_inputs = {
            {truncated_seq, "AI", true},
            {overlong_seq, "AI", true},
            {surrogate_seq, "AI", true},
            {ascii_ctrl, "AI", true},
            {bidi_rlm, "AI", true},
            {"   ", "AI", true},
            {std::string(kMaxCandidateInputBytes + 10, 'a'), "AI", true},
        };
        const auto lb = compute_ai_shelf_layout(bad_inputs, cfg);
        REQUIRE(!lb.visible && verify_invariants(lb), "all invalid UTF-8 / control / bidi must be rejected");
    }

    // 5. Untrusted badge spoofing native numbers is ignored; fixed trusted AI / AI* used.
    {
        std::vector<AiShelfCandidate> spoof = {
            {"第一条", "1", true},
            {"第二条", "2", false},
        };
        const auto ls = compute_ai_shelf_layout(spoof, cfg);
        REQUIRE(ls.visible && ls.items.size() == 2 && verify_invariants(ls), "spoof invariants");
        REQUIRE(ls.items[0].badge_text == "AI*", "mock badge must be fixed AI*");
        REQUIRE(ls.items[1].badge_text == "AI", "non-mock badge must be fixed AI");
    }

    // 6. Dark & Light badge contrast ratio >= 4.5:1 (WCAG AA).
    {
        const auto light = get_shelf_palette(ShelfThemeMode::Light);
        const auto dark = get_shelf_palette(ShelfThemeMode::Dark);
        REQUIRE(light.bg_rgb != dark.bg_rgb, "light/dark backgrounds must differ");
        const double cr_dark = contrast_ratio(dark.badge_bg_rgb, dark.badge_text_rgb);
        const double cr_light = contrast_ratio(light.badge_bg_rgb, light.badge_text_rgb);
        REQUIRE(cr_dark >= 4.5, "dark badge contrast must be >= 4.5:1");
        REQUIRE(cr_light >= 4.5, "light badge contrast must be >= 4.5:1");
    }

    // 7. 1 / 2 / 3 / >3 items, DPI 100%/125%/150%, UTF-8 truncation with ellipsis.
    {
        const auto l5 = compute_ai_shelf_layout(
            {{"一", "AI", true}, {"二", "AI", true}, {"三", "AI", true},
             {"四", "AI", true}, {"五", "AI", true}}, cfg);
        REQUIRE(l5.visible && l5.items.size() == 3 && verify_invariants(l5), ">3 capped at 3");

        const std::vector<AiShelfCandidate> items = {{"你好", "AI", true}, {"世界", "AI", true}};
        AiShelfConfig c100 = cfg; c100.dpi = 96;
        AiShelfConfig c125 = cfg; c125.dpi = 120;
        AiShelfConfig c150 = cfg; c150.dpi = 144;
        const auto l100 = compute_ai_shelf_layout(items, c100);
        const auto l125 = compute_ai_shelf_layout(items, c125);
        const auto l150 = compute_ai_shelf_layout(items, c150);
        REQUIRE(l125.outer_rect.width > l100.outer_rect.width && l150.outer_rect.width > l125.outer_rect.width, "DPI width scaling");
        REQUIRE(l125.shelf_height > l100.shelf_height && l150.shelf_height > l125.shelf_height, "DPI height scaling");

        AiShelfConfig trunc_cfg = cfg;
        trunc_cfg.max_text_codepoints = 5;
        const auto lt = compute_ai_shelf_layout({{"你好世界欢迎使用输入法", "AI", true}}, trunc_cfg);
        REQUIRE(lt.visible && lt.items[0].truncated && verify_invariants(lt), "truncation flag");
        REQUIRE(lt.items[0].display_text.size() >= 3 &&
                lt.items[0].display_text.substr(lt.items[0].display_text.size() - 3) == "...",
                "ellipsis suffix");
    }

    // 8. Additional QA: empty display and Unicode invisible input fail closed;
    // a forged layout cannot bypass validated coordinate/text/domain rules.
    {
        AiShelfConfig zero_text = cfg;
        zero_text.max_text_codepoints = 0;
        const auto hidden = compute_ai_shelf_layout({{"valid","AI",true}}, zero_text);
        REQUIRE(!hidden.visible && verify_invariants(hidden), "zero text cap hidden");
        const auto invis = compute_ai_shelf_layout({{"\xc2\xa0","AI",true},{"\xe2\x80\xa8","AI",true}}, cfg);
        REQUIRE(!invis.visible, "blank/nonprinting candidates hidden");
        auto forged = compute_ai_shelf_layout({{"valid","AI",true}}, cfg);
        forged.items[0].text_rect.x = std::numeric_limits<std::int32_t>::max();
        RecordingDrawBackend backend;
        render_ai_shelf(forged, backend);
        REQUIRE(backend.commands.empty(), "forged out-of-range rect rejected before drawing");
        forged = compute_ai_shelf_layout({{"valid","AI",true}}, cfg);
        forged.items[0].badge_text = "1";
        render_ai_shelf(forged, backend);
        REQUIRE(backend.commands.empty(), "forged badge rejected");
    }
    // 9. Deterministic random sweep across all signed coordinate configurations.
    {
        std::mt19937 generator(2201);
        std::uniform_int_distribution<std::int32_t> full(
            std::numeric_limits<std::int32_t>::min(), std::numeric_limits<std::int32_t>::max());
        std::uniform_int_distribution<std::int32_t> small(-100, 500);
        for (int i = 0; i < 10000; ++i) {
            AiShelfConfig t = cfg;
            t.origin_x = full(generator); t.origin_y = full(generator);
            t.dpi = i % 2 ? full(generator) : small(generator);
            t.max_width_px_at_96 = i % 2 ? full(generator) : small(generator);
            t.max_height_px_at_96 = i % 2 ? full(generator) : small(generator);
            t.max_items = small(generator);
            const auto layout = compute_ai_shelf_layout({{"甲","1",true},{"乙","2",true},{"丙","3",true}},t);
            REQUIRE(verify_invariants(layout), "randomized geometry invariants");
            if (layout.visible) {
                REQUIRE(layout.outer_rect.in_safe_domain(), "outer safe domain");
                for (const auto& row : layout.items)
                    REQUIRE(row.item_rect.in_safe_domain() && row.badge_rect.in_safe_domain() &&
                            row.text_rect.in_safe_domain() && !row.display_text.empty(), "child safe domain");
            }
        }
    }
    std::cout << "test_ai_shelf_layout: ALL CHECKS PASSED (Release-safe REQUIRE)\n";
    return 0;
}