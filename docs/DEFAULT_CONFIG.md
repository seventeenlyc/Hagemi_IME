# 首启 Rime 默认配置（HAGEMI-IME-064-DEFAULT-CONFIG）

独立模块只创建**缺失**的产品用户 YAML 文件，不启动输入服务、不安装或注册输入法、不修改 build/ 或 Program Files。后续首次启动入口应在部署之前调用这个模块；当前 PR 不接实际安装器。

新文件均为 UTF-8 无 BOM：
- `default.custom.yaml`：左右 Shift 使用 `commit_code`。
- `luna_pinyin.custom.yaml`：`switches/@2/reset: 1`（当前固定朙月拼音方案的简体字选项）。

## 边界

- 必须指定既有的规范化、本地绝对路径。仅接受系统 Roaming 下的产品专用 `HagemiIME\Rime`（普通 Medium IL 用户）或系统临时目录下的专属 `hagemi_064_test_*` 测试目录。原版 Rime 目录、任意路径、UNC、ADS、联接、符号链接和别名均拒绝。
- 产品路径拒绝管理员/SYSTEM 与非 Medium IL 令牌。通过持有从盘根至目标的非删除共享目录句柄并核对实际路径，避免普通目录移动与联接替换。非权限隔离沙箱；不承诺对同一用户恶意修改文件的防护。
- 现有文件（包括 0 字节文件）不改动。大小为 0 不能证明文件由本次初始化创建，因此不能安全自动覆盖。返回 `preserved_empty`，由后续首启入口准确报告或引导处理。首启必须先于 Rime 部署，以避免部署自行生成空文件。
- 临时兄弟文件独占创建、Flush 后用不覆盖目标的原子 Move；同时初始化者若先创建目标，则保留其内容。两文件不是一个磁盘事务；中途失败返回非零，后续可重试且不会覆盖已写文件。文件目录不存在拒绝，后续首启入口负责安全创建。
- 仅隔离 Windows CI 运行本模块测试；尚未验证真实首启、真实键盘或服务联动，也没有新字典引入。

## 托管验收

`tests/test_initialize_rime_defaults.ps1` 在 Windows PowerShell 5.1 与 PowerShell 7 分别执行，使用专属临时目录，测试精确 YAML、编码、正常/空文件保留、并发、无效路径、目录/联接、只读和临时文件清理。不得在用户电脑构建或测试本切片。实际 Windows 运行结果以 GitHub Actions 为准。
