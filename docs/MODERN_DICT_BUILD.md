# Offline Modern Dictionary Build Contract (`HAGEMI-IME-092-MODERN-DICT-TOOLING`)

纯 Python 3 标准库、完全离线、确定性 UTF-8 LF 的现代词库候选构建工具与单元测试切片。

## 基线说明
- 当前生产清单锁定 `rime/rime-luna-pinyin @ f37b542c8cc41e79682e5e3040154ce6e3f17ff8`（LGPL-3.0），`luna_pinyin.dict.yaml` 为 `use_preset_vocabulary: true`，**并非 `pinyin_simp`**。
- 本切片仅使用合成测试样例与隔离输出目录，**不修改生产清单、运行时代码或真实用户词库**。

## 运行命令
```bash
# 运行测试（正常模式 + 优化模式 -O）
python3 -m unittest discover -s tests -p test_modern_dict_build.py
python3 -O -m unittest discover -s tests -p test_modern_dict_build.py

# 构建隔离候选词典
python3 scripts/modern_dict_build.py \
  --manifest /path/to/manifest.json \
  --input-root /path/to/inputs \
  --output-dir /path/to/isolated_out
```

## 安全与确定性契约
1. **Fail-Closed Manifest**：使用 `object_pairs_hook` 拒绝任意层级的重复 JSON 键；拒绝浮动版本（`main`/`master`/`latest`/`HEAD` 等）；拒绝不明来源及未授权 `license_status`；`synthetic_fixture` 仅在显式 `--allow-synthetic` 时放行。
2. **路径与完整性校验**：拒绝绝对路径、`..` 越界、重复路径及任何 symlink/reparse point；读回核验精确 `byte_size` 与 `sha256`。
3. **词表解析与多音字拦截**：严格 UTF-8 无 BOM、仅 LF 行尾；仅接受显式无声调全拼与正整数频数；以 `(NFC 词形, 规范化无声调全拼)` 去重且基础词不被覆盖；**未复核多音字冲突条目严禁写入输出**。
4. **纯整数权重封顶**：零浮点运算，按类别硬性上限封顶，且新增候选词权重严格低于基础常用词最低权重（防劫持首候选）。
5. **输出产物**：在显式指定的隔离目录写入确定性 UTF-8 LF 的 `hagemi_modern_candidate.dict.yaml` 与 `build_report.json`（均不含 BOM）。


## 约束与未验证边界
- 清单仅接受 schema_version 与 sources；每项必须提供 source_id、origin、commit_sha、path、sha256、byte_size、role、category、license_status、license_spdx、license_reference、upstream_caveats。许可字段是输入方的审查记录，脚本不能证明授权真实性。真实数据需在独立审查后引入；本 PR 无真实数据。
- base_common 仅用作 base；至少需要一个有效基础词，最低权重至少为 2，否则拒绝生成。权重是合成候选的保守整数裁剪，尚未测量实际 Rime Top-1 或词频分布。
- 仅支持私有、不被并发修改的临时工作区；输出目录必须是已存在安全父目录下的新目录，且在输入根之外；拒绝已有输出、不覆盖或跟随链接。生成失败不可消费未完成报告，使用全新目录重试。
- 拼音检查只验证普通话音节语法与字数；常见多音字与同词不同读音需明确复核，尚不证明每条读音正确。 
