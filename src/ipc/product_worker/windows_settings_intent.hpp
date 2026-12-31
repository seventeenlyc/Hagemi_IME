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

// Unlike the installer primitive's attribute-only non-ACL path, this
// reader requires directory data access. Share checks then enforce the
// omitted FILE_SHARE_DELETE while each canonical directory is held.
class SettingsIntentDirectory {
public:
    SettingsIntentDirectory(SettingsIntentDirectory&&)=default;
    SettingsIntentDirectory& operator=(SettingsIntentDirectory&&)=delete;
    SettingsIntentDirectory(const SettingsIntentDirectory&)=delete;
    SettingsIntentDirectory& operator=(const SettingsIntentDirectory&)=delete;
    static std::optional<SettingsIntentDirectory> open() noexcept {
        try {
            const auto root=settings_intent_root();
            if(!root) return std::nullopt;
            SettingsIntentDirectory proof(*root);
            auto path=root->root_path();
            for(const auto& part:root->relative_path()){
                path/=part;
                detail::Handle h(CreateFileW(path.c_str(),FILE_LIST_DIRECTORY|FILE_READ_ATTRIBUTES,
                    FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,
                    FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
                if(!h.valid()||!detail::canonical_handle(h.value,path,true))return std::nullopt;
                proof.held_.push_back(std::move(h));
            }
            return std::optional<SettingsIntentDirectory>(std::move(proof));
        } catch (...) {return std::nullopt;}
    }
    const fs::path& path() const noexcept {return root_;}
private:
    explicit SettingsIntentDirectory(fs::path root):root_(std::move(root)){}
    fs::path root_;
    std::vector<detail::Handle> held_;
};

// Read-only, fail-closed. Hold non-reparse canonical ordinary directories
// through AppSettingsStore::load, so a directory cannot be swapped underneath
// the path. User data is intentionally writable by its owner; this is not
// isolation from a malicious same-user process. Missing/invalid is unavailable.
// Never create the root/file, access credentials, or interpret intent as
// effective permission. Only the protected Worker command calls this path.
inline SettingsIntent read_settings_intent() noexcept {
    try {
        if(!ordinary_interactive_process(GetCurrentProcess())) return SettingsIntent::Unavailable;
        const auto held=SettingsIntentDirectory::open();
        if(!held) return SettingsIntent::Unavailable;
        const app_settings::AppSettingsStore store(held->path(),held->path()/L"settings.cfg");
        const auto loaded=store.load();
        if(!loaded.ok()) return SettingsIntent::Unavailable;
        return loaded.settings.ai_features_enabled ? SettingsIntent::Requested:SettingsIntent::Disabled;
    } catch (...) {return SettingsIntent::Unavailable;}
}
} // namespace hagemi::ipc::product_worker
#endif
