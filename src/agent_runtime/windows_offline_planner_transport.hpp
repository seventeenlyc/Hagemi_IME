#pragma once
#include "offline_planner_channel.hpp"
#ifdef _WIN32
#include "ipc/worker_channel/windows_worker_channel.hpp"
namespace hagemi::agent_runtime::planner_channel {

// This class can only receive an already authenticated same-user/session
// channel. The trusted test launcher supplies the exact live process handle;
// never construct peer identity from request bytes. No product call site.
class WindowsOfflinePlannerTransport final:public IOfflinePlannerTransport {
public:
    explicit WindowsOfflinePlannerTransport(ipc::worker_channel::AuthenticatedChannel channel)
        :channel_(std::move(channel)){}
    bool transact(std::string_view request,std::string& response,
                  const std::atomic_bool& cancelled)override{
        wipe(response);
        if(!channel_||cancelled.load()||request.empty()||request.size()>kMaxFrameBytes)return false;
        using Clock=std::chrono::steady_clock;
        const auto deadline=Clock::now()+std::chrono::milliseconds(kIoBudgetMs);
        const auto remaining=[&]()->DWORD{
            const auto ms=std::chrono::duration_cast<std::chrono::milliseconds>(deadline-Clock::now()).count();
            return ms>0?static_cast<DWORD>(ms):0;
        };
        auto budget=remaining();
        if(!budget||!channel_.write(request,budget)||cancelled.load()){close();return false;}
        budget=remaining();
        if(!budget||!channel_.read(response,budget)||cancelled.load()||
           Clock::now()>=deadline||response.size()>kMaxFrameBytes){
            wipe(response);close();return false;
        }
        return true;
    }
    void close()noexcept override{channel_.close();}
private:
    ipc::worker_channel::AuthenticatedChannel channel_;
};
}
#endif
