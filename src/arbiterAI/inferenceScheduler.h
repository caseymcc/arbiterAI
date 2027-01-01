#ifndef _ARBITERAI_INFERENCESCHEDULER_H_
#define _ARBITERAI_INFERENCESCHEDULER_H_

#include "arbiterAI/arbiterAI.h"
#include "arbiterAI/chatFormat.h"
#include "arbiterAI/providers/llama.h"
#include "arbiterAI/modelRuntime.h"

#include <string>
#include <vector>
#include <deque>
#include <queue>
#include <map>
#include <mutex>
#include <condition_variable>
#include <thread>
#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <chrono>
#include <cstdint>

namespace arbiterAI
{

/// States a request passes through in the inference pipeline.
enum class InferenceStage
{
    Queued,             // Waiting in the submission queue
    Tokenizing,         // Being tokenized by the tokenizer thread
    WaitingAccelerator, // Tokenized, waiting for an accelerator slot
    Inferring,          // Running on an accelerator
    Complete,           // Finished (success or error)
    Cancelled           // Cancelled by client disconnect
};

/// Thread-safe channel for streaming the reply from accelerator to HTTP thread:
/// the deltas of the request's ChatSession, or raw content with api_format harmony.
class TokenChannel {
public:
    /// Push a delta. Called by accelerator thread.
    void push(const ChatDelta &delta);

    /// Signal that generation is complete.
    void finish(ErrorCode result);

    /// Block until a delta is available or finished; on a timeout \p delta is
    /// left as it was and true is returned.
    /// Returns false when the channel is finished (no more deltas).
    bool pop(ChatDelta &delta, std::chrono::milliseconds timeout=std::chrono::milliseconds(500));

    /// Check if the channel is done (finished or error).
    bool isDone() const;

    /// Get the final error code (only valid after isDone()).
    ErrorCode getResult() const;

    /// Signal cancellation (e.g. client disconnect).
    void cancel();

    bool isCancelled() const;

private:
    mutable std::mutex m_mutex;
    std::condition_variable m_cv;
    std::queue<ChatDelta> m_tokens;
    std::atomic<bool> m_done{false};
    std::atomic<bool> m_cancelled{false};
    ErrorCode m_result=ErrorCode::Success;
};

/// A single inference request flowing through the pipeline.
struct InferenceJob {
    /// Acquired before preparation; defaults are fixed at this boundary.
    /// Explicitly released by finishJob, independently of HTTP ownership.
    std::shared_ptr<ModelRuntime::ModelLease> modelLease;
    ModelInfo modelInfo;
    std::shared_ptr<InferenceProgress> progress=std::make_shared<InferenceProgress>();
    std::shared_ptr<SchedulingRequest> scheduling;
    /// Unique job ID for tracking.
    uint64_t id=0;

    /// The original completion request.
    CompletionRequest request;

    /// Whether this is a streaming request.
    bool streaming=false;

    /// Current pipeline stage (display/telemetry only — use 'cancelled' for control flow).
    std::atomic<InferenceStage> stage{InferenceStage::Queued};

    /// Cancellation flag. Separate from 'stage' so a cancel can never be
    /// lost to a concurrent forward stage transition.
    std::atomic<bool> cancelled{false};

    /// Timestamp when the job was submitted.
    std::chrono::steady_clock::time_point submitTime;

    /// Timestamp when each stage started (for telemetry).
    std::chrono::steady_clock::time_point tokenizeStartTime;
    std::chrono::steady_clock::time_point inferenceStartTime;

    /// Pre-tokenized prompt tokens (filled by tokenizer thread); with images,
    /// the text tokens of multimodal.
    std::vector<int32_t> tokens;
    std::string formattedPrompt;
    PromptCheckpointPlan promptCheckpoints;

    /// The prompt's text and image chunks when the request carries images.
    MultimodalPrompt multimodal;

    /// Model default plus request override, resolved before tokenization and kept for the whole run.
    std::optional<int> reasoningBudget;

    /// The rendered prompt's parser of the reply; null with api_format harmony.
    std::shared_ptr<ChatSession> chatSession;

    /// Result for non-streaming requests: the raw generated text, and the
    /// reply parsed from it (content is the raw text with api_format harmony).
    std::string resultText;
    ChatParseResult reply;
    int promptTokens=0;
    /// Of promptTokens, those cache_prompt actually reused from resident or host state.
    int cachedPromptTokens=0;
    double promptTimeMs=0.0;
    double generationTimeMs=0.0;
    /// Speculative decoding: the tokens drafted, and those of them the model kept.
    int draftTokens=0;
    int draftAcceptedTokens=0;
    ErrorCode result=ErrorCode::Success;

    /// Human-readable detail for why the job failed (set alongside a non-Success
    /// result), surfaced in the API error response so clients see the reason,
    /// not just the error code. Empty on success.
    std::string errorDetail;
    /// "length" when generation reached max_tokens, "stop" otherwise (set on success)
    std::string finishReason;

    /// Final completion count, published with completion/channel metadata.
    /// Live readers use progress, never mutable generation result fields.
    std::atomic<int> completionTokens{0};

    /// For streaming requests — tokens pushed here by accelerator.
    std::shared_ptr<TokenChannel> channel;

    /// Read final streaming metadata only after channel completion publishes it.
    /// Without a finished channel, return Cancelled and leave outputs untouched.
    /// Cancellation alone does not hide a subsequently published result.
    ErrorCode streamedResult(int &promptTokens, std::string &finishReason) const;

