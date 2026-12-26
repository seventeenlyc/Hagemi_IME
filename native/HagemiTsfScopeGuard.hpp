#pragma once
// Shared by the production bridge and isolated synthetic scope probe.
#include <windows.h>
#include <msctf.h>
#include <inputscope.h>
#include <oleauto.h>

namespace hagemi::native {
// Windows inputscope.h declares this property identifier; some SDKs omit its
// import-library definition. The identifier is a value, not a DLL function.
constexpr GUID kInputScopeProperty{0x1713dd5a, 0x68e7, 0x4a5b,
    {0x9a, 0xf6, 0x59, 0x2a, 0x59, 0x5c, 0x77, 0x8d}};

// This test is deliberately usable before TSF supplies a text-store context:
// Windows may withhold a password control's document manager or edit lock.
inline bool focused_window_allows() {
    HWND focused = GetFocus();
    DWORD pid = 0;
    if (!focused || !GetWindowThreadProcessId(focused, &pid) ||
        pid != GetCurrentProcessId()) return false;
    SetLastError(ERROR_SUCCESS);
    const LONG_PTR style = GetWindowLongPtrW(focused, GWL_STYLE);
    if (!style && GetLastError() != ERROR_SUCCESS) return false;
    return (style & ES_PASSWORD) == 0;
}

inline bool current_chat_context(ITfContext* context, ITfThreadMgr* manager,
                          TfEditCookie cookie) {
    if (!focused_window_allows() || !context || !manager) return false;

    ITfDocumentMgr* document = nullptr;
    ITfContext* active = nullptr;
    bool current = false;
    if (manager->GetFocus(&document) == S_OK && document) {
        if (document->GetTop(&active) == S_OK && active) {
            current = active == context;
            active->Release();
        }
        document->Release();
    }
    if (!current) return false;

    // Read only the application-supplied input scope for this selection.
    // Missing, multiple, conflicting and all non-chat scopes are unknown/deny.
    TF_SELECTION selection{};
    ULONG count = 0;
    const HRESULT selected = context->GetSelection(cookie, TF_DEFAULT_SELECTION, 1,
                                                     &selection, &count);
    if (selected != S_OK || count != 1 || !selection.range) {
        if (selection.range) selection.range->Release();
        return false;
    }
    ITfReadOnlyProperty* property = nullptr;
    VARIANT value;
    VariantInit(&value);
    ITfInputScope* scope = nullptr;
    InputScope* scopes = nullptr;
    UINT scope_count = 0;
    bool allowed = false;
    if (context->GetAppProperty(kInputScopeProperty, &property) == S_OK && property &&
        property->GetValue(cookie, selection.range, &value) == S_OK &&
        value.vt == VT_UNKNOWN && value.punkVal &&
        value.punkVal->QueryInterface(__uuidof(ITfInputScope),
                                      reinterpret_cast<void**>(&scope)) == S_OK &&
        scope && scope->GetInputScopes(&scopes, &scope_count) == S_OK && scopes &&
        scope_count == 1 && scopes[0] == IS_CHAT) {
        allowed = true;
    }
    if (scopes) CoTaskMemFree(scopes);
    if (scope) scope->Release();
    VariantClear(&value);
    if (property) property->Release();
    selection.range->Release();
    return allowed;
}

} // namespace hagemi::native
