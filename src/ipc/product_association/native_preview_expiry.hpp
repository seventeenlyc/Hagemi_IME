#pragma once
#include <cstdint>

namespace hagemi::ipc::product_association {
// Modern authority requires full revocation at expiry. The legacy subprocess
// deliberately retains the submitted preedit/epoch latch until a real change.
template<class Candidates,class LegacyCancel,class ModernCancel>
bool expire_native_preview(bool sent,bool modern,std::uint64_t now,
                           std::uint64_t deadline,Candidates& preview,
                           LegacyCancel legacy_cancel,ModernCancel modern_cancel) {
    if(!sent || now<deadline)return false;
    if(modern)modern_cancel();
    else {preview.clear();legacy_cancel();}
    return true;
}
}
