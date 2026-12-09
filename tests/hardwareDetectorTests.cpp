#include "arbiterAI/hardwareDetector.h"
#include "arbiterAI/modelFitCalculator.h"
#include "arbiterAI/modelManager.h"
#include "arbiterAI/runtimeOptions.h"
#include <gtest/gtest.h>
#include <fstream>

namespace arbiterAI
{

// --- HardwareDetector tests ---

class HardwareDetectorTest : public ::testing::Test
{
};

TEST_F(HardwareDetectorTest, SystemRamDetected)
{
    HardwareDetector &hw=HardwareDetector::instance();
    SystemInfo info=hw.getSystemInfo();

    // On any Linux system, we should detect positive RAM
    EXPECT_GT(info.totalRamMb, 0);
    EXPECT_GT(info.freeRamMb, 0);
    EXPECT_LE(info.freeRamMb, info.totalRamMb);
}

TEST_F(HardwareDetectorTest, CpuCoresDetected)
{
    HardwareDetector &hw=HardwareDetector::instance();
    SystemInfo info=hw.getSystemInfo();

    EXPECT_GT(info.cpuCores, 0);
}

TEST_F(HardwareDetectorTest, CpuUtilizationInRange)
{
    HardwareDetector &hw=HardwareDetector::instance();

    // First refresh sets the baseline, second calculates delta
    hw.refresh();
    SystemInfo info=hw.getSystemInfo();

    EXPECT_GE(info.cpuUtilizationPercent, 0.0f);
    EXPECT_LE(info.cpuUtilizationPercent, 100.0f);
}

TEST_F(HardwareDetectorTest, RefreshUpdatesInfo)
{
    HardwareDetector &hw=HardwareDetector::instance();

    SystemInfo before=hw.getSystemInfo();
    hw.refresh();
    SystemInfo after=hw.getSystemInfo();

    // RAM values should still be valid after refresh
    EXPECT_GT(after.totalRamMb, 0);
    EXPECT_GT(after.freeRamMb, 0);
    // Total RAM shouldn't change between refreshes
    EXPECT_EQ(before.totalRamMb, after.totalRamMb);
}

TEST_F(HardwareDetectorTest, TotalFreeVramMatchesGpus)
{
    HardwareDetector &hw=HardwareDetector::instance();
    SystemInfo info=hw.getSystemInfo();

    int expectedFreeVram=0;
    for(const GpuInfo &gpu:info.gpus)
    {
        expectedFreeVram+=gpu.vramFreeMb;
    }

    EXPECT_EQ(hw.getTotalFreeVramMb(), expectedFreeVram);
}

TEST_F(HardwareDetectorTest, TotalFreeRamMatchesSystemInfo)
{
    HardwareDetector &hw=HardwareDetector::instance();
    SystemInfo info=hw.getSystemInfo();

    EXPECT_EQ(hw.getTotalFreeRamMb(), info.freeRamMb);
}

TEST_F(HardwareDetectorTest, GpuInfoFieldsValid)
{
    HardwareDetector &hw=HardwareDetector::instance();
    std::vector<GpuInfo> gpus=hw.getGpus();

    for(const GpuInfo &gpu:gpus)
    {
        EXPECT_GE(gpu.index, 0);
        EXPECT_FALSE(gpu.name.empty());
        EXPECT_NE(gpu.backend, GpuBackend::None);
        EXPECT_GT(gpu.vramTotalMb, 0);
        EXPECT_GE(gpu.vramFreeMb, 0);
        EXPECT_LE(gpu.vramFreeMb, gpu.vramTotalMb);
        EXPECT_GE(gpu.utilizationPercent, 0.0f);
        EXPECT_LE(gpu.utilizationPercent, 100.0f);

        if(gpu.unifiedMemory&&gpu.gpuAccessibleRamMb>0)
        {
            // Accessible RAM should be larger than VRAM alone on APUs
            EXPECT_GE(gpu.gpuAccessibleRamMb, gpu.vramTotalMb);
            EXPECT_GE(gpu.gpuAccessibleRamFreeMb, 0);
            EXPECT_LE(gpu.gpuAccessibleRamFreeMb, gpu.gpuAccessibleRamMb);
        }
    }
}

// --- ModelFitCalculator tests ---

class ModelFitCalculatorTest : public ::testing::Test
{
protected:
    SystemInfo makeSystemInfo(int totalRamMb, int freeRamMb, std::vector<GpuInfo> gpus={})
    {
        SystemInfo info;
        info.totalRamMb=totalRamMb;
        info.freeRamMb=freeRamMb;
        info.cpuCores=8;
        info.cpuUtilizationPercent=10.0f;
        info.gpus=gpus;
        return info;
    }

    GpuInfo makeGpu(int index, int totalMb, int freeMb)
    {
        GpuInfo gpu;
        gpu.index=index;
        gpu.name="Test GPU "+std::to_string(index);
        gpu.backend=GpuBackend::CUDA;
        gpu.vramTotalMb=totalMb;
        gpu.vramFreeMb=freeMb;
        gpu.computeCapability=8.6f;
        return gpu;
    }

