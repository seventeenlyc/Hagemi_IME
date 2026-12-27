#ifdef _WIN32
#include "windows_settings_control_client.hpp"
#include "app_settings_store.hpp"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <array>
#include <chrono>
#include <limits>
#include <mutex>
#include <thread>
#include <vector>

namespace hagemi::settings_ui::formal {
namespace {
class Handle {
    HANDLE h_=nullptr;
public:
    Handle()=default;
    explicit Handle(HANDLE h):h_(h){}
    ~Handle(){reset();}
    Handle(const Handle&)=delete;
    Handle& operator=(const Handle&)=delete;
    explicit operator bool()const{return h_&&h_!=INVALID_HANDLE_VALUE;}
    HANDLE get()const{return h_;}
    HANDLE* put(){reset();return &h_;}
    void reset(HANDLE h=nullptr){if(*this)CloseHandle(h_);h_=h;}
};
class AttrList {
    std::vector<unsigned char> buf_;
public:
    LPPROC_THREAD_ATTRIBUTE_LIST raw=nullptr;
    AttrList() {
        SIZE_T size=0;InitializeProcThreadAttributeList(nullptr,1,0,&size);
        if(!size)return;buf_.resize(size);
        auto p=reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(buf_.data());
        if(InitializeProcThreadAttributeList(p,1,0,&size))raw=p;
    }
    ~AttrList(){if(raw)DeleteProcThreadAttributeList(raw);}
};
bool pair(Handle& parent,Handle& child,bool parent_reads) {
    SECURITY_ATTRIBUTES sa{sizeof(sa),nullptr,TRUE};
    if(!(parent_reads?CreatePipe(parent.put(),child.put(),&sa,4096)
                     :CreatePipe(child.put(),parent.put(),&sa,4096)))return false;
    return SetHandleInformation(parent.get(),HANDLE_FLAG_INHERIT,0)!=FALSE;
}
// Quote according to the Windows CRT command line scheme, including trailing
// backslashes. Never derive the executable from PATH.
std::wstring quote(const std::wstring& s) {
    std::wstring r=L"\"";std::size_t slash=0;
    for(wchar_t c:s) {
        if(c==L'\\'){++slash;continue;}
        if(c==L'"')r.append(slash*2+1,L'\\');else r.append(slash,L'\\');
        slash=0;r+=c;
    }
    r.append(slash*2,L'\\');r+=L'"';return r;
}
}
class WindowsSettingsControlClient::Impl {
public:
    mutable std::mutex mutex;
    Handle process,input,output;
    std::string identity;
    std::uint64_t seq=0,generation=0;

