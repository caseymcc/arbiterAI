# Measured allocation reporting evidence

The b12977 fixtures and capture provenance are in
[the fixture README](../tests/data/llamaLogs/b12977/README.md). Replay uses the
committed logs and needs no model download, credentials, or GPU.

The allocation fix changes measured reporting only. Both loaded-model endpoint
consumers still call `loadedModelToJson`; estimates and placement are unchanged.

Expected integer MiB (each original record rounded separately):

| Fixture/backend | Model | KV | RS | Compute | Total | Mapped CPU outside total |
|---|---:|---:|---:|---:|---:|---:|
| load_ok / Vulkan0 | 604 | 448 | 0 | 313 | 1365 | 0 |
| LFM3 / Vulkan0 | 1041 | 48+40=88 | 1 | 274 | 1404 | 0 |
| Qwen3.5 / Vulkan0 | 764 | 48 | 19 | 497 | 1328 | 0 |
| Split LFM3 / CPU | 0 | 48+40=88 | 1 | 0 | 89 | 569+471=1040 |
| Split LFM3 / Vulkan0 | 0 | 0 | 0 | 475 | 475 | same mapped memory |

Host-named buffers are excluded for every component. A CPU backend retains its
own name. CPU_Mapped is outside device totals. Device-specific KV records count;
the summary does not. Compute reservations replace earlier ones. Parser entry
clears device allocations, mapped memory and graph splits.

Task #1054 records test-first runtime assertion failures for all added regressions
before implementation. The final mutation audit independently breaks one behavior
at a time, builds successfully, runs the selected test alone and its owning suite,
records the assertions and other failed tests, then restores the exact source.
No compilation failure counts as a falsification.

All 15 retained new/changed tests were selected independently in 21 narrow
mutation runs; none relies on a compile failure or a non-mutable exception.
The source locations below refer to implementation commit `53e4a34`.
The same scripts and raw logs are attached to task #1054.

## kv-assignment

test: `LlamaLoadLogParsing.IswaKvBuffersAddUp`

break: `src/arbiterAI/modelRuntime.cpp:3244`

```cpp
.kvCacheBufferMb+=sizeMb;
```
to
```cpp
.kvCacheBufferMb=sizeMb;
```

command alone: `env VK_ICD_FILENAMES=/dev/null VK_DRIVER_FILES=/dev/null ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaLoadLogParsing.IswaKvBuffersAddUp`

command suite: `env VK_ICD_FILENAMES=/dev/null VK_DRIVER_FILES=/dev/null ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaLoadLogParsing.*`

failed with:
```text
/app/tests/modelRuntimeTests.cpp:2014: Failure
Expected equality of these values:
  gpu.kvCacheBufferMb
    Which is: 40
  48+40
    Which is: 88

/app/tests/modelRuntimeTests.cpp:2017: Failure
Expected equality of these values:
  gpu.totalMb
    Which is: 1356
  1041+48+40+1+274
    Which is: 1404
```

also failed: `LlamaLoadLogParsing.InterleavedCachesAddUpPerBackend`, `LlamaLoadLogParsing.SplitMappedCaptureAddsEachMappingOutsideDeviceTotals`


## model-assignment

test: `LlamaLoadLogParsing.RepeatedModelBuffersAddUpPerDevice`

break: `src/arbiterAI/modelRuntime.cpp:3233`

```cpp
.modelBufferMb+=sizeMb;
```
to
```cpp
.modelBufferMb=sizeMb;
```

command alone: `env VK_ICD_FILENAMES=/dev/null VK_DRIVER_FILES=/dev/null ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaLoadLogParsing.RepeatedModelBuffersAddUpPerDevice`

command suite: `env VK_ICD_FILENAMES=/dev/null VK_DRIVER_FILES=/dev/null ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaLoadLogParsing.*`

failed with:
```text
/app/tests/modelRuntimeTests.cpp:2106: Failure
Expected equality of these values:
  gpu.modelBufferMb
    Which is: 604
  1208

/app/tests/modelRuntimeTests.cpp:2107: Failure
Expected equality of these values:
  gpu.totalMb
    Which is: 604
  1208
```

also failed: none (measured in the suite run)


## mapped-assignment

test: `LlamaLoadLogParsing.RepeatedMappedModelBuffersStayOutsideDeviceTotals`

