#pragma once
// Closed synthetic-only protocol. Neither real input nor a key or model
// selector can become a pipe argument. The child runs its own offline Worker.
#include "ai_worker/provider_runtime_fixture.hpp"

namespace hagemi::ipc::product_association::native_fixture_pipe {
namespace fixture=hagemi::ai::fixture;
namespace ph=hagemi::provider_http;
inline constexpr std::string_view kN="HAGEMI-NATIVE-FIXTURE/1 N";
inline constexpr std::string_view kNi="HAGEMI-NATIVE-FIXTURE/1 NI";
inline constexpr std::string_view kDone="HAGEMI-NATIVE-FIXTURE/1 DONE";
inline std::string_view command_for(std::string_view pinyin) noexcept {
    if(pinyin=="n")return kN;
    if(pinyin=="ni")return kNi;
    return {};
}
inline std::string_view decode_command(std::string_view command) noexcept {
    if(command==kN)return "n";
    if(command==kNi)return "ni";
    return {};
}
// The validated host request may be reduced ONLY to the fixed enum. No
// request JSON, credential, path or arbitrary pinyin crosses the pipe.
inline std::string_view command_for(const ph::ValidatedHttpRequest& request) noexcept {
    try {
        if(!request.is_verified()||request.host()!=ph::ProviderHost::OpenAi||
           request.path()!="/v1/chat/completions"||
           request.ephemeral_api_key()!=fixture::kOpenAiFixtureKey)return {};
        const auto body=nlohmann::json::parse(request.body());
        if(body.at("model")!="fixture-openai"||body.at("n")!=1)return {};
        const auto prompt=body.at("messages").at(1).at("content").get<std::string>();
        if(prompt=="pinyin=n")return kN;
        if(prompt=="pinyin=ni")return kNi;
    } catch(...) {}
    return {};
}
inline bool worker_reply(std::string_view command,std::string& body) noexcept {
    ph::wipe_string(body);
    const auto pinyin=decode_command(command);
    if(pinyin.empty())return false;
    try {
        unsigned calls=0;
        const auto candidates=fixture::suggest("native-pipe",1,1,std::string(pinyin),nullptr,&calls);
        // The expected nonempty fixture result must come from actual
        // execution. No static fallback can turn a worker failure into PASS.
        if(calls!=1||(pinyin=="ni"&&candidates.empty())||
           (pinyin=="n"&&!candidates.empty()))return false;
        const auto inner=nlohmann::json{{"candidates",candidates}}.dump();
        body=nlohmann::json{{"choices",nlohmann::json::array({
            {{"index",0},{"message",{{"role","assistant"},{"content",inner}}},{"finish_reason","stop"}}
        })}}.dump();
        return !body.empty()&&body.size()<=1024;
    }catch(...) {ph::wipe_string(body);return false;}
}
}
