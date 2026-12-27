#include "HagemiProductIdentity.hpp"
// Isolated Windows CI only: instantiate the registered native COM class.
#include <windows.h>
#include <msctf.h>
#include <objbase.h>
#include <cstdio>
#include <cstring>

namespace {
constexpr CLSID kWeaselClsid = hagemi::identity::kTextService;
constexpr GUID kWeaselProfile = hagemi::identity::kProfile;
int test(bool absent) {
    ITfTextInputProcessorEx* processor = nullptr;
    const auto hr = CoCreateInstance(kWeaselClsid, nullptr, CLSCTX_INPROC_SERVER,
                                      __uuidof(ITfTextInputProcessorEx),
                                      reinterpret_cast<void**>(&processor));
    std::printf("TSF COM CoCreateInstance HRESULT=0x%08lx\n", static_cast<unsigned long>(hr));
    if (processor) processor->Release();
    if (absent) {
        if (hr != REGDB_E_CLASSNOTREG) return 1;
        std::puts("TSF class absent after unregistration (PASS)");
        return 0;
    }
    if (FAILED(hr) || !processor) return 1;
    ITfInputProcessorProfileMgr* profiles = nullptr;
    const auto ph = CoCreateInstance(CLSID_TF_InputProcessorProfiles, nullptr,
                                      CLSCTX_INPROC_SERVER,
                                      __uuidof(ITfInputProcessorProfileMgr),
                                      reinterpret_cast<void**>(&profiles));
    if (FAILED(ph) || !profiles) return 2;
    TF_INPUTPROCESSORPROFILE profile{};
    const auto gh = profiles->GetProfile(TF_PROFILETYPE_INPUTPROCESSOR, 0x0804,
                                         kWeaselClsid, kWeaselProfile, nullptr, &profile);
    std::printf("TSF GetProfile HRESULT=0x%08lx\n", static_cast<unsigned long>(gh));
    const auto matches = [](const TF_INPUTPROCESSORPROFILE& p) {
        return p.dwProfileType == TF_PROFILETYPE_INPUTPROCESSOR &&
            IsEqualGUID(p.clsid, kWeaselClsid) && IsEqualGUID(p.guidProfile, kWeaselProfile) &&
            p.langid == 0x0804;
    };
    bool verified = gh == S_OK && matches(profile);
    if (!verified) {
        // Independent public TSF catalog readback. A failure is not ignored:
        // only the exact Simplified-Chinese class/profile/type counts.
        IEnumTfInputProcessorProfiles* entries = nullptr;
        const HRESULT eh = profiles->EnumProfiles(0, &entries);
        std::printf("TSF EnumProfiles HRESULT=0x%08lx\n", static_cast<unsigned long>(eh));
        if (eh == S_OK && entries) {
            TF_INPUTPROCESSORPROFILE entry{};
            ULONG fetched = 0;
            for (unsigned i = 0; i < 4096; ++i) {
                if (entries->Next(1, &entry, &fetched) != S_OK || fetched != 1) break;
                if (matches(entry)) { verified = true; break; }
            }
        }
        if (entries) entries->Release();
        if (verified) std::puts("Exact TSF profile observed through EnumProfiles.");
    }
    profiles->Release();
    if (!verified) return 3;
    std::puts("Native COM class and Simplified Chinese TSF profile registered (PASS)");
    return 0;
}
}
int main(int argc, char** argv) {
    const bool absent = argc == 2 && std::strcmp(argv[1], "--absent") == 0;
    if (argc > 1 && !absent) return 64;
    const auto hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(hr)) return 1;
    const int result = test(absent);
    CoUninitialize();
    return result;
}
