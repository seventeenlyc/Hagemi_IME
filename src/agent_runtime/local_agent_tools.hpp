#pragma once
// Closed, deterministic local Agent tools. Untrusted model JSON never becomes
// a command line, URL, filesystem path, tool identifier or executable code.
#include "agent_consent/agent_consent_types.hpp"
#include "provider_wire/provider_wire_adapter.hpp"
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>

namespace hagemi::agent_runtime {
namespace ac=hagemi::agent_consent;
namespace pw=hagemi::provider_wire;
enum class ToolStatus { Ok, InvalidPlan, InvalidSelection, ArithmeticRejected, InvalidResult };

struct ToolResult {
    ToolStatus status=ToolStatus::InvalidPlan;
    std::string summary;
    std::string candidate;
    bool ok() const noexcept { return status==ToolStatus::Ok; }
};
inline constexpr std::size_t kMaxPlanBytes=1024;
inline constexpr std::size_t kMaxSelectionBytes=512;

namespace detail {
inline bool read_int64(const nlohmann::json& v,std::int64_t& n) {
    if (v.is_number_unsigned()) {
        const auto u=v.get<std::uint64_t>();
        if (u>static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) return false;
        n=static_cast<std::int64_t>(u);return true;
    }
    if (!v.is_number_integer()||v.is_boolean()) return false;
    n=v.get<std::int64_t>();return true;
}
inline bool calculate(std::string_view op,std::int64_t a,std::int64_t b,std::int64_t& out) noexcept {
    constexpr auto min=std::numeric_limits<std::int64_t>::min();
    constexpr auto max=std::numeric_limits<std::int64_t>::max();
    if(op=="add"){
        if((b>0&&a>max-b)||(b<0&&a<min-b))return false;
        out=a+b;return true;
    }
    if(op=="subtract"){
        if((b>0&&a<min+b)||(b<0&&a>max+b))return false;
        out=a-b;return true;
    }
    if(op=="multiply"){
        if(a==0||b==0){out=0;return true;}
        if((a>0&&b>0&&a>max/b)||(a>0&&b<0&&b<min/a)||
           (a<0&&b>0&&a<min/b)||(a<0&&b<0&&a<max/b))return false;
        out=a*b;return true;
    }
    if(op=="divide_exact"){
        if(b==0||(a==min&&b==-1)||a%b!=0)return false;
        out=a/b;return true;
    }
    return false;
}
inline ToolResult result(std::string summary,std::string value) {
    if(!ac::is_strict_utf8_text(value,kMaxSelectionBytes,false,true))
        return {ToolStatus::InvalidResult,{},{}};
    return {ToolStatus::Ok,std::move(summary),std::move(value)};
}
} // namespace detail

// Selection is a separate explicitly supplied trusted host value. Model plans
// cannot supply replacement text, a selection identifier, or a scope. The
// calculator takes bounded integer operands only; text transforms use exactly
// the host selection. No external effect is produced by this function.
inline ToolResult run_local_tool(const std::string& untrusted_plan,
                                 const std::string& trusted_selection) noexcept {
    if(untrusted_plan.empty()||untrusted_plan.size()>kMaxPlanBytes||
       untrusted_plan.find('\0')!=std::string::npos)return {};
    try {
        nlohmann::json obj;
        if(pw::detail::parse_strict_json(untrusted_plan,obj)!=pw::WireError::Ok||!obj.is_object())return {};
        const auto* tool=pw::detail::find_field(obj,"tool");
        if(!tool||!tool->is_string())return {};
        const auto& name=tool->get_ref<const std::string&>();
        if(name=="calculate"){
            if(!pw::detail::has_only_keys(obj,{"tool","op","a","b"})||obj.size()!=4)return {};
            const auto* op=pw::detail::find_field(obj,"op");
            const auto* aa=pw::detail::find_field(obj,"a");
            const auto* bb=pw::detail::find_field(obj,"b");
            std::int64_t a=0,b=0,out=0;
            if(!op||!op->is_string()||!aa||!bb||!detail::read_int64(*aa,a)||!detail::read_int64(*bb,b))return {};
            const auto& operation=op->get_ref<const std::string&>();
            if(operation!="add"&&operation!="subtract"&&operation!="multiply"&&operation!="divide_exact")return {};
            if(!detail::calculate(operation,a,b,out))return {ToolStatus::ArithmeticRejected,{},{}};
            return detail::result("Local integer calculation",std::to_string(out));
        }
        if(name!="normalize_ascii_spaces"&&name!="ascii_case"&&name!="count_codepoints")return {};
        if(name=="ascii_case"){
            if(!pw::detail::has_only_keys(obj,{"tool","mode"})||obj.size()!=2)return {};
            const auto* mode=pw::detail::find_field(obj,"mode");
            if(!mode||!mode->is_string()||(*mode!="upper"&&*mode!="lower"))return {};
            if(!ac::is_strict_utf8_text(trusted_selection,kMaxSelectionBytes,false,true))
                return {ToolStatus::InvalidSelection,{},{}};
            std::string value=trusted_selection;
            for(char& c:value){
                if(*mode=="upper"&&c>='a'&&c<='z')c=static_cast<char>(c-'a'+'A');
                else if(*mode=="lower"&&c>='A'&&c<='Z')c=static_cast<char>(c-'A'+'a');
            }
            return detail::result(*mode=="upper"?"ASCII uppercase selection":"ASCII lowercase selection",std::move(value));
        }
        if(!pw::detail::has_only_keys(obj,{"tool"})||obj.size()!=1)return {};
        if(!ac::is_strict_utf8_text(trusted_selection,kMaxSelectionBytes,false,true))
            return {ToolStatus::InvalidSelection,{},{}};
        if(name=="count_codepoints"){
            std::size_t count=0;
            for(unsigned char c:trusted_selection)if((c&0xc0U)!=0x80U)++count;
            return detail::result("Unicode scalar count",std::to_string(count));
        }
        // Collapse ASCII spaces and trim edges; preserve all non-ASCII bytes.
        std::string value;value.reserve(trusted_selection.size());bool pending=false;
        for(char c:trusted_selection){
            if(c==' '){if(!value.empty())pending=true;continue;}
            if(pending){value.push_back(' ');pending=false;}
            value.push_back(c);
        }
        return detail::result("Normalize ASCII spaces in selection",std::move(value));
    }catch(...){return {};}
}
} // namespace hagemi::agent_runtime
