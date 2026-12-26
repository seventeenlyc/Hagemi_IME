#pragma once

#include <cstdint>
#include <sstream>
#include <string>
#include <vector>

namespace hagemi::ipc {

enum class MessageType {
    SuggestRequest,
    SuggestResponse,
    CancelRequest,
    HealthPing,
};

struct SuggestFrameRequest {
    std::string request_id;
    std::uint64_t seq = 0;
    std::uint64_t cancel_epoch = 0;
    std::uint32_t timeout_ms = 120;
    std::string preedit;
    std::string context_tail;
    bool sensitive_input = false;
    bool cancelled = false;

    std::string to_json_line() const {
        std::ostringstream oss;
        oss << "{\"type\":\"suggest_request\""
            << ",\"request_id\":\"" << escape_json(request_id) << "\""
            << ",\"seq\":" << seq
            << ",\"cancel_epoch\":" << cancel_epoch
            << ",\"timeout_ms\":" << timeout_ms
            << ",\"preedit\":\"" << escape_json(preedit) << "\""
            << ",\"context_tail\":\"" << escape_json(context_tail) << "\""
            << ",\"sensitive_input\":" << (sensitive_input ? "true" : "false")
            << ",\"cancelled\":" << (cancelled ? "true" : "false")
            << "}";
        return oss.str();
    }

    static std::string escape_json(const std::string& input) {
        std::string out;
        out.reserve(input.size());
        for (char c : input) {
            switch (c) {
                case '\"': out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\n': out += "\\n"; break;
                case '\r': out += "\\r"; break;
                case '\t': out += "\\t"; break;
                default:
                    if (static_cast<unsigned char>(c) < 0x20) {
                        constexpr char hex[] = "0123456789abcdef";
                        const auto v = static_cast<unsigned char>(c);
                        out += "\\u00";
                        out += hex[v >> 4];
                        out += hex[v & 15];
                    } else {
                        out += c;
                    }
                    break;
            }
        }
        return out;
    }
};

struct SuggestFrameResponse {
    std::string request_id;
    std::uint64_t seq = 0;
    std::uint64_t cancel_epoch = 0;
    bool timed_out = false;
    bool worker_unavailable = false;
    std::vector<std::string> suggestions;
};

struct CancelFrame {
    std::string request_id;
    std::uint64_t up_to_seq = 0;
    std::uint64_t cancel_epoch = 0;

    std::string to_json_line() const {
        std::ostringstream oss;
        oss << "{\"type\":\"cancel\""
            << ",\"request_id\":\"" << SuggestFrameRequest::escape_json(request_id) << "\""
            << ",\"up_to_seq\":" << up_to_seq
            << ",\"cancel_epoch\":" << cancel_epoch
            << "}";
        return oss.str();
    }
};

} // namespace hagemi::ipc
