"""Read-only, exact static input-method data inventory for future installer staging."""
import argparse
import hashlib
import json
import os
import pathlib
import re
import stat

from prepare_native_dependencies import DEFAULT_RECIPES, DEFAULT_SCHEMA_PROJECTION, validate_default_schema_list

MAX_MEMBER = 32 * 1024 * 1024
MAX_TOTAL = 128 * 1024 * 1024
ROOT = pathlib.Path(__file__).resolve().parents[1]
OPENCC_ARCHIVE = "rime-deps-1.19.0-Windows-msvc-x64.7z"


def unique_object(items):
    result = {}
    for key, value in items:
        if key in result:
            raise ValueError("duplicate JSON key")
        result[key] = value
    return result


def load_lock(path):
    return json.loads(path.read_text(encoding="utf-8"), object_pairs_hook=unique_object)


def is_reparse(path):
    info = path.lstat()
    return stat.S_ISLNK(info.st_mode) or bool(
        getattr(info, "st_file_attributes", 0) & getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0))


def plain_directory(path):
    if ".." in path.parts:
        raise ValueError("unsafe directory path")
    path = path.absolute()
    if path.drive.startswith("\\\\"):
        raise ValueError("network directory path not allowed")
    for component in [*reversed(path.parents), path]:
        if is_reparse(component) or not component.is_dir():
            raise ValueError("linked or non-directory path: " + str(component))
    return path


def plain_file_stat(path):
    info = path.lstat()
    if (not stat.S_ISREG(info.st_mode) or info.st_nlink != 1 or
            getattr(info, "st_file_attributes", 0) & getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0)):
        raise ValueError("unexpected or linked data member: " + path.name)
    return info


def identity(info):
    # Windows pathname and handle metadata can expose different timestamp
    # snapshots immediately after a writer closes. Identity is the stable
    # volume/file ID, byte count and link count; mutation during our own open
    # interval is checked separately through the same handle.
    return (info.st_dev, info.st_ino, info.st_size, info.st_nlink)


def handle_version(info):
    return (*identity(info), info.st_mtime_ns, info.st_ctime_ns)


def checked_entry(path, algorithm, digest, size):
    if not isinstance(path, str) or not re.fullmatch(
        r"data/(?:[A-Za-z0-9_.-]+\.(?:yaml|txt|gram)|opencc/[A-Za-z0-9_.-]+\.(?:json|ocd2))", path
    ):
        raise ValueError("unexpected static data path")
    if any(len(part) > 255 or part.endswith(".") or part.split(".")[0].upper() in
           {"CON", "PRN", "AUX", "NUL", *(f"COM{i}" for i in range(1, 10)),
            *(f"LPT{i}" for i in range(1, 10))} for part in path.split("/")):
        raise ValueError("unsafe Windows path")
    if type(size) is not int or not 0 < size <= MAX_MEMBER:
        raise ValueError("invalid static asset size")
    width = 40 if algorithm == "git-blob-sha1" else 64
    if not isinstance(digest, str) or not re.fullmatch("[0-9a-f]{%d}" % width, digest):
        raise ValueError("invalid static asset digest")
    return {"path": path, "algorithm": algorithm, "digest": digest, "size": size}


