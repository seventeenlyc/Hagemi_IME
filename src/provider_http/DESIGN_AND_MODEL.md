# HAGEMI-IME-001-PROVIDER-HTTP 设计与安全模型（返工 r1）

- **目录**：`src/provider_http/`（独立 C++17 组件，零第三方依赖，未接入现有 Worker / TSF / 设置界面）
- **基线**：`seventeenlyc/Hagemi_IME` @ `f168e30d07c808107ebbd4d9856e641e744a870ea83cb2cdb18bfbb3bd5191c1`
- **默认状态**：**关闭（Fail-Closed）**，`HttpSecurityPolicy::enabled` 默认 `false`，`WinHttpTransport::allow_live_backend_` 默认 `false`。

## 文件清单

| 文件 | 职责 |
|---|---|
| `CMakeLists.txt` | 独立 C++17 接口库 `provider_http` 与测试目标 `test_provider_http`（Windows 自动链接 `winhttp`） |
| `provider_http_types.hpp` | 硬上限常量（`kHardMax*`）、`POST` + 明确推理路由白名单、头部白名单与大小写去重、单调 `CancelToken`、`HttpRequest` 禁复制与析构擦除、固定 token `debug_redacted_summary()`、固定 `error_category` |
| `provider_http_transport.hpp` | `ValidatedHttpRequest`（私有构造 + 只读 getter，仅 `ProviderHttpClient` 可构造）、`IHttpTransport` 接口、仅保留可变 `send(HttpRequest&, ...)` 并在非成功路径清空 `body` |
| `winhttp_transport.hpp` | 默认关闭的 WinHTTP 适配（二次校验 host/route/method/limits/deadline，严格检查 `WINHTTP_OPTION_REDIRECT_POLICY_NEVER` 与 `WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION`，绝不设置 `SECURITY_FLAG_IGNORE_*`） |
| `tests/test_provider_http.cpp` | 覆盖全部 QA 返工反例、边界与异常的 Release-safe 单元测试 |

## 返工修复摘要（r1）

1. **方法、路由、头部与硬上限**：仅允许 `HttpMethod::Post`；OpenAI 仅允许 `/v1/chat/completions` 与 `/v1/responses`，Gemini 仅允许 `/v1beta/models/<单段模型名>:generateContent`（禁 query/fragment/percent-encoding/穿越/其他端点）；头部仅允许 `Content-Type: application/json` 与 `Accept: application/json`（大小写去重，拒绝 `Cookie` 等一切其他头）；所有 `HttpLimits` 与请求上限受 `kHardMax*` 硬上限与 `int`/`DWORD` 溢出检查约束，`UINT32_MAX` timeout 与 `SIZE_MAX` `max_response_bytes` 直接拒绝。
2. **受控构造、只读接口与凭据清理**：`ValidatedHttpRequest` 仅由 `ProviderHttpClient` 构造且全部只读；`WinHttpTransport` 入口二次核验全部不变量并默认关闭（防止直接调用绕过）；移除 `send(const HttpRequest&)`，`HttpRequest` 禁复制且析构擦除 `ephemeral_api_key`；`debug_redacted_summary()` 仅输出固定枚举/状态 token；非成功响应一律清空 `body`，不保留自由文本 `transport_detail`，仅返回固定 `error_category`。
3. **WinHTTP 加固与取消/截止说明**：绝不放宽 TLS 证书；严格检查 redirect、cookie 与自动认证禁用返回值。`CancelToken` 移除 `reset()` 变为单调不可逆。**诚实边界**：同步 WinHTTP `WinHttpSendRequest`/`WinHttpReceiveResponse` 的超时是分阶段超时而非实时总墙钟中止，因此当前实际后端保持默认关闭，仅模拟与校验契约，不声称已具备异步实时取消。
4. **验证与未测范围**：Linux 离线沙箱通过 `g++ 12.2.0` 的 Debug / Release (`-DNDEBUG`) / UBSan 三组零警告验证；无 `cmake` 与 MSVC/Windows SDK，实际 Windows WinHTTP 编译由豆龙 CI 验证。

## 豆龙独立 QA 补强

原 r1 Debug/Release/UBSan 三组通过，但独立复现 WinHttpTransport(true) 可把未验收同步后端设为 active，空 body/缺少 JSON Content-Type 仍到 Fake，成功响应声明字节数与正文长度不符仍返回 ok。现强制未验收真实后端编译期能力关闭，runtime true 无效（Windows/Linux 均实测 Fake/禁用，不实际访问网络）；缺少 JSON 内容类型或空请求拒绝、成功响应声明大小需一致。临时密钥不复制进 ValidatedHttpRequest，借用只在同步可信调用内有效、不可移动/保留；请求移动先复制并清除原活跃字符，错误返回清空正文，移除清理过程可能分配的 shrink_to_fit；明确不保证清除调用者历史副本或系统内存。异常路径统一固定错误类别，取消与截止在调用前后检查。未来必须用真实异步取消/总时限和隔离测试重新批准编译期能力才能启用 WinHTTP，不允许把当前模型当可用云接口。最终 Linux Debug/Release/UBSan 三组通过；Windows/Linux CI 待验。
