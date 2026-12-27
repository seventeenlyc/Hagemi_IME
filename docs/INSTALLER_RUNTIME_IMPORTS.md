# Native helper runtime import audit

The exact hosted preview artifact from main 4fe12932d589850fe7f8457de8eb9245f8d44f2f7f4082f234574ff60c1cea83
(run 52150119667, artifact 17992284034) was read without executing binaries.
Its ZIP SHA-256 c48d09cf2063fc07009d10cb3470f47f6bda709ff73558f66cea9cb6fdb85c63 and every
BUILD_INFO member digest matched; the conservative PE parser accepted all 11 actual binaries.
The x64 Worker directly imported `msvcp140.dll`, `vcruntime140.dll` and `vcruntime140_1.dll`
which were not present in the preview. A clean Windows installation cannot be assumed to
have that redistributable installed. Neither this finding nor the proposed fix proves
whole-loader dependency completeness.

The root CMake project selects a consistent MSVC static CRT (/MT, /MTd in Debug)
for its targets using the [CMake runtime library selection](https://cmake.org/cmake/help/latest/variable/CMAKE_MSVC_RUNTIME_LIBRARY.html)
with CMP0091 NEW. The native build reads the actual Release production Worker and
registration helper PE import and delay-import tables immediately after compilation,
and both synthetic counterparts only when the hosted fixture is enabled. The audit rejects the listed MSVC runtime DLL families (CRT, C++ AMP, C++/CX, MFC, ATL and OpenMP), debug UCRT, invalid DLL basenames, wrong architecture, non-executable images, and missing or malformed PE. The audited SHA-256 must also match each copied output component, including the renamed fixture Worker. See the [Microsoft redistributable DLL guidance](https://learn.microsoft.com/en-us/cpp/windows/determining-which-dlls-to-redistribute?view=msvc-170) for the broader distribution context. The UCRT Windows component itself is not claimed absent.
No DLL is loaded, no redistributable is installed, no user machine is modified.

This is only a direct/delay import check for these helpers, not a full loader
closure, signing, or redistribution-license validation. Later production binary
inventory must verify exact OS DLL identities and machine versions, API set,
runtime dynamic loads, and the legally required static-runtime notices.
