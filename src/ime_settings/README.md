# Hagemi IME 完整输入法设置核心库 (`src/ime_settings/`)

跨平台、零第三方依赖的 C++17 输入法配置与词库管理核心库（支持 Linux & Windows Debug/Release），与既有 AI 非机密配置切片 `src/app_settings/` 完全解耦、零破坏。

## 模块职责

- `ime_settings_types.hpp`：完整 `ImeSettings` 配置契约（常规输入、智能纠错与 11 项细粒度模糊音、外观与候选窗、快捷键与标点、用户导入词库包元数据、AI 助手只读预览占位清单）。AI 开关在当前阶段强制锁定关闭，严禁收录 API Key 或自定义端点 URL。
- `ime_settings_codec.hpp`：严格版本化 `hagemi_ime_settings.cfg` 编解码（白名单校验、防重复、防截断、错误 fail-closed 回退安全默认值）。
- `dict_importer.hpp`：离线内存安全多格式词库解析器：
  - **搜狗 `.scel` 细胞词库**（UTF-16LE 二进制魔数、元数据、`0x1540` 拼音表、`0x2628` 词组表与 `DELTBL` 黑名单边界校验）
  - **Rime `.dict.yaml`**
  - **通用制表符/空格 `.txt` / `.tsv`**（自动识别 UTF-8 BOM / UTF-16LE BOM）
  - **搜狗 / 微软 / 微信自定义短语文本**（`编码,位置=短语` 与 Rime `stabledb` 制表符格式）
- `rime_config_emitter.hpp`：确定性渲染 `default.custom.yaml`、`hagemi_pinyin_simp.custom.yaml`、`weasel.custom.yaml`、`hagemi_user_imported.dict.yaml`、`hagemi_custom_phrases.txt`，并提供防重解析点/防路径穿越的原子落盘管理器 `ImeSettingsManager`。

## 离线测试

```bash
cmake -S src/ime_settings -B build-ime-settings -DCMAKE_BUILD_TYPE=Release
cmake --build build-ime-settings --config Release
ctest --test-dir build-ime-settings -C Release --output-on-failure
```
