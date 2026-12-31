#pragma once
#ifdef _WIN32
#include "windows_product_peer.hpp"
#include "worker_protocol.hpp"
#include <array>
#include <cstdint>
#include <optional>
#include <vector>

namespace hagemi::ipc::product_worker {
namespace launch_detail {
class AttributeList {
public:
    AttributeList() {
        SIZE_T size = 0;
        (void)InitializeProcThreadAttributeList(nullptr, 2, 0, &size);
        if (!size) return;
        // malloc-backed vector allocation gives the required alignment.
        storage_.resize(size);
        auto list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage_.data());
        if (InitializeProcThreadAttributeList(list, 2, 0, &size)) raw = list;
    }
    ~AttributeList() { if (raw) DeleteProcThreadAttributeList(raw); }
    AttributeList(const AttributeList&) = delete;
    AttributeList& operator=(const AttributeList&) = delete;
    LPPROC_THREAD_ATTRIBUTE_LIST raw = nullptr;
private:
    std::vector<unsigned char> storage_;
};
} // namespace launch_detail

// Only constructed by a protected x64 WeaselServer. No path or PID input;
// exact peer is the directly created process, owned by a kill-on-close job.
// Use on a backend thread, never an IME key/focus/UI callback.
class ProductWorkerConnection {
public:
    ProductWorkerConnection(ProductWorkerConnection&&) noexcept = default;
    ProductWorkerConnection& operator=(ProductWorkerConnection&&) = delete;
    ProductWorkerConnection(const ProductWorkerConnection&) = delete;
    ProductWorkerConnection& operator=(const ProductWorkerConnection&) = delete;

    static std::optional<ProductWorkerConnection> launch() noexcept {
        try {
            auto proof = ProductImages::verify_current(ProductRole::Server);
            if (!proof) return std::nullopt;
            const auto address = wc::new_address();
            auto listener = wc::create_server(address);
            if (!listener) return std::nullopt;
            wc::Handle job(CreateJobObjectW(nullptr, nullptr));
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
            limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            if (!job || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
                return std::nullopt;
            HANDLE raw = nullptr;
            if (!DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(),
                                 &raw, PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, TRUE, 0))
                return std::nullopt;
            wc::Handle inherited(raw);
            HANDLE job_list[] = {job.get()};
            launch_detail::AttributeList attributes;
            // Windows 10+: attach the kill-on-close job at creation, not
            // afterwards. A parent crash in the suspended-start interval
            // must never leave an unowned child. Unsupported platforms fail
            // closed rather than falling back to a race-prone launch.
            if (!attributes.raw ||
                !UpdateProcThreadAttribute(attributes.raw, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                           &raw, sizeof(raw), nullptr, nullptr) ||
                !UpdateProcThreadAttribute(attributes.raw, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST,
                                           job_list, sizeof(job_list), nullptr, nullptr))
                return std::nullopt;
            STARTUPINFOEXW startup{};
            startup.StartupInfo.cb = sizeof(startup);
            startup.lpAttributeList = attributes.raw;
            PROCESS_INFORMATION info{};
            const auto exe = proof->path(ProductRole::Worker);
            const auto cwd = exe.parent_path();
            std::wstring command = L"\"" + exe.wstring() + L"\" --native-worker-channel \"" +
                address + L"\" " + std::to_wstring(reinterpret_cast<std::uintptr_t>(raw));
            if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE,
                EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr,
                cwd.c_str(), &startup.StartupInfo, &info)) return std::nullopt;
            wc::Handle process(info.hProcess), thread(info.hThread);
            inherited.reset();
            BOOL in_job = FALSE;
            if (!IsProcessInJob(process.get(), job.get(), &in_job) || !in_job) {
                // Defensive failure path: creation-time binding should have
                // already guaranteed ownership. Terminate only this handle.
                if (!TerminateProcess(process.get(), 1) ||
                    WaitForSingleObject(process.get(), 2000) != WAIT_OBJECT_0)
                    job.reset();
                return std::nullopt;
            }
            if (!proof->matches(process.get(), ProductRole::Worker) ||
                ResumeThread(thread.get()) == DWORD(-1)) return std::nullopt; // job owns cleanup
            wc::AcceptStatus status{};
            auto channel = wc::accept_peer(listener, process.get(), 3000, status);
            if (!channel || status != wc::AcceptStatus::Authenticated) return std::nullopt;
            ProductWorkerConnection connection(std::move(*proof), std::move(job), std::move(process), std::move(channel));
            if (!connection.status_off()) return std::nullopt;
            return std::optional<ProductWorkerConnection>(std::move(connection));
        } catch (...) { return std::nullopt; }
    }

    bool status_off() { return exchange("HAGEMI-WORKER/1 STATUS", kStatusOff); }
    std::optional<SettingsIntent> settings_intent() {
        std::string response;
        SettingsIntent intent{};
        if(proof_.matches(process_.get(),ProductRole::Worker)&&
           channel_.write(kIntentQuery,1000)&&channel_.read(response,1000)&&decode_intent(response,intent))
            return intent;
        channel_.close();job_.reset();return std::nullopt;
    }
    bool revoke() { return exchange("HAGEMI-WORKER/1 REVOKE", kRevoked); }
    bool stop() {
        const bool ack = exchange("HAGEMI-WORKER/1 STOP", kStopped);
        channel_.close();
        const bool exited = process_ && WaitForSingleObject(process_.get(), 2000) == WAIT_OBJECT_0;
        DWORD code = 1;
        const bool clean = exited && GetExitCodeProcess(process_.get(), &code) && code == 0;
        job_.reset();
        return ack && clean;
    }

private:
    ProductWorkerConnection(ProductImages proof, wc::Handle job, wc::Handle process, wc::AuthenticatedChannel channel)
        : proof_(std::move(proof)), job_(std::move(job)), process_(std::move(process)), channel_(std::move(channel)) {}
    bool exchange(std::string_view request, std::string_view expected) {
        std::string response;
        if (proof_.matches(process_.get(), ProductRole::Worker) &&
            channel_.write(request, 1000) && channel_.read(response, 1000) && response == expected)
            return true;
        channel_.close();
        job_.reset();
        return false;
    }
    // Destruction order: channel, process, job (kills remaining exact child),
    // then held product image proof. No process-name kill or cross-session action.
    ProductImages proof_;
    wc::Handle job_, process_;
    wc::AuthenticatedChannel channel_;
};
} // namespace hagemi::ipc::product_worker
#endif
