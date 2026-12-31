#pragma once
#ifdef _WIN32
// Production only: fixed product generation + ordinary user/session. This
// never accepts an executable path or product root from a message or argv.
#include "ipc/worker_channel/windows_worker_channel.hpp"
#include "installer_root/windows_protected_root.hpp"
#include <shlobj.h>
#include <knownfolders.h>
#include <array>
#include <filesystem>
#include <optional>
#include <vector>

namespace hagemi::ipc::product_worker {
namespace wc = hagemi::ipc::worker_channel;
namespace detail = hagemi::installer_root::detail;
namespace fs = std::filesystem;

enum class ProductRole { Server, Worker };
inline constexpr wchar_t kServerName[] = L"WeaselServer.exe";
inline constexpr wchar_t kWorkerName[] = L"hagemi_worker.exe";

inline std::optional<fs::path> product_root() {
    // Only the x64 product server and Worker use this entry. The TSF DLLs
    // in arbitrary application processes never obtain controller authority.
    if (sizeof(void*) != 8) return std::nullopt;
    PWSTR raw = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_ProgramFiles, KF_FLAG_DEFAULT_PATH, nullptr, &raw)) || !raw)
        return std::nullopt;
    fs::path root;
    try { root = fs::path(raw) / L"HagemiIME"; }
    catch (...) { CoTaskMemFree(raw); throw; }
    CoTaskMemFree(raw);
    if (!detail::safe_absolute(root)) return std::nullopt;
    return root;
}

inline std::optional<fs::path> process_image(HANDLE process) {
    std::vector<wchar_t> path(32768);
    DWORD size = static_cast<DWORD>(path.size());
    if (!QueryFullProcessImageNameW(process, 0, path.data(), &size) ||
        size == 0 || size >= path.size()) return std::nullopt;
    return fs::path(std::wstring(path.data(), size));
}

inline bool ordinary_interactive_process(HANDLE process) {
    wc::LocalScope scope;
    if (!wc::process_scope(process, scope) || scope.session == 0) return false;
    HANDLE raw = nullptr;
    if (!OpenProcessToken(process, TOKEN_QUERY, &raw)) return false;
    wc::Handle token(raw);
    TOKEN_ELEVATION elevation{};
    DWORD size = 0;
    if (!GetTokenInformation(token.get(), TokenElevation, &elevation, sizeof(elevation), &size) ||
        size != sizeof(elevation) || elevation.TokenIsElevated) return false;
    alignas(void*) std::array<BYTE, 256> bytes{};
    if (!GetTokenInformation(token.get(), TokenIntegrityLevel, bytes.data(),
                             static_cast<DWORD>(bytes.size()), &size)) return false;
    const auto* label = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(bytes.data());
    if (!IsValidSid(label->Label.Sid)) return false;
    const auto n = *GetSidSubAuthorityCount(label->Label.Sid);
    return n && *GetSidSubAuthority(label->Label.Sid, n - 1) == SECURITY_MANDATORY_MEDIUM_RID;
}

// Own canonical handles for all path components and both images. The OS known
// folder is the root of trust, never a suffix match against an arbitrary path.
// Product directories and files must not grant write rights to untrusted SIDs;
// inherited read-only ACLs are accepted for the MSI layout. The existing
// protected path primitives reject links/hardlinks and hold no-delete handles.
class ProductImages {
public:
    ProductImages(ProductImages&&) noexcept = default;
    ProductImages& operator=(ProductImages&&) noexcept = default;
    ProductImages(const ProductImages&) = delete;
    ProductImages& operator=(const ProductImages&) = delete;

    static std::optional<ProductImages> verify_current(ProductRole role) noexcept {
        try {
            if (!ordinary_interactive_process(GetCurrentProcess())) return std::nullopt;
            const auto root = product_root(), current = process_image(GetCurrentProcess());
            if (!root || !current) return std::nullopt;
            for (const auto& layout : {fs::path(L"x64"), fs::path(L"active") / L"x64"}) {
                const auto dir = *root / layout;
                const auto expected = dir / (role == ProductRole::Server ? kServerName : kWorkerName);
                if (!detail::equal_name(current->wstring(), expected.wstring())) continue;
                ProductImages proof(dir);
                auto path = root->root_path();
                bool in_product = false;
                for (const auto& part : dir.relative_path()) {
                    path /= part;
                    if (detail::equal_name(path.wstring(), root->wstring())) in_product = true;
                    auto held = detail::open_path(path, true, in_product, false);
                    if (!held) return std::nullopt;
                    proof.held_.push_back(std::move(*held));
                }
                for (const auto name : {kServerName, kWorkerName}) {
                    auto held = detail::open_path(dir / name, false, true, false);
                    if (!held) return std::nullopt;
                    proof.held_.push_back(std::move(*held));
                }
                if (!proof.matches(GetCurrentProcess(), role)) return std::nullopt;
                return std::optional<ProductImages>(std::move(proof));
            }
        } catch (...) {}
        return std::nullopt;
    }

    bool matches(HANDLE process, ProductRole role) const noexcept {
        try {
            if (held_.empty() || WaitForSingleObject(process, 0) != WAIT_TIMEOUT ||
                !ordinary_interactive_process(process)) return false;
            const auto image = process_image(process);
            wc::LocalScope local, peer;
            return image && detail::equal_name(image->wstring(), path(role).wstring()) &&
                wc::process_scope(GetCurrentProcess(), local) && wc::process_scope(process, peer) &&
                local.sid == peer.sid && local.session == peer.session &&
                WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
        } catch (...) { return false; }
    }

    fs::path path(ProductRole role) const {
        return dir_ / (role == ProductRole::Server ? kServerName : kWorkerName);
    }

private:
    explicit ProductImages(fs::path directory) : dir_(std::move(directory)) {}
    fs::path dir_;
    std::vector<detail::Handle> held_;
};
} // namespace hagemi::ipc::product_worker
#endif