break: `src/arbiterAI/modelRuntime.cpp:3228`

```cpp
entry.cpuMappedBufferMb+=sizeMb;
```
to
```cpp
entry.cpuMappedBufferMb=sizeMb;
```

command alone: `env VK_ICD_FILENAMES=/dev/null VK_DRIVER_FILES=/dev/null ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaLoadLogParsing.RepeatedMappedModelBuffersStayOutsideDeviceTotals`

command suite: `env VK_ICD_FILENAMES=/dev/null VK_DRIVER_FILES=/dev/null ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaLoadLogParsing.*`

failed with:
```text
/app/tests/modelRuntimeTests.cpp:2126: Failure
Expected equality of these values:
  entry.cpuMappedBufferMb
    Which is: 158
  316
```

also failed: `LlamaLoadLogParsing.SplitMappedCaptureAddsEachMappingOutsideDeviceTotals`


## rs-disabled

test: `LlamaLoadLogParsing.RecurrentOnlyBackendIsReported`

break: `src/arbiterAI/modelRuntime.cpp:3246`

```cpp
else if(std::regex_search(line, match, rsBufRe))
```
to
```cpp
else if(false && std::regex_search(line, match, rsBufRe))
```

command alone: `env VK_ICD_FILENAMES=/dev/null VK_DRIVER_FILES=/dev/null ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaLoadLogParsing.RecurrentOnlyBackendIsReported`

command suite: `env VK_ICD_FILENAMES=/dev/null VK_DRIVER_FILES=/dev/null ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaLoadLogParsing.*`

failed with:
```text
/app/tests/modelRuntimeTests.cpp:2078: Failure
Expected equality of these values:
  entry.deviceAllocations.count("CPU")
    Which is: 0
  1u
    Which is: 1
```

also failed: `LlamaLoadLogParsing.HybridRecurrentBuffersContributeToTotal`, `LlamaLoadLogParsing.InterleavedCachesAddUpPerBackend`, `LlamaLoadLogParsing.IswaKvBuffersAddUp`, `LlamaLoadLogParsing.SplitMappedCaptureAddsEachMappingOutsideDeviceTotals`


## rs-assignment

test: `LlamaLoadLogParsing.InterleavedCachesAddUpPerBackend`

break: `src/arbiterAI/modelRuntime.cpp:3254`

```cpp
.recurrentStateBufferMb+=sizeMb;
```
to
```cpp
.recurrentStateBufferMb=sizeMb;
```

command alone: `env VK_ICD_FILENAMES=/dev/null VK_DRIVER_FILES=/dev/null ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaLoadLogParsing.InterleavedCachesAddUpPerBackend`

command suite: `env VK_ICD_FILENAMES=/dev/null VK_DRIVER_FILES=/dev/null ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaLoadLogParsing.*`

failed with:
```text
/app/tests/modelRuntimeTests.cpp:2157: Failure
Expected equality of these values:
  allocation.recurrentStateBufferMb
    Which is: 19
  20

/app/tests/modelRuntimeTests.cpp:2158: Failure
Expected equality of these values:
  allocation.totalMb
    Which is: 107
  108

/app/tests/modelRuntimeTests.cpp:2157: Failure
Expected equality of these values:
  allocation.recurrentStateBufferMb
    Which is: 1
  20

/app/tests/modelRuntimeTests.cpp:2158: Failure
Expected equality of these values:
  allocation.totalMb
    Which is: 89
  108
```

also failed: none (measured in the suite run)


## rs-total

test: `LlamaLoadLogParsing.HybridRecurrentBuffersContributeToTotal`

break: `src/arbiterAI/modelRuntime.cpp:3278`

```cpp
+alloc.recurrentStateBufferMb
```
to
```cpp

```

command alone: `env VK_ICD_FILENAMES=/dev/null VK_DRIVER_FILES=/dev/null ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaLoadLogParsing.HybridRecurrentBuffersContributeToTotal`

command suite: `env VK_ICD_FILENAMES=/dev/null VK_DRIVER_FILES=/dev/null ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaLoadLogParsing.*`

failed with:
```text
/app/tests/modelRuntimeTests.cpp:2035: Failure
Expected equality of these values:
  gpu.totalMb
    Which is: 1309
  764+48+19+497
    Which is: 1328
```

