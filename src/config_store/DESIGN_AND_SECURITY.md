# HAGEMI-IME-001-CONFIG-STORE — 设计、安全边界与返工说明（rework_count: 1）

- **任务 ID**：`HAGEMI-IME-001-CONFIG-STORE`
- **仓库与基线**：`seventeenlyc/Hagemi_IME`，`ai/HAGEMI-IME-001 @ d28ffb5f82552d89ea5ae6fcffe4f670dba1a217c8af03b7817079b0bf12a985`
- **隔离目录**：`src/config_store/`（未修改设置界面、Worker、TSF 或 GitHub，无外部网络调用）
- **返工轮次**：`rework_count: 1`
- **状态**：`待 QA 验证`

## 1. 微软官方文档参考（核验日期：2026-12-26）

- `CredWriteW`：`https://learn.microsoft.com/en-us/windows/win32/api/wincred/nf-wincred-credwritew`
- `Wincred.h`（`CredReadW` / `CredDeleteW` / `CredFree`）：`https://learn.microsoft.com/en-us/windows/win32/api/wincred/`
- `CREDENTIALW`（明确 `TargetName` 不区分大小写）：`https://learn.microsoft.com/en-us/windows/win32/api/wincred/ns-wincred-credentialw`
- `SecureZeroMemory`：`https://learn.microsoft.com/en-us/previous-versions/windows/desktop/legacy/aa366877(v=vs.85)`

## 2. 返工修复清单逐项说明

1. **`SecretBuffer` 空指针与分配前长度限制**：`equals_bytes(ptr, len)` 先判空（`nullptr` 绝不解引用，修复 1 字节缓冲下 `equals_bytes(nullptr, 1)` 触发 UBSan 空指针读取）；新增 `try_from_bytes()` / `try_from_string()` 在任何内存分配/复制前强制检查 `ptr != nullptr && 1 <= len <= 2048`，超界（如 4096 字节）直接返回失败/空缓冲，不先分配再拒绝。
2. **大小写一致性（对齐 `CREDENTIALW.TargetName` 不区分大小写）**：命名空间前缀改为 `hagemi_ime/v1/`，`service`（`[a-z0-9_-]{1,32}`）与 `name`（`[a-z0-9._-]{1,64}`）均强制纯小写白名单，拒绝任何大写字母（`Foo`/`API_KEY`/`OpenAI`），保证内存实现与 Windows Credential Manager 行为完全一致且跨服务严格隔离。
3. **Windows 读取/状态严格校验、RAII 清理与 Worker/UI 分离**：`WinCredentialStore` 通过内部 `CredHandleGuard` RAII 类保证每次 `CredReadW` 成功返回的缓冲在所有退出路径（包括校验或构造失败）均先 `SecureZeroMemory` 再 `CredFree`；`read()` 与 `query_status()` 均校验 `Type == CRED_TYPE_GENERIC`、`CredentialBlob != nullptr`、长度 `1..2048` 且无控制字符，异常/空内容返回 `BackendError`（绝不返回 `Ok` 或 `configured=true`）。状态查询 `IConfigStatusQuery` 仅由 Worker 持有并向界面返回布尔状态，界面不直接访问 `IConfigStore`。所有路径均不打印任何值。
4. **Windows 实测环境四重门禁与 RAII 清理**：`HAGEMI_ALLOW_ISOLATED_WIN_CRED_TEST=1` 时同时校验 `GITHUB_ACTIONS=true`、`RUNNER_ENVIRONMENT=github-hosted`、`GITHUB_REPOSITORY=seventeenlyc/Hagemi_IME`；若旗标开启但任一环境条件不符则明确拒绝并退出（退出码 `2`）。唯一合成测试项写前确认 `NotFound`，`IsolatedCredCleanup` RAII 保证仅清理本轮成功创建的项且任意断言失败仍执行清理，清理后复查 `NotFound` 与 `configured=false`。
5. **无副作用断言与真实测试记录**：`REQUIRE` 先求值并缓存布尔结果，不受 `-DNDEBUG` 影响。

## 3. 安全边界声明（同一账户）

- `CRED_TYPE_GENERIC` + `CRED_PERSIST_LOCAL_MACHINE` 可防其他 OS 账户访问及明文落盘，但**同一 Windows 用户账户下运行的任意进程均可访问该用户凭据保险箱**；本组件不承诺防御同账户下的恶意进程。

## 4. 构建与测试命令

```bash
# Debug
g++ -std=c++17 -g -O0 -Wall -Wextra -Wpedantic -I. tests/test_config_store.cpp -o /tmp/test_cs_dbg && /tmp/test_cs_dbg

# Release (-DNDEBUG)
g++ -std=c++17 -O2 -DNDEBUG -Wall -Wextra -Wpedantic -I. tests/test_config_store.cpp -o /tmp/test_cs_rel && /tmp/test_cs_rel

# UBSan
g++ -std=c++17 -g -O1 -fsanitize=undefined -fno-omit-frame-pointer -Wall -Wextra -Wpedantic -I. tests/test_config_store.cpp -o /tmp/test_cs_ubsan && /tmp/test_cs_ubsan
```

## 5. 未验证范围声明

- 当前离线 Linux 沙箱无 Windows 环境与 `cmake`，因此 `WinCredentialStore` 的 Windows 编译、`Advapi32` 链接与真实 `CredWriteW`/`CredReadW`/`CredDeleteW` 保存/清除实测 **尚未在本机执行**，需豆龙在满足四重门禁的专用托管隔离 Windows 环境执行。
- 全部测试仅使用合成占位值，未访问或修改任何真实用户配置。


## 集成者 QA 补充（2026-12-26）
- r1 的原始空指针、长度、大小写和试验门禁回归均通过独立 Debug/Release/UBSan 复测。豆龙补强了 SecretBuffer 自引用/子范围复制（先构造有界临时，再擦除旧值；失败清空）、限制提供器令牌只用 1..2048 字节无空白的可打印 ASCII，内存读与状态统一验证。此组件面向提供器配置中的令牌，不是任意 Unicode 设置文本库。
- Windows 实测唯一合成测试名称包含时间、进程 ID 与 tick；只在精准 GitHub 仓库/hosted/显式旗标的 runner 执行，并在写前查无。测试覆盖状态、读取、覆盖、不同服务隔离、删除幂等，以及只在该隔离环境创建格式错误的合成条目后验证 read/status 均拒绝，最后清理并查空。无现有真实条目读取、不得在个人电脑作实测。
- 通过 Worker 门面向 UI 传 configured 状态，不提供强进程隔离承诺。同账户其他进程可能访问 Credential Manager；实际 Worker/设置界面接线与用户的手动配置后续另验。
- CI 同时执行 Windows/Linux Debug、Release 内存及环境门禁测试；独立真实 Windows 合成保存测试仅 PR 的 GitHub-hosted Windows runner 执行，需日志显示真实 PASS，不用 skip 当通过。真实 Windows 结果仍待 CI。
