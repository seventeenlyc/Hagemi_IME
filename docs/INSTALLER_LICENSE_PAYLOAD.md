# Installer license text payload (partial)

The exact upstream license text bytes are staged as a repository input, not a
claim of distribution compliance, complete corresponding source, or an installed IME.
The verifier reads six license files and emits proposed package paths and observed
SHA-256/Git blob SHA-1; all seven pinned recipe projects and their 29 exact data paths
are mapped to their identical LGPL v3 text. The existing project GPL v3 file is the
byte-identical Weasel upstream LICENSE.txt (same upstream blob). We keep both texts.

| Reviewed license source | Exact source reference |
| --- | --- |
| Weasel | [0.18.0 source LICENSE.txt](https://github.com/rime/weasel/blob/4a21139c6cbd7157da36e404369e9ab596b931e6/LICENSE.txt) |
| Rime recipes | Each repository and commit in `installer/production_data.lock.json`; all seven exact LICENSE blobs are identical |
| librime | [1.19.0 source LICENSE](https://github.com/rime/librime/blob/49c36d6d1b637962900ac0be4e9fc78b5c09ef33/LICENSE) |
| WinSparkle | [v0.9.2 source COPYING](https://github.com/vslavik/winsparkle/blob/9f43e81c1dfcdacd4e8f24a2503d332870ae6ab8/COPYING) |
| Boost | [1.84.0 source LICENSE_1_0.txt](https://github.com/boostorg/boost/blob/ad09f667e61e18f5c31590941e748ac38e5a81bf/LICENSE_1_0.txt) |
| nlohmann/json | [v3.12.0 source LICENSE.MIT](https://github.com/nlohmann/json/blob/55f93686c01528224f448c19128836e7df245f72/LICENSE.MIT) |

The librime and Boost tag source references pin the license text; they do not prove
that the prebuilt dependency archives correspond exclusively to those exact source
trees. WinSparkle's additional bundled dependencies also remain to be audited.
The full production license map still needs exact OpenCC version and notices,
librime's statically linked dependencies, all transitive/runtime dependencies, and
complete corresponding source including redistribution duties. No license text
alone makes the finished installer ready for release.

Run `python scripts/verify_installer_license_payload.py` from the repository. It is
read-only, rejects altered/missing/linked inputs (including source locks) and independently pins all seven reviewed recipe commits, even if both lock files were changed together. It explicitly
sets both completion flags false. CI verifies the actual repository texts on Windows
and Linux. The intended later staging step must bind the actual packaged bytes to
the report again. No new license file is silently added to the existing preview ZIP.
