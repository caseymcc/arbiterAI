#!/usr/bin/env python3
"""Task 1150 evidence capture; never part of the default test gate."""
import argparse
import collections
import datetime
import fcntl
import hashlib
import json
import os
from pathlib import Path
import re
import resource
import shutil
import signal
import subprocess
import sys
import time
import uuid
import xml.etree.ElementTree as ET


FIXTURES = {
    "NOTHINK_MODEL_PATH": "/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf",
    "THINK_MODEL_PATH": "/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf",
    "MTP_MODEL_PATH": "/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf",
    "TINYGEMMA3_PATH": "/refs/tinygemma3-vision-test/tinygemma3-Q8_0.gguf",
    "MOE_MODEL_PATH": "/refs/stories15m-moe/stories15M_MOE-Q8_0.gguf",
    "MOE_LORA_PATH": "/refs/stories15m-moe-shakespeare-lora-restored/moe_shakespeare15M.gguf",
}
LIMITS = {
    "reviewed": (10, 1500),
    "current": (10, 1500),
    "historical": (8, 1200),
    "focused": (8, 720),
    "localization": (4, 480),
}
LIFECYCLE = "LlamaRuntimeSessionCacheTest.ReadyUnloadAndResetReleaseOldGenerations"
ORIGINAL_ARCHIVES = {
    "softmax-abort-evidence.tar.gz":
        "362d3797a86e21db2bac52dd7d3f84cef1018301a6cbc36a3d2e04a7cdeed26d",
    "4209-review-1102-33949.tar.gz":
        "391094499bf6e874866ef33a3e7d46e8fa9993b5e34513ea67194cea0b577aec",
}


def save(path, value):
    temp = path.with_suffix(path.suffix + ".tmp")
    temp.write_text(json.dumps(value, indent=2) + "\n")
    temp.replace(path)


