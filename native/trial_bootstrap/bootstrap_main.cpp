#include "../setup_embedded/setup_transaction.hpp"
#include "../../src/installer_session/windows_program_files_parent.hpp"
#include <windows.h>
#include <shellapi.h>
#include <string_view>
#ifndef HAGEMI_TRIAL_HOSTED_TEST
#error Hosted bootstrap only
#endif
namespace session=hagemi::installer_session;
bool hosted_bootstrap(){
#if defined(HAGEMI_OWNER_TRIAL_BUILD) && defined(HAGEMI_TRIAL_HOSTED_TEST)
  return true;
#else
  const auto same=[](const wchar_t* key,const wchar_t* expected){
    wchar_t value[128]{};
    const auto n=GetEnvironmentVariableW(key,value,128);
    return n&&n<128&&std::wstring_view(value)==expected;
  };
  return same(L"GITHUB_ACTIONS",L"true")&&same(L"RUNNER_OS",L"Windows")&&
    same(L"RUNNER_ENVIRONMENT",L"github-hosted")&&same(L"GITHUB_REPOSITORY",L"seventeenlyc/Hagemi_IME");
#endif
}
int WINAPI wWinMain(HINSTANCE,HINSTANCE,PWSTR,int){
  if(!hosted_bootstrap()||!session::program_files_detail::native_amd64()||
     !session::program_files_detail::elevated_installer())return static_cast<int>(Exit::denied);
  HANDLE thread=nullptr;
  if(OpenThreadToken(GetCurrentThread(),TOKEN_QUERY,TRUE,&thread)){
    if(thread)CloseHandle(thread);
    return static_cast<int>(Exit::denied);
  }
  if(GetLastError()!=ERROR_NO_TOKEN)return static_cast<int>(Exit::denied);
  int count=0;auto args=CommandLineToArgvW(GetCommandLineW(),&count);
  if(!args)return static_cast<int>(Exit::invalid);
  struct Free{wchar_t** p;~Free(){LocalFree(p);}} free{args};
  if(count==2){
    const std::wstring_view verb=args[1];
    if(verb==L"--install")return invoke_fixed_setup(Action::install);
    if(verb==L"--uninstall")return invoke_fixed_setup(Action::remove);
    if(verb==L"--verify-payload")return invoke_fixed_setup(Action::verify);
    return static_cast<int>(Exit::invalid);
  }
  if(count!=1)return static_cast<int>(Exit::invalid);
  // The OS already elevated this exact image through its manifest. Never
  // reopen a user path, and never request another elevation or launch a
  // service/deployer while elevated.
  const wchar_t* message=
#ifdef HAGEMI_OWNER_TRIAL_BUILD
      L"内部离线试用包（未签名；不得公开分发）\n是：安装或验证现有安装\n否：卸载（先从托盘退出输入法）\n取消：不修改系统。";
#else
      L"托管验证用离线安装包\n是：安装或验证现有安装\n否：卸载（先从托盘退出输入法）\n取消：不修改系统。";
#endif
  const int choice=MessageBoxW(nullptr,message,
      L"Hagemi IME",MB_YESNOCANCEL|MB_DEFBUTTON3|MB_ICONINFORMATION);
  if(choice==IDCANCEL)return 0;
  if(choice!=IDYES&&choice!=IDNO)return static_cast<int>(Exit::invalid);
  const auto result=invoke_fixed_setup(choice==IDYES?Action::install:Action::remove);
  if(result!=0){
    MessageBoxW(nullptr,L"操作未完成。事务状态已保留；请勿重复执行或手工修改注册表。",
        L"Hagemi IME",MB_OK|MB_ICONWARNING);
    return result;
  }
  if(choice==IDYES)
    MessageBoxW(nullptr,
#ifdef HAGEMI_OWNER_LAUNCHER_TRIAL_BUILD
        L"安装完成。请先关闭本安装器，再按 Win+R 输入 %ProgramFiles%\\HagemiIME\\active\\x64\\HagemiIME-FirstRun.exe。不要以管理员权限运行。"
#elif defined(HAGEMI_CURATED_OWNER_TRIAL_BUILD)
        L"现代词库试用包安装完成。请先关闭本安装器，再按 Win+R 输入 %ProgramFiles%\\HagemiIME\\active\\x64\\HagemiIME-FirstRun.exe。不要以管理员权限运行。"
#else
        L"安装完成。请先关闭本安装器，然后通过普通用户会话启动输入服务；不要以管理员权限启动输入法。"
#endif
        ,
        L"Hagemi IME",MB_OK|MB_ICONINFORMATION);
  else
    MessageBoxW(nullptr,L"卸载完成，用户词库与设置仍保留。",L"Hagemi IME",MB_OK|MB_ICONINFORMATION);
  return 0;
}
