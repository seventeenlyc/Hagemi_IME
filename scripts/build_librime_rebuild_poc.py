"""Hosted dual-architecture experimental source rebuild, not an installer or formal release."""
import argparse
import re
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import tempfile

import verify_librime_rebuild_inputs as v

ROOT = Path(__file__).resolve().parents[1]


def run(args, **kw):
    print("+", *map(str, args), flush=True)
    subprocess.run(list(map(str, args)), check=True, **kw)


def sha(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def extract(path, entry, dest, seven):
    # Runner-only fresh private workspace; reverify exact bytes under read lock.
    with v.locked_archive(path) as stream:
        if hashlib.file_digest(stream, "sha256").hexdigest() != entry["sha256"]:
            raise ValueError("archive changed before extraction")
        stream.seek(0)
        if entry["format"] == "tar.gz":
            v.verify_tar(stream, entry)
            stream.seek(0)
            with tarfile.open(fileobj=stream, mode="r:gz") as archive:
                archive.extractall(dest, filter="data")
        else:
            run([seven, "x", "-y", "-bd", "-o" + str(dest), path])
        stream.seek(0)
        if hashlib.file_digest(stream, "sha256").hexdigest() != entry["sha256"]:
            raise ValueError("archive changed during extraction")
    source = dest / entry["root"]
    if not source.is_dir():
        raise ValueError("expected source root missing")
    return source


def one(paths):
    paths = list(paths)
    if len(paths) != 1:
        raise RuntimeError("expected one path: " + str(paths))
    return paths[0]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--arch", choices=("x64", "x86"), required=True)
    arch = parser.parse_args().arch
    platform = {"x64": "x64", "x86": "Win32"}[arch]
    if os.name != "nt" or os.environ.get("GITHUB_ACTIONS") != "true" or os.environ.get("RUNNER_ENVIRONMENT") != "github-hosted":
        raise RuntimeError("GitHub-hosted Windows only")
    manifest = v.load_lock()
    root = Path(tempfile.mkdtemp(prefix="hrp-"+arch+"-", dir=os.environ["RUNNER_TEMP"]))
    archives = root / "archives"
    source_dir = root / "src"
    prefix = root / "prefix"
    for p in (archives, source_dir, prefix):
        p.mkdir()
    seven = Path(os.environ["ProgramFiles"]) / "7-Zip" / "7z.exe"
    selected = [e for e in manifest["archives"] if e["role"] == "poc_runtime"]
    for e in selected:
        run(["curl.exe", "--fail", "--location", "--silent", "--show-error", "--retry", "3",
             "--retry-all-errors", "--connect-timeout", "20", "--max-time", "240",
             "--proto", "=https", "--proto-redir", "=https", e["url"], "--output", archives / e["name"]])
    evidence = v.verify_inputs(archives, manifest, True, str(seven))
    src = {e["name"]: extract(archives/e["name"], e, source_dir, seven) for e in selected}
    common = ["-G", "Visual Studio 17 2022", "-A", platform, "-DCMAKE_POLICY_DEFAULT_CMP0091=NEW",
              "-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded", "-DCMAKE_INSTALL_PREFIX="+str(prefix),
              "-DCMAKE_INSTALL_LIBDIR=lib", "-DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF",
              "-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF", "-DFETCHCONTENT_FULLY_DISCONNECTED=ON"]
    builds = {}
    def configure(name, directory, options, env=None):
        build = root/name
        run(["cmake", "-S", directory, "-B", build, *common, *options], env=env)
        builds[name] = build
        return build
    def build(name, target="INSTALL", env=None):
        run(["cmake", "--build", builds[name], "--config", "Release", "--target", target, "--parallel", "2"], env=env)
    configure("leveldb", src["leveldb.tar.gz"], ["-DBUILD_SHARED_LIBS=OFF", "-DLEVELDB_BUILD_TESTS=OFF",
              "-DLEVELDB_BUILD_BENCHMARKS=OFF", "-DHAVE_CRC32C=OFF", "-DHAVE_SNAPPY=OFF",
              "-DHAVE_ZSTD=OFF", "-DHAVE_TCMALLOC=OFF"])
    build("leveldb")
    configure("yaml", src["yaml-cpp.tar.gz"], ["-DBUILD_SHARED_LIBS=OFF", "-DYAML_BUILD_SHARED_LIBS=OFF",
              "-DYAML_CPP_BUILD_TESTS=OFF", "-DYAML_CPP_BUILD_TOOLS=OFF", "-DYAML_CPP_BUILD_CONTRIB=OFF"])
    build("yaml")
    oc = src["opencc.tar.gz"]
    configure("opencc", oc, ["-DBUILD_SHARED_LIBS=OFF", "-DOPENCC_ENABLE_INSTALL=ON", "-DENABLE_GTEST=OFF",
              "-DENABLE_BENCHMARK=OFF", "-DBUILD_OPENCC_JIEBA_PLUGIN=OFF", "-DBUILD_PYTHON=OFF",
              "-DBUILD_DOCUMENTATION=OFF", "-DUSE_SYSTEM_MARISA=OFF", "-DUSE_SYSTEM_RAPIDJSON=OFF",
              "-DUSE_SYSTEM_TCLAP=OFF", "-DOPENCC_DICT_FORMAT=ocd2", "-DCMAKE_DISABLE_FIND_PACKAGE_Git=ON",
              "-DPython3_EXECUTABLE="+sys.executable])
    build("opencc")
    # The actual OpenCC-bundled marisa variant is the only compiled variant.
    shutil.copytree(oc/"deps/marisa-0.3.1/include", prefix/"include", dirs_exist_ok=True)
    rime = src["librime.tar.gz"]
    for plugin in ("octagram", "predict"):
        shutil.copytree(src[plugin+".tar.gz"], rime/"plugins"/plugin)
    env = os.environ.copy()
    env["RIME_PLUGINS"] = "octagram predict"
    libs = prefix/"lib"
    inc = prefix/"include"
    boost = src["boost_1_92_0.7z"]
    options = ["-DBUILD_SHARED_LIBS=ON", "-DBUILD_STATIC=ON", "-DBUILD_MERGED_PLUGINS=ON",
               "-DBUILD_TEST=OFF", "-DBUILD_DATA=OFF", "-DBUILD_SAMPLE=OFF", "-DBUILD_TOOLS=OFF",
               "-DENABLE_EXTERNAL_PLUGINS=OFF", "-DENABLE_TIMESTAMP=OFF",
               "-DCMAKE_POLICY_DEFAULT_CMP0167=OLD", "-DBoost_NO_SYSTEM_PATHS=ON",
               "-DBoost_NO_BOOST_CMAKE=ON", "-DBOOST_ROOT="+str(boost), "-DBOOST_INCLUDEDIR="+str(boost),
               "-DX11Keysym="+str(rime/"include"), "-DYamlCpp_NEW_API="+str(inc)]
    for key, patterns in (("LevelDb", ("leveldb.lib","libleveldb.lib")),
                          ("YamlCpp", ("yaml-cpp.lib","libyaml-cppmt.lib")),
                          ("Marisa", ("marisa.lib","libmarisa.lib")),
                          ("Opencc", ("opencc.lib",))):
        lib = one(libs / n for n in patterns if (libs/n).is_file())
        options.extend(["-D"+key+"_LIBRARY="+str(lib), "-D"+key+"_INCLUDE_PATH="+str(inc)])
    rb = configure("rime", rime, options, env)
    cache = (rb/"CMakeCache.txt").read_text(encoding="utf-8")
    boost_lines = [x for x in cache.splitlines() if x.startswith("Boost_INCLUDE_DIR:")]
    if len(boost_lines) != 1 or Path(boost_lines[0].split("=",1)[1]).resolve() != boost.resolve():
        raise RuntimeError("Boost did not resolve to pinned source tree: "+str(boost_lines))
    build("rime", "rime", env)
    dll = one(rb.rglob("rime.dll"))
    lib = one(rb.rglob("rime.lib"))
    import installer_package_slice as package
    from verify_native_msvc_runtime import dynamic_msvc_import
    import struct
    metadata = package.parse_pe_metadata(dll)
    raw = dll.read_bytes()
    offset, = struct.unpack_from("<I", raw, 0x3c)
    flags, = struct.unpack_from("<H", raw, offset + 22)
    if metadata["arch"] != arch or not flags & 0x2000:
        raise RuntimeError("expected "+arch+" DLL")
    if any(dynamic_msvc_import(name) for name in metadata["imports"] + metadata["delay_imports"]):
        raise RuntimeError("unexpected dynamic MSVC runtime dependency")
    # Run direct ABI smoke using the freshly rebuilt DLL, never an upstream DLL.
    shared = root/"data"
    user = root/"user"
    shutil.copytree(rime/"data/minimal", shared)
    user.mkdir()
    shutil.copytree(prefix/"share/opencc", shared/"opencc")
    smoke = configure("smoke", ROOT/"tests/librime_rebuild_poc",
                      ["-DRIME_INCLUDE="+str(rime/"src"), "-DRIME_LIBRARY="+str(lib)])
    build("smoke", "rime_smoke")
    exe = one(smoke.rglob("rime_smoke.exe"))
    shutil.copyfile(dll, exe.parent/dll.name)
    if sha(exe.parent/dll.name) != sha(dll):
        raise RuntimeError("smoke DLL mismatch")
    run([exe, shared, user], cwd=exe.parent)
    # Record actual per-build compiler identity, not a claim that the runner image is immutable.
    compilers = {}
    for name, build_dir in builds.items():
        compiler_file = one((build_dir/"CMakeFiles").glob("*/CMakeCXXCompiler.cmake"))
        compiler_text = compiler_file.read_text(encoding="utf-8")
        def cmake_value(key):
            match = re.search(r'^set\('+re.escape(key)+r' "([^"]+)"\)', compiler_text, re.MULTILINE)
            if not match:
                raise RuntimeError("missing compiler identity: "+key)
            return match.group(1)
        compiler = Path(cmake_value("CMAKE_CXX_COMPILER"))
        version = cmake_value("CMAKE_CXX_COMPILER_VERSION")
        if not compiler.is_file() or cmake_value("CMAKE_CXX_COMPILER_ID") != "MSVC":
            raise RuntimeError("unexpected compiler")
        compilers[name] = {"path":str(compiler), "version":version, "sha256":sha(compiler)}
    opencc_data = prefix/"share/opencc"
    dictionaries = [{"path":p.relative_to(opencc_data).as_posix(),
                     "sha256":sha(p), "size":p.stat().st_size}
                    for p in sorted(opencc_data.rglob("*")) if p.is_file()]
    if not dictionaries:
        raise RuntimeError("missing generated OpenCC data")
    from opencc_dictionary_evidence import verify_generated
    decoded = root/"opencc-semantic-decode"
    decoded.mkdir()
    semantics = verify_generated(opencc_data, oc, builds["opencc"],
                                 prefix/"bin/opencc_dict.exe", decoded)
    print(f"OpenCC source and native decoded dictionary semantics: {len(semantics)}/22 PASS", flush=True)
    # Record actual PE headers and import evidence, not complete loader closure.
    report = {"scope":"hosted experimental "+arch+" rebuild only","arch":arch, "production_release_ready":False,
              "complete_corresponding_source_verified":False,"enable_librime_lua":False,
              "source_input_evidence":evidence,"marisa_compiled_variant":"OpenCC bundled 0.3.1; standalone archive verified but not compiled",
              "git_sha":os.environ["GITHUB_SHA"],"runner_image":os.environ.get("ImageVersion"),
              "cmake":subprocess.check_output(["cmake","--version"],text=True),
              "visual_studio_cache": [x for x in cache.splitlines() if x.startswith(("CMAKE_GENERATOR_INSTANCE:","CMAKE_VS_PLATFORM_TOOLSET","CMAKE_CXX_COMPILER:"))],
              "compilers":compilers,"generated_opencc_data":dictionaries,
              "opencc_dictionary_semantics":semantics,
              "rime_dll_sha256":sha(dll),"rime_dll_size":dll.stat().st_size,
              "pe":metadata,"actual_offline_typing_smoke":"PASS"}
    (ROOT/"librime-rebuild-poc-evidence.json").write_text(json.dumps(report,indent=2,default=str),encoding="utf-8")


if __name__ == "__main__":
    main()