def sha(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def capture(command, cwd):
    started = time.monotonic()
    try:
        result = subprocess.run(command, cwd=cwd, capture_output=True, text=True, timeout=120)
        return dict(command=command, exit=result.returncode,
                    stdout=result.stdout, stderr=result.stderr,
                    elapsed_seconds=time.monotonic() - started)
    except (OSError, subprocess.TimeoutExpired) as error:
        return dict(command=command, unavailable=str(error),
                    elapsed_seconds=time.monotonic() - started)


def inventory(repo, target, original):
    started = time.monotonic()
    target.mkdir(parents=True, exist_ok=False)
    commands = {
        "head": ["git", "rev-parse", "HEAD"],
        "main": ["git", "rev-parse", "origin/main"],
        "status": ["git", "status", "--porcelain=v1", "--untracked-files=all"],
        "submodules": ["git", "submodule", "status", "--recursive"],
        "os": ["uname", "-a"],
        "cpu": ["lscpu"],
        "compiler": ["c++", "--version"],
        "cmake": ["cmake", "--version"],
        "binary": ["file", "build/linux_x64_debug/arbiterai_tests"],
        "elf": ["readelf", "-n", "build/linux_x64_debug/arbiterai_tests"],
        "linkage": ["ldd", "build/linux_x64_debug/arbiterai_tests"],
        "devices": ["ls", "-l", "/dev/dri", "/dev/kfd"],
        "pci": ["lspci", "-nnk"],
        "vulkan": ["mm", "run", "--lock", "gpu", "--", "vulkaninfo", "--summary"],
        "debugger": ["gdb", "--version"],
        "core_pattern": ["cat", "/proc/sys/kernel/core_pattern"],
    }
    result = {name: capture(command, repo) for name, command in commands.items()}
    shutil.copy2(Path(__file__), target / "capture-script.py")
    result["capture_script_sha256"] = sha(Path(__file__))
    result["os_release"] = Path("/etc/os-release").read_text()
    result["core_rlimit"] = resource.getrlimit(resource.RLIMIT_CORE)
    result["cpu_affinity"] = sorted(os.sched_getaffinity(0))
    for name, command in {
        "dirty.patch": ["git", "diff", "--binary", "HEAD"],
        "staged.patch": ["git", "diff", "--cached", "--binary"],
    }.items():
        with (target / name).open("wb") as stream:
            subprocess.run(command, cwd=repo, stdout=stream, check=True)
    untracked = subprocess.check_output(
        ["git", "ls-files", "--others", "--exclude-standard", "-z"], cwd=repo).decode().split("\0")
    result["untracked_source"] = {}
    for name in untracked:
        if not name or not name.startswith(("src/", "tests/", "scripts/diagnostics/")):
            continue
        source = repo / name
        if source.is_file() and source.suffix in (
                ".c", ".cc", ".cpp", ".h", ".hpp", ".inl", ".py", ".cmake"):
            destination = target / "untracked" / name
            destination.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(source, destination)
            result["untracked_source"][name] = sha(source)
    paths = [
        "build/linux_x64_debug/arbiterai_tests",
        "build/linux_x64_debug/CMakeCache.txt",
        "build/linux_x64_debug/compile_commands.json",
        "build/linux_x64_debug/CMakeFiles/arbiterai_tests.dir/link.txt",
        "vcpkg/custom_ports/llama-cpp/vcpkg.json",
        "vcpkg/custom_ports/llama-cpp/portfile.cmake",
        "vcpkg/custom_ports/llama-cpp/0001-ggml-default-GGML_MAX_NAME-to-160.patch",
        "vcpkg.json", "vcpkg-configuration.json",
        "build/linux_x64_debug/vcpkg_installed/vcpkg/status",
        "build/linux_x64_debug/vcpkg_installed/x64-linux/include/llama.h",
    ]
    installed = repo / "build/linux_x64_debug/vcpkg_installed/x64-linux"
    paths += [str(p.relative_to(repo)) for p in
              (installed / "share/llama-cpp").glob("*") if p.is_file()]
    paths += [str(p.relative_to(repo)) for p in
              (installed / "debug/lib").glob("*ggml*") if p.is_file()]
    paths += [str(p.relative_to(repo)) for p in
              (installed / "debug/lib").glob("*llama*") if p.is_file()]
    result["files"] = {}
    for name in paths:
        source = repo / name
        if not source.is_file():
            result["files"][name] = {"unknown": "not present"}
            continue
        result["files"][name] = {"sha256": sha(source), "bytes": source.stat().st_size}
        if source.suffix not in (".a", ".so") and name != paths[0]:
            destination = target / "files" / name
            destination.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(source, destination)
    result["models"] = {
        key: dict(path=path, sha256=sha(Path(path)), bytes=Path(path).stat().st_size)
        if Path(path).is_file() else dict(path=path, unknown="missing fixture")
        for key, path in FIXTURES.items()
    }
    result["environment"] = {
        key: value for key, value in os.environ.items()
        if key in FIXTURES or key in ("PATH", "LD_LIBRARY_PATH", "OMP_NUM_THREADS",
                                     "MESA_VK_DEVICE_SELECT", "VK_ICD_FILENAMES",
                                     "VK_DRIVER_FILES", "GGML_VK_VISIBLE_DEVICES",
                                     "LD_PRELOAD", "ASAN_OPTIONS", "LSAN_OPTIONS",
                                     "UBSAN_OPTIONS", "TSAN_OPTIONS", "MALLOC_PERTURB_",
                                     "GLIBC_TUNABLES", "GOMP_CPU_AFFINITY", "KMP_AFFINITY")
        or key.endswith("_MODEL_PATH")
        or key.startswith(("GGML_", "LLAMA_", "ARBITERAI_TEST_", "SESSION_CACHE_BENCHMARK",
                           "GTEST_", "OMP_", "OPENBLAS_", "VK_", "MESA_", "AMD_", "RADV_"))
    }
    result["effective_fixture_environment"] = FIXTURES
    result["original_archives"] = {
        path.name: sha(path) for path in original.glob("*.tar.gz")
    }
    if result["original_archives"] != ORIGINAL_ARCHIVES:
        raise RuntimeError("Original archive names/bytes must match the preserved checksums")
    result["binary_source_correspondence"] = "unknown; build log/identity required separately"
    result["utc"] = datetime.datetime.now(datetime.timezone.utc).isoformat()
    result["elapsed_seconds"] = time.monotonic() - started
    save(target / "inventory.json", result)
    return result


def summarize(directory, code, timed_out, repeat, lifecycle_test=LIFECYCLE):
    stdout = (directory / "stdout").read_text(errors="replace")
    stderr = (directory / "stderr").read_text(errors="replace")
    started = re.findall(r"^\[ RUN      \] (.+)$", stdout, re.M)
    completed = re.findall(r"^\[       OK \] ([^ ]+)", stdout, re.M)
    skipped = re.findall(r"^\[  SKIPPED \] ([^ ]+)", stdout, re.M)
    failed = re.findall(r"^\[  FAILED  \] ([^ ]+)", stdout, re.M)
    xml_path = directory / "result.xml"
    xml_error = None
    cases = []
    try:
        cases = list(ET.parse(xml_path).iter("testcase"))
    except (OSError, ET.ParseError) as error:
        xml_error = str(error)
    xml_skips = [c.attrib for c in cases if c.find("skipped") is not None]
    xml_failures = [c.attrib for c in cases if c.find("failure") is not None]
    counts = collections.Counter(started)
    # XML often describes only the last --gtest_repeat iteration. Count stdout too.
    passed = (
        code == 0 and not timed_out and not xml_error and bool(cases)
        and not xml_skips and not xml_failures and not skipped and not failed
        and started == completed and bool(counts)
        and all(count == repeat for count in counts.values())
        and len(cases) * repeat == len(started)
        and all(c.get("status") == "run" and c.get("result") == "completed" for c in cases)
    )
    return dict(
        passing_coverage=passed, exit=code, signal=(-code if code < 0 else
                    code - 128 if 128 < code <= 192 else None),
        timeout=timed_out, xml_error=xml_error, xml_cases=len(cases),
        xml_skips=xml_skips, xml_failures=xml_failures,
        execution_order=started, completed_test_order=completed,
        skipped=skipped, failed=failed, last_started_test=started[-1] if started else None,
        lifecycle_test=lifecycle_test,
        completed_lifecycle_iterations=completed.count(lifecycle_test),
        lifecycle_stage="unknown; inspect raw logs; no stage inferred from a pass",
        diagnostic_lines=[line for line in stderr.splitlines()
                          if re.search(r"restore|generation|unload|soft_max|isnan|buffer size", line, re.I)],
    )


def worker(args):
    directory = Path(args.attempt)
    request = json.loads((directory / "request.json").read_text())
    root = directory.parent
    # Serial budget accounting also prevents concurrent scripts overspending.
    with (root / "budget.lock").open("a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        ledger_path = root / "budget.json"
        ledger = json.loads(ledger_path.read_text()) if ledger_path.exists() else []
        pool = request["pool"]
        relevant = [row for row in ledger if row["pool"] == pool]
        used = sum(row["charged_seconds"] for row in ledger)
        pool_used = sum(row["charged_seconds"] for row in relevant)
        limit_count, limit_seconds = LIMITS[pool]
        if len(ledger) >= 40 or len(relevant) >= limit_count:
            raise RuntimeError("Process allocation exhausted; no launch")
        seconds = min(900, 5400 - used, limit_seconds - pool_used)
        if seconds <= 0:
            raise RuntimeError("Execution allocation exhausted; no launch")
        row = dict(attempt=directory.name, pool=pool, charged_seconds=seconds,
                   state="reserved; if interrupted, charged full timeout")
        ledger.append(row)
        save(ledger_path, ledger)
        save(directory / "launch.json", dict(utc=datetime.datetime.now(
            datetime.timezone.utc).isoformat(), timeout_seconds=seconds,
            lock_wait_and_worker_start_seconds=time.time() - request["request_epoch"]))
        env = os.environ.copy()
        env.update(FIXTURES)
        started = time.monotonic()
        timed_out = False
        with (directory / "stdout").open("wb") as out, (directory / "stderr").open("wb") as err:
            try:
                process = subprocess.Popen(request["command"], cwd=request["repo"], env=env,
                                           stdout=out, stderr=err, start_new_session=True)
                try:
                    code = process.wait(timeout=seconds)
                except subprocess.TimeoutExpired:
                    timed_out = True
                    os.killpg(process.pid, signal.SIGKILL)
                    process.wait()
                    code = process.returncode
            except OSError as error:
                err.write(str(error).encode())
                code = 127
        elapsed = time.monotonic() - started
        row.update(charged_seconds=elapsed, state="finished", exit=code)
        save(ledger_path, ledger)
        result = summarize(directory, code, timed_out, request["repeat"],
                           request["settings"].get("lifecycle_test", LIFECYCLE))
        result.update(inference_seconds=elapsed, pool=pool,
                      configuration=request["configuration"])
        save(directory / "result.json", result)
        print(json.dumps(result, indent=2), flush=True)
        return 0 if result["passing_coverage"] else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=["inventory", "run", "worker"])
    parser.add_argument("--repo", type=Path, default=Path("/app"))
    parser.add_argument("--root", type=Path, default=Path(os.environ.get(
        "MM_TASK_DIR", "/tmp")) / "softmax1150")
    parser.add_argument("--configuration", choices=["current", "reviewed", "historical"])
    parser.add_argument("--pool", choices=LIMITS)
    parser.add_argument("--settings", type=Path, help="JSON: build identity, lifecycle/control settings")
    parser.add_argument("--selector")
    parser.add_argument("--repeat", type=int, default=1)
    parser.add_argument("--attempt")
    args = parser.parse_args()
    if args.action == "worker":
        return worker(args)
    if args.action == "inventory":
        inventory(args.repo.resolve(), args.root / "inventory" / uuid.uuid4().hex,
                  args.root / "original")
        return 0
    if not all([args.configuration, args.pool, args.settings, args.selector]) or args.repeat < 1:
        parser.error("run requires configuration, pool, settings, selector and positive repeat")
    settings = json.loads(args.settings.read_text())
    identity = settings.get("build_identity", {})
    if not all(identity.get(key) for key in
               ("source_sha", "executable_sha256", "build_log", "build_stderr")):
        parser.error("build_identity requires source_sha, executable_sha256, build_log, build_stderr")
    if not settings.get("lifecycle"):
        parser.error("settings must document lifecycle/control settings")
    if args.pool in ("current", "reviewed", "historical") and args.pool != args.configuration:
        parser.error("Exposure pool must match source configuration")
    args.root = args.root.resolve()
    directory = args.root / "attempts" / (
        datetime.datetime.now(datetime.timezone.utc).strftime("%Y%m%dT%H%M%S") + "-" + uuid.uuid4().hex[:8])
    directory.mkdir(parents=True, exist_ok=False)
    setup_start = time.monotonic()
    info = inventory(args.repo.resolve(), directory / "inventory", args.root / "original")
    setup_seconds = time.monotonic() - setup_start
    actual_sha = info["head"].get("stdout", "").strip()
    actual_hash = info["files"]["build/linux_x64_debug/arbiterai_tests"].get("sha256")
    if identity["source_sha"] != actual_sha or identity["executable_sha256"] != actual_hash:
        raise RuntimeError("Declared build source/binary does not match inventory")
    for key in ("build_log", "build_stderr"):
        build_log = Path(identity[key])
        if not build_log.is_file():
            raise RuntimeError("Both build logs must exist and accompany the attempt")
        shutil.copy2(build_log, directory / key)
        settings["build_identity"][key + "_sha256"] = sha(build_log)
    if any("unknown" in model for model in info["models"].values()):
        raise RuntimeError("Exact fixture replay unavailable; declare limitation and adapt explicitly")
    for path in (args.root / "original").glob("*.tar.gz"):
        shutil.copy2(path, directory / path.name)
    command = [
        str(args.repo.resolve() / "build/linux_x64_debug/arbiterai_tests"),
        "--gtest_filter=" + args.selector, "--gtest_repeat=" + str(args.repeat),
        "--gtest_output=xml:" + str(directory / "result.xml"),
    ]
    save(directory / "request.json", dict(command=command, repo=str(args.repo.resolve()),
         configuration=args.configuration, pool=args.pool, repeat=args.repeat,
         settings=settings, setup_seconds=setup_seconds, request_epoch=time.time()))
    lock_command = ["mm", "run", "--lock", "gpu", "--", sys.executable,
                    str(Path(__file__).resolve()), "worker", "--attempt", str(directory)]
    with (directory / "lock.stdout").open("wb") as out, (directory / "lock.stderr").open("wb") as err:
        result = subprocess.run(lock_command, stdout=out, stderr=err)
    print(directory)
    return result.returncode


if __name__ == "__main__":
    sys.exit(main())