    GpuInfo makeUnifiedGpu(int index, int vramMb, int vramFreeMb,
        int accessibleMb, int accessibleFreeMb)
    {
        GpuInfo gpu;
        gpu.index=index;
        gpu.name="APU GPU "+std::to_string(index);
        gpu.backend=GpuBackend::Vulkan;
        gpu.vramTotalMb=vramMb;
        gpu.vramFreeMb=vramFreeMb;
        gpu.unifiedMemory=true;
        gpu.gpuAccessibleRamMb=accessibleMb;
        gpu.gpuAccessibleRamFreeMb=accessibleFreeMb;
        return gpu;
    }

    ModelInfo makeLocalModel(
        const std::string &name,
        int minRamMb,
        const std::string &paramCount,
        int baseCtx, int maxCtx, int vramPer1k)
    {
        ModelInfo model;
        model.model=name;
        model.provider="llama";

        HardwareRequirements hwReqs;
        hwReqs.minSystemRamMb=minRamMb;
        hwReqs.parameterCount=paramCount;
        model.hardwareRequirements=hwReqs;

        ContextScaling scaling;
        scaling.baseContext=baseCtx;
        scaling.maxContext=maxCtx;
        scaling.vramPer1kContextMb=vramPer1k;
        model.contextScaling=scaling;

        return model;
    }

