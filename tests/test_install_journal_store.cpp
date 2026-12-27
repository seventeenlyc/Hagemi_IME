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
    WindowsRecordStore unsafe(root/L"..");check(unsafe.read().state==ReadState::blocked);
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