    ~Impl(){stop();}
    void stop() noexcept {
        input.reset();
        if(process&&WaitForSingleObject(process.get(),30)!=WAIT_OBJECT_0) {
            TerminateProcess(process.get(),1);WaitForSingleObject(process.get(),50);
        }
        output.reset();process.reset();identity.clear();
    }
    bool start(const std::filesystem::path& exe,const std::filesystem::path& root) {
        std::filesystem::path checked_root;
        std::error_code ec;
        if(!exe.is_absolute()||!root.is_absolute()||!std::filesystem::is_regular_file(exe,ec)||ec||
           !hagemi::app_settings::AppSettingsStore::validate_root(root,checked_root))return false;
        Handle child_in,child_out;
        if(!pair(input,child_in,false)||!pair(output,child_out,true))return false;
        SECURITY_ATTRIBUTES sa{sizeof(sa),nullptr,TRUE};
        Handle err(CreateFileW(L"NUL",GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,&sa,
                                OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr));
        AttrList attr;
        std::array<HANDLE,3> handles{child_in.get(),child_out.get(),err.get()};
        if(!err||!attr.raw||!UpdateProcThreadAttribute(attr.raw,0,PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
            handles.data(),sizeof(handles),nullptr,nullptr))return false;
        STARTUPINFOEXW si{};si.StartupInfo.cb=sizeof(si);si.StartupInfo.dwFlags=STARTF_USESTDHANDLES;
        si.StartupInfo.hStdInput=child_in.get();si.StartupInfo.hStdOutput=child_out.get();
        si.StartupInfo.hStdError=err.get();si.lpAttributeList=attr.raw;
        PROCESS_INFORMATION pi{};
        std::wstring cmd=quote(exe.wstring())+L" --settings-root "+quote(checked_root.wstring());
        // No synthetic configured status in the UI; an empty test store is honest.
        if(!CreateProcessW(exe.c_str(),cmd.data(),nullptr,nullptr,TRUE,
          EXTENDED_STARTUPINFO_PRESENT|CREATE_NO_WINDOW,nullptr,exe.parent_path().c_str(),&si.StartupInfo,&pi))return false;
        process.reset(pi.hProcess);Handle thread(pi.hThread);
        child_in.reset();child_out.reset();err.reset();
        const auto first=request("SNAPSHOT");
        if(!first)return false;
        auto parsed=parse_settings_reply(*first,seq);
        if(!parsed||parsed->active_generation!=1)return false;
        identity=parsed->worker_instance;generation=parsed->active_generation;
        return true;
    }
    std::optional<std::string> request(const std::string& command,const std::string& arg={}) {
        if(!process||!input||!output||seq==std::numeric_limits<std::uint64_t>::max())return {};
        const auto msg=command+" "+std::to_string(++seq)+(arg.empty()?"":" "+arg)+"\n";
        if(msg.size()>128)return {};
        // One bounded request outstanding; no earlier unread commands after
        // validated reply. On any failure terminate only this owned child.
        DWORD written=0;
        if(!WriteFile(input.get(),msg.data(),static_cast<DWORD>(msg.size()),&written,nullptr)||written!=msg.size())return {};
        std::string response;
        auto deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(800);
        while(std::chrono::steady_clock::now()<deadline) {
            DWORD avail=0;
            if(!PeekNamedPipe(output.get(),nullptr,0,nullptr,&avail,nullptr))return {};
            if(avail) {
                char buf[1024];DWORD got=0;
                if(!ReadFile(output.get(),buf,(std::min<DWORD>)(avail,sizeof(buf)),&got,nullptr)||!got)return {};
                response.append(buf,got);
                if(response.size()>8449)return {};
                if(response.find('\n')!=std::string::npos) {
                    if(response.back()!='\n'||response.find('\n')!=response.size()-1)return {};
                    response.pop_back();
                    if(!response.empty()&&response.back()=='\r')response.pop_back();
                    return response;
                }
            } else {
                if(WaitForSingleObject(process.get(),0)==WAIT_OBJECT_0)return {};
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        }
        return {};
    }
};
WindowsSettingsControlClient::WindowsSettingsControlClient(std::filesystem::path exe,std::filesystem::path root)
    :impl_(std::make_unique<Impl>()) {
    try {if(!impl_->start(exe,root))impl_->stop();}catch(...){impl_->stop();}
}
WindowsSettingsControlClient::~WindowsSettingsControlClient()=default;
std::string WindowsSettingsControlClient::instance()const {
    std::lock_guard<std::mutex> lock(impl_->mutex);return impl_->identity;
}
ReloadResponse WindowsSettingsControlClient::reload() {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    try{
        if(impl_->identity.empty())return {};
        auto line=impl_->request("RELOAD");
        if(line) {
            auto r=parse_settings_reply(*line,impl_->seq,impl_->identity);
            if(r&&r->active_generation>impl_->generation) {
                impl_->generation=r->active_generation;return *r;
            }
        }
    }catch(...){}
    impl_->stop();return {};
}
CredentialStatus WindowsSettingsControlClient::credential_status(hagemi::app_settings::ProviderChoice provider)const {
    // Invalid draft enum is a local validation issue, not an IPC fault.
    if (!hagemi::app_settings::is_valid_provider(provider)) return CredentialStatus::Unavailable;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    try{
        if(impl_->identity.empty())return CredentialStatus::Unavailable;
        auto line=impl_->request("STATUS",hagemi::app_settings::provider_to_string(provider));
        if(line) {
            auto r=parse_status_reply(*line,impl_->seq,impl_->identity,provider);
            if(r&&r->generation==impl_->generation)return r->state;
        }
    }catch(...){}
    impl_->stop();return CredentialStatus::Unavailable;
}
}
#endif
