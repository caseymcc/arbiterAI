#include "arbiterAI/inferenceScheduler.h"
#include "arbiterAI/computeGate.h"
#include "arbiterAI/modelRuntime.h"
#include "arbiterAI/modelManager.h"
#include "arbiterAI/hardwareDetector.h"
#include "arbiterAI/telemetryCollector.h"
#include "arbiterAI/providers/llama.h"
#include "arbiterAI/slotEngine.h"
#include "arbiterAI/requestScheduling.h"
#include "arbiterAI/storageManager.h"

#include <llama.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cmath>

namespace arbiterAI
{

// ── TokenChannel ──────────────────────────────────────────────

void TokenChannel::push(const ChatDelta &delta)
{
    if(m_cancelled.load()) return;

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_tokens.push(delta);
    }
    m_cv.notify_one();
}

void TokenChannel::finish(ErrorCode result)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_result=result;
        m_done.store(true);
    }
    m_cv.notify_all();
}

bool TokenChannel::pop(ChatDelta &delta, std::chrono::milliseconds timeout)
{
    std::unique_lock<std::mutex> lock(m_mutex);

    if(!m_cv.wait_for(lock, timeout, [this]()
        {
            return !m_tokens.empty()||m_done.load()||m_cancelled.load();
        }))
    {
        // Timeout — no token available, but not done either.
        // Caller can use this to send keepalive.
        return true; // still alive, just no data yet
    }

    if(m_cancelled.load())
    {
        return false;
    }

    if(!m_tokens.empty())
    {
        delta=std::move(m_tokens.front());
        m_tokens.pop();
        return true;
    }

    // Queue empty and done — no more tokens.
    return false;
}

bool TokenChannel::isDone() const
{
    return m_done.load();
}

ErrorCode TokenChannel::getResult() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_result;
}

void TokenChannel::cancel()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_cancelled.store(true);
    }
    m_cv.notify_all();
}

bool TokenChannel::isCancelled() const
{
    return m_cancelled.load();
}

ErrorCode InferenceJob::streamedResult(int &promptTokens, std::string &finishReason) const
{
    if(!channel||!channel->isDone())
        return ErrorCode::Cancelled;

    promptTokens=this->promptTokens;
    finishReason=this->finishReason;
    return channel->getResult();
}

// ── InferenceScheduler ────────────────────────────────────────

InferenceScheduler &InferenceScheduler::instance()
{
    static InferenceScheduler s;
    return s;
}

InferenceScheduler::~InferenceScheduler()
{
    shutdown();
}

void InferenceScheduler::initialize(const std::vector<int> &gpuIndices)
{
    if(m_running.load())
    {
        spdlog::warn("[scheduler] already initialized");
        return;
    }

    spdlog::info("[scheduler] initializing with {} accelerator(s)", gpuIndices.size());

    // Create per-accelerator queues
    for(int idx:gpuIndices)
    {
        auto q=std::make_unique<AcceleratorQueue>();
        q->gpuIndex=idx;
        q->running=true;

        auto gpus=HardwareDetector::instance().getGpus();
        for(const GpuInfo &gpu:gpus)
        {
            if(gpu.index==idx)
            {
                q->deviceName=gpu.name;
                break;
            }
        }

        spdlog::info("[scheduler] accelerator {}: {}", idx, q->deviceName);
        m_accelerators.push_back(std::move(q));
    }

    // If no GPUs provided, create a single CPU-based accelerator queue
    if(m_accelerators.empty())
    {
        auto q=std::make_unique<AcceleratorQueue>();
        q->gpuIndex=-1;
        q->deviceName="CPU";
        q->running=true;
        spdlog::info("[scheduler] no GPUs specified, using single CPU accelerator queue");
        m_accelerators.push_back(std::move(q));
    }

    m_running.store(true);

    // Start tokenizer thread
    m_tokenizerThread=std::thread(&InferenceScheduler::tokenizerLoop, this);

    // Start accelerator threads
    for(auto &q:m_accelerators)
    {
        q->workerThread=std::thread(&InferenceScheduler::acceleratorLoop, this, std::ref(*q));
    }

    spdlog::info("[scheduler] started: 1 tokenizer thread, {} accelerator thread(s)",
        m_accelerators.size());
}

