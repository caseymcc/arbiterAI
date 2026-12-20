#!/bin/bash
set -euo pipefail

if [ "$#" -ne 3 ]; then
    echo "usage: $0 baseline|50|25 TRIAL OUTPUT_DIRECTORY" >&2
    exit 2
fi
: "${COLD_PREFILL_MODEL_PATH:?set COLD_PREFILL_MODEL_PATH to a native long-context GGUF}"
case "$1" in
    baseline) export COLD_PREFILL_MODE=baseline COLD_PREFILL_YIELD=50 ;;
    50|25) export COLD_PREFILL_MODE=cold COLD_PREFILL_YIELD="$1" ;;
    *) echo "unsupported mode: $1" >&2; exit 2 ;;
esac
mkdir -p "$3"
export COLD_PREFILL_BENCHMARK=1
export COLD_PREFILL_TRIAL="$2"
export COLD_PREFILL_REVISION="${COLD_PREFILL_REVISION:-$(git rev-parse HEAD)}"
export COLD_PREFILL_OUTPUT="$3/$1-$2.json"
monitor=()
if [ "${COLD_PREFILL_TRACE_TIMING:-0}" = 1 ]; then
    monitor=(python3 scripts/monitorColdPrefill.py --output "$3/$1-$2.host.json" --)
fi
mm run --lock quiet --lock gpu -- \
    "${monitor[@]}" \
    "${COLD_PREFILL_BINARY:-./build/linux_x64_debug/arbiterai_tests}" \
    --gtest_filter="${COLD_PREFILL_FILTER:-ColdPrefillBenchmarkTest.ThreeGeneratorsAndOneColdTextPrefill}" \
    > "$3/$1-$2.log" 2> "$3/$1-$2.backend.log"
