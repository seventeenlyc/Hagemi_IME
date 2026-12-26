# Hagemi_IME · 哈基米输入法

Windows 中文 AI 输入法，Gemini 紫色猫娘主题；GPL-3.0 开源。阶段 HAGEMI-IME-001：**开发中，尚非可安装发布版**。

## 第一阶段基础

- 锁定小狼毫 [Weasel 0.18.0](https://github.com/rime/weasel/releases/tag/0.18.0) 完整对应源码（`upstream.lock.json`）；`python scripts/fetch_weasel.py` 获取、核验确切提交。Weasel TSF 与 librime 是未来桌面原生输入底座；本仓库当前没有修改或注册其 DLL。
- 原创紫色候选窗色板 `weasel_config/weasel.custom.yaml`；未加载实机，未分发外部角色素材。
- C++20 离线模拟核心、可独立启动的 mock worker、请求状态机、隐私门禁与单元测试。**独立测试适配器不是系统 TSF 输入法**，真实 Windows 前端仍未接通。
- 下一步：Windows 原生上游构建与最小非阻塞 transport 接入，并在隔离测试环境验收；之后才接实际模型 provider、Agent、ASR、Live。

## 本地测试

Linux: `make test`（C++20、Python 3）；Windows / Linux: `cmake -S . -B build`，`cmake --build build --config Debug`，`ctest --test-dir build -C Debug --output-on-failure`。

此阶段无网络模型调用、真实凭据、麦克风访问或系统输入法注册。不提交 API key；默认拒绝未知/敏感输入状态；输出不得自动写入宿主应用。

详见 [QA 状态](docs/QA_STATUS.md)、[集成](docs/WEASEL_INTEGRATION.md) 及 [第三方许可](THIRD_PARTY_LICENSES.md)。完整上游源码与原许可可由锁定版本获得；正式分发前必须核对最终二进制对应源码及全部依赖。
