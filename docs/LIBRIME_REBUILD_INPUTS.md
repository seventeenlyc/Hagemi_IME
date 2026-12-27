# Fixed source rebuild inputs (candidate, not installer)

The separately reviewed source input lock references 9 GitHub source snapshots by full
commit and one official Boost 1.92.0 distribution. Each archive was independently
downloaded in the isolated cloud and checked with an exact SHA-256 and byte count.
The source archive license members were verified byte-for-byte: 11 tar members plus
the Boost archive license. In the official Boost archive the license uses CRLF;
its normalized text matches the fixed Git source, but the original archive bytes
are separately recorded. No old binary's precise corresponding source is claimed.

The candidate PoC uses core librime, LevelDB, Marisa, OpenCC, yaml-cpp, Boost and
the fixed octagram and predict plugins. Lua is disabled only in the proposed PoC;
the pinned Lua plugin source itself is inventory evidence, not a verified Lua runtime.
GoogleTest is test-only. The existing preview is unchanged. The archive lock,
the checked archive root and member inventory, and the actual member license digests
are inputs for a future Windows source compile, not a claim of a build or release.

Run `python scripts/verify_librime_rebuild_inputs.py --archive-dir <fresh-dir>`.
The verifier hashes each archive before inspecting it, checks bounded tar entry
inventory and archive-root identity, rejects invalid or colliding Windows paths
and non-regular members, and validates exact license bytes. It invokes 7-Zip only
for the exact reviewed official Boost archive's license member, not installation. Windows
holds a no-write/no-delete shared-read handle across the hash and external decode,
compares file/parent identity before and after, and limits decoder stdout. The
external decoder still reopens the path, not the original handle; the workflow uses
a fresh caller-controlled directory and does not claim hostile-directory isolation.
`--poc-only` restricts verification to the eight PoC inputs; it still cannot declare
production readiness. Hosted PR/main CI archives only the JSON evidence report.
This workflow does not compile any dependency, extract a payload tree, change the
user's machine, download executable installer packages, or publish releases.

## Remaining source and license boundary

Source rebuild CI must explicitly disable Lua and optional test/benchmark/system
dependency discovery for the initial isolated PoC, preserve exact upstream patches
and lock toolchain identity. OpenCC contains vendored Marisa and Darts; their exact
archive license members are included in the candidate evidence. The vendored
RapidJSON and TCLAP notice/source inventory and other transitive dependencies still
need independent review. OpenCC dictionary generation/attribution, full corresponding
source and final installer output binding remain unproven. No public formal distribution.

