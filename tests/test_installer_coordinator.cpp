#include "../src/installer_transaction/coordinator.hpp"
#include <iostream>
#include <stdexcept>

using namespace hagemi::installer_transaction;
namespace {
void check(bool c,const char* why){if(!c)throw std::runtime_error(why);}
Record initial(Operation op) {
  return {op,Direction::forward,Phase::ready,0,std::string(32,'1'),
          op==Operation::fresh?"-":std::string(64,'2'),
          op==Operation::remove?"-":std::string(64,'3')};
}
struct Model : Backend {
  std::optional<Record> record;
  Snapshot observed;
  bool write_refused=false, write_ambiguous=false, false_readback=false;
  bool apply_no_effect=false, apply_partial=false, fail_read=false, fail_observe=false;
  int effects=0,cleanups=0,writes=0;
  explicit Model(Operation op):observed(*expected(op,0)){}
  Readback read() override {
    if(fail_read)return {ReadStatus::blocked,std::nullopt};
    return {record?ReadStatus::present:ReadStatus::absent,record};
  }
  PersistStatus persist(const std::optional<Record>& p,const Record& n) override {
    ++writes;
    if(write_refused)return PersistStatus::refused;
    check(bool(p)==bool(record),"unexpected record presence");
    if(p)check(exact_record(*p,*record),"unexpected old record");
    if(!false_readback)record=n;
    return write_ambiguous?PersistStatus::ambiguous:PersistStatus::applied;
  }
  std::optional<Snapshot> observe(const Record&) override {
    if(fail_observe)return std::nullopt;
    return observed;
  }
  void apply(const Record& r,Step step) override {
    ++effects;
    check(record&&exact_record(*record,r)&&r.phase==Phase::intent,"effect without durable intent");
    check(pending_step(r)==step,"wrong effect");
    if(apply_no_effect)return;
    if(apply_partial){observed.registration=Image::foreign;return;}
    observed=*expected(r.operation,r.direction==Direction::forward?r.completed+1:r.completed-1);
  }
  void cleanup(const Record& r) override {
    ++cleanups;
    check(record&&exact_record(*record,r)&&(r.phase==Phase::committed||r.phase==Phase::reverted),"cleanup before terminal");
    observed.parked=observed.staged=Image::absent;
  }
};
void drive(Model& m) {
  for(int i=0;i<30;++i){
    const auto q=advance(m);
    if(q==TickResult::done)return;
    check(q==TickResult::progressed,"unexpected recovery");
  }
  throw std::runtime_error("bounded drive exceeded");
}
void normal(Operation op){
  Model m(op);check(begin(m,initial(op))==TickResult::progressed,"begin");
  check(begin(m,initial(op))==TickResult::blocked,"overwrote existing journal");
  drive(m);
  check(m.record->phase==Phase::committed,"not committed");
  check(m.effects==static_cast<int>(step_count(op)),"effect count");
  int effects=m.effects,cleanups=m.cleanups;
  check(advance(m)==TickResult::done&&m.effects==effects&&m.cleanups==cleanups,"terminal replay");
}
void rollback(Operation op,unsigned reached,bool after_effect) {
  Model m(op);check(begin(m,initial(op))==TickResult::progressed,"begin");
  for(unsigned i=0;i<reached;++i)for(int j=0;j<3;++j)
    check(advance(m)==TickResult::progressed,"forward triple");
  check(advance(m)==TickResult::progressed,"pending intent");
  if(after_effect)check(advance(m)==TickResult::progressed,"applied effect");
  const auto effects=m.effects;
  check(request_rollback(m)==TickResult::progressed,"atomic reconcile and rollback");
  check(m.record->direction==Direction::rollback&&m.record->phase==Phase::ready&&
        m.record->completed==reached+static_cast<unsigned>(after_effect)&&m.effects==effects,"rollback direction not durable");
  // Reconstruct the persisted record as on process restart. No second
  // rollback request is needed, and forward effects cannot resume.
  m.record=decode(*encode(*m.record));
  check(m.record&&m.record->direction==Direction::rollback,"restart lost rollback");
  drive(m);check(m.record->phase==Phase::reverted,"not reverted");
  auto start=*expected(op,0);start.staged=Image::absent;
  check(m.observed==start,"rollback snapshot");
}
void refusals(){
  Model m(Operation::fresh);
  m.false_readback=true;check(begin(m,initial(Operation::fresh))==TickResult::blocked,"missing readback accepted");
  m.false_readback=false;check(begin(m,initial(Operation::fresh))==TickResult::progressed,"begin");
  m.write_refused=true;check(advance(m)==TickResult::blocked&&m.effects==0,"refused write allowed effect");
  m.write_refused=false;m.write_ambiguous=true;
  check(advance(m)==TickResult::blocked&&m.effects==0,"ambiguous write issued effect");
  m.write_ambiguous=false;m.apply_no_effect=true;
  check(advance(m)==TickResult::no_effect&&m.effects==1,"no effect classification");
  m.apply_no_effect=false;m.fail_observe=true;
  check(advance(m)==TickResult::blocked&&m.effects==1,"missing inspection allowed effect");
  m.fail_observe=false;m.apply_partial=true;
  check(advance(m)==TickResult::blocked&&m.effects==2,"partial effect not blocked");
  check(advance(m)==TickResult::blocked&&m.effects==2,"partial effect replay");
  check(request_rollback(m)==TickResult::blocked&&m.effects==2,"partial rollback");
  m.fail_read=true;check(advance(m)==TickResult::blocked,"blocked read");
  Model rollback_model(Operation::fresh);
  check(begin(rollback_model,initial(Operation::fresh))==TickResult::progressed,"rollback begin");
  check(advance(rollback_model)==TickResult::progressed,"rollback pending");
  rollback_model.write_refused=true;
  check(request_rollback(rollback_model)==TickResult::blocked&&rollback_model.effects==0&&
        rollback_model.record->direction==Direction::forward,"refused rollback acknowledged");
  rollback_model.write_refused=false;rollback_model.write_ambiguous=true;
  check(request_rollback(rollback_model)==TickResult::blocked&&rollback_model.effects==0&&
        rollback_model.record->direction==Direction::rollback,"ambiguous durable rollback effect");
  rollback_model.write_ambiguous=false;
  drive(rollback_model);
  check(rollback_model.record->phase==Phase::reverted&&rollback_model.effects==0,"ambiguous rollback recovered forward");
}
}
int main(){
  try {
    for(auto op:{Operation::fresh,Operation::upgrade,Operation::remove}){
      normal(op);
      for(unsigned i=0;i<step_count(op);++i){rollback(op,i,false);rollback(op,i,true);}
    }
    refusals();
    std::cout<<"coordinator forward/recovery/explicit rollback and ambiguous journal guards PASS\n";
    return 0;
  }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
