#pragma once
// Included only by the hosted native TSF fixture and fixture Worker target.
#ifdef _WIN32
#include "native_fixture_pipe_protocol.hpp"
#include "ipc/worker_channel/windows_worker_channel.hpp"
#include <atomic>
#include <filesystem>
#include <limits>
#include <charconv>
#pragma comment(lib,"bcrypt.lib")
#pragma comment(lib,"advapi32.lib")

namespace hagemi::ipc::product_association::native_fixture_pipe {
namespace wc=hagemi::ipc::worker_channel;
inline bool env_is(const wchar_t* key,const wchar_t* expected) noexcept {
    wchar_t value[128]{};
    const auto n=GetEnvironmentVariableW(key,value,128);
    return n&&n<128&&wcscmp(value,expected)==0;
}
inline bool hosted() noexcept {
    return env_is(L"HAGEMI_NATIVE_ASSOCIATION_HOST",L"1")&&
        env_is(L"HAGEMI_SYNTHETIC_E2E",L"1")&&env_is(L"HAGEMI_LOCAL_MOCK_PREVIEW",L"1")&&
        env_is(L"RUNNER_ENVIRONMENT",L"github-hosted")&&env_is(L"GITHUB_ACTIONS",L"true")&&
        env_is(L"GITHUB_REPOSITORY",L"seventeenlyc/Hagemi_IME");
}
inline std::filesystem::path image(HANDLE process) {
    std::wstring name(32768,L'\0');
    DWORD n=static_cast<DWORD>(name.size());
    if(!QueryFullProcessImageNameW(process,0,name.data(),&n)||!n||n>=name.size())return {};
    name.resize(n);return std::filesystem::path(name);
}
inline bool same_path(const std::filesystem::path& a,const std::filesystem::path& b) {
    return !a.empty()&&!b.empty()&&_wcsicmp(a.c_str(),b.c_str())==0;
}
inline bool expected_pair(const std::filesystem::path& host,const std::filesystem::path& child) {
    return !host.empty()&&!child.empty()&&
        _wcsicmp(host.filename().c_str(),L"HagemiPreviewTestHost.exe")==0&&
        _wcsicmp(child.filename().c_str(),L"hagemi_worker.exe")==0&&
        same_path(host.parent_path(),child.parent_path());
}
inline int child_main(std::string_view address,std::string_view inherited) noexcept {
    if(!hosted())return 65;
    try {
        // No PID open or arbitrary parent-supplied target path. Inherited
        // process handle and actual pipe peer independently have to agree.
        std::uintptr_t number=0;
        const auto parsed=std::from_chars(inherited.data(),inherited.data()+inherited.size(),number);
        if(inherited.empty()||parsed.ec!=std::errc{}||
           parsed.ptr!=inherited.data()+inherited.size()||!number||
           number==UINTPTR_MAX||address.size()>256)return 65;
        wc::Handle parent(reinterpret_cast<HANDLE>(number));
        if(!expected_pair(image(parent.get()),image(GetCurrentProcess())))return 65;
        std::wstring name;
        for(unsigned char c:address){if(c<0x21||c>0x7e)return 65;name+=static_cast<wchar_t>(c);}
        auto channel=wc::connect_peer(name,parent.get());
        if(!channel)return 65;
        std::string command,body,done;
        if(!channel.read(command,1000)||!worker_reply(command,body)||
           !channel.write(body,1000)||!channel.read(done,1000)||done!=kDone)return 66;
        return 0;
    } catch(...) {return 66;}
}

class Attributes final {
public:
    Attributes() {
        SIZE_T size=0;
        (void)InitializeProcThreadAttributeList(nullptr,2,0,&size);
        if(!size)return;
        storage_.resize(size);
        auto value=reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage_.data());
        if(InitializeProcThreadAttributeList(value,2,0,&size))raw=value;
    }
    ~Attributes(){if(raw)DeleteProcThreadAttributeList(raw);}
    Attributes(const Attributes&)=delete;
    Attributes& operator=(const Attributes&)=delete;
    LPPROC_THREAD_ATTRIBUTE_LIST raw=nullptr;
private:
    std::vector<unsigned char> storage_;
};

