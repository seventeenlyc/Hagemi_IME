# Owner launcher trial acceptance only

The historical 85-member owner profile, fixed 89-member test profile,
and explicit hosted-only 91-member profile remain independently gated.
The new owner launcher profile requires a separate generated resource
marker, both explicit owner build switches, and the independent candidate
manifest digest bound to the compiler. It accepts only the exact 91-member
inventory (11 original PE, 68 data, 6 license, 5 first-run scripts, 1 launcher).
The workflow constructs the launcher and runtime from the same pinned main
commit; the actual GUI bootstrap and installed ordinary launcher are tested
under their distinct PE token manifests.

The hosted job verifies its own no-argument Cancel/Install dialog under an
already elevated runner, runs the real installed first-run launcher in two
disposable ordinary-user profiles (fresh and existing), checks fixed TIP
and service readiness, retry, actual deployment recovery, byte-preserved
existing configuration, owned child cleanup and fixed CLI uninstall.
It never launches the ordinary service from the elevated bootstrap.
This does not verify the physical UAC prompt, keyboard input or the actual
original Weasel coexistence, nor the GUI Uninstall button.
No installable binary is uploaded as a public Actions artifact. Evidence
reports and manifests only. Corresponding-source and complete license
evidence remain incomplete; no public release or redistribution.

When an exact owner-only draft has been separately approved and delivered,
double-click the verified EXE, choose Install, close the installer, then open
Win+R in the ordinary user session and enter the fixed installed launcher:

`%ProgramFiles%\HagemiIME\active\x64\HagemiIME-FirstRun.exe`

Do not start it as administrator. Use Win+Space to select Hagemi IME.
Verify zhongguo -> 中国, both Shift keys, tray settings and dictionary
management, and profile preservation; record any issue. Exit the product
tray before uninstalling. Never manually overwrite registry entries or
the original Weasel profile. The exact approved draft's generation manifest,
SHA-256 and user instructions must be supplied with the binary.
