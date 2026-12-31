# 智能纠错与模糊音分层设计（Phase 1 · `HAGEMI-IME-110-SMART-CORRECTION`）

本切片基于项目当前锁定的 **`librime 1.19.0` + `zh-hans-t-essay-bgw.gram`（Octagram 简体词级语言模型）+ `hagemi_modern_curated` + `hagemi_english`**，以纯配置与可验证 A/B 门禁方式落地 Phase 1 智能纠错体系（**零 Lua 依赖**，与未来 `enable_librime_lua: false` 源码自建路线完全兼容）。

## 一、核心分层策略

日常打字的小错误分为两类本质不同的机制，因此采用**“默认物理纠偏 + 模糊音独立开关”**分层架构：

1. **默认开启层（`smart` 档位）—— 物理邻键 + 零误伤换位**
   - **邻键与单音节容错（`jaixin → 开心`）**：开启 `librime` 内置 `translator/enable_correction: true`，由 `Syllabifier::BuildSyllableGraph` 调用 `Corrector::ToleranceSearch` 结合 QWERTY 邻键与编辑距离生成纠错边（惩罚 `kCorrectionCredibility = log(0.01) ≈ -4.605`），配合 Octagram 简体词级语言模型将高频词（如「开心」）拉回首选。
   - **6 条零冲突静态换位规则（`SMART_SAFE_ALGEBRA_RULES`）**：
     - `derive/^([jqxln])iu$/$1ui/`（如 `luixing → 流行`，主动避开 `diu/dui`）
     - `derive/^([gkhzcsrt]|[zcs]h)ui$/$1iu/`（如 `shiujiao → 睡觉`，主动避开 `dui/diu`）
     - `derive/^([jqxln])ue$/$1eu/`（如 `jeuding → 决定`）
     - `derive/^([jqx])iong$/$1oing/`（如 `xoingmao → 熊猫`）
     - `derive/^([bpmdtnljqx])iao$/$1ioa/`（如 `jioayu → 教育`）
     - `derive/^([nl])ve$/$1ev/`（如 `shenglev → 省略`）
   - 上述 6 条规则已通过 `scripts/prepare_simplified_base.py::verify_smart_algebra_zero_collision()` 对全部 410 个标准普通话音节完成**五维度零碰撞证明**：零单音节全拼碰撞、零双音节全拼碰撞、零「简拼+音节」碰撞、零「音节+简拼」碰撞、零 curated 英文词碰撞（例如刻意排除了会误伤简拼 `x'ni`「想你」/`h'zuo`「合作」的高风险规则）。

2. **独立可选层（`hagemi_fuzzy_pinyin.yaml`）—— 精准模糊音（`zenjin → 震惊`）**
   - 采用 Rime `fuzz/` 算子（`kFuzzySpelling`）而非平权 `derive/`，并做两项防污染收敛：
     - 平翘舌（`z/c/s ↔ zh/ch/sh`）限定在带韵母完整音节（`[aeiou]`），不破坏 `z/c/s/zh/ch/sh` 声母简拼。
     - 前后鼻音覆盖 `en↔eng`、`in↔ing` 与纯 `an↔ang`（`[^iuvyw]an$`），主动保护 `ian/uan/yan/wan`，避免 `xianzai`（现在）/`jintian`（今天）/`wan`（完）被误糊。
   - 用户可在 `%APPDATA%\HagemiIME\Rime\hagemi_pinyin_simp.custom.yaml` 中一行切换（升级 MSI 时 `HagemiIME-Launcher.exe` 会通过配置哈希自动触发重部署）：
     ```yaml
     # 开启常用模糊音（支持 zenjin → 震惊）
     patch:
       __include: hagemi_fuzzy_pinyin:/patch_common_fuzzy

     # 或开启“仅词组模糊音”模式（配合 strict_spelling 屏蔽模糊单字）
     patch:
       __include: hagemi_fuzzy_pinyin:/patch_common_fuzzy_strict

     # 若偏好严格打字，也可一行关闭物理邻键纠错
     patch:
       __include: hagemi_fuzzy_pinyin:/patch_disable_correction
     ```

## 二、真实 `rime.dll` 4-Arm 量化门禁（合入 MSI 前置条件）

为防止未经实测的纠错配置影响正常打字或英文混输，当前 `scripts/prepare_simplified_base.py` 与 `windows-msi-installer.yml` 默认仍保持 `baseline`，待 `.github/workflows/smart-correction-ab.yml` 在托管 Windows runner 上跑完 **4 臂 × 395 用例** 真实 `librime 1.19.0` 对比后再切换 MSI 默认档位：

- **4 个对比臂**：`baseline`、`smart`、`smart_fuzzy`、`smart_fuzzy_strict`（均加载完整 `hagemi_modern_curated` + `hagemi_english` + `zh-hans-t-essay-bgw.gram`）
- **395 条评测集**：
  - 既有 315 条标准中文回归集（`common_legacy` 30 + `tech_modern` 30 + `polyphone` 30 + `curated` 225）
  - 新增 80 条专项集（`tests/modern_dict_baseline/typo_cases.tsv`）：`adjacent_key` 20（含 `jaixin → 开心`）、`transposition` 15、`omit_extra` 10、`fuzzy_pinyin` 15（含 `zenjin → 震惊`）、`clean_guard` 10（含单字/单字母保护）、`english_guard` 10（`Python/Docker/GitHub/Claude/Gemini/VSCode/Windows/cmake/Kubernetes/TypeScript` 防误伤）
- **实测维度**：各分类 Top-1 / Top-10 命中率、315 标准词与英文防护回退清单、独立进程验证用户 `__include: hagemi_fuzzy_pinyin:/patch_common_fuzzy` 生效、`deploy_ms`、`prism.bin` 增量、以及单条查询 P50 / P95 / P99 微秒延迟。

## 三、离线校验命令

```bash
python scripts/prepare_simplified_base.py --verify-lock
python -m unittest discover -s tests -p test_prepare_simplified_base.py -v
python -O -m unittest discover -s tests -p test_prepare_simplified_base.py -v
python tests/modern_dict_baseline/test_correction_ab.py -v
python -O tests/modern_dict_baseline/test_correction_ab.py -v
```

## 四、Phase 2 演进方向（源码级定制 `librime`）

待 `installer/librime_rebuild_inputs.lock.json` 对应的独立源码自建链通过验收后，可在 `librime` 的 `src/rime/dict/corrector.cc` 与 `syllabifier.cc` 上叠加分级代价模型：
- 按 QWERTY 欧氏距离与操作类型分别赋权（替代统一 `-4.605`）；
- 为语音模糊音（平翘舌、前后鼻音）赋予独立软罚分（约 `-2.0 ~ -2.8`），使 `zenjin → 震惊` 无需牺牲正常单字/词频排序即可默认生效；
- 约束单音节纠错与英文精确匹配优先权，并确保纠错上屏只强化纠正后的标准拼音序列，避免污染用户词库。
