#!/usr/bin/env python3
"""Static verification script for patches/weasel-dict-maintenance-ui.patch.

Checks patch structure, non-overlap with protected files/handlers, honest copy
(no crash-recovery promises), locale coverage (zh-CN / zh-TW / en-US), and
DPI-aware dynamic banner layout without modifying any upstream file.
"""

from __future__ import annotations

import argparse
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ALLOWED_PATCH_TARGETS = (
    "WeaselDeployer/DictManagementDialog.h",
    "WeaselDeployer/DictManagementDialog.cpp",
)
FORBIDDEN_TARGETS = (
    "WeaselDeployer.rc",
    "resource.h",
    "weasel-runtime-identity.patch",
)
REQUIRED_SNIPPETS = (
    "GetUserDefaultUILanguage()",
    "LANG_CHINESE",
    "SUBLANG_CHINESE_SIMPLIFIED",
    "（维护中：中文输入暂停，关闭后恢复）",
    "提示：词典维护期间中文输入暂时不可用；完成操作并正常关闭此窗口后恢复输入。",
    "（維護中：中文輸入暫停，關閉後恢復）",
    "提示：詞典維護期間中文輸入暫時不可用；完成操作並正常關閉此視窗後恢復輸入。",
    "Close this window normally to resume input.",
    "GetDeviceCaps(hdc, LOGPIXELSY)",
    "DrawTextW",
    "DT_WORDBREAK",
    "MulDiv",
    "maintenance_notice_.Create",
)
FORBIDDEN_PROMISES = (
    "异常退出后立即恢复",
    "異常退出後立即恢復",
    "immediately after crash",
    "崩溃后立即",
)
UNTOUCHED_HANDLERS = (
    "OnClose",
    "OnBackup",
    "OnRestore",
    "OnExport",
    "OnImport",
    "OnUserDictListSelChange",
    "Populate",
)


def verify_patch(patch_path: Path, weasel_root: Path | None = None) -> None:
    if not patch_path.is_file():
        raise ValueError(f"Patch file not found: {patch_path}")
    text = patch_path.read_bytes().decode("utf-8")

    # 1. Restrict touched files strictly to DictManagementDialog.{h,cpp}.
    headers = re.findall(r"^---\s+a/(.+)$", text, flags=re.M)
    if headers != list(ALLOWED_PATCH_TARGETS):
        raise ValueError(f"Unexpected patch targets: {headers} (expected {list(ALLOWED_PATCH_TARGETS)})")
    for ft in FORBIDDEN_TARGETS:
        if ft in text:
            raise ValueError(f"Patch must not reference forbidden file: {ft}")

    # 2. Confirm required locale strings & DPI layout logic exist in added lines.
    added_lines = [line[1:] for line in text.splitlines() if line.startswith("+") and not line.startswith("+++")]
    added_blob = "\n".join(added_lines)
    for snippet in REQUIRED_SNIPPETS:
        if snippet not in added_blob:
            raise ValueError(f"Missing required snippet in patch additions: {snippet}")

    # 3. Confirm no dishonest crash-recovery promises.
    for bad in FORBIDDEN_PROMISES:
        if bad in added_blob:
            raise ValueError(f"Forbidden promise found in patch additions: {bad}")

    # 4. Confirm no existing handler or lease logic is removed/modified.
    removed_lines = [line[1:] for line in text.splitlines() if line.startswith("-") and not line.startswith("---")]
    removed_blob = "\n".join(removed_lines)
    for handler in UNTOUCHED_HANDLERS:
        if handler in removed_blob:
            raise ValueError(f"Patch must not modify existing handler: {handler}")

    # 5. Optional dry-run apply check against real Weasel 0.18.0 source tree.
    if weasel_root is not None:
        with tempfile.TemporaryDirectory(prefix="verify_066_") as tmp_str:
            tmp = Path(tmp_str)
            for rel in ALLOWED_PATCH_TARGETS:
                src = weasel_root / rel
                if not src.is_file():
                    raise ValueError(f"Missing Weasel baseline file: {src}")
                dst = tmp / rel
                dst.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(src, dst)
            proc = subprocess.run(
                ["git", "apply", "--check", str(patch_path.resolve())],
                cwd=str(tmp),
                capture_output=True,
                text=True,
                check=False,
            )
            if proc.returncode != 0:
                raise ValueError(f"git apply --check failed: {proc.stdout}\n{proc.stderr}")

    print("PASS: weasel-dict-maintenance-ui.patch static checks succeeded.")


