#include "windows_record_store.hpp"
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
using namespace hagemi::install_journal;
namespace fs=std::filesystem;
void check(bool v){ if(!v)throw std::runtime_error("Windows journal store check failed"); }
std::wstring env(const wchar_t* name) {
  wchar_t buf[32768]{};
  const auto n=GetEnvironmentVariableW(name,buf,static_cast<DWORD>(std::size(buf)));
  return n>0&&n<std::size(buf)?std::wstring(buf,n):std::wstring{};
}
int main() {
  if(env(L"GITHUB_ACTIONS")!=L"true"||env(L"RUNNER_ENVIRONMENT")!=L"github-hosted"||
     env(L"GITHUB_REPOSITORY")!=L"seventeenlyc/Hagemi_IME") {
    std::cout<<"Windows journal store smoke requires hosted fixture\n";return 77;
  }
  fs::path root;
  bool owned=false;
  try {
    const auto temp_root=env(L"RUNNER_TEMP");check(!temp_root.empty());
    root=fs::path(temp_root)/(L"hagemi-journal-fixture-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64()));
    owned=fs::create_directory(root);check(owned);
    std::ofstream(root/L"sentinel.txt")<<"keep";
    WindowsRecordStore store(root);
    Record initial{Operation::fresh,Direction::forward,Phase::ready,0,std::string(32,'1'),"-",std::string(64,'2')};
    const auto before=*expected(initial.operation,0),after=*expected(initial.operation,1);
    check(store.read().state==ReadState::absent);
    check(store.write(std::nullopt,initial)==WriteState::applied);
    WindowsRecordStore restarted(root);
    auto current=restarted.read();check(current.state==ReadState::valid_record&&current.record&&same_record(*current.record,initial));
    check(restarted.write(std::nullopt,initial)==WriteState::refused);
    auto pending=intent(initial,before);check(bool(pending));
    check(restarted.write(initial,*pending)==WriteState::applied);
    check(restarted.write(initial,*pending)==WriteState::refused);
    auto done=complete(*pending,after);check(bool(done));
    check(restarted.write(*pending,*done)==WriteState::applied);
    check(restarted.read().record&&same_record(*restarted.read().record,*done));
    check(CreateHardLinkW((root/L"journal.link").c_str(),(root/L"journal.v1").c_str(),nullptr)!=FALSE);
    check(restarted.read().state==ReadState::blocked);
    check(restarted.write(*done,*intent(*done,after))==WriteState::refused);
    check(fs::remove(root/L"journal.link"));
    check(restarted.read().record&&same_record(*restarted.read().record,*done));
    {
      const auto file=root/L"journal.v1";
      HANDLE lock=CreateFileW(file.c_str(),GENERIC_READ,0,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
      check(lock!=INVALID_HANDLE_VALUE);
      const auto state=restarted.read().state;
      const auto refused=restarted.write(*done,*intent(*done,after));
      CloseHandle(lock);
      check(state==ReadState::blocked&&refused==WriteState::refused);
    }
    // A reader that denies delete permits reads but blocks atomic replacement.
    {
      const auto file=root/L"journal.v1";
      HANDLE lock=CreateFileW(file.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
      check(lock!=INVALID_HANDLE_VALUE);
      const auto replacement=restarted.write(*done,*intent(*done,after));
      CloseHandle(lock);
      check(replacement==WriteState::ambiguous&&restarted.read().state==ReadState::blocked);
      check(fs::is_regular_file(root/L"journal.v1.tmp"));
      check(fs::remove(root/L"journal.v1.tmp"));
      check(restarted.read().record&&same_record(*restarted.read().record,*done));
    }
    auto invalid=*done;invalid.nonce=std::string(32,'3');
    check(restarted.write(*done,invalid)==WriteState::refused);
    std::ofstream(root/L"journal.v1.tmp")<<"foreign temp";
    check(restarted.read().state==ReadState::blocked);
    check(restarted.write(*done,*intent(*done,after))==WriteState::refused);
    std::ifstream temp(root/L"journal.v1.tmp");std::string read;std::getline(temp,read);check(read=="foreign temp");temp.close();
    fs::remove(root/L"journal.v1.tmp");
    std::ofstream(root/L"journal.v1",std::ios::binary|std::ios::trunc)<<"bad";
    check(restarted.read().state==ReadState::blocked);
    check(restarted.write(*done,initial)==WriteState::refused);
    std::ifstream sentinel(root/L"sentinel.txt");std::getline(sentinel,read);check(read=="keep");sentinel.close();
    check(fs::create_directory(root/L"slot"));
    std::ofstream(root/L"slot"/L"sentinel.txt")<<"slot-safe";
    for(const auto* alias:{L"..",L"slot ",L"slot.",L"NUL.txt",L"COM1",L"slot:stream"}) {
      WindowsRecordStore unsafe(root/alias);
      check(unsafe.read().state==ReadState::blocked);
      check(unsafe.write(std::nullopt,initial)==WriteState::refused);
    }
    check(!fs::exists(root/L"slot"/L"journal.v1"));
    std::ifstream slot(root/L"slot"/L"sentinel.txt");std::getline(slot,read);check(read=="slot-safe");slot.close();
    check(fs::remove(root/L"slot"/L"sentinel.txt"));check(fs::remove(root/L"slot"));
    const auto junction=fs::path(env(L"HAGEMI_JOURNAL_JUNCTION"));
    const auto target=fs::path(env(L"HAGEMI_JOURNAL_JUNCTION_TARGET"));
    check(!junction.empty()&&!target.empty());
    const auto attr=GetFileAttributesW(junction.c_str());
    check(attr!=INVALID_FILE_ATTRIBUTES&&(attr&FILE_ATTRIBUTE_REPARSE_POINT));
    WindowsRecordStore indirect(junction/L"child");
    check(indirect.read().state==ReadState::blocked);
    check(indirect.write(std::nullopt,initial)==WriteState::refused);
    check(!fs::exists(target/L"child"/L"journal.v1"));
    std::ifstream outside(target/L"child"/L"sentinel.txt");std::getline(outside,read);check(read=="junction-safe");outside.close();
    // Exercise the actual persistent store for both observed sides of the
    // pending forward effect, including the no-forward-gap restart.
    for(bool applied:{false,true}){
      const auto rollback_root=root/(applied?L"rollback-post":L"rollback-pre");
      check(fs::create_directory(rollback_root));
      WindowsRecordStore rollback_store(rollback_root);
      check(rollback_store.write(std::nullopt,initial)==WriteState::applied);
      check(rollback_store.write(initial,*pending)==WriteState::applied);
      auto rollback=reconcile_and_start_rollback(*pending,applied?after:before);
      check(bool(rollback)&&rollback_store.write(*pending,*rollback)==WriteState::applied);
      WindowsRecordStore after_restart(rollback_root);
      auto reloaded=after_restart.read();
      check(reloaded.state==ReadState::valid_record&&reloaded.record&&same_record(*reloaded.record,*rollback));
      check(reloaded.record->direction==Direction::rollback&&reloaded.record->completed==static_cast<unsigned>(applied));
      check(fs::remove_all(rollback_root)==2);
    }
    check(fs::remove_all(root)==3);owned=false;root.clear();
    std::cout<<"Windows actual atomic journal write/read and refusal PASS\n";
    return 0;
  }catch(const std::exception&e) {
    std::cerr<<e.what()<<'\n';
    // Only the fixture-created path is ever cleaned.
    if(owned&&!root.empty()){std::error_code ignored;fs::remove_all(root,ignored);}
    return 1;
  }
}
