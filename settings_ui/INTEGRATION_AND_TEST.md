# HAGEMI-IME-001-SETTINGS 独立配置边界、集成点与测试报告（返工 r1）

- **task_id**: `HAGEMI-IME-001-SETTINGS`
- **parent_task**: `HAGEMI-IME-001`（GPL-3.0 / 小狼毫路线）
- **repo**: `https://github.com/seventeenlyc/Hagemi_IME/tree/ai/HAGEMI-IME-001`
- **baseline_commit**: `3af80468487c456c9a1157b932503c5d7ecf37926cd670aee4f8c5097fe693dd`
- **rework_count**: `1`（唯一一次返工）
- **status**: 待 QA 复验

## 1. 返工修复对照（逐条对应豆龙修改清单）
1. **注入与反序列化 Fail-Closed 加固 (`settings_model.hpp`)**：
   - 新增严格单行白名单校验 `is_valid_model_name()`：ASCII 长度 `1..128`，仅允许 `[A-Za-z0-9._:/-]`，严禁换行符、控制字符、空格与 `=`。
   - 序列化入口 `serialize_mock_config()` 与 UI 保存入口 `sync_ui_to_cfg()` 均执行 `validate_and_normalize()`；不合法 `model_name` 安全回退至 `mock-suggest-v1` 并强制关闭 `enable_ai_suggest` 与 `enable_live_mode`。
   - 反序列化 `deserialize_mock_config()` 新增 `seen_keys` 与 `poisoned_keys`：遇重复权限/敏感键、非法布尔值或未知 `model_provider` 时，一律 Fail-Closed 重置为安全默认（绝不保留开启权限）。
   - 新增回归测试：换行注入、带 `=` / 空格 `model_name`、重复权限键、非法布尔值、未知 provider、无密钥云端 provider、非法目录写入失败及正常 round-trip。
2. **Release 安全测试与 CTest 注册 (`tests/test_settings_model.cpp`, `CMakeLists.txt`)**：
   - 将全部 `assert(...)` 替换为始终执行副作用并按非零退出的 `REQUIRE(cond, msg)` 宏，确保 `-DNDEBUG` / Release 下完整执行。
   - 在 `settings_ui/CMakeLists.txt` 中添加 `enable_testing()` 与 `add_test(NAME settings_model COMMAND test_settings_model)`。
3. **Win32 UI 交互与健壮性修复 (`settings_window_win32.cpp`)**：
   - 切换模拟密钥状态前先调用 `sync_ui_to_cfg()` 保留未保存编辑，再翻转状态并仅调用 `sync_status_and_deps_to_ui()` 刷新状态标签与依赖开关。
   - `IDC_CHK_AGENT_CONFIRM`（逐次确认）固定为勾选且禁用（`WS_DISABLED | BS_CHECKBOX`），用户无法在 UI 中将其勾成假。
   - `save_mock_config_to_file()` 失败时弹出明确错误对话框（`MB_ICONERROR`）；窗口类/主窗口/关键控件初始化失败时安全退出（返回非零）。
   - 全程保留显式 Mock 标签与「模拟，非真实凭据」提示，无真实凭据、网络或系统安装行为。
4. **`settings_mock.cfg` 用途与工作目录 / 写入失败行为说明**：
   - `settings_mock.cfg` 仅用于独立 Mock GUI 原型在无系统注册表/凭据库条件下验证配置重启持久化。
   - 使用相对路径 `./settings_mock.cfg`，不同工作目录（CWD）各自隔离互不影响。
   - 当工作目录只读、权限不足或路径不存在时，`save_mock_config_to_file()` 返回 `false`（不崩溃、不伪造成功），Win32 UI 弹出明确错误提示，内存状态保持不变。

## 2. 潜在后端集成点（Phase 2，当前不耦合）
| `settings_ui/settings_model.hpp` 字段 | 目标后端头文件与字段 | 说明 |
| --- | --- | --- |
| `enable_ai_suggest` | `src/ai_worker/feature_flags.hpp` -> `FeatureFlags::enable_cloud_ai` | 云端 AI 联想总开关 |
| `enable_mic_asr` | `src/ai_worker/feature_flags.hpp` -> `FeatureFlags::enable_mic` | 麦克风/ASR 显式开关 |
| `enable_live_mode` | `src/ai_worker/feature_flags.hpp` -> `FeatureFlags::enable_live` | Live 实时陪聊开关 |
| `enable_agent_write` | `src/ai_worker/feature_flags.hpp` -> `FeatureFlags::enable_agent_write` | Agent 写入开关（默认只读） |
| `max_context_chars` | `src/ai_worker/feature_flags.hpp` -> `FeatureFlags::max_context_chars` | 最小上下文上限 |
| `api_key_configured` | `src/ai_worker/credential_store.hpp` -> `CredentialStore::has_secret(key_name)` | 仅查询是否存在，UI 永不接触明文密钥 |

## 3. 实测记录（Linux 沙盒，`g++ -std=c++20 -Wall -Wextra -Wpedantic`，零警告）
```text
=== DEBUG BUILD & TEST ===
test_settings_model: ALL CHECKS PASSED (Release-safe REQUIRE)
=== RELEASE (-DNDEBUG) BUILD & TEST ===
test_settings_model: ALL CHECKS PASSED (Release-safe REQUIRE)
```

## 4. 未执行项
- 未在真实 Windows 11 x64 / MSVC 环境编译或运行 `settings_window_win32.cpp` 真实 GUI 与弹窗。
- 未执行任何系统凭据写入、网络请求、真实键盘读取、全局安装/注册或 GitHub 操作。

## 豆龙 QA 整合修正
- 配置文件读取限制 4096 字节，读取不完整或超限回退安全默认；上下文限制重复或非法时归零，避免扩大传输范围。
- 写入时显式 flush/close 后检查状态，避免把缓冲写失败误报成功；消息循环区分 GetMessageW 错误与正常退出。
- 模拟配置不得直接授权生产 Worker、真实网络、麦克风或 Agent；真实授权和凭据查询须独立验证。
