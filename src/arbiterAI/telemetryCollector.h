#ifndef _ARBITERAI_TELEMETRYCOLLECTOR_H_
#define _ARBITERAI_TELEMETRYCOLLECTOR_H_

#include "arbiterAI/hardwareDetector.h"
#include "arbiterAI/modelState.h"
#ifdef ARBITERAI_ENABLE_LLAMA
#include "arbiterAI/modelRuntime.h"
#endif

#include <string>
#include <vector>
#include <chrono>
#include <mutex>
#include <deque>
#include <map>

namespace arbiterAI
{

#ifndef ARBITERAI_ENABLE_LLAMA
// Minimal stub when local model runtime is disabled
struct LoadedModel {
    std::string modelName;
    std::string variant;
    int vramUsageMb=0;
    int ramUsageMb=0;
    ModelState state=ModelState::Unloaded;
    std::string provider;
    std::string mode;
    bool providerManaged=false;
    bool memoryUsageAvailable=true;
    int contextSize=0;
};
#endif

struct InferenceStats {
    std::string model;
    std::string variant;
    std::string modality{ "chat" }; // chat, embedding, transcription, speech, image
    uint64_t jobId=0;
    bool cancelled=false;
    double tokensPerSecond=0.0;
    double promptTokensPerSecond=0.0;     // prompt processing speed (tokens in / sec)
    double generationTokensPerSecond=0.0; // generation speed (tokens out / sec)
    int promptTokens=0;
    int cachedPromptTokens=0;   // of promptTokens, those cache_prompt reused: not processed
    int completionTokens=0;
    // Non-token modality counters (0 for chat/embedding).
    int imagesGenerated=0;      // image: number of images produced
    int imageSteps=0;           // image: diffusion steps used (per image)
    double audioSeconds=0.0;    // transcription: input, speech: output audio duration (s)
    int audioCharacters=0;      // speech: input characters synthesized
    // Non-token modality speed metrics (0 when N/A).
    double realtimeFactor=0.0;  // transcription, speech: audioSeconds / wall-time (x realtime)
    double stepsPerSecond=0.0;  // image: total diffusion steps / wall-time
    double cost=0.0;            // estimated cost for this request
    double latencyMs=0.0;      // from the request until it got a slot: queue, tokenizing, model load
    double totalTimeMs=0.0;    // from then until the end: prompt and generation
    double promptTimeMs=0.0;   // time spent processing prompt
    double generationTimeMs=0.0; // time spent generating tokens
    int draftTokens=0;          // speculative decoding: tokens drafted
    int draftAcceptedTokens=0;  // speculative decoding: drafted tokens the model kept
    std::chrono::system_clock::time_point timestamp;

    /// The prompt processing speed: the tokens processed, not those
    /// cache_prompt reused, over the prompt time.
    static double promptRate(int promptTokens, int cachedTokens, double promptTimeMs)
    {
        return promptTimeMs>0.0?(promptTokens-cachedTokens)/(promptTimeMs/1000.0):0.0;
    }
};

struct SwapEvent {
    std::string from;
    std::string to;
    double timeMs=0.0;
    std::chrono::system_clock::time_point when;
};

struct SystemSnapshot {
    SystemInfo hardware;
    std::vector<LoadedModel> models;
    double avgTokensPerSecond=0.0;
    double avgPromptTokensPerSecond=0.0;
    double avgGenerationTokensPerSecond=0.0;
    int activeRequests=0;
    // Modality-aware aggregates over the recent window (5 min).
    std::map<std::string, int> requestsByModality; // request count per modality
    int imagesGenerated=0;                          // total images generated
    double audioSecondsTranscribed=0.0;             // total STT audio seconds
    int charactersSynthesized=0;                    // total TTS input characters
};

class TelemetryCollector {
public:
    static TelemetryCollector &instance();
    static void reset(); // For testing

    /// Record an inference event
    void recordInference(const InferenceStats &stats);

    /// Record a model swap event
    void recordModelSwap(const std::string &from, const std::string &to, double swapTimeMs);

    /// Get current system snapshot
    SystemSnapshot getSnapshot() const;

    /// Get inference history within the given time window
    /// With fewer than minCount inferences in the window, older ones are added up to it.
    std::vector<InferenceStats> getHistory(std::chrono::minutes window, size_t minCount=0) const;

    /// Get all recorded swap events
    std::vector<SwapEvent> getSwapHistory() const;

    /// Get the rolling average tokens/sec across recent inferences
    double getAvgTokensPerSecond() const;

    /// Get the total number of recorded inference events
    size_t getInferenceCount() const;

    /// Get the total number of recorded swap events
    size_t getSwapCount() const;

private:
    TelemetryCollector()=default;

    TelemetryCollector(const TelemetryCollector &)=delete;
    TelemetryCollector &operator=(const TelemetryCollector &)=delete;

    /// Prune inference history older than the max retention window
    void pruneHistory() const;

    static constexpr int MAX_INFERENCE_HISTORY=10000;
    static constexpr int MAX_SWAP_HISTORY=1000;
    static constexpr std::chrono::minutes MAX_RETENTION{60};

    mutable std::mutex m_mutex;
    mutable std::deque<InferenceStats> m_inferenceHistory;
    std::deque<SwapEvent> m_swapHistory;
};

} // namespace arbiterAI

#endif//_ARBITERAI_TELEMETRYCOLLECTOR_H_
