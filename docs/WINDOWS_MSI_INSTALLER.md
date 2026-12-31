# Windows Installer (MSI) 安装与卸载架构

本切片为 Hagemi IME 引入基于 **WiX Toolset 5.0.2（离线锁版本 NuGet 本地源）** 的标准 **Windows Installer (`.msi`)** 安装器与卸载器，取代此前容易因 TSF DLL 进程占用而陷入 `parked/` 待清理死锁的嵌入式自解压启动包。

## 解决的核心痛点

1. **标准安装与系统级卸载（ARP）**：注册到 Windows“设置 → 应用 → 已安装的应用 / 控制面板程序和功能”，随时直接卸载或修复，不再要求保存同一版本的旧 EXE。
2. **彻底消除 TSF DLL 占用死锁**：
   - 卸载/升级前由原生 C++ Custom Action `HagemiStopProductRuntime` 仅针对精确匹配本安装目录的本产品进程（`WeaselServer.exe` / `WeaselDeployer.exe` / `hagemi_worker.exe` / `HagemiIME-Launcher.exe`）优雅退服，**绝不触碰原版小狼毫或外部应用进程**。
   - 当 Explorer、ChatGPT、Antigravity 等外部进程仍以 `SEC_IMAGE` 映射着 `HagemiIMEx64.dll` / `HagemiIME.dll` 时，MSI 显式配置 `MSIRESTARTMANAGERCONTROL="Disable"`，**在图形界面和静默模式下都绝不自动强杀外部宿主应用**；先完成 COM/TSF 反注册与 ARP 清理（或升级替换），将无法立即删除的旧 DLL 交由 Windows 原生 `PendingFileRenameOperations` 在下次重启由系统内核自动清理，返回标准 `0` 或 `3010`（`ERROR_SUCCESS_REBOOT_REQUIRED`），绝不卡死在 `parked/` 目录，且即使未重启再次安装也不会死锁。
3. **跨版本无缝覆盖升级（MajorUpgrade）**：固定 `UpgradeCode`（`{2A2B4CDF-069E-5D3A-9D00-FEA122824710}`），使用 `Schedule="afterInstallInitialize"`；升级期间旧版跳过 `HagemiUnregisterTsf`（`REMOVE="ALL" AND NOT UPGRADINGPRODUCTCODE`），新版装完后幂等校验刷新双视图 COM/TSF 注册，并始终保留 `%APPDATA%\HagemiIME\Rime` 个人词库。
4. **标准扁平目录与开箱即用**：
   - 安装目录简化为 `%ProgramFiles%\HagemiIME\{x64,x86,licenses}`，同步更新 `patches/weasel-runtime-identity.patch` 中的 `GetHagemiInstallDir()`（同时向后兼容 `active\{x64,x86}`）。
   - 新增无黑框、零 PowerShell 依赖的普通用户启动器 `x64\HagemiIME-Launcher.exe`：图形安装完成页通过 `WixShellExec` 在普通用户会话中自动触发首启（初始化缺失默认配置、执行 `WeaselDeployer /deploy`、通过 `input.dll!InstallLayoutOrTip` 定向追加简体中文 TIP、拉起 `WeaselServer.exe`），并提供开始菜单快捷方式（启动 / 重新部署词库 / 退出服务）与可选开机自启。

## 组件清单

- `installer/wix_toolchain.lock.json`：锁死 `WixToolset.Sdk`、`WixToolset.UI.wixext`、`WixToolset.Util.wixext`（`5.0.2`，0 传递依赖）精确字节大小、SHA-256 与官方 NuGet SHA-512。
- `native/msi_common/msi_identity.hpp`：共享 `UpgradeCode` 与纯路径/参数安全校验逻辑。
- `native/msi_custom_action/`：`HagemiMsiActions.dll`（x64 静态 `/MT`），实现 `HagemiStopProductRuntime`、`HagemiRegisterTsf` / `HagemiRollbackRegisterTsf`、`HagemiUnregisterTsf` / `HagemiRollbackUnregisterTsf`。
- `native/msi_launcher/`：`HagemiIME-Launcher.exe`（x64 WIN32 `/MT`），支持 `--first-run`、`--deploy`、`--quit`、`--status`。
- `scripts/build_msi_installer.py`：离线锁校验、WiX 离线源拉取校验、可插拔扁平 payload 物理审计、`Product.wxs` / `Files.wxs` / `License.rtf` 确定性生成与离线 `dotnet build`。
- `.github/workflows/windows-msi-installer.yml` + `scripts/test_msi_hosted_lifecycle.ps1`：离线契约测试 + GitHub 托管 `windows-2022` 6 场景真实 `msiexec` 生命周期验收（含真实 `SEC_IMAGE` 锁下的跨版本升级与 ARP `ProductCode` 卸载）。

## 离线校验命令

```bash
python scripts/build_msi_installer.py verify-lock
python tests/test_msi_installer.py -v
python -O tests/test_msi_installer.py -v
```

## 当前边界声明

- 已支持通过 `build_msi_installer.py stage-payload --simplified-base` 接入纯合规原生简体中文底座（`rime-pinyin-simp` + `rime-essay-simp` + `rime-octagram-data` `hans` + 129 条词频降权 + 225 现代增量词，默认方案 `hagemi_pinyin_simp`），启动器 `HagemiIME-Launcher.exe` 会自动识别已安装的简体方案并校验编译产物（同时向后兼容旧 `luna_pinyin` 载荷）。
- CI 仅在 6 场景真实 `msiexec` 验收全部通过后上传私有 Actions 构建产物（`windows-msi-package-<run_id>` + `SHA256SUMS.txt`）供内部试装，**不对外公开发布未签名安装包**（报告保持 `production_release_ready=false` / `public_release_allowed=false`）；代码签名与公开分发展望另行推进。
