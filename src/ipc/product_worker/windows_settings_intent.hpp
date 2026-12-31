#pragma once
#ifdef _WIN32
#include "windows_product_peer.hpp"
#include "worker_protocol.hpp"
#include "app_settings/app_settings_store.hpp"

namespace hagemi::ipc::product_worker {

// The intended future AI settings path is independent from Rime and the
// settings center's other configuration. Derive it from the current OS user
// only; never from argv, a pipe message, env var or another user's profile.
inline std::optional<fs::path> settings_intent_root() {
    PWSTR raw=nullptr;
    const auto hr=SHGetKnownFolderPath(FOLDERID_LocalAppData,KF_FLAG_DEFAULT_PATH,nullptr,&raw);
    if(FAILED(hr)||!raw){if(raw)CoTaskMemFree(raw);return std::nullopt;}
    fs::path path;
    try {path=fs::path(raw)/L"HagemiIME"/L"settings";}
    catch (...) {CoTaskMemFree(raw);throw;}
    CoTaskMemFree(raw);
    return detail::safe_absolute(path)?std::optional<fs::path>(std::move(path)):std::nullopt;
}

// Read-only, fail-closed. Hold non-reparse canonical ordinary directories
// through AppSettingsStore::load, so a directory cannot be swapped underneath
// the path. User data is intentionally writable by its owner; this is not
// isolation from a malicious same-user process. Missing/invalid is unavailable.
// Never create the root/file, access credentials, or interpret intent as
// effective permission. Only the protected Worker command calls this path.
inline SettingsIntent read_settings_intent() noexcept {
    try {
        if(!ordinary_interactive_process(GetCurrentProcess())) return SettingsIntent::Unavailable;
        const auto root=settings_intent_root();
        if(!root) return SettingsIntent::Unavailable;
        std::vector<detail::Handle> held;
        auto path=root->root_path();
        for(const auto& part:root->relative_path()){
            path/=part;
            auto h=detail::open_path(path,true,false,false);
            if(!h) return SettingsIntent::Unavailable;
            held.push_back(std::move(*h));
        }
        const app_settings::AppSettingsStore store(*root,*root/L"settings.cfg");
        const auto loaded=store.load();
        if(!loaded.ok()) return SettingsIntent::Unavailable;
        return loaded.settings.ai_features_enabled ? SettingsIntent::Requested:SettingsIntent::Disabled;
    } catch (...) {return SettingsIntent::Unavailable;}
}
} // namespace hagemi::ipc::product_worker
#endif
