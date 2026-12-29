#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define HAGEMI_RUNTIME_GATE_TEST_ONLY
#include <windows.h>
#include <objbase.h>
#include <cstdlib>
#include <iterator>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include "runtime_gate/windows_runtime_gate.hpp"
#include "runtime_gate/windows_runtime_profile.hpp"
namespace gate=hagemi::runtime_gate;
namespace fs=std::filesystem;
using gate::detail::Handle;
void check(bool ok,const char* detail){if(!ok)throw std::runtime_error(detail);}
std::wstring guid(){GUID g{};check(SUCCEEDED(CoCreateGuid(&g)),"guid");wchar_t buf[40]{};check(StringFromGUID2(g,buf,40)>0,"guid text");return buf;}
std::wstring quote(const std::wstring& s){return L"\""+s+L"\"";}
constexpr DWORD busy_code=73,unavailable_code=74;
struct Child{Handle process;DWORD pid;};
Child start(const fs::path& fixture,const wchar_t* role,const std::wstring& event=L""){
  wchar_t image[32768]{};const auto n=GetModuleFileNameW(nullptr,image,32768);check(n&&n<32768,"self image");
  auto cmd=quote(image)+L" --fixture-child "+quote(fixture.wstring())+L" "+role;
  if(!event.empty())cmd+=L" "+quote(event);
  STARTUPINFOW startup{};startup.cb=sizeof(startup);PROCESS_INFORMATION pi{};
  check(CreateProcessW(image,cmd.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&pi)!=FALSE,"spawn fixture");
  Handle thread(pi.hThread);return Child{Handle(pi.hProcess),pi.dwProcessId};
}
DWORD wait(Child& c){
  if(WaitForSingleObject(c.process.value,15000)!=WAIT_OBJECT_0){TerminateProcess(c.process.value,99);WaitForSingleObject(c.process.value,5000);throw std::runtime_error("child timeout");}
  DWORD rc=99;check(GetExitCodeProcess(c.process.value,&rc)!=FALSE,"child exit");return rc;
}
int child(int argc,wchar_t** argv){
  if(argc<4||argc>5)return 98;
  const std::wstring role=argv[3];if(role!=L"maintenance"&&role!=L"service")return 98;
  auto g=gate::Gate::open_isolated_fixture(argv[2]);if(!g)return unavailable_code;
  const auto result=g->try_acquire(role==L"maintenance"?gate::Role::maintenance:gate::Role::service);
  if(result==gate::Result::busy)return busy_code;
  if(result!=gate::Result::acquired)return unavailable_code;
  if(argc==5){ // Own-process crash fixture; parent receives exact-ready event.
    Handle event(OpenEventW(EVENT_MODIFY_STATE,FALSE,argv[4]));
    if(event.value==nullptr){event.value=INVALID_HANDLE_VALUE;return 98;}
    if(!SetEvent(event.value))return 98;
    Sleep(20000);
  }
  return g->release()?0:98;
}
void expect(const fs::path& root,const wchar_t* role,DWORD code){auto c=start(root,role);check(wait(c)==code,"cross-process lease result");}
int wmain(int argc,wchar_t** argv){
  if(argc>1&&std::wstring(argv[1])==L"--fixture-child")return child(argc,argv);
  if(argc!=3||std::wstring(argv[1])!=L"--fixture-root")return 98;
  try{
    // The runner provides a dedicated directory, not a short TEMP alias.
    const fs::path parent(argv[2]);
    check(gate::detail::safe_absolute(parent),"fixture root not fully qualified");
    const auto root=parent/(L"HagemiGateFixture-"+guid());
    check(fs::create_directory(root),"create isolated root");
    const auto product=root/L"HagemiIME";
    const auto lock=product/L".hagemi-runtime-gate-v1.lock";
    {
      auto maintenance=gate::Gate::open_isolated_fixture(root);check(bool(maintenance),"open maintenance");
      check(maintenance->try_acquire(gate::Role::maintenance)==gate::Result::acquired,"maintenance lease");
      expect(root,L"maintenance",busy_code);expect(root,L"service",busy_code);
      auto same=gate::Gate::open_isolated_fixture(root);check(bool(same),"open second handle");
      check(same->try_acquire(gate::Role::service)==gate::Result::busy,"second handle not bypassing");
      check(!DeleteFileW(lock.c_str()),"held file can be deleted");
      check(maintenance->release(),"release maintenance");
      check(same->try_acquire(gate::Role::service)==gate::Result::acquired,"service lease");
      expect(root,L"maintenance",busy_code);expect(root,L"service",busy_code);
      check(same->owns_resource_for(product/L"Rime"),"service owns correct profile");
      check(!same->owns_maintenance_for(product/L"Rime"),"service cannot write seed");
      check(!gate::open_owned_profile(*same,root/L"wrong",true),"wrong profile cannot be created");
      check(!fs::exists(root/L"wrong"),"wrong profile no directory");
      auto profile=gate::open_owned_profile(*same,product/L"Rime",true);
      check(bool(profile),"actual service owns profile");
      check(!RemoveDirectoryW(profile->path.c_str()),"cannot delete held profile");
      const auto moved=product/L"Rime-original";
      check(!MoveFileExW(profile->path.c_str(),moved.c_str(),0),"cannot rename held profile");
      check(!MoveFileExW(product.c_str(),(root/L"HagemiIME-renamed").c_str(),0),"cannot rename held product ancestor");
      const auto first=profile->identity;
      profile.reset();
      auto reopened=gate::open_owned_profile(*same,product/L"Rime",false);
      check(bool(reopened)&&first.matches(reopened->identity),"same directory identity resumes");
      auto wrong=first;wrong.path=root/L"another"/L"Rime";
      check(!first.matches(wrong),"path redirect cannot resume");
      reopened.reset();
      check(MoveFileExW((product/L"Rime").c_str(),moved.c_str(),0)!=FALSE,"released profile can move");
      auto replaced=gate::open_owned_profile(*same,product/L"Rime",true);
      check(bool(replaced)&&!first.matches(replaced->identity),"same name replacement cannot resume");
      replaced.reset();
      check(RemoveDirectoryW((product/L"Rime").c_str())&&RemoveDirectoryW(moved.c_str()),"released directories deletable");
      check(!same->owns_resource_for(root/L"unrelated"),"wrong profile denied");
      auto waiter=gate::Gate::open_isolated_fixture(root);check(bool(waiter),"maintenance waiter");
      check(waiter->begin_maintenance_admission()==gate::Result::acquired,"close admission while service runs");
      check(!waiter->owns_resource_for(product/L"Rime"),"admission alone not resource");
      check(waiter->try_maintenance_resource()==gate::Result::busy,"cannot write until service finalized");
      expect(root,L"service",busy_code);expect(root,L"maintenance",busy_code);
      check(same->release(),"release service");
      expect(root,L"service",busy_code); // closed-admission handoff gap
      check(waiter->try_maintenance_resource()==gate::Result::acquired,"maintenance obtains resource after quiesce");
      check(waiter->owns_maintenance_for(product/L"Rime"),"both locks and correct profile");
      check(!waiter->owns_maintenance_for(root/L"unrelated"),"wrong maintenance profile denied");
      expect(root,L"service",busy_code);
      check(waiter->release(),"release maintenance admission and resource");
      expect(root,L"service",0);
      waiter.reset();
      // Emulate a startup paused after shared admission and before taking the
      // resource. Maintenance must not slip through that window.
      Handle admission(CreateFileW(lock.c_str(),GENERIC_READ|GENERIC_WRITE,
        FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,0,nullptr));
      check(admission.valid(),"startup-window handle");
      check(gate::detail::lock_byte(admission.value,0,false)==gate::Result::acquired,"startup admission");
      expect(root,L"maintenance",busy_code);
      check(gate::detail::lock_byte(admission.value,1,true)==gate::Result::acquired,"startup obtains resource before release");
      check(gate::detail::unlock_byte(admission.value,0),"startup releases admission");
      expect(root,L"maintenance",busy_code);
      check(gate::detail::unlock_byte(admission.value,1),"startup releases resource");
      expect(root,L"maintenance",0);expect(root,L"service",0);
    }
    check(fs::exists(lock)&&fs::file_size(lock)==0,"persistent zero-size file");
    std::wcout<<L"PASS real cross-process service/maintenance exclusion and retry\n";
    // Test crash recovery using only a child created by this fixture.
    const auto event_name=L"Local\\HagemiGateFixture-"+guid();
    Handle event(CreateEventW(nullptr,TRUE,FALSE,event_name.c_str()));
    if(event.value==nullptr)event.value=INVALID_HANDLE_VALUE;
    check(event.valid(),"ready event");
    auto owner=start(root,L"maintenance",event_name);
    HANDLE wait_for[]={event.value,owner.process.value};
    const auto ready=WaitForMultipleObjects(2,wait_for,FALSE,10000);
    if(ready!=WAIT_OBJECT_0){TerminateProcess(owner.process.value,99);WaitForSingleObject(owner.process.value,5000);throw std::runtime_error("owner did not acquire");}
    expect(root,L"service",busy_code);
    check(TerminateProcess(owner.process.value,95)!=FALSE,"terminate exact child");check(wait(owner)==95,"owner exited");
    auto next=gate::Gate::open_isolated_fixture(root);check(bool(next),"open after crash");
    bool acquired=false;
    for(unsigned i=0;i<100;++i){const auto rr=next->try_acquire(gate::Role::service);if(rr==gate::Result::acquired){acquired=true;break;}check(rr==gate::Result::busy,"unexpected crash state");Sleep(20);}
    check(acquired&&next->release(),"OS crash recovery");next.reset();
    std::wcout<<L"PASS real owned child crash and lock reacquisition\n";
    // File name cases are confined to this isolated fixture after all leases.
    const auto sentinel=root/L"outside.txt";{std::ofstream f(sentinel,std::ios::binary);f<<"sentinel";}
    check(fs::remove(lock),"fixture reset");
    const auto empty=root/L"outside-empty.lock";{std::ofstream f(empty,std::ios::binary);}
    check(CreateHardLinkW(lock.c_str(),empty.c_str(),nullptr)!=FALSE,"hard link fixture");
    {
      Handle h(CreateFileW(lock.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE,
        nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
      BY_HANDLE_FILE_INFORMATION info{};
      check(h.valid()&&GetFileInformationByHandle(h.value,&info)&&info.nNumberOfLinks==2,
        "fixture has exactly two links");
    }
    check(fs::file_size(lock)==0,"hard link fixture is empty");
    check(!gate::Gate::open_isolated_fixture(root),"hard link refused");
    check(fs::remove(empty),"remove second fixture link");
    {
      auto single=gate::Gate::open_isolated_fixture(root);
      check(bool(single),"single-link zero-byte control accepted");
      check(single->try_acquire(gate::Role::maintenance)==gate::Result::acquired&&single->release(),
        "single-link zero-byte control lease");
    }
    check(fs::remove(lock),"remove fixture file");
    {std::ofstream f(lock,std::ios::binary);f<<"invalid";}
    check(!gate::Gate::open_isolated_fixture(root),"nonempty gate refused");check(fs::remove(lock),"delete fixture file");
    check(fs::remove(product),"remove empty fixture product");
    const auto outside=root/L"outside";check(fs::create_directory(outside),"outside dir");
    // Symlink creation may need privilege on the isolated hosted runner. CI
    // separately requires a real junction to cover directory reparse refusal.
    const auto cmd=L"cmd.exe /d /c mklink /J "+quote(product.wstring())+L" "+quote(outside.wstring());
    check(_wsystem(cmd.c_str())==0,"junction fixture");
    check(!gate::Gate::open_isolated_fixture(root),"junction refused");
    check(!fs::exists(outside/L".hagemi-runtime-gate-v1.lock"),"outside untouched");
    check(RemoveDirectoryW(product.c_str())!=FALSE,"remove junction only");
    std::ifstream f(sentinel,std::ios::binary);std::string data((std::istreambuf_iterator<char>(f)),{});check(data=="sentinel","outside sentinel unchanged");f.close();
    check(fs::remove(sentinel)&&fs::remove(outside)&&fs::remove(root),"fixture cleanup");
    std::wcout<<L"PASS real hard link, nonempty file, directory junction rejection and outside sentinel\n";
    return 0;
  }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
