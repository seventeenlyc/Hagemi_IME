# HAGEMI-IME-049 — real preview NSIS build-only package

This task is an experimental, non-installable **build-only** slice.
The original collaborator's email was received but automatic line wrapping
changed all four file digests; the root took over the implementation rather
than guessing original bytes.

The branch-scoped hosted workflow reuses the immutable preview artifact
(run 52245111765), exact prior source checkout and prior ZIP/85-member
staging audit. The old canonical generation manifest is independently
pinned. Exactly two TSF DLL names are changed to the installed naming
convention, preserving byte digests and sizes; the new manifest digest
22834b3bd530bb6993f617a6052b96904f1b7d0e56056af12b82f81e0ef31257 is
pinned from the independently tested real registration fixture. Source and
destination inventories are verified before compilation. The NSIS script
explicitly lists 85 assets plus the generated manifest and always aborts
in .onInit with a nonzero error level; its stub is never executed by CI.
Pinned portable NSIS archive, stub and actual compiler hashes must all
match. Hosted 7-Zip independently verifies the exact 86 unique archive member names before extracting, then reads back the compiled payload without running the
stub; a typed report contract rejects missing or incorrectly typed safety declarations and full inventory and file hashes must match the derived manifest.
The only artifact is a CI-only build experiment, not a downloadable
production release or installable program. No production registration,
no paid APIs, no user machine changes, and no claim of corresponding-source
or complete distribution compliance.