also failed: `LlamaLoadLogParsing.InterleavedCachesAddUpPerBackend`, `LlamaLoadLogParsing.IswaKvBuffersAddUp`, `LlamaLoadLogParsing.RecurrentOnlyBackendIsReported`, `LlamaLoadLogParsing.SplitMappedCaptureAddsEachMappingOutsideDeviceTotals`


## host-model

test: `LlamaLoadLogParsing.BufferSizesAndGraphSplitsAreFound`

break: `src/arbiterAI/modelRuntime.cpp:3223`

```cpp
if(device.find("Host")!=std::string::npos)
                continue;

            if(device=="CPU_Mapped")
```
to
```cpp
if(false)
                continue;

            if(device=="CPU_Mapped")
```

command alone: `env VK_ICD_FILENAMES=/dev/null VK_DRIVER_FILES=/dev/null ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaLoadLogParsing.BufferSizesAndGraphSplitsAreFound`

command suite: `env VK_ICD_FILENAMES=/dev/null VK_DRIVER_FILES=/dev/null ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaLoadLogParsing.*`

failed with:
```text
/app/tests/modelRuntimeTests.cpp:2003: Failure
Expected equality of these values:
  entry.deviceAllocations.count("Vulkan_Host")
    Which is: 1
  0u
    Which is: 0
```

also failed: `LlamaLoadLogParsing.HostNamedBuffersAreExcluded`, `LlamaLoadLogParsing.HybridRecurrentBuffersContributeToTotal`, `LlamaLoadLogParsing.IswaKvBuffersAddUp`


## host-kv

test: `LlamaLoadLogParsing.HostNamedBuffersAreExcluded`

break: `src/arbiterAI/modelRuntime.cpp:3240`

```cpp
if(device.find("Host")!=std::string::npos)
                continue;

            entry.deviceAllocations[device].deviceName=device;
            entry.deviceAllocations[device].kvCacheBufferMb+=sizeMb;
```
to
```cpp
if(false)
                continue;

            entry.deviceAllocations[device].deviceName=device;
            entry.deviceAllocations[device].kvCacheBufferMb+=sizeMb;
```

command alone: `env VK_ICD_FILENAMES=/dev/null VK_DRIVER_FILES=/dev/null ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaLoadLogParsing.HostNamedBuffersAreExcluded`

command suite: `env VK_ICD_FILENAMES=/dev/null VK_DRIVER_FILES=/dev/null ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaLoadLogParsing.*`

failed with:
```text
/app/tests/modelRuntimeTests.cpp:2175: Failure
Expected equality of these values:
  entry.deviceAllocations.count("CUDA_Host")
    Which is: 1
  0u
    Which is: 0
```

also failed: none (measured in the suite run)


## host-rs

test: `LlamaLoadLogParsing.HostNamedBuffersAreExcluded`

break: `src/arbiterAI/modelRuntime.cpp:3250`

```cpp
if(device.find("Host")!=std::string::npos)
                continue;

            entry.deviceAllocations[device].deviceName=device;
            entry.deviceAllocations[device].recurrentStateBufferMb+=sizeMb;
```
to
```cpp
if(false)
                continue;

            entry.deviceAllocations[device].deviceName=device;
            entry.deviceAllocations[device].recurrentStateBufferMb+=sizeMb;
```

command alone: `env VK_ICD_FILENAMES=/dev/null VK_DRIVER_FILES=/dev/null ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaLoadLogParsing.HostNamedBuffersAreExcluded`

command suite: `env VK_ICD_FILENAMES=/dev/null VK_DRIVER_FILES=/dev/null ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaLoadLogParsing.*`

failed with:
```text
/app/tests/modelRuntimeTests.cpp:2176: Failure
Expected equality of these values:
  entry.deviceAllocations.count("Vulkan_Host_RS")
    Which is: 1
  0u
    Which is: 0
```

also failed: none (measured in the suite run)


## host-compute

test: `LlamaLoadLogParsing.HostNamedBuffersAreExcluded`

break: `src/arbiterAI/modelRuntime.cpp:3262`

```cpp
if(device.find("Host")!=std::string::npos)
                continue;

            entry.deviceAllocations[device].deviceName=device;
            entry.deviceAllocations[device].computeBufferMb=sizeMb;
```
to
```cpp
if(false)
                continue;

            entry.deviceAllocations[device].deviceName=device;
            entry.deviceAllocations[device].computeBufferMb=sizeMb;
```

