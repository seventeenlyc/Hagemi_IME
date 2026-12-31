#include "host_selection_lease.hpp"
#include <cstdlib>
#include <iostream>
namespace pa=hagemi::ipc::product_association;
using namespace pa;
#define REQUIRE(x) do { if(!(x)){std::cerr<<"selection fixture failed at "<<__LINE__<<"\n";std::abort();} } while(false)

int main() {
    Request req{{1,2,3},4,5,6,"synthetic-selection","ai"};
    // A real strict Worker reply frame, with only synthetic safe candidates.
    const std::string frame="HAGEMI-ASSOC/1 R 1 2 3 4 5 6 synthetic-selection 50 2 616c706861 62657461";
    HostSelectionAuthority current{req.stamp,4,5,6,req.request_id,true};
    std::string text;
    std::vector<std::string> rows;
    HostSelectionLease good(req,100,200);
    REQUIRE(good.receive(frame,current,101));
    auto display=good.visible(current,101,rows);
    REQUIRE(display && rows.size()==2 && rows[1]=="beta");
    REQUIRE(!good.select(*display,1,false,current,102)); // no explicit AI action
    REQUIRE(!good.select(*display,2,true,current,102));
    auto ticket=good.select(*display,1,true,current,102);
    REQUIRE(ticket);
    REQUIRE(!good.select(*display,0,true,current,102)); // one selection
    REQUIRE(!good.visible(current,102,rows)&&rows.empty());
    REQUIRE(good.consume(*ticket,current,103,text)&&text=="beta");
    REQUIRE(!good.consume(*ticket,current,104,text)&&text.empty());
    // Identity token cannot be reused on any other lease, even same binding.
    HostSelectionLease other(req,100,200);
    REQUIRE(other.receive(frame,current,101));
    REQUIRE(!other.select(*display,0,true,current,102)); // stale display event
    auto d=other.visible(current,102,rows); REQUIRE(d);
    auto other_ticket=other.select(*d,0,true,current,102);
    REQUIRE(other_ticket);
    REQUIRE(!other.consume(*ticket,current,103,text)&&text.empty());
    REQUIRE(!other.consume(*other_ticket,current,104,text));
    // Every changed authority between selection and actual edit denies.
    for(int change=0; change<8; ++change) {
        HostSelectionLease lease(req,100,200);
        REQUIRE(lease.receive(frame,current,101));
        auto d=lease.visible(current,101,rows); REQUIRE(d);
        auto t=lease.select(*d,0,true,current,102); REQUIRE(t);
        auto wrong=current;
        switch(change){
            case 0: ++wrong.stamp.instance_id; break;
            case 1: ++wrong.stamp.config_generation; break;
            case 2: ++wrong.stamp.context_generation; break;
            case 3: ++wrong.session; break;
            case 4: ++wrong.revision; break;
            case 5: ++wrong.sequence; break;
            case 6: wrong.request_id="other"; break;
            case 7: wrong.focus_and_permission=false; break;
        }
        REQUIRE(!lease.consume(*t,wrong,103,text)&&text.empty());
        REQUIRE(!lease.consume(*t,current,104,text)); // cannot resurrect
    }
    HostSelectionLease expired(req,100,200);
    REQUIRE(expired.receive(frame,current,101));
    d=expired.visible(current,101,rows); REQUIRE(d);
    auto t=expired.select(*d,0,true,current,149); REQUIRE(t);
    REQUIRE(!expired.consume(*t,current,150,text)); // start+TTL, not receipt+TTL
    HostSelectionLease rollback(req,100,200);
    REQUIRE(rollback.receive(frame,current,101));
    d=rollback.visible(current,101,rows); REQUIRE(d);
    t=rollback.select(*d,0,true,current,105); REQUIRE(t);
    REQUIRE(!rollback.consume(*t,current,104,text));
    REQUIRE(!rollback.consume(*t,current,106,text));
    HostSelectionLease revoked(req,100,200);
    REQUIRE(revoked.receive(frame,current,101));
    d=revoked.visible(current,101,rows); REQUIRE(d);
    t=revoked.select(*d,0,true,current,102); REQUIRE(t);
    revoked.cancel();
    REQUIRE(!revoked.consume(*t,current,103,text));
    HostSelectionLease replay(req,100,200);
    REQUIRE(replay.receive(frame,current,101));
    REQUIRE(!replay.receive(frame,current,102)); // duplicate fails closed
    REQUIRE(!replay.visible(current,102,rows));
    HostSelectionLease empty(req,100,200);
    REQUIRE(!empty.receive("HAGEMI-ASSOC/1 R 1 2 3 4 5 6 synthetic-selection 50 0",current,101));
    REQUIRE(!empty.select(*display,0,true,current,102));
    HostSelectionLease malformed(req,100,200);
    REQUIRE(!malformed.receive("not a response",current,101));
    REQUIRE(!malformed.receive(frame,current,102));
    std::cout<<"Exact binding, explicit gesture, unique one-use selection lease PASS\n";
}
