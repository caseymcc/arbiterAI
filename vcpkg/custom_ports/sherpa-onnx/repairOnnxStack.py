#!/usr/bin/env python3
"""Repair only the audited Sherpa 1.10.39 Linux x64 static ONNX 1.17.1 archive.

See docs/sherpa-onnx-stack-evidence.md for the source audit and preservation proof.
All edits happen in a temporary directory; publish only after verification.
"""

import argparse
import collections
import hashlib
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile


ORIGINAL_SHA256 = "897c9265b69a036865c607c95f69feb5267ef337ce14345940133e8bf3798e2d"


class RepairError(Exception):
    pass


def require(condition, message):
    if not condition:
        raise RepairError(message)


def run(*command, output_required=False):
    result = subprocess.run(list(map(str, command)), capture_output=True,
                            env={**os.environ, "LC_ALL": "C"})
    require(not result.returncode and not result.stderr,
            f"tool failed: {command!r}; exit={result.returncode}; "
            f"stderr={result.stderr.decode(errors='replace').strip()}")
    require(not output_required or result.stdout.strip(),
            f"empty tool output: {command!r}")
    return result.stdout


def members(blob):
    """Read GNU ar members by occurrence, retaining repeated C++ basenames."""
    require(blob[:8] == b"!<arch>\n", "unsupported archive signature")
    position = 8
    long_names = b""
    result = []
    while position < len(blob):
        header = blob[position:position + 60]
        require(len(header) == 60 and header[58:] == b"`\n",
                "corrupt archive member header")
        size = int(header[48:58])
        require(size >= 0 and position + 60 + size <= len(blob),
                "truncated archive member")
        name = header[:16].decode("ascii").rstrip()
        data = blob[position + 60:position + 60 + size]
        position += 60 + size + size % 2
        if name == "//":
            long_names = data
        elif name == "/":
            continue
        else:
            if name.startswith("/"):
                offset = int(name[1:])
                require(0 <= offset < len(long_names), "invalid archive long name")
                end = long_names.find(b"/\n", offset)
                require(end >= offset, "unterminated archive long name")
                name = long_names[offset:end].decode("ascii")
            else:
                require(name.endswith("/"), "unsupported archive member name")
                name = name[:-1]
            require(name and "/" not in name and "\\" not in name,
                    "unsafe archive member name")
            result.append((name, data))
    require(position == len(blob), "invalid archive alignment")
    return result


def stack_note(blob):
    """Read numeric ELF64 section headers, without inferring linker defaults."""
    require(len(blob) >= 64 and blob[:7] == b"\x7fELF\x02\x01\x01",
            "unsupported ELF encoding")
    require(struct.unpack_from("<HHI", blob, 16) == (1, 62, 1),
            "expected x86-64 relocatable ELF")
    offset = struct.unpack_from("<Q", blob, 40)[0]
    size, count, names_index = struct.unpack_from("<HHH", blob, 58)
    require(size == 64 and count > 0 and 0 < names_index < count
            and offset + size * count <= len(blob),
            "unsupported/truncated ELF section table")
    sections = [struct.unpack_from("<IIQQQQIIQQ", blob, offset + i * size)
                for i in range(count)]
    names_section = sections[names_index]
    require(names_section[1] == 3, "invalid ELF section name table")
    names = blob[names_section[4]:names_section[4] + names_section[5]]
    require(len(names) == names_section[5], "truncated ELF section names")
    notes = []
    for section in sections:
        require(section[0] < len(names), "invalid ELF section name offset")
        end = names.find(b"\0", section[0])
        require(end >= 0, "unterminated ELF section name")
        if names[section[0]:end] == b".note.GNU-stack":
            require(not section[2] & 4,
                    "explicit executable .note.GNU-stack; refusing to clear it")
            require(section[1] == 1 and section[2] == 0 and section[5] == 0,
                    "unsupported .note.GNU-stack type/flags/size")
            notes.append(section)
    require(len(notes) <= 1, "duplicate .note.GNU-stack")
    return bool(notes)