command alone: `env VK_ICD_FILENAMES=/dev/null VK_DRIVER_FILES=/dev/null ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaLoadLogParsing.HostNamedBuffersAreExcluded`

command suite: `env VK_ICD_FILENAMES=/dev/null VK_DRIVER_FILES=/dev/null ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaLoadLogParsing.*`

failed with:
```text
/app/tests/modelRuntimeTests.cpp:2177: Failure
Expected equality of these values:
  entry.deviceAllocations.count("CUDA_Host_Compute")
    Which is: 1
  0u
    Which is: 0
```

also failed: `LlamaLoadLogParsing.BufferSizesAndGraphSplitsAreFound`, `LlamaLoadLogParsing.HybridRecurrentBuffersContributeToTotal`, `LlamaLoadLogParsing.IswaKvBuffersAddUp`, `LlamaLoadLogParsing.SplitMappedCaptureAddsEachMappingOutsideDeviceTotals`


## compute-addition

test: `LlamaLoadLogParsing.ComputeReservationsReplacePriorBuffers`

break: `src/arbiterAI/modelRuntime.cpp:3266`

```cpp
.computeBufferMb=sizeMb;
```
to
```cpp
.computeBufferMb+=sizeMb;
```

command alone: `env VK_ICD_FILENAMES=/dev/null VK_DRIVER_FILES=/dev/null ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaLoadLogParsing.ComputeReservationsReplacePriorBuffers`

command suite: `env VK_ICD_FILENAMES=/dev/null VK_DRIVER_FILES=/dev/null ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaLoadLogParsing.*`

failed with:
```text
/app/tests/modelRuntimeTests.cpp:2192: Failure
Expected equality of these values:
  entry.deviceAllocations.at("Vulkan0").computeBufferMb
    Which is: 587
  313

/app/tests/modelRuntimeTests.cpp:2193: Failure
Expected equality of these values:
  entry.deviceAllocations.at("Vulkan0").totalMb
    Which is: 587
  313
```

also failed: none (measured in the suite run)


## reset-devices

test: `LlamaLoadLogParsing.ReparseClearsAllocationsMappedMemoryAndGraphSplits`

break: `src/arbiterAI/modelRuntime.cpp:3194`

```cpp
entry.deviceAllocations.clear();
```
to
```cpp
// mutation: entry.deviceAllocations.clear();
```

command alone: `env VK_ICD_FILENAMES=/dev/null VK_DRIVER_FILES=/dev/null ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaLoadLogParsing.ReparseClearsAllocationsMappedMemoryAndGraphSplits`

command suite: `env VK_ICD_FILENAMES=/dev/null VK_DRIVER_FILES=/dev/null ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaLoadLogParsing.*`

failed with:
```text
/app/tests/modelRuntimeTests.cpp:2231: Failure
Expected equality of these values:
  entry.deviceAllocations.count("CPU")
    Which is: 1
  0u
    Which is: 0

/app/tests/modelRuntimeTests.cpp:2233: Failure
Expected equality of these values:
  entry.deviceAllocations.size()
    Which is: 2
  1u
    Which is: 1
```

also failed: none (measured in the suite run)


## reset-mapped

test: `LlamaLoadLogParsing.ReparseClearsAllocationsMappedMemoryAndGraphSplits`

break: `src/arbiterAI/modelRuntime.cpp:3196`

```cpp
entry.cpuMappedBufferMb=0;
```
to
```cpp
// mutation: entry.cpuMappedBufferMb=0;
```

command alone: `env VK_ICD_FILENAMES=/dev/null VK_DRIVER_FILES=/dev/null ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaLoadLogParsing.ReparseClearsAllocationsMappedMemoryAndGraphSplits`

command suite: `env VK_ICD_FILENAMES=/dev/null VK_DRIVER_FILES=/dev/null ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaLoadLogParsing.*`

failed with:
```text
/app/tests/modelRuntimeTests.cpp:2229: Failure
Expected equality of these values:
  entry.cpuMappedBufferMb
    Which is: 158
  0
```

also failed: none (measured in the suite run)


## reset-graph

