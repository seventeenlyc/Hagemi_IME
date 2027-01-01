#pragma once

#include "agent_host_adapter.hpp"
#include "settings_control/settings_control.hpp"
#include <chrono>
#include <condition_variable>
#include <limits>
#include <thread>
#include <optional>

namespace hagemi::ai_backend { class OfflineAgentVoiceOwner; }

namespace hagemi::agent_runtime {

enum class AgentSettingsStatus { Applied, Disabled, Rejected, ClockFault };
// Manual tick remains for deterministic fixtures. The independent mode owns
// a joined timer, not the UI or planner thread.
enum class AgentExpiryMode { ManualFixtureTick, IndependentBackendTimer };

// Explicit in-process offline fixture. The existing 11-field settings schema
// has no dedicated Agent switch. Master AI permission alone never enables a
// real planner: caller must opt into this isolated fixture and furnish a
// synthetic callback, then each trusted host gesture still passes the
// normal focus, selection and one-use consent gates. No credentials or
// system paths are discovered, no settings writes or production call site.
class SettingsBoundOfflineAgent final {
    class CheckedClock final:public ac::IClock {
    public:
        explicit CheckedClock(const ac::IClock& source):source_(source){}
        std::uint64_t now_ms()const noexcept override{
            std::lock_guard<std::mutex> lock(mutex_);
            if(failed_)return 0;
            const auto now=source_.now_ms();
            if(!now||now<last_){failed_=true;return 0;}
            last_=now;return now;
        }
    private:
        const ac::IClock& source_;
        mutable std::mutex mutex_;
        mutable bool failed_=false;
        mutable std::uint64_t last_=0;
    };
    class NoCredentials final:public config_store::IConfigStatusQuery {
    public:
        config_store::ConfigStatusResult query_status(const config_store::ConfigKey&)const override{
            return {config_store::StoreStatus::Unsupported,false,0};
        }
    };
public:
    static constexpr std::uint64_t kMaxSettingsTtlMs=10000;
    SettingsBoundOfflineAgent(const ac::IClock& clock,app_settings::AppSettingsStore& isolated_store,
                              AsyncLocalAgent::Exchange synthetic={},bool isolated_fixture_enabled=false,
                              AgentExpiryMode expiry=AgentExpiryMode::ManualFixtureTick)
        :clock_(clock),store_(isolated_store),
         enabled_(isolated_fixture_enabled&&static_cast<bool>(synthetic)),
         host_(clock_,enabled_?std::move(synthetic):AsyncLocalAgent::Exchange{}) {
        if(enabled_&&expiry==AgentExpiryMode::IndependentBackendTimer)
            timer_=std::thread([this]{run_timer();});
    }
    ~SettingsBoundOfflineAgent(){
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_=true;
            deny_locked();
        }
        wake_.notify_all();
        if(timer_.joinable())timer_.join();
        // The host joins its planner after the timer can no longer reach it.
    }
    SettingsBoundOfflineAgent(const ac::IClock&&,app_settings::AppSettingsStore&,
                              AsyncLocalAgent::Exchange={},bool=false,
                              AgentExpiryMode=AgentExpiryMode::ManualFixtureTick)=delete;
    SettingsBoundOfflineAgent(const SettingsBoundOfflineAgent&)=delete;
    SettingsBoundOfflineAgent& operator=(const SettingsBoundOfflineAgent&)=delete;

    // Caller owns the private fixture store and clock, which outlive the
    // joined host. All calls serialized here; no UI/key thread may reload or
    // run destruction. Actual read-only generation is local to ControlSession.
    AgentSettingsStatus reload(std::uint64_t ttl_ms){
        std::lock_guard<std::mutex> lock(mutex_);
        deny_locked(); // cancel and retire old preview before any file read
        if(!enabled_)return AgentSettingsStatus::Disabled;
        const auto start=clock_.now_ms();
        if(!start)return AgentSettingsStatus::ClockFault;
        if(!ttl_ms||ttl_ms>kMaxSettingsTtlMs||ttl_ms>(std::numeric_limits<std::uint64_t>::max)()-start)
            return AgentSettingsStatus::Rejected;
        try{
            settings_control::Snapshot snapshot;
            if(!control_){control_.emplace(store_,credentials_);snapshot=control_->snapshot();}
            else snapshot=control_->reload();
            return publish_locked(snapshot,start+ttl_ms);
        }catch(...){deny_locked();return AgentSettingsStatus::Rejected;}
    }

