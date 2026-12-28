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
function Assert-PlainPath([string]$path,[bool]$directory) {
    $full = [IO.Path]::GetFullPath($path)
    $item = Get-Item -LiteralPath $full -Force -ErrorAction Stop
    if ($item.PSIsContainer -ne $directory -or
        ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) { throw "路径异常：$full" }
    $parent = [IO.Path]::GetDirectoryName($full)
    while ($parent) {
        $ancestor = Get-Item -LiteralPath $parent -Force -ErrorAction Stop
        if (-not $ancestor.PSIsContainer -or
            ($ancestor.Attributes -band [IO.FileAttributes]::ReparsePoint)) { throw "上级目录异常：$parent" }
        $next = [IO.Path]::GetDirectoryName($parent)
        if ($next -eq $parent) { break }
        $parent = $next
    }
}
$roaming = [Environment]::GetFolderPath('ApplicationData')
$active = Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'HagemiIME/active'
$runtime = Join-Path $active 'x64'
Assert-PlainPath $active $true
Assert-PlainPath $runtime $true
$manifest = Join-Path $active 'generation.manifest'
Assert-PlainPath $manifest $false
# Exact independently pinned generation digest of this specific trial.
# Do not replace it with a digest copied from an unverified local file.
$expected = '22834b3bd530bb6993f617a6052b96904f1b7d0e56056af12b82f81e0ef31257'
if ((Get-FileHash -LiteralPath $manifest -Algorithm SHA256).Hash.ToLowerInvariant() -cne $expected) {
    throw '安装清单摘要不一致，停止'
}
$lines = @(Get-Content -LiteralPath $manifest)
if ($lines.Count -ne 86 -or $lines[0] -cne 'HAGEMI-GENERATION-1') { throw '安装清单格式异常' }
foreach ($line in $lines[1..85]) {
    $fields = $line -split "`t",3
    if ($fields.Count -ne 3 -or $fields[0] -cnotmatch '^[0-9a-f]{64}$' -or
        $fields[1] -cnotmatch '^[1-9][0-9]*$' -or $fields[2] -cnotmatch '^[A-Za-z0-9_.-]+(/[A-Za-z0-9_.-]+)*$' -or
        ($fields[2] -split '/' | Where-Object { $_ -eq '.' -or $_ -eq '..' })) { throw '安装清单条目异常' }
    $file = Join-Path $active $fields[2]
    Assert-PlainPath $file $false
    if ((Get-Item -LiteralPath $file -Force -ErrorAction Stop).Length -ne [long]$fields[1] -or
        (Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash.ToLowerInvariant() -cne $fields[0]) {
        throw "安装文件校验失败：$($fields[2])"
    }
}
foreach ($proc in @(Get-Process -Name WeaselServer -ErrorAction SilentlyContinue)) {
    if (-not $proc.Path) { throw '无法识别同名服务，先确认托盘进程后再开始' }
    if ([string]::Equals($proc.Path,(Join-Path $runtime 'WeaselServer.exe'),[StringComparison]::OrdinalIgnoreCase)) {
        throw '本产品服务已运行；不要重复部署或启动'
    }
}
foreach ($dir in @($roaming,(Join-Path $roaming 'HagemiIME'),(Join-Path $roaming 'HagemiIME/Rime'))) {
    if (-not (Test-Path -LiteralPath $dir)) {
        New-Item -ItemType Directory -Path $dir -ErrorAction Stop | Out-Null
    }
    Assert-PlainPath $dir $true
}
$deploy = Join-Path $runtime 'WeaselDeployer.exe'
$server = Join-Path $runtime 'WeaselServer.exe'
$build = Join-Path $roaming 'HagemiIME/Rime/build'
$default = Join-Path $build 'default.yaml'
if (Test-Path -LiteralPath $build) { Assert-PlainPath $build $true }
if (Test-Path -LiteralPath $default) {
    Assert-PlainPath $default $false
    if ((Get-Item -LiteralPath $default -Force -ErrorAction Stop).Length -le 0) { throw '原有部署文件异常，停止' }
}
# Always require the actual deployment to succeed; mere file existence
# is not evidence of a valid generated workspace. Back up any existing
# HagemiIME user data before this if it matters to you.
$result = Start-Process -FilePath $deploy -ArgumentList '/deploy' -WorkingDirectory $runtime -Wait -PassThru
if ($result.ExitCode -ne 0) { throw "部署失败：$($result.ExitCode)" }
Assert-PlainPath $build $true
Assert-PlainPath $default $false
if ((Get-Item -LiteralPath $default -Force -ErrorAction Stop).Length -le 0) { throw '部署结果异常，停止' }
Start-Process -FilePath $server -WorkingDirectory $runtime
```

如果托盘已有本产品输入服务，不要重复启动；退出后再重试。
使用 Win+Space 切换到 Hagemi IME。准备卸载前先从本产品托盘退出，
再双击同一版本安装 EXE 选择“否”卸载。默认保留个人词库与设置；
不需要、不建议手工注册 DLL 或清理注册表。
