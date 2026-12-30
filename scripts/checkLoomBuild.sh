#!/bin/bash
# Run inside the project container. Native setup is separate and never fetches weights.
set -euo pipefail
mode=${1:?Usage: checkLoomBuild.sh disabled|enabled|no-server|no-llama [native-prefix]}
case "$mode" in
    disabled) loom=OFF; llama=ON; server=ON ;;
    enabled) loom=ON; llama=ON; server=ON ;;
    no-server) loom=OFF; llama=ON; server=OFF ;;
    no-llama) loom=ON; llama=OFF; server=OFF ;;
    *) echo "Unknown mode: $mode" >&2; exit 2 ;;
esac
args=(-DARBITERAI_ENABLE_LOOM="$loom" -DARBITERAI_ENABLE_LLAMA="$llama"
      -DARBITERAI_BUILD_SERVER="$server" -DBUILD_TESTING=ON)
if [[ "$loom" == ON ]]; then
    prefix=${2:?Provide the separately prepared pinned native-prefix}
    args+=(-UCMAKE_DISABLE_FIND_PACKAGE_ArbiterLoomNative
           "-DArbiterLoomNative_DIR=$prefix/lib/cmake/ArbiterLoomNative")
else
    # Disabled builds must not search for, load or link the adapter.
    args+=(-DCMAKE_DISABLE_FIND_PACKAGE_ArbiterLoomNative=TRUE)
fi
if [[ ! -f build/linux_x64_debug/CMakeCache.txt ]]; then
    ./build.sh
fi
cmake -S . -B build/linux_x64_debug "${args[@]}"
./build.sh
filter='Loom*:AllServices/LoomCrossModalityTests.*:ModelManager*:ArbiterAI*:ChatClient*:ClientInstance*:Provider*:MockProvider*:RequestLimits*:Completion*:ComputeGate*:TelemetryCollector*:ModelRuntimeTest.*:CacheLookupApiTest.*:ImagePartsTest.*:LocalImage*:SherpaOnnxProviderTest.*'
filter+=':*ProviderTest.TextMethodsNotImplemented:*ProviderTest.MissingModelPathReported'
filter+=':ModelConfig*:RuntimeOptions*:RequestScheduling*'
if [[ "$llama" == ON ]]; then
    filter+=':LocalChatCompletionUsageTest.*:LlamaCheckpointMetadataTest.*'
    filter+=':LlamaOutputLimitHttpTest.*:LlamaThinkingControlHttpTest.*:ModelScheduling*'
    filter+=':ResponseModes/LiveInferenceProgressTest.*:ResponseModes/JobsProgressHttpTest.*'
    filter+=':ServerSessionCacheTest.*:ServerSlotTelemetryTest.*'
fi
listed=$(./build/linux_x64_debug/arbiterai_tests --gtest_list_tests --gtest_filter="$filter")
for suite in 'LoomConfigTest.' 'ArbiterAITest.' 'ProviderTest.' \
    'RuntimeOptionsRegistryTest.' 'RequestSchedulingTest.' 'TelemetryCollectorTest.'; do
    if ! rg -Fx "$suite" <<< "$listed"; then
        echo "Required deterministic suite missing: $suite" >&2
        exit 1
    fi
done
if [[ "$llama" == ON ]]; then
    for suite in 'LocalImageEntryTest.' 'LocalChatCompletionUsageTest.' \
        'LlamaOutputLimitHttpTest.' 'ModelSchedulingTest.' \
        'ServerSessionCacheTest.' 'ServerSlotTelemetryTest.' \
        'ResponseModes/LiveInferenceProgressTest.' 'ResponseModes/JobsProgressHttpTest.'; do
        if ! rg -Fx "$suite" <<< "$listed"; then
            echo "Required llama/route regression suite missing: $suite" >&2
            exit 1
        fi
    done
fi
if [[ "$loom" == ON ]]; then
    for suite in 'LoomNativePackagingTests.' 'LoomOwnerTests.' 'AllServices/LoomCrossModalityTests.'; do
        if ! rg -Fx "$suite" <<< "$listed"; then
            echo "Required enabled Loom suite missing: $suite" >&2
            exit 1
        fi
    done
fi
./build/linux_x64_debug/arbiterai_tests --gtest_filter="$filter"
if [[ "$loom" == OFF ]]; then
    symbols=$(nm -u build/linux_x64_debug/libarbiterai.a)
    if rg 'arbiter_loom_' <<< "$symbols"; then
        echo "Disabled library contains native Loom references" >&2
        exit 1
    fi
    libraries=$(ldd build/linux_x64_debug/arbiterai_tests)
    if rg 'libarbiter_loom' <<< "$libraries"; then
        echo "Disabled test binary depends on native Loom" >&2
        exit 1
    fi
fi
