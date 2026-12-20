#!/usr/bin/env python3
"""Summarize retained SlotEngine cold-prefill measurements; no timing gate in CI."""

import argparse
import json
from pathlib import Path
import statistics


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reports", nargs="+", type=Path)
    args = parser.parse_args()
    reports = [json.loads(path.read_text()) for path in args.reports]
    baselines = {}
    cold = []
    comparable = (
        "model_description", "model_bytes", "llama_cpp", "revision", "cpp_assertions",
        "actual_total_context", "generator_prompt_cells", "cold_prompt_cells",
        "batch", "ubatch", "threads", "threads_batch", "kv_type_k", "kv_type_v",
        "kv_unified", "flash_attention", "gpu_layers", "checkpoint_max_per_slot",
        "checkpoint_min_step", "swa_full", "speculation", "adapters",
        "temperature", "seed", "ignore_eos", "cache_prompt", "host_session_cache",
        "equal_priority",
    )
    for report in reports:
        if report.get("scenario", "sustained") != "sustained":
            parser.error("returning/lone diagnostics are not sustained reference evidence")
        if not report["valid"]:
            parser.error("invalid report; reject and rerun: " + str(report.get("trial")))
        if not report["reference_size"]:
            parser.error("smoke dimensions are not reference evidence")
        if any(report[key] != reports[0][key] for key in comparable):
            parser.error("configuration differs; summarize comparable reports separately")
        if report["mode"] == "baseline":
            if report["trial"] in baselines:
                parser.error("duplicate baseline trial")
            baselines[report["trial"]] = report
        else:
            cold.append(report)
    if not cold:
        parser.error("no cold measurements")
    cold.sort(key=lambda report: (-report["prefill_yield"], report["trial"]))
    seen = set()
    rows = []
    print("| Yield | Trial | Generator | Burst ms | Baseline ms | Ratio | Gap p50/p95/max ms |")
    print("|---|---|---|---|---|---|---|")
    for report in cold:
        key = report["prefill_yield"], report["trial"]
        if key in seen:
            parser.error("duplicate cold trial")
        seen.add(key)
        baseline = baselines.get(report["trial"])
        if baseline is None:
            parser.error("missing paired baseline trial " + str(report["trial"]))
        for i, stream in enumerate(report["generators"]):
            burst = stream["burst"]
            base = baseline["generators"][i]["burst"]
            if burst["tokens"] != base["tokens"] or not burst["overlap_valid"]:
                parser.error("invalid burst")
            ratio = burst["duration_ms"] / base["duration_ms"]
            rows.append((report["prefill_yield"], i, ratio))
            print(f'| {report["prefill_yield"]} | {report["trial"]} | {i} | '
                  f'{burst["duration_ms"]:.2f} | {base["duration_ms"]:.2f} | {ratio:.3f} | '
                  f'{burst["gap_p50_ms"]:.2f}/{burst["gap_p95_ms"]:.2f}/{burst["gap_max_ms"]:.2f} |')
    print("\nPer-generator ratios: arithmetic mean [min, max]; every trial retained.")
    for share in sorted({row[0] for row in rows}, reverse=True):
        for i in range(3):
            values = [row[2] for row in rows if row[:2] == (share, i)]
            print(f"yield={share}, generator={i}: {statistics.mean(values):.3f} "
                  f"[{min(values):.3f}, {max(values):.3f}], n={len(values)}")
        passed = all(row[2] <= 2 for row in rows if row[0] == share)
        print(f"yield={share}: every generator in every retained trial <=2x: {passed}")
    print("\n| Yield | Trial | Cold TTFT ms | Completion ms | Prefill cells/s |")
    print("|---|---|---|---|---|")
    for report in cold:
        item = report["cold"]
        print(f'| {report["prefill_yield"]} | {report["trial"]} | {item["ttft_ms"]:.2f} | '
              f'{item["completion_ms"]:.2f} | {item["prefill_cells_per_second"]:.2f} |')
    print("\nCold cost: arithmetic mean across all retained trials.")
    means = {}
    for share in sorted({row[0] for row in rows}, reverse=True):
        items = [report["cold"] for report in cold if report["prefill_yield"] == share]
        means[share] = {
            key: statistics.mean(item[key] for item in items)
            for key in ("ttft_ms", "completion_ms", "prefill_cells_per_second")
        }
        print(f"yield={share}: {json.dumps(means[share], sort_keys=True)}")
    if 25 in means and 50 in means:
        print("fixed 50 / fixed 25: " + json.dumps({
            key: means[50][key] / means[25][key] for key in means[50]
        }, sort_keys=True))


if __name__ == "__main__":
    main()