def archive_index(readelf, path):
    # readelf reports symbol names and member names, independent of changed offsets.
    text = run(readelf, "-W", "-c", path, output_required=True).decode("utf-8")
    lines = text.splitlines()
    header = re.fullmatch(re.escape(f"Index of archive {path}: ")
                          + r"\((\d+) entries, 0x[0-9a-f]+ bytes in the symbol table\)",
                          lines[0] if lines else "")
    require(header and int(header[1]) > 0,
            "missing/unsupported archive index")
    entries = []
    symbols = 0
    for line in lines[1:]:
        member = re.fullmatch(re.escape(f"Contents of binary {path}(")
                              + r"([^()]+)\) at offset 0x[0-9a-f]+", line)
        if member:
            entries.append(("member", member[1]))
        else:
            require(line.startswith("\t") and entries,
                    "unsupported archive index entry")
            entries.append(("symbol", line[1:]))
            symbols += 1
    require(symbols == int(header[1]), "incomplete archive index entries")
    return entries


def repair(path, audited, args):
    original = path.read_bytes()
    digest = hashlib.sha256(original).hexdigest()
    # Inspect explicit requirements even if the artifact pin has changed.
    before = members(original)
    missing = []
    for name, data in before:
        try:
            if not stack_note(data):
                missing.append(name)
        except RepairError as error:
            raise RepairError(f"{path}({name}): {error}") from error
    require(digest == ORIGINAL_SHA256,
            f"{path}: unaudited archive SHA256 {digest}; expected {ORIGINAL_SHA256}")
    counts = collections.Counter(name for name, _ in before)
    require(len(before) == 761 and len(counts) == 704,
            "unsupported archive member inventory; expected 761/704")
    require(all(counts[name] == 1 for name in audited),
            "audited members must occur exactly once")
    require(len(missing) == 37 and set(missing) == set(audited),
            "missing-note inventory differs from the 37 audited kernels")
    original_index = archive_index(args.readelf, path)
    with tempfile.TemporaryDirectory(prefix="onnx-stack-", dir=path.parent) as scratch:
        work = Path(scratch)
        empty = work / "empty"
        empty.touch()
        replacements = {}
        for name, data in before:
            if name not in audited:
                continue
            member = work / name
            member.write_bytes(data)
            run(args.objcopy, "--add-section", f".note.GNU-stack={empty}",
                "--set-section-flags", ".note.GNU-stack=noload,readonly", member)
            replacements[name] = member.read_bytes()
            require(stack_note(replacements[name]), f"{name}: missing repaired note")
            roundtrip = work / "roundtrip.o"
            run(args.objcopy, "--remove-section", ".note.GNU-stack", member, roundtrip)
            require(roundtrip.read_bytes() == data,
                    f"{name}: note-removal roundtrip changed original object bytes")
        output = work / "libonnxruntime.a"
        output.write_bytes(original)
        run(args.ar, "rDs", output, *(work / name for name in audited))
        run(args.ranlib, "-D", output)
        after = members(output.read_bytes())
        require(len(before) == len(after), "archive member count changed")
        for (name, data), (new_name, new_data) in zip(before, after):
            require(name == new_name, "archive member identity/order changed")
            require(new_data == replacements.get(name, data),
                    f"{name}: unexpected archive member bytes")
            require(stack_note(new_data), f"{name}: missing final stack note")
        require(archive_index(args.readelf, output) == original_index,
                "archive index symbols/member identity/order changed")
        corrected_digest = hashlib.sha256(output.read_bytes()).hexdigest()
        output.chmod(path.stat().st_mode & 0o777)
        output.replace(path)
    print(f"PASS repaired {path}: {digest} -> {corrected_digest}; "
          "37 exact object roundtrips; 724 unchanged objects; "
          "761 members in original order; all notes non-executable; index unchanged")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--archive", type=Path, action="append", required=True)
    for tool in ("objcopy", "ar", "ranlib", "readelf"):
        parser.add_argument(f"--{tool}", default=tool)
    args = parser.parse_args()
    try:
        audited = (Path(__file__).with_name("sherpaStackMembers.txt")
                   .read_text().splitlines())
        require(len(audited) == 37 and len(set(audited)) == 37
                and all(name.endswith(".S.o") and "/" not in name
                        and "\\" not in name for name in audited),
                "invalid audited kernel manifest")
        for path in args.archive:
            repair(path, audited, args)
    except (RepairError, OSError, ValueError, UnicodeError, struct.error) as error:
        print(f"FAIL ONNX stack repair: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
