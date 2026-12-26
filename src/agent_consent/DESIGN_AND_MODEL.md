# HAGEMI-IME-001-AGENT-CONSENT — 设计说明与返工记录（rework_count: 1）

- **任务 ID**：`HAGEMI-IME-001-AGENT-CONSENT`
- **仓库与基线**：`seventeenlyc/Hagemi_IME`，`ai/HAGEMI-IME-001 @ 2c25e24312d9c4db6ff7b44372e5f1bbc914891d213466532631cbd5b25f0ee9`
- **隔离目录**：`src/agent_consent/`（纯内存 C++17，无外部依赖，未修改其他目录或 GitHub）
- **返工轮次**：`rework_count: 1`
- **状态**：`豆龙接管本地 QA 已通过，跨平台 CI 待验`

## 1. 架构定位声明

本组件是**纯内存、确定性的操作建议与一次性确认状态模型**，**不是**独立的跨进程安全授权机制。上层可信宿主必须：
1. 维护权威当前状态（`session_id`、`revision`、`scope`、`focus_id`、`permission_epoch`）并通过 `update_host_context()` 同步；
2. 向确认界面展示 `DisplayPlan` 中的完整 `immutable_payload`（而非仅摘要和哈希）；
3. 仅在真实用户确认后由可信宿主调用 `approve_proposal()`，并在执行前以权威当前状态与完整不可变计划调用 `consume_and_authorize()`。

## 2. 返工修复逐项核对（对应 QA 实测清单 1–5）

1. **执行开关生命周期**：`execution_enabled_` 默认 `false`；关闭期间禁止提交变更提案及签发执行确认（返回 `ExecutionDisabled`）；从 `ON -> OFF` 立即撤销全部活跃 `Pending` / `Approved` 项，重新开启绝不能复活旧项。只读建议在关闭期间仍可展示，但不可签发执行确认。
2. **宿主当前上下文与不可逆撤销**：新增 `update_host_context()` 与 `invalidate_all()`。任何上下文变更（会话/修订/范围/焦点/权限代次）均立即撤销全部活跃项；`consume_and_authorize()` 中任意上下文不匹配也立即撤销该项，回退旧上下文快照绝不能重新启用旧计划。
3. **实例隔离、全字段绑定、完整载荷逐字节校验与序号防溢出**：每个模型实例分配进程内唯一非零 `instance_id`；`ConsentToken` 绑定 `instance_id`、`token_id`、`proposal_id`、`action_kind`、`context`、`summary`、`payload_digest_hex`、`expires_at_ms`，消费时逐字段核验（跨实例 token 或篡改任何字段返回 `TokenInvalid`）。内部保存完整 `immutable_payload` 并在消费时逐字节比较（FNV-1a 仅作展示参考）。`proposal_seq_` 与 `token_seq_` 达到 `UINT64_MAX` 时拒绝分配，不复用编号。
4. **防溢出到期计算、时钟回退撤销与严格 UTF-8**：加法前检查 `ttl_ms > UINT64_MAX - now` 防止 `now = UINT64_MAX - 10, ttl = 1000` 绕回；无符号检测 `now < last_now_ms_` 时立即撤销全部活跃项并返回 `ClockRollback`。`token_id`、`summary`、`immutable_payload` 均严格限长并做 RFC-3629 UTF-8 校验，拒绝无效序列、控制符、BiDi/不可见格式符、纯空白概要、未知动作类型及空变更载荷。
5. **回归测试与无副作用断言**：已将 6 个反例全部纳入 `tests/test_agent_consent.cpp`，同时保留单次成功、8 线程并发仅 1 次成功、取消、关闭、状态变化不可复用、超/欠边界与到期、合法零副作用只读建议测试。

## 3. 构建与测试命令

```bash
# Debug
g++ -std=c++17 -g -O0 -pthread -Wall -Wextra -Wpedantic -I. tests/test_agent_consent.cpp -o /tmp/test_ac_dbg && /tmp/test_ac_dbg

# Release (-DNDEBUG)
g++ -std=c++17 -O2 -DNDEBUG -pthread -Wall -Wextra -Wpedantic -I. tests/test_agent_consent.cpp -o /tmp/test_ac_rel && /tmp/test_ac_rel

# UBSan
g++ -std=c++17 -g -O1 -fsanitize=undefined -fno-omit-frame-pointer -pthread -Wall -Wextra -Wpedantic -I. tests/test_agent_consent.cpp -o /tmp/test_ac_ubsan && /tmp/test_ac_ubsan
```

## 4. 未验证范围声明

- 离线 Linux 沙箱无 `cmake` 与 MSVC，CMake/MSVC Windows 编译及与真实 Worker/UI 的集成尚未执行。
- 本模型不含真实工具执行、文件操作、命令、网络或跨进程密码学令牌签名。

## 5. 豆龙独立 QA 补强

返工版本已修正先前关闭开关、上下文回退、令牌字段、时钟溢出和 UTF-8 的六组反例；独立 QA 另复现未发布宿主上下文仍可授权、无效上下文更新仍可使用旧令牌、焦点撤销后旧快照可再提交、只改实例字段可跨模型匹配同序号、不可见字符概要。

本次补强要求可信宿主先发布有效上下文；失焦/无效上下文立即撤销全部并清空可用上下文，下一次必须重新发布；实例限定 proposal/token ID 并防实例计数器回绕；批准 API 要求完整实际显示的 DisplayPlan 与内部记录逐字段及逐字节一致，不接受只传 ID。不可见字形补充拒绝默认忽略符、非字符；增加独立回归。Linux Debug、Release、UBSan 实测通过。

这仍是进程内纯状态模型，不是不可伪造的跨进程令牌。实际执行器必须在可信宿主内串行化权限/焦点更新、确认消费与执行启动，另外验证结构化工具、目标与参数；不可把模型返回 Ok 当作任意工具执行授权。本模块从未启动实际工具。
