// Local, offline mock worker. It deliberately understands only a bounded ASCII
// pinyin request and cannot read arbitrary application context or credentials.
#include "ai_worker/mock_provider.hpp"
#include <algorithm>
#include <iostream>
#include <sstream>
#include <string>
#include <cstdint>

namespace {
constexpr std::size_t max_line = 256;
bool token_ok(const std::string& s, std::size_t max) {
    return !s.empty() && s.size() <= max && std::all_of(s.begin(), s.end(), [](unsigned char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
    });
}
void handle(const std::string& line, hagemi::ai::MockProvider& provider) {
    std::istringstream in(line);
    std::string verb, id, classification, preedit, extra;
    std::uint64_t seq = 0, epoch = 0;
    if (line == "PING") { std::cout << "PONG\n" << std::flush; return; }
    if (!(in >> verb >> id >> seq >> epoch >> classification >> preedit) ||
        in >> extra || verb != "S" || !token_ok(id, 64) ||
        !token_ok(preedit, 64)) {
        std::cout << "ERR\n" << std::flush; return;
    }
    if (classification != "public") {
        // Never echo supplied payload on a privacy rejection.
        std::cout << "BLOCKED " << id << " " << seq << " " << epoch << "\n" << std::flush; return;
    }
    hagemi::ai::SuggestRequest req{id, seq, preedit, "", {false, false, false, true}, {}};
    auto result = provider.suggest(req);
    std::cout << "OK " << id << " " << seq << " " << epoch << " " << result.candidates.size();
    for (const auto& candidate : result.candidates) std::cout << "\t" << candidate;
    std::cout << "\n" << std::flush;
}
}
int main() {
    hagemi::ai::MockProvider provider;
    std::string line;
    bool overflow = false;
    for (char ch; std::cin.get(ch);) {
        if (ch == '\n') {
            if (overflow) std::cout << "ERR\n" << std::flush;
            else {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                handle(line, provider);
            }
            line.clear();
            overflow = false;
        } else if (line.size() < max_line) {
            line.push_back(ch);
        } else {
            overflow = true;
        }
    }
    return 0;
}
