#pragma once
#include "association_wire.hpp"

namespace hagemi::ipc::product_association {
enum class DispatchStatus { Reply, Disabled, InvalidRequest, Stale, Cancelled, WorkerRejected };

// Deliberately offline-only composition of the strict frames with the real
// Worker authority/runtime. A future protected transport must authenticate
// its peer and establish genuine trusted focus and permission independently.
// The production pipe has no call site for this dispatcher. Only the
// isolated driver explicitly opts in and injects an offline transport.
class OfflineAssociationDispatcher {
public:
    explicit OfflineAssociationDispatcher(ai::ProviderWorkerSession& worker,
                                          bool isolated_fixture_enabled=false)
        :worker_(worker),fixture_enabled_(isolated_fixture_enabled){}
    OfflineAssociationDispatcher(const OfflineAssociationDispatcher&)=delete;
    OfflineAssociationDispatcher& operator=(const OfflineAssociationDispatcher&)=delete;
    DispatchStatus dispatch(SuggestionRole role,std::string_view framed,const ph::CancelToken& cancel,
                            std::string& reply)noexcept{
        ph::wipe_string(reply);
        if(!fixture_enabled_||role!=SuggestionRole::AuthorizedSuggestion)return DispatchStatus::Disabled;
        if(cancel.is_cancelled())return DispatchStatus::Cancelled;
        Request r;
        struct WipeRequest {Request& req;~WipeRequest(){ph::wipe_string(req.pinyin);}} wipe{r};
        if(!decode_request(role,framed,r))return DispatchStatus::InvalidRequest;
        try{
            const auto view=worker_.current_view();
            if(!view.enabled||!same_authority(view.stamp,r.stamp))return DispatchStatus::Stale;
            auto result=worker_.execute(r,cancel);
            struct WipeResult {
                pr::RuntimeResult& r;
                ~WipeResult(){detail::wipe_candidates(r.candidates);}
            } wipe_result{result};
            if(cancel.is_cancelled())return DispatchStatus::Cancelled;
            const auto now=pr::detail::steady_now_ms();
            if(!result.ok)return DispatchStatus::WorkerRejected;
            if(!worker_.can_display_result(result,now))return DispatchStatus::Stale;
            if(!encode_reply(r,result,now,reply))return DispatchStatus::WorkerRejected;
            if(cancel.is_cancelled()){
                ph::wipe_string(reply);return DispatchStatus::Cancelled;
            }
            // Recheck after serialization as well as before the provider
            // call. The server must still check its own exact current stamp.
            if(!worker_.can_display_result(result,pr::detail::steady_now_ms())){
                ph::wipe_string(reply);return DispatchStatus::Stale;
            }
            return DispatchStatus::Reply;
        }catch(...){ph::wipe_string(reply);return DispatchStatus::WorkerRejected;}
    }
private:
    ai::ProviderWorkerSession& worker_;
    const bool fixture_enabled_;
};
} // namespace hagemi::ipc::product_association
