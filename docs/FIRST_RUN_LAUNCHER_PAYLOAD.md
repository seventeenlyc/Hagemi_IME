# 91-member hosted first-run candidate (not an installer)

This stage binds the actual Release launcher and five canonical first-run script
modules (four existing plus the fixed TIP wrapper) to the same immutable main
commit as the already-audited 85-member hosted runtime. The reviewed 89-member
preparation tool provides the first transform, including registration DLL
renames; the new transform appends only the fixed x64 launcher and wrapper.
The exact main preview digest must be pinned independently from its completed
hosted run. The canonical checkout is separate from the Windows newline-sensitive
runtime checkout and must remain clean; the hosted runner compiles the launcher
from that commit, outside the checkout. The actual launcher hash is independently
read back; the PE parser verifies x64 executable characteristics and direct/delay
imports with a bounded explicit Windows-system allowlist and rejects dynamic
MSVC redistributables. This is not a complete loader-closure or license proof.

The new external evidence records both manifests, the source commit, script
blob IDs, actual binary/import evidence, and declared negative acceptance flags.
Only 91 manifest members plus the canonical manifest and external evidence
are retained as a short-lived Actions artifact. It does not change the 85/89
installer gates; production setup, first-run execution and release are still
prohibited by this slice. No fixture/test binaries are included. The exact
artifact/run/digest and external report must be read back before using this
candidate for a subsequent installer resource experiment.

Before an owner trial, legacy/TSF/tray entry coordination, actual standard-user
cross-session contention, true install + complete standard-user bootstrapping,
persistent TIP/service, simplified Chinese and dual Shift smoke, dictionary
window recovery, old-profile preservation, uninstall and physical desktop
experience must be separately evidenced. No user PC build or public Release.
