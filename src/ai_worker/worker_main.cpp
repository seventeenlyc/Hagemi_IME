// Local, offline mock worker. It deliberately understands only a bounded ASCII
// pinyin request and cannot read arbitrary application context or credentials.
#include "ai_worker/mock_provider.hpp"
#ifdef HAGEMI_WORKER_PROVIDER_FIXTURE
#include "ai_worker/provider_runtime_fixture.hpp"
#endif
#include <algorithm>
#include <iostream>
#include <sstream>
#include <string>
#include <cstdint>
#include <charconv>
#include <string_view>

namespace {
constexpr std::size_t max_line = 256;
bool token_ok(const std::string& s, std::size_t max) {
    return !s.empty() && s.size() <= max && std::all_of(s.begin(), s.end(), [](unsigned char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
    });
}
bool parse_u64(const std::string& token, std::uint64_t& value) {
    if (token.empty() || token.size() > 20 ||
        !std::all_of(token.begin(), token.end(), [](char c) { return c >= '0' && c <= '9'; })) return false;
    const auto out = std::from_chars(token.data(), token.data() + token.size(), value);
    return out.ec == std::errc{} && out.ptr == token.data() + token.size();
}
std::string hex_bytes(const std::string& text) {
    constexpr char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(text.size() * 2);
    for (unsigned char c : text) { out += hex[c >> 4]; out += hex[c & 15]; }
    return out;
}
void handle(const std::string& line, hagemi::ai::MockProvider& provider, bool& fixture_used) {
    std::istringstream in(line);
    std::string verb, id, seq_text, epoch_text, classification, preedit, extra;
    std::uint64_t seq = 0, epoch = 0;
    #ifdef HAGEMI_WORKER_PROVIDER_FIXTURE
    if (line == "PROVIDER_FIXTURE") { std::cout << "OFFLINE_REAL_WIRE_FIXTURE_V1\n" << std::flush; return; }
    (void)provider;
#else
    (void)fixture_used;
#endif
    if (line == "PING") { std::cout << "PONG\n" << std::flush; return; }
    if (!(in >> verb >> id >> seq_text >> epoch_text >> classification >> preedit) ||
        in >> extra || verb != "S" || !token_ok(id, 64) ||
        !parse_u64(seq_text, seq) || !parse_u64(epoch_text, epoch) ||
        !token_ok(preedit, 64)) {
        std::cout << "ERR\n" << std::flush; return;
    }
    if (classification != "public") {
        // Never echo supplied payload on a privacy rejection.
        std::cout << "BLOCKED " << id << " " << seq << " " << epoch << "\n" << std::flush; return;
    }
#ifdef HAGEMI_WORKER_PROVIDER_FIXTURE
    if (fixture_used || seq == 0 || epoch == 0 ||
        !hagemi::provider_wire::is_valid_ascii_pinyin(preedit)) {
        std::cout << "ERR\n" << std::flush; return;
    }
    fixture_used = true; // native client launches one child per request
    std::vector<std::string> candidates;
    try { candidates = hagemi::ai::fixture::suggest(id, seq, epoch, preedit); }
    catch (...) { std::cout << "ERR\n" << std::flush; return; }
#else
    hagemi::ai::SuggestRequest req{id, seq, preedit, "", {false, false, false, true}, {}};
    const auto candidates = provider.suggest(req).candidates;
#endif
    std::cout << "OK " << id << " " << seq << " " << epoch << " " << candidates.size();
    for (const auto& candidate : candidates) std::cout << "\t" << hex_bytes(candidate);
    std::cout << "\n" << std::flush;
}
}
int main() {
    hagemi::ai::MockProvider provider;
    std::string line;
    bool overflow = false;
    bool fixture_used = false;
    for (char ch; std::cin.get(ch);) {
        if (ch == '\n') {
            if (overflow) std::cout << "ERR\n" << std::flush;
            else {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                handle(line, provider, fixture_used);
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
