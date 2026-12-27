#pragma once
#include <charconv>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace hagemi::installer_generation {
constexpr std::string_view kHeader="HAGEMI-GENERATION-1\n";
constexpr std::string_view kManifestName="generation.manifest";
constexpr size_t kMaxManifestBytes=4*1024*1024, kMaxEntries=4096, kMaxMembers=8192;
constexpr std::uint64_t kMaxGenerationBytes=1024ull*1024*1024;
struct Entry {std::string path,sha256;std::uint64_t bytes;};
struct Member {std::string path; bool directory;};
struct Manifest {
  std::vector<Entry> files;
  std::map<std::string,Member> members; // case-folded key, exact actual name
};
inline std::string fold(std::string_view s) {
  std::string out(s);
  for(char& c:out)if(c>='A'&&c<='Z')c=static_cast<char>(c-'A'+'a');
  return out;
}
inline bool hex_sha(std::string_view s) {
  if(s.size()!=64)return false;
  for(char c:s)if(!((c>='a'&&c<='f')||(c>='0'&&c<='9')))return false;
  return true;
}
inline bool valid_path(std::string_view path) {
  if(path.empty()||path.size()>240)return false;
  for(size_t start=0;start<path.size();) {
    const auto end=path.find('/',start);
    const auto part=path.substr(start,end==std::string_view::npos?path.size()-start:end-start);
    if(part.empty()||part.back()=='.')return false;
    for(char c:part)if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||
        (c>='0'&&c<='9')||c=='_'||c=='-'||c=='.'))return false;
    const auto stem=fold(part.substr(0,part.find('.')));
    if(stem=="con"||stem=="prn"||stem=="aux"||stem=="nul"||
       (stem.size()==4&&(stem.substr(0,3)=="com"||stem.substr(0,3)=="lpt")&&stem[3]>='0'&&stem[3]<='9'))return false;
    if(end==std::string_view::npos)return true;
    start=end+1;if(start==path.size())return false;
  }
  return false;
}
inline std::optional<Manifest> parse_manifest(std::string_view input) noexcept {
  try {
    if(input.size()>kMaxManifestBytes||input.substr(0,kHeader.size())!=kHeader)return std::nullopt;
    input.remove_prefix(kHeader.size());
    Manifest manifest;
    manifest.members.emplace(std::string(kManifestName),Member{std::string(kManifestName),false});
    std::string previous;
    std::uint64_t total=0;
    while(!input.empty()){
      const auto end=input.find('\n');if(end==std::string_view::npos)return std::nullopt;
      const auto line=input.substr(0,end);input.remove_prefix(end+1);
      const auto a=line.find('\t');if(a==std::string_view::npos)return std::nullopt;
      const auto b=line.find('\t',a+1);if(b==std::string_view::npos)return std::nullopt;
      const auto sha=line.substr(0,a),size=line.substr(a+1,b-a-1),path=line.substr(b+1);
      if(!hex_sha(sha)||size.empty()||size.front()=='0'||!valid_path(path)||
         manifest.files.size()>=kMaxEntries)return std::nullopt;
      for(char c:size)if(c<'0'||c>'9')return std::nullopt;
      std::uint64_t bytes=0;const auto n=std::from_chars(size.data(),size.data()+size.size(),bytes);
      if(n.ec!=std::errc{}||n.ptr!=size.data()+size.size()||!bytes||bytes>kMaxGenerationBytes-total)return std::nullopt;
      total+=bytes;
      const auto key=fold(path);
      if(!previous.empty()&&key<=previous)return std::nullopt;
      previous=key;
      if(!manifest.members.emplace(key,Member{std::string(path),false}).second)return std::nullopt;
      for(size_t slash=path.find('/');slash!=std::string_view::npos;slash=path.find('/',slash+1)){
        const std::string dir(path.substr(0,slash));const auto lower=fold(dir);
        const auto item=manifest.members.emplace(lower,Member{dir,true});
        if(!item.second&&(!item.first->second.directory||item.first->second.path!=dir))return std::nullopt;
      }
      if(manifest.members.size()>kMaxMembers)return std::nullopt;
      manifest.files.push_back({std::string(path),std::string(sha),bytes});
    }
    if(manifest.files.empty())return std::nullopt;
    return manifest;
  }catch(...){return std::nullopt;}
}
} // namespace hagemi::installer_generation
