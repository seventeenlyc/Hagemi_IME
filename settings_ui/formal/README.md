# HAGEMI-IME-002-FORMAL-UI（正式设置窗口离线切片）

## 范围与目录边界

仅新增 `settings_ui/formal/` 目录；不修改原 `settings_ui/` mock、`src/app_settings/`、Worker、TSF、CI 或 GitHub。

- `formal_settings_theme.hpp`：哈gemi 紫色浅/暗双主题配色（不依赖 `windows.h`）。
- `settings_control_client.hpp`：可注入控制端接口 `ISettingsControlClient`（供豆龙后续接入实际受控子进程 IPC）。默认实现为 `UnavailableSettingsControlClient`，绝不伪造「已配置」或「已应用」。不包含任何凭据读/写/保存接口，并提供非法枚举校验。
- `formal_settings_model.hpp`：直接复用 `src/app_settings/AppSettingsStore`（固定文件名 `settings.cfg`），要求显式传入已存在的隔离根目录（未指定或不存在时不写任何文件）。
  - 严格单调代次校验：同一可信实例下要求 `active_generation > last_active_generation_`（拒绝重复与回退代次）；`ok == true` 必须与 `status_code == Ok` 同时成立。
  - 水位线更新：通过实例与格式校验的较新响应即使为 `fallback` 或内容不匹配也会推进最高已见代次，防止后续接受更旧结果。
  - 失败清空：任何 `reload()` 失败、`fallback`、状态冲突、旧代次/旧实例、内容不匹配或异常都会清空 `applied_`（`applied_known() == false`），绝不保留旧有效配置。
  - 显式实例重置：仅可通过 `reset_worker_connection()` 切换/重置绑定实例，禁止由任意返回字符串静默切换。
  - 如实读盘：`load_from_disk()` 在 `persisted()` 中保留磁盘原样，不把强制关闭后的值误当磁盘原样，并保留未保存草稿。
- `formal_settings_window_win32.cpp`：Win32 正式设置窗口（包含 `shellapi.h`、严格 UTF-8/UTF-16 转换校验、输入长度限制 `model <= 128` 与 `max_context <= 128` 数字、控件创建与消息循环错误处理、未接入权限禁用占位、只读凭据状态、无密码框）。
- `tests/test_formal_settings.cpp`：跨平台 Release-safe 单元测试（断言不受 `NDEBUG` 影响，独占创建唯一临时目录）。
- `CMakeLists.txt`：独立构建脚本，只读引用 `../../src/app_settings`，Windows 目标链接 `user32 gdi32 comctl32 shell32`。

## 构建与测试

Linux / 跨平台离线单测（g++）：

```bash
g++ -std=c++17 -pthread -Wall -Wextra -Wpedantic -g -O0 \
  -Isettings_ui/formal -Isrc/app_settings \
  settings_ui/formal/tests/test_formal_settings.cpp -o test_formal_settings_debug && ./test_formal_settings_debug

g++ -std=c++17 -pthread -Wall -Wextra -Wpedantic -O2 -DNDEBUG \
  -Isettings_ui/formal -Isrc/app_settings \
  settings_ui/formal/tests/test_formal_settings.cpp -o test_formal_settings_release && ./test_formal_settings_release

g++ -std=c++17 -pthread -Wall -Wextra -Wpedantic -g -O1 -fsanitize=undefined -fno-omit-frame-pointer \
  -Isettings_ui/formal -Isrc/app_settings \
  settings_ui/formal/tests/test_formal_settings.cpp -o test_formal_settings_ubsan && ./test_formal_settings_ubsan
```

Windows CMake 构建（需在 Windows + MSVC/MinGW 环境验证）：

```powershell
cmake -S settings_ui/formal -B build_formal_ui
cmake --build build_formal_ui --config Release
ctest --test-dir build_formal_ui --output-on-failure
```

## 未验证范围

当前 Linux 离线沙箱无 `cmake`、无 MSVC / Windows SDK，未实际执行 Windows Win32 窗口编译与界面渲染验证，亦未连接真实 Worker IPC 或任何外部服务。

## Isolated control-process integration

The Windows formal settings executable is build-only and not installed. Default
without flags is read-only (no root); pass an existing absolute temporary root
with `--root <path>` to edit and save offline. Explicit
`--root <path> --fixture-control` starts the packaged test-only
`hagemi_settings_control_fixture.exe` on private inherited stdio handles,
binds a process identity with a handshake, checks matching sequence and
monotonic generations, and times out after a bounded response wait. Real
credentials or network are never used. The model distinguishes a disk save
from control-process readback; the latter is **not** proof of application in
the TSF suggestion process. The default not-connected implementation is
retained when the fixture is not requested. The real per-input worker/TSF
remains unchanged, and unintegrated features stay locked off.

QA corrected the r1 test fixture to use a valid non-mock model when simulating
a disk preference for cloud access, updated the highest observed watermark on
generation-bearing fallback, and added strict response parsing and a hosted
Windows private-child model round-trip test. Linux unit/stub/control-process
tests are offline, not Windows GUI rendering evidence.
