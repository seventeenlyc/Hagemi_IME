#include "HagemiProductWorkerProbe.hpp"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#if defined(_M_X64)
#if defined(_WIN32_WINNT) && _WIN32_WINNT < 0x0A00
#undef _WIN32_WINNT
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include "ipc/product_worker/windows_product_backend.hpp"
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "uuid.lib")
#else
#include <windows.h>
#endif

int HagemiProductWorkerStatus() noexcept {
#if defined(_M_X64)
    try {
        // A fresh, exact and protected child, never an existing service or
        // a caller-supplied path. The native Worker returns OFF only.
        using namespace hagemi::ipc::product_worker;
        ProductWorkerBackend backend;
        // This is the explicitly invoked one-shot diagnostic, not an IME
        // callback. It may await the backend, which owns all child I/O.
        auto wait = [&](auto ready, std::chrono::milliseconds budget) {
            const auto end = std::chrono::steady_clock::now() + budget;
            while (!ready() && backend.state() != BackendState::Faulted &&
                   std::chrono::steady_clock::now() < end)
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            return ready();
        };
        if (!wait([&] { return backend.state() == BackendState::LastOffProof &&
                              backend.off_proofs() >= 2; }, std::chrono::seconds(10)))
            return backend.launch_refused() ? ERROR_ACCESS_DENIED : ERROR_GEN_FAILURE;
        const auto rev = backend.request_revoke();
        if (!rev || !wait([&] { return backend.acknowledged_revoke() >= rev; },
                         std::chrono::seconds(4)))
            return ERROR_GEN_FAILURE;
        backend.request_shutdown();
        return wait([&] { return backend.state() == BackendState::Stopped; },
                    std::chrono::seconds(6)) ? ERROR_SUCCESS : ERROR_GEN_FAILURE;
    } catch (...) {
        return ERROR_GEN_FAILURE;
    }
#else
    return ERROR_NOT_SUPPORTED;
#endif
}
