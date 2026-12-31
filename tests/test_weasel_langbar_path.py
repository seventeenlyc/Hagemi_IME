"""Exercise the actual prepared helper with a simulated module-path API.
The hosted native baseline separately compiles real Windows TSF DLLs.
This test neither registers an input method nor opens Explorer.
"""
import argparse
from pathlib import Path
import re
import subprocess
import tempfile

PREAMBLE = r"""
#include <string>
#include <cwchar>
#include <cstdlib>
#include <cassert>
#include <iostream>
using DWORD=unsigned long;
using WCHAR=wchar_t;
constexpr int MAX_PATH=260;
#define _countof(v) (sizeof(v)/sizeof(v[0]))
#define _wcsicmp wcscasecmp
int g_hInst=1;
std::wstring fake;
DWORD GetModuleFileNameW(int h,WCHAR* dst,unsigned long cap){
 if(!h||fake.empty())return 0;
 if(fake.size()>=cap)return cap;
 std::wmemcpy(dst,fake.data(),fake.size());return fake.size();
}
"""

CASES = r"""
int main(){
 auto check=[](const wchar_t* path,const wchar_t* expect){fake=path;
 if(GetHagemiInstallDir()!=expect) std::abort();};
 check(LR"(C:\Program Files\HagemiIME\active\x64\HagemiIMEx64.dll)",LR"(C:\Program Files\HagemiIME\active)");
 check(LR"(C:\Program Files\HagemiIME\active\x86\HagemiIME.dll)",LR"(C:\Program Files\HagemiIME\active)");
 check(LR"(C:\Program Files\HagemiIME\ACTIVE\X64\hagemiimex64.DLL)",LR"(C:\Program Files\HagemiIME\ACTIVE)");
 check(LR"(C:\Program Files\HagemiIME\active\x64\HagemiIME.dll)",LR"()");
 check(LR"(C:\Program Files\HagemiIME\active\x86\HagemiIMEx64.dll)",LR"()");
 check(LR"(C:\Program Files\HagemiIME\active\x64\weaselx64.dll)",LR"()");
 check(LR"(C:\Program Files\HagemiIME\x64\HagemiIMEx64.dll)",LR"(C:\Program Files\HagemiIME)");
 check(LR"(C:\Program Files\HagemiIME\x86\HagemiIME.dll)",LR"(C:\Program Files\HagemiIME)");
 check(LR"(C:\Program Files\HagemiIME\X64\hagemiimex64.DLL)",LR"(C:\Program Files\HagemiIME)");
 check(LR"(C:\Program Files\HagemiIME\x64\HagemiIME.dll)",LR"()");
 check(LR"(C:\Program Files\HagemiIME\x86\HagemiIMEx64.dll)",LR"()");
 check(LR"(C:\Program Files\HagemiIME\x64\weaselx64.dll)",LR"()");
 check(LR"(C:\x64\HagemiIMEx64.dll)",LR"()");
 check(LR"(D:\preview\HagemiIME.dll)",LR"()");
 check(LR"(D:\preview\weaselx64.dll)",LR"(D:\preview)");
 check(LR"(D:\preview\WEASEL.DLL)",LR"(D:\preview)");
 check(LR"(C:\weaselx64.dll)",LR"()");
 check(LR"(D:\preview\not-weasel.dll)",LR"()");
 check(LR"(\\server\share\weasel.dll)",LR"()");
 check(LR"()",LR"()");
 const std::wstring tail=LR"(\weasel.dll)";
 const std::wstring longest=LR"(C:\)"+std::wstring(MAX_PATH-1-3-tail.size(),L'a');
 fake=longest+tail;assert(fake.size()==MAX_PATH-1 && GetHagemiInstallDir()==longest);
 fake=longest+L"a"+tail;assert(fake.size()==MAX_PATH && GetHagemiInstallDir().empty());
 fake=std::wstring(300,L'x');assert(GetHagemiInstallDir().empty());
 g_hInst=0;fake=LR"(C:\preview\weasel.dll)";assert(GetHagemiInstallDir().empty());
 std::cout<<"24 path logic cases PASS (simulated Win32 API)\n";
}
"""

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, required=True)
    args = parser.parse_args()
    source = args.source.read_text(encoding="utf-8-sig")
    match = re.search(r"static std::wstring GetHagemiInstallDir\(\) \{.*?\n\}", source, re.S)
    if not match:
        raise ValueError("Missing actual prepared helper")
    with tempfile.TemporaryDirectory(prefix="hagemi-path-probe-") as directory:
        root = Path(directory)
        code = root / "probe.cpp"
        binary = root / "probe"
        code.write_text(PREAMBLE + match.group() + CASES, encoding="utf-8")
        subprocess.run(["c++", "-std=c++17", "-Wall", "-Wextra", "-Werror", str(code), "-o", str(binary)], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    main()
