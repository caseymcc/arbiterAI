#include "arbiterAI/modelFitCalculator.h"

#include <algorithm>
#include <cmath>
#include <spdlog/spdlog.h>

namespace arbiterAI
{

int ModelFitCalculator::sumFreeVram(const SystemInfo &hw, const std::vector<int> &gpuIndices)
{
    int total=0;
    for(int idx:gpuIndices)
    {
        if(idx>=0&&idx<static_cast<int>(hw.gpus.size()))
        {
            const GpuInfo &gpu=hw.gpus[idx];

            // For unified memory GPUs, the effective free memory is
            // GTT + VRAM (gpuAccessibleRamFreeMb), not just VRAM alone
            if(gpu.unifiedMemory&&gpu.gpuAccessibleRamFreeMb>0)
            {
                total+=gpu.gpuAccessibleRamFreeMb;
            }
            else
            {
                total+=gpu.vramFreeMb;
            }
        }
    }
    return total;
}

int ModelFitCalculator::sumTotalVram(const SystemInfo &hw, const std::vector<int> &gpuIndices)
{
    int total=0;
    for(int idx:gpuIndices)
    {
        if(idx>=0&&idx<static_cast<int>(hw.gpus.size()))
        {
            const GpuInfo &gpu=hw.gpus[idx];

            if(gpu.unifiedMemory&&gpu.gpuAccessibleRamMb>0)
            {
                total+=gpu.gpuAccessibleRamMb;
            }
            else
            {
                total+=gpu.vramTotalMb;
            }
        }
    }
    return total;
}

std::vector<int> ModelFitCalculator::allGpuIndices(const SystemInfo &hw)
{
    std::vector<int> indices;
    for(int i=0; i<static_cast<int>(hw.gpus.size()); ++i)
    {
        indices.push_back(i);
    }
    return indices;
}

int ModelFitCalculator::contextVramPer1k(int configuredMb, const std::optional<WeightPlacement> &placement)
{
    if(configuredMb<=0||!placement.has_value()||placement->kvBytesPerTokenF16<=0.0)
        return configuredMb;
    constexpr double MiB=1024.0*1024.0;
    const double kvF16Mb=placement->kvBytesPerTokenF16*1024.0/MiB;
    if(kvF16Mb>configuredMb)
        return configuredMb;
    const double kvMb=placement->kvBytesPerToken*1024.0/MiB;
    return std::max(1, static_cast<int>(std::ceil(configuredMb-kvF16Mb+kvMb)));
}

int ModelFitCalculator::estimateMaxContext(
    int availableVramMb,
    int variantMinVramMb,
    const ContextScaling &scaling,
    int slots)
{
    if(scaling.vramPer1kContextMb<=0)
    {
        return scaling.baseContext;
    }

    // Available VRAM beyond what the model itself needs at base context
    int extraVramMb=availableVramMb-variantMinVramMb;
    if(extraVramMb<=0)
    {
        return scaling.baseContext;
    }

    // Each 1K additional context tokens costs vramPer1kContextMb MB, once per slot
    int extraContextTokens=(extraVramMb/(scaling.vramPer1kContextMb*slots))*1024;
    int maxContext=scaling.baseContext+extraContextTokens;

    // Clamp to the model's maximum supported context
    if(maxContext>scaling.maxContext)
    {
        maxContext=scaling.maxContext;
    }

    return maxContext;
}

ModelFit ModelFitCalculator::calculateModelFit(
    const ModelInfo &model,
    const ModelVariant &variant,
    const SystemInfo &hw,
    const RuntimeOptions &options,
    const std::optional<WeightPlacement> &placement,
    int companionVramMb,
    int companionVramPer1kContextMb)
{
    ModelFit fit;
    fit.model=model.model;
    fit.variant=variant.quantization;
    fit.canRun=false;

    // Check system RAM requirement
    if(model.hardwareRequirements.has_value())
    {
        int requiredRamMb=model.hardwareRequirements->minSystemRamMb;

        if(requiredRamMb>0&&hw.totalRamMb<requiredRamMb)
        {
            fit.limitingFactor="ram";
            return fit;
        }
    }

    // Determine which GPUs to use
    std::vector<int> gpuIndices=allGpuIndices(hw);
    int totalFreeVram=sumFreeVram(hw, gpuIndices);

    // On a unified-memory GPU the weights kept off it take the same memory
    bool unified=false;
    for(int idx:gpuIndices)
        unified=unified||hw.gpus[idx].unifiedMemory;

    // Weights the options keep off the GPU: with the file's tensor table, the
    // VRAM is the weights left on the GPU plus today's overhead (min_vram_mb
    // less all the weights) and the moved ones need RAM; before the download
    // the free VRAM and RAM together must hold min_vram_mb. Whether
    // n_gpu_layers leaves layers off the GPU only the file's table says.
    int minVramMb=variant.minVramMb;
    const bool layersOffGpu=placement.has_value()&&placement->layersOffGpu;
    if((options.movesWeightsOffGpu()||layersOffGpu)&&minVramMb>0)
    {
        if(placement.has_value())
        {
            constexpr int64_t MiB=1024*1024;
            const int gpuWeightsMb=static_cast<int>(placement->gpuBytes/MiB);
            const int cpuWeightsMb=static_cast<int>(placement->cpuBytes/MiB);
            const int overheadMb=std::max(0, variant.minVramMb-gpuWeightsMb-cpuWeightsMb);
            minVramMb=gpuWeightsMb+overheadMb;
            fit.cpuWeightsMb=cpuWeightsMb;
            if(unified)
            {
                minVramMb+=cpuWeightsMb;
            }
            else if(cpuWeightsMb>hw.freeRamMb)
            {
                fit.limitingFactor="ram";
                return fit;
            }
        }
        else if(!unified&&totalFreeVram<minVramMb&&totalFreeVram+hw.freeRamMb>=minVramMb)
        {
            minVramMb=totalFreeVram;
        }
    }
    // min_vram_mb holds one request's KV at the base context; each further
    // slot of n_parallel holds as much
    const int slots=std::max(1, options.nParallel.value_or(1));
    const int vramPer1k=contextVramPer1k(model.contextScaling.has_value()?model.contextScaling->vramPer1kContextMb:0, placement);
    fit.vramPer1kContextMb=vramPer1k;
    if(minVramMb>0&&slots>1&&vramPer1k>0)
    {
        minVramMb+=(slots-1)*(model.contextScaling->baseContext/1024)*vramPer1k;
    }
    // The projector loads beside the model: min_vram_mb counts the model
    // alone, so the projector adds its size when it is on the GPU (or on a
    // unified-memory GPU, where its RAM is the same memory)
    if(minVramMb>0&&variant.hasMmproj()&&(options.mmprojUseGpu.value_or(true)||unified))
    {
        minVramMb+=variant.mmprojFileSizeMb;
    }
    if(minVramMb>0)
        minVramMb+=companionVramMb;
    fit.minVramMb=minVramMb;

    // Check minimum VRAM requirement
    if(minVramMb>0)
    {
        if(totalFreeVram<minVramMb)
        {
            // Can't run even with all GPUs — check if CPU-only fallback is possible
            if(model.hardwareRequirements.has_value()&&
                model.hardwareRequirements->minSystemRamMb>0&&
                hw.freeRamMb>=variant.fileSizeMb+variant.mmprojFileSizeMb)
            {
                // CPU-only fallback: can run but slowly, with base context
                fit.canRun=true;
                fit.maxContextSize=model.contextScaling.has_value()
                    ? model.contextScaling->baseContext
                    : model.contextWindow;
                fit.estimatedVramUsageMb=0;
                fit.limitingFactor="vram";
                return fit;
            }

            fit.limitingFactor="vram";
            return fit;
        }
    }

    // Try to find minimal set of GPUs needed (prefer fewer GPUs)
    std::vector<int> selectedGpus;
    if(!gpuIndices.empty())
    {
        // Sort GPUs by effective free memory descending to prefer the most capable GPU.
        // For unified memory GPUs, use gpuAccessibleRamFreeMb when available.
        std::vector<int> sortedGpus=gpuIndices;
        std::sort(sortedGpus.begin(), sortedGpus.end(),
            [&hw](int a, int b)
            {
                int freeA=hw.gpus[a].vramFreeMb;
                int freeB=hw.gpus[b].vramFreeMb;

                if(hw.gpus[a].unifiedMemory&&hw.gpus[a].gpuAccessibleRamFreeMb>0)
                {
                    freeA=hw.gpus[a].gpuAccessibleRamFreeMb;
                }
                if(hw.gpus[b].unifiedMemory&&hw.gpus[b].gpuAccessibleRamFreeMb>0)
                {
                    freeB=hw.gpus[b].gpuAccessibleRamFreeMb;
                }

                return freeA>freeB;
            });

        int accumulated=0;
        for(int idx:sortedGpus)
        {
            selectedGpus.push_back(idx);

            const GpuInfo &gpu=hw.gpus[idx];
            if(gpu.unifiedMemory&&gpu.gpuAccessibleRamFreeMb>0)
            {
                accumulated+=gpu.gpuAccessibleRamFreeMb;
            }
            else
            {
                accumulated+=gpu.vramFreeMb;
            }

            if(accumulated>=minVramMb)
            {
                break;
            }
        }
    }

    fit.gpuIndices=selectedGpus;
    fit.canRun=true;

    // Calculate max context size
    int availableVram=sumFreeVram(hw, selectedGpus);
    if(model.contextScaling.has_value())
    {
        ContextScaling scaling=model.contextScaling.value();
        scaling.vramPer1kContextMb=vramPer1k+companionVramPer1kContextMb;
        fit.maxContextSize=estimateMaxContext(
            availableVram, minVramMb, scaling, slots);
    }
    else
    {
        fit.maxContextSize=model.contextWindow;
    }

    // Estimate VRAM usage at the calculated context size, in every slot
    fit.estimatedVramUsageMb=minVramMb;
    const int combinedVramPer1k=vramPer1k+companionVramPer1kContextMb;
    if(model.contextScaling.has_value()&&combinedVramPer1k>0)
    {
        int extraContext=fit.maxContextSize-model.contextScaling->baseContext;
        if(extraContext>0)
        {
            fit.estimatedVramUsageMb+=(extraContext/1024)*combinedVramPer1k*slots;
        }
    }

    return fit;
}

std::vector<ModelFit> ModelFitCalculator::calculateFittableModels(
    const std::vector<ModelInfo> &models,
    const SystemInfo &hw)
{
    std::vector<ModelFit> results;

    for(const ModelInfo &model:models)
    {
        if(model.variants.empty())
        {
            // Cloud-only model — skip hardware fit calculation
            continue;
        }

        for(const ModelVariant &variant:model.variants)
        {
            ModelFit fit=calculateModelFit(model, variant, hw);
            results.push_back(fit);
        }
    }

    return results;
}

} // namespace arbiterAI