    ModelVariant makeVariant(const std::string &quant, int fileSizeMb, int minVramMb, int recVramMb)
    {
        ModelVariant v;
        v.quantization=quant;
        v.fileSizeMb=fileSizeMb;
        v.minVramMb=minVramMb;
        v.recommendedVramMb=recVramMb;
        return v;
    }
};

TEST_F(ModelFitCalculatorTest, VariantFitsWithSufficientVram)
{
    GpuInfo gpu=makeGpu(0, 12000, 10000);
    SystemInfo hw=makeSystemInfo(32000, 24000, {gpu});

    ModelInfo model=makeLocalModel("llama-7b", 8192, "7B", 4096, 131072, 64);
    ModelVariant variant=makeVariant("Q4_K_M", 4370, 4096, 8192);

    ModelFit fit=ModelFitCalculator::calculateModelFit(model, variant, hw);

    EXPECT_TRUE(fit.canRun);
    EXPECT_EQ(fit.model, "llama-7b");
    EXPECT_EQ(fit.variant, "Q4_K_M");
    EXPECT_GT(fit.maxContextSize, 4096);
    EXPECT_LE(fit.maxContextSize, 131072);
    EXPECT_FALSE(fit.gpuIndices.empty());
}

TEST_F(ModelFitCalculatorTest, VariantFailsInsufficientVram)
{
    GpuInfo gpu=makeGpu(0, 4000, 2000);
    SystemInfo hw=makeSystemInfo(64000, 32000, {gpu});

    ModelInfo model=makeLocalModel("llama-70b", 32768, "70B", 4096, 131072, 256);
    ModelVariant variant=makeVariant("Q4_K_M", 40000, 40000, 48000);

    ModelFit fit=ModelFitCalculator::calculateModelFit(model, variant, hw);

    EXPECT_FALSE(fit.canRun);
    EXPECT_EQ(fit.limitingFactor, "vram");
}

TEST_F(ModelFitCalculatorTest, ProjectorOnTheGpuCountsInItsVram)
{
    GpuInfo gpu=makeGpu(0, 12000, 10000);
    SystemInfo hw=makeSystemInfo(32000, 24000, {gpu});

    ModelInfo model=makeLocalModel("vl-8b", 0, "8B", 4096, 32768, 64);
    ModelVariant variant=makeVariant("Q4_K_M", 9000, 9500, 10000);
    variant.mmproj=VariantDownload{"https://example.com/mmproj.gguf", "", "mmproj.gguf"};
    variant.mmprojFileSizeMb=1000;

    ModelFit onGpu=ModelFitCalculator::calculateModelFit(model, variant, hw);
    EXPECT_EQ(onGpu.minVramMb, 10500);
    EXPECT_FALSE(onGpu.canRun);
    EXPECT_EQ(onGpu.limitingFactor, "vram");

    RuntimeOptions onCpu;
    onCpu.mmprojUseGpu=false;
    ModelFit offGpu=ModelFitCalculator::calculateModelFit(model, variant, hw, onCpu);
    EXPECT_EQ(offGpu.minVramMb, 9500);
    EXPECT_TRUE(offGpu.canRun);
}

TEST_F(ModelFitCalculatorTest, VariantFailsInsufficientRam)
{
    GpuInfo gpu=makeGpu(0, 12000, 10000);
    SystemInfo hw=makeSystemInfo(4096, 2048, {gpu});

    ModelInfo model=makeLocalModel("llama-7b", 8192, "7B", 4096, 131072, 64);
    ModelVariant variant=makeVariant("Q4_K_M", 4370, 4096, 8192);

    ModelFit fit=ModelFitCalculator::calculateModelFit(model, variant, hw);

    EXPECT_FALSE(fit.canRun);
    EXPECT_EQ(fit.limitingFactor, "ram");
}

TEST_F(ModelFitCalculatorTest, MultiGpuTensorSplitting)
{
    GpuInfo gpu0=makeGpu(0, 8000, 6000);
    GpuInfo gpu1=makeGpu(1, 8000, 6000);
    SystemInfo hw=makeSystemInfo(32000, 24000, {gpu0, gpu1});

    ModelInfo model=makeLocalModel("llama-13b", 16384, "13B", 4096, 32768, 128);
    ModelVariant variant=makeVariant("Q4_K_M", 8000, 8000, 12000);

    ModelFit fit=ModelFitCalculator::calculateModelFit(model, variant, hw);

    EXPECT_TRUE(fit.canRun);
    // Should use both GPUs since no single GPU has 8000MB free
    EXPECT_GE(static_cast<int>(fit.gpuIndices.size()), 1);
}

TEST_F(ModelFitCalculatorTest, ContextScalingCalculation)
{
    GpuInfo gpu=makeGpu(0, 24000, 20000);
    SystemInfo hw=makeSystemInfo(64000, 48000, {gpu});

    ModelInfo model=makeLocalModel("llama-7b", 8192, "7B", 4096, 131072, 64);
    ModelVariant variant=makeVariant("Q4_K_M", 4370, 4096, 8192);

    ModelFit fit=ModelFitCalculator::calculateModelFit(model, variant, hw);

    EXPECT_TRUE(fit.canRun);
    // With 20000MB free and 4096MB for model, ~15904MB extra
    // 15904/64 = 248 extra 1K blocks = 248*1024 = 254976 extra tokens
    // 4096 + 254976 > 131072, so should be clamped to 131072
    EXPECT_EQ(fit.maxContextSize, 131072);
}

// n_parallel: min_vram_mb holds one request's KV at the base context, and
// each slot holds the whole context of a request
TEST_F(ModelFitCalculatorTest, EachParallelSlotHoldsTheContextOfARequest)
{
    GpuInfo gpu=makeGpu(0, 12000, 10000);
    SystemInfo hw=makeSystemInfo(32000, 24000, {gpu});
    ModelInfo model=makeLocalModel("llama-7b", 8192, "7B", 4096, 131072, 64);
    ModelVariant variant=makeVariant("Q4_K_M", 4370, 4096, 8192);

    ModelFit one=ModelFitCalculator::calculateModelFit(model, variant, hw);
    // (10000-4096)/64 = 92 extra 1K blocks
    EXPECT_EQ(one.maxContextSize, 4096+92*1024);
    EXPECT_EQ(one.minVramMb, 4096);

    RuntimeOptions options;
    options.nParallel=4;
    ModelFit four=ModelFitCalculator::calculateModelFit(model, variant, hw, options);
    EXPECT_TRUE(four.canRun);
    // three more slots at the base context: 3*4*64 MB
    EXPECT_EQ(four.minVramMb, 4096+3*4*64);
    // (10000-4864)/(64*4) = 20 extra 1K blocks per request
    EXPECT_EQ(four.maxContextSize, 4096+20*1024);
    EXPECT_EQ(four.estimatedVramUsageMb, 4864+20*64*4);
}

// vram_per_1k_context_mb is an f16 figure: a quantized KV cache takes its KV
// part (the GGUF's attn_k/attn_v widths) at the cache's types
TEST_F(ModelFitCalculatorTest, AQuantizedKvCacheFitsMoreContext)
{
    GpuInfo gpu=makeGpu(0, 12000, 10000);
    SystemInfo hw=makeSystemInfo(32000, 24000, {gpu});
    ModelInfo model=makeLocalModel("llama-7b", 8192, "7B", 4096, 1048576, 64);
    ModelVariant variant=makeVariant("Q4_K_M", 4370, 4096, 8192);

    // 48 MiB per 1K tokens of KV at f16; q8_0 takes 34 bytes per 32 elements
    WeightPlacement q8;
    q8.kvBytesPerTokenF16=48.0*1024.0;
    q8.kvBytesPerToken=q8.kvBytesPerTokenF16*34.0/64.0;
    EXPECT_EQ(ModelFitCalculator::contextVramPer1k(64, std::nullopt), 64);
    // 64-48+25.5, rounded up
    EXPECT_EQ(ModelFitCalculator::contextVramPer1k(64, q8), 42);

    ModelFit f16=ModelFitCalculator::calculateModelFit(model, variant, hw);
    ModelFit quantized=ModelFitCalculator::calculateModelFit(model, variant, hw, RuntimeOptions(), q8);
    EXPECT_EQ(f16.maxContextSize, 4096+92*1024);
    EXPECT_EQ(quantized.vramPer1kContextMb, 42);
    // (10000-4096)/42 = 140 extra 1K blocks
    EXPECT_EQ(quantized.maxContextSize, 4096+140*1024);
    EXPECT_EQ(quantized.estimatedVramUsageMb, 4096+140*42);
}

// a figure below the KV part at f16 was measured at the configured types: it stays
TEST_F(ModelFitCalculatorTest, AContextCostBelowItsF16KvIsUsedAsItIs)
{
    WeightPlacement q8;
    q8.kvBytesPerTokenF16=80.0*1024.0;
    q8.kvBytesPerToken=q8.kvBytesPerTokenF16*34.0/64.0;
    EXPECT_EQ(ModelFitCalculator::contextVramPer1k(64, q8), 64);
    EXPECT_EQ(ModelFitCalculator::contextVramPer1k(0, q8), 0);
}

TEST_F(ModelFitCalculatorTest, ParallelSlotsNeedTheirBaseKvToFit)
{
    GpuInfo gpu=makeGpu(0, 6000, 4500);
    SystemInfo hw=makeSystemInfo(32000, 2000, {gpu});
    ModelInfo model=makeLocalModel("llama-7b", 8192, "7B", 4096, 131072, 64);
    ModelVariant variant=makeVariant("Q4_K_M", 4370, 4096, 8192);

    EXPECT_TRUE(ModelFitCalculator::calculateModelFit(model, variant, hw).canRun);

    RuntimeOptions options;
    options.nParallel=4;
    ModelFit four=ModelFitCalculator::calculateModelFit(model, variant, hw, options);
    EXPECT_FALSE(four.canRun);
    EXPECT_EQ(four.limitingFactor, "vram");
}

// speculative decoding's draft model loads beside the model: its VRAM adds
// to the model's, and leaves less for the context
TEST_F(ModelFitCalculatorTest, ADraftModelsVramCountsWithTheModels)
{
    GpuInfo gpu=makeGpu(0, 12000, 10000);
    SystemInfo hw=makeSystemInfo(32000, 2000, {gpu});
    ModelInfo model=makeLocalModel("llama-7b", 8192, "7B", 4096, 131072, 64);
    ModelVariant variant=makeVariant("Q4_K_M", 4370, 4096, 8192);

    ModelFit withDraft=ModelFitCalculator::calculateModelFit(model, variant, hw, RuntimeOptions(), std::nullopt, 1000);
    EXPECT_TRUE(withDraft.canRun);
    EXPECT_EQ(withDraft.minVramMb, 4096+1000);
    // (10000-5096)/64 = 76 extra 1K blocks
    EXPECT_EQ(withDraft.maxContextSize, 4096+76*1024);

    ModelFit withDraftKv=ModelFitCalculator::calculateModelFit(model, variant, hw,
        RuntimeOptions(), std::nullopt, 1000, 112);
    EXPECT_TRUE(withDraftKv.canRun);
    EXPECT_EQ(withDraftKv.minVramMb, 5096);
    // Both KV caches grow: (10000-5096)/(64+112) = 27 extra 1K blocks.
    EXPECT_EQ(withDraftKv.maxContextSize, 4096+27*1024);
    EXPECT_EQ(withDraftKv.estimatedVramUsageMb, 5096+27*(64+112));
    EXPECT_LT(withDraftKv.maxContextSize, withDraft.maxContextSize);

    RuntimeOptions parallel;
    parallel.nParallel=4;
    const int draftBaseVram=1000+3*4*112;
    ModelFit four=ModelFitCalculator::calculateModelFit(model, variant, hw,
        parallel, std::nullopt, draftBaseVram, 112);
    EXPECT_TRUE(four.canRun);
    EXPECT_EQ(four.minVramMb, 4096+3*4*64+draftBaseVram);
    EXPECT_EQ(four.maxContextSize, 4096+3*1024);
    EXPECT_EQ(four.estimatedVramUsageMb, four.minVramMb+3*(64+112)*4);

    // draft_n_gpu_layers=0 supplies neither weights nor KV to the VRAM fit.
    ModelFit cpuDraft=ModelFitCalculator::calculateModelFit(model, variant, hw,
        RuntimeOptions(), std::nullopt, 0, 0);
    EXPECT_TRUE(cpuDraft.canRun);
    EXPECT_EQ(cpuDraft.minVramMb, 4096);
    EXPECT_EQ(cpuDraft.maxContextSize, 4096+92*1024);
    EXPECT_EQ(cpuDraft.estimatedVramUsageMb, 4096+92*64);

    ModelFit tooBig=ModelFitCalculator::calculateModelFit(model, variant, hw, RuntimeOptions(), std::nullopt, 6000);
    EXPECT_FALSE(tooBig.canRun);
    EXPECT_EQ(tooBig.limitingFactor, "vram");
}

TEST_F(ModelFitCalculatorTest, NoGpusCpuFallback)
{
    // No GPUs available, but enough system RAM for CPU fallback
    SystemInfo hw=makeSystemInfo(32000, 24000, {});

    ModelInfo model=makeLocalModel("llama-7b", 8192, "7B", 4096, 131072, 64);
    ModelVariant variant=makeVariant("Q4_K_M", 4370, 4096, 8192);

    ModelFit fit=ModelFitCalculator::calculateModelFit(model, variant, hw);

    // VRAM requirement not met, but RAM fallback should work
    EXPECT_TRUE(fit.canRun);
    EXPECT_EQ(fit.limitingFactor, "vram");
    EXPECT_EQ(fit.maxContextSize, 4096); // base context only
    EXPECT_EQ(fit.estimatedVramUsageMb, 0);
}

TEST_F(ModelFitCalculatorTest, FittableModelsFiltersCloudModels)
{
    GpuInfo gpu=makeGpu(0, 12000, 10000);
    SystemInfo hw=makeSystemInfo(32000, 24000, {gpu});

    // One local model with variants
    ModelInfo localModel=makeLocalModel("llama-7b", 8192, "7B", 4096, 131072, 64);
    localModel.variants.push_back(makeVariant("Q4_K_M", 4370, 4096, 8192));
    localModel.variants.push_back(makeVariant("Q8_0", 8100, 8192, 12288));

    // One cloud model without variants
    ModelInfo cloudModel;
    cloudModel.model="gpt-4";
    cloudModel.provider="openai";

    std::vector<ModelInfo> models={localModel, cloudModel};

    std::vector<ModelFit> results=ModelFitCalculator::calculateFittableModels(models, hw);

    // Should only evaluate local model variants, not cloud models
    EXPECT_EQ(results.size(), 2u);
    for(const ModelFit &fit:results)
    {
        EXPECT_EQ(fit.model, "llama-7b");
    }
}

TEST_F(ModelFitCalculatorTest, NoContextScalingUsesContextWindow)
{
    GpuInfo gpu=makeGpu(0, 12000, 10000);
    SystemInfo hw=makeSystemInfo(32000, 24000, {gpu});

    // Model without context_scaling
    ModelInfo model;
    model.model="simple-model";
    model.provider="llama";
    model.contextWindow=8192;

    ModelVariant variant=makeVariant("Q4_K_M", 4000, 4000, 8000);

    ModelFit fit=ModelFitCalculator::calculateModelFit(model, variant, hw);

    EXPECT_TRUE(fit.canRun);
    EXPECT_EQ(fit.maxContextSize, 8192);
}

TEST_F(ModelFitCalculatorTest, PreferFewerGpus)
{
    // Two GPUs, but the first one alone has enough VRAM
    GpuInfo gpu0=makeGpu(0, 24000, 20000);
    GpuInfo gpu1=makeGpu(1, 8000, 6000);
    SystemInfo hw=makeSystemInfo(64000, 48000, {gpu0, gpu1});

    ModelInfo model=makeLocalModel("llama-7b", 8192, "7B", 4096, 131072, 64);
    ModelVariant variant=makeVariant("Q4_K_M", 4370, 4096, 8192);

    ModelFit fit=ModelFitCalculator::calculateModelFit(model, variant, hw);

    EXPECT_TRUE(fit.canRun);
    // Should only use one GPU since the first has 20000MB free
    EXPECT_EQ(static_cast<int>(fit.gpuIndices.size()), 1);
    EXPECT_EQ(fit.gpuIndices[0], 0);
}

// --- Unified memory (APU) tests ---

TEST_F(ModelFitCalculatorTest, UnifiedMemoryUsesAccessibleRam)
{
    // Simulate a Ryzen AI Max+ 395: 42GB VRAM (device-local), but ~120GB accessible
    GpuInfo gpu=makeUnifiedGpu(0, 42739, 40000, 122880, 110000);
    SystemInfo hw=makeSystemInfo(131072, 115000, {gpu});

    ModelInfo model=makeLocalModel("llama-70b", 32768, "70B", 4096, 131072, 256);
    ModelVariant variant=makeVariant("Q4_K_M", 40000, 40000, 48000);

    ModelFit fit=ModelFitCalculator::calculateModelFit(model, variant, hw);

    // Without unified memory awareness, 40000MB free VRAM barely fits the model
    // With unified memory, 110000MB free accessible RAM easily fits + allows more context
    EXPECT_TRUE(fit.canRun);
    EXPECT_GT(fit.maxContextSize, 4096);
}

// gpt-oss-20b-like: 11000 MiB of weights, 12000 MiB at base context; with
// every expert on the CPU 1000 MiB of weights stay on the GPU.
namespace
{
constexpr int64_t MiB=1024*1024;
const WeightPlacement ExpertsOnCpu{1000*MiB, 10000*MiB};
RuntimeOptions cpuMoe()
{
    RuntimeOptions options;
    options.cpuMoe=true;
    return options;
}
}

TEST_F(ModelFitCalculatorTest, MovedWeightsLetAModelFitASmallGpu)
{
    SystemInfo hw=makeSystemInfo(64000, 60000, {makeGpu(0, 8192, 8000)});
    ModelInfo model=makeLocalModel("moe", 0, "20B", 4096, 131072, 64);
    ModelVariant variant=makeVariant("Q4_K_M", 11000, 12000, 14000);

    EXPECT_FALSE(ModelFitCalculator::calculateModelFit(model, variant, hw).canRun);

    ModelFit fit=ModelFitCalculator::calculateModelFit(model, variant, hw, cpuMoe(), ExpertsOnCpu);
    EXPECT_TRUE(fit.canRun)<<fit.limitingFactor;
    // the GPU's weights plus today's overhead (min_vram_mb less the weights)
    EXPECT_EQ(fit.minVramMb, 1000+(12000-11000));
    EXPECT_EQ(fit.cpuWeightsMb, 10000);
    EXPECT_EQ(fit.gpuIndices, std::vector<int>({0}));
    EXPECT_LE(fit.estimatedVramUsageMb, 8000);
    EXPECT_GT(fit.maxContextSize, 4096);
}

TEST_F(ModelFitCalculatorTest, MovedWeightsMustFitInRam)
{
    SystemInfo hw=makeSystemInfo(16000, 4000, {makeGpu(0, 8192, 8000)});
    ModelInfo model=makeLocalModel("moe", 0, "20B", 4096, 131072, 64);
    ModelVariant variant=makeVariant("Q4_K_M", 11000, 12000, 14000);

    ModelFit fit=ModelFitCalculator::calculateModelFit(model, variant, hw, cpuMoe(), ExpertsOnCpu);
    EXPECT_FALSE(fit.canRun);
    EXPECT_EQ(fit.limitingFactor, "ram");
}

TEST_F(ModelFitCalculatorTest, BeforeTheDownloadVramAndRamTogetherAreCompared)
{
    ModelInfo model=makeLocalModel("moe", 0, "20B", 4096, 131072, 64);
    ModelVariant variant=makeVariant("Q4_K_M", 11000, 12000, 14000);

    SystemInfo enough=makeSystemInfo(64000, 60000, {makeGpu(0, 8192, 8000)});
    ModelFit fit=ModelFitCalculator::calculateModelFit(model, variant, enough, cpuMoe());
    EXPECT_TRUE(fit.canRun)<<fit.limitingFactor;
    EXPECT_EQ(fit.gpuIndices, std::vector<int>({0}));

    // 8000 + 2000 < 12000
    SystemInfo short_=makeSystemInfo(16000, 2000, {makeGpu(0, 8192, 8000)});
    fit=ModelFitCalculator::calculateModelFit(model, variant, short_, cpuMoe());
    EXPECT_FALSE(fit.canRun);
    EXPECT_EQ(fit.limitingFactor, "vram");
}

TEST_F(ModelFitCalculatorTest, WithoutOptionsThatMoveWeightsTheEstimateIsUnchanged)
{
    SystemInfo hw=makeSystemInfo(64000, 60000, {makeGpu(0, 24576, 24000)});
    ModelInfo model=makeLocalModel("moe", 0, "20B", 4096, 131072, 64);
    ModelVariant variant=makeVariant("Q4_K_M", 11000, 12000, 14000);

    ModelFit plain=ModelFitCalculator::calculateModelFit(model, variant, hw);
    RuntimeOptions flash;
    flash.flashAttn=true;
    ModelFit withPlacement=ModelFitCalculator::calculateModelFit(model, variant, hw, flash, ExpertsOnCpu);
    EXPECT_EQ(withPlacement.minVramMb, 12000);
    EXPECT_EQ(withPlacement.cpuWeightsMb, 0);
    EXPECT_EQ(withPlacement.maxContextSize, plain.maxContextSize);
    EXPECT_EQ(withPlacement.estimatedVramUsageMb, plain.estimatedVramUsageMb);

    SystemInfo small=makeSystemInfo(64000, 60000, {makeGpu(0, 8192, 8000)});
    EXPECT_FALSE(ModelFitCalculator::calculateModelFit(model, variant, small, flash, ExpertsOnCpu).canRun);
}

TEST_F(ModelFitCalculatorTest, OnUnifiedMemoryMovedWeightsStillTakeTheSharedMemory)
{
    // the GPU reaches 8000 MiB of the same RAM the moved weights would go to
    SystemInfo hw=makeSystemInfo(16000, 8000, {makeUnifiedGpu(0, 512, 500, 8000, 8000)});
    ModelInfo model=makeLocalModel("moe", 0, "20B", 4096, 131072, 64);
    ModelVariant variant=makeVariant("Q4_K_M", 11000, 12000, 14000);

    EXPECT_FALSE(ModelFitCalculator::calculateModelFit(model, variant, hw, cpuMoe(), ExpertsOnCpu).canRun);
    EXPECT_FALSE(ModelFitCalculator::calculateModelFit(model, variant, hw, cpuMoe()).canRun);
}

TEST(RuntimeOptionsTest, WhichOptionsMoveWeightsOffTheGpu)
{
    RuntimeOptions options;
    EXPECT_FALSE(options.movesWeightsOffGpu());
    options.nCpuMoe=0;
    EXPECT_FALSE(options.movesWeightsOffGpu());
    options.overrideTensor="blk\\.0\\..*=Vulkan0";
    EXPECT_FALSE(options.movesWeightsOffGpu());

    options.overrideTensor="blk\\.0\\..*=Vulkan0,ffn_.*_exps=CPU";
    EXPECT_TRUE(options.movesWeightsOffGpu());
    options.overrideTensor.reset();
    options.nCpuMoe=4;
    EXPECT_TRUE(options.movesWeightsOffGpu());
    options.nCpuMoe.reset();
    options.cpuMoe=true;
    EXPECT_TRUE(options.movesWeightsOffGpu());
    options.cpuMoe=false;
    EXPECT_FALSE(options.movesWeightsOffGpu());
    // whether n_gpu_layers leaves layers off the GPU takes the file's layer
    // count: the placement read from it says (WeightPlacement::layersOffGpu)
    options.nGpuLayers=10;
    EXPECT_FALSE(options.movesWeightsOffGpu());
}

// The default config's gpt-oss-20b (runtime_options flash_attn, n_gpu_layers 99)
// on an 8 GB GPU: every layer is on the GPU, so it does not fit, before the
// download or after it.
TEST_F(ModelFitCalculatorTest, AllLayersOnTheGpuLeaveTheEstimateUnchanged)
{
    std::ifstream file(std::string(ARBITERAI_SOURCE_DIR)+"/arbiterAI_config/configs/defaults/models/llama.json");
    ASSERT_TRUE(file.is_open());
    const nlohmann::json configs=nlohmann::json::parse(file);
    nlohmann::json gptOss;
    for(const nlohmann::json &entry:configs.at("models"))
    {
        if(entry.at("model")=="gpt-oss-20b")
            gptOss=entry;
    }
    ASSERT_TRUE(gptOss.contains("runtime_options"));
    RuntimeOptions options;
    std::vector<std::string> errors;
    ASSERT_TRUE(parseRuntimeOptions(gptOss.at("runtime_options"), options, errors));
    ASSERT_EQ(options.nGpuLayers, 99);

    SystemInfo hw=makeSystemInfo(64000, 60000, {makeGpu(0, 8192, 8000)});
    ModelInfo model=makeLocalModel("gpt-oss-20b", 0, "20B", 4096, 131072, 64);
    ModelVariant variant=makeVariant("Q3_K_M", 11776, 12288, 16384);
    const ModelFit plain=ModelFitCalculator::calculateModelFit(model, variant, hw);

    const ModelFit before=ModelFitCalculator::calculateModelFit(model, variant, hw, options);
    EXPECT_FALSE(before.canRun);
    EXPECT_EQ(before.minVramMb, plain.minVramMb);
    EXPECT_EQ(before.limitingFactor, plain.limitingFactor);

    const WeightPlacement allOnGpu{11500*MiB, 276*MiB, false};
    const ModelFit after=ModelFitCalculator::calculateModelFit(model, variant, hw, options, allOnGpu);
    EXPECT_FALSE(after.canRun);
    EXPECT_EQ(after.minVramMb, plain.minVramMb);
    EXPECT_EQ(after.cpuWeightsMb, 0);
}

TEST_F(ModelFitCalculatorTest, LayersLeftOffTheGpuCountOnceTheFileIsRead)
{
    SystemInfo hw=makeSystemInfo(64000, 60000, {makeGpu(0, 8192, 8000)});
    ModelInfo model=makeLocalModel("dense", 0, "20B", 4096, 131072, 64);
    ModelVariant variant=makeVariant("Q4_K_M", 11000, 12000, 14000);
    RuntimeOptions options;
    options.nGpuLayers=10;

    const WeightPlacement tenLayers{5000*MiB, 6000*MiB, true};
    const ModelFit fit=ModelFitCalculator::calculateModelFit(model, variant, hw, options, tenLayers);
    EXPECT_TRUE(fit.canRun)<<fit.limitingFactor;
    EXPECT_EQ(fit.minVramMb, 5000+(12000-11000));
    EXPECT_EQ(fit.cpuWeightsMb, 6000);
}

TEST_F(ModelFitCalculatorTest, UnifiedMemoryLargerContextThanVramAlone)
{
    // APU with 42GB VRAM but 120GB accessible
    GpuInfo gpu=makeUnifiedGpu(0, 42739, 40000, 122880, 110000);
    SystemInfo hw=makeSystemInfo(131072, 115000, {gpu});

    ModelInfo model=makeLocalModel("llama-7b", 8192, "7B", 4096, 131072, 64);
    ModelVariant variant=makeVariant("Q4_K_M", 4370, 4096, 8192);

    ModelFit fit=ModelFitCalculator::calculateModelFit(model, variant, hw);

    EXPECT_TRUE(fit.canRun);
    // With 110000MB accessible, context should scale to max
    EXPECT_EQ(fit.maxContextSize, 131072);
}

TEST_F(ModelFitCalculatorTest, UnifiedMemoryFallbackToVramWhenNoAccessibleInfo)
{
    // Unified flag set but no accessible RAM info (sysfs unavailable)
    GpuInfo gpu;
    gpu.index=0;
    gpu.name="Unknown APU";
    gpu.backend=GpuBackend::Vulkan;
    gpu.vramTotalMb=42739;
    gpu.vramFreeMb=40000;
    gpu.unifiedMemory=true;
    gpu.gpuAccessibleRamMb=0;
    gpu.gpuAccessibleRamFreeMb=0;

    SystemInfo hw=makeSystemInfo(131072, 115000, {gpu});

    ModelInfo model=makeLocalModel("llama-7b", 8192, "7B", 4096, 131072, 64);
    ModelVariant variant=makeVariant("Q4_K_M", 4370, 4096, 8192);

    ModelFit fit=ModelFitCalculator::calculateModelFit(model, variant, hw);

    EXPECT_TRUE(fit.canRun);
    // Should fall back to vramFreeMb (40000) since gpuAccessibleRamFreeMb is 0
    EXPECT_GT(fit.maxContextSize, 4096);
}

// --- VRAM Override tests ---

class VramOverrideTest : public ::testing::Test
{
protected:
    void TearDown() override
    {
        HardwareDetector::instance().clearAllVramOverrides();
    }
};

TEST_F(VramOverrideTest, SetAndQueryOverride)
{
    HardwareDetector &hw=HardwareDetector::instance();

    EXPECT_FALSE(hw.hasVramOverride(0));
    EXPECT_EQ(hw.getVramOverride(0), 0);

    hw.setVramOverride(0, 32000);

    EXPECT_TRUE(hw.hasVramOverride(0));
    EXPECT_EQ(hw.getVramOverride(0), 32000);
}

TEST_F(VramOverrideTest, ClearOverride)
{
    HardwareDetector &hw=HardwareDetector::instance();

    hw.setVramOverride(0, 32000);
    EXPECT_TRUE(hw.hasVramOverride(0));

    hw.clearVramOverride(0);
    EXPECT_FALSE(hw.hasVramOverride(0));
    EXPECT_EQ(hw.getVramOverride(0), 0);
}

TEST_F(VramOverrideTest, ClearAllOverrides)
{
    HardwareDetector &hw=HardwareDetector::instance();

    hw.setVramOverride(0, 32000);
    hw.setVramOverride(1, 16000);
    EXPECT_TRUE(hw.hasVramOverride(0));
    EXPECT_TRUE(hw.hasVramOverride(1));

    hw.clearAllVramOverrides();
    EXPECT_FALSE(hw.hasVramOverride(0));
    EXPECT_FALSE(hw.hasVramOverride(1));
}

TEST_F(VramOverrideTest, OverridePersistsAcrossRefresh)
{
    HardwareDetector &hw=HardwareDetector::instance();
    std::vector<GpuInfo> gpus=hw.getGpus();

    if(gpus.empty())
    {
        GTEST_SKIP()<<"No GPUs detected, cannot test override persistence";
    }

    int gpuIdx=gpus[0].index;
    int overrideValue=12345;

    hw.setVramOverride(gpuIdx, overrideValue);
    hw.refresh();

    SystemInfo info=hw.getSystemInfo();
    ASSERT_FALSE(info.gpus.empty());

    bool found=false;
    for(const GpuInfo &gpu:info.gpus)
    {
        if(gpu.index==gpuIdx)
        {
            EXPECT_EQ(gpu.vramTotalMb, overrideValue);
            EXPECT_LE(gpu.vramFreeMb, overrideValue);
            EXPECT_TRUE(gpu.vramOverridden);
            found=true;
            break;
        }
    }
    EXPECT_TRUE(found);
}

TEST_F(VramOverrideTest, OverrideAppliedToGpuInfo)
{
    HardwareDetector &hw=HardwareDetector::instance();
    std::vector<GpuInfo> gpus=hw.getGpus();

    if(gpus.empty())
    {
        GTEST_SKIP()<<"No GPUs detected, cannot test override application";
    }

    int gpuIdx=gpus[0].index;
    int originalTotal=gpus[0].vramTotalMb;
    int overrideValue=originalTotal/2;

    if(overrideValue<=0) overrideValue=1024;

    hw.setVramOverride(gpuIdx, overrideValue);

    SystemInfo info=hw.getSystemInfo();

    for(const GpuInfo &gpu:info.gpus)
    {
        if(gpu.index==gpuIdx)
        {
            EXPECT_EQ(gpu.vramTotalMb, overrideValue);
            EXPECT_TRUE(gpu.vramOverridden);
            break;
        }
    }
}

TEST_F(VramOverrideTest, NonOverriddenGpuUnaffected)
{
    HardwareDetector &hw=HardwareDetector::instance();
    std::vector<GpuInfo> gpus=hw.getGpus();

    if(gpus.empty())
    {
        GTEST_SKIP()<<"No GPUs detected";
    }

    int gpuIdx=gpus[0].index;
    int originalTotal=gpus[0].vramTotalMb;

    // Override a non-existent GPU index
    hw.setVramOverride(999, 99999);
    hw.refresh();

    SystemInfo info=hw.getSystemInfo();
    for(const GpuInfo &gpu:info.gpus)
    {
        if(gpu.index==gpuIdx)
        {
            // Original GPU should be unaffected
            EXPECT_FALSE(gpu.vramOverridden);
            break;
        }
    }
}

TEST_F(VramOverrideTest, OverrideAffectsModelFitCalculation)
{
    GpuInfo gpu;
    gpu.index=0;
    gpu.name="Test GPU";
    gpu.backend=GpuBackend::CUDA;
    gpu.vramTotalMb=2000;
    gpu.vramFreeMb=2000;

    SystemInfo hw;
    hw.totalRamMb=32000;
    hw.freeRamMb=24000;
    hw.cpuCores=8;
    hw.gpus={gpu};

    ModelInfo model;
    model.model="test-model";
    model.provider="llama";

    HardwareRequirements hwReqs;
    hwReqs.minSystemRamMb=8192;
    hwReqs.parameterCount="7B";
    model.hardwareRequirements=hwReqs;

    ContextScaling scaling;
    scaling.baseContext=4096;
    scaling.maxContext=131072;
    scaling.vramPer1kContextMb=64;
    model.contextScaling=scaling;

    ModelVariant variant;
    variant.quantization="Q4_K_M";
    variant.fileSizeMb=4370;
    variant.minVramMb=4096;
    variant.recommendedVramMb=8192;

    // Without override: 2000 MB VRAM cannot fit 4096 minVram, CPU fallback gives base context
    ModelFit fitBefore=ModelFitCalculator::calculateModelFit(model, variant, hw);
    EXPECT_EQ(fitBefore.maxContextSize, 4096);

    // Apply override: 16000 MB VRAM now fits model + allows extra context
    hw.gpus[0].vramTotalMb=16000;
    hw.gpus[0].vramFreeMb=16000;
    hw.gpus[0].vramOverridden=true;

    ModelFit fitAfter=ModelFitCalculator::calculateModelFit(model, variant, hw);

    EXPECT_TRUE(fitAfter.canRun);
    EXPECT_GT(fitAfter.maxContextSize, fitBefore.maxContextSize);
}

TEST(HardwareDetectorSettleTest, ReturnsWithinTimeout)
{
    HardwareDetector &detector=HardwareDetector::instance();

    std::map<int, int> unreachable;
    for(const GpuInfo &gpu:detector.getGpus())
        unreachable[gpu.index]=gpu.vramTotalMb+1000000;

    auto start=std::chrono::steady_clock::now();
    detector.refreshUntilVramSettles(std::chrono::milliseconds(1500), unreachable);
    auto elapsed=std::chrono::steady_clock::now()-start;

    EXPECT_LT(elapsed, std::chrono::milliseconds(4000));
}

} // namespace arbiterAI