void InferenceScheduler::shutdown()
{
    if(!m_running.load()) return;

    spdlog::info("[scheduler] shutting down");

    // the stop flags are set under the mutex their threads wait under, so
    // a thread between its check and its wait cannot miss the wake (#915)
    {
        std::lock_guard<std::mutex> lock(m_tokenizerMutex);
        m_running.store(false);
    }
    m_tokenizerCv.notify_all();
    if(m_tokenizerThread.joinable())
        m_tokenizerThread.join();

    std::deque<std::shared_ptr<InferenceJob>> untokenized;
    {
        std::lock_guard<std::mutex> lock(m_tokenizerMutex);
        untokenized.swap(m_tokenizerQueue);
    }
    for(const std::shared_ptr<InferenceJob> &job:untokenized)
        finishJob(job, ErrorCode::Cancelled);

    // the tokenizer hands nothing over now: each accelerator cancels its
    // jobs and exits once their engines ended them
    for(auto &q:m_accelerators)
    {
        {
            std::lock_guard<std::mutex> lock(q->mutex);
            q->running=false;
        }
        q->cv.notify_all();
    }
    for(auto &q:m_accelerators)
    {
        if(q->workerThread.joinable())
            q->workerThread.join();
    }

    m_accelerators.clear();
    spdlog::info("[scheduler] shutdown complete");
}

std::shared_ptr<InferenceJob> InferenceScheduler::submit(const CompletionRequest &request, bool streaming)
{
    auto job=std::make_shared<InferenceJob>();
    job->id=m_nextJobId.fetch_add(1);
    job->request=request;
    job->streaming=streaming;
    job->submitTime=std::chrono::steady_clock::now();
    job->stage.store(InferenceStage::Queued);

    if(streaming)
    {
        job->channel=std::make_shared<TokenChannel>();
    }

    if(!checkMessageCheckpoints(request.messages, job->errorDetail))
    {
        finishJob(job, ErrorCode::InvalidRequest);
        return job;
    }

    const std::optional<ModelInfo> modelInfo=ModelManager::instance().getModelInfo(request.model);
    if(modelInfo&&!validCompletionThinking(request, modelInfo->provider, modelInfo->apiFormat, &job->errorDetail))
    {
        finishJob(job, ErrorCode::InvalidRequest);
        return job;
    }
    if(!validCompletionOutputLimit(request, modelInfo?modelInfo->provider:""))
    {
        job->errorDetail="max_tokens must be nonnegative; zero is supported only by local llama.cpp models";
        finishJob(job, ErrorCode::InvalidRequest);
        return job;
    }

    // Queue acceptance and shutdown share this lock. Once stopped, no request
    // can enter after shutdown's final drain. Order: tokenizer -> jobs -> demand;
    // accounting never takes scheduler locks.
    bool stopped=false;
    {
        std::lock_guard<std::mutex> lock(m_tokenizerMutex);
        stopped=!m_running.load();
        if(!stopped)
        {
            if(modelInfo&&modelInfo->provider=="llama")
                job->scheduling=SchedulingRequest::accept(request.model);
            {
                std::lock_guard<std::mutex> jobsLock(m_jobsMutex);
                m_activeJobs[job->id]=job;
            }
            m_tokenizerQueue.push_back(job);
        }
    }
    if(stopped)
    {
        job->errorDetail="the inference scheduler is not running";
        finishJob(job, ErrorCode::Cancelled);
        return job;
    }
    m_tokenizerCv.notify_one();

    spdlog::info("[scheduler] job {} submitted (model='{}', streaming={})",
        job->id, request.model, streaming);

    return job;
}

void InferenceScheduler::cancel(uint64_t jobId)
{
    std::shared_ptr<InferenceJob> job;
    {
        std::lock_guard<std::mutex> lock(m_jobsMutex);
        auto it=m_activeJobs.find(jobId);
        if(it==m_activeJobs.end())
            return;
        job=it->second.lock();
        if(!job)
            return;
        job->cancelled.store(true);
        if(job->scheduling)
            job->scheduling->cancelWaiting();
        job->stage.store(InferenceStage::Cancelled);
        if(job->channel)
        {
            job->channel->cancel();
        }
    }

    // Queued jobs remain in the queue while compute is paused.
    bool queued=false;
    {
        std::lock_guard<std::mutex> lock(m_tokenizerMutex);
        auto it=std::find(m_tokenizerQueue.begin(), m_tokenizerQueue.end(), job);
        if(it!=m_tokenizerQueue.end())
        {
            m_tokenizerQueue.erase(it);
            queued=true;
        }
    }
    if(queued)
        finishJob(job, ErrorCode::Cancelled);
}

