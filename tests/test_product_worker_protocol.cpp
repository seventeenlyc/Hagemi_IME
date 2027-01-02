#include "ipc/product_worker/worker_protocol.hpp"
#include "ipc/product_worker/normal_lifecycle_policy.hpp"
#include "ipc/product_worker/product_worker_backend_owner.hpp"
#include <iostream>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <thread>

using namespace hagemi::ipc::product_worker;
namespace {
using namespace std::chrono_literals;
// The actual joined owner, with its real queue/mutex/worker loop, runs this
// test-only transport. A bounded barrier holds precisely the response, not
// a timing-dependent assumption about when the owner sampled the ticket.
struct ManualClock {
    using time_point=std::chrono::steady_clock::time_point;
    static inline std::atomic<long long> ms{0};
    static time_point now() noexcept { return time_point{}+std::chrono::milliseconds(ms.load()); }
};
struct ControlledConnection {
    static inline std::mutex mutex;
    static inline std::condition_variable cv;
    static inline unsigned entered=0,released=0,held_status=0,status_entered=0;
    static inline bool fail_status=false,fail_query=false;
    static void reset() {
        std::lock_guard<std::mutex> lock(mutex);
        entered=released=held_status=status_entered=0;fail_status=fail_query=false;ManualClock::ms=0;
    }
    static std::optional<ControlledConnection> launch() { return ControlledConnection{}; }
    std::optional<SettingsIntent> settings_intent() {
        std::unique_lock<std::mutex> lock(mutex);
        const auto n=++entered;
        cv.notify_all();
        if(!cv.wait_for(lock,5s,[&]{return released>=n;}))return std::nullopt;
        if(fail_query)return std::nullopt;
        return n%2 ? SettingsIntent::Requested : SettingsIntent::Disabled;
    }
    static bool wait_read(unsigned n) {
        std::unique_lock<std::mutex> lock(mutex);
        return cv.wait_for(lock,5s,[&]{return entered>=n;});
    }
    static void release(unsigned n,bool bad_status=false,bool bad_query=false,bool hold_off=false) {
        std::lock_guard<std::mutex> lock(mutex);
        fail_status=bad_status;fail_query=bad_query;
        if(hold_off)held_status=n;
        released=n;cv.notify_all();
    }
    static bool wait_off(unsigned n) {
        std::unique_lock<std::mutex> lock(mutex);
        return cv.wait_for(lock,5s,[&]{return status_entered==n;});
    }
    static void release_off() {
        std::lock_guard<std::mutex> lock(mutex);
        held_status=0;cv.notify_all();
    }
    bool status_off() {
        std::unique_lock<std::mutex> lock(mutex);
        if(held_status&&held_status==entered) {
            status_entered=entered;cv.notify_all();
            if(!cv.wait_for(lock,5s,[]{return held_status==0;}))return false;
        }
        return !fail_status;
    }
    bool revoke() { return true; }
    bool stop() { return true; }
};
template<class Predicate>
bool eventually(Predicate predicate) {
    const auto until=std::chrono::steady_clock::now()+5s;
    do {
        if(predicate())return true;
        std::this_thread::sleep_for(1ms);
    }while(std::chrono::steady_clock::now()<until);
    return false;
}
using Owner=ProductWorkerBackendOwner<ControlledConnection,ManualClock>;
#define VERIFY(condition) do { if(!(condition)) { std::cerr << "owner regression line " << __LINE__ << "\n";return false; } }while(false)
bool owner_regression() {
    ControlledConnection::reset();
    {
        Owner owner;
        VERIFY(eventually([&]{return owner.state()==BackendState::LastOffProof;}));
        const auto first=owner.request_intent_refresh();
        VERIFY(first&&ControlledConnection::wait_read(1));
        const auto second=owner.request_intent_refresh();
        VERIFY(second>first&&!owner.intent_observation(first));
        ControlledConnection::release(1);
        VERIFY(ControlledConnection::wait_read(2));
        // First read and its subsequent OFF proof completed before the
        // second read entered. The obsolete reply must not be published.
        VERIFY(!owner.intent_observation(first)&&!owner.intent_observation(second));
        ControlledConnection::release(2,false,false,true);
        VERIFY(ControlledConnection::wait_off(2));
        VERIFY(!owner.intent_observation(second)); // intent alone is not OFF proof
        ControlledConnection::release_off();
        VERIFY(eventually([&]{return owner.intent_observation(second)==SettingsIntent::Disabled;}));
        const auto third=owner.request_intent_refresh();
        VERIFY(third>second&&ControlledConnection::wait_read(3));
        VERIFY(!owner.intent_observation(second));
        const auto rev=owner.request_revoke();
        VERIFY(rev);
        ControlledConnection::release(3);
        VERIFY(eventually([&]{return owner.acknowledged_revoke()==rev;}));
        VERIFY(!owner.intent_observation(third));
        // Advance the injected monotonic clock while the actual query is
        // outstanding: freshness is measured from before read, not receipt.
        const auto fourth=owner.request_intent_refresh();
        VERIFY(fourth>third&&ControlledConnection::wait_read(4));
        ManualClock::ms=2000;
        const auto before=owner.off_proofs();
        ControlledConnection::release(4);
        VERIFY(eventually([&]{return owner.off_proofs()>before+1;}));
        VERIFY(!owner.intent_observation(fourth));
        const auto fifth=owner.request_intent_refresh();
        VERIFY(fifth>fourth&&ControlledConnection::wait_read(5));
        owner.request_shutdown();
        VERIFY(!owner.intent_observation(fifth)&&!owner.request_intent_refresh());
        ControlledConnection::release(5);
        VERIFY(eventually([&]{return owner.state()==BackendState::Stopped;}));
        VERIFY(!owner.intent_observation(fifth)&&!owner.request_revoke());
    }
    // Heartbeat fault while a previously published observation is still fresh.
    ControlledConnection::reset();
    {
        Owner owner;
        const auto ticket=owner.request_intent_refresh();
        VERIFY(ticket&&ControlledConnection::wait_read(1));
        ControlledConnection::release(1);
        VERIFY(eventually([&]{return owner.intent_observation(ticket)==SettingsIntent::Requested;}));
        ControlledConnection::release(1,true);
        VERIFY(eventually([&]{return owner.state()==BackendState::Faulted;}));
        VERIFY(!owner.intent_observation(ticket)&&!owner.request_intent_refresh());
    }
    // Terminal failures after a valid intent response and on missing response.
    for(bool bad_query:{false,true}) {
        ControlledConnection::reset();
        Owner owner;
        const auto first=owner.request_intent_refresh();
        VERIFY(first&&ControlledConnection::wait_read(1));
        ControlledConnection::release(1);
        VERIFY(eventually([&]{return owner.intent_observation(first)==SettingsIntent::Requested;}));
        const auto second=owner.request_intent_refresh();
        VERIFY(second>first&&ControlledConnection::wait_read(2));
        ControlledConnection::release(2,!bad_query,bad_query);
        VERIFY(eventually([&]{return owner.state()==BackendState::Faulted;}));
        VERIFY(!owner.intent_observation(first)&&!owner.intent_observation(second)&&
               !owner.request_intent_refresh()&&!owner.request_revoke());
    }
    return true;
}
#undef VERIFY
} // namespace

