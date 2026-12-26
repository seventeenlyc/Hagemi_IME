#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace hagemi::core {

struct Candidate {
    std::string text;
    std::string code;
    int score = 0;
    bool from_ai = false;
};

struct SessionState {
    std::string preedit;
    std::size_t cursor = 0;
    std::vector<Candidate> candidates;
    std::size_t page_size = 5;
    std::size_t page_index = 0;
    std::uint64_t seq = 0;
    std::uint64_t cancel_epoch = 0;
    std::string last_committed;

    std::size_t page_count() const {
        if (candidates.empty() || page_size == 0) {
            return 0;
        }
        return (candidates.size() + page_size - 1) / page_size;
    }

    std::vector<Candidate> current_page() const {
        std::vector<Candidate> page;
        if (candidates.empty() || page_size == 0) {
            return page;
        }
        const std::size_t start = page_index * page_size;
        if (start >= candidates.size()) {
            return page;
        }
        const std::size_t end = (start + page_size < candidates.size())
            ? (start + page_size)
            : candidates.size();
        for (std::size_t i = start; i < end; ++i) {
            page.push_back(candidates[i]);
        }
        return page;
    }

    void bump_seq() {
        ++seq;
    }

    void invalidate_inflight() {
        ++cancel_epoch;
        ++seq;
    }
};

} // namespace hagemi::core
