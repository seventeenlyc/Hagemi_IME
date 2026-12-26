#pragma once
// Shared by the production bridge and isolated synthetic scope probe.
#include <windows.h>
#include <cstddef>
#include <msctf.h>
#include <inputscope.h>
#include <oleauto.h>

namespace hagemi::native {
// Experimental TSF Alt+1..3 commands, registered only in the dedicated
// opted-in synthetic test host; ordinary applications remain unaffected.
inline constexpr GUID kHagemiSelectKeyGuids[3] = {
    {0x7cd140a1,0x2471,0x4d6b,{0x8d,0xf3,0x57,0x49,0x35,0x24,0xb8,0x01}},
    {0x7cd140a1,0x2471,0x4d6b,{0x8d,0xf3,0x57,0x49,0x35,0x24,0xb8,0x02}},
    {0x7cd140a1,0x2471,0x4d6b,{0x8d,0xf3,0x57,0x49,0x35,0x24,0xb8,0x03}}
};
inline TF_PRESERVEDKEY hagemi_select_key(std::size_t index) {
    TF_PRESERVEDKEY key{};
    key.uVKey=static_cast<UINT>('1'+index);
    key.uModifiers=TF_MOD_ALT;
    return key;
}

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

enum class ChatScopeDecision {
    Allowed, FocusDenied, NoContext, NoDocument, NoActiveContext, ContextMismatch,
    SelectionUnavailable, AppPropertyUnavailable, ScopeValueUnavailable,
    ScopeInterfaceUnavailable, ScopeListUnavailable, NonChatScope
};

// COM identity comparison: interfaces for the same context may not have equal
// addresses. IUnknown identity is the canonical COM object identity.
inline bool same_context_identity(ITfContext* a, ITfContext* b) {
    if (!a || !b) return false;
    IUnknown* left=nullptr; IUnknown* right=nullptr;
    const bool got_left=a->QueryInterface(IID_IUnknown,reinterpret_cast<void**>(&left))==S_OK && left;
    const bool got_right=b->QueryInterface(IID_IUnknown,reinterpret_cast<void**>(&right))==S_OK && right;
    const bool same=got_left && got_right && left==right;
    if(left) left->Release();
    if(right) right->Release();
    return same;
}

inline ChatScopeDecision chat_context_decision(ITfContext* context, ITfThreadMgr* manager,
                                                TfEditCookie cookie) {
    using D = ChatScopeDecision;
    if (!focused_window_allows()) return D::FocusDenied;
    if (!context || !manager) return D::NoContext;
    ITfDocumentMgr* document=nullptr;
    ITfContext* active=nullptr;
    if(manager->GetFocus(&document)!=S_OK || !document) {
        if(document) document->Release();
        return D::NoDocument;
    }
    const HRESULT top=document->GetTop(&active);
    document->Release();
    if(top!=S_OK || !active) {
        if(active) active->Release();
        return D::NoActiveContext;
    }
    const bool current=same_context_identity(active,context);
    active->Release();
    if(!current) return D::ContextMismatch;

    // Only the app's scope property, never document contents.
    TF_SELECTION selection{};
    ULONG count=0;
    const HRESULT selected=context->GetSelection(cookie,TF_DEFAULT_SELECTION,1,&selection,&count);
    if(selected!=S_OK || count!=1 || !selection.range) {
        if(selection.range) selection.range->Release();
        return D::SelectionUnavailable;
    }
    ITfReadOnlyProperty* property=nullptr;
    VARIANT value; VariantInit(&value);
    ITfInputScope* scope=nullptr;
    InputScope* scopes=nullptr;
    UINT scope_count=0;
    D decision=D::AppPropertyUnavailable;
    if(context->GetAppProperty(kInputScopeProperty,&property)==S_OK && property) {
        decision=D::ScopeValueUnavailable;
        if(property->GetValue(cookie,selection.range,&value)==S_OK &&
            value.vt==VT_UNKNOWN && value.punkVal) {
            decision=D::ScopeInterfaceUnavailable;
            if(value.punkVal->QueryInterface(__uuidof(ITfInputScope),reinterpret_cast<void**>(&scope))==S_OK && scope) {
                decision=D::ScopeListUnavailable;
                if(scope->GetInputScopes(&scopes,&scope_count)==S_OK && scopes)
                    decision=scope_count==1 && scopes[0]==IS_CHAT ? D::Allowed : D::NonChatScope;
            }
        }
    }
    if(scopes) CoTaskMemFree(scopes);
    if(scope) scope->Release();
    VariantClear(&value);
    if(property) property->Release();
    selection.range->Release();
    return decision;
}

inline bool current_chat_context(ITfContext* context, ITfThreadMgr* manager,TfEditCookie cookie) {
    return chat_context_decision(context,manager,cookie)==ChatScopeDecision::Allowed;
}

} // namespace hagemi::native
