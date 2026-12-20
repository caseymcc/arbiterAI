#!/usr/bin/env python3
"""Record read-only host counters around one opt-in benchmark, inside its locks."""

import argparse
import glob
import json
import os
from pathlib import Path
import subprocess
import time


def read(path):
    try:
        return Path(path).read_text().strip()
    except (OSError, UnicodeError):
        return None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    command = args.command
    if command and command[0] == "--":
        command = command[1:]
    if not command:
        parser.error("a benchmark command is required")
    patterns = [
        "/sys/class/drm/card[0-9]*/device/gpu_busy_percent",
        "/sys/class/drm/card[0-9]*/device/mem_busy_percent",
        "/sys/class/drm/card[0-9]*/device/hwmon/hwmon*/freq*_input",
        "/sys/class/drm/card[0-9]*/device/hwmon/hwmon*/temp*_input",
        "/sys/class/drm/card[0-9]*/device/hwmon/hwmon*/power*_average",
        "/sys/class/drm/card[0-9]*/device/hwmon/hwmon*/power*_input",
        "/sys/devices/system/cpu/cpu[0-9]*/cpufreq/scaling_cur_freq",
    ]
    files = [
        "/proc/stat", "/proc/loadavg", "/proc/meminfo", "/proc/vmstat",
        "/proc/pressure/cpu", "/proc/pressure/io", "/proc/pressure/memory",
        "/sys/fs/cgroup/cpu.stat", "/sys/fs/cgroup/memory.events",
    ]
    for pattern in patterns:
        files.extend(sorted(glob.glob(pattern)))
    child = subprocess.Popen(command)
    samples = []
    while True:
        started = time.monotonic_ns() / 1e6
        values = {path: read(path) for path in files}
        values["child_stat"] = read(f"/proc/{child.pid}/stat")
        values["child_io"] = read(f"/proc/{child.pid}/io")
        values["thread_schedstat"] = {
            Path(path).parent.name: read(path)
            for path in glob.glob(f"/proc/{child.pid}/task/*/schedstat")
        }
        samples.append({"monotonic_ms": started, "values": values,
                        "read_ms": time.monotonic_ns() / 1e6 - started})
        result = child.poll()
        if result is not None:
            break
        time.sleep(0.25)
    args.output.write_text(json.dumps({
        "command": command, "pid": child.pid, "returncode": result,
        "clock": "CLOCK_MONOTONIC milliseconds",
        "clock_ticks_per_second": os.sysconf("SC_CLK_TCK"),
        "sample_interval_seconds": 0.25, "samples": samples,
        "limits": "Read-only sampled counters; missing counters are null. "
                  "Correlation does not isolate a clock/power/driver cause.",
    }, indent=2) + "\n")
    raise SystemExit(result)


if __name__ == "__main__":
    main()
