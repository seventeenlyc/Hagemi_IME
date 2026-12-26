#pragma once
#ifdef _WIN32
#include "settings_control_protocol.hpp"
#include <filesystem>
#include <memory>

namespace hagemi::settings_ui::formal {
// Explicitly launched, packaged TEST control child (not the suggestion Worker).
// Never opens a network or OS credential store. Instance cannot silently restart.
class WindowsSettingsControlClient final : public ISettingsControlClient {
public:
    WindowsSettingsControlClient(std::filesystem::path exe,std::filesystem::path root);
    ~WindowsSettingsControlClient() override;
    WindowsSettingsControlClient(const WindowsSettingsControlClient&)=delete;
    WindowsSettingsControlClient& operator=(const WindowsSettingsControlClient&)=delete;
    ReloadResponse reload() override;
    CredentialStatus credential_status(hagemi::app_settings::ProviderChoice provider) const override;
    std::string instance() const;
private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
}
#endif
