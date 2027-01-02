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
#include "ipc/product_worker/windows_settings_intent.hpp"
#include "ipc/product_worker/normal_lifecycle_policy.hpp"
#include <memory>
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

#if defined(_M_X64)
struct HagemiProductWorkerLifecycle::Impl {
    std::mutex mutex;
    std::condition_variable wake;
    bool stopping = false;
    std::thread thread;
    Impl() : thread([this] { run(); }) {}
    ~Impl() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            stopping = true;
        }
        wake.notify_one();
        thread.join();
    }
    bool stopping_now() {
        std::lock_guard<std::mutex> lock(mutex);
        return stopping;
    }
    void run() noexcept {
        using namespace hagemi::ipc::product_worker;
        try {
            // Check the actual ordinary protected server before even reading
            // its nonsecret settings. Never use caller paths or env overrides.
            if (!ProductImages::verify_current(ProductRole::Server)) return;
            std::unique_ptr<ProductWorkerBackend> backend;
            NormalLifecyclePolicy policy;
            while (!stopping_now()) {
                const auto intent = read_settings_intent();
                if (stopping_now()) break;
                const auto action = policy.observe(intent);
                if (action == LifecycleAction::Stop) {
                    // Owner shutdown revokes and stops; join only this
                    // background thread's backend, never a keystroke path.
                    backend.reset();
                } else if (action == LifecycleAction::Start && !backend) {
                    backend = std::make_unique<ProductWorkerBackend>();
                } else if (backend && (backend->state() == BackendState::Faulted ||
                                       backend->state() == BackendState::Stopped)) {
                    backend.reset(); // terminal; no launch storm
                }
                std::unique_lock<std::mutex> lock(mutex);
                if (wake.wait_for(lock, std::chrono::milliseconds(500),
                                  [this] { return stopping; })) break;
            }
            // The owner performs a bounded protocol revoke/stop; its
            // kill-on-close job handles failure or abrupt parent death.
            backend.reset();
        } catch (...) { /* fail closed, never interrupt plain Rime */ }
    }
};
#else
struct HagemiProductWorkerLifecycle::Impl {};
#endif

HagemiProductWorkerLifecycle::HagemiProductWorkerLifecycle(bool runtime_ready) noexcept {
#if defined(_M_X64)
    try {
        if (runtime_ready) impl_ = new Impl();
    } catch (...) { /* no AI is always a safe fallback */ }
#else
    (void)runtime_ready;
#endif
}
HagemiProductWorkerLifecycle::~HagemiProductWorkerLifecycle() noexcept {
    delete impl_;
}
