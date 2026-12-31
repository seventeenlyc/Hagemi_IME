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
#include "ipc/product_worker/windows_product_launcher.hpp"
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
        auto child = hagemi::ipc::product_worker::ProductWorkerConnection::launch();
        if (!child) return ERROR_ACCESS_DENIED;
        if (!child->status_off() || !child->revoke()) return ERROR_GEN_FAILURE;
        return child->stop() ? ERROR_SUCCESS : ERROR_GEN_FAILURE;
    } catch (...) {
        return ERROR_GEN_FAILURE;
    }
#else
    return ERROR_NOT_SUPPORTED;
#endif
}
