#!/usr/bin/env python3
"""Strict, sequential opt-in runner for the complete prepared Loom matrix."""

import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import xml.etree.ElementTree as ET


CASES = {
    "Text": "DISABLED_PreparedFacadeCompletionChatAndStreaming",
    "Vision": "DISABLED_PreparedImagesChangeFacadeAndChatResults",
    "Embedding": "DISABLED_PreparedFacadeEmbeddings",
    "Recognition": "DISABLED_PreparedFacadeRecognition",
    "Synthesis": "DISABLED_PreparedFacadeSynthesis",
    "Image": "DISABLED_PreparedFacadeImage",
    "Owner": "DISABLED_PreparedEmbeddingRetires",
    "Lifecycle": "DISABLED_PreparedFacadeLoadUnloadAndCancelledPreparation",
    "CrossModality": "DISABLED_QueuedCancellationSwitchingAndShutdown",
}
ASSETS = {
    "OWNER_PACKAGE": True, "OWNER_REFERENCE": False, "EMBEDDING_REFERENCE": False,
    "TEXT_PACKAGE": True, "TEXT_REFERENCE": False, "VISION_PACKAGE": True,
    "RECOGNITION_PACKAGE": True, "RECOGNITION_REFERENCE": False,
    "SYNTHESIS_PACKAGE": True, "IMAGE_PACKAGE": True, "IMAGE_REFERENCE": False,
}
CREDENTIALS = (
    "OPENAI_API_KEY", "ANTHROPIC_API_KEY", "DEEPSEEK_API_KEY",
    "OPENROUTER_API_KEY", "HF_TOKEN", "HUGGING_FACE_HUB_TOKEN",
)


def verify_result(path, row, exit_code):
    if exit_code != 0:
        raise ValueError(f"{row}: process exited {exit_code}")
    root = ET.parse(path).getroot()
    cases = list(root.iter("testcase"))
    expected = f"LoomNative{row}Qualification"
    if len(cases) != 1:
        raise ValueError(f"{row}: expected exactly one case, found {len(cases)}")
    case = cases[0]
    if (case.get("classname") != expected or case.get("name") != CASES[row]
            or case.get("status") != "run" or case.get("result") != "completed"
            or list(case)):
        raise ValueError(f"{row}: missing, wrong, failed or skipped case: {ET.tostring(case).decode()}")
    return {"row": row, "test": f"{expected}.{CASES[row]}", "result": "passed"}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=Path("build/linux_x64_debug/arbiterai_tests"))
    parser.add_argument("--output", type=Path, required=True,
                        help="New evidence directory; existing directories are rejected")
    parser.add_argument("--assets", type=Path,
                        help="Setup-only JSON map of ARBITERAI_LOOM_* variables to absolute prepared paths")
    parser.add_argument("--mm-lock", action="append", default=[],
                        help="Acquire this master-mind lock separately for each row (repeatable)")
    parser.add_argument("--timeout", type=int, default=1800, help="Seconds per row; no automatic retries")
    args = parser.parse_args()
    environment = dict(os.environ)
    if args.assets:
        assets = json.loads(args.assets.read_text())
        allowed = {"ARBITERAI_LOOM_" + key for key in ASSETS}
        if (not isinstance(assets, dict) or not set(assets).issubset(allowed)
                or not all(isinstance(value, str) for value in assets.values())):
            raise ValueError("Assets must be an object containing only documented ARBITERAI_LOOM_* paths")
        environment.update(assets)
    for key, directory in ASSETS.items():
        name = "ARBITERAI_LOOM_" + key
        value = environment.get(name, "")
        path = Path(value)
        if not value or not path.is_absolute() or not (path.is_dir() if directory else path.is_file()):
            raise ValueError(f"{name}: require an existing absolute prepared {'directory' if directory else 'file'}")
    binary = args.binary.resolve(strict=True)
    if not os.access(binary, os.X_OK) or args.timeout <= 0:
        raise ValueError("Require an executable test binary and a positive timeout")
    for name in CREDENTIALS:
        environment.pop(name, None)
    args.output.mkdir(parents=True, exist_ok=False)
    output = args.output.resolve()
    (output / "images").mkdir()
    (output / "audio").mkdir()
    environment["ARBITERAI_LOOM_IMAGE_OUTPUT"] = str(output / "images")
    environment["ARBITERAI_LOOM_SYNTHESIS_OUTPUT"] = str(output / "audio")
    summary = {"status": "incomplete", "expected_rows": list(CASES), "rows": []}
    summary_path = output / "summary.json"
    summary_path.write_text(json.dumps(summary, indent=2) + "\n")
    for row in CASES:
        xml = output / f"{row}.xml"
        command = []
        if args.mm_lock:
            command = ["mm", "run"]
            for lock in args.mm_lock:
                command += ["--lock", lock]
            command += ["--"]
        command += [str(binary), "--gtest_also_run_disabled_tests",
                    f"--gtest_filter=LoomNative{row}Qualification.*", f"--gtest_output=xml:{xml}"]
        print(f"{row}: {' '.join(command)}", flush=True)
        try:
            with (output / f"{row}.stdout").open("w") as stdout, (output / f"{row}.stderr").open("w") as stderr:
                result = subprocess.run(command, env=environment, stdout=stdout, stderr=stderr,
                                        timeout=args.timeout, check=False)
            entry = verify_result(xml, row, result.returncode)
        except (OSError, ValueError, ET.ParseError, subprocess.TimeoutExpired) as error:
            summary["error"] = str(error)
            summary_path.write_text(json.dumps(summary, indent=2) + "\n")
            raise ValueError(f"{row} failed: {error}; retained logs in {output}") from error
        entry["command"] = command
        summary["rows"].append(entry)
        summary_path.write_text(json.dumps(summary, indent=2) + "\n")
        print(f"{row}: passed", flush=True)
    summary["status"] = "passed"
    summary_path.write_text(json.dumps(summary, indent=2) + "\n")
    print(f"All {len(CASES)} required rows passed; no missing or skipped rows. Evidence: {output}")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, ET.ParseError) as error:
        sys.exit(str(error))