    /// Publishes preparation readiness and final completion to request waiters.
    std::mutex completionMutex;
    std::condition_variable completionCv;
    std::atomic<bool> complete{false};

    /// Loaded-template validation and tokenization succeeded. Protected by
    /// completionMutex; completionCv also wakes preparation waiters on failure.
    bool prepared=false;

    /// Queue position (updated by scheduler for status reporting).
    std::atomic<int> queuePosition{0};
};

/// Snapshot of a single job for the dashboard/API.
struct JobSnapshot {
    uint64_t id=0;
    std::string model;
    InferenceStage stage=InferenceStage::Queued;
    bool streaming=false;
    int promptTokens=0;
    int completionTokens=0;
    int queuePosition=0;
    double elapsedMs=0.0;
    /// Unknown until the relevant phase and a valid measurement are available.
    std::optional<double> promptTokensPerSecond;
    std::optional<double> generationTokensPerSecond;
    std::optional<double> latencyMs;
};

/// A job the accelerator thread handed to its model's SlotEngine.
struct HandedJob {
    std::shared_ptr<InferenceJob> job;
    std::shared_ptr<LlamaGeneration> generation;
    ModelInfo modelInfo;
};

/// Per-accelerator worker: it hands the tokenized jobs of its queue to their
/// models' engines and finishes them when the engines report back.
struct AcceleratorQueue {
    int gpuIndex=-1;
    std::string deviceName;

    mutable std::mutex mutex;
    std::condition_variable cv;
    std::deque<std::shared_ptr<InferenceJob>> jobs; // tokenized, not handed yet
    std::vector<HandedJob> handed; // with an engine: waiting for a slot or inferring
    std::vector<std::pair<uint64_t, ErrorCode>> ended; // handed jobs their engines ended (job id, result)

    std::thread workerThread;
    bool running=false; // under mutex
};

/// Central inference pipeline scheduler.
///
/// Architecture:
///   HTTP threads → submit() → [tokenizer queue]
///                                    ↓ tokenizer thread
///                              [accelerator queue(s)]
///                                    ↓ accelerator thread(s)
///                              [completion / streaming channel]
///                                    ↓
///                              HTTP thread picks up result
class InferenceScheduler {
public:
    static InferenceScheduler &instance();

    /// Initialize the scheduler with the detected accelerators.
    /// Call once after hardware detection.
    void initialize(const std::vector<int> &gpuIndices);

    /// Shut down all worker threads.
    void shutdown();

    /// Submit a job to the pipeline. Returns immediately.
    /// The caller can wait on job->completionCv (non-streaming)
    /// or read from job->channel (streaming).
    std::shared_ptr<InferenceJob> submit(const CompletionRequest &request, bool streaming);

    /// Cancel a job by ID (e.g. on client disconnect).
    void cancel(uint64_t jobId);

    /// Get the current queue depth across all accelerators.
    int getTotalQueueDepth() const;

    /// Get the queue depth for a specific accelerator.
    int getQueueDepth(int gpuIndex) const;

    /// Get status info for a job.
    InferenceStage getJobStage(uint64_t jobId) const;

    /// Get snapshot of all active (non-complete) jobs.
    std::vector<JobSnapshot> getActiveJobs() const;

    /// Check if the scheduler is initialized and running.
    bool isRunning() const { return m_running.load(); }

private:
    friend struct SchedulingTestAccess;
    InferenceScheduler()=default;
    ~InferenceScheduler();

    InferenceScheduler(const InferenceScheduler &)=delete;
    InferenceScheduler &operator=(const InferenceScheduler &)=delete;

    /// Mark a job terminal: set result/stage, signal waiters, finish the
    /// streaming channel, and remove it from the active job map.
    void finishJob(const std::shared_ptr<InferenceJob> &job, ErrorCode result);

    /// Tokenizer thread function.
    void tokenizerLoop();

    /// True only when a valid tokenized job reaches its accelerator queue.
    bool tokenize(const std::shared_ptr<InferenceJob> &job);

    /// Accelerator worker thread function.
    void acceleratorLoop(AcceleratorQueue &queue);

    /// Hands \p job to its model's engine, or finishes it when it cannot run.
    void handOff(AcceleratorQueue &queue, const std::shared_ptr<InferenceJob> &job);

    /// Finishes the handed job \p jobId that its engine ended with \p result.
    void completeHanded(AcceleratorQueue &queue, uint64_t jobId, ErrorCode result);

    /// Pick the best accelerator queue for a job.
    AcceleratorQueue &selectAccelerator(const InferenceJob &job);

    // Tokenizer queue
    mutable std::mutex m_tokenizerMutex;
    std::condition_variable m_tokenizerCv;
    std::deque<std::shared_ptr<InferenceJob>> m_tokenizerQueue;
    std::thread m_tokenizerThread;

    // Accelerator queues (one per GPU)
    std::vector<std::unique_ptr<AcceleratorQueue>> m_accelerators;

    // Job tracking
    mutable std::mutex m_jobsMutex;
    std::map<uint64_t, std::weak_ptr<InferenceJob>> m_activeJobs;
    std::atomic<uint64_t> m_nextJobId{1};

    std::atomic<bool> m_running{false};
    // Snapshot-time seam; production uses the same monotonic clock as phases.
    std::function<InferenceProgress::Clock::time_point()> m_snapshotNow=InferenceProgress::Clock::now;
};

} // namespace arbiterAI

#endif//_ARBITERAI_INFERENCESCHEDULER_H_
