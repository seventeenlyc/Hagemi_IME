# HAGEMI-IME-095: isolated hosted dictionary comparison

Measurement only. No production runtime, installed profile, cloud service or
release changes. Baseline is the fixed Luna Pinyin schema, not pinyin_simp.

- Candidate source: merged a148b7b66f373831e767ebb5095d5db56e148821ab1e74e8dc63b7545a1209fa.
  Both supplier TSVs are byte-pinned. Provenance and proposed license statements
  are supplier declarations, not verified distribution permission.
- Compare two fresh Rime roots on the same native job, actual DLL and exact
  verified 68-element input inventory. Both use conversion control, 10-candidate
  paging, and disabled learning. Report original 45, pre-registered holdout 45
  (fixed before candidate delivery), and all 225 targeted curated cases
  separately. The holdout was fixed at 16:40 Beijing time on 2026-12-30,
  before the contributor's first delivery (team coordination record). Independent
  selection does not establish unseen vocabulary: 10/45 original and 4/45
  holdout exact word+pinyin pairs overlap the supplied candidates. Both fixed
  suites report overlapped and non-overlapped groups explicitly. The targeted
  cases are not a holdout or generalization evidence.
- The experiment adds one independent translator/packs table to the copied
  source, with preset vocabulary disabled. Skip exact word text already in
  Luna or essay.txt, not just matching readings. Main source is untouched.
  Simplified/traditional variants may collide; candidate priorities are
  artificial, not actual frequencies, and do not guarantee candidate order.
- Rime 1.19.0 treats pack failures as optional. Require actual pack compilation
  and load diagnostics, a nonempty independent compiled table, no rejected
  syllables or failed pack, and identical main table bytes across arms.
- Capture full row-level rank (0 absent from first ten) and top candidate,
  grouped Top-1/Top-10, improvements/regressions, hashes, source/table bytes,
  deploy times and generated footprint. A negative quality result is evidence,
  not a passing production gate. Only synthetic TSV/JSON goes to CI artifacts.
  Do not attach logs, binaries or databases.

Separate future gates: isolated learned-word/config preservation and disable-pack
rollback; broader composition/variant tests; license confirmation; locked-DLL
upgrade/uninstall recovery. No production integration or public release without
owner approval. Never build or run this probe on the owner's PC.

References: https://github.com/rime/home/wiki/DictionaryPack and pinned librime
1.19.0 dict_compiler.cc, dictionary.cc and entry_collector.cc.
