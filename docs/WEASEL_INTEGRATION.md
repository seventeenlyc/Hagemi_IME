# HAGEMI-IME-001 Weasel（小狼毫）上游集成与合规说明（方案 A）

## 1. 上游版本锁定（确切 Tag / Commit）
- **上游仓库**：`https://github.com/rime/weasel`
- **默认分支**：`master`
- **选定稳定版本 Tag**：`0.18.0`（发布日期：`2026-12-18`）
- **对应 Commit（短哈希）**：`4a21139`
- **发布产物参考**：`weasel-0.18.0.0-installer.exe`（仅作上游版本核对，Phase 1 严禁全局安装）
- **项目许可证**：`GPL-3.0`（GPLv3）

> 对应源代码声明：为保持交付文本包精简且可审查，本包锁定确切上游 `tag: 0.18.0` / `commit: 4a21139` 与可复现构建流程；豆龙整合至 `ai/HAGEMI-IME-001` 时需确保保留完整 `rime/weasel` 原始版权、`LICENSE.txt`（GPL-3.0）及全部修改说明，以满足 GPL-3.0 完整对应源代码（Corresponding Source）分发要求。

## 2. 模块职责与复用边界
1. **原生输入底座（不重复造轮子）**：
   - 拼音解析、词库、候选排序、翻页与 Windows 11 x64 TSF 上屏直接复用官方 `Weasel 0.18.0` + `librime`（`BSD-3-Clause`）。
2. **紫色占位主题**：
   - 使用原创色板配置文件 `weasel_config/weasel.custom.yaml`（配色方案 `hagemi_purple_placeholder`），**严禁**上传未经授权的本机或外网参考原图。
3. **独立后台 AI Worker（复用已验证模块）**：
   - 直接复用先前已完成并全量通过单测（`g++ -std=c++20 -Wall -Wextra -Wpedantic`，零警告）的独立模块：
     - `src/ipc/protocol.hpp`、`src/ipc/client_stub.hpp`（异步非阻塞帧协议，`request_id`/`seq`/`cancel_epoch`/`timeout_ms` 过期与乱序丢弃）
     - `src/ai_worker/feature_flags.hpp`（云端 AI / 麦克风 / Live / Agent 写入默认全关）
     - `src/ai_worker/credential_store.hpp`（OS 凭据抽象，零硬编码密钥）
     - `src/ai_worker/privacy_guard.hpp`（敏感/密码框拦截、64 字符最小上下文裁剪、Agent 默认只读二次审批门禁）
     - `src/ai_worker/provider_interface.hpp`、`src/ai_worker/mock_provider.hpp`（默认离线 Mock）
   - `WeaselTSF` 与 AI Worker 严格跨进程隔离，AI Worker 离线、超时或崩溃时原生打字零阻塞。

## 3. Windows 11 x64 可复现构建步骤（供豆龙 CI / 整合参考）
1. 获取锁定版本的上游源码：
   ```powershell
   git clone https://github.com/rime/weasel.git
   cd weasel
   git checkout 0.18.0
   git rev-parse --short HEAD  # 预期: 4a21139
   ```
2. 准备依赖与环境（使用上游官方脚本，切勿提交本地构建缓存）：
   - Visual Studio 2022（含 C++ 桌面开发与 Windows 11 SDK）
   - `env.vs2022.bat`（按 `env.bat.template` 配置）
   - `get-rime.ps1`（拉取 `librime` 构建产物）
   - `install_boost.bat`（Boost C++ Libraries）
   - `install_nsis.bat`（仅在需要打包安装包时使用）
3. 编译主工程：
   ```powershell
   build.bat
   ```
   （主解决方案为 `weasel.sln`；Phase 1 不执行系统级安装或 `regsvr32` 注册。）
4. 独立 AI/IPC/隐私模块单元测试（可跨平台独立运行）：
   ```bash
   make test
   ```
   或 Windows CMake：
   ```powershell
   cmake -B build -DHAGEMI_BUILD_TESTS=ON
   cmake --build build --config Release
   ctest --test-dir build -C Release --output-on-failure
   ```

## 4. 修改记录（相对上游 Weasel 0.18.0）
- 新增原创紫色占位皮肤配置 `weasel_config/weasel.custom.yaml`。
- 新增独立进程隔离 AI/IPC/隐私守护子目录设计文档与 C++20 骨架，不侵入 Weasel 上游核心绘制/按键事务锁。
- **尚未**对 Weasel 上游 `.cpp`/`.h` 文件产生侵入性 patch，待真机 MSVC 基线编译跑通后按最小 diff 挂接异步非阻塞联想钩子。