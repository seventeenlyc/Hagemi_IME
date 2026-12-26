# Hagemi IME 隐私与安全边界（Phase 1）

## 1. 默认关闭的功能开关 (`feature_flags.hpp`)
- `enable_cloud_ai = false`：云端 AI 联想默认关闭。
- `enable_mic = false`：麦克风与 ASR 默认关闭，需用户显式开启。
- `enable_live = false`：Live 实时陪聊默认关闭。
- `enable_agent_write = false`：Agent 默认仅只读；任何写入/外部副作用需显式开关且用户二次审批。
- `max_context_chars = 64`：最小上下文窗口裁剪上限。

## 2. 敏感输入强制阻断 (`privacy_guard.hpp`)
- `is_password_field`、`is_sensitive_scope`、`is_private_window` 任一为 `true` 时，强制阻断云端 AI、本地 Mock IPC、麦克风及 Agent 调用。
- 后续在 Windows 11 x64 TSF 真机层接入时，将通过 `ITfContext` 输入作用域属性自动填充。

## 3. 凭据管理 (`credential_store.hpp`)
- 严禁在源码、测试、配置或日志中提交真实 API Key。
- 仅定义 `CredentialStore` 抽象接口（Windows 端预留 `WindowsCredentialStoreStub` 对接 Windows Credential Manager）。
