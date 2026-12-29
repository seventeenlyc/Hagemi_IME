# Candidate first-run payload, not an installer

The old owner trial embeds a pinned earlier runtime. This preparation tool is
a separate staging-only slice: it reuses the existing full preview auditor,
requires an externally pinned runtime ZIP SHA-256 and the exact matching
checkout, verifies the existing 85 assets and renames the two native TSF
DLLs to their registered filenames. It additionally binds exactly the four
already-reviewed first-run modules from that same Git commit (regular tracked
blobs, checked against stable working-tree bytes). No other scripts, tests,
extra files or unverified inputs are added.

For byte-exact audit of a Windows-built preview, reproduce its ordinary checkout
line-ending settings; a separately verified checkout of that same immutable commit
with core.autocrlf=false supplies the four canonical module blob bytes. This does
not normalize or bypass any archived source-byte comparison.

The new candidate is an exact 89-member generation with the existing canonical
manifest format. Module source path, blob ID, size, SHA-256, runtime commit,
ZIP digest and both generation manifest digests are printed as a separate
report. This output cannot certify the launcher or an EXE; the final external
release evidence must add the actual tested EXE and handoff digests after the
installer is built and tested. Do not embed an archive's own SHA inside itself.

The new module files are not yet a production entry. The existing experimental
85-member installer remains unchanged and will refuse the new generation.
Ordinary protected-generation validation, missing-only initialization, deploy
and verified output, targeted TIP enablement, ordinary service readiness,
success marker, retry, uninstall boundaries and interactive input checks must be
connected and verified before an owner trial. No user-PC build, public Release,
or claim of full source/license closure is made.

The pure tests simulate staging output to exercise the new transformation only.
A separate hosted check must consume an actual same-commit preview artifact.
