#include "../src/installer_generation/generation_manifest.hpp"
#include <stdexcept>
#include <iostream>
using namespace hagemi::installer_generation;
void check(bool b){if(!b)throw std::runtime_error("manifest requirement");}
std::string row(std::string path,std::string size="5",std::string digest=std::string(64,'a')){
  return digest+"\t"+size+"\t"+path+"\n";
}
int main(){
  try{
    const std::string h(kHeader);
    const auto valid=parse_manifest(h+row("Bin/Foo.dll")+row("Bin/Sub/data.txt")+row("LICENSE.txt"));
    check(valid&&valid->files.size()==3&&valid->members.size()==6);
    for(const auto& item:{h,h+row("a")+"\n",h+row("a","00"),h+row("a","0"),
      h+row("a","1073741825"),h+row("a","1073741824")+row("b","1"),h+row("b")+row("a"),h+row("A")+row("a"),
      h+row("A")+row("a/file"),h+row("A/file")+row("a/other"),h+row("generation.manifest"),
      h+row("GENERATION.MANIFEST/file"),h+row("a", "5",std::string(64,'A')),
      h+row("a/../b"),h+row("a//b"),h+row("a/b/"),h+row("NUL.txt"),h+row("COM1.dll"),
      h+row("a:ads"),h+row("a\\b"),h+row("a."),h+row("a b"),h+row("/a")})check(!parse_manifest(item));
    std::cout<<"Generation manifest strict inventory PASS\n";return 0;
  }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
