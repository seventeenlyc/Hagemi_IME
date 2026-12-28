#include "terminal_rollover.hpp"
#include <iostream>
#include <stdexcept>
using namespace hagemi::install_journal;
namespace {
void check(bool v) { if(!v) throw std::runtime_error("installer journal check failed"); }
Record initial(Operation op) {
  return {op,Direction::forward,Phase::ready,0,std::string(32,'1'),
          op==Operation::fresh?"-":std::string(64,'a'),
          op==Operation::remove?"-":std::string(64,'b')};
}
Record restarted(const Record& r) {
  const auto text=encode(r);check(bool(text));
  const auto parsed=decode(*text);check(bool(parsed)&&encode(*parsed)==text);
  return *parsed;
}
Snapshot snapshot(const Record& r) { return *expected(r.operation,r.completed); }
void verify_manual_variants(const Record& r,Snapshot before,Snapshot after,bool has_after) {
  for (auto a:{Image::absent,Image::previous,Image::incoming,Image::foreign})
    for (auto b:{Image::absent,Image::previous,Image::incoming,Image::foreign})
      for (auto c:{Image::absent,Image::previous,Image::incoming,Image::foreign})
        for (auto d:{Image::absent,Image::previous,Image::incoming,Image::foreign}) {
          Snapshot x{a,b,c,d};
          if (x!=before&&(!has_after||x!=after)) check(recover(r,x)==Recovery::manual);
        }
}
Record advance(Record r) {
  const auto before=snapshot(r);
  check(recover(r,before)==Recovery::persist_intent);
  auto pending=intent(r,before);check(bool(pending)&&legal_successor(r,*pending));r=restarted(*pending);
  const auto next=r.direction==Direction::forward?r.completed+1:r.completed-1;
  const auto after=*expected(r.operation,next);
  verify_manual_variants(r,before,after,true);
  check(recover(r,before)==(r.direction==Direction::forward?Recovery::execute_forward:Recovery::execute_reverse));
  check(pending_step(r).has_value());check(!complete(r,before));
  check(!start_rollback(r,before));
  if(r.direction==Direction::forward){
    const auto rb0=reconcile_and_start_rollback(r,before);
    const auto rb1=reconcile_and_start_rollback(r,after);
    check(rb0&&rb1&&rb0->direction==Direction::rollback&&rb1->direction==Direction::rollback);
    check(rb0->phase==Phase::ready&&rb0->completed==r.completed&&legal_successor(r,*rb0));
    check(rb1->phase==Phase::ready&&rb1->completed==r.completed+1&&legal_successor(r,*rb1));
    check(!reconcile_and_start_rollback(r,{Image::foreign,Image::foreign,Image::foreign,Image::foreign}));
    auto invalid=*rb0;invalid.completed=r.completed+2;check(!legal_successor(r,invalid));
    check(restarted(*rb1).direction==Direction::rollback);
  }
  check(recover(r,after)==Recovery::record_completion);
  check(!clear_unapplied(r,after));
  auto done=complete(r,after);check(bool(done)&&legal_successor(r,*done));return restarted(*done);
}
void independent_business_tables() {
  using I=Image;using S=Step;
  const std::array<Snapshot,3> fresh{{
    {I::absent,I::absent,I::incoming,I::absent},
    {I::incoming,I::absent,I::absent,I::absent},
    {I::incoming,I::absent,I::absent,I::incoming}}};
  const std::array<Snapshot,5> upgrade{{
    {I::previous,I::absent,I::incoming,I::previous},
    {I::previous,I::absent,I::incoming,I::absent},
    {I::absent,I::previous,I::incoming,I::absent},
    {I::incoming,I::previous,I::absent,I::absent},
    {I::incoming,I::previous,I::absent,I::incoming}}};
  const std::array<Snapshot,3> remove{{
    {I::previous,I::absent,I::absent,I::previous},
    {I::previous,I::absent,I::absent,I::absent},
    {I::absent,I::previous,I::absent,I::absent}}};
  const auto verify=[](Operation op,const auto& states,const auto& steps) {
    check(states.size()==steps.size()+1&&step_count(op)==steps.size());
    auto r=initial(op);
    for(unsigned i=0;i<states.size();++i) {
      check(expected(op,i)==states[i]);
      if(i<steps.size()) {
        auto pending=intent(r,states[i]);check(bool(pending)&&pending_step(*pending)==steps[i]);
        auto completed=complete(*pending,states[i+1]);check(bool(completed));r=*completed;
      }
    }
    auto terminal=finish(r,states.back());check(bool(terminal));
    check(!legal_successor(*terminal,r));
    auto backwards=start_rollback(r,states.back());check(bool(backwards));r=*backwards;
    for(unsigned i=static_cast<unsigned>(steps.size());i>0;--i) {
      auto pending=intent(r,states[i]);check(bool(pending)&&pending_step(*pending)==steps[i-1]);
      auto completed=complete(*pending,states[i-1]);check(bool(completed));r=*completed;
    }
    auto reverted=finish(r,states[0]);check(bool(reverted));
    check(!legal_successor(*reverted,initial(op)));
  };
  verify(Operation::fresh,fresh,std::array{S::publish_incoming,S::register_incoming});
  verify(Operation::upgrade,upgrade,std::array{S::unregister_previous,S::retire_previous,S::publish_incoming,S::register_incoming});
  verify(Operation::remove,remove,std::array{S::unregister_previous,S::retire_previous});
}
void terminal_turnover() {
  const std::string next_nonce(32,'7'), next_digest(64,'c'), foreign(64,'d');
  // Evidence and terminal digests survive the observer's local storage.
  const auto observed=[](){
    const std::string local(64,'a'),appended(64,'c');
    return DigestSnapshot{local,"-",appended,local};
  }();
  const auto retained=[](){
    auto t=initial(Operation::upgrade);t.phase=Phase::reverted;t.direction=Direction::rollback;
    return terminal_active_digest(t);
  }();
  auto old=initial(Operation::upgrade);old.phase=Phase::reverted;old.direction=Direction::rollback;
  auto newer=initial(Operation::upgrade);newer.nonce=next_nonce;newer.incoming_digest=next_digest;
  check(retained&&*retained==std::string(64,'a')&&legal_terminal_rollover(old,newer,observed));
  for(auto old_op:{Operation::fresh,Operation::upgrade,Operation::remove}){
    for(bool committed:{false,true}){
      auto terminal=initial(old_op);
      terminal.phase=committed?Phase::committed:Phase::reverted;
      terminal.direction=committed?Direction::forward:Direction::rollback;
      terminal.completed=committed?step_count(old_op):0;
      const std::string installed=committed?terminal.incoming_digest:terminal.previous_digest;
      check(terminal_active_digest(terminal)==installed);
      for(auto next_op:{Operation::fresh,Operation::upgrade,Operation::remove}){
        auto next=initial(next_op);next.nonce=next_nonce;
        if(next_op!=Operation::fresh)next.previous_digest=installed=="-"?foreign:installed;
        if(next_op!=Operation::remove)next.incoming_digest=next_digest;
        const bool compatible=(installed=="-")==(next_op==Operation::fresh);
        for(const auto active:{std::string_view("-"),std::string_view(installed),std::string_view(foreign)}){
          for(const auto registered:{std::string_view("-"),std::string_view(installed),std::string_view(foreign)}){
            for(const auto parked:{std::string_view("-"),std::string_view(foreign)}){
              for(const auto staged:{std::string_view("-"),std::string_view(next_digest),std::string_view(foreign)}){
                const DigestSnapshot evidence{std::string(active),std::string(parked),std::string(staged),std::string(registered)};
                const bool want=compatible&&active==installed&&registered==installed&&parked=="-"&&staged==next.incoming_digest;
                check(legal_terminal_rollover(terminal,next,evidence)==want);
              }
            }
          }
        }
        const DigestSnapshot evidence{installed,"-",next.incoming_digest,installed};
        check(!legal_terminal_rollover(terminal,next,std::nullopt));
        check(!legal_successor(terminal,next));
        auto bad=next;bad.nonce=terminal.nonce;check(!legal_terminal_rollover(terminal,bad,evidence));
        bad=next;bad.phase=Phase::intent;check(!legal_terminal_rollover(terminal,bad,evidence));
        bad=next;bad.completed=1;check(!legal_terminal_rollover(terminal,bad,evidence));
        auto not_terminal=terminal;not_terminal.phase=Phase::ready;
        check(!legal_terminal_rollover(not_terminal,next,evidence));
        if(compatible&&next_op!=Operation::fresh){
          bad=next;bad.previous_digest=foreign;
          check(!legal_terminal_rollover(terminal,bad,evidence));
        }
      }
    }
  }
}
void each_operation(Operation op) {
  auto r=initial(op);const auto n=step_count(op);
  verify_manual_variants(r,snapshot(r),snapshot(r),false);
  for(unsigned count=0;count<n;++count) {
    auto pending=intent(r,snapshot(r));check(bool(pending));
    auto cancelled=clear_unapplied(*pending,snapshot(r));check(bool(cancelled)&&cancelled->completed==r.completed);
    r=advance(r);
  }
  check(recover(r,snapshot(r))==Recovery::commit_ready);
  auto committed=finish(r,snapshot(r));check(bool(committed));
  auto cleaned=snapshot(*committed);cleaned.parked=cleaned.staged=Image::absent;
  check(recover(*committed,cleaned)==Recovery::done);
  check(recover(*committed,snapshot(*committed))==(cleaned==snapshot(*committed)?Recovery::done:Recovery::cleanup_ready));
  verify_manual_variants(*committed,snapshot(*committed),cleaned,true);
  check(!start_rollback(*committed,snapshot(*committed)));
  for(unsigned stop=0;stop<=n;++stop) {
    auto x=initial(op);for(unsigned i=0;i<stop;++i)x=advance(x);
    auto rollback=start_rollback(x,snapshot(x));check(bool(rollback));x=restarted(*rollback);
    while(x.completed)x=advance(x);
    check(recover(x,snapshot(x))==Recovery::rollback_complete);
    auto reverted=finish(x,snapshot(x));check(bool(reverted));
    auto clean=snapshot(*reverted);clean.parked=clean.staged=Image::absent;
    check(recover(*reverted,clean)==Recovery::done);
    verify_manual_variants(*reverted,snapshot(*reverted),clean,true);
  }
}
}
int main() {
  try {
    independent_business_tables();
    terminal_turnover();
    for(auto op:{Operation::fresh,Operation::upgrade,Operation::remove}) each_operation(op);
    auto r=initial(Operation::upgrade);
    check(legal_successor(std::nullopt,r));
    auto skipped=r;skipped.completed=1;check(!legal_successor(r,skipped));
    auto foreign=r;foreign.nonce=std::string(32,'c');check(!legal_successor(r,foreign));
    auto original=*encode(r),bad=original;
    bad.pop_back();check(!decode(bad));check(!decode(original+"x"));check(!decode(std::string(300,'x')));
    r.nonce=std::string(32,'0');check(!encode(r));check(recover(r,{Image::absent,Image::absent,Image::absent,Image::absent})==Recovery::manual);
    r=initial(Operation::upgrade);r.incoming_digest=r.previous_digest;check(!encode(r));
    r=initial(Operation::remove);r.completed=3;check(!encode(r));
    r=initial(Operation::fresh);r.phase=Phase::committed;check(!encode(r));
    r=initial(Operation::fresh);r.direction=Direction::rollback;r.phase=Phase::intent;check(!encode(r));
    r=initial(Operation::fresh);r.operation=static_cast<Operation>(99);check(!encode(r));
    std::cout<<"Installer journal model, crash/rollback boundaries and codec PASS\n";
    return 0;
  } catch(const std::exception&e) {std::cerr<<e.what()<<'\n';return 1;}
}
