# Installer Real Staging (`HAGEMI-IME-039-REAL-STAGING`)

将 GitHub-hosted Windows 编译产生的预览 ZIP（精确绑定 exact commit 与独立 SHA-256）接入安装阶段的显式文件白名单与 `generation.manifest`，**仅用于实物审计与隔离 CI 验收，不代表正式发布或完整许可/对应源完备**。

## 复用范围（仅补充既有许可校验器的单次快照接口）
- `scripts/package_release_preview.py`：`ROOT_FILES`、`WIN32_FILES`、`PE_MACHINES`、`REPO_FILES`、`pe_machine_bytes`、`reject_duplicate_keys`
- `scripts/verify_preview_release.py`：`bundle_names`
- `scripts/verify_installer_data.py`：`expected_inventory`、`verify_data`（68 项锁定静态数据校验）
- `scripts/verify_installer_license_payload.py`：`TEXTS`、`verify_license_payload_with_locks`（既有 `verify_license_payload` 接口不变）
- `scripts/installer_package_slice.py`：`build_and_verify_manifest`、`_safe_root`
- `scripts/generate_generation_manifest.py`：`MANIFEST`、`render`

## 新增文件
- `scripts/prepare_installer_generation.py`
- `tests/test_prepare_installer_generation.py`
- `docs/INSTALLER_REAL_STAGING.md`
- `.github/workflows/installer_real_staging.yml`（独立 PR/push CI；本任务固定 main run 的真实产物审计）

## 精确运行命令

### 1. 运行双模式单元测试（Linux / Windows 通用）
```bash
python3 tests/test_prepare_installer_generation.py
python3 -O tests/test_prepare_installer_generation.py
```

### 2. 对真实 hosted preview ZIP 执行 staging 与清单导出（隔离 CI）
先在可信渠道获取真实 ZIP 的独立 SHA-256（切勿只信 ZIP 内 `BUILD_INFO.json`）及准确的源提交（隔离、只读 checkout），再运行。压缩包限定 128 MiB，成员/展开上限只能缩小，解析使用同一份已验证的字节快照。`BUILD_INFO.json` 在解压前限定 1 MiB；许可证、数据及 `Source/upstream.lock.json` 共用单次有界稳定读取的锁快照，其余 Source 文件验证独立源树、长度、摘要及文件身份。Linux/Windows 原子不覆盖发布，输出目录必须是隔离仓库外的新目录；报告必须是同级新文件，不覆盖已有文件（拒绝与 staging 名称仅大小写不同）。

```bash
python3 scripts/prepare_installer_generation.py \
  --zip /path/to/HagemiIME-preview-<12hex>-windows-x86-x64.zip \
  --expected-zip-sha256 <64-hex-sha256> \
  --commit e8b582996d39167b86c328e8f36d7f7d804a8f3d4591213961ea2c219cfe8985 \
  --repo-root /path/to/verified-base \
  --staging-dir /tmp/hagemi_staging_out \
  --mode preview-only \
  --report-out /tmp/hagemi_staging_report.json
```

Windows PowerShell 示例：
```powershell
python scripts/prepare_installer_generation.py `
  --zip "$env:RUNNER_TEMP\HagemiIME-preview-<12hex>-windows-x86-x64.zip" `
  --expected-zip-sha256 "<64-hex-sha256>" `
  --commit "e8b582996d39167b86c328e8f36d7f7d804a8f3d4591213961ea2c219cfe8985" `
  --repo-root "$env:RUNNER_TEMP\hagemi-039-baseline" `
  --staging-dir "$env:RUNNER_TEMP\hagemi_staging_out" `
  --mode preview-only `
  --report-out "$env:RUNNER_TEMP\hagemi_staging_report.json"
```

### 3. 在 Windows 隔离 CI 上接入既有 `VerifiedGeneration::open`
若 `prepare_installer_generation.py` 返回 `0`，可由可信审计流水线另行传递报告 JSON 中的 `manifest_sha256`（不可从待验证的 staging 根自取信任值），并将其作为独立摘要传入 `VerifiedGeneration::open(staging_dir, manifest_sha256)` 校验句柄持有、ADS 拒绝与大小写一致性。

## 输出报告 JSON 字段说明
| 字段 | 说明 |
| --- | --- |
| `status` | `pass` 或 `fail` |
| `mode` | `preview-only`；`strict` 直接拒绝，直至对应源和许可完整性闭合 |
| `scope` | 固定为 `preview_physical_staging_audit_only` |
| `commit` | 核验通过的精确 40/64 位 commit SHA |
| `input_zip_sha256` | 独立传入并核验一致的 ZIP SHA-256；格式非法时失败报告中为 null |
| `staging_created` | `true` 表示原子发布完成；`false` 表示失败且未残留可用 staging 目录 |
| `manifest_file` | 固定为 `generation.manifest` |
| `manifest_sha256` | `generation.manifest` 原始字节的独立 SHA-256 摘要 |
| `asset_count` / `static_data_count` / `license_text_count` / `pe_asset_count` | 严格一一对应的资产计数 |
| `complete_distribution_verified` | 恒为 `false`（诚实门禁） |
| `corresponding_source_verified` | 恒为 `false`（预编译 Lua 等对应源仍未完备） |
| `production_release_ready` | 恒为 `false` |
| `known_gaps` | 确切缺口清单（Lua 对应源、OpenCC 版本与通知、静态/传递依赖、预览 ZIP 未内嵌许可文本） |
| `remediation_hints` | 最小修复建议 |

## 已知诚实缺口与最小修复建议
1. **预编译 Lua 对应源未完全证明**：绝不宣称正式对应源完备；需在后续 PR 中锁定并归档对应源码。
2. **OpenCC 与传递依赖许可未闭合**：`librime` 静态依赖与 `WinSparkle` 附加依赖仍需完整审计。
3. **当前 hosted preview ZIP 未内嵌 `licenses/*.txt`**：本脚本从经过核验的 `--repo-root` 读取 6 份精确上游许可文本；建议在后续经批准的 PR 中扩展 `package_release_preview.py` 的 `REPO_FILES` 直接打包许可文本。
4. **本次快照边界说明**：测试现要求完整 6 份锁定许可文本；缺源文件直接失败，不裁剪校验清单。真实审计使用此前 main 的 52245111765 运行中固定名的预览 ZIP，独立 SHA-256 为 `6b5176ec93dc1e04f7d82e4cd91de891ff862fec30fc6bfab4e48cab08f9e807`。该任务 PR/push 独立执行真实审计，报告只含清单和证据，不发布安装器；其他 PR 不依赖会过期的产物。
报告保留失败前后的真实情况；若外部报告写入失败，CLI 非零退出并在标准输出报告已发生的 staging 状态。操作仅适用于受控隔离临时目录，不用于共享或可由其他进程修改的生产路径。
