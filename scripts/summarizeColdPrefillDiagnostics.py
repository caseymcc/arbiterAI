#!/usr/bin/env python3
"""Summarize returning/lone trials and sustained entry/exit from raw delivery times."""

import argparse
import bisect
import json
import math
from pathlib import Path
import statistics


def gaps(times):
    values = sorted(b - a for a, b in zip(times, times[1:]))
    if not values:
        raise ValueError("not enough deliveries")
    return [values[math.ceil(f * len(values)) - 1] for f in (0.5, 0.95, 1)]


def boundary(times, marker):
    index = bisect.bisect_left(times, marker)
    if not 0 < index < len(times):
        raise ValueError("boundary must have deliveries on both sides")
    return times[index] - marker, times[index] - times[index - 1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--reference", nargs="+", required=True, type=Path)
    parser.add_argument("--diagnostics", nargs="+", required=True, type=Path)
    parser.add_argument("--diagnostic-baselines", nargs="+", type=Path, default=[])
    args = parser.parse_args()
    reference = [json.loads(p.read_text()) for p in args.reference]
    diagnostics = [json.loads(p.read_text()) for p in args.diagnostics]
    fresh = [json.loads(p.read_text()) for p in args.diagnostic_baselines]
    comparable = (
        "model_description", "model_bytes", "llama_cpp", "cpp_assertions",
        "actual_total_context", "generator_prompt_cells", "cold_prompt_cells",
        "batch", "ubatch", "threads", "threads_batch", "kv_type_k", "kv_type_v",
        "kv_unified", "flash_attention", "gpu_layers", "checkpoint_max_per_slot",
        "checkpoint_min_step", "swa_full", "speculation", "adapters",
        "temperature", "seed", "ignore_eos", "equal_priority",
        "cache_prompt", "host_session_cache", "slots", "native_context", "per_slot_context",
    )
    for item in reference + diagnostics + fresh:
        if not item["valid"] or not item["reference_size"]:
            parser.error("invalid or reduced-dimension report")
        if any(item[k] != reference[0][k] for k in comparable):
            parser.error("configuration differs")
    if any(r.get("scenario", "sustained") != "sustained" for r in reference):
        parser.error("reference must contain sustained trials only")
    if any(r.get("scenario") != "returning-and-lone" for r in diagnostics):
        parser.error("diagnostics must contain returning/lone trials only")
    if fresh:
        paired = {}
        for r in fresh:
            if r["mode"] != "baseline" or r.get("scenario") != "sustained" or r["trial"] in paired:
                parser.error("diagnostic baselines must be unique sustained no-cold trials")
            paired[r["trial"]] = r
        print("Fresh diagnostic comparison: pair by predetermined trial number; "
              "collection order is declared with the evidence.")
        print("\n| Yield | Trial | G | Burst ms | Baseline ms | Ratio | Gap p50/p95/max ms |")
        print("|---|---|---|---|---|---|---|")
        ratios = {}
        for r in sorted(diagnostics, key=lambda r: (-r["prefill_yield"], r["trial"])):
            base = paired.get(r["trial"])
            if base is None or base["revision"] != r["revision"]:
                parser.error("missing same-revision diagnostic baseline")
            for i, stream in enumerate(r["generators"]):
                burst = stream["burst"]
                other = base["generators"][i]["burst"]
                if not burst["overlap_valid"] or burst["tokens"] != other["tokens"]:
                    parser.error("invalid diagnostic burst")
                ratio = burst["duration_ms"] / other["duration_ms"]
                ratios.setdefault(r["prefill_yield"], []).append(ratio)
                print(f'| {r["prefill_yield"]} | {r["trial"]} | {i} | '
                      f'{burst["duration_ms"]:.3f} | {other["duration_ms"]:.3f} | {ratio:.6f} | '
                      f'{burst["gap_p50_ms"]:.2f}/{burst["gap_p95_ms"]:.2f}/{burst["gap_max_ms"]:.2f} |')
        for share, values in sorted(ratios.items(), reverse=True):
            print(f"yield={share}: every generator <=2x: {all(v <= 2 for v in values)}; "
                  f"range={min(values):.6f}–{max(values):.6f}")
    baselines = {r["trial"]: r for r in reference if r["mode"] == "baseline"}
    print("Milliseconds; nearest-rank gap percentiles; every supplied trial retained.")
    print("Entry/exit next = marker to next delivery; gap straddles that marker.")
    print("Exit marker = cold completion, exit burst = 128 intervals after observation.")
    print("\n| Yield | Trial | G | Entry next/gap | Full-prefill gap p50/p95/max | "
          "Exit next/gap | Exit burst ms / paired baseline |")
    print("|---|---|---|---|---|---|---|")
    for r in sorted(reference, key=lambda r: (-r["prefill_yield"], r["trial"])):
        if r["mode"] == "baseline":
            continue
        base = baselines[r["trial"]]
        for i, stream in enumerate(r["generators"]):
            times = stream["delivery_ms"]
            entry = boundary(times, r["entry_ms"])
            exit_value = boundary(times, r["cold"]["finished_ms"])
            during = [t for t in times if r["entry_ms"] <= t < r["cold"]["delivery_ms"][0]]
            tail = gaps(during)
            burst = stream["exit_burst"]["duration_ms"]
            ratio = burst / base["generators"][i]["exit_burst"]["duration_ms"]
            print(f'| {r["prefill_yield"]} | {r["trial"]} | {i} | '
                  f'{entry[0]:.2f}/{entry[1]:.2f} | ' + "/".join(f"{t:.2f}" for t in tail)
                  + f' | {exit_value[0]:.2f}/{exit_value[1]:.2f} | {burst:.2f} / {ratio:.3f}x |')
    print("\nSeparate returning/lone diagnostic trials: generators retire after the burst.")
    print("Resident prefix reuse is enabled only for the returning turn; cold cached cells remain zero.")
    print("\n| Yield | Trial | Return TTFT / completion | Return cached / prompt | "
          "Return gap p50/p95/max | Retirement to first lone step | Lone measured cells / ms / cells/s | "
          "Cold TTFT / completion |")
    print("|---|---|---|---|---|---|---|---|")
    costs = {}
    for r in sorted(diagnostics, key=lambda r: (-r["prefill_yield"], r["trial"])):
        turn = r["returning"]
        retired = max(s["finished_ms"] for s in r["generators"])
        steps = [s for s in r["prefill_steps"] if s["generators"] == 0
                 and s["target_start_ms"] >= retired]
        if len(steps) < 2:
            parser.error("no repeated lone-prefill work")
        cells = steps[0]["remaining_cells"] - steps[-1]["remaining_cells"]
        elapsed = steps[-1]["target_start_ms"] - steps[0]["target_start_ms"]
        if cells <= 0 or elapsed <= 0:
            parser.error("no confirmed lone-prefill progress")
        values = [turn["ttft_ms"], turn["completion_ms"], 1000 * cells / elapsed,
                  r["cold"]["ttft_ms"], r["cold"]["completion_ms"],
                  r["cold"]["prefill_cells_per_second"]]
        costs.setdefault(r["prefill_yield"], []).append(values)
        print(f'| {r["prefill_yield"]} | {r["trial"]} | '
              f'{values[0]:.2f} / {values[1]:.2f} | {turn["cached_cells"]} / {turn["prompt_cells"]} | '
              + "/".join(f"{t:.2f}" for t in gaps(turn["delivery_ms"]))
              + f' | {steps[0]["target_start_ms"] - retired:.2f} | '
              f'{cells} / {elapsed:.2f} / {values[2]:.2f} | {values[3]:.2f} / {values[4]:.2f} |')
    print("\nLone windows use confirmed remaining-cell differences between target-step starts, "
          "excluding the last observed step and final <2048-cell tail.")
    print("Retirement marker = last generator finish callback; raw main-thread observation is also retained.")
    print("Diagnostic cold times include sustained, returning and lone phases; "
          "do not compare them to the sustained reference as a policy speedup.")
    print("\nArithmetic mean [min, max], all trials; no tail/transition numeric threshold.")
    names = ("return_ttft_ms", "return_completion_ms", "lone_cells_per_second",
             "diagnostic_cold_ttft_ms", "diagnostic_cold_completion_ms",
             "diagnostic_cold_wall_cells_per_second")
    for share, trials in sorted(costs.items(), reverse=True):
        for i, name in enumerate(names):
            values = [t[i] for t in trials]
            print(f"yield={share}, {name}: {statistics.mean(values):.2f} "
                  f"[{min(values):.2f}, {max(values):.2f}], n={len(values)}")


if __name__ == "__main__":
    main()
