# Native Simplified Chinese Base Candidate (`HAGEMI-IME-105-SIMP-BASE-CANDIDATE`)

Independent Slice 1 candidate for moving the default Chinese base from `rime-luna-pinyin` (traditional table + OpenCC `t2s`) to a clean, GPL-3.0-compatible native simplified Chinese stack:

- **Simplified base dictionary**: `rime/rime-pinyin-simp @ 615f87326eb3a03bc529c1e0c63b2f6bd30fa456` (**Apache-2.0**, `installer/licenses/RIME_PINYIN_SIMP_APACHE-2.0.txt`).
- **Simplified vocabulary**: `rime/rime-essay-simp @ dc06d4c96ae72ad46b29e3aa824a5d1e8f721fd0` (**LGPL-3.0**, `essay-zh-hans.txt`, 239,959 simplified entries).
- **Word-level simplified grammar model**: `lotem/rime-octagram-data` (`master @ 97064b16...` `grammar.yaml` + `hans @ f8ce3b53...` `zh-hans-t-essay-bgw.gram`, 40,925,228 B, **LGPL-3.0**), paired with the already bundled `lotem/librime-octagram @ 57d18b9` plugin in pinned `librime 1.19.0`.
- **Shared support assets**: pinned `rime/rime-prelude` (`default.yaml`, `key_bindings.yaml`, `punctuation.yaml`, `symbols.yaml`) and `rime/rime-stroke` (`stroke.dict.yaml`, `stroke.schema.yaml`), matching `native-dependencies.lock.json` commits and blob hashes.
- **Curated modern increment**: reuses the already reviewed 225 entries in `data/dicts/curated/{modern_general,modern_tech}.tsv`, filtering exact word texts already present in `pinyin_simp.dict.yaml` or `essay-zh-hans.txt` into an independent `hagemi_modern_curated.dict.yaml` pack.
- **Curated weight demotions**: `data/dicts/curated/weight_demotions.tsv` (129 reviewed entries across chapter/web noise, archaic variants, historical/county place names, broken fragments, rare/archaic terms, and auto-encoded polyphone misfires) written into GPL-3.0 `hagemi_pinyin_simp.dict.yaml` so `librime` `EntryCollector::collection` overrides `essay-zh-hans.txt` weights without mutating any upstream file.

## Design Boundaries

1. **Zero mutation of upstream dictionary/model files**: all upstream dictionaries, grammar files, and support tables remain byte-for-byte unmodified; `default.yaml` undergoes a reversible `schema_list`-only projection (`[hagemi_pinyin_simp, stroke]`). Project glue is isolated in generated GPL-3.0 files (`hagemi_pinyin_simp.dict.yaml`, `hagemi_pinyin_simp.schema.yaml`, and optional `hagemi_modern_curated.dict.yaml`).
2. **64 MiB single-member limit**: `installer/simplified_base.lock.json` raises `max_member_bytes` from 32 MiB to 64 MiB solely for the verified 39.0 MiB `zh-hans-t-essay-bgw.gram` model.
3. **Legacy baseline untouched**: existing 68/85/89/91/92 `luna_pinyin` lockfiles, installer profiles, first-run scripts, and retention workflows remain completely unchanged in this slice.
4. **Fail-closed verification**:
   - Offline: `scripts/prepare_simplified_base.py --verify-lock` and `tests/test_prepare_simplified_base.py` / `tests/modern_dict_baseline/test_simp_ab.py` (normal and `-O`).
   - Hosted Windows real `rime.dll`: `.github/workflows/simplified-base-ab.yml` builds `hagemi_simp_baseline_probe.exe` against the pinned `librime 1.19.0` binary and verifies actual `loading preset vocabulary: essay-zh-hans`, `use grammar: zh-hans-t-essay-bgw`, `found double array image of size`, native `zhongguo -> 中国` positive control, identical main table bytes across arms, and 315-case A/B metrics (`--simp-base` vs `--simp-pack`).
5. **Non-release status**: `production_release_ready=false`. Switching installer payloads, first-run default seeding, and persisted profile rollback follows in separate slices after hosted A/B measurements are reviewed.
