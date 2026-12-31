#include "ipc/product_worker/windows_product_backend.hpp"
#include <chrono>
#include <thread>
#include <iostream>
#include <string_view>
using namespace hagemi::ipc::product_worker;
int main(int argc, char** argv) {
    if (argc != 2) return 2;
    if (std::string_view(argv[1]) == "--untrusted-location") {
        if (ProductImages::verify_current(ProductRole::Server) ||
            ProductWorkerConnection::launch()) return 3;
        ProductWorkerBackend rejected;
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
        while(rejected.state()==BackendState::Starting && std::chrono::steady_clock::now()<deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        if(rejected.state()!=BackendState::Faulted || !rejected.launch_refused() ||
           rejected.off_proofs()!=0 || rejected.request_revoke()!=0) return 14;
        // Fault is terminal, not a retry; wait beyond a heartbeat interval.
        std::this_thread::sleep_for(std::chrono::milliseconds(650));
        if(rejected.state()!=BackendState::Faulted || rejected.off_proofs()!=0 ||
           rejected.acknowledged_revoke()!=0) return 15;
        return 0;
    }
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
    // Real protected production Worker, held alive by backend heartbeat
    // longer than the native endpoint's five-second idle-read timeout.
    ProductWorkerBackend backend;
    auto wait_for=[&](auto predicate,std::chrono::milliseconds budget) {
        const auto deadline=std::chrono::steady_clock::now()+budget;
        while(!predicate() && backend.state()!=BackendState::Faulted &&
              std::chrono::steady_clock::now()<deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        return predicate();
    };
    if(!wait_for([&]{return backend.state()==BackendState::LastOffProof;},std::chrono::seconds(10))) return 9;
    const auto initial=backend.off_proofs();
    const auto began=std::chrono::steady_clock::now();
    if(!wait_for([&]{return std::chrono::steady_clock::now()-began>=std::chrono::milliseconds(5600) &&
        backend.off_proofs()>initial+2;},std::chrono::seconds(12))) return 10;
    const auto request=backend.request_revoke();
    if(!request||!wait_for([&]{return backend.acknowledged_revoke()>=request;},std::chrono::seconds(4))) return 11;
    const auto second=backend.request_revoke();
    const auto third=backend.request_revoke();
    if(second!=request+1 || third!=second+1) return 16;
    backend.request_shutdown();
    if(backend.request_revoke()!=0) return 13;
    if(!wait_for([&]{return backend.state()==BackendState::Stopped;},std::chrono::seconds(6))) return 12;
    if(backend.acknowledged_revoke()!=third || backend.request_revoke()!=0) return 17;
    std::cout<<"Protected Worker backend held beyond idle timeout, queued revoke ACK and clean shutdown PASS\n";
    return 0;
}
