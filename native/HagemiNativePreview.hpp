#pragma once
// Experimental native TSF preview. The transport is local and only constructs
// a worker in an explicitly opted-in, dedicated test-host process.
#include "ipc/windows_worker_client.hpp"
#include <windows.h>
#include <msctf.h>
#include <memory>
#include <string>
#include <vector>
#include <WeaselIPCData.h>

// Fixed stage-only evidence in the hosted synthetic end-to-end fixture.
void HagemiE2eTrace(const char* stage) noexcept;

class HagemiNativePreview final {
public:
    void activate(HINSTANCE dll_instance) noexcept;
    void cancel() noexcept;
    void deactivate() noexcept;
    void update(ITfContext* context, ITfThreadMgr* manager, TfEditCookie cookie,
                weasel::Context& response, bool composing, bool committed) noexcept;
    bool pending() const noexcept;
    bool active() const noexcept { return static_cast<bool>(worker_) || static_cast<bool>(modern_); }
    bool poll(ITfContext* context, ITfThreadMgr* manager, TfEditCookie cookie,
              weasel::Context& response) noexcept;
    bool take_selection(ITfContext* context,ITfThreadMgr* manager,TfEditCookie cookie,
                        const weasel::Context& displayed,std::size_t index,
                        const std::string& expected,std::uint64_t expiry,
                        std::wstring& text) noexcept;
private:
    struct ModernFixture;
    std::shared_ptr<ModernFixture> modern_; // only created by the hosted fixture build
    std::unique_ptr<hagemi::ipc::WindowsWorkerClient> worker_;
    std::string preedit_;
    std::vector<std::string> preview_;
    std::uint64_t expires_ = 0;
    std::uint64_t seq_ = 0;
    std::uint64_t epoch_ = 0;
    bool sent_ = false;
};
