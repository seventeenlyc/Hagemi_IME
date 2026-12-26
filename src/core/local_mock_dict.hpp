#pragma once

#include "core/session_state.hpp"

#include <algorithm>
#include <string>
#include <unordered_map>
#include <vector>

namespace hagemi::core {

// Minimal clean-room offline pinyin dictionary for Phase 1 standalone testing.
// Zero GPL-3.0 / Weasel code; designed to be swapped or backed by librime (BSD-3-Clause).
class LocalMockDict {
public:
    LocalMockDict() {
        entries_["ni"] = {
            {"你", "ni", 100, false},
            {"拟", "ni", 60, false},
            {"泥", "ni", 40, false},
        };
        entries_["hao"] = {
            {"好", "hao", 100, false},
            {"号", "hao", 75, false},
            {"豪", "hao", 50, false},
        };
        entries_["nihao"] = {
            {"你好", "nihao", 120, false},
            {"拟好", "nihao", 55, false},
        };
        entries_["shurufa"] = {
            {"输入法", "shurufa", 130, false},
            {"输入法框架", "shurufa", 80, false},
        };
        entries_["hagemi"] = {
            {"哈gemi", "hagemi", 140, false},
            {"哈吉米", "hagemi", 110, false},
        };
        entries_["ceshi"] = {
            {"测试", "ceshi", 115, false},
            {"侧视", "ceshi", 45, false},
            {"策士", "ceshi", 30, false},
        };
        entries_["a"] = {
            {"啊", "a", 100, false},
            {"阿", "a", 85, false},
            {"腌", "a", 40, false},
            {"呵", "a", 35, false},
            {"嗄", "a", 25, false},
            {"吖", "a", 20, false},
            {"锕", "a", 10, false},
        };
        entries_["ai"] = {
            {"爱", "ai", 110, false},
            {"AI", "ai", 105, false},
            {"哀", "ai", 50, false},
            {"挨", "ai", 45, false},
        };
    }

    std::vector<Candidate> lookup(const std::string& pinyin) const {
        if (pinyin.empty()) {
            return {};
        }

        std::vector<Candidate> results;
        const auto exact = entries_.find(pinyin);
        if (exact != entries_.end()) {
            results = exact->second;
        } else {
            // Prefix match fallback for partial typing (offline, deterministic).
            for (const auto& [code, list] : entries_) {
                if (code.rfind(pinyin, 0) == 0) {
                    for (const auto& cand : list) {
                        results.push_back(cand);
                    }
                }
            }
        }

        std::sort(results.begin(), results.end(),
                  [](const Candidate& lhs, const Candidate& rhs) {
                      if (lhs.score != rhs.score) {
                          return lhs.score > rhs.score;
                      }
                      return lhs.text < rhs.text;
                  });
        return results;
    }

private:
    std::unordered_map<std::string, std::vector<Candidate>> entries_;
};

} // namespace hagemi::core