int main() {
    SettingsIntent intent=SettingsIntent::Requested;
    const auto ok =
        decode_command(PeerRole::Controller,kIntentQuery)==Command::SettingsIntent &&
        decode_command(PeerRole::SuggestionOnly,kIntentQuery)==Command::Invalid &&
        decode_command(PeerRole::Controller,"HAGEMI-WORKER/1 SETTINGS_INTENT path")==Command::Invalid &&
        decode_intent(kIntentUnavailable,intent)&&intent==SettingsIntent::Unavailable &&
        decode_intent(kIntentDisabled,intent)&&intent==SettingsIntent::Disabled &&
        decode_intent(kIntentRequested,intent)&&intent==SettingsIntent::Requested &&
        !decode_intent("HAGEMI-WORKER/1 ON",intent)&&intent==SettingsIntent::Unavailable &&
        encode_intent(SettingsIntent::Requested)==kIntentRequested &&
        decode_command(PeerRole::Controller, "HAGEMI-WORKER/1 STATUS") == Command::Status &&
        decode_command(PeerRole::Controller, "HAGEMI-WORKER/1 REVOKE") == Command::Revoke &&
        decode_command(PeerRole::Controller, "HAGEMI-WORKER/1 STOP") == Command::Stop &&
        decode_command(PeerRole::SuggestionOnly, "HAGEMI-WORKER/1 STATUS") == Command::Status &&
        decode_command(PeerRole::SuggestionOnly, "HAGEMI-WORKER/1 REVOKE") == Command::Invalid &&
        decode_command(PeerRole::SuggestionOnly, "HAGEMI-WORKER/1 STOP") == Command::Invalid &&
        decode_command(PeerRole::Controller, "SUGGEST nihao") == Command::Invalid &&
        decode_command(PeerRole::Controller, "HAGEMI-WORKER/2 STATUS") == Command::Invalid &&
        decode_command(PeerRole::Controller, std::string_view("HAGEMI-WORKER/1 STATUS\0", 23)) == Command::Invalid;
    NormalLifecyclePolicy policy;
    if (policy.observe(SettingsIntent::Unavailable) != LifecycleAction::Stop ||
        policy.observe(SettingsIntent::Disabled) != LifecycleAction::Stop ||
        policy.observe(SettingsIntent::Requested) != LifecycleAction::Start ||
        policy.observe(SettingsIntent::Requested) != LifecycleAction::Keep ||
        policy.observe(SettingsIntent::Unavailable) != LifecycleAction::Stop ||
        policy.observe(SettingsIntent::Requested) != LifecycleAction::Keep ||
        policy.observe(SettingsIntent::Disabled) != LifecycleAction::Stop ||
        policy.observe(SettingsIntent::Requested) != LifecycleAction::Start ||
        policy.observe(SettingsIntent::Requested) != LifecycleAction::Keep) return 2;
    if (!ok || !owner_regression()) return 1;
    std::cout << "Normal service OFF-only start/stop/rearm policy PASS\n";
    std::cout << "closed Worker protocol role and joined owner checks PASS\n";
}