test: `LlamaLoadLogParsing.ReparseClearsAllocationsMappedMemoryAndGraphSplits`

break: `src/arbiterAI/modelRuntime.cpp:3195`

```cpp
entry.graphSplits=0;
```
to
```cpp
// mutation: entry.graphSplits=0;
```

command alone: `env VK_ICD_FILENAMES=/dev/null VK_DRIVER_FILES=/dev/null ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaLoadLogParsing.ReparseClearsAllocationsMappedMemoryAndGraphSplits`

command suite: `env VK_ICD_FILENAMES=/dev/null VK_DRIVER_FILES=/dev/null ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaLoadLogParsing.*`

failed with:
```text
/app/tests/modelRuntimeTests.cpp:2230: Failure
Expected equality of these values:
  entry.graphSplits
    Which is: 2
  0
```

also failed: none (measured in the suite run)


## summary-accepted

test: `LlamaLoadLogParsing.KvSummaryIsExcluded`

break: `src/arbiterAI/modelRuntime.cpp:3268`

```cpp
else if(std::regex_search(line, match, graphSplitsRe))
```
to
```cpp
else if(line.find("llama_kv_cache: size =")!=std::string::npos)
        {
            std::smatch summary;
            if(std::regex_search(line, summary, std::regex(R"(size = ([\d.]+) MiB)")))
                entry.deviceAllocations["Vulkan0"].kvCacheBufferMb+=static_cast<int>(std::round(std::stod(summary[1].str())));
        }
        else if(std::regex_search(line, match, graphSplitsRe))
```

command alone: `env VK_ICD_FILENAMES=/dev/null VK_DRIVER_FILES=/dev/null ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaLoadLogParsing.KvSummaryIsExcluded`

command suite: `env VK_ICD_FILENAMES=/dev/null VK_DRIVER_FILES=/dev/null ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaLoadLogParsing.*`

failed with:
```text
/app/tests/modelRuntimeTests.cpp:2209: Failure
Expected equality of these values:
  entry.deviceAllocations.at("Vulkan0").kvCacheBufferMb
    Which is: 136
  48

/app/tests/modelRuntimeTests.cpp:2210: Failure
Expected equality of these values:
  entry.deviceAllocations.at("Vulkan0").totalMb
    Which is: 136
  48
```

also failed: none (measured in the suite run)


## json-rs

test: `LlamaLoadLogSerialization.MeasuredFieldsIncludeDistinctRecurrentState`

break: `src/server/routes.cpp:902`

```cpp
                {"rs_buffer_mb", pair.second.recurrentStateBufferMb},

```
to
```cpp

```

command alone: `env VK_ICD_FILENAMES=/dev/null VK_DRIVER_FILES=/dev/null ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaLoadLogSerialization.MeasuredFieldsIncludeDistinctRecurrentState`

command suite: `env VK_ICD_FILENAMES=/dev/null VK_DRIVER_FILES=/dev/null ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaLoadLogSerialization.*`

failed with:
```text
/app/tests/modelRuntimeTests.cpp:2247: Failure
Value of: gpu.contains("rs_buffer_mb")
  Actual: false
Expected: true
```

also failed: none (measured in the suite run)


## mapped-capture-assignment

test: `LlamaLoadLogParsing.SplitMappedCaptureAddsEachMappingOutsideDeviceTotals`

break: `src/arbiterAI/modelRuntime.cpp:3228`

```cpp
entry.cpuMappedBufferMb+=sizeMb;
```
to
```cpp
entry.cpuMappedBufferMb=sizeMb;
```

command alone: `env VK_ICD_FILENAMES=/dev/null VK_DRIVER_FILES=/dev/null ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaLoadLogParsing.SplitMappedCaptureAddsEachMappingOutsideDeviceTotals`

command suite: `env VK_ICD_FILENAMES=/dev/null VK_DRIVER_FILES=/dev/null ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaLoadLogParsing.*`

failed with:
```text
/app/tests/modelRuntimeTests.cpp:2047: Failure
Expected equality of these values:
  entry.cpuMappedBufferMb
    Which is: 471
  569+471
    Which is: 1040
```

also failed: `LlamaLoadLogParsing.RepeatedMappedModelBuffersStayOutsideDeviceTotals`


## tooltip-rs-omitted

test: `OverviewTest.RecurrentAllocationAppearsOnlyWhenPositive`

