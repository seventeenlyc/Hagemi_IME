# HAGEMI-IME-001 Weasel 0.18.0 候选主题核对与隔离构建验收指南

- **task_id**: `HAGEMI-IME-001`（子任务：原生候选主题与构建验收）
- **rework_count**: `0`
- **upstream_ref**: `rime/weasel` tag `0.18.0`（commit `4a21139c6cbd7157da36e404369e9ab596b931e6`）
- **branch / PR**: `ai/HAGEMI-IME-001` / `https://github.com/seventeenlyc/Hagemi_IME/pull/1`

## 1. 配置字段逐项核对结论

对照官方 `rime/weasel` `weasel.yaml` 定制规范，对前一版 `weasel_config/weasel.custom.yaml` 的逐项核查结果：

| 字段路径 | 核查结论 | 修订说明 |
| --- | --- | --- |
| `style/color_scheme` / `style/color_scheme_dark` | 字段有效（Windows 10 1809+ 深色模式切换） | 原版两者均指向 `hagemi_purple_placeholder`，亮/暗切换无视觉差异。已新增亮色方案 `hagemi_purple_light_placeholder` 并绑定 `style/color_scheme`，与暗色方案成对验证切换。 |
| `preset_color_schemes/<id>/color_format` | Weasel 默认 `abgr`（小端 `0xBBGGRR` / `0xAABBGGRR`） | 已显式声明 `color_format: abgr`，避免歧义；全部 10 组 RGB→BGR 色值经脚本逐字节校验精确一致。 |
| `style/horizontal: true` | 旧兼容字段 | 现代 Weasel 推荐使用 `style/layout/type: horizontal`，已更新为显式枚举字段。 |
| `style/layout/corner_radius`、`round_corner`、`border_width`、`margin_x`、`margin_y`、`candidate_spacing`、`hilite_padding` | 全部有效 | 补齐 `style/layout/hilite_spacing: 4` 与 `style/layout/shadow_radius: 0`，避免依赖不同版本的默认值。 |
| `style/font_face`、`style/font_point`、`style/label_font_point`、`style/comment_font_point` | 全部有效 | 补齐 `style/font_face: "Microsoft YaHei"` 与 `style/comment_font_point: 12`，保证跨 DPI 渲染字号一致。 |
| `back_color`、`border_color`、`text_color`、`hilited_*`、`candidate_text_color`、`comment_text_color`、`label_color` | 全部有效 | 均保持 `0x000000`–`0xFFFFFF` 整数 BGR 色值，YAML 解析类型为 `int`。 |

### RGB → BGR 校验表（已通过 Python 脚本断言）
- 暗色 `#1F1830` → `0x30181F`（底色）
- 暗色 `#8B5CF6` → `0xF65C8B`（边框）
- 暗色 `#A855F7` → `0xF755A8`（高亮背景）
- 暗色 `#F5F3FF` → `0xFFF3F5`（主文字）
- 暗色 `#C4B5FD` → `0xFDB5C4`（标签）
- 暗色 `#EC4899` → `0x9948EC`（注释/角标）
- 亮色 `#7C3AED` → `0xED3A7C`（边框/高亮边框）
- 亮色 `#EDE9FE` → `0xFEE9ED`（预编辑背景）
- 亮色 `#5B21B6` → `0xB6215B`（标签）
- 亮色 `#BE185D` → `0x5D18BE`（注释/角标）

## 2. 隔离环境原生构建与候选主题验收步骤（严禁全局安装）

以下操作仅在**隔离 Windows 11 虚拟机 / CI Runner / 临时测试目录**内执行，严禁修改拾柒本机系统设置或全局注册 TSF：

1. **拉取精确上游并核验 Commit**：
   ```powershell
   git clone https://github.com/rime/weasel.git
   cd weasel
   git checkout 4a21139c6cbd7157da36e404369e9ab596b931e6
   git rev-parse HEAD
   ```
2. **依赖与 `x86` / `x64` 双架构构建说明**：
   - 在 Visual Studio 2022（Windows 11 SDK）环境下配置 `env.vs2022.bat`，依次执行 `get-rime.ps1` 与 `install_boost.bat`。
   - `x64` 与 `x86` 说明：Windows 11 x64 系统下，64 位应用需加载 `WeaselTSF` (`x64`)，32 位兼容应用需加载 `WeaselTSF` (`Win32` / `x86`)。执行官方 `build.bat`（基于 `weasel.sln`）时，需确认 `Release|x64` 与 `Release|Win32` 产物均生成且无链接错误，但**不运行安装器或 `regsvr32`**。
3. **主题配置校验与隔离部署**：
   - 先在普通 CI 工作目录静态验证 YAML。只有获授权、预先配置了测试输入法并具备快照恢复的隔离 Windows VM，才将主题写入该 VM 专用 Rime 用户目录并部署，检查两个方案可被识别；不得在拾柒本机运行 WeaselSetup.exe、部署、注册或写系统设置。
4. **候选窗 / 高 DPI / 暗亮色切换验收矩阵**：
   - 横排候选窗（`style/layout/type: horizontal`）：核对圆角 `corner_radius: 10`、高亮圆角 `round_corner: 6`、边框 `2px`、高亮间距与注释颜色无裁切或重影。
   - DPI 缩放：在隔离 VM 分别切换 `100%`、`125%`、`150%`、`200%` 缩放，确认 `Microsoft YaHei` 14pt/12pt 比例正常、无双倍缩放或文字截断。
   - 暗/亮色切换：切换 Windows 11 系统浅色/深色模式，确认自动从 `hagemi_purple_light_placeholder` 切换至 `hagemi_purple_placeholder`，对比度清晰可读。
5. **离线退化验证**：
   - 断网且不启动 AI Worker 进程情况下，验证原生拼音输入、翻页、候选高亮与上屏 100% 正常无阻塞；无任何外发网络请求或弹窗报错。

## 3. 实际验证项 vs 未验证项

### 实际验证项（本轮已在 Linux 沙盒实测）
- `weasel.custom.yaml` YAML 语法解析通过（`yaml.safe_load`）。
- 全部色值字段类型为合法整数且位于 `0x000000`–`0xFFFFFF` 范围内。
- 10 组 RGB→BGR（`0xBBGGRR`）转换经 Python 脚本断言精确匹配：`YAML_SYNTAX_OK | ALL_FIELD_TYPES_OK | ALL_10_RGB_TO_BGR_CONVERSIONS_EXACT`。
- 所有字段名均对照官方 `rime/weasel` 文档核查（`style/color_scheme_dark`、`style/layout/type`、`color_format: abgr` 等）。

### 未验证项（待豆龙在隔离 Windows 11 / Native CI 执行）
- 未在真实 Windows 11 x64 / Win32 (x86) 环境执行 `rime/weasel` `build.bat` 编译。
- 未在真实 Windows 11 桌面加载 `WeaselTSF` 与 `weasel.custom.yaml` 验证候选窗像素渲染、高 DPI 缩放、暗/亮色系统切换与离线打字。
- 未执行任何系统级安装、`regsvr32` 注册、GitHub 分支/PR 操作或外部 API/凭据接入。
### 豆龙补充 QA
已从锁定上游源码 RimeWithWeasel.cpp 核对 layout/type、color_format、字体及高亮布局读取路径。亮/暗两套选中背景原 #A855F7 与浅色文字只有约 3.61:1 静态对比度，改用同色系 #7C3AED（0xED3A7C）后约 5.20:1；基础文字与注释也通过 4.5:1 静态检查。该计算不等同实机渲染验收。
