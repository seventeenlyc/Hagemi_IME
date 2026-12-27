#pragma once
// Central runtime identity. This is not a production installer contract.
#include <guiddef.h>
#define HAGEMI_PRODUCT_NAME_A "HagemiIME"
#define HAGEMI_PRODUCT_NAME_W L"Hagemi IME"
#define HAGEMI_REG_ROOT_W L"Software\\HagemiIME"
#define HAGEMI_REG_INPUT_W HAGEMI_REG_ROOT_W L"\\InputMethod"
#define HAGEMI_USER_DIR_W L"%APPDATA%\\HagemiIME\\Rime"
#define HAGEMI_LOG_DIR_W L"%TEMP%\\hagemi.ime"
#define HAGEMI_RIME_APP_A "hagemi.ime"
#define HAGEMI_PIPE_W L"HagemiImeNamedPipe_v1"
#define HAGEMI_IPC_WINDOW_W L"HagemiImeIPCWindow_v1"
#define HAGEMI_PANEL_W L"HagemiImePanel"
#define HAGEMI_SERVER_MUTEX_W L"Local\\HagemiImeServer-"
#define HAGEMI_DEPLOY_MUTEX_W L"Local\\HagemiImeDeployer"
#define HAGEMI_EXCLUSIVE_MUTEX_W L"Local\\HagemiImeDeployerExclusive"
namespace hagemi::identity {
// EEC3C6B3-7C86-57A7-8802-0D3AB2803AE6
inline constexpr GUID kTextService{0xeec3c6b3, 0x7c86, 0x57a7, {0x88, 0x02, 0x0d, 0x3a, 0xb2, 0x80, 0x3a, 0xe6}};
// 3B9B8B30-8275-5BD1-93E0-4137ED124492
inline constexpr GUID kProfile{0x3b9b8b30, 0x8275, 0x5bd1, {0x93, 0xe0, 0x41, 0x37, 0xed, 0x12, 0x44, 0x92}};
// A340CF4C-3347-5118-A240-20C26B385149
inline constexpr GUID kLangBarLegacy{0xa340cf4c, 0x3347, 0x5118, {0xa2, 0x40, 0x20, 0xc2, 0x6b, 0x38, 0x51, 0x49}};
// 1AC7B1F4-F1FC-5B17-A10A-C224E4ED2B92
inline constexpr GUID kDisplayAttribute{0x1ac7b1f4, 0xf1fc, 0x5b17, {0xa1, 0x0a, 0xc2, 0x24, 0xe4, 0xed, 0x2b, 0x92}};
// 962611D6-1C80-5824-B383-9ED5F76F9EB4
inline constexpr GUID kPreservedMode{0x962611d6, 0x1c80, 0x5824, {0xb3, 0x83, 0x9e, 0xd5, 0xf7, 0x6f, 0x9e, 0xb4}};
// 14951458-2285-5E6D-984E-BC11B0FD91F3
inline constexpr GUID kCandidateListUi{0x14951458, 0x2285, 0x5e6d, {0x98, 0x4e, 0xbc, 0x11, 0xb0, 0xfd, 0x91, 0xf3}};
}  // namespace hagemi::identity
