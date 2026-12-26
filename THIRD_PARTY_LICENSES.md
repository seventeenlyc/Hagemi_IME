# 第三方依赖与许可证清单（HAGEMI-IME-001 / 方案 A：GPL-3.0）

本项目在拾柒于 2026-12-26 14:24 (UTC+8) 确认“开源，用小狼毫”后，整体路线切换为基于 **`rime/weasel`（`0.18.0` / `4a21139`）** 的衍生开源项目，遵循 **`GPL-3.0`**。

## 主上游与项目许可
| 组件 | 许可证 | 版本 / 来源 | 备注 |
| --- | --- | --- | --- |
| `rime/weasel`（小狼毫） | `GPL-3.0` | tag `0.18.0` (`4a21139`), `https://github.com/rime/weasel` | 保留原版权与 `LICENSE.txt`，分发时需提供完整对应源代码 |
| `Hagemi_IME` 衍生/新增模块 | `GPL-3.0` | 本仓库（`ai/HAGEMI-IME-001`） | 含原创占位主题、IPC/AI Worker 接口与隐私守护 |

## Weasel 0.18.0 上游引用的第三方开源组件（据上游 README 整理）
| 组件 | 许可证 |
| --- | --- |
| `Boost C++ Libraries` | Boost Software License |
| `curl` | MIT/X derivative license |
| `google-glog` | BSD 3-Clause License |
| `Google Test` | BSD 3-Clause License |
| `LevelDB` | BSD 3-Clause License |
| `librime` | BSD 3-Clause License |
| `marisa-trie` | BSD 2-Clause License, LGPL 2.1 |
| `OpenCC`（开放中文转换） | Apache License 2.0 |
| `plum` | GNU Lesser General Public License v3.0 |
| `WinSparkle` | MIT License |
| `yaml-cpp` | MIT License |
| `7-Zip` | GNU LGPLv2.1+ with unRAR restriction |

## 资产合规说明
- Phase 1 不包含任何未授权的本机或外网参考原图；UI 主题仅使用原创十六进制色板占位。
- 不包含任何真实 API Key、云端 SDK 凭据或付费调用依赖。

## 离线 Provider 适配器依赖
- nlohmann/json v3.12.0（MIT，固定单头 SHA-256 `aaf127c04cb31c406e5b04a63f1ae89369fccde6d8fa7cdda1ed4f32dfc5de63`），来源 https://github.com/nlohmann/json/tree/v3.12.0；原许可见 `src/provider_wire/LICENSE-nlohmann-json.MIT`。显式依赖获取脚本只下载并校验开源构建依赖，CMake 无隐式下载。当前模块不链接网络/凭据、不调用模型。
