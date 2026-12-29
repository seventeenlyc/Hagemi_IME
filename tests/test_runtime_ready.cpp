#include "../src/installer_session/runtime_ready.hpp"
#include <iostream>
#include <stdexcept>
using namespace hagemi::install_journal;
namespace rr=hagemi::installer_session::runtime_ready;
static int count=0;
void check(bool yes,const char* name){if(!yes)throw std::runtime_error(name);++count;}
int main(){
  const std::string a(64,'a'),b(64,'b'),nonce(32,'1');
  const Record fresh{Operation::fresh,Direction::forward,Phase::committed,2,nonce,"-",a};
  const Record upgrade{Operation::upgrade,Direction::forward,Phase::committed,4,nonce,a,b};
  const Record reverted{Operation::upgrade,Direction::rollback,Phase::reverted,0,nonce,a,b};
  const Record removed{Operation::remove,Direction::forward,Phase::committed,2,nonce,a,"-"};
  const Record fresh_fail{Operation::fresh,Direction::rollback,Phase::reverted,0,nonce,"-",a};
  const Record working{Operation::fresh,Direction::forward,Phase::intent,0,nonce,"-",a};
  auto r=rr::desired_after_terminal(fresh,DigestSnapshot{a,"-","-",a});
  check(r.kind==rr::DesiredKind::publish&&r.record&&r.record->manifest_digest==a,"fresh committed");
  r=rr::desired_after_terminal(upgrade,DigestSnapshot{b,"-","-",b});
  check(r.kind==rr::DesiredKind::publish&&r.record&&r.record->manifest_digest==b,"upgrade committed");
  r=rr::desired_after_terminal(reverted,DigestSnapshot{a,"-","-",a});
  check(r.kind==rr::DesiredKind::publish&&r.record&&r.record->manifest_digest==a,"old restored");
  r=rr::desired_after_terminal(removed,DigestSnapshot{"-","-","-","-"});
  check(r.kind==rr::DesiredKind::absent&&!r.record,"remove terminal");
  check(rr::desired_after_terminal(fresh_fail,DigestSnapshot{"-","-","-","-"}).kind==rr::DesiredKind::absent,"rolled back fresh");
  check(rr::desired_after_terminal(working,DigestSnapshot{a,"-","-",a}).kind==rr::DesiredKind::blocked,"nonterminal");
  check(rr::desired_after_terminal(fresh,std::nullopt).kind==rr::DesiredKind::blocked,"unknown");
  check(rr::desired_after_terminal(upgrade,DigestSnapshot{a,"-","-",a}).kind==rr::DesiredKind::blocked,"stale active");
  check(rr::desired_after_terminal(upgrade,DigestSnapshot{b,"-","-",a}).kind==rr::DesiredKind::blocked,"registration differs");
  check(rr::desired_after_terminal(upgrade,DigestSnapshot{b,a,"-",b}).kind==rr::DesiredKind::blocked,"parked remains");
  check(rr::desired_after_terminal(upgrade,DigestSnapshot{b,"-",a,b}).kind==rr::DesiredKind::blocked,"staged remains");
  check(rr::desired_after_terminal(removed,DigestSnapshot{a,"-","-","-"}).kind==rr::DesiredKind::blocked,"remove still active");
  const auto bytes=rr::encode({a});
  check(bytes&&bytes->size()==rr::kSize,"canonical size");
  check(bytes&&rr::decode(*bytes)&&rr::matches(*rr::decode(*bytes),a),"roundtrip");
  check(!rr::decode(*bytes+"x"),"extra bytes");
  check(!rr::decode(bytes->substr(0,bytes->size()-1)),"truncated");
  check(!rr::decode("HAGEMI-RUNTIME-READY-2\n"+a+"\n"),"unsupported version");
  check(!rr::encode({std::string(64,'0')}),"zero digest");
  check(!rr::encode({std::string(64,'A')}),"upper digest");
  check(!rr::matches({a},b),"wrong generation");
  using S=rr::ReadState;using I=rr::Invalidation;
  check(rr::before_mutation({S::absent,std::nullopt},a)==I::already_absent,"verified missing");
  check(rr::before_mutation({S::absent,std::nullopt},"-")==I::already_absent,"fresh missing");
  check(rr::before_mutation({S::present,rr::Ready{a}},a)==I::remove_matching,"remove old readiness");
  check(rr::before_mutation({S::present,rr::Ready{b}},a)==I::blocked,"foreign record");
  check(rr::before_mutation({S::present,rr::Ready{a}},"-")==I::blocked,"orphan readiness");
  check(rr::before_mutation({S::blocked,std::nullopt},a)==I::blocked,"read blocked");
  check(rr::before_mutation({S::absent,std::nullopt},std::nullopt)==I::blocked,"unknown active");
  check(rr::before_mutation({S::absent,rr::Ready{a}},a)==I::blocked,"contradictory response");
  std::cout<<"runtime readiness contract "<<count<<"/"<<count<<" PASS\n";
}