def verify_prepared(weasel_root: Path) -> None:
    """Prove the applied files differ only in the bounded notice initialization."""
    pin = subprocess.check_output(["git", "-C", str(weasel_root), "rev-parse", "HEAD"], text=True).strip()
    if pin != "4a21139c6cbd7157da36e404369e9ab596b931e6":
        raise ValueError("Unexpected upstream pin")
    old_h, old_cpp = [subprocess.check_output(["git", "-C", str(weasel_root), "show", f"HEAD:{rel}"])
                      for rel in ALLOWED_PATCH_TARGETS]
    new_h, new_cpp = [(weasel_root / rel).read_bytes() for rel in ALLOWED_PATCH_TARGETS]
    old_field = b"  CButton import_;\r\n"
    new_field = old_field + b"  CStatic maintenance_notice_;\r\n"
    if old_h.count(old_field) != 1 or new_h != old_h.replace(old_field, new_field):
        raise ValueError("Unexpected header differences")
    seam = b"  Populate();\r\n\r\n  InitCtrlRects();\r\n  CenterWindow();"
    if old_cpp.count(seam) != 1:
        raise ValueError("Unexpected upstream initialization seam")
    before, after = old_cpp.split(seam)
    prefix = before + b"  Populate();\r\n\r\n"
    suffix = b"  InitCtrlRects();\r\n  CenterWindow();" + after
    if not new_cpp.startswith(prefix) or not new_cpp.endswith(suffix):
        raise ValueError("A protected handler, initialization step, BOM, or other source changed")
    notice = new_cpp[len(prefix):len(new_cpp)-len(suffix)].decode("utf-8")
    if not notice or "\n" in notice.replace("\r\n", ""):
        raise ValueError("Notice must maintain exact CRLF")
    for snippet in REQUIRED_SNIPPETS:
        if snippet not in notice:
            raise ValueError(f"Prepared C++ missing: {snippet}")
    for bad in (*FORBIDDEN_PROMISES, "StartMaintenance(", "EndMaintenance(", "user_dict_iterator_", "backup_user_dict(", "import_user_dict("):
        if bad in notice:
            raise ValueError(f"Unexpected notice operation: {bad}")
    if "InitCtrlRects(" in notice or "maintenance_notice_.Create" not in notice or "GetMonitorInfoW" not in notice:
        raise ValueError("Capture DPI rectangles only after the notice is created; work-area guard required")
    print("PASS: prepared source exact bounded insertion, all existing handlers unchanged, DPI capture follows banner.")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--patch",
        type=Path,
        default=Path(__file__).resolve().parents[1] / "patches/weasel-dict-maintenance-ui.patch",
    )
    parser.add_argument(
        "--weasel-root",
        type=Path,
        default=None,
        help="Optional path to unpacked Weasel 0.18.0 source root for dry-run apply check",
    )
    parser.add_argument("--applied", action="store_true", help="Validate actual prepared source, not reapply")
    args = parser.parse_args(argv)
    try:
        if args.applied and args.weasel_root is None:
            raise ValueError("--applied requires --weasel-root")
        verify_patch(args.patch, None if args.applied else args.weasel_root)
        if args.applied:
            verify_prepared(args.weasel_root)
        return 0
    except ValueError as exc:
        sys.stderr.write(f"FAIL: {exc}\n")
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
