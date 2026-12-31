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

## HAGEMI-IME-106: 异步 WinHTTP 候选实现（仍未开放真实云）

- 上述同步适配限制现由异步候选替代。生产 `kLiveBackendReviewed=false` 保持不变，即使调用方传 true 也不会创建网络句柄；后续正式启用另行审核和授权。主机、443/HTTPS、POST、路径、代理、证书、重定向/自动认证/ Cookie 白名单不变。
- `WINHTTP_FLAG_ASYNC`，每个请求单一驱动线程调用 Send/Receive/Read，回调仅投递单一完成事件；不会从回调递归调用 WinHTTP，不持有借用请求、父 cancel token 或协调器指针。等待使用同一 steady-clock deadline 和 5ms 轮询取消（不是每阶段重新计时）。过期/取消优先于就绪；中途失败清空响应；读上限每次最多剩余预算 + 1 字节以判断溢出。
- 请求句柄由驱动线程 RAII 关闭（不并行操作同一 handle）；状态另由 WinHTTP 回调持有一份共享引用，直到最后的 HANDLE_CLOSING 通知。发送/读取缓冲区在取消后的异步收尾仍有效；请求头发送完成后擦除，upload 收到 response headers 后擦除，异常/取消时最后释放擦除。收尾未释放的状态计入全局 32 个上限；超限拒绝，不产生无界 detached thread 或堆积。OS 句柄关闭调用仍为同步，不能宣称任意 OS stall 下绝对硬实时。
- 合成门禁：跨平台 mailbox 早到、误序、重复、迟到、取消/截止测试；Windows 测试只在 127.0.0.1 一次性监听随机端口，经过同一异步 Send/Receive/Read 与 close 收尾（合成 payload/无凭据），验证成功、超限、部分响应停滞的总截止、取消以及回调状态最终释放和容量限制。测试局部连接不经过生产 provider 白名单，也不将测试地址引入生产 transport 构造接口；不联通真实 API。真实 HTTPS、凭据、实际 Provider/TSF 集成另立门禁。WinHTTP 的 final callback/缓冲生命周期依据 Microsoft WinHttpCloseHandle、WinHttpSendRequest、WinHttpReadData 官方文档。

## HAGEMI-IME-107: 异步退出路径补强

- 生产默认调用仍固定为真实 WinHTTP API，门禁仍关闭。仅内部编译期调用边界用于确定性合成故障注入；没有公开的 URL、代理、任意端口或故障注入运行时配置。
- 托管 Windows 使用真实异步请求句柄及真实 closing 回调，覆盖接管 context 后发送前撤销、send/receive 同步拒绝（在 API 返回边界注入固定错误）；每个场景关闭后独立断言保留状态归零。三种故障注入均不发送 socket 请求；receive 同步拒绝先合成 inline SENDREQUEST_COMPLETE，再注入固定错误（托管 push/PR r2 曾因发送完成未到达而无法进入 receive 注入点，故不依赖对端时序）。真实 loopback 成功/停滞/取消用例仍通过实际 OS send/receive/read 回调；三种同步故障的真实 closing 回调及配额释放独立验证。
- 检查所有 WinHttpCloseHandle 返回值，失败累计无敏感数据的计数，句柄不盲目重试且绝不因 close 失败提前释放 callback-owned state。模拟一次失败验证计数、不重试和已注册 context 的 callback-owned state 确实保留；测试另行对未由假函数实际关闭的真实临时 request 执行唯一一次 OS close，最终通知释放配额。状态构造只允许静态 factory，避免绕开配额导致计数下溢。
- 追加 setup 各同步 API 之间的取消/总截止检查；回环测试记录测量值，计时覆盖 session/connect/request 初始化、异步等待及请求/父句柄关闭，而非仅 mailbox。停滞场景 1s 总预算、5s 阶段超时、实际返回 <3s 的隔离验收门禁；取消同样 <3s。该实测不代表任意 OS stall 的硬实时保证；真实 HTTPS/认证/实际用户运行仍需独立授权及验收。

## 单次请求正文清理（AI 后端）
HTTP 请求 body 可能包含用户联想输入、音频编码或转录文本。将
`ProviderHttpClient::send(HttpRequest&)` 明确为单次消费：成功、提前拒绝、
取消、超时和异常均在返回前擦除调用者交给此请求对象的有效正文与临时令牌。
`ValidatedHttpRequest` 仅构造一个同步受控的正文副本，析构时擦除副本。
原请求对象 move/replace 和析构也清理当前有效字节；新尝试须重新构建
正文与凭据，不得仅重填令牌重用上次正文。默认分配器的正文与凭据均
无分配 move 交接，防止半构造对象释放正文；移动构造/赋值均 noexcept。
ProviderRuntime 在准入验证和实际 wire 构造阶段均于首次敏感赋值前建立
清理守卫，验证/构造完毕即擦除。失败响应先擦除正文再设置错误类别，
成功响应归一化异常亦擦除。ProviderRuntime 使用 move 交接生成的 wire
body 并擦除其临时输入/响应正文。此处是拥有缓冲区的 best-effort
有效字节清理，不是 SSO、分配器历史存储、JSON DOM、第三方/OS 缓冲的完整
安全擦除证明；WinHTTP 真实能力门禁保持关闭。测试全部合成，不读取真实用户输入。