void InferenceScheduler::finishJob(const std::shared_ptr<InferenceJob> &job, ErrorCode result)
{
    // Release backend-dependent preparation before publishing completion.
    // A submitted generation separately retains its sampler/parser and lease
    // until the engine's last reference (including callback frames) disappears.
    job->chatSession.reset();
    job->multimodal.reset(nullptr, nullptr);
    job->modelLease.reset();
    if(job->scheduling)
        job->scheduling->finish();
    job->result=result;
    job->stage.store(result==ErrorCode::Cancelled?
        InferenceStage::Cancelled:InferenceStage::Complete);

    {
        std::lock_guard<std::mutex> lock(job->completionMutex);
        job->complete.store(true);
    }
    job->completionCv.notify_all();

    if(job->channel)
    {
        job->channel->finish(result);
    }

    std::lock_guard<std::mutex> lock(m_jobsMutex);
    m_activeJobs.erase(job->id);
}

int InferenceScheduler::getTotalQueueDepth() const
{
    int total=0;
    {
        std::lock_guard<std::mutex> lock(m_tokenizerMutex);
        total+=static_cast<int>(m_tokenizerQueue.size());
    }
    for(const auto &q:m_accelerators)
    {
        std::lock_guard<std::mutex> lock(q->mutex);
        total+=static_cast<int>(q->jobs.size()+q->handed.size());
    }
    return total;
}

int InferenceScheduler::getQueueDepth(int gpuIndex) const
{
    for(const auto &q:m_accelerators)
    {
        if(q->gpuIndex==gpuIndex)
        {
            std::lock_guard<std::mutex> lock(q->mutex);
            return static_cast<int>(q->jobs.size()+q->handed.size());
        }
    }
    return 0;
}

InferenceStage InferenceScheduler::getJobStage(uint64_t jobId) const
{
    std::lock_guard<std::mutex> lock(m_jobsMutex);
    auto it=m_activeJobs.find(jobId);
    if(it!=m_activeJobs.end())
    {
        auto job=it->second.lock();
        if(job)
        {
            return job->stage.load();
        }
    }
    return InferenceStage::Complete;
}

std::vector<JobSnapshot> InferenceScheduler::getActiveJobs() const
{
    std::vector<JobSnapshot> result;
    const auto now=m_snapshotNow();

    std::lock_guard<std::mutex> lock(m_jobsMutex);
    for(const auto &[id, weak]:m_activeJobs)
    {
        auto job=weak.lock();
        if(!job) continue;

        InferenceStage stage=job->stage.load();
        if(stage==InferenceStage::Complete||stage==InferenceStage::Cancelled) continue;
        if(job->cancelled.load()) continue;

        JobSnapshot snap;
        snap.id=job->id;
        snap.model=job->request.model;
        snap.stage=stage;
        snap.streaming=job->streaming;
        // tokens is only stable once the tokenizer has handed the job off
        if(stage==InferenceStage::WaitingAccelerator||stage==InferenceStage::Inferring)
        {
            snap.promptTokens=static_cast<int>(job->tokens.size());
        }
        const InferenceProgress::Snapshot progress=job->progress->snapshot();
        snap.completionTokens=progress.completionTokens;
        if(progress.slotStarted)
        {
            const double latency=std::chrono::duration<double, std::milli>(progress.slotStart-job->submitTime).count();
            if(std::isfinite(latency)&&latency>=0.0)
                snap.latencyMs=latency;
        }
        if(progress.promptFinished)
        {
            if(std::isfinite(progress.promptTimeMs)&&progress.promptTimeMs>0.0
                &&progress.cachedPromptTokens>=0&&progress.promptTokens>=progress.cachedPromptTokens)
            {
                const double rate=InferenceStats::promptRate(progress.promptTokens,
                    progress.cachedPromptTokens, progress.promptTimeMs);
                if(std::isfinite(rate)&&rate>=0.0)
                    snap.promptTokensPerSecond=rate;
            }
            const double generationMs=progress.finished?progress.generationTimeMs:
                std::chrono::duration<double, std::milli>(now-progress.generationStart).count();
            if(std::isfinite(generationMs)&&generationMs>0.0&&progress.completionTokens>=0)
            {
                const double rate=progress.completionTokens/(generationMs/1000.0);
                if(std::isfinite(rate)&&rate>=0.0)
                    snap.generationTokensPerSecond=rate;
            }
        }
        snap.queuePosition=job->queuePosition.load();
        snap.elapsedMs=std::max(0.0, std::chrono::duration<double, std::milli>(now-job->submitTime).count());
        result.push_back(snap);
    }
    return result;
}

/// Current queue snapshot, not the priority/fairness cycle's future dispatch order.
static void updateQueuePositions(AcceleratorQueue &queue)
{
    int pos=1;
    for(HandedJob &handed:queue.handed)
    {
        if(handed.job->stage.load()==InferenceStage::WaitingAccelerator)
            handed.job->queuePosition.store(pos++);
    }
    for(std::shared_ptr<InferenceJob> &queued:queue.jobs)
        queued->queuePosition.store(pos++);
}

// ── Tokenizer Thread ──────────────────────────────────────────

void InferenceScheduler::tokenizerLoop()
{
    spdlog::info("[scheduler:tokenizer] thread started");
    detail::WaitingRequestCycle cycle;

    while(m_running.load())
    {
        {
            std::unique_lock<std::mutex> lock(m_tokenizerMutex);
            m_tokenizerCv.wait(lock, [this]()
            {
                return !m_tokenizerQueue.empty()||!m_running.load();
            });

            if(!m_running.load()) break;
            if(m_tokenizerQueue.empty()) continue;
        }

        if(!ComputeGate::instance().waitOpen([this]() { return !m_running.load(); }))
            continue;

        detail::serveWaitingRequest(m_tokenizerQueue, m_tokenizerMutex, cycle,
            [](const std::shared_ptr<InferenceJob> &job) { return job->request.priority.value_or(0); },
            [this]() { return m_running.load(); },
            [this](const std::shared_ptr<InferenceJob> &job) { return tokenize(job); });
    }

    spdlog::info("[scheduler:tokenizer] thread exiting");
}

bool InferenceScheduler::tokenize(const std::shared_ptr<InferenceJob> &job)
{
    if(job->cancelled.load())
    {
        finishJob(job, ErrorCode::Cancelled);
        return false;
    }

    job->stage.store(InferenceStage::Tokenizing);
    job->tokenizeStartTime=std::chrono::steady_clock::now();

    spdlog::debug("[scheduler:tokenizer] tokenizing job {} (model='{}')",
        job->id, job->request.model);

    ModelRuntime &runtime=ModelRuntime::instance();
    job->modelLease=std::make_shared<ModelRuntime::ModelLease>();
    ErrorCode loadResult=runtime.loadAndAcquireModel(job->request.model, *job->modelLease);
    if(loadResult!=ErrorCode::Success)
    {
        job->errorDetail=runtime.getLastLoadError().summary;
        finishJob(job, loadResult);
        return false;
    }

    const LoadedModel &resources=job->modelLease->resources();
    llama_model *llamaModel=resources.llamaModel;
    if(!llamaModel)
    {
        finishJob(job, ErrorCode::ModelNotLoaded);
        return false;
    }

    // Get model info for template/format
    std::optional<ModelInfo> modelInfo=runtime.getLoadedModelInfo(job->request.model);
    if(!modelInfo)
    {
        finishJob(job, ErrorCode::ModelNotFound);
        return false;
    }
    job->modelInfo=*modelInfo;

    // Tokenize — this only reads llama_model/vocab (thread-safe, no context needed)
    Llama llamaProvider;
    job->reasoningBudget=completionReasoningBudget(job->request,
        resources.activeOptions.reasoningBudget);
    ErrorCode tokenizeResult=ErrorCode::Success;
    if(hasImageContent(job->request.messages))
    {
        tokenizeResult=llamaProvider.tokenizeMultimodalPrompt(
            llamaModel, resources.mtmdCtx, resources.chatFormat, job->request, job->modelInfo,
            job->reasoningBudget, job->multimodal, job->formattedPrompt, &job->chatSession);
        if(tokenizeResult==ErrorCode::Success)
            job->tokens=job->multimodal.textTokens();
    }
    else
    {
        tokenizeResult=llamaProvider.tokenizePrompt(
            llamaModel, resources.chatFormat, job->request, job->modelInfo, job->reasoningBudget, job->tokens, job->formattedPrompt,
            &job->chatSession, &job->promptCheckpoints);
    }

    if(tokenizeResult!=ErrorCode::Success)
    {
        job->errorDetail=llamaProvider.lastErrorDetail();
        finishJob(job, tokenizeResult);
        return false;
    }

    spdlog::debug("[scheduler:tokenizer] job {} tokenized: {} tokens",
        job->id, job->tokens.size());

    if(job->cancelled.load())
    {
        finishJob(job, ErrorCode::Cancelled);
        return false;
    }

    // Move to accelerator queue
    job->stage.store(InferenceStage::WaitingAccelerator);
    {
        std::lock_guard<std::mutex> lock(job->completionMutex);
        job->prepared=true;
    }
    job->completionCv.notify_all();
    AcceleratorQueue &accel=selectAccelerator(*job);

    {
        std::lock_guard<std::mutex> lock(accel.mutex);
        accel.jobs.push_back(job);
        updateQueuePositions(accel);
    }
    accel.cv.notify_one();
    return true;
}

