"""Fetch exact build-only dependencies into a new vendor checkout.

Checksums and repository object IDs come from the pinned upstream lock.
Never launches an installer, executes a downloaded recipe, reads a user
configuration file, or touches any running process. No external dependency
is extracted, restored or passed to a compiler before verification.
"""
import argparse
import hashlib
import json
import os
import pathlib
import re
import shutil
import stat
import subprocess
import tempfile
import xml.etree.ElementTree as ET

ROOT = pathlib.Path(__file__).resolve().parents[1]
LOCK = ROOT / "native-dependencies.lock.json"
BOOST = "boost_1_84_0.7z"
RIME_ARCHES = ("x86", "x64")
DEFAULT_RECIPES = ("bopomofo", "cangjie", "essay", "luna-pinyin", "prelude", "stroke", "terra-pinyin")

# Product projection of the fixed rime-prelude default. The original remains
# pinned in native-dependencies.lock.json and its license remains packaged.
# quick5 is not present in the locked 68-member distribution.
DEFAULT_SCHEMA_PROJECTION = {
    "source_repo": "rime/rime-prelude",
    "source_commit": "f84155789a78912f7b7dada7549618a7146345b7",
    "source_blob": "b8d53af25d9fbc088ee1d4b780b7e6fafe3e6aa9",
    "source_size": 1932,
    "remove_schema": "quick5",
    "output_size": 1913,
    "output_sha256": "b25d7a2e4e51062dec16fa5bff67307001ae19232de496274b97dfbc63abfb14",
}
DEFAULT_SCHEMA_IDS = ("luna_pinyin", "bopomofo", "cangjie5", "stroke", "terra_pinyin")


def validate_default_schema_list(raw, available_names):
    # Deliberately accepts only the simple exact list shape in the pinned
    # source. Any new upstream structure must be reviewed, not guessed.
    blocks = re.findall(rb"(?m)^schema_list:\n((?:  - schema: [a-z0-9_]+\n)+)", raw)
    if len(blocks) != 1 or raw.count(b"\nschema_list:") != 1:
        raise ValueError("unsupported default schema_list shape")
    names = tuple(x.decode("ascii") for x in re.findall(rb"(?m)^  - schema: ([a-z0-9_]+)$", blocks[0]))
    if names != DEFAULT_SCHEMA_IDS or any(n + ".schema.yaml" not in available_names for n in names):
        raise ValueError("default schema_list does not match the packaged schemas")


def project_default_schema(raw, available_names):
    pin = DEFAULT_SCHEMA_PROJECTION
    if len(raw) != pin["source_size"] or hashlib.sha1(
            f"blob {len(raw)}\0".encode("ascii") + raw).hexdigest() != pin["source_blob"]:
        raise ValueError("pinned upstream default schema source mismatch")
    line = b"  - schema: quick5\n"
    if raw.count(line) != 1:
        raise ValueError("pinned quick5 line mismatch")
    result = raw.replace(line, b"", 1)
    if len(result) != pin["output_size"] or hashlib.sha256(result).hexdigest() != pin["output_sha256"]:
        raise ValueError("product default schema projection mismatch")
    validate_default_schema_list(result, available_names)
    return result



def run(args, *, cwd=None, **kwargs):
    return subprocess.run(args, cwd=cwd, check=True, **kwargs)


def reparse_point(path):
    try:
        info = path.lstat()
    except FileNotFoundError:
        return False
    return path.is_symlink() or bool(getattr(info, "st_file_attributes", 0) &
                                     getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0))


def regular_file(path):
    return path.is_file() and not reparse_point(path)


def ensure_directory(path):
    if reparse_point(path) or not path.is_dir():
        raise ValueError(f"Expected non-symlink directory: {path}")


def check_digest(path, entry):
    if not regular_file(path):
        raise ValueError(f"Missing verified asset: {entry['name']}")
    if "size" in entry and path.stat().st_size != entry["size"]:
        raise ValueError(f"Pinned asset size mismatch: {entry['name']}")
    algorithm = entry["algorithm"]
    if algorithm not in ("sha256", "sha512"):
        raise ValueError("Unsupported digest algorithm")
    digest = hashlib.new(algorithm)
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
    if digest.hexdigest() != entry["digest"]:
        raise ValueError(f"Pinned asset digest mismatch: {entry['name']}")


def fetch_asset(entry, directory):
    name = entry["name"]
    if not re.fullmatch(r"[A-Za-z0-9._-]+", name) or name in (".", ".."):
        raise ValueError("Unsafe asset name")
    url = entry["url"]
    if not url.startswith(("https://archives.boost.io/", "https://github.com/rime/librime/",
                           "https://api.nuget.org/v3-flatcontainer/")):
        raise ValueError("Unexpected asset origin")
    path = directory / name
    if path.exists() or path.is_symlink():
        raise ValueError(f"Refusing existing staged asset: {name}")
    # Disable user aria2 configuration; the checksum is independently
    # recomputed below, regardless of aria2 exit status or cache settings.
    run(["aria2c", "--no-conf=true", "--check-certificate=true",
         "--auto-file-renaming=false", "--allow-overwrite=false", "--continue=false",
         "--max-tries=4", "--retry-wait=4", "--connect-timeout=30", "--timeout=60",
         "--summary-interval=0", "--dir=" + str(directory), "--out=" + name, url])
    check_digest(path, entry)
    print(f"Verified {entry['algorithm']} for {name}")
    return path


def extract_asset(archive, entry, destination):
    # Verify again at the extraction boundary. Never trust a path or filename
    # merely because a previous stage said the download completed.
    check_digest(archive, entry)
    destination.mkdir(parents=True, exist_ok=True)
    ensure_directory(destination)
    run(["7z", "x", str(archive), "-o" + str(destination), "-y"])


def publish_file(source, target):
    if not regular_file(source):
        raise ValueError(f"Missing extracted asset: {source.name}")
    if target.exists() or target.is_symlink():
        raise ValueError(f"Refusing to replace an existing build file: {target}")
    target.parent.mkdir(parents=True, exist_ok=True)
    ensure_directory(target.parent)
    with source.open("rb") as src, target.open("xb") as dst:
        shutil.copyfileobj(src, dst)


def bootstrap_boost(vendor, stage, archives, paths):
    destination = vendor / "deps" / "boost_1_84_0"
    if destination.exists() or destination.is_symlink():
        raise ValueError("Boost source directory already exists")
    extracted = stage / "boost"
    extract_asset(paths[BOOST], archives[BOOST], extracted)
    tree = extracted / "boost_1_84_0"
    header = tree / "boost" / "version.hpp"
    if (not regular_file(header) or
            not re.search(r"^#define BOOST_VERSION 108400\s*$", header.read_text(encoding="utf-8"), re.M)
            or not regular_file(tree / "bootstrap.bat")):
        raise ValueError("Verified Boost archive did not contain the expected 1.84.0 source")
    destination.parent.mkdir(parents=True, exist_ok=True)
    ensure_directory(destination.parent)
    tree.rename(destination)


def rime_archive_name(arch, deps):
    return f"rime-{'deps-' if deps else ''}1.19.0-Windows-msvc-{arch}.7z"


def install_rime(vendor, stage, archives, paths):
    from verify_librime_evidence import load_reviewed_lock, verify_archive_pins, verify_extracted
    reviewed_lock = load_reviewed_lock()
    verify_archive_pins(archives, reviewed_lock)
    extracts = {}
    for arch in RIME_ARCHES:
        for is_deps in (True, False):
            kind = "deps" if is_deps else "core"
            name = rime_archive_name(arch, is_deps)
            destination = stage / ("rime-" + arch + "-" + kind)
            destination.mkdir()  # fresh, never reuse or overlay another archive
            extract_asset(paths[name], archives[name], destination)
            extracts[(arch, kind)] = destination
    # The independent pins were checked before unpacking. Each reference now
    # comes from the specific source archive, never a last-writer overlay.
    provenance = verify_extracted(extracts)
    expected_count = len(reviewed_lock["archive_members"])
    if len(provenance) != expected_count:
        raise ValueError("source evidence member count mismatch")
    print(f"Verified actual librime source-evidence members: {len(provenance)}/{expected_count} (preview only)")
    x86 = extracts[("x86", "core")]
    headers = sorted((x86 / "dist" / "include").glob("rime_*.h"))
    if not any(f.name == "rime_api.h" for f in headers):
        raise ValueError("Rime headers missing")
    opencc = extracts[("x64", "deps")] / "share" / "opencc"
    ensure_directory(opencc)
    dictionaries = sorted(p for p in opencc.iterdir() if regular_file(p) and "." in p.name)
    if not any(p.name.startswith("TSCharacters.ocd") for p in dictionaries):
        raise ValueError("Missing OpenCC TSCharacters data; refusing unpinned upstream fallback")
    publications = [(f, vendor / "include" / f.name) for f in headers]
    for arch, libdir, output in (("x86", "lib", "output/Win32"), ("x64", "lib64", "output")):
        lib = extracts[(arch, "core")] / "dist" / "lib"
        publications += [(lib / "rime.lib", vendor / libdir / "rime.lib"),
                         (lib / "rime.dll", vendor / output / "rime.dll")]
        if regular_file(lib / "rime.pdb"):
            publications.append((lib / "rime.pdb", vendor / output / "rime.pdb"))
    publications += [(f, vendor / "output" / "data" / "opencc" / f.name) for f in dictionaries]
    # Validate every required file before the first publication.
    for src, dst in publications:
        if not regular_file(src) or src.stat().st_size <= 0 or dst.exists() or dst.is_symlink():
            raise ValueError(f"Missing input or occupied output: {src.name}")
    for src, dst in publications:
        publish_file(src, dst)


def git_env():
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith("GIT_")}
    env.update(GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_NOSYSTEM="1", GIT_TERMINAL_PROMPT="0")
    return env


def collect_recipe(recipe, stage, data):
    repo = recipe["repo"]
    commit = recipe["commit"]
    if not re.fullmatch(r"rime/rime-[a-z-]+", repo) or not re.fullmatch(r"[0-9a-f]{40}", commit):
        raise ValueError("Unexpected recipe source")
    git_dir = stage / repo.rsplit("/", 1)[-1]
    env = git_env()
    run(["git", "init", "--bare", "--object-format=sha1", str(git_dir)], env=env)
    prefix = ["git", "--git-dir", str(git_dir)]
    run(prefix + ["fetch", "--depth", "1", "--no-tags", "--no-recurse-submodules",
                  "https://github.com/" + repo + ".git", commit], env=env)
    actual = run(prefix + ["rev-parse", "FETCH_HEAD^{commit}"],
                 env=env, capture_output=True, text=True).stdout.strip()
    if actual != commit:
        raise ValueError(f"Recipe commit mismatch: {repo}")
    for item in recipe["files"]:
        name = item["path"]
        blob = item["blob"]
        if (not re.fullmatch(r"[A-Za-z0-9_.-]+\.(?:txt|yaml|gram)", name)
                or name.endswith((".custom.yaml", ".recipe.yaml")) or name == "recipe.yaml"
                or not re.fullmatch(r"[0-9a-f]{40}", blob)):
            raise ValueError(f"Unexpected recipe data path: {repo}")
        actual_blob = run(prefix + ["rev-parse", commit + ":" + name],
                          env=env, capture_output=True, text=True).stdout.strip()
        if actual_blob != blob:
            raise ValueError(f"Recipe blob mismatch: {repo}/{name}")
        target = data / name
        if target.exists():
            raise ValueError(f"Conflicting recipe data path: {name}")
        with target.open("xb") as output:
            run(prefix + ["cat-file", "blob", blob], env=env, stdout=output)
        if target.stat().st_size != item["size"]:
            raise ValueError(f"Recipe size mismatch: {repo}/{name}")
    print(f"Verified pinned Rime data: {repo}@{commit}")


def install_data(vendor, stage, recipes):
    if tuple(r["repo"] for r in recipes) != tuple("rime/rime-" + x for x in DEFAULT_RECIPES):
        raise ValueError("Unexpected default recipe set")
    data = stage / "recipe-data"
    data.mkdir()
    for recipe in recipes:
        collect_recipe(recipe, stage, data)
    if not all(regular_file(data / name) for name in ("essay.txt", "default.yaml", "luna_pinyin.schema.yaml")):
        raise ValueError("Missing default Rime data; refusing unpinned upstream fallback")
    prelude = next(r for r in recipes if r["repo"] == DEFAULT_SCHEMA_PROJECTION["source_repo"])
    default_entries = [f for f in prelude["files"] if f["path"] == "default.yaml"]
    pin = DEFAULT_SCHEMA_PROJECTION
    if (prelude["commit"] != pin["source_commit"] or len(default_entries) != 1
            or default_entries[0]["blob"] != pin["source_blob"] or default_entries[0]["size"] != pin["source_size"]):
        raise ValueError("product default source lock mismatch")
    default_path = data / "default.yaml"
    projected = project_default_schema(default_path.read_bytes(), {f.name for f in data.iterdir() if regular_file(f)})
    default_path.write_bytes(projected)
    print("Verified product default schema closure: 5/5 supported primary schemas; quick5 excluded")
    publications = [(f, vendor / "output" / "data" / f.name) for f in sorted(data.iterdir())]
    for name, target in (("LICENSE.txt", "LICENSE.txt"), ("README.md", "README.txt")):
        publications.append((vendor / name, vendor / "output" / target))
    for src, dst in publications:
        if not regular_file(src) or dst.exists() or dst.is_symlink():
            raise ValueError(f"Missing input or occupied data output: {src.name}")
    for src, dst in publications:
        publish_file(src, dst)


def restore_winsparkle(vendor, stage, archives):
    source = vendor / "winsparkle"
    ensure_directory(source)
    if (source / "packages").exists():
        raise ValueError("WinSparkle package output already exists")
    entries = [entry for entry in archives.values() if "id" in entry]
    config = source / "packages.config"
    if not regular_file(config):
        raise ValueError("Missing pinned WinSparkle packages.config")
    expected = {(e["id"], e["version"]) for e in entries}
    root = ET.parse(config).getroot()
    actual = [(p.get("id"), p.get("version")) for p in root]
    if (root.tag != "packages" or any(p.tag != "package" for p in root)
            or len(actual) != len(expected) or set(actual) != expected):
        raise ValueError("WinSparkle package set changed; refusing unpinned restore")
    feed = stage / "nuget-feed"
    feed.mkdir()
    for entry in entries:
        fetch_asset(entry, feed)
    # packages.config restore only, fresh local feed, explicit no-cache,
    # no configured remote sources/credentials. All nupkgs verified before
    # NuGet can extract them. The catalog publishes SHA512, not SHA256.
    nconfig = stage / "NuGet.Config"
    nconfig.write_text('<?xml version="1.0" encoding="utf-8"?>\n<configuration>\n'
                       '  <packageSources><clear /></packageSources>\n</configuration>\n',
                       encoding="utf-8")
    env = os.environ.copy()
    env.update(NUGET_PACKAGES=str(stage / "nuget-global"),
               NUGET_HTTP_CACHE_PATH=str(stage / "nuget-http"),
               NUGET_SCRATCH=str(stage / "nuget-scratch"),
               NUGET_PLUGINS_CACHE_PATH=str(stage / "nuget-plugins"))
    run(["nuget", "restore", str(config), "-Source", str(feed), "-ConfigFile", str(nconfig),
         "-PackagesDirectory", str(source / "packages"), "-NoHttpCache", "-DirectDownload",
         "-PackageSaveMode", "nupkg;nuspec", "-NonInteractive"], cwd=source, env=env)
    for entry in entries:
        folder = source / "packages" / (entry["id"] + "." + entry["version"])
        ensure_directory(folder)
        # NuGet packages.config stores a copy of the installed .nupkg.
        # Verify what was actually restored, not just the local feed.
        candidates = [p for p in folder.iterdir() if p.name.lower() == entry["name"].lower()]
        if len(candidates) != 1:
            raise ValueError(f"Cannot verify restored NuGet package: {entry['id']}")
        check_digest(candidates[0], entry)


def load_lock(path=LOCK):
    lock = json.loads(path.read_text(encoding="utf-8"))
    if lock["schema_version"] != 1:
        raise ValueError("Unsupported native dependency lock schema")
    archives = {entry["name"]: entry for entry in lock["archives"]}
    if len(archives) != len(lock["archives"]):
        raise ValueError("Duplicate locked asset")
    return archives, lock["rime_recipes"]


def prepare(vendor, stage, kind, archives, recipes):
    ensure_directory(vendor)
    if kind not in ("boost", "rime", "data", "winsparkle"):
        raise ValueError("Unsupported dependency stage")
    if kind == "winsparkle":
        restore_winsparkle(vendor, stage, archives)
        return
    if kind == "data":
        install_data(vendor, stage, recipes)
        return
    names = [BOOST] if kind == "boost" else [
        rime_archive_name(arch, deps) for arch in RIME_ARCHES for deps in (True, False)]
    if kind == "rime":
        from verify_librime_evidence import load_reviewed_lock, verify_archive_pins
        verify_archive_pins(archives, load_reviewed_lock())
    # Verify every relevant asset before any decompression.
    paths = {name: fetch_asset(archives[name], stage) for name in names}
    if kind == "boost":
        bootstrap_boost(vendor, stage, archives, paths)
    elif kind == "rime":
        install_rime(vendor, stage, archives, paths)
    else:
        raise ValueError("Unsupported dependency stage")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--vendor-dir", required=True, type=pathlib.Path)
    parser.add_argument("--stage", required=True, choices=("boost", "rime", "data", "winsparkle"))
    args = parser.parse_args()
    vendor = args.vendor_dir
    ensure_directory(vendor)
    vendor = vendor.resolve(strict=True)
    archives, recipes = load_lock()
    with tempfile.TemporaryDirectory(prefix=".hagemi-deps-", dir=vendor) as tmp:
        prepare(vendor, pathlib.Path(tmp), args.stage, archives, recipes)


if __name__ == "__main__":
    main()
