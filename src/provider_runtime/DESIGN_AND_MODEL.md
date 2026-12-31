# HAGEMI-IME-001-PROVIDER-RUNTIME 设计与安全模型（返工 r1）

- **目录**：`src/provider_runtime/`（独立 C++17 离线协调组件，只读复用 `../provider_wire/`、`../provider_http/`、`../config_store/`，零修改上述三目录）
- **基线**：`seventeenlyc/Hagemi_IME` @ `9798e06aec320a8e9b50a0d8704093be407024f9d1bc35264e5f93c6e8896bc7`
- **默认状态**：**关闭（Fail-Closed）**，`RuntimeConfig::enabled`、`openai_enabled`、`gemini_enabled` 默认均为 `false`。

## 文件清单

| 文件 | 职责 |
|---|---|
| `CMakeLists.txt` | 独立 C++17 接口库、`test_provider_runtime` 及显式可选 `test_provider_runtime_real_wire`（`nlohmann_json 3.12.0`，不暗中下载） |
| `provider_runtime_types.hpp` | 硬上限常量（`kHardMax*`）、配置与作用域密钥校验、Gemini `models/` 单段规范化、候选 provenance 与 `IWireCodec` |
| `provider_runtime_coordinator.hpp` | 单调内部 `config_gen_`/`context_gen_`、4 节点状态复核、失败计数代次隔离、`can_display_result` 宿主展示校验与剩余墙钟截止时间透传 |
| `tests/test_provider_runtime.cpp` | 零外部依赖单元测试（含全部 QA 返工反例回归） |
| `tests/test_provider_runtime_real_wire.cpp` | 真实 `provider_wire_adapter.hpp` + `FakeTransport` + `InMemoryConfigStore` 合成集成测试（QA 使用已固定头文件进行实际离线联调） |

## 返工修复摘要（r1）

1. **单调内部代次与 4 节点复核**：完全摒弃可回退的外部 `config_version`，改用内部单调 `config_gen_` 与 `context_gen_`（达 `UINT64_MAX` 失败关闭）；`1 -> 2(off) -> 1(on)` 回切后旧请求永久失效；在准入、读凭据前、构建后派发前、返回后 4 节点核验最新代次（不持锁跨外部回调），旧代次失败不污染新代次连续失败计数。`RuntimeResult` 携带 `instance_id`、`config_generation`、`context_generation`、`expires_at_ms`，并提供 `can_display_result()`。
2. **契约对齐与前置校验**：OpenAI 限定 `/v1/chat/completions`（拒绝 `/v1/responses`）；Gemini 规范化可选单次 `models/` 前缀并限制为单段模型名；读凭据前先执行 `provider_wire::validate_request_input()`；构建后核验 `provider`/`model_id`/`request_id`/`max_output_tokens`，返回后核验 `request_id`/`cancelled`。
3. **硬上限、密钥作用域、不重置预算与剩余截止时间**：`validate_runtime_config()` 强校验全部 `kHardMax*` 与固定凭据键（`openai/api_key`、`gemini/api_key`）；`total_requests_` 与 `session_request_counts_` 不因配置或上下文切换清零并防溢出；派发前按剩余墙钟时间计算 `http_req.timeout_ms`（不足 `kHardMinTimeoutMs` 直接 `Timeout`）。
4. **真实 wire 集成测试**：已提供 `tests/test_provider_runtime_real_wire.cpp`（包装真实 `provider_wire_adapter.hpp`）。因当前离线沙箱无 `nlohmann_json 3.12.0` 与 `cmake`，该集成测试尚未在本地执行，明确标注**待豆龙 CI 运行**，不将 `FakeWireCodec` 视为真实联调。

## 豆龙复核后的边界

原 r1 真实 wire 测试的 parse_response 参数顺序无法编译，已按实际接口修正。固定 JSON 头文件通过显式 include 路径及 SHA-256 校验；真实两家协议分别验证确切候选，使用合成响应与内存凭据。新增最终 validated transport 边界复核；配置、上下文、最新请求与期限须在分发线性化点一致，已开始的同步离线回调不持状态锁，返回后再核验；不代表真实网络可中断。失败计数只更新当前配置、上下文与最新请求；发布候选时保存完整精确结果，展示前核对副本及实际单调期限。禁止将此模型作为真实网络、凭据或 TSF 的生产集成；切换真实传输仍需独立全程取消及总截止验证。

## In-flight cooperative cancellation

