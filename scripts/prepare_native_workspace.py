"""Validate build paths; explicitly archive existing native work before a fresh build.

Never removes files or overwrites an earlier archive. Build commands run only
after this helper succeeds. A caller must exclusively own the checkout while
the build is running.
"""
import argparse
import os
import stat
import tempfile
from pathlib import Path


def _ordinary_directory(path):
    try:
        info = path.lstat()
    except FileNotFoundError:
        return False
    if not stat.S_ISDIR(info.st_mode) or stat.S_ISLNK(info.st_mode) or (
        getattr(info, "st_file_attributes", 0)
        & getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)
    ):
        raise ValueError("Refusing a non-directory or reparse-point build path: " + str(path))
    return True


def prepare(root, fresh=False, preflight_only=False):
    root = Path(root).resolve(strict=True)
    if not _ordinary_directory(root):
        raise ValueError("Checkout root is not an ordinary directory.")
    vendor = root / "vendor"
    backup_parent = root / ".hagemi-build-backups"
    # Validate parent paths before touching or creating children.
    _ordinary_directory(vendor)
    _ordinary_directory(backup_parent)
    names = [("weasel", vendor / "weasel"),
             ("build-native-components", root / "build-native-components")]
    existing = [(name, path) for name, path in names if _ordinary_directory(path)]
    if preflight_only:
        if existing:
            print("Existing native work: " + ", ".join(name for name, _ in existing))
            print("Use -Fresh to archive existing native work before rebuilding.")
        return None
    if not existing:
        return None
    if not fresh:
        raise ValueError("Existing native work found. Run with -Fresh to archive it without deleting files.")
    backup_parent.mkdir(exist_ok=True)
    if not _ordinary_directory(backup_parent):
        raise ValueError("Archive parent is not an ordinary directory.")
    archive = Path(tempfile.mkdtemp(prefix="native-", dir=backup_parent))
    print("Preserving previous native work at: " + str(archive), flush=True)
    try:
        for name, path in existing:
            if not _ordinary_directory(path):
                raise ValueError("Build path changed before archival.")
            # The archive is freshly allocated, but explicitly refuse any
            # occupied destination instead of relying on rename overwrite rules.
            dest = archive / name
            if os.path.lexists(dest):
                raise ValueError("Archive destination appeared; refusing replacement.")
            path.rename(dest)  # same-volume directory rename, never copy/delete
    except (OSError, ValueError) as error:
        raise ValueError("Archive interrupted; existing files were not deleted. Check archive and original paths: "
                         + str(archive)) from error
    return archive


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--fresh", action="store_true", help="Archive previous native work, never delete it.")
    parser.add_argument("--preflight-only", action="store_true", help="Report existing native paths, no writes.")
    args = parser.parse_args()
    try:
        prepare(Path(__file__).resolve().parents[1], args.fresh, args.preflight_only)
    except (OSError, ValueError) as error:
        raise SystemExit(str(error))


if __name__ == "__main__":
    main()
