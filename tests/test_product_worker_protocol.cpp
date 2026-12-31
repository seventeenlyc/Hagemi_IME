#include "ipc/product_worker/worker_protocol.hpp"
#include <iostream>
using namespace hagemi::ipc::product_worker;
int main() {
    const auto ok =
        decode_command(PeerRole::Controller, "HAGEMI-WORKER/1 STATUS") == Command::Status &&
        decode_command(PeerRole::Controller, "HAGEMI-WORKER/1 REVOKE") == Command::Revoke &&
        decode_command(PeerRole::Controller, "HAGEMI-WORKER/1 STOP") == Command::Stop &&
        decode_command(PeerRole::SuggestionOnly, "HAGEMI-WORKER/1 STATUS") == Command::Status &&
        decode_command(PeerRole::SuggestionOnly, "HAGEMI-WORKER/1 REVOKE") == Command::Invalid &&
        decode_command(PeerRole::SuggestionOnly, "HAGEMI-WORKER/1 STOP") == Command::Invalid &&
        decode_command(PeerRole::Controller, "SUGGEST nihao") == Command::Invalid &&
        decode_command(PeerRole::Controller, "HAGEMI-WORKER/2 STATUS") == Command::Invalid &&
        decode_command(PeerRole::Controller, std::string_view("HAGEMI-WORKER/1 STATUS\0", 23)) == Command::Invalid;
    if (!ok) return 1;
    std::cout << "closed Worker protocol role checks PASS\n";
}