Each admitted request owns a scoped cancellation token linked to its caller's
borrowed token. The fixed-capacity coordinator tracks only active scoped tokens
under its state mutex. Reload (including invalid settings), context publication,
focus invalidation and admission of a newer request signal all prior tokens
before publishing the new state. Rejected requests do not supersede existing
ones; rejected requests also do not occupy tracked session capacity. Caller
tokens are never mutated and only the coordinator may construct a linked
child token. Slot removal precedes token destruction,
including exceptions. The transport must observe the token during I/O; transport
callbacks must not retain references after returning. Existing generation checks
remain the final authority for dropped-result classification and display, even
if a transport ignores cancellation. This is tested with synthetic cooperative
transport callbacks, not actual network cancellation or a real user credential.
The existing synchronous WinHTTP backend remains compile-time disabled pending
independent async transport and end-to-end deadline acceptance.

## HAGEMI-IME-108: 真实 Worker 接入前的设置与准入绑定

- `RuntimeConfig.require_authority_binding` 打开时，有效配置须唯一选中 OpenAI 或 Gemini、绑定已规范化模型名；禁用时保持 fail-closed。Legacy 零网络模型测试仍可用未绑定模式；同一实例一旦要求绑定（包括无效/关闭配置），后续 unbound reload 永久拒绝降级并取消旧请求，只有新合法 bound 配置可恢复。Worker 候选路径必须经 `ai_worker/provider_worker_config.hpp` 从可信 AppSettings 解码/校验后派生，禁止从拼音请求、环境变量、模型响应或自由 URL 决定 Provider/模型。
- `current_authority_stamp()` 在同一 runtime mutex 下观察 instance/config/context 三元组。调用方和 request 的 session/revision/request_seq 一并绑定。协调器在准入临界区原子复核：缺失/部分 stamp、旧实例/配置/上下文、错误 Provider/模型、试图加入周边文本全部拒绝；在消耗预算、占用追踪槽、读取凭据、调用 transport 之前拒绝。现有在途取消及展示二次核验照旧。Gemini 可在输入侧带一次 models/ 前缀，配置绑定和实际路由均为规范化单段。
- 现有真实离线 Worker fixture 改用同一配置派生与请求绑定，实际显式 settings-root 路径选中配置指定模型，合成兼容入口不代表生产选择逻辑。真实 Worker 可执行程序目前仍是原 mock 入口，持久 authority/命名管道和真实 live gating 后续接入；stamp 是同进程防陈旧标识而非凭据或对外 IPC 身份认证。此切片未接真实账户/云端、未改变 UI/安装/字库。
- 测试：缺 stamp、伪造实例/上下文、同配置 reload 生成新代次、模型/provider 篡改、禁用、双 provider 冲突和周边文本拒绝，无预算/credential read/query/transport 调用（计数型 store）；部分 stamp、include_context=false 但非空文本和未绑定降级也拒绝；新鲜请求正常，旧候选作废。设置适配校验无效 profile、Gemini 规范化、单一 provider、master off；原真实 wire 与 Worker executable synthetic Python 测试保留。所有测试仅合成输入。

## HAGEMI-IME-109: 持久普通 Worker 权限会话（同进程闭环）

- `ProviderWorkerSession` 持有私有、从构造即绑定模式且默认关闭的 runtime。调用方固定提供受信任的 AppSettingsStore（只读）及依赖，显式 reload 才可发布有效配置；不接受请求携带配置路径、provider/model、URL、凭据、焦点授权或周边文本。可信焦点更新单独调用。
- reload 先在锁下关闭 wrapper 并撤销 runtime 的所有旧代次，再读真实设置文件、验证、发布单 provider/model；缺失、损坏、master/cloud 关闭、配置无效、runtime 拒绝均保持 OFF。显式 revoke 不写磁盘；后续可信 reload 才能恢复新代次。预算存在同一实例内且不因 reload 重置。
- Worker 请求仅绑定 stamp + session/revision/sequence/id + 最小拼音；wrapper 锁下构建来自当前 profile 的请求，释放锁再调 runtime。reload/focus/revoke 介于二者间时 runtime 原子准入 stamp 检查拒绝，已准入则取消。返回候选再检查可展示性，显示/提交方仍须核验（不能将同进程 stamp 当作 IPC 身份认证）。
- 显式隔离 settings-root 的真实 offline Worker fixture 通过此 session 走同一设置适配/业务路径，真实生产 Worker 仍为 mock；legacy 无配置模式保持合成测试。fixture 仅内存合成密钥和虚假 transport，真实 Live/WinHTTP 仍关闭，暂无正式命名管道/跨子进程权威。
- 隔离测试创建独有临时目录和合成设置，无真实用户输入/文件/凭据；同配置 reload、provider 切换、显式 revoke、focus 丢失、损坏配置和 master OFF 下旧请求/候选失效，零额外凭据调用；活跃合成 transport 收到 reload 取消，初始 disabled/invalid bound 实例不能降级。后续需在实际 broker 中建立已认证、会话隔离的 IPC 和受控 Worker 启动，再进行独立真实云启用决策。