break: `src/dashboard/panels/overviewPanel.cpp:61`

```cpp
if(number(allocation, "rs_buffer_mb")>0)
```
to
```cpp
if(false)
```

command alone: `mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=OverviewTest.RecurrentAllocationAppearsOnlyWhenPositive --shots /mm/task/step3/mutation-shots`

command suite: `mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=OverviewTest.* --shots /mm/task/step3/mutation-shots`

failed with:
```text
/app/src/dashboard/tests/overviewTests.cpp:235: Failure
Expected equality of these values:
  cell->getToolTipText()
    Which is: "Vulkan0: Model 1041 MB | KV 88 MB | Compute 274 MB | 1404 MB total\nCPU: 512 MB mapped\nGraph splits: 2"
  "Vulkan0: Model 1041 MB | KV 88 MB | Recurrent state 1 MB | Compute 274 MB | 1404 MB total" "\nCPU: 512 MB mapped\nGraph splits: 2"
    Which is: "Vulkan0: Model 1041 MB | KV 88 MB | Recurrent state 1 MB | Compute 274 MB | 1404 MB total\nCPU: 512 MB mapped\nGraph splits: 2"
With diff:
@@ -1,3 +1,3 @@
-Vulkan0: Model 1041 MB | KV 88 MB | Compute 274 MB | 1404 MB total
+Vulkan0: Model 1041 MB | KV 88 MB | Recurrent state 1 MB | Compute 274 MB | 1404 MB total
 CPU: 512 MB mapped
 Graph splits: 2
```

also failed: none (measured in the suite run)


## tooltip-rs-unconditional

test: `OverviewTest.RecurrentAllocationAppearsOnlyWhenPositive`

break: `src/dashboard/panels/overviewPanel.cpp:61`

```cpp
if(number(allocation, "rs_buffer_mb")>0)
```
to
```cpp
if(true)
```

command alone: `mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=OverviewTest.RecurrentAllocationAppearsOnlyWhenPositive --shots /mm/task/step3/mutation-shots`

command suite: `mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=OverviewTest.* --shots /mm/task/step3/mutation-shots`

failed with:
```text
/app/src/dashboard/tests/overviewTests.cpp:249: Failure
Expected equality of these values:
  overview().modelsTable()->getRow(0)->getCell(6)->getToolTipText()
    Which is: "Vulkan0: Model 1041 MB | KV 88 MB | Recurrent state 0 MB | Compute 274 MB | 1403 MB total\nCPU: 512 MB mapped\nGraph splits: 2"
  "Vulkan0: Model 1041 MB | KV 88 MB | Compute 274 MB | 1403 MB total" "\nCPU: 512 MB mapped\nGraph splits: 2"
    Which is: "Vulkan0: Model 1041 MB | KV 88 MB | Compute 274 MB | 1403 MB total\nCPU: 512 MB mapped\nGraph splits: 2"
With diff:
@@ -1,3 +1,3 @@
-Vulkan0: Model 1041 MB | KV 88 MB | Recurrent state 0 MB | Compute 274 MB | 1403 MB total
+Vulkan0: Model 1041 MB | KV 88 MB | Compute 274 MB | 1403 MB total
 CPU: 512 MB mapped
 Graph splits: 2

zero RS

/app/src/dashboard/tests/overviewTests.cpp:249: Failure
Expected equality of these values:
  overview().modelsTable()->getRow(0)->getCell(6)->getToolTipText()
    Which is: "Vulkan0: Model 1041 MB | KV 88 MB | Recurrent state 0 MB | Compute 274 MB | 1403 MB total\nCPU: 512 MB mapped\nGraph splits: 2"
  "Vulkan0: Model 1041 MB | KV 88 MB | Compute 274 MB | 1403 MB total" "\nCPU: 512 MB mapped\nGraph splits: 2"
    Which is: "Vulkan0: Model 1041 MB | KV 88 MB | Compute 274 MB | 1403 MB total\nCPU: 512 MB mapped\nGraph splits: 2"
With diff:
@@ -1,3 +1,3 @@
-Vulkan0: Model 1041 MB | KV 88 MB | Recurrent state 0 MB | Compute 274 MB | 1403 MB total
+Vulkan0: Model 1041 MB | KV 88 MB | Compute 274 MB | 1403 MB total
 CPU: 512 MB mapped
 Graph splits: 2

missing RS
```

