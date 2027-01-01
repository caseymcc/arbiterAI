#!/usr/bin/env python3
"""Linux x64 static-package regression checks; never changes inspected artifacts."""

import argparse
import collections
import hashlib
import os
from pathlib import Path
import platform
import re
import subprocess
import sys


class InspectionError(Exception):
    pass


def inspect(tool, *arguments):
    command = [tool, *map(str, arguments)]
    try:
        result = subprocess.run(command, capture_output=True, text=True,
                                env={**os.environ, "LC_ALL": "C"})
    except OSError as error:
        raise InspectionError(f"cannot run {tool}: {error}") from error
    if result.returncode or result.stderr:
        raise InspectionError(
            f"inspection failed: {command!r}; exit={result.returncode}; "
            f"stderr={result.stderr.strip()}")
    if not result.stdout.strip():
        raise InspectionError(f"empty inspection output: {command!r}")
    return result.stdout


def require_file(path):
    if not path.is_file():
        raise InspectionError(f"missing required artifact: {path}")


def check_header(text, types):
    fields = dict(re.findall(r"^\s*(Class|Data|Type|Machine):\s*(.*?)\s*$",
                             text, re.MULTILINE))
    if (fields.get("Class") != "ELF64"
            or fields.get("Data") != "2's complement, little endian"
            or fields.get("Machine") != "Advanced Micro Devices X86-64"
            or fields.get("Type", "").split(" ")[0] not in types):
        raise InspectionError(f"unsupported/missing ELF header: {fields}")


def check_archive(path, readelf, ar):
    require_file(path)
    names = inspect(ar, "t", path).splitlines()
    audited = (Path(__file__).resolve().parent.parent
               / "vcpkg/custom_ports/sherpa-onnx/sherpaStackMembers.txt").read_text().splitlines()
    if len(audited) != 37 or len(set(audited)) != 37 or any(not name for name in audited):
        raise InspectionError("invalid audited kernel manifest; expected 37 distinct names")
    counts = collections.Counter(names)
    if len(names) != 761 or len(counts) != 704:
        raise InspectionError(f"{path}: unsupported archive inventory: "
                              f"{len(names)} members/{len(counts)} unique; expected 761/704")
    for name in audited:
        if counts[name] != 1:
            raise InspectionError(f"{path}: required audited member {name}: "
                                  f"expected exactly once, got {counts[name]}")
    index = inspect(readelf, "-W", "-c", path)
    index_header = re.match(r"Index of archive " + re.escape(str(path))
                            + r": \((\d+) entries,", index)
    if not index_header or int(index_header[1]) == 0:
        raise InspectionError(f"{path}: missing/unsupported archive index")
    output = inspect(readelf, "-W", "-h", "-S", path)
    blocks = re.split(r"^File: ", output, flags=re.MULTILINE)
    if blocks[0].strip() or len(blocks) - 1 != len(names):
        raise InspectionError(f"{path}: incomplete archive inspection")
    failures = []
    for name, block in zip(names, blocks[1:]):
        title, _, body = block.partition("\n")
        if title != f"{path}({name})":
            raise InspectionError(f"{path}: archive member order/identity mismatch: {title}")
        check_header(body, {"REL"})
        count = re.search(r"^\s*Number of section headers:\s*(\d+)\s*$",
                          body, re.MULTILINE)
        rows = re.findall(r"^\s*\[\s*\d+\]\s+.*$", body, re.MULTILINE)
        if not count or len(rows) != int(count[1]):
            raise InspectionError(f"{path}({name}): incomplete section headers")
        notes = [row for row in rows if ".note.GNU-stack" in row]
        if not notes:
            failures.append(f"{name}: missing .note.GNU-stack")
            continue
        if len(notes) != 1:
            raise InspectionError(f"{path}({name}): duplicate stack declarations")
        note = re.fullmatch(
            r"\s*\[\s*\d+\]\s+\.note\.GNU-stack\s+PROGBITS\s+"
            r"[0-9a-f]+\s+[0-9a-f]+\s+([0-9a-f]+)\s+[0-9a-f]+\s+"
            r"([A-Z]*)\s+\d+\s+\d+\s+\d+\s*", notes[0])
        if not note:
            raise InspectionError(f"{path}({name}): unsupported stack declaration: {notes[0]}")
        if "X" in note[2]:
            failures.append(f"{name}: explicit executable .note.GNU-stack (flags={note[2]})")
        elif int(note[1], 16) or note[2]:
            failures.append(f"{name}: unexpected stack declaration size/flags")
    if failures:
        raise InspectionError(f"{path}: {len(failures)} invalid stack declarations:\n  "
                              + "\n  ".join(failures))
    digest = hashlib.sha256(path.read_bytes()).hexdigest()
    print(f"PASS archive {path}: sha256={digest}; 761 non-executable notes; "
          f"{len(audited)} audited kernels present exactly once")


def check_elf(path, readelf):
    require_file(path)
    output = inspect(readelf, "-W", "-h", "-l", path)
    check_header(output, {"EXEC", "DYN"})
    rows = re.findall(r"^\s*GNU_STACK\s+.*$", output, re.MULTILINE)
    if len(rows) != 1:
        raise InspectionError(f"{path}: expected one present GNU_STACK, got {len(rows)}")
    match = re.fullmatch(r"\s*GNU_STACK(?:\s+0x[0-9a-f]+){5}\s+"
                         r"([RWE ]+)\s+0x[0-9a-f]+\s*", rows[0])
    if not match:
        raise InspectionError(f"{path}: unsupported GNU_STACK inspection: {rows[0]}")
    flags = match[1].replace(" ", "")
    if "E" in flags:
        raise InspectionError(f"{path}: executable GNU_STACK (flags={flags})")
    if flags != "RW":
        raise InspectionError(f"{path}: unexpected GNU_STACK flags={flags}; expected RW")
    print(f"PASS ELF {path}: present GNU_STACK flags={flags}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_subparsers(dest="mode", required=True)
    archive = mode.add_parser("archives")
    archive.add_argument("--package-root", type=Path, required=True)
    archive.add_argument("--build-type", choices=("both", "release", "debug"), default="both")
    elf = mode.add_parser("elf")
    elf.add_argument("--build-dir", type=Path)
    elf.add_argument("--consumer", type=Path)
    elf.add_argument("--file", type=Path, action="append", default=[])
    parser.add_argument("--readelf", default="readelf")
    parser.add_argument("--ar", default="ar")
    args = parser.parse_args()
    if platform.system() != "Linux" or platform.machine() not in ("x86_64", "AMD64"):
        parser.error("this inspection applies only to Linux x86_64 static packages")
    if args.mode == "archives":
        paths = []
        if args.build_type in ("both", "release"):
            paths.append(args.package_root / "lib/libonnxruntime.a")
        if args.build_type in ("both", "debug"):
            paths.append(args.package_root / "debug/lib/libonnxruntime.a")
        check = lambda path: check_archive(path, args.readelf, args.ar)
    else:
        paths = list(args.file)
        if args.build_dir:
            paths.extend(args.build_dir / name for name in (
                "arbiterAI-server", "arbiterAI-cli", "arbiterAI-mock",
                "arbiterAI-proxy", "arbiterai_tests"))
        if args.consumer:
            paths.append(args.consumer)
        if not paths:
            parser.error("elf requires --build-dir, --consumer or --file")
        check = lambda path: check_elf(path, args.readelf)
    failures = 0
    for path in paths:
        try:
            check(path)
        except (InspectionError, OSError, UnicodeError) as error:
            print(f"FAIL {error}", file=sys.stderr)
            failures += 1
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