// ── Accelerator Thread ────────────────────────────────────────

void InferenceScheduler::acceleratorLoop(AcceleratorQueue &queue)
{
    spdlog::info("[scheduler:accel:{}] thread started (device='{}')",
        queue.gpuIndex, queue.deviceName);

    bool cancelledHanded=false;
    std::unique_lock<std::mutex> lock(queue.mutex);
    for(;;)
    {
        queue.cv.wait(lock, [&queue, &cancelledHanded]()
        {
            return !queue.jobs.empty()||!queue.ended.empty()
                ||(!queue.running&&(!cancelledHanded||queue.handed.empty()));
        });

        const bool stopping=!queue.running;
        if(stopping&&queue.jobs.empty()&&queue.ended.empty()&&queue.handed.empty())
            break;

        std::vector<std::pair<uint64_t, ErrorCode>> ended;
        ended.swap(queue.ended);
        std::deque<std::shared_ptr<InferenceJob>> jobs;
        jobs.swap(queue.jobs);
        if(stopping&&!cancelledHanded)
        {
            // the engines end the handed jobs at their next step
            for(HandedJob &handed:queue.handed)
            {
                handed.job->cancelled.store(true);
                if(handed.job->scheduling)
                    handed.job->scheduling->cancelWaiting();
            }
            cancelledHanded=true;
        }
        lock.unlock();

        for(const std::pair<uint64_t, ErrorCode> &end:ended)
            completeHanded(queue, end.first, end.second);
        for(const std::shared_ptr<InferenceJob> &job:jobs)
        {
            if(stopping)
                finishJob(job, ErrorCode::Cancelled);
            else
                handOff(queue, job);
        }

        lock.lock();
    }

    spdlog::info("[scheduler:accel:{}] thread exiting", queue.gpuIndex);
}

