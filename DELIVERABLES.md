# HAGEMI-IME-001 路线修订交付说明（方案 A：GPL-3.0 / Weasel 0.18.0）

- **task_id**: `HAGEMI-IME-001`
- **repo**: `https://github.com/seventeenlyc/Hagemi_IME.git`
- **base**: `main`
- **proposed_branch**: `ai/HAGEMI-IME-001`
- **rework_count**: `0`（拾柒 14:24 UTC+8 路线修订，非 QA 返工）
- **upstream**: `https://github.com/rime/weasel` tag `0.18.0` / commit `4a21139` (`GPL-3.0`)
- **status**: Draft PR #1，基础 CI 通过；原生构建与实际接入未验收

## 1. 本次修订产物
- `WEASEL_INTEGRATION.md` — 上游锁定、模块复用边界、Windows VS2022 构建步骤与修改记录
- `THIRD_PARTY_LICENSES.md` — `GPL-3.0` 与 12 项 Weasel 0.18.0 上游依赖完整许可证清单
- `weasel_config/weasel.custom.yaml` — 原创 Gemini 紫色猫娘占位主题配置（BGR 格式）
- `DELIVERABLES.md` — 本修订交付说明

## 2. 复用的已验证独立模块
以下模块已在上一轮交付并通过 `g++ (Debian 12.2.0) -std=c++20 -Wall -Wextra -Wpedantic` 零警告编译及全部单元测试断言，无需重复重写：
- `src/ipc/protocol.hpp`、`src/ipc/client_stub.hpp` — `test_ipc_cancellation: ALL ASSERTIONS PASSED`
- `src/ai_worker/feature_flags.hpp`、`credential_store.hpp`、`privacy_guard.hpp`、`provider_interface.hpp`、`mock_provider.hpp` — `test_privacy_guard: ALL ASSERTIONS PASSED`
- `src/core/` — 保留作跨平台/移动端参考与独立离线单测底座（`test_core_pinyin: ALL ASSERTIONS PASSED`），Windows 桌面端原生输入法引擎由 Weasel 0.18.0 + `librime` 承担。

## 3. 未验证项清单与合规声明
1. 未在真实 Windows 11 x64 / VS2022 环境执行 `rime/weasel` `build.bat` 编译或加载 `weasel.custom.yaml`。
2. 未安装或注册系统级 `WeaselTSF` DLL（严禁用 mock 冒充真实 TSF）。
3. 未将 `rime/weasel` 上游大体积完整源码包重复打入此单文件文本包；已在 `WEASEL_INTEGRATION.md` 锁定精确版本 `0.18.0` / `4a21139`，请豆龙整合时确保 GPL-3.0 完整对应源代码可得。
4. 未接入真实外部 AI/ASR/Live API、Windows Credential Manager 或麦克风采集。
5. 未上传任何本机/外网参考原图，未执行任何 GitHub 写操作。