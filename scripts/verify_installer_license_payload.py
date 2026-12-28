"""Verify a partial set of exact upstream license texts for installer staging.

No legal or distribution-completeness attestation. No network, execution or writes.
"""
import hashlib
import json
import os
from pathlib import Path
import stat

from verify_installer_data import (
    expected_inventory, handle_version, identity, plain_directory, plain_file_stat, unique_object,
)

ROOT = Path(__file__).resolve().parents[1]
# Fixed reviewed texts. Source commit references are provenance for the license
# bytes only, not attestation of the full linked binaries or their source closure.
TEXTS = (
    ("weasel", "LICENSE", "licenses/WEASEL_GPL-3.0.txt", 35821,
     "0b383d5a63da644f628d99c33976ea6487ed89aaa59f0b3257992deac1171e6b",
     "818433ecc0e094a4db1023c68b33f24344643ad8",
     "rime/weasel", "4a21139c6cbd7157da36e404369e9ab596b931e6", "LICENSE.txt"),
    ("rime_recipe", "installer/licenses/RIME_RECIPE_LGPL-3.0.txt", "licenses/RIME_RECIPE_LGPL-3.0.txt", 7651,
     "da7eabb7bafdf7d3ae5e9f223aa5bdc1eece45ac569dc21b3b037520b4464768",
     "65c5ca88a67c30becee01c5a8816d964b03862f9", None, None, "LICENSE"),
    ("librime", "installer/licenses/RIME_LIBRARY_LICENSE.txt", "licenses/RIME_LIBRARY_LICENSE.txt", 1513,
     "f67d27a6d2d586fcfed4b4c886a83747095396a39b6641e18e855086be2ec400",
     "f05b7c297121afc7e6115d8e4eada27d049894a1",
     "rime/librime", "49c36d6d1b637962900ac0be4e9fc78b5c09ef33", "LICENSE"),
    ("winsparkle", "installer/licenses/WINSPARKLE_COPYING.txt", "licenses/WINSPARKLE_COPYING.txt", 1213,
     "7a728793d49c0f403ee908c086b6dac34ebb12b5cd5c6b64e286a047fbb0f673",
     "2095b43d4d8eb7ac855044af4cac5017070d6e4a",
     "vslavik/winsparkle", "9f43e81c1dfcdacd4e8f24a2503d332870ae6ab8", "COPYING"),
    ("boost", "installer/licenses/BOOST_LICENSE_1_0.txt", "licenses/BOOST_LICENSE_1_0.txt", 1338,
     "c9bff75738922193e67fa726fa225535870d2aa1059f91452c411736284ad566",
     "36b7cd93cdfbac762f5be4c6ce276df2ea6305c2",
     "boostorg/boost", "ad09f667e61e18f5c31590941e748ac38e5a81bf", "LICENSE_1_0.txt"),
    ("nlohmann_json", "src/provider_wire/LICENSE-nlohmann-json.MIT", "licenses/NLOHMANN_JSON_MIT.txt", 1076,
     "46a65cffd1ea955132d95a8dd921640714a8d6b537d2e4e482d31145ae95b603",
     "a1dacc8dbbd907c4b622ff1f08e279c27465dcbc",
     "nlohmann/json", "55f93686c01528224f448c19128836e7df245f72", "LICENSE.MIT"),
)


def read_stable(root, source, limit, expected_size=None):
    path = root / source
    plain_directory(path.parent)
    before = plain_file_stat(path)
    if not 0 < before.st_size <= limit or (
            expected_size is not None and before.st_size != expected_size):
        raise ValueError("license source byte size mismatch: " + source)
    flags = os.O_RDONLY | getattr(os, "O_BINARY", 0) | getattr(os, "O_NOFOLLOW", 0)
    with os.fdopen(os.open(path, flags), "rb") as stream:
        opened = os.fstat(stream.fileno())
        if not stat.S_ISREG(opened.st_mode) or identity(opened) != identity(before):
            raise ValueError("license source identity changed: " + source)
        raw = stream.read(before.st_size + 1)
        if handle_version(os.fstat(stream.fileno())) != handle_version(opened):
            raise ValueError("license source identity changed: " + source)
    plain_directory(path.parent)
    if identity(plain_file_stat(path)) != identity(before) or len(raw) != before.st_size:
        raise ValueError("license source identity changed: " + source)
    return raw


def exact_text(root, spec):
    name, source, target, size, expected_sha256, expected_blob, repo, commit, original = spec
    raw = read_stable(root, source, size, size)
    digest = hashlib.sha256(raw).hexdigest()
    blob = hashlib.sha1(f"blob {len(raw)}\0".encode("ascii") + raw).hexdigest()
    if len(raw) != size or digest != expected_sha256 or blob != expected_blob:
        raise ValueError("license byte digest mismatch: " + source)
    if not raw.decode("utf-8").strip() or b"\0" in raw:
        raise ValueError("invalid license text: " + source)
    return {"name": name, "source": source, "target": target, "size": size,
            "sha256": digest, "git_blob_sha1": blob,
            "upstream": ({"repo": repo, "commit": commit, "path": original} if repo else None)}


ARCHIVES = {
    "boost_1_84_0.7z": "81a4d10075731966477276c47324ecd9cac02da49899d36c48eba66e40014f25",
    "rime-1.19.0-Windows-msvc-x64.7z": "bbe49f598d85f6877637ddc912eb2915cc9e0d3901cf0853d64296ae6606e124",
    "rime-1.19.0-Windows-msvc-x86.7z": "c1af051ba4937dee04faa9ef3393a8cb4a48c436c917464887882d8973aebb69",
}


RECIPE_SOURCES = (
    ("rime/rime-bopomofo", "03edcf12bc5bcabf79a876eefc849943e8323eda"),
    ("rime/rime-cangjie", "09f8650c378229eeeb720f8e4a00eccb36175382"),
    ("rime/rime-essay", "231c194e114d0cdd33cb8efb436d31faac55b8bc"),
    ("rime/rime-luna-pinyin", "f37b542c8cc41e79682e5e3040154ce6e3f17ff8"),
    ("rime/rime-prelude", "f84155789a78912f7b7dada7549618a7146345b7"),
    ("rime/rime-stroke", "f82e1d854e8bed022a743e6bbdeb798b6193ce07"),
    ("rime/rime-terra-pinyin", "9883eb491ee51be286767c48999a47b6749fdba6"),
)


def read_repo_lock_snapshot(root, source):
    raw = read_stable(root, source, 256 * 1024)
    return (json.loads(raw.decode("utf-8"), object_pairs_hook=unique_object),
            hashlib.sha256(raw).hexdigest())


def read_repo_lock(root, source):
    return read_repo_lock_snapshot(root, source)[0]


def verify_license_payload_with_locks(root):
    """Return the verified report, the exact parsed lock snapshots and their byte digests."""
    root = plain_directory(Path(root))
    sources = ("native-dependencies.lock.json", "installer/production_data.lock.json",
               "upstream.lock.json")
    snapshots = [read_repo_lock_snapshot(root, source) for source in sources]
    native, production, upstream = (snapshot[0] for snapshot in snapshots)
    for name, digest in ARCHIVES.items():
        entries = [x for x in native["archives"] if x["name"] == name]
        if len(entries) != 1 or entries[0]["algorithm"] != "sha256" or entries[0]["digest"] != digest:
            raise ValueError("license archive reference mismatch: " + name)
    expected_inventory(native, production, upstream)
    if upstream["repository"] != "https://github.com/rime/weasel.git" or upstream["commit"] != TEXTS[0][7]:
        raise ValueError("Weasel license source pin mismatch")
    if tuple((r["repo"], r["commit"]) for r in native["rime_recipes"]) != RECIPE_SOURCES:
        raise ValueError("reviewed recipe commit pins changed")
    recipe_spec = TEXTS[1]
    recipes = []
    for recipe, license_ref in zip(native["rime_recipes"], production["recipe_licenses"], strict=True):
        if license_ref["license"] != [{"name": recipe_spec[8], "sha": recipe_spec[5], "size": recipe_spec[3]}]:
            raise ValueError("recipe license source pin mismatch")
        recipes.append({"repo": recipe["repo"], "commit": recipe["commit"], "license_target": recipe_spec[2],
                        "data_targets": ["x64/data/" + f["path"] for f in recipe["files"]]})
    if len(recipes) != 7 or sum(len(r["data_targets"]) for r in recipes) != 29:
        raise ValueError("recipe coverage mismatch")
    report = {"scope": "partial_exact_upstream_license_texts", "complete_distribution_verified": False,
            "corresponding_source_verified": False, "assets": [exact_text(root, spec) for spec in TEXTS],
            "recipes": recipes,
            "remaining": ["OpenCC exact bundled version", "statically linked and transitive dependencies",
                          "other runtime dependencies", "corresponding source and full notices"]}
    return report, (native, production, upstream), dict(zip(sources, (s[1] for s in snapshots), strict=True))


def verify_license_payload(root):
    return verify_license_payload_with_locks(root)[0]


if __name__ == "__main__":
    print(json.dumps(verify_license_payload(ROOT), indent=2, sort_keys=True))