void InferenceScheduler::handOff(AcceleratorQueue &queue, const std::shared_ptr<InferenceJob> &job)
{
    if(job->cancelled.load())
    {
        finishJob(job, ErrorCode::Cancelled);
        return;
    }

    ModelRuntime &runtime=ModelRuntime::instance();
    if(!job->modelLease||!*job->modelLease)
    {
        finishJob(job, ErrorCode::ModelNotLoaded);
        return;
    }
    const LoadedModel &resources=job->modelLease->resources();
    SlotEngine *engine=job->modelLease->engine();
    if(!engine)
    {
        spdlog::error("[scheduler:accel:{}] model handles not available for job {}",
            queue.gpuIndex, job->id);
        finishJob(job, ErrorCode::ModelNotLoaded);
        return;
    }

    // The generation also owns request storage through engine callback unwinding.
    InferenceJob *raw=job.get();
    std::function<void(const ChatDelta &)> deltaCallback=nullptr;
    if(job->streaming&&job->channel)
    {
        deltaCallback=[raw](const ChatDelta &delta)
        {
            if(raw->channel->isCancelled()) return;
            raw->channel->push(delta);
        };
    }

    // Abort callback — checks if the job was cancelled by client disconnect
    std::function<bool()> abortCheck=[raw]() -> bool
    {
        return raw->cancelled.load();
    };

    Llama llamaProvider;
    std::shared_ptr<LlamaGeneration> generation;
    ErrorCode code=llamaProvider.prepareGeneration(*engine, resources, job->request, job->modelInfo,
        job->tokens, job->reasoningBudget, job->chatSession.get(), job->resultText,
        deltaCallback, abortCheck, job->multimodal.valid()?&job->multimodal:nullptr, generation,
        &job->promptCheckpoints);
    if(code!=ErrorCode::Success)
    {
        job->errorDetail=llamaProvider.lastErrorDetail();
        generation.reset();
        finishJob(job, code);
        return;
    }

    generation->resourceOwner=job->modelLease;
    generation->requestOwner=job;
    generation->sessionOwner=job->chatSession;
    generation->jobId=job->id;
    generation->progress=job->progress;
    generation->scheduling=job->scheduling;
    const int gpuIndex=queue.gpuIndex;
    const std::string model=job->request.model;
    const auto executing=std::make_shared<std::atomic<bool>>(false);
    generation->onStart=[raw, gpuIndex, executing, model, &runtime]()
    {
        runtime.executionStarted(model);
        executing->store(true);
        raw->inferenceStartTime=std::chrono::steady_clock::now();
        raw->progress->startSlot(raw->inferenceStartTime);
        if(!raw->cancelled.load())
            raw->stage.store(InferenceStage::Inferring);
        raw->queuePosition.store(0);
        spdlog::info("[scheduler:accel:{}] starting inference for job {} (model='{}', {} prompt tokens)",
            gpuIndex, raw->id, raw->request.model, raw->tokens.size());
    };
    const uint64_t jobId=job->id;
    AcceleratorQueue *target=&queue;
    generation->onFinish=[target, jobId, executing, model, &runtime](ErrorCode result)
    {
        if(executing->exchange(false))
            runtime.executionFinished(model);
        // under the lock: once it is released, shutdown() may free the queue
        std::lock_guard<std::mutex> lock(target->mutex);
        target->ended.emplace_back(jobId, result);
        target->cv.notify_all();
    };

    {
        std::lock_guard<std::mutex> lock(queue.mutex);
        queue.handed.push_back(HandedJob{job, generation, job->modelInfo});
        updateQueuePositions(queue);
    }

    code=engine->submit(generation);
    if(code!=ErrorCode::Success)
    {
        {
            std::lock_guard<std::mutex> lock(queue.mutex);
            queue.handed.pop_back();
        }
        job->errorDetail=generation->errorDetail;
        generation.reset();
        finishJob(job, code);
    }
}