class Transport final:public ph::IHttpTransport {
public:
    explicit Transport(std::filesystem::path exe):exe_(std::move(exe)){}
    unsigned completed()const noexcept{return completed_.load();}
    ph::HttpResponse execute(const ph::ValidatedHttpRequest& request,const ph::CancelToken& cancel) override {
        ph::HttpResponse out;
        try {
            const auto command=command_for(request);
            if(!hosted()||command.empty()||cancel.is_cancelled()||
               !expected_pair(image(GetCurrentProcess()),exe_)) {
                out.set_error(ph::HttpError::InvalidState);return out;
            }
            auto timeout=[&]() -> DWORD {
                if(cancel.is_cancelled())return 0;
                const auto now=std::chrono::steady_clock::now();
                if(now>=request.deadline())return 0;
                const auto left=std::chrono::duration_cast<std::chrono::milliseconds>(request.deadline()-now).count();
                return static_cast<DWORD>((std::min)(left,decltype(left){1000}));
            };
            const auto address=wc::new_address();
            auto listener=wc::create_server(address);
            wc::Handle job(CreateJobObjectW(nullptr,nullptr));
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
            limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            HANDLE raw=nullptr;
            if(!listener||!job||!SetInformationJobObject(job.get(),JobObjectExtendedLimitInformation,&limits,sizeof(limits))||
               !DuplicateHandle(GetCurrentProcess(),GetCurrentProcess(),GetCurrentProcess(),&raw,
                   PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,TRUE,0))throw 0;
            wc::Handle inherited(raw);
            HANDLE jobs[]={job.get()};
            Attributes attributes;
            if(!attributes.raw||
               !UpdateProcThreadAttribute(attributes.raw,0,PROC_THREAD_ATTRIBUTE_HANDLE_LIST,&raw,sizeof(raw),nullptr,nullptr)||
               !UpdateProcThreadAttribute(attributes.raw,0,PROC_THREAD_ATTRIBUTE_JOB_LIST,jobs,sizeof(jobs),nullptr,nullptr))throw 0;
            STARTUPINFOEXW startup{};
            startup.StartupInfo.cb=sizeof(startup);startup.lpAttributeList=attributes.raw;
            PROCESS_INFORMATION info{};
            const auto cwd=exe_.parent_path();
            auto line=L"\""+exe_.wstring()+L"\" --native-association-fixture-pipe \""+address+L"\" "+
                std::to_wstring(reinterpret_cast<std::uintptr_t>(raw));
            if(!timeout()||!CreateProcessW(exe_.c_str(),line.data(),nullptr,nullptr,TRUE,
                EXTENDED_STARTUPINFO_PRESENT|CREATE_NO_WINDOW|CREATE_SUSPENDED,nullptr,cwd.c_str(),
                &startup.StartupInfo,&info))throw 0;
            wc::Handle child(info.hProcess),thread(info.hThread);
            inherited.reset();
            BOOL member=FALSE;
            if(!IsProcessInJob(child.get(),job.get(),&member)||!member) {
                (void)TerminateProcess(child.get(),1);throw 0;
            }
            if(!same_path(image(child.get()),exe_)||ResumeThread(thread.get())==DWORD(-1))throw 0;
            wc::AcceptStatus status{};
            auto channel=wc::accept_peer(listener,child.get(),timeout(),status);
            // Work is executed entirely on the existing async backend
            // thread. Each I/O gets the remaining original request budget,
            // not a new timeout. A cancellation is checked between stages.
            std::string body;
            if(!channel||status!=wc::AcceptStatus::Authenticated||
               !channel.write(command,timeout())||!channel.read(body,timeout())||
               body.empty()||body.size()>1024||body.size()>request.max_response_bytes()||
               !channel.write(kDone,timeout()))throw 0;
            const auto remaining=timeout();
            DWORD exit=1;
            if(!remaining||WaitForSingleObject(child.get(),remaining)!=WAIT_OBJECT_0||
               !GetExitCodeProcess(child.get(),&exit)||exit!=0||!timeout())throw 0;
            out.http_status=200;out.bytes_received=body.size();out.body=std::move(body);
            ++completed_;
            return out;
        } catch(...) {
            out.set_error(cancel.is_cancelled()?ph::HttpError::Cancelled:ph::HttpError::InvalidState);
            return out;
        }
    }
private:
    const std::filesystem::path exe_;
    std::atomic<unsigned> completed_{0};
};
}
#endif
