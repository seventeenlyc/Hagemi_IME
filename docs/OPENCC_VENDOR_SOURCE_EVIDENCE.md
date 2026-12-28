# OpenCC vendored source and notice evidence (PoC only)

The fixed-source PoC builds OpenCC commit
`025f371dc76b598d77384fbdab90c937471844d8` with its own RapidJSON and
TCLAP headers, not with arbitrary system headers. OpenCC CMake includes
the vendored RapidJSON in the library and TCLAP in the tool build.
The latter tools are not currently installed into the Hagemi preview;
this evidence does not classify any final installer payload.

## Exact identities

- RapidJSON's directory name says 1.1.0 but is not the original v1.1.0
  tree. The OpenCC history explicitly records the update to BCR
  1.1.0.bcr.20250205 ([OpenCC change](https://github.com/BYVoid/OpenCC/commit/c1ab1c28c21644febc68d5a439ce7fa3c3f1576d)).
  That BCR version selects Tencent commit
  [24b5e7a8b27f42fa16b96fc70aade9106cf7102f](https://github.com/Tencent/rapidjson/tree/24b5e7a8b27f42fa16b96fc70aade9106cf7102f).
  Its full upstream header inventory and the vendored 38 headers are
  byte-for-byte identical. The pinned source archive's SHA-256 matches
  the BCR source integrity value. The exact upstream `license.txt`
  is retained as `installer/licenses/RAPIDJSON_BCR_LICENSE.txt`.
  This notice includes third-party terms; the vendor header inventory
  includes the msinttypes headers but not the upstream JSON checker
  test data. Do not infer a single MIT designation for all upstream files.
- TCLAP 1.2.5's maintainer mirror tag resolves to
  [58c5c8ef24111072fc21fb723f8ab45d23395809](https://github.com/DAarno/tclap/tree/58c5c8ef24111072fc21fb723f8ab45d23395809)
  (same commit as the mirror/tclap tag). Its 25 public headers and
  OpenCC's vendored 25 headers are byte-for-byte identical.
  The exact upstream COPYING is retained as
  `installer/licenses/TCLAP_1_2_5_COPYING.txt`.

The archived OpenCC source, rather than the upstream tag alone, remains
the actual candidate build input. Darts and bundled Marisa notices are
already checked by the existing fixed-source input lock.

## Reproduce the read-only evidence

Use the three pinned archives documented in the CI workflow and run
`python scripts/verify_opencc_vendor_sources.py --archive-dir <fresh-dir> --report <new-file>`.
The verifier reads bounded archive bytes, checks their exact SHA-256
and cross-checks the exact OpenCC commit, URL, size and digest against the existing
PoC input lock. It compares the entire selected source subtrees, not a filename
suffix filter. The only explicitly excluded members are the TCLAP Autotools
Makefile.am (both trees) and generated Makefile.in (vendored tree); their
paths, sizes and digests appear separately in the report.
It never
extracts or executes archive content. It verifies the two preserved
notice files against the exact upstream archive members. CI publishes
only a JSON report containing header digests and notice digests.
No installer or binary is produced in this evidence workflow.

No claim is made that this is a final corresponding-source bundle or
that all transitive libraries and data copyrights are settled. Actual
compiler/linker dependency closure, dictionary attribution, source
packaging and installer provenance binding are separate release gates.
