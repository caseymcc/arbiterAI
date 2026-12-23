#!/usr/bin/env python3
"""Setup-only pinned source build. Never called by inference or normal CMake."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tarfile
import urllib.request

ADAPTER = Path(__file__).resolve().parent


def run(*args, **kwargs):
    print("+", " ".join(map(str, args)), flush=True)
    subprocess.run(list(map(str, args)), check=True, **kwargs)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--work-dir", type=Path, required=True)
    parser.add_argument("--prefix", type=Path, required=True)
    parser.add_argument("--system-archive", type=Path)
    parser.add_argument("--source-dir", type=Path)
    parser.add_argument("--build-dir", type=Path)
    parser.add_argument("--dependency-cache", type=Path)
    parser.add_argument("--cc", default="/opt/rocm/llvm/bin/clang")
    parser.add_argument("--cxx", default="/opt/rocm/llvm/bin/clang++")
    parser.add_argument("--parser-cxx", default="/opt/emsdk/upstream/bin/clang++")
    parser.add_argument("--jobs", type=int, default=8)
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    pins = dict(re.findall(r'set\((\w+) "?([^")]+)"?\)', (ADAPTER / "pins.cmake").read_text()))
    revision = pins["ARBITER_LOOM_SYSTEM_REVISION"]
    expected = pins["ARBITER_LOOM_SYSTEM_SHA256"]
    work = args.work_dir.resolve()
    work.mkdir(parents=True, exist_ok=True)
    archive = (args.system_archive or work / "hrx-system.tar.gz").resolve()
    if not archive.exists():
        if args.system_archive:
            parser.error("--system-archive does not exist")
        urllib.request.urlretrieve(
            f"https://codeload.github.com/ROCm/hrx-system/tar.gz/{revision}", archive)
    actual = hashlib.file_digest(archive.open("rb"), "sha256").hexdigest()
    if actual != expected:
        raise SystemExit(f"hrx-system archive SHA256 mismatch: expected {expected}, got {actual}")
    source = (args.source_dir or work / "source").resolve()
    # Validate every build input even when reusing an already prepared tree.
    source.mkdir(parents=True, exist_ok=True)
    original_files = set()
    with tarfile.open(archive) as bundle:
        for member in bundle.getmembers():
            relative = Path(*Path(member.name).parts[1:])
            if not relative.parts:
                continue
            if relative.is_absolute() or ".." in relative.parts or member.issym() or member.islnk():
                raise SystemExit(f"Unsupported archive entry: {member.name}")
            target = source / relative
            if member.isdir():
                target.mkdir(parents=True, exist_ok=True)
            elif member.isfile():
                original_files.add(relative)
                data = bundle.extractfile(member).read()
                if target.exists():
                    if target.is_symlink() or target.read_bytes() != data:
                        raise SystemExit(f"Pinned upstream source differs: {target}")
                else:
                    target.parent.mkdir(parents=True, exist_ok=True)
                    target.write_bytes(data)
                    target.chmod(member.mode & 0o777)
    for target in source.rglob("*"):
        relative = target.relative_to(source)
        if ".git" in relative.parts:
            continue
        if target.is_symlink() or (target.is_file() and relative not in original_files):
            raise SystemExit(f"Unpinned upstream build input: {target}; use a clean source directory")
    build = (args.build_dir or work / "build").resolve()
    dependencies = (args.dependency_cache or work / "dependencies").resolve()
    prefix = args.prefix.resolve()
    env = dict(os.environ, ARBITER_LOOM_PARSER_CXX=str(Path(args.parser_cxx).resolve()))
    run("cmake", "-S", source, "-B", build, "-G", "Ninja",
        "-DCMAKE_BUILD_TYPE=Release", f"-DCMAKE_C_COMPILER={args.cc}",
        f"-DCMAKE_CXX_COMPILER={args.cxx}", "-DLIBHRX_BUILD=OFF",
        "-DBUILD_SHARED_LIBS=OFF", "-DLOOM_IMPORT_CXX=ON",
        "-DLOOM_MEDIA_IMAGE_INPUT=ON",
        f"-DFETCHCONTENT_BASE_DIR={dependencies}",
        f"-DCMAKE_PROJECT_INCLUDE={ADAPTER / 'inject.cmake'}",
        f"-DARBITER_LOOM_PARSER_CXX={args.parser_cxx}", env=env)
    run("cmake", "--build", build, "--parallel", args.jobs,
        "--target", "arbiter_loom_native", "iree_cxx_parser", env=env)
    run("cmake", "--install", build, "--prefix", prefix, "--component", "ArbiterLoomNative")
    share = prefix / "share/arbiter-loom-native"
    share.mkdir(parents=True, exist_ok=True)
    shutil.copy2(source / "MODULE.cmake.lock", share)
    shutil.copy2(ADAPTER / "README.md", share)
    # Preserve a conservative superset of the source/dependency notices, including
    # license directories and individual-source notices in the original source.
    for name, root in (("system", source), ("dependencies", dependencies)):
        for item in root.rglob("*"):
            if not item.is_file() or item.is_symlink():
                continue
            relative = item.relative_to(root)
            if (item.name.upper().startswith(("LICENSE", "NOTICE", "COPYING", "COPYRIGHT"))
                    or any(part.upper() == "LICENSES" for part in relative.parts)):
                destination = share / "notices" / name / relative
                destination.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(item, destination)
    manifest = {
        "pins": pins,
        "system_archive_sha256": actual,
        "adapter_sources_sha256": {
            p.name: hashlib.sha256(p.read_bytes()).hexdigest()
            for p in sorted(ADAPTER.iterdir()) if p.is_file()
        },
        "compilers": {
            name: subprocess.check_output([compiler, "--version"], text=True).strip()
            for name, compiler in (("runtime", args.cxx), ("parser", args.parser_cxx))
        },
        "dependency_lock_sha256": hashlib.sha256((source / "MODULE.cmake.lock").read_bytes()).hexdigest(),
        "adapter_library_sha256": hashlib.sha256(
            (prefix / f"lib/libarbiter_loom_native.so.{pins['ARBITER_LOOM_NATIVE_VERSION']}").read_bytes()).hexdigest(),
    }
    (share / "provenance.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print(f"Prepared private Loom adapter at {prefix}", flush=True)


if __name__ == "__main__":
    main()
