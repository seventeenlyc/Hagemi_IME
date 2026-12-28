# Owner-only offline trial (acceptance only)

The explicit `HAGEMI_OWNER_TRIAL_BUILD` compile switch is OFF by default.
It allows the reviewed administrator-manifest bootstrap to perform the
same exact protected transaction in a normal Windows x64 session after an
explicit OS elevation and fixed action. All inherited payload authentication,
lease, runtime detection, registry/slot verification, failure records and
rollback rules apply. There is no automatic process elevation or runtime
launch; the input method service must start in the ordinary user session.
No actual GUI UAC clicks or physical user desktop interaction are claimed
validated by the hosted workflow.

The acceptance job sends Cancel and Install commands to its own exact no-argument GUI dialog under an already elevated hosted token; this does not test the OS consent dialog. It builds and actually exercises the owner variant on a
disposable Windows runner without hosted identity variables in its direct
bootstrap invocations. The separate verifier remains hosted-only.
**No installer binary is uploaded as a workflow artifact**: this is a
public repository and such an artifact could be downloaded externally.
Only reports/manifests are retained. A separate owner-requested,
reviewed manual private-draft delivery decision is required.
No automatic public release, no user-PC execution, and no formal release
claim. Corresponding-source and full license verification gaps remain.
The embedded 85-member payload is a previously pinned developer preview,
not a current full-feature cloud build; basic offline input is the goal,
not all input schemas, auto-start, upgrades or live services.

For any later owner-approved handoff, exit the elevated installer first.
Use a normal (not Administrator) PowerShell in the ordinary Windows
session, confirm the product directory via the system Program Files
known folder, create the product-specific Roaming HagemiIME/Rime
directories only if absent (refuse reparse points), then launch the
verified installed x64 deployer with /deploy and fixed working directory;
after success launch the fixed WeaselServer.exe in the same directory,
without elevation. Switch Windows input method using Win+Space. Exit the
product tray before uninstalling. Do not build or install on the owner's
computer as part of CI. Specific handoff instructions should accompany
the exact approved test package, not these design notes alone.

## 拾柒内部测试操作（仅收到已审批、校验一致的草稿 EXE 后使用）

1. 请先在私有草稿页面核对对应 `SHA256SUMS.txt` 和源码快照。EXE 未签名；
   没有通过对应源/许可全量审查，不要转发或发布。未确认的文件不要运行。
2. 双击安装 EXE，按 Windows 的实际 UAC 提示自行决定是否继续。
   选择“是”安装或验证现有安装；不要用管理员 PowerShell 启动输入服务。
3. 安装器退出后，可在**普通权限 PowerShell** 中执行下面的明确启动步骤。
   这是手动启动路径，托管场景验证了实际普通令牌部署与打字；
   没有宣称真实用户电脑的 UAC、桌面自动启动、升级或所有输入方案已验收。

```powershell
$me = [Security.Principal.WindowsIdentity]::GetCurrent()
$p = [Security.Principal.WindowsPrincipal]::new($me)
if ($p.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw '请关闭管理员终端，用普通权限 PowerShell'
}
$roaming = [Environment]::GetFolderPath('ApplicationData')
$runtime = Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'HagemiIME/active/x64'
foreach ($dir in @($roaming,(Join-Path $roaming 'HagemiIME'),(Join-Path $roaming 'HagemiIME/Rime'))) {
    if (-not (Test-Path -LiteralPath $dir)) {
        New-Item -ItemType Directory -Path $dir -ErrorAction Stop | Out-Null
    }
    $item = Get-Item -LiteralPath $dir
    if (-not $item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw '用户目录不是正常目录，停止'
    }
}
$deploy = Join-Path $runtime 'WeaselDeployer.exe'
$server = Join-Path $runtime 'WeaselServer.exe'
foreach ($file in @($deploy,$server)) {
    $item = Get-Item -LiteralPath $file -ErrorAction Stop
    if ($item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw '安装文件状态异常，停止'
    }
}
$build = Join-Path $roaming 'HagemiIME/Rime/build/default.yaml'
if (-not (Test-Path -LiteralPath $build -PathType Leaf)) {
    $result = Start-Process -FilePath $deploy -ArgumentList '/deploy' -WorkingDirectory $runtime -Wait -PassThru
    if ($result.ExitCode -ne 0) { throw "部署失败：$($result.ExitCode)" }
}
Start-Process -FilePath $server -WorkingDirectory $runtime
```

如果托盘已有本产品输入服务，不要重复启动；退出后再重试。
使用 Win+Space 切换到 Hagemi IME。准备卸载前先从本产品托盘退出，
再双击同一版本安装 EXE 选择“否”卸载。默认保留个人词库与设置；
不需要、不建议手工注册 DLL 或清理注册表。
