# Librime preview source provenance evidence (not production closure)

The existing preview uses upstream librime 1.19.0 MSVC x86 and x64 release archives,
both individually SHA-256 checked. Their actual version-info.txt bytes are identical
(192 bytes); the retained evidence contains three short plugin IDs resolved to exact
40-character source commits: librime-lua e4f42df, librime-octagram 57d18b9,
librime-predict 920bd41. The librime 1.19.0 tag resolves to
49c36d6d1b637962900ac0be4e9fc78b5c09ef33; the fixed source tree has the dependency
submodule references recorded in deps_source.lock.json.

Both independently locked x86 and x64 dependency archives contain actual OpenCC 1.4.2+g025f371,
LevelDB 1.23.0, Marisa 0.3.1, yaml-cpp 0.9.0 and GoogleTest 1.18.0
CMake package-version files. All are preserved as text evidence (never executed).
GoogleTest is marked test-only, not a production payload.
The five CMake version files report the same versions in both architectures, but their
actual bytes differ; distinct exact x86/x64 evidence copies are pinned. Both actual
Darts-clone COPYING members are byte-identical and share one retained evidence copy.
Additional exact source license texts cover the observed plugins, leveldb, Marisa,
OpenCC, yaml-cpp, and test-only GoogleTest. Upstream librime build defaults reference
Boost 1.92.0; its license source text equals our existing Boost License 1.0, but the
default version is not an observed binary archive member and is not claimed as a
proven embedded build input.

The source evidence lock pins all four observed core/dependency binary archives. Source archive SHA-256 fields remain null, not invented.
It explicitly says production_release_ready=false, complete_corresponding_source_verified=false,
source_rebuild_required=true. The Lua plugin's nested action-install actually uses a mutable
thirdparty branch; metadata does not identify the nested Lua runtime commit. Exact corresponding
source, OpenCC dictionary attribution, remaining transitive dependencies
remain open. This is a retained preview provenance/partial license input, not legal advice or
a claim that all listed sources were linked into a package.

Run `python scripts/verify_librime_evidence.py` to check the exact evidence bytes and source
license blobs, observed plugin/version fields and archive-lock consistency. The native dependency
acquisition checks the independently reviewed archive pins before downloading or extracting;
core and dependency archives each have their own fresh extraction root. All fourteen actual members
are verified from their declared archive before publishing any Rime headers/DLLs/data. No new downloads or execution are added
by this verification. No evidence file is copied into the binary preview or installer yet.

## Next production gate

Keep existing upstream binary preview as private development evidence only. For formal installer
distribution, build librime in GitHub-hosted Windows from fixed, reviewed source snapshots, hash
all inputs, bind exact toolchain and output PE/data/license/source artifacts. Initially evaluate
whether Lua may be disabled in the default offline product: a scan of the actual default shipped
YAML recipes found no explicit lua_* component references, but this is not proof of all
feature or compatibility needs. Do not silently disable Lua in the existing preview; validate
actual offline typing and configuration after a source rebuild. No user-PC build.