void InferenceScheduler::completeHanded(AcceleratorQueue &queue, uint64_t jobId, ErrorCode code)
{
    HandedJob handed;
    {
        std::lock_guard<std::mutex> lock(queue.mutex);
        std::vector<HandedJob>::iterator it=std::find_if(queue.handed.begin(), queue.handed.end(),
            [jobId](const HandedJob &candidate) { return candidate.job->id==jobId; });
        if(it==queue.handed.end())
            return;
        handed=std::move(*it);
        queue.handed.erase(it);
        updateQueuePositions(queue);
    }
    std::shared_ptr<InferenceJob> job=handed.job;
    LlamaGeneration &generation=*handed.generation;

    const std::string variant=job->modelLease->resources().variant;
    StorageManager::instance().recordUsage(job->request.model, variant);

    auto endTime=std::chrono::steady_clock::now();
    if(job->inferenceStartTime==std::chrono::steady_clock::time_point())
        job->inferenceStartTime=endTime; // it ended before it got a slot

    int completionTokens=generation.completionTokens();
    job->promptTokens=generation.promptCells;
    job->cachedPromptTokens=generation.cachedCells;
    job->promptTimeMs=generation.promptTimeMs;
    job->generationTimeMs=generation.generationTimeMs;
    job->draftTokens=generation.draftTokens;
    job->draftAcceptedTokens=generation.acceptedTokens;
    job->completionTokens.store(completionTokens);

    if(code!=ErrorCode::Success)
    {
        if(job->errorDetail.empty())
            job->errorDetail=generation.errorDetail;
    }
    else
    {
        generation.complete(code);
        job->finishReason=generation.finishReason();
        job->reply=job->request.max_tokens==0?ChatParseResult{}:
            (job->chatSession?job->chatSession->result():Llama::rawReply(job->resultText, handed.modelInfo));
        if(!job->reply.toolCalls.empty())
            job->finishReason="tool_calls";
    }

    double totalTimeMs=std::chrono::duration<double, std::milli>(
        endTime-job->inferenceStartTime).count();

    // Drop the scheduler's sampler/parser ownership before its job lease.
    // An engine-local reference, if any, carries its own protecting owner.
    handed.generation.reset();
    finishJob(job, code);

    // Record telemetry
    if(code==ErrorCode::Success)
    {
        spdlog::info("[scheduler:accel:{}] job {} complete: prompt={} ({} cached, {:.1f}ms), gen={} ({:.1f}ms), total={:.1f}ms",
            queue.gpuIndex, job->id, job->promptTokens, job->cachedPromptTokens, job->promptTimeMs,
            completionTokens, job->generationTimeMs, totalTimeMs);

        InferenceStats stats;
        stats.jobId=job->id;
        stats.cancelled=false;
        stats.model=job->request.model;
        stats.variant=variant;
        stats.promptTokens=job->promptTokens;
        stats.cachedPromptTokens=job->cachedPromptTokens;
        stats.completionTokens=completionTokens;
        stats.totalTimeMs=totalTimeMs;
        stats.promptTimeMs=job->promptTimeMs;
        stats.generationTimeMs=job->generationTimeMs;
        stats.draftTokens=job->draftTokens;
        stats.draftAcceptedTokens=job->draftAcceptedTokens;
        stats.latencyMs=std::chrono::duration<double, std::milli>(job->inferenceStartTime-job->submitTime).count();
        stats.tokensPerSecond=totalTimeMs>0.0?(completionTokens/(totalTimeMs/1000.0)):0.0;
        stats.promptTokensPerSecond=InferenceStats::promptRate(job->promptTokens, job->cachedPromptTokens, job->promptTimeMs);
        stats.generationTokensPerSecond=job->generationTimeMs>0.0?(completionTokens/(job->generationTimeMs/1000.0)):0.0;
        stats.timestamp=std::chrono::system_clock::now();
        TelemetryCollector::instance().recordInference(stats);
    }
    else if(code==ErrorCode::Cancelled)
    {
        spdlog::info("[scheduler:accel:{}] job {} cancelled after {} gen tokens ({:.1f}ms)",
            queue.gpuIndex, job->id, completionTokens, totalTimeMs);

        InferenceStats stats;
        stats.jobId=job->id;
        stats.cancelled=true;
        stats.model=job->request.model;
        stats.variant=variant;
        stats.promptTokens=job->promptTokens;
        stats.cachedPromptTokens=job->cachedPromptTokens;
        stats.completionTokens=completionTokens;
        stats.totalTimeMs=totalTimeMs;
        stats.promptTimeMs=job->promptTimeMs;
        stats.generationTimeMs=job->generationTimeMs;
        stats.draftTokens=job->draftTokens;
        stats.draftAcceptedTokens=job->draftAcceptedTokens;
        stats.latencyMs=std::chrono::duration<double, std::milli>(job->inferenceStartTime-job->submitTime).count();
        stats.tokensPerSecond=0.0;
        stats.promptTokensPerSecond=0.0;
        stats.generationTokensPerSecond=0.0;
        stats.timestamp=std::chrono::system_clock::now();
        TelemetryCollector::instance().recordInference(stats);
    }
    else
    {
        spdlog::error("[scheduler:accel:{}] job {} failed (error={})",
            queue.gpuIndex, job->id, static_cast<int>(code));
    }
}

// ── Accelerator Selection ─────────────────────────────────────

AcceleratorQueue &InferenceScheduler::selectAccelerator(const InferenceJob &job)
{
    // For now, select the accelerator with the shortest queue.
    // Future: match by model's GPU affinity / loaded state.
    AcceleratorQueue *best=m_accelerators[0].get();
    int bestDepth=std::numeric_limits<int>::max();

    for(auto &q:m_accelerators)
    {
        std::lock_guard<std::mutex> lock(q->mutex);
        int depth=static_cast<int>(q->jobs.size()+q->handed.size());
        if(depth<bestDepth)
        {
            bestDepth=depth;
            best=q.get();
        }
    }

    return *best;
}

} // namespace arbiterAI
