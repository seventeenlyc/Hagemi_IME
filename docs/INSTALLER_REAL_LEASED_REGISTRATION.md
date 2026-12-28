# Real preview leased registration (HAGEMI-IME-051)

Expose the existing native Windows registration backend in a shared header,
without changing the production helper verbs or enabling production mutation.
An additional explicit hosted-only fixture uses the exact #47 preview ZIP and
independently fixed old 85-member manifest. Its registration layout derives
exactly two renamed TSF DLL paths from the authenticated original manifest
(`x64/HagemiIMEx64.dll`, `x86/HagemiIME.dll`), sorts the new manifest,
and verifies all 85 bytes against the derived SHA through protected handles.
All source directories/files remain held while copying. The original manifest
remains supported by the unchanged default move-only fixture.

The native test acquires the actual protected product InstallLease and the
product registration mutex in a disposable hosted Windows runner. It verifies
absence first, persists exact publish intent, moves the real staged payload to
active and persists the register intent. The actual x64/x86 paired registration
first receives the existing controlled x86 failure and proves restoration,
then separately attempts the confirmed clean action and checks both COM views
and the exact TSF profile. The original active proof remains held throughout
the synchronous paired effect. It explicitly rolls back native registration and
physical publication, observes exact absence and intact staged payload, then
returns the terminal durable record. Uncertain failure leaves the isolated
evidence for runner disposal; no blanket registry cleanup.

This is isolated native fixture evidence, not a production install or
complete dependency/license attestation. No real user machine, user data, paid
services, credential or installer executable is used. No new production entry.
The general leased coordinator adapter and packaging are independent PRs.