def expected_inventory(native, production, upstream):
    if native["schema_version"] != 1 or production["schema_version"] != 1:
        raise ValueError("unsupported lock version")
    pins = [a for a in native["archives"] if a["name"] == OPENCC_ARCHIVE]
    if len(pins) != 1 or pins[0]["algorithm"] != "sha256" or pins[0]["digest"] != production["opencc_archive_sha256"]:
        raise ValueError("OpenCC archive pin does not agree")
    weasel = production["weasel"]
    if weasel["commit"] != upstream["commit"] or weasel["path"] != "data/weasel.yaml":
        raise ValueError("Weasel configuration pin does not agree")
    recipes = [(r["repo"], r["commit"]) for r in native["rime_recipes"]]
    license_pins = [(r["repo"], r["commit"]) for r in production["recipe_licenses"]]
    expected_repos = ["rime/rime-" + name for name in DEFAULT_RECIPES]
    if ([repo for repo, _ in recipes] != expected_repos or recipes != license_pins or
            any(not isinstance(commit, str) or not re.fullmatch(r"[0-9a-f]{40}", commit)
                for _, commit in recipes)):
        raise ValueError("recipe license references or fixed recipe set do not agree")
    for r in production["recipe_licenses"]:
        licenses = r["license"]
        if len(licenses) != 1 or licenses[0]["name"] != "LICENSE" or not re.fullmatch(
            r"[0-9a-f]{40}", licenses[0]["sha"]
        ) or type(licenses[0]["size"]) is not int or not 0 < licenses[0]["size"] <= MAX_MEMBER:
            raise ValueError("invalid recipe license reference")
    entries = [checked_entry(weasel["path"], "git-blob-sha1", weasel["blob"], weasel["size"])]
    for recipe in native["rime_recipes"]:
        if not isinstance(recipe["files"], list) or not recipe["files"]:
            raise ValueError("empty or invalid recipe file list")
        for f in recipe["files"]:
            if ("/" in f["path"] or "\\" in f["path"] or
                    f["path"].endswith((".custom.yaml", ".recipe.yaml")) or f["path"] == "recipe.yaml"):
                raise ValueError("nested recipe path")
            if recipe["repo"] == DEFAULT_SCHEMA_PROJECTION["source_repo"] and f["path"] == "default.yaml":
                pin = DEFAULT_SCHEMA_PROJECTION
                if (production.get("default_schema_projection") != pin or recipe["commit"] != pin["source_commit"]
                        or f["blob"] != pin["source_blob"] or f["size"] != pin["source_size"]):
                    raise ValueError("product default schema projection lock mismatch")
                entries.append(checked_entry("data/default.yaml", "sha256", pin["output_sha256"], pin["output_size"]))
            else:
                entries.append(checked_entry("data/" + f["path"], "git-blob-sha1", f["blob"], f["size"]))
    for f in production["opencc"]:
        if not f["path"].startswith("data/opencc/"):
            raise ValueError("unexpected OpenCC member")
        entries.append(checked_entry(f["path"], "sha256", f["sha256"], f["size"]))
    if "default_schema_projection" in production and len([
            f for f in entries if f["path"] == "data/default.yaml"
            and f["digest"] == DEFAULT_SCHEMA_PROJECTION["output_sha256"]]) != 1:
        raise ValueError("product default schema projection missing")
    names = [f["path"].casefold() for f in entries]
    if len(set(names)) != len(names) or sum(f["size"] for f in entries) > MAX_TOTAL:
        raise ValueError("duplicate or oversized data inventory")
    if not {"data/default.yaml", "data/weasel.yaml", "data/essay.txt", "data/luna_pinyin.schema.yaml"}.issubset(names):
        raise ValueError("required data roots missing")
    return sorted(entries, key=lambda f: f["path"])


def verify_data(output, native, production, upstream):
    output = plain_directory(pathlib.Path(output))
    data = plain_directory(output / "data")
    expected = expected_inventory(native, production, upstream)
    expected_names = {f["path"] for f in expected}
    actual = set()
    for directory, dirs, files in os.walk(data, followlinks=False):
        base = pathlib.Path(directory)
        for name in dirs:
            p = base / name
            if is_reparse(p) or p.parent != data or name != "opencc":
                raise ValueError("unexpected or linked data directory")
        for name in files:
            p = base / name
            plain_file_stat(p)
            actual.add(p.relative_to(output).as_posix())
    if actual != expected_names:
        raise ValueError("static data inventory mismatch: missing=%s extra=%s" %
                         (sorted(expected_names - actual), sorted(actual - expected_names)))
    observed = []
    for f in expected:
        p = output / pathlib.PurePosixPath(f["path"])
        plain_directory(p.parent)
        before = plain_file_stat(p)
        if before.st_size != f["size"]:
            raise ValueError("static data size mismatch: " + f["path"])
        flags = os.O_RDONLY | getattr(os, "O_BINARY", 0) | getattr(os, "O_NOFOLLOW", 0)
        with os.fdopen(os.open(p, flags), "rb") as src:
            opened = os.fstat(src.fileno())
            if not stat.S_ISREG(opened.st_mode) or identity(opened) != identity(before):
                raise ValueError("static data identity changed: " + f["path"])
            raw = src.read(f["size"] + 1)
            if handle_version(os.fstat(src.fileno())) != handle_version(opened):
                raise ValueError("static data identity changed: " + f["path"])
        plain_directory(p.parent)
        if identity(plain_file_stat(p)) != identity(before):
            raise ValueError("static data identity changed: " + f["path"])
        if len(raw) != f["size"]:
            raise ValueError("static data size changed: " + f["path"])
        digest = hashlib.sha256(raw).hexdigest()
        if f["algorithm"] == "git-blob-sha1":
            actual_digest = hashlib.sha1(f"blob {len(raw)}\0".encode("ascii") + raw).hexdigest()
        else:
            actual_digest = digest
        if actual_digest != f["digest"]:
            raise ValueError("static data digest mismatch: " + f["path"])
        if f["path"] == "data/default.yaml" and "default_schema_projection" in production:
            validate_default_schema_list(raw, {path.removeprefix("data/") for path in expected_names})
        observed.append({"source": f["path"], "target": "x64/" + f["path"],
                         "size": len(raw), "sha256": digest})
    return {"static_data_only": True, "license_payload_verified": False, "assets": observed}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--native-output", type=pathlib.Path, required=True)
    args = parser.parse_args()
    report = verify_data(args.native_output, load_lock(ROOT / "native-dependencies.lock.json"),
                         load_lock(ROOT / "installer/production_data.lock.json"),
                         load_lock(ROOT / "upstream.lock.json"))
    print(json.dumps(report, indent=2, sort_keys=True))


if __name__ == "__main__":
    main()
