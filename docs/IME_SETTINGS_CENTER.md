# Hagemi IME 输入法设置中心 (`HAGEMI-IME-111-IME-SETTINGS`)

对标微软拼音、搜狗输入法与微信输入法设计的原生 Windows 设置中心，由跨平台核心库 `src/ime_settings/` 与零外部运行时依赖的原生 Win32 界面 `native/settings_app/`（`HagemiIME-Settings.exe`）组成。

## 功能架构（7 大设置页）

1. **常规输入**：初始中/英、半/全角、中/英标点；左右 Shift 行为（`commit_code` / `commit_text` / `inline_ascii` / `clear` / `noop`）；动态词频自学习、编码补全、Octagram 语境联想、中英混输英文词库（`hagemi_english`）开关。
2. **智能纠错与模糊音**：
   - 默认启用经 395-case 4-Arm 真实 `librime 1.19.0` 实测验证的 `smart` 档位（`translator/enable_correction: true` + 6 条零冲突换位，解决 `jaixin → 开心`、`shiujiao → 睡觉` 等）。
   - 提供模糊音总开关与 11 项细粒度精准 `fuzz/` 勾选（平翘舌 3 项、前后鼻音 3 项保护 `ian/uan/yan/wan` 支持 `zenjin → 震惊`、方言扩展 5 项），以及进阶「仅词组模糊」（附单字母影响说明）。
3. **词库与自定义短语**：
   - 原生文件选择框支持离线安全导入：
     - **搜狗 `.scel` 二进制细胞词库**（UTF-16LE 魔数/拼音表/词组表/`DELTBL` 完整边界校验）
     - **Rime `.dict.yaml`**
     - **通用 `.tsv` / `.txt` 词表**（自动识别 UTF-8 / UTF-16LE BOM）
     - **搜狗 / 微信 / 微软自定义短语文本**（`编码,位置=短语` 与 `stabledb` 制表符格式）
   - 支持按词库包查看条数、单独启用/停用、删除与导出备份；聚合生成 `hagemi_user_imported.dict.yaml` 挂载至 `translator/packs`，不污染主词库表。
   - 自定义短语支持界面增/删/改、导入与导出，通过 Rime `stabledb`（`hagemi_custom_phrases.txt`、`initial_quality: 99`）稳定置顶。
4. **外观与候选窗**：跟随系统 Fluent 浅/深、固定 Fluent 浅/深、哈基米浅/暗紫共 5 套主题选择；横排/竖排；每页候选词 5–9 个；字体与字号（11–22 pt）；窗口圆角（0–16 px）；行内预编辑、鼠标滚轮翻页、托盘图标开关。
5. **快捷键与标点**：`- / =`、`, / .`、`[ / ]` 翻页键独立开关、自定义短语开关与常用快捷键速查。
6. **AI 助手（开发中 · 预览占位）**：完整呈现未来 AI 能力入口（候选栏续写联想、语义纠偏润色、快捷翻译、语音 ASR、Live 陪伴、隐私上下文），当前阶段全部强制锁定关闭、不收录 API Key、不发起任何网络请求。
7. **维护与关于**：一键「保存并立即应用」（原子写入全部 `.custom.yaml` 并调用同目录 `HagemiIME-Launcher.exe --deploy --quiet` / `WeaselDeployer.exe /deploy`）、打开用户配置目录、唤起用户词典管理与恢复默认设置。

## 验证覆盖

- 跨平台 C++17 核心单测（Ubuntu & Windows Debug/Release）：`src/ime_settings/tests/test_ime_settings.cpp`、`test_dict_importer.cpp`（含合成 `.scel` 正常解析与截断/越界/畸形魔数负向防御）。
- 原生 Windows GUI 编译验证：`native/settings_app/`（x64 `/MT /W4`）。
- 托管 Windows 真实 `librime 1.19.0` 端到端实测（`.github/workflows/ime-settings-ci.yml` → `hagemi_settings_rime_probe.exe`）：实证 `.scel` 导入词条 Top-1、自定义短语 Top-1、`jaixin → 开心`、`zenjin → 震惊`、英文兜底开关与 `page_size` 在真实 `rime.dll` 中完全生效。
