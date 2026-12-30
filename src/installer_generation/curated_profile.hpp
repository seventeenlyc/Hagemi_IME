#pragma once
#include <algorithm>
#include <string_view>
#include <cstddef>

namespace hagemi::installer_generation::curated_profile {
inline constexpr std::size_t count=92;
inline constexpr std::string_view schema="x64/data/luna_pinyin.schema.yaml";
inline constexpr std::string_view pack="x64/data/hagemi_modern_curated.dict.yaml";
inline constexpr std::string_view schema_sha="bffe5927ffe6eb295ada3833c6bea74136c5f2ce8428a1d655658f69fc9ee2f0";
inline constexpr std::string_view pack_sha="e5963640d819465237f63344caff1a9c56435ccb39bd45cdcb1d366624452f72";
template<class Files> bool exact_dictionary(const Files& files){
  if(files.size()!=count)return false;
  const auto has=[&](std::string_view path,std::size_t bytes,std::string_view sha){
    return std::count_if(files.begin(),files.end(),[&](const auto& f){
      return f.path==path&&f.bytes==bytes&&f.sha256==sha;
    })==1;
  };
  return has(schema,2842,schema_sha)&&has(pack,7066,pack_sha);
}
}
