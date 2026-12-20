#!/usr/bin/env python3
"""Inspect real yield-debt traces; no acceptance gate or causal host attribution."""

import argparse
import json
import math
from pathlib import Path
import statistics


def stats(values):
    if not values:
        return None
    values = sorted(values)
    return {"n": len(values), "mean": statistics.mean(values),
            "p50": values[math.ceil(.50 * len(values)) - 1],
            "p95": values[math.ceil(.95 * len(values)) - 1], "max": values[-1]}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reports", nargs="+", type=Path)
    args = parser.parse_args()
    reports = [(path, json.loads(path.read_text())) for path in args.reports]
    baselines = {}
    seen = set()
    for path, report in reports:
        key = (report["mode"], report["prefill_yield"], report["trial"])
        if key in seen:
            parser.error(f"{path}: duplicate mode/yield/trial")
        seen.add(key)
        if report["mode"] == "baseline":
            baselines[report["trial"]] = report
    output = []
    for path, report in reports:
        if not report["valid"] or not report.get("timing_steps"):
            parser.error(f"{path}: needs a valid timing-traced run")
        baseline = baselines.get(report["trial"])
        if baseline is None:
            parser.error(f"{path}: missing paired baseline")
        for key in ("revision", "model_description", "actual_total_context", "batch",
                    "ubatch", "threads", "threads_batch", "generator_prompt_cells",
                    "cold_prompt_cells", "gpu_layers", "cpp_assertions", "speculation",
                    "model_bytes", "llama_cpp", "kv_type_k", "kv_type_v", "kv_unified",
                    "flash_attention", "checkpoint_max_per_slot", "checkpoint_min_step",
                    "swa_full", "adapters", "temperature", "seed", "ignore_eos",
                    "cache_prompt", "host_session_cache", "equal_priority"):
            if report[key] != baseline[key]:
                parser.error(f"{path}: baseline differs at {key}")
        bursts = []
        for i, stream in enumerate(report["generators"]):
            burst = stream["burst"]
            delivery = stream["delivery_ms"][burst["start_index"]:burst["end_index"] + 1]
            base = baseline["generators"][i]["burst"]
            duration = delivery[-1] - delivery[0]
            if (len(delivery) != burst["tokens"] + 1
                    or abs(duration - burst["duration_ms"]) > 1e-6
                    or not burst["overlap_valid"]
                    or stream["finished_ms"] <= delivery[-1]
                    or (report["cold"] and delivery[-1] >= report["cold"]["delivery_ms"][0])):
                parser.error(f"{path}: invalid timestamps/overlap")
            bursts.append({"generator": i, "ms": duration,
                           "baseline_ms": base["duration_ms"],
                           "ratio": duration / base["duration_ms"],
                           "gaps_ms": stats([b - a for a, b in zip(delivery, delivery[1:])])})
        # An interior common window avoids fractional/boundary step attribution.
        start = max(s["burst"]["start_ms"] for s in report["generators"])
        end = min(s["burst"]["end_ms"] for s in report["generators"])
        groups = {"prefill": [], "generation": [], "generation_after_prefill": [],
                  "generation_after_generation": []}
        for index, (step, following) in enumerate(zip(report["timing_steps"], report["timing_steps"][1:])):
            if step["target_start_ms"] < start or following["target_start_ms"] > end:
                continue
            group = "prefill" if step["attempted_cells"] > 0 else "generation"
            wall = following["target_start_ms"] - step["target_start_ms"]
            row = {"wall_ms": wall, "process_cpu_ms": following["process_cpu_ms"] - step["process_cpu_ms"]}
            if "accounted_ms" in step:
                if abs(step["debt_after_ms"] - following["debt_before_ms"]) > 1e-6:
                    parser.error(f"{path}: debt changed outside the accounted step or reset")
                delta = step["debt_after_ms"] - step["debt_before_ms"]
                expected = delta * (100 - report["prefill_yield"]) / report["prefill_yield"] if group == "prefill" else -delta
                if abs(expected - step["accounted_ms"]) > 1e-6 or expected < 0:
                    parser.error(f"{path}: debt/trace inconsistency")
                row["accounted_ms"] = expected
                row["outside_accounting_ms"] = wall - expected
            if step["first_delivery_ms"] >= 0:
                row["target_to_first_delivery_ms"] = step["first_delivery_ms"] - step["target_start_ms"]
                row["first_to_last_delivery_ms"] = step["last_delivery_ms"] - step["first_delivery_ms"]
                row["first_to_last_delivery_cpu_ms"] = step["last_delivery_cpu_ms"] - step["first_delivery_cpu_ms"]
            groups[group].append(row)
            if group == "generation" and index > 0:
                previous = report["timing_steps"][index - 1]
                groups["generation_after_prefill" if previous["attempted_cells"] > 0
                       else "generation_after_generation"].append(row)
        summary = {}
        for group, rows in groups.items():
            summary[group] = {"steps": len(rows)}
            for key in ("wall_ms", "process_cpu_ms", "accounted_ms", "outside_accounting_ms",
                        "target_to_first_delivery_ms", "first_to_last_delivery_ms",
                        "first_to_last_delivery_cpu_ms"):
                values = [r[key] for r in rows if key in r]
                summary[group][key] = {"sum": sum(values), "stats": stats(values)}
        host = json.loads(path.with_suffix(".host.json").read_text())
        epoch = report["timing_epoch_ms"]
        samples = [s for s in host["samples"] if start <= s["monotonic_ms"] - epoch <= end]
        counters = {}
        if samples:
            paths = samples[0]["values"].keys()
            for counter in paths:
                if counter.startswith("/sys/class/drm"):
                    values = [float(s["values"][counter]) for s in samples if s["values"].get(counter) is not None]
                    counters[counter] = stats(values)
            counters["sample_read_ms"] = stats([s["read_ms"] for s in samples])
            first, last = samples[0]["values"], samples[-1]["values"]
            for counter in ("/sys/fs/cgroup/cpu.stat", "/sys/fs/cgroup/memory.events"):
                def fields(text):
                    return dict(line.split() for line in (text or "").splitlines())
                before, after = fields(first.get(counter)), fields(last.get(counter))
                counters[counter + " delta"] = {
                    key: int(after[key]) - int(value) for key, value in before.items() if key in after
                }
            for resource in ("cpu", "io", "memory"):
                counter = "/proc/pressure/" + resource
                def totals(text):
                    return {line.split()[0]: int(line.split("total=")[1])
                            for line in (text or "").splitlines()}
                before, after = totals(first.get(counter)), totals(last.get(counter))
                counters[counter + " total delta_us"] = {
                    key: after[key] - value for key, value in before.items() if key in after
                }
            waits, runtime = 0, 0
            for a, b in zip(samples, samples[1:]):
                before, after = a["values"]["thread_schedstat"], b["values"]["thread_schedstat"]
                for tid in before.keys() & after.keys():
                    if before[tid] is not None and after[tid] is not None:
                        x, y = list(map(int, before[tid].split())), list(map(int, after[tid].split()))
                        runtime += max(0, y[0] - x[0])
                        waits += max(0, y[1] - x[1])
            counters["child_threads_schedstat_delta_ms"] = {"runtime": runtime / 1e6, "runqueue_wait": waits / 1e6}
        output.append({"file": str(path), "mode": report["mode"], "yield": report["prefill_yield"],
                       "trial": report["trial"], "reference_size": report["reference_size"],
                       "warmup_ms": report["warmup"]["finished_ms"] - report["warmup"]["submitted_ms"],
                       "bursts": bursts, "common_window_ms": [start, end],
                       "boundary_unattributed_ms": end - start - sum(
                           r["wall_ms"] for group in ("prefill", "generation") for r in groups[group]),
                       "complete_interior_steps": summary, "host_samples": len(samples),
                       "host_counters": counters})
    print(json.dumps(output, indent=2))


if __name__ == "__main__":
    main()