also failed: `OverviewTest.ModelsTableRowsAndTheirActions`


## tooltip-mapped-hidden

test: `OverviewTest.ModelsTableRowsAndTheirActions`

break: `src/dashboard/panels/overviewPanel.cpp:67`

```cpp
if(number(model, "cpu_mapped_buffer_mb")>0)
```
to
```cpp
if(false)
```

command alone: `mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=OverviewTest.ModelsTableRowsAndTheirActions --shots /mm/task/step3/mutation-shots`

command suite: `mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=OverviewTest.* --shots /mm/task/step3/mutation-shots`

failed with:
```text
/app/src/dashboard/tests/overviewTests.cpp:198: Failure
Expected equality of these values:
  models->getRow(0)->getCell(6)->getToolTipText()
    Which is: "AMD Radeon Graphics: Model 60000 MB | KV 4096 MB | Compute 1440 MB | 65536 MB total\nGraph splits: 2"
  "AMD Radeon Graphics: Model 60000 MB | KV 4096 MB | Compute 1440 MB | 65536 MB total" "\nCPU: 512 MB mapped\nGraph splits: 2"
    Which is: "AMD Radeon Graphics: Model 60000 MB | KV 4096 MB | Compute 1440 MB | 65536 MB total\nCPU: 512 MB mapped\nGraph splits: 2"
With diff:
@@ +1,3 @@
 AMD Radeon Graphics: Model 60000 MB | KV 4096 MB | Compute 1440 MB | 65536 MB total
+CPU: 512 MB mapped
 Graph splits: 2
```

also failed: `OverviewTest.RecurrentAllocationAppearsOnlyWhenPositive`


## tooltip-graph-hidden

test: `OverviewTest.ModelsTableRowsAndTheirActions`

break: `src/dashboard/panels/overviewPanel.cpp:69`

```cpp
if(number(model, "graph_splits")>1)
```
to
```cpp
if(false)
```

command alone: `mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=OverviewTest.ModelsTableRowsAndTheirActions --shots /mm/task/step3/mutation-shots`

command suite: `mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=OverviewTest.* --shots /mm/task/step3/mutation-shots`

failed with:
```text
/app/src/dashboard/tests/overviewTests.cpp:198: Failure
Expected equality of these values:
  models->getRow(0)->getCell(6)->getToolTipText()
    Which is: "AMD Radeon Graphics: Model 60000 MB | KV 4096 MB | Compute 1440 MB | 65536 MB total\nCPU: 512 MB mapped"
  "AMD Radeon Graphics: Model 60000 MB | KV 4096 MB | Compute 1440 MB | 65536 MB total" "\nCPU: 512 MB mapped\nGraph splits: 2"
    Which is: "AMD Radeon Graphics: Model 60000 MB | KV 4096 MB | Compute 1440 MB | 65536 MB total\nCPU: 512 MB mapped\nGraph splits: 2"
With diff:
@@ +1,3 @@
 AMD Radeon Graphics: Model 60000 MB | KV 4096 MB | Compute 1440 MB | 65536 MB total
 CPU: 512 MB mapped
+Graph splits: 2
```

also failed: `OverviewTest.RecurrentAllocationAppearsOnlyWhenPositive`

## Matching tooltip images

Task #1054 attaches the reviewed before/after PNG pair and the complete reproduction
harness. Both renders use the same `lfm3_iswa.log` through the production parser
and shared serializer. The baseline restores the reporting functions from
`595eaaf`; the fixed view uses `53e4a34`. The zero-default RS declaration exists
in both. No model is loaded to replay these images.

The harness injects measured allocation, CPU-mapped and graph-split JSON into the
existing dashboard stats fixture and labels the row `LFM3-1.7B-Q4_K_M`. Other
fixture presentation fields, including the main 65536 estimate, stay unchanged.
Those fixture labels are not a live capture of the model's context or the app
version; allocation provenance is the b12977, n_ctx4096 callback log in the fixture
README. Both captures use the 1280x800 headless canvas, fixed fixture clock,
first-row VRAM cell centre (752,581), and 45 hover frames. The report crops both
images identically to (640,545)-(1235,660); full frames are also archived.

