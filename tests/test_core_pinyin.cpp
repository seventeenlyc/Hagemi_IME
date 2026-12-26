#include "core/ime_engine.hpp"

#include <cassert>
#include <iostream>
#include <string>

int main() {
    using hagemi::core::PinyinEngine;

    PinyinEngine engine(/*page_size=*/5);

    // 1. Typing pinyin offline produces ranked candidates.
    assert(engine.handle_char('n'));
    assert(engine.handle_char('i'));
    assert(engine.state().preedit == "ni");
    assert(!engine.state().candidates.empty());
    assert(engine.state().candidates[0].text == "你");

    // 2. Typing continues to "nihao" and ranks exact phrase first.
    assert(engine.handle_char('h'));
    assert(engine.handle_char('a'));
    assert(engine.handle_char('o'));
    assert(engine.state().preedit == "nihao");
    assert(engine.state().candidates[0].text == "你好");

    // 3. Backspace invalidates in-flight epoch and updates preedit.
    const auto epoch_before = engine.state().cancel_epoch;
    assert(engine.handle_backspace());
    assert(engine.state().preedit == "niha");
    assert(engine.state().cancel_epoch > epoch_before);

    // 4. Commit candidate clears preedit and records last_committed.
    const std::string committed = engine.commit_candidate(0);
    assert(committed == "你好");
    assert(engine.state().preedit.empty());

    // 5. Paging works when candidates exceed page_size (7 candidates for "a").
    assert(engine.handle_char('a'));
    assert(engine.state().candidates.size() == 7);
    assert(engine.state().page_count() == 2);
    assert(engine.state().current_page().size() == 5);
    assert(engine.next_page());
    assert(engine.state().page_index == 1);
    assert(engine.state().current_page().size() == 2);
    assert(!engine.next_page());
    assert(engine.prev_page());
    assert(engine.state().page_index == 0);

    // 6. Cancel clears composition and bumps cancel_epoch.
    const auto cancel_epoch_before = engine.state().cancel_epoch;
    engine.cancel_composition();
    assert(engine.state().preedit.empty());
    assert(engine.state().candidates.empty());
    assert(engine.state().cancel_epoch > cancel_epoch_before);

    // 7. Stale AI suggestions are rejected; matching seq/epoch is accepted.
    assert(engine.handle_char('a'));
    assert(engine.handle_char('i'));
    const auto seq_now = engine.state().seq;
    const auto epoch_now = engine.state().cancel_epoch;
    assert(!engine.merge_ai_suggestions(seq_now - 1, epoch_now, {{"过期词", "ai", 1, true}}));
    assert(engine.merge_ai_suggestions(seq_now, epoch_now, {{"AI助手", "ai", 1, true}}));
    assert(engine.state().candidates.back().from_ai);
    assert(engine.state().candidates.back().text == "AI助手");

    std::vector<hagemi::core::Candidate> flood(1000, {"词", "ai", 0, true});
    assert(engine.merge_ai_suggestions(seq_now, epoch_now, flood));
    std::size_t ai_count = 0;
    for (const auto& c : engine.state().candidates) if (c.from_ai) ++ai_count;
    assert(ai_count == 8);
    std::cout << "test_core_pinyin: ALL ASSERTIONS PASSED\n";
    return 0;
}
