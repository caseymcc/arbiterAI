#ifndef _ARBITERAI_MODELFITCALCULATOR_H_
#define _ARBITERAI_MODELFITCALCULATOR_H_

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "hardwareDetector.h"
#include "modelManager.h"

namespace arbiterAI
{

struct ModelFit {
    std::string model;
    std::string variant;
    bool canRun=false;
    int maxContextSize=0;
    std::string limitingFactor;
    int estimatedVramUsageMb=0;
    /// the VRAM the variant needs at its base context: the variant's
    /// min_vram_mb, less the weights the runtime options keep off the GPU
    int minVramMb=0;
    /// the RAM the weights kept off the GPU take
    int cpuWeightsMb=0;
    /// the VRAM 1K tokens of context take per slot at the options' KV cache types
    int vramPer1kContextMb=0;
    std::vector<int> gpuIndices;
};

/// Where the resolved runtime options put a variant's weights, read from its
/// GGUF's tensor table (readWeightPlacement).
struct WeightPlacement {
    int64_t gpuBytes=0;
    int64_t cpuBytes=0;
    /// n_gpu_layers leaves layers (or the output layer) on the CPU
    bool layersOffGpu=false;
    /// The KV cache bytes one token takes in the layers that have attn_k and
    /// attn_v tensors (their widths): at f16, and at the options' cache types.
    double kvBytesPerTokenF16=0.0;
    double kvBytesPerToken=0.0;
};

class ModelFitCalculator {
public:
    /// Calculate fit for a specific model variant against current hardware.
    /// The KV of every slot of \p options' n_parallel counts: maxContextSize
    /// is one request's context.
    /// With \p options that move weights off the GPU (RuntimeOptions::movesWeightsOffGpu)
    /// or a \p placement whose n_gpu_layers leaves layers off it, \p placement (the
    /// file is on disk) sets the VRAM the weights take and the RAM the moved ones
    /// take; without it (before the download) the free VRAM and RAM together are
    /// compared with the variant's min_vram_mb, which n_gpu_layers alone never does.
    /// \p companionVramMb is the VRAM a model loaded beside this one takes at
    /// this model's base context, across all slots (the speculative draft).
    /// \p companionVramPer1kContextMb is its additional KV cost per 1K tokens
    /// per slot. Both are zero for a draft with draft_n_gpu_layers=0.
    /// context_scaling.vram_per_1k_context_mb is the cost with an f16 KV cache:
    /// with \p placement's KV widths its KV part takes the options' cache types
    /// (contextVramPer1k).
    static ModelFit calculateModelFit(
        const ModelInfo &model,
        const ModelVariant &variant,
        const SystemInfo &hw,
        const RuntimeOptions &options=RuntimeOptions(),
        const std::optional<WeightPlacement> &placement=std::nullopt,
        int companionVramMb=0,
        int companionVramPer1kContextMb=0);

    /// Calculate fit for all variants of all provided models.
    static std::vector<ModelFit> calculateFittableModels(
        const std::vector<ModelInfo> &models,
        const SystemInfo &hw);

    /// The VRAM 1K tokens of context take per slot: \p configuredMb (context_scaling,
    /// measured with an f16 KV cache) with its KV part, \p placement's KV
    /// widths at f16, at the options' cache types instead.  When those widths
    /// take more than \p configuredMb, the figure is not an f16 one: it stays.
    static int contextVramPer1k(int configuredMb, const std::optional<WeightPlacement> &placement);

    /// Sum free VRAM across a set of GPU indices.
    /// For unified memory GPUs, uses gpuAccessibleRamFreeMb when available.
    static int sumFreeVram(const SystemInfo &hw, const std::vector<int> &gpuIndices);

    /// Sum total VRAM across a set of GPU indices.
    /// For unified memory GPUs, uses gpuAccessibleRamMb when available.
    static int sumTotalVram(const SystemInfo &hw, const std::vector<int> &gpuIndices);

private:
    /// Get all GPU indices from the system info.
    static std::vector<int> allGpuIndices(const SystemInfo &hw);

    /// Estimate the maximum context of one request given available VRAM and
    /// model scaling info; each of \p slots holds that much context.
    static int estimateMaxContext(
        int availableVramMb,
        int variantMinVramMb,
        const ContextScaling &scaling,
        int slots);
};

} // namespace arbiterAI

#endif//_ARBITERAI_MODELFITCALCULATOR_H_
