> Superseded prototype / 旧原型：Windows 底座现采用 Weasel GPL-3.0；本文件仅记录独立模拟适配器，不代表当前原生实现。

# Windows 11 x64 TSF 适配层说明（Phase 1）

本目录包含面向 Windows 11 x64 Text Services Framework (TSF) 的薄层适配骨架 `tsf_adapter.hpp`。

## 合规与边界声明
- **未安装 / 未注册**：Phase 1 **未**在任何真实 Windows 11 系统上编译注册 TSF COM DLL（未使用 `regsvr32` 或修改系统输入法列表）。本阶段产物属于独立可审查原型与离线可测核心，**不冒充已安装的系统级输入法**。
- **许可隔离**：本适配层完全原创设计，零 Weasel (`GPL-3.0`) 衍生代码，面向未来挂载 `librime` (`BSD-3-Clause`) 稳定 C API 预留接口。
- **敏感输入阻断**：在后续接入真实 Windows TSF 时，将由 `ITfContext` 属性（如 `GUID_PROP_INPUTSCOPE` 密码/PIN 作用域）填充 `InputPrivacyContext`，确保密码框输入强制禁传至 AI Worker 与云端。
