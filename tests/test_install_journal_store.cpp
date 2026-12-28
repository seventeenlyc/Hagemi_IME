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
    // Actual atomic terminal replacement: old terminal stays durable on
    // refusal or a blocked rename, and ordinary write never allows turnover.
    {
      const auto turnover_root=root/L"turnover";
      check(fs::create_directory(turnover_root));
      WindowsRecordStore turnover(turnover_root);
      check(turnover.write(std::nullopt,initial)==WriteState::applied);
      auto r=initial;
      for(unsigned i=0;i<step_count(r.operation);++i){
        auto intent_record=intent(r,*expected(r.operation,r.completed));check(bool(intent_record));
        check(turnover.write(r,*intent_record)==WriteState::applied);
        auto done_record=complete(*intent_record,*expected(r.operation,r.completed+1));check(bool(done_record));
        check(turnover.write(*intent_record,*done_record)==WriteState::applied);
        r=*done_record;
      }
      auto terminal=finish(r,*expected(r.operation,r.completed));check(bool(terminal));
      check(turnover.write(r,*terminal)==WriteState::applied);
      const Record upgrade{Operation::upgrade,Direction::forward,Phase::ready,0,
                           std::string(32,'3'),initial.incoming_digest,std::string(64,'4')};
      const DigestSnapshot evidence{initial.incoming_digest,"-",upgrade.incoming_digest,initial.incoming_digest};
      check(turnover.write(*terminal,upgrade)==WriteState::refused);
      check(turnover.write_rollover(*terminal,upgrade,std::nullopt)==WriteState::refused);
      auto mismatch=evidence;mismatch.registration="-";
      check(turnover.write_rollover(*terminal,upgrade,mismatch)==WriteState::refused);
      check(turnover.read().record&&same_record(*turnover.read().record,*terminal));
      HANDLE locked=CreateFileW((turnover_root/L"journal.v1").c_str(),GENERIC_READ,FILE_SHARE_READ,
                               nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
      check(locked!=INVALID_HANDLE_VALUE);
      const auto result=turnover.write_rollover(*terminal,upgrade,evidence);
      CloseHandle(locked);
      check(result==WriteState::ambiguous&&turnover.read().state==ReadState::blocked);
      check(fs::is_regular_file(turnover_root/L"journal.v1.tmp"));
      // Isolated fixture explicitly clears the stranded temp; production
      // callers must never do this implicitly.
      check(fs::remove(turnover_root/L"journal.v1.tmp"));
      check(turnover.read().record&&same_record(*turnover.read().record,*terminal));
      check(turnover.write_rollover(*terminal,upgrade,evidence)==WriteState::applied);
      WindowsRecordStore after_turnover(turnover_root);
      check(after_turnover.read().record&&same_record(*after_turnover.read().record,upgrade));
      check(after_turnover.write_rollover(*terminal,upgrade,evidence)==WriteState::refused);
      const auto commit_transaction=[&](Record current_record){
        for(unsigned i=0;i<step_count(current_record.operation);++i){
          auto p=intent(current_record,*expected(current_record.operation,current_record.completed));
          check(bool(p)&&after_turnover.write(current_record,*p)==WriteState::applied);
          auto d=complete(*p,*expected(current_record.operation,current_record.completed+1));
          check(bool(d)&&after_turnover.write(*p,*d)==WriteState::applied);
          current_record=*d;
        }
        auto terminal_record=finish(current_record,*expected(current_record.operation,current_record.completed));
        check(bool(terminal_record)&&after_turnover.write(current_record,*terminal_record)==WriteState::applied);
        return *terminal_record;
      };
      const auto upgraded=commit_transaction(upgrade);
      const Record remove{Operation::remove,Direction::forward,Phase::ready,0,
                          std::string(32,'5'),upgrade.incoming_digest,"-"};
      const DigestSnapshot removal{upgrade.incoming_digest,"-","-",upgrade.incoming_digest};
      check(after_turnover.write_rollover(upgraded,remove,removal)==WriteState::applied);
      const auto removed=commit_transaction(remove);
      auto fresh_again=initial;fresh_again.nonce=std::string(32,'6');
      const DigestSnapshot fresh_evidence{"-","-",fresh_again.incoming_digest,"-"};
      check(after_turnover.write_rollover(removed,fresh_again,fresh_evidence)==WriteState::applied);
      check(after_turnover.read().record&&same_record(*after_turnover.read().record,fresh_again));
      check(fs::remove_all(turnover_root)==2);
    }
    for(const auto old_op:{Operation::fresh,Operation::upgrade}){
      const auto reverted_root=root/(old_op==Operation::fresh?L"reverted-fresh":L"reverted-upgrade");
      check(fs::create_directory(reverted_root));
      WindowsRecordStore reverted_store(reverted_root);
      Record old{old_op,Direction::forward,Phase::ready,0,std::string(32,'8'),
                 old_op==Operation::fresh?"-":std::string(64,'5'),std::string(64,'6')};
      const auto start=*expected(old.operation,0);
      check(reverted_store.write(std::nullopt,old)==WriteState::applied);
      auto rolling_back=start_rollback(old,start);
      check(bool(rolling_back)&&reverted_store.write(old,*rolling_back)==WriteState::applied);
      auto reverted=finish(*rolling_back,start);
      check(bool(reverted)&&reverted_store.write(*rolling_back,*reverted)==WriteState::applied);
      const auto installed=old.previous_digest;
      const Record next{old_op==Operation::fresh?Operation::fresh:Operation::remove,
                        Direction::forward,Phase::ready,0,std::string(32,'9'),installed,
                        old_op==Operation::fresh?std::string(64,'7'):"-"};
      const DigestSnapshot evidence{installed,"-",next.incoming_digest,installed};
      const auto read_bytes=[&](){
        std::ifstream file(reverted_root/L"journal.v1",std::ios::binary);
        check(bool(file));
        return std::string(std::istreambuf_iterator<char>(file),std::istreambuf_iterator<char>());
      };
      const auto before_bytes=read_bytes();check(before_bytes==*encode(*reverted));
      auto wrong=evidence;wrong.active=std::string(64,'a');
      check(reverted_store.write_rollover(*reverted,next,wrong)==WriteState::refused);
      check(read_bytes()==before_bytes&&!fs::exists(reverted_root/L"journal.v1.tmp"));
      check(reverted_store.write_rollover(*reverted,next,evidence)==WriteState::applied);
      WindowsRecordStore after_revert(reverted_root);
      check(after_revert.read().record&&same_record(*after_revert.read().record,next));
      check(fs::remove_all(reverted_root)==2);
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
