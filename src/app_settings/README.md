# HAGEMI-IME-002-SETTINGS（正式非机密设置契约）

- **目录**：`src/app_settings/`（独立 C++17 组件，零第三方依赖，未修改现有 UI / Worker / CI / TSF / Weasel 补丁）
- **基线**：`seventeenlyc/Hagemi_IME` `main @ 1cd3d81dd02ba48d6d1ea571b21c93ee3c0842f45254f2a2dc33f39d271d15a9`
- **默认状态**：**全部关闭（Fail-Closed）**，所有开关默认 `false`，`provider = mock_local`，`model_id = ""`，`max_context_chars = 0`。

## 文件清单

| 文件 | 职责 |
|---|---|
| `CMakeLists.txt` | 独立 C++17 接口库 `app_settings` 与测试目标 `test_app_settings` |
| `app_settings_types.hpp` | `AppSettings`（无任何机密/配置状态/网络地址字段）、`ProviderChoice`、`SettingsStatus`、`validate_settings()`、`is_valid_model_id_for_provider()` |
| `app_settings_codec.hpp` | 严格版本化 `key=value\n` 编解码（白名单 11 字段、去重、无控制字符、必须完整且以 `\n` 结尾、任何错误回落 `safe_defaults()`） |
| `app_settings_store.hpp` | 可注入隔离根目录与目标路径的线程安全持久化 `AppSettingsStore`（原子替换、RAII 清理临时文件、失败不覆盖既有有效配置） |
| `tests/test_app_settings.cpp` | Release-safe 单元测试（默认值、合法往返、异常/重复/截断/超长/版本不兼容、原子替换失败保护、并发） |

## 严格白名单字段（Schema v1）

`schema_version`（仅 `1`）、`ai_features_enabled`、`cloud_calls_enabled`、`include_context`、`voice_input_enabled`、`live_companion_enabled`、`screen_capture_enabled`、`doc_capture_enabled`、`provider`（仅 `mock_local` / `openai_compat` / `gemini_api`）、`model`（按 wire 契约校验，空或 `<= 128` 字符）、`max_context_chars`（`0..128`）。

**明确禁止**：不收录、不解析、不持久化 `api_key`、`api_key_configured`、自定义 `endpoint`/URL 或任何用户正文。错误信息仅返回固定静态类别字符串，绝不回显原始输入。

## 构建与测试

```bash
cmake -S src/app_settings -B build && cmake --build build --config Release && ctest --test-dir build --output-on-failure
```

## 未验证范围

- 当前 Linux 离线沙箱无 `cmake`、无 MSVC/Windows SDK，未实际执行 Windows 下 `MoveFileExW` 编译与 CI 检查；仅在 Linux `g++ 12.2.0` 下验证 Debug / Release (`-DNDEBUG`) / UBSan。
## QA hardening and operating boundary

The caller supplies an existing, private, stable directory and a direct ordinary
filename within it; no parent directories are created. POSIX uses anchored
directory-descriptor operations, rejects final links and non-regular files,
and exclusively creates same-directory temporary files (mode 0600). Windows
holds the directory open without sharing delete, rejects reparse points and
multi-link files, opens temporary files via CREATE_NEW, and uses same-volume
replacement. No hostile same-user or arbitrary ancestor namespace guarantee:
the caller owns the directory and keeps its ancestors stable. A successful
replacement is atomic at the directory-entry level, not a guarantee of
directory durability after unexpected power loss. Different instances in the same process serialize through one process-local
mutex, including readers. Separate processes may attempt replacement concurrently
(last successful replacement wins); successful opened readers observe a
complete old or new file. Replace error, including Windows sharing conflicts,
is reported without deleting the previous target. The test-only failure flag
acts before the replacement. The remote cloud switch requires a non-mock
provider and a nonempty model. Settings are preferences, not authorization to
capture context, open a microphone, execute actions or make network calls.

The QA regression uses unique disposable directories, run-time checks under
NDEBUG, same-directory temporary-name collision regression, hard-link refusal,
POSIX symbolic-link regression, and independent store instances. No live
service or real credentials are used.

## Explicit offline Worker integration

The optional test-only `hagemi_provider_fixture_worker` accepts
`--settings-fixture-root <existing isolated temp directory>`. It reads only
the requested `settings.cfg`, routes provider/model from the decoded settings
instead of guessing from input, and admits only the two synthetic models.
A test-only `SETTINGS_FIXTURE_CALLS` query counts actual fake transport
invocations, proving disabled/invalid inputs do not reach the transport.
All credentials stay synthetic in memory; surrounding text is never requested,
and there is no network. The normal worker does not support this option.
Legacy no-argument fixture behavior is preserved for the existing hosted
TSF regression; the explicit settings mode is a standalone child-process
test, not a claim that the native UI already supplies actual configuration.
