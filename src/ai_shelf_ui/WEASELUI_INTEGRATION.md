# HAGEMI-IME-001-AI-SHELF 独立副候选区组件与 WeaselUI 集成说明（返工 r1）

- **task_id**: `HAGEMI-IME-001-AI-SHELF`
- **parent_task**: `HAGEMI-IME-001`（Weasel 0.18.0 / GPL-3.0）
- **repo**: `https://github.com/seventeenlyc/Hagemi_IME/tree/ai/HAGEMI-IME-001`
- **target_subdir**: `src/ai_shelf_ui/`（仅改动本目录，未修改上游 vendor、TSF、Worker/IPC 或 GitHub）
- **rework_count**: `1`（唯一一次返工）
- **status**: 待 QA 复验

## 1. 返工修复对照（逐条对应豆龙修改清单）
1. **统一安全几何域、零半行显示与防溢出 (`ai_shelf_layout.hpp`)**：
   - 将 `origin_x` / `origin_y` 先夹紧至 `[kSafeCoordMin, kSafeCoordMax]`（`INT32_MIN/4 .. INT32_MAX/4`），再核验 `outer_rect.right()/bottom()` 与所有子框（`item_rect` / `badge_rect` / `text_rect`）均处于安全域内且严格满足 `outer.contains(item)` 与 `item.contains(badge/text)`。
   - 窄小/极端边界（如 `max_height=1` 或宽度不足以容纳 `pad*2 + badge + gap + min_text`）无可完整展示行时，返回真正 hidden（`visible=false`, `shelf_height=0`, 空 `outer_rect` & `items`），绝不显示半条候选或零/负宽文字。
   - 所有右/下边界使用 `int64_t` 计算，杜绝 32 位有符号整数溢出（已通过 UBSan 实测）。
2. **严格 RFC-3629 UTF-8 验证、固定可信 Badge 与对比度 >= 4.5:1 (`ai_shelf_types.hpp`)**：
   - 实现 `decode_strict_utf8()`：拒绝非法字节、截断序列（如 `F0 80`）、过长编码（如 `C0 AF`）、UTF-16 代理项（`U+D800..U+DFFF`）、超范围码点、ASCII/C1 控制字符及 Unicode 双向/不可见字符（`U+200B..200F`, `U+202A..202E`, `U+2066..2069`, `U+FEFF`）。
   - 限制单条输入扫描字节数（`kMaxCandidateInputBytes = 1024`）及总检查候选数（`kMaxInspectedCandidates = 64`）。
   - 固定可信 badge：忽略调用方传入的任意 `cand.badge` 字符串，仅输出 `"AI*"`（mock）或 `"AI"`（非 mock），防止冒充原生数字编号。
   - 暗色主题 badge 背景加深为 **`#BE185D`**（相对 `#FFFFFF` 白字对比度 **6.04:1 >= 4.5:1** WCAG AA）。
3. **Win32 头文件卫生、GDI 资源/状态安全与定时退出预览 (`ai_shelf_renderer.hpp`, `ai_shelf_win32_preview.cpp`)**：
   - 将 `#include <windows.h>` 移至 `namespace` 外部，并定义 `NOMINMAX` 与 `WIN32_LEAN_AND_MEAN`。
   - 检查 `CreateSolidBrush` / `CreatePen` 空值、`SelectObject` 返回值（`HGDI_ERROR`）与 `int64` 绘制边界。
   - `MultiByteToWideChar()` 使用 `MB_ERR_INVALID_CHARS` 并检查返回长度。
   - 保存并恢复原 `HDC` 画笔、画刷、文本颜色与背景模式。
   - 无焦预览支持 `--auto-exit-ms=<N>` 定时自动退出测试模式，并正确处理 `GetMessageW` 的 `-1` 错误返回值。
4. **实测记录（Linux 沙盒，`g++ -std=c++17 -Wall -Wextra -Wpedantic`，零警告）**：
```text
=== DEBUG BUILD & TEST (C++17) ===
test_ai_shelf_layout: ALL CHECKS PASSED (Release-safe REQUIRE)
=== RELEASE (-DNDEBUG) BUILD & TEST (C++17) ===
test_ai_shelf_layout: ALL CHECKS PASSED (Release-safe REQUIRE)
=== UBSAN BUILD & TEST (C++17) ===
test_ai_shelf_layout: ALL CHECKS PASSED (Release-safe REQUIRE)
```

## 2. 未执行 / 未验证项
- 未在真实 Windows 11 / MSVC 环境编译或运行 `ai_shelf_win32_preview.cpp` 与 `Win32GdiShelfBackend`。
- 未嵌入真实 `WeaselUI` 宿主窗口验证实际像素合成。
- 未接入真实鼠标/键盘、`TSF commit`、全局热键、网络或第三方图片；未操作 GitHub。

## 豆龙 QA 补充
复验 r1 Debug/Release/UBSan；增加 10000 组确定性随机几何边界、不可信布局预检查、零文本上限和额外不可见字符测试。Windows 独立 CTest 新增真实 GDI 内存 DIB 像素/字形/双主题/三 DPI/HDC 状态复原与隔离 runner 定时无焦窗口测试；不捕获系统屏幕，实际 WeaselUI 同窗整合仍待验证。
