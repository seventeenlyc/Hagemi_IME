# 托管 Windows Release 预览包

主分支每次有新提交（人工合并 PR 后）时，GitHub Actions 的 **Hosted Windows release preview** 将在 GitHub 托管 Windows runner 编译锁定的原生依赖和输入法，不触碰开发者电脑。也可以在 main 手动触发该工作流。

产物：
- `HagemiIME-preview-<commit前12位>-windows-x86-x64.zip`：原生双架构输入法 DLL、服务、离线 Worker、Rime 数据与源码/许可说明，包含组件文件哈希和实际 PE 架构。
- `HagemiIME-source-<commit前12位>.zip`：同一提交的项目源码与上游锁文件。
- `SHA256SUMS.txt`：两个 ZIP 的校验值。

编译或打包失败不生成 Release。成功时先上传 Actions Artifact（保留30天），并创建同一完整 commit 对应的 GitHub **Draft pre-release** 以供有仓库权限的人员下载。不会自动公开发布或自动安装；已经公开的版本不得被覆盖，失败重试只补传缺失附件。若 draft 创建因权限受限，Actions Artifact 仍可下载。

目前项目为开发预览，ZIP 不是经过实机验证的安装包。为避免误修改现有输入法，不附带上游安装/卸载脚本与注册测试程序。打包成功不代表真实 TSF 注册、系统内输入或云端模型已通过验收。公开正式发行前应核对全部依赖许可和完整对应源码。

外部源：`upstream.lock.json`、`THIRD_PARTY_LICENSES.md`、仓库源文件。PR 上仅跑打包结构测试，不在 PR 中重复建完整 Release；现有 CI 对原生路径单独验证。
