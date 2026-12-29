# 用户词典管理窗口维护提示补丁说明 (`HAGEMI-IME-066-DICT-MAINTENANCE-UI`)

本补丁仅通过独立 C++ 变更在 `DictManagementDialog` 可见标题栏与底部常驻横幅上显示维护提示，**不修改 `WeaselDeployer.rc`（保留其原始 UTF-16LE BOM 编码）、`resource.h`、`patches/weasel-runtime-identity.patch` 或任何词库操作/维护租约逻辑**。

## 补丁应用顺序
1. 检出固定上游 Weasel `0.18.0` 提交：`4a21139c6cbd7157da36e404369e9ab596b931e6`
2. 依实际构建顺序应用 `patches/weasel-native-preview.patch`、`patches/weasel-runtime-identity.patch`（均不改 `DictManagementDialog.{h,cpp}`）
3. 追加应用本补丁：`patches/weasel-dict-maintenance-ui.patch`
   ```bash
   git apply --check /path/to/Hagemi_IME/patches/weasel-dict-maintenance-ui.patch
   git apply /path/to/Hagemi_IME/patches/weasel-dict-maintenance-ui.patch
   ```

## 三语提示文案（诚实表述，不承诺异常退出立即恢复）
| 语言环境 | 标题后缀 | 底部常驻文本 |
| --- | --- | --- |
| 简体中文 (`SUBLANG_CHINESE_SIMPLIFIED` / `SINGAPORE`) | `（维护中：中文输入暂停，关闭后恢复）` | `提示：词典维护期间中文输入暂时不可用；完成操作并正常关闭此窗口后恢复输入。` |
| 繁体中文（其余 `LANG_CHINESE` 子语言） | `（維護中：中文輸入暫停，關閉後恢復）` | `提示：詞典維護期間中文輸入暫時不可用；完成操作並正常關閉此視窗後恢復輸入。` |
| 英文 / 兜底 | ` (Maintenance: Chinese input paused until closed)` | `Notice: Chinese input is temporarily unavailable during dictionary maintenance. Close this window normally to resume input.` |

## DPI 与布局规避策略
1. 在 `InitCtrlRects()` **之前**创建提示和调整高度，使现有 `CDialogDpiAware` 的 DPI 变化处理同时捕获并缩放新控件及字体；保持列表、按钮、词库操作与原维护时序不变。
2. 以与现有 DPI 基类一致的 `GetDpiForMonitor`（失败回退至 `LOGPIXELSX/Y`）和对话框字体执行 `DrawTextW(..., DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX)` 动态测算换行后的真实高度，并按 `MulDiv` 缩放水平/垂直留白。
3. 通过 `SetWindowPos` 仅向下扩展对话框客户区高度，把常驻 `CStatic` 横幅放入新增底部条带中，优先保留原控件位置。若工作区太小、测量或创建控件失败，则保留标题提示、不扩大窗口。各 DPI 与多语言实机视觉验收仍待完成。

## 验证命令与未验证项
```bash
python3 tests/verify_dict_maintenance_ui_patch.py --weasel-root /path/to/weasel-0.18.0
# 已应用全部补丁后的同一 Git 工作树：
python3 tests/verify_dict_maintenance_ui_patch.py --weasel-root /path/to/weasel-0.18.0 --applied
```
- **已完成（离线 Linux）**：完整 pinned source 补丁重放，`git apply --check`、实际准备源的字节级边界校验、DPI 初始化顺序及静态校验通过。
- **未验证项（待 Windows 托管 CI / QA 验证）**：尚未在 Windows/MSVC 上实际编译 `WeaselDeployer`，亦未在真实高 DPI（100%/150%/200%）与简/繁/英系统语言下做截图与手工关闭恢复验证。
- **已知边界**：`WeaselDeployer.exe` 异常崩溃时的租约释放与输入恢复仍不在本补丁范围（由豆龙独立处理）。
