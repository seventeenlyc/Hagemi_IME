# Hagemi_IME · 哈基米输入法

Windows 中文 AI 输入法，Gemini 紫色猫娘主题；GPL-3.0 开源。当前为**开发预览阶段，尚非正式可安装发布版**。

## 已有技术基础与边界

- 锁定小狼毫 [Weasel 0.18.0](https://github.com/rime/weasel/releases/tag/0.18.0) 完整对应源码（`upstream.lock.json`）；`python scripts/fetch_weasel.py` 获取、核验确切提交。Weasel TSF 与 librime 是未来桌面原生输入底座；新增实验性原生 TSF 补丁，默认关闭，仅在专用合成测试宿主与明确 opt-in 下允许本地 mock 预览；已在 GitHub 托管隔离 Windows 上完成上一版本 DLL 注册、TSF 范围双门禁与卸载验证（见 QA 记录）；合成宿主原生输入与候选呈现以具体提交的托管 CI 记录为准。
- 原创紫色候选窗色板 `weasel_config/weasel.custom.yaml`；原生色板构建、独立 GDI 渲染已测试；未分发外部角色素材。
- C++20 离线模拟核心、可独立启动的 mock worker、请求状态机、隐私门禁与单元测试。**独立测试适配器不是系统 TSF 输入法**，实验性真实 Windows TSF preview 接入已编写，编译/隔离 VM 验收须以实际 CI 与人工测试结果为准。
- 设置、Broker授权、Provider、Agent consent、语音会话等现有模块均处于隔离离线验证阶段。正式安装包、真实模型、麦克风和 Live 接入需单独验收。

## 构建与验证

首选 GitHub 托管 Windows/Linux CI 和自动生成的草稿开发预览。合入 main 的确切提交先运行完整 Foundation 回归（包括可用独立模块与隔离原生验收），通过后才构建草稿预览；不会自动公开发布。原生构建成本较高，仅建议在自备隔离环境中为贡献开发所需时执行。核心采用C++20，独立模块保留明确的C++17兼容契约。

### 贡献者本地测试

Linux: `make test`（C++20、Python 3）；Windows / Linux: `cmake -S . -B build`，`cmake --build build --config Debug`，`ctest --test-dir build -C Debug --output-on-failure --no-tests=error`。

### Windows 原生编译（开发预览，非安装包）

打开 **Developer PowerShell for VS 2022 或 VS 2026**。项目固定使用 **MSVC v143**（x86/x64）、对应 v143 的 **ATL 与 MFC**，以及 Windows SDK、支持所选 VS 版本的 CMake、Git for Windows（含 bash）、Python、独立 NuGet CLI、PowerShell 7、aria2 与 7-Zip。VS 2026 默认 v145 不可替代 v143，也不要混用两个版本的 ATL/MFC。VS Installer 可在单个组件中补装 v143 C++ x64/x86、v143 ATL、v143 MFC；脚本不会自动安装组件。先在仓库根目录执行：

```powershell
.\scripts\build_weasel_native.ps1 -PreflightOnly
# 首次干净目录直接构建：
.\scripts\build_weasel_native.ps1
# 重复构建或上次中断后，明确归档旧源码与构建产物再构建：
.\scripts\build_weasel_native.ps1 -Fresh
```

`-PreflightOnly` 检查命令、CMake generator、实际 v143 编译器与 ATL/MFC 文件，并报告旧构建目录，不下载或改动仓库；仍不能保证全部 SDK/依赖。VS 2026 下 Boost 1.84.0 使用显式 v143 双架构 setup，而非依赖旧版本自动发现 Visual Studio；VS 2026 这条构建路径需使用 ASCII 安装与 checkout 路径。缺 CMake 时通过 VS Installer 的 CMake 工具组件或官方 CMake
安装包安装，并重开终端。旧 `vendor/weasel` 与 `build-native-components` 仅在显式
`-Fresh` 时改名归档到独立的 `.hagemi-build-backups/native-*`，不会清理原有备份。
请确保没有其他进程正在编辑或构建此 checkout。构建输出位于
`vendor/weasel/output/`，脚本不会安装或注册输入法。

此阶段无网络模型调用、真实凭据或麦克风访问；系统输入法注册仅在 GitHub 托管隔离测试中临时执行并回收。不提交 API key；默认拒绝未知/敏感输入状态；输出不得自动写入宿主应用。

详见 [QA 状态](docs/QA_STATUS.md)、[集成](docs/WEASEL_INTEGRATION.md) 及 [第三方许可](THIRD_PARTY_LICENSES.md)。完整上游源码与原许可可由锁定版本获得；正式分发前必须核对最终二进制对应源码及全部依赖。
