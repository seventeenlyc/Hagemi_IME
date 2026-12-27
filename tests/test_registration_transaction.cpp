#include "installer_registration/registration_transaction.hpp"
#include <iostream>
#include <vector>
#include <string>
#include <stdexcept>
using namespace hagemi::installer;
namespace {
void check(bool x) { if (!x) throw std::runtime_error("registration transaction check failed"); }
struct Mock final : RegistrationBackend {
  Snapshot state{Ownership::absent,Ownership::absent,Profile::absent};
  std::vector<std::string> actions;
  int calls = 0, fail = -1, inspections = 0;
  bool drift_on_second = false;
  Snapshot drift_state{Ownership::absent,Ownership::absent,Profile::absent};
  bool fail_after_effect = false, foreign_after_first = false;
  Snapshot inspect() noexcept override {
    if (++inspections == 2 && drift_on_second) state = drift_state;
    return state;
  }
  Ownership& at(Arch a) noexcept { return a == Arch::x64 ? state.x64 : state.x86; }
  bool call(Arch a,bool reg) noexcept {
    ++calls; actions.push_back(std::string(reg ? "r" : "u")+(a==Arch::x64?"64":"86"));
    bool success=calls!=fail;
    if (success || fail_after_effect) {
      at(a)=reg?Ownership::owned:Ownership::absent;
      state.profile=reg?Profile::owned:Profile::absent;
    }
    if (foreign_after_first && calls==1) state.x86=Ownership::foreign;
    return success;
  }
  bool register_owned(Arch a) noexcept override { return call(a,true); }
  bool unregister_owned(Arch a) noexcept override { return call(a,false); }
};
}
int main() {
  try {
    check(profile_views(false,false)==Profile::absent);
    check(profile_views(true,true)==Profile::owned);
    for (auto visible : {false,true}) {
      Mock partial;
      partial.state={Ownership::owned,Ownership::owned,profile_views(visible,!visible)};
      check(partial.state.profile==Profile::unknown && !partial.state.registered());
      check(transact(partial,Request::install)==Result::refused && partial.calls==0);
      check(transact(partial,Request::uninstall)==Result::refused && partial.calls==0);
    }
    Mock m;
    check(transact(m,Request::install)==Result::applied && m.state.registered());
    check((m.actions==std::vector<std::string>{"r64","r86"}));
    check(transact(m,Request::install)==Result::unchanged && m.calls==2);
    check(transact(m,Request::uninstall)==Result::applied && m.state.absent());
    check((m.actions==std::vector<std::string>{"r64","r86","u86","u64"}));
    for (bool effect : {false,true}) for (int step : {1,2}) {
      Mock f; f.fail=step; f.fail_after_effect=effect;
      check(transact(f,Request::install)==Result::failed_restored && f.state.absent());
      Mock u; u.state={Ownership::owned,Ownership::owned,Profile::owned};u.fail=step;u.fail_after_effect=effect;
      check(transact(u,Request::uninstall)==Result::failed_restored && u.state.registered());
    }
    for (auto ownership : {Ownership::foreign,Ownership::unknown,Ownership::owned}) {
      Mock f;f.state.x86=ownership;
      check(transact(f,Request::install)==Result::refused && f.calls==0);
      check(transact(f,Request::uninstall)==Result::refused && f.calls==0);
    }
    Mock concurrent_install;
    concurrent_install.drift_on_second = true;
    concurrent_install.drift_state = {Ownership::owned,Ownership::owned,Profile::owned};
    check(transact(concurrent_install,Request::install)==Result::refused &&
          concurrent_install.actions.empty() && concurrent_install.state.registered());
    Mock concurrent_uninstall;
    concurrent_uninstall.state = {Ownership::owned,Ownership::owned,Profile::owned};
    concurrent_uninstall.drift_on_second = true;
    check(transact(concurrent_uninstall,Request::uninstall)==Result::refused &&
          concurrent_uninstall.actions.empty() && concurrent_uninstall.state.absent());
    Mock race;race.foreign_after_first=true;
    check(transact(race,Request::install)==Result::failed_not_restored && race.calls==1 && race.state.x86==Ownership::foreign);
    std::cout << "registration transaction offline checks PASS\n";
  } catch (const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}
}
