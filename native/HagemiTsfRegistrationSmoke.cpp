// Isolated Windows CI only: instantiate the registered native COM class.
#include <windows.h>
#include <msctf.h>
#include <objbase.h>
#include <cstdio>
#include <cstring>

namespace {
constexpr CLSID kWeaselClsid{0xa3f4cded,0xb1e9,0x41ee,{0x9c,0xa6,0x7b,0x4d,0x0d,0xe6,0xcb,0x0a}};
constexpr GUID kWeaselProfile{0x3d02cab6,0x2b8e,0x4781,{0xba,0x20,0x1c,0x92,0x67,0x52,0x94,0x67}};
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
    profiles->Release();
    std::printf("TSF GetProfile HRESULT=0x%08lx\n", static_cast<unsigned long>(gh));
    if (gh != S_OK || !IsEqualGUID(profile.clsid, kWeaselClsid) ||
        !IsEqualGUID(profile.guidProfile, kWeaselProfile) || profile.langid != 0x0804) return 3;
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
