#pragma once

#include "core/local_mock_dict.hpp"
#include "core/session_state.hpp"

#include <cctype>
#include <cstddef>
#include <string>
#include <utility>

namespace hagemi::core {

// Cross-platform offline PinyinEngine state machine.
// Zero network dependency; completely unaffected if the AI Worker is down or crashes.
class PinyinEngine {
public:
    explicit PinyinEngine(std::size_t page_size = 5) {
        state_.page_size = (page_size == 0) ? 5 : page_size;
    }

    bool handle_char(char ch) {
        if (!std::isalpha(static_cast<unsigned char>(ch))) {
            return false;
        }
        const char lower = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        state_.preedit.insert(state_.cursor, 1, lower);
        ++state_.cursor;
        refresh_candidates();
        state_.bump_seq();
        return true;
    }

    bool handle_backspace() {
        if (state_.preedit.empty() || state_.cursor == 0) {
            return false;
        }
        state_.preedit.erase(state_.cursor - 1, 1);
        --state_.cursor;
        refresh_candidates();
        state_.invalidate_inflight();
        return true;
    }

    void cancel_composition() {
        state_.preedit.clear();
        state_.cursor = 0;
        state_.candidates.clear();
        state_.page_index = 0;
        state_.invalidate_inflight();
    }

    bool next_page() {
        const std::size_t pages = state_.page_count();
        if (pages == 0 || state_.page_index + 1 >= pages) {
            return false;
        }
        ++state_.page_index;
        return true;
    }

    bool prev_page() {
        if (state_.page_index == 0) {
            return false;
        }
        --state_.page_index;
        return true;
    }

    // Selects a 0-based index within the current page and commits the candidate text.
    std::string commit_candidate(std::size_t index_in_page) {
        const auto page = state_.current_page();
        if (index_in_page >= page.size()) {
            return "";
        }
        std::string committed = page[index_in_page].text;
        state_.preedit.clear();
        state_.cursor = 0;
        state_.candidates.clear();
        state_.page_index = 0;
        state_.invalidate_inflight();
        return committed;
    }

    // Merges AI suggestion candidates only if the incoming seq matches the active state seq.
    bool merge_ai_suggestions(std::uint64_t response_seq,
                              std::uint64_t response_epoch,
                              const std::vector<Candidate>& ai_candidates) {
        if (response_epoch != state_.cancel_epoch || response_seq != state_.seq) {
            return false;
        }
        constexpr std::size_t max_ai = 8;
        std::size_t present = 0;
        for (const auto& cand : state_.candidates) if (cand.from_ai) ++present;
        for (const auto& cand : ai_candidates) {
            if (present >= max_ai) break;
            if (cand.text.empty() || cand.text.size() > 256) continue;
            Candidate tagged = cand;
            tagged.from_ai = true;
            state_.candidates.push_back(std::move(tagged));
            ++present;
        }
        return true;
    }

    const SessionState& state() const {
        return state_;
    }

private:
    void refresh_candidates() {
        state_.page_index = 0;
        state_.candidates = dict_.lookup(state_.preedit);
    }

    LocalMockDict dict_;
    SessionState state_;
};

} // namespace hagemi::core
