# 首批独立现代词条候选说明 (`HAGEMI-IME-094-MODERN-CURATED-SEED`)

- **版本**: `0.1.0-seed`
- **生成日期**: `2026-12-30` (UTC+8)
- **许可说明**: 仓库现有 README/LICENSE 为 `GPL-3.0`；本文件为项目独立整理的候选数据，拟沿用项目现有许可 `GPL-3.0`，正式授权与分发仍由项目维护者决定（不擅自断言 `or-later` 变更或外部许可已确定）。
- **词条总数**: **225 条**（`modern_general.tsv` **90 条**，`modern_tech.tsv` **135 条**）

## 一、来源声明与红线
1. **全部为项目独立原创整理**：仅依据公开现代汉语日常/办公/校园与通用科技概念由模型与规则审校整理，**严禁且未抄录**腾讯、雾凇、白霜、万象、THUOCL 或任何其他第三方词表原文、频数或派生清单。
2. **零用户隐私数据**：未使用任何用户真实输入历史或私有语料。
3. **优先级 ≠ 语料频率**：第 3 列 `1–100` 为人工分层优先级（用于后续隔离构建测试与封顶验证），**绝非真实语料词频**。

## 二、格式与审核方法
- 编码：UTF-8 无 BOM、LF（`\n`）、无标题行、无空行。
- 列格式：`词形\t无声调空格分隔全拼\t人工优先级[\ttrue]`。
- 自动静态检查：NFC 归一化、2–8 个纯简体汉字、音节数严格等于字数、无重复 `(word, pinyin)`（文件内与跨文件均零重复）。
- 多音字人工/语义核准：凡包含 `重 / 长 / 行 / 发 / 调 / 数 / 模 / 解 / 参 / 度` 的词条均已逐条核对语义并标记第 4 列为 `true`。

## 三、多音字逐条释读（共 42 条）

| 词形 | 审校拼音 | 优先级 | 释读依据 |
| --- | --- | --- | --- |
| `电子发票` | `dian zi fa piao` | 88 | 发→fā（发票） |
| `年度复盘` | `nian du fu pan` | 79 | 度→dù（年度） |
| `点赞转发` | `dian zan zhuan fa` | 84 | 发→fā（转发） |
| `夜间模式` | `ye jian mo shi` | 84 | 模→mó（模式） |
| `护眼模式` | `hu yan mo shi` | 82 | 模→mó（模式） |
| `指纹解锁` | `zhi wen jie suo` | 84 | 解→jiě（解锁） |
| `双重验证` | `shuang chong yan zheng` | 80 | 重→chóng（双重） |
| `低碳出行` | `di tan chu xing` | 76 | 行→xíng（出行） |
| `长途拼车` | `chang tu pin che` | 70 | 长→cháng（长途） |
| `调度中心` | `diao du zhong xin` | 72 | 调→diào（调度）；度→dù（调度） |
| `深度学习` | `shen du xue xi` | 91 | 度→dù（深度） |
| `大语言模型` | `da yu yan mo xing` | 92 | 模→mó（模型） |
| `多模态模型` | `duo mo tai mo xing` | 86 | 模→mó（模态、模型） |
| `模型微调` | `mo xing wei tiao` | 87 | 模→mó（模型）；调→tiáo（微调） |
| `模型量化` | `mo xing liang hua` | 84 | 模→mó（模型） |
| `模型蒸馏` | `mo xing zheng liu` | 81 | 模→mó（模型） |
| `参数规模` | `can shu gui mo` | 83 | 参→cān（参数）；数→shù（参数）；模→mó（规模） |
| `超参数` | `chao can shu` | 82 | 参→cān（超参数）；数→shù（超参数） |
| `向量数据库` | `xiang liang shu ju ku` | 86 | 数→shù（数据库） |
| `预训练权重` | `yu xun lian quan zhong` | 78 | 重→zhòng（权重） |
| `损失函数` | `sun shi han shu` | 80 | 数→shù（函数） |
| `梯度下降` | `ti du xia jiang` | 80 | 度→dù（梯度） |
| `灰度发布` | `hui du fa bu` | 84 | 度→dù（灰度）；发→fā（发布） |
| `动态调试` | `dong tai tiao shi` | 81 | 调→tiáo（调试） |
| `断点调试` | `duan dian tiao shi` | 83 | 调→tiáo（调试） |
| `并发编程` | `bing fa bian cheng` | 84 | 发→fā（并发） |
| `数据分片` | `shu ju fen pian` | 80 | 数→shù（数据） |
| `冲突解决` | `chong tu jie jue` | 83 | 解→jiě（解决） |
| `命令行工具` | `ming ling hang gong ju` | 84 | 行→háng（命令行） |
| `脚本执行` | `jiao ben zhi xing` | 82 | 行→xíng（执行） |
| `全栈开发` | `quan zhan kai fa` | 84 | 发→fā（开发） |
| `深色模式` | `shen se mo shi` | 84 | 模→mó（模式） |
| `数据包` | `shu ju bao` | 82 | 数→shù（数据） |
| `域名解析` | `yu ming jie xi` | 83 | 解→jiě（解析） |
| `长连接` | `chang lian jie` | 82 | 长→cháng（长连接） |
| `数字孪生` | `shu zi luan sheng` | 78 | 数→shù（数字） |
| `数据脱敏` | `shu ju tuo min` | 81 | 数→shù（数据） |
| `并行计算` | `bing xing ji suan` | 80 | 行→xíng（并行） |
| `调参优化` | `tiao can you hua` | 82 | 调→tiáo（调参）；参→cān（调参） |
| `发版清单` | `fa ban qing dan` | 80 | 发→fā（发版） |
| `重构模块` | `chong gou mo kuai` | 82 | 重→chóng（重构）；模→mó（模块） |
| `模块化设计` | `mo kuai hua she ji` | 81 | 模→mó（模块） |

## 四、局限与未来扩展
- **未验证真实 Rime 部署**：本交付仅完成静态格式、编码、去重与拼音一致性检查，**尚未接入 `luna_pinyin` 构建工具或运行真实 Rime 评测**。
- **覆盖面有限**：当前 225 条为首批高质量种子词，不代表真实长尾现代词覆盖率；后续可由豆龙在合法授权来源确认后，结合 holdout 评测集与 A/B 回归逐步扩充。