    void revoke(){std::lock_guard<std::mutex> lock(mutex_);deny_locked();}
    bool settings_current(){std::lock_guard<std::mutex> lock(mutex_);return current_locked();}
    PlannerTicket submit_command(const AgentHostObservation& observation,const std::string& instruction,
                                 const std::string& selection){
        std::lock_guard<std::mutex> lock(mutex_);
        (void)current_locked(); // still forward denied evidence to host watermark
        auto result=host_.submit_command(observation,instruction,selection);
        if(!current_locked())return {};
        return result;
    }
    PlannerPollResult poll(PlannerTicket ticket,const AgentHostObservation& observation){
        std::lock_guard<std::mutex> lock(mutex_);
        (void)current_locked();
        auto result=host_.poll(ticket,observation);
        if(!current_locked())return {PlannerPollStatus::Revoked,{}};
        return result;
    }
    CandidateAuthorization confirm(const AgentHostObservation& observation,PlannerTicket ticket,
                                   const ac::DisplayPlan& shown){
        std::lock_guard<std::mutex> lock(mutex_);
        (void)current_locked();
        auto result=host_.confirm(observation,ticket,shown);
        if(!current_locked())return {ac::ConsentStatus::ExecutionDisabled,{},{}};
        return result;
    }
    bool observe(const AgentHostObservation& observation){
        std::lock_guard<std::mutex> lock(mutex_);
        (void)current_locked();const auto ok=host_.observe(observation);
        return current_locked()&&ok;
    }
    void invalidate(std::uint64_t sequence){
        std::lock_guard<std::mutex> lock(mutex_);host_.invalidate(sequence);
    }
    // Drain status is not a settings/focus grant. In particular the test
    // may observe worker dequeue completion without revoking via host poll.
    bool planner_idle(){std::lock_guard<std::mutex> lock(mutex_);return host_.planner_idle();}
    bool tick(){
        std::lock_guard<std::mutex> lock(mutex_);
        if(!current_locked())return false;
        const auto ok=host_.tick();return current_locked()&&ok;
    }
    bool cancel(PlannerTicket ticket){
        std::lock_guard<std::mutex> lock(mutex_);(void)current_locked();return host_.cancel(ticket);
    }

private:
    friend class hagemi::ai_backend::OfflineAgentVoiceOwner;
    // Only the aggregate owner can supply its one actual ControlSession
    // snapshot. The existing standalone fixture never accepts external data.
    AgentSettingsStatus publish_shared(const settings_control::Snapshot& snapshot,
                                       std::uint64_t deadline){
        std::lock_guard<std::mutex> lock(mutex_);
        deny_locked();
        if(!enabled_)return AgentSettingsStatus::Disabled;
        try{return publish_locked(snapshot,deadline);}
        catch(...){deny_locked();return AgentSettingsStatus::Rejected;}
    }
    AgentSettingsStatus publish_locked(const settings_control::Snapshot& snapshot,
                                       std::uint64_t deadline){
        const auto after=clock_.now_ms();
        if(!after)return AgentSettingsStatus::ClockFault;
        if(!snapshot.generation||snapshot.generation<=generation_)return AgentSettingsStatus::Rejected;
        generation_=snapshot.generation;
        if(!snapshot.ok||snapshot.fallback||snapshot.error!=app_settings::SettingsStatus::Ok||
           app_settings::validate_settings(snapshot.settings)!=app_settings::SettingsStatus::Ok||
           after>=deadline||deadline-after>kMaxSettingsTtlMs)return AgentSettingsStatus::Rejected;
        if(!snapshot.settings.ai_features_enabled)return AgentSettingsStatus::Disabled;
        if(!host_.enable_until(deadline))return clock_.now_ms()?AgentSettingsStatus::Rejected:AgentSettingsStatus::ClockFault;
        deadline_=deadline;
        wake_.notify_one();
        return AgentSettingsStatus::Applied;
    }
    void run_timer() noexcept {
        // Wait without sampling when there is no settings lease. With a lease,
        // run the same serialized expiry path even during a blocked planner.
        // Nominal 25ms cadence, not a hard real-time/callback interrupt bound.
        std::unique_lock<std::mutex> lock(mutex_);
        while(!stopping_){
            wake_.wait(lock,[this]{return stopping_||deadline_!=0;});
            if(stopping_)break;
            if(wake_.wait_for(lock,std::chrono::milliseconds(25),[this]{return stopping_;}))break;
            if(!deadline_)continue;
            try {
                if(current_locked()){
                    (void)host_.tick();
                    (void)current_locked();
                }
            }catch(...){
                // Do not allow a failed timer sample to leave a grant alive.
                deny_locked();
            }
        }
    }
    void deny_locked(){deadline_=0;host_.set_enabled(false);}
    bool current_locked(){
        const auto now=clock_.now_ms();
        if(!enabled_||!deadline_||!now||now>=deadline_){deny_locked();return false;}
        return true;
    }
    CheckedClock clock_;
    app_settings::AppSettingsStore& store_;
    NoCredentials credentials_;
    std::optional<settings_control::ControlSession> control_;
    const bool enabled_;
    AgentHostAdapter host_;
    std::mutex mutex_;
    std::uint64_t deadline_=0,generation_=0;
    std::condition_variable wake_;
    bool stopping_=false;
    std::thread timer_; // last member; starts only after all state exists
};

} // namespace hagemi::agent_runtime
