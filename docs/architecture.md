> Superseded prototype / 旧原型：Windows 底座现采用 Weasel GPL-3.0；本文件仅记录独立模拟适配器，不代表当前原生实现。

# Hagemi IME 架构设计（Phase 1）

## 1. 技术路线对比

| 对比维度 | 方案 A：复用 Weasel（GPL-3.0） | 方案 B：独立 TSF + librime（BSD-3-Clause） |
| --- | --- | --- |
| 许可证风险 | 高（GPL-3.0 强传染性） | 低（librime 为 BSD-3-Clause，兼容性广） |
| 维护成本 | 需持续跟随 Weasel 上游 fork 合并 | 仅维护薄层 TSF 外壳与 librime 稳定 C API |
| UI 定制 | 受限原有绘制管线 | 可完全自研 Gemini 紫色猫娘主题候选窗与 AI 条 |
| 进程隔离 | 需二次拆分 AI/ASR/Live 边界 | 天生 TSF 薄壳 ↔ 本地核心 ↔ 独立 AI Worker 进程 |
| 移动端移植 | 强耦合 Win32/Installer | `core/`、`ipc/`、`ai_worker/` 为跨平台标准 C++20 |

**当前决策**：严格采用 **方案 B** 独立合规架构，严禁引入 Weasel (`GPL-3.0`) 衍生源码。

## 2. 进程拓扑与非阻塞原则

```text
[应用窗口 / 密码框]
        │  COM / TSF Callback
        ▼
[platform_win_tsf/tsf_adapter.hpp]  ──(同步离线，零阻塞)──► [core/PinyinEngine]
        │                                                       │
        │  (异步 IPC，带 request_id / seq / cancel_epoch)        │ 本地词库 / 后续挂载 librime
        ▼                                                       ▼
[ipc/client_stub.hpp] ──(过期/超时/乱序自动丢弃)──► [独立后台 AI Worker 进程]
                                                        ├── provider_interface.hpp
                                                        ├── mock_provider.hpp (默认)
                                                        ├── feature_flags.hpp (默认全关)
                                                        └── privacy_guard.hpp
```

- **离线优先**：AI Worker 未启动、超时或崩溃时，基础拼音/候选/上屏 100% 正常可用。
- **移动端复用**：`src/core/`、`src/ipc/` 与 `src/ai_worker/` 仅依赖 C++20 标准库，未来可直接移植至 Android/iOS 原生输入法外壳。
