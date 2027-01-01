# HAGEMI-IME-001-VOICE-SESSION — 设计说明与返工记录（rework_count: 1）

- **任务 ID**：`HAGEMI-IME-001-VOICE-SESSION`
- **仓库与基线**：`seventeenlyc/Hagemi_IME`，`a1d581b9bbd38c2394e7537139c713393eae3e9a6648a77e5b307a3aca894ca9`
- **隔离目录**：`src/voice_session/`（纯内存 C++17，无外部依赖，未修改其他目录或 GitHub）
- **返工轮次**：`rework_count: 1`
- **状态**：`待 QA 验证`

## 1. 定位声明

本组件为**可信宿主内的纯内存状态模型**，不是跨进程凭证或真实设备驱动。实际期限与音频/界面生命周期由可信宿主定时驱动；虚拟识别候选携带 `instance_id`、`kind`、`session_seq`、`result_seq`、`expires_at_ms` 且 `direct_commit_allowed` 恒为 `false`，宿主展示前必须再次核验有效性。

## 2. 返工修复逐项核对（对应 QA 清单 1–5）

1. **无效宿主/焦点事件与分通道权限**：`HostContext` 增加 `asr_permission_granted` 与 `live_permission_granted`（默认 `false`）。`update_host_context()` 收到无效上下文或 `on_focus_change()` 收到空/非法 focus 时，立即清空 `has_host_context_` 并终止全部活跃会话及撤销待确认令牌，直到重新发布有效宿主才允许发起新确认。
2. **实例限定确认/会话 ID 与防回绕**：`token_id` 与 `session_label` 均内嵌 `inst<id>_` 前缀；`start_session()`、`accept_audio_frame()`、`ingest_virtual_result()` 全量校验 `instance_id` + `token_id`/`session_label`（修改 A 的 `instance_id` 为 B 仍会被拒绝）。实例计数达到 `UINT64_MAX` 时返回 `0`（失败关闭，不回绕）。
3. **PCM16 累计采样时长预算与单调序号**：`accept_audio_frame()` 按 PCM16 采样数向上取整累计 `accumulated_audio_ms`（500ms 会话最多接收 5 个 100ms 帧，第 6 帧立即触发 `DurationExceeded` 并结束会话）。帧与结果均强制严格递增单调序号（`frame_seq` / `result_seq`），重复或乱序返回 `OutOfOrderSequence`；失效会话仅丢弃，不影响新会话或另一通道。
4. **自动到期清理**：新增 `tick()`，且 `indicators()` 内部执行到期/时钟回退清理，到期或回退后指标立即清零且不得接收旧帧或旧结果。
5. **不可见字符与非字符过滤**：补充拒绝 `U+034F`（CGJ）、`U+115F`/`U+1160`/`U+3164`/`U+FFA0` 填充符、`U+17B4`/`U+17B5`、`U+FE00..U+FE0F` 变体选择符及全部 Unicode 非字符（`U+FDD0..U+FDEF` 与 `xFFFE`/`xFFFF`）。

## 3. 构建与测试命令

```bash
# Debug
g++ -std=c++17 -g -O0 -pthread -Wall -Wextra -Wpedantic -I. tests/test_voice_session.cpp -o /tmp/test_vs_dbg && /tmp/test_vs_dbg

# Release (-DNDEBUG)
g++ -std=c++17 -O2 -DNDEBUG -pthread -Wall -Wextra -Wpedantic -I. tests/test_voice_session.cpp -o /tmp/test_vs_rel && /tmp/test_vs_rel

# UBSan
g++ -std=c++17 -g -O1 -fsanitize=undefined -fno-omit-frame-pointer -pthread -Wall -Wextra -Wpedantic -I. tests/test_voice_session.cpp -o /tmp/test_vs_ubsan && /tmp/test_vs_ubsan
```

## 4. 未测范围

- 离线 Linux 沙箱无 `cmake` 与 MSVC，CMake/MSVC Windows 编译及宿主集成尚未实测。
- 未采集真实音频、屏幕或文档，未连接服务或操作 GitHub。

## 5. 豆龙独立 QA 补强

原 r1 Debug/Release/UBSan 均通过，但独立复测确认合法焦点变化和授权事件后仍可直接发起确认、时钟回退恢复后仍可复用旧宿主、Unicode Tag 不可见文本可作为候选，且无可信宿主可调用的候选最新性检查。现补强：任意焦点及权限事件、时钟回退后清除有效宿主、必须重新发布；配置无效时停止对应会话、待确认到期 tick 清除；只保留最新限长候选并由 candidate_is_current() 重新校验精确全文、实例/会话/结果序号、期限、当前权限和状态，不允许直接上屏。补充拒绝更多默认忽略字符。新增独立 QA 回归，Linux Debug/Release/UBSan 三组通过；Windows/Linux CI 待验。真实执行器还需可信宿主串行化设备生命周期与显示动作，绝非跨进程凭证或真实语音功能。

## Settings-bound offline voice authority

The explicit `SettingsBoundOfflineFixture` mode binds the existing in-memory
voice model to a trusted owner-supplied, non-secret `AppSettings` publication.
This is an offline fixture contract, **not** the production settings broker,
new disk writer, credential access, IPC authentication, or hardware permission.
The owner must provide a monotonically increasing source instance and a
strictly increasing generation per source, a successful settings-load flag
and an absolute monotonic expiry no more than 10 seconds in the future.
Every new publication invalidates both prior active sessions and pending
confirmations, even if settings are unchanged. Invalid/replayed/old/expired
or rollback observations revoke the bound grant; a failed new generation
cannot be replayed. Explicit disable/revoke is not a disk write and a legacy
`set_enabled(true)` cannot bypass the bound mode. Recovery needs a fresh
higher generation (or newer source) and fresh host context after clock
rollback, plus new explicit consent.

ASR and Live cloud-shaped synthetic adapters both require master+cloud and
valid Gemini settings/model; their feature switches remain independent.
The model accepts only its exact normalized configured model at the same
locked confirmation-consumption step; ASR and Live session adapters forward
the requested model. All existing model candidate, frame and current-session
checks observe the absolute settings cutoff. Settings do not grant host
permission, device consent, or actual backend access. The model's existing
unbound legacy mode is retained for pre-existing synthetic unit fixtures,
never a real service enable path. Tests cover replay, source rollover,
invalid settings, clock rollback, UTC-independent deadlines, independent
flags, wrong model and old candidate/confirmation rejection. Actual ASR and
Live synthetic drivers are exercised during settings revocation and expiry;
pending Live playback and capture are discarded by the serialized owner.
Blocked ASR exchange results are rejected, not a claim of physical network
cancellation. A production source must bind authenticated broker identity and
real protected settings readback; external requests remain disabled.
