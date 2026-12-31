#include "ipc/product_worker/windows_product_launcher.hpp"
#include <string_view>
using namespace hagemi::ipc::product_worker;
int main(int argc, char** argv) {
    if (argc != 2) return 2;
    if (std::string_view(argv[1]) == "--untrusted-location")
        return !ProductImages::verify_current(ProductRole::Server) &&
            !ProductWorkerConnection::launch() ? 0 : 3;
    if (std::string_view(argv[1]) == "--abandon-child") {
        auto child=ProductWorkerConnection::launch();
        if (!child || !child->status_off()) return 8;
        // Fixture-only abrupt controller process exit; intentionally bypass
        // destructors. The child is owned by the creation-time job, and the
        // outer hosted launcher independently drains all descendants.
        ExitProcess(0);
    }
    if (std::string_view(argv[1]) != "--protected-test") return 2;
    // This test harness is copied to the fixed path only by the guarded
    // disposable runner script. It is not a production WeaselServer binary.
    if (!ProductImages::verify_current(ProductRole::Server)) return 4;
    auto connection = ProductWorkerConnection::launch();
    if (!connection || !connection->status_off() || !connection->revoke() ||
        !connection->status_off() || !connection->stop()) return 5;
    // A stopped channel must never be reused.
    if (connection->status_off()) return 6;
    auto next = ProductWorkerConnection::launch();
    if (!next || !next->status_off() || !next->stop()) return 7;
    return 0;
}