An existing input issue was found and filed as **#1089**: DataTable cell Labels
have mouse input disabled, so ordinary hover does not reach their tooltip. The
initial evidence driver failed `Canvas::toolTipShown()` after 45 frames. Enabling
mouse input on that cell made the identical hover pass and confirmed the tooltip
owner. The screenshot driver applies that same setting to **both** images. This
is an explicit evidence setup, not a retained product fix or a claim that
unmodified ordinary hover works. No input-routing code changed in this task.

Visual expectations:

- Before: Vulkan0 model1041, KV40, compute274, total1355; separate Host205 row.
- After: Vulkan0 model1041, KV88, RS1, compute274, total1404; no Host row.
- Main estimate65536, graph-split detail, scene and hover target are unchanged.

The image-review second opinion returned **PASS**: all requested changes are
visible, tooltip text is fully visible, and scene, hover placement and crop are
consistent. The answer and evidence scripts are attached to task #1054. Temporary
export/render tests are evidence drivers only; they were removed and the exact
original source restored before final build and suite validation.

## Final restored validation (2026-12-19)

All temporary mutations and evidence-only test code were restored before these
commands. Only this evidence document remained untracked. Commands run directly
in the project container:

```sh
mm run --lock gpu -- ./build.sh
env VK_ICD_FILENAMES=/dev/null VK_DRIVER_FILES=/dev/null \
  ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='LlamaLoadLogParsing.*:LlamaLoadLogSerialization.*'
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests
mm run --lock gpu -- \
  ./build/linux_x64_debug/dashboard/native/dashboard_tests \
  --shots /mm/task/step3/final-suite-shots
```

Results:

- Build: exit0, including native and web dashboard targets.
- Offline parsing/shared serialization: **13/13 passed**; no model, GPU or
  credentials required.
- Full core: **921 tests**, **787 passed**, **134 skipped**, **0 failed**.
  Skips are the suite's optional/environment-dependent prerequisites; the raw
  log records every reason. The allocation regressions did not skip.
- Full dashboard: **131/131 passed**, including **19/19 OverviewTest** cases.
- `git diff --check` and the staged diff whitespace check passed.

Each mutation built with one of these commands before its alone/suite runs:

```sh
mm run --lock gpu -- cmake --build build/linux_x64_debug \
  --target arbiterai_tests -j 4
mm run --lock gpu -- cmake --build build/linux_x64_debug/dashboard/native \
  --target dashboard_tests -j 4
```

Task #1054's attached evidence archive contains all 21 alone/suite/build logs,
mutation metadata and scripts, final validation logs, original full-frame and
cropped before/after images, parsed JSON and image-review verdict. Every retained
new/changed test has a runtime falsification record above; no test needs an
exception. The ordinary repeated-model-buffer capture limitation remains the
explicitly documented constructed case in the fixture README, alongside the real
split CPU-mapped capture. No estimates, placement, load policy or input routing
changed in this task.

## Merge-conflict resolution validation (2026-12-19)

Rebased the four reviewed commits onto `origin/main` at `359d839` after the
merge worker returned a conflict in `src/dashboard/tests/overviewTests.cpp`.
The conflict was two adjacent test insertions. Retained upstream
`OverviewTest.MissingAndEmptyVariantsShowADash` and this task's
`OverviewTest.RecurrentAllocationAppearsOnlyWhenPositive`, with both bodies and
assertions unchanged. `git range-diff` confirms that only the insertion context
of the implementation commit changed; all other task patches are identical.
The existing mutation recipes and reviewed image pair remain applicable.

Repeated the final validation commands above on the rebased tree, using
`/mm/task/rebase33434/shots` for dashboard screenshots:

- `./build.sh` under `mm run --lock gpu`: exit 0.
- Offline allocation parsing/shared serialization: **13/13 passed**.
- Full core under `mm run --lock gpu`: **962 tests**, **820 passed**,
  **142 skipped**, **0 failed**.
- Full dashboard under `mm run --lock gpu`: **162/162 passed**, including
  **20/20 OverviewTest** cases and both tests involved in the conflict.
- `git diff --check`: passed; the tree was clean before this evidence update.

No new tests or behavior changes were introduced during conflict resolution.
The increased suite counts come from the updated main branch. Raw build,
allocation, core and dashboard stdout/stderr logs are attached to task #1054.
