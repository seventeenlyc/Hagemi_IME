# Installer static data inventory (development slice)

This read-only preflight introduces an explicit inventory for the future
installer's static input-method data, not a production installer. It does
not write, copy, install, register or execute any native binary.

- 38 OpenCC JSON/OCD2 members are individually pinned by byte size and SHA-256.
  Their source is the already locked x64 librime 1.19.0 MSVC dependency
  archive, verified against SHA-256
  `07723ebc2936dc0e711ed82551c3590348ebcd70cdf80ac76f3e747b5ddb09cc`.
  Member hashes were calculated from the original archive after its whole-file
  digest matched. The existing vendor acquisition publishes these exact paths
  beneath `output/data/opencc/`.
- 29 Rime recipe data files reuse the Git blob IDs and sizes in
  `native-dependencies.lock.json`. The upstream `data/weasel.yaml`
  Git blob and size are pinned from the exact Weasel 0.18.0 commit.
- The seven recipe LICENSE blob IDs/sizes are historical source references,
  not proof of complete corresponding-source or license payload distribution.
  They must be acquired from the same commits and independently checked
  before their notices can be shipped.
- `verify_installer_data.py --native-output <fresh-build-output>` lists only
  the 68 expected static data entries and reports the target `x64/data/`
  path (data adjacent to the x64 service/deployer), exact observed size and
  SHA-256. No user dictionaries, generated cache, fixture files, extra
  subdirectories, links, case aliases, hardlinks, or altered bytes are accepted. Every ancestor
  of the input is checked for links/reparse points. The verifier compares
  file identity before, during and after bounded reads; it assumes an
  exclusive, quiescent build directory, not adversarial concurrent writers.
- The report is checked against the exact bytes consumed by the hosted preview
  packager; its SHA-256 is recorded in BUILD_INFO.json. It is not a
  final package or a claim of complete PE loader, license, source, or
  registration closure. Run only against an isolated new hosted build
  output, never user profiles or installed software.
- Offline tests cover synthetic valid/missing/extra/altered/linked
  files, lock consistency, duplicate/empty recipe lists, reserved paths,
  case collisions, ancestor links and Windows junctions. The real
  full 68-member hosted output check is now wired into CI; the actual run
  remains independent acceptance evidence.

## Hosted native output verification

Immediately after the native build, the hosted Foundation job checks the actual
`vendor/weasel/output/data` tree against the pinned inventory. The production-mode
hosted preview build repeats the check with the provider fixture disabled, before
packaging. Both require exactly 68 verified paths and publish their JSON reports
as separate CI artifacts (not as package payload). The packaged data path set,
size and digest must match the production report, including same-size changes
between verification and packaging; static gate failure stops registration smoke.
These reports attest only to the
static files and their observed SHA-256 hashes; license payload, corresponding
source closure, executable dependencies, installation and runtime remain separate gates.
