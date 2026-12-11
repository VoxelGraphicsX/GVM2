#include "GpuGraphExecution.hpp"
#include "TaskRuntimeState.hpp"
#include "PassSchedule.hpp"
#include <EASTL/algorithm.h>
#include <EASTL/utility.h>
#include <GVMRHI/GVMAssert.hpp>

namespace GVM::Core::Private
{
    /// Retains TaskRuntimeState callback-drain lifetime until an asynchronous GPU batch completion closure is destroyed.
    /// Ensures the completion bridge or backend handler drops its GpuGraphExecution reference before host TaskRuntime teardown completes.
    class GpuGraphExecution::BatchCompletionCallback final
    {
    public:
        /// Acquires one runtime callback-drain reference before binding the target execution and batch index.
        BatchCompletionCallback(
            eastl::shared_ptr<TaskRuntimeState> runtime,
            eastl::shared_ptr<GpuGraphExecution> execution,
            uint32_t batchIndex) noexcept
            : mRuntime(eastl::move(runtime))
            , mExecution(eastl::move(execution))
            , mBatchIndex(batchIndex)
        {
            if (mRuntime != nullptr)
            {
                mRuntime->beginCallbackDrain();
            }
        }

        /// Transfers ownership of the active runtime callback-drain reference without incrementing the count.
        BatchCompletionCallback(BatchCompletionCallback &&other) noexcept
            : mRuntime(eastl::move(other.mRuntime))
            , mExecution(eastl::move(other.mExecution))
            , mBatchIndex(other.mBatchIndex)
        {
            other.mRuntime.reset();
        }

        /// Duplicates the callback closure while acquiring an independent runtime callback-drain reference.
        BatchCompletionCallback(const BatchCompletionCallback &other) noexcept
            : mRuntime(other.mRuntime)
            , mExecution(other.mExecution)
            , mBatchIndex(other.mBatchIndex)
        {
            if (mRuntime != nullptr)
            {
                mRuntime->beginCallbackDrain();
            }
        }

        BatchCompletionCallback &operator=(const BatchCompletionCallback &) = delete;
        BatchCompletionCallback &operator=(BatchCompletionCallback &&) = delete;

        /// Drops the GpuGraphExecution reference strictly before releasing the runtime callback-drain guard.
        ~BatchCompletionCallback()
        {
            mExecution.reset();
            if (mRuntime != nullptr)
            {
                mRuntime->endCallbackDrain();
            }
        }

        /// Delivers batch completion to the retained GPU launch group.
        void operator()() const noexcept
        {
            if (mExecution)
            {
                mExecution->onBatchCompleted(mBatchIndex);
            }
        }

    private:
        eastl::shared_ptr<TaskRuntimeState> mRuntime;
        eastl::shared_ptr<GpuGraphExecution> mExecution;
        uint32_t mBatchIndex = 0;
    };

    /// Retains TaskRuntimeState callback-drain lifetime until a scheduled GPU recording lane task exits and drops mExecution.
    class GpuGraphExecution::RecordingLaneCallback final
    {
    public:
        /// Acquires one runtime callback-drain reference before binding the target execution.
        RecordingLaneCallback(
            eastl::shared_ptr<TaskRuntimeState> runtime,
            eastl::shared_ptr<GpuGraphExecution> execution) noexcept
            : mRuntime(eastl::move(runtime))
            , mExecution(eastl::move(execution))
        {
            if (mRuntime != nullptr)
            {
                mRuntime->beginCallbackDrain();
            }
        }

        /// Transfers ownership of the active runtime callback-drain reference without incrementing the count.
        RecordingLaneCallback(RecordingLaneCallback &&other) noexcept
            : mRuntime(eastl::move(other.mRuntime))
            , mExecution(eastl::move(other.mExecution))
        {
            other.mRuntime.reset();
        }

        RecordingLaneCallback(const RecordingLaneCallback &) = delete;
        RecordingLaneCallback &operator=(const RecordingLaneCallback &) = delete;
        RecordingLaneCallback &operator=(RecordingLaneCallback &&) = delete;

        /// Drops mExecution (and its GraphDevice ref) strictly before releasing the runtime callback-drain guard.
        ~RecordingLaneCallback()
        {
            mExecution.reset();
            if (mRuntime != nullptr)
            {
                mRuntime->endCallbackDrain();
            }
        }

        /// Runs the bound GPU pass recording lane.
        void operator()() const noexcept
        {
            if (mExecution)
            {
                mExecution->record();
            }
        }

    private:
        eastl::shared_ptr<TaskRuntimeState> mRuntime;
        eastl::shared_ptr<GpuGraphExecution> mExecution;
    };

    GpuGraphExecution::GpuGraphExecution(eastl::shared_ptr<TaskRuntimeState> runtime, eastl::vector<RenderNodeFragment> fragments,
        eastl::function<void(uint32_t)> progress, eastl::function<void(ExecutionStatus, const char *)> completion)
        : mRuntime(eastl::move(runtime)), mDevice(mRuntime->gpuDevice()), mProgress(eastl::move(progress)), mCompletion(eastl::move(completion))
    {
        for (auto &fragment : fragments)
        {
            for (auto &pass : fragment.passes)
            {
                mPasses.push_back(eastl::move(pass));
            }
        }
        GVM_REQUIRE(mPasses.size() <= mRuntime->maximumPasses(), "GPU graph exceeds the runtime pass budget.");
        if (auto *profiler = mRuntime->passWeightProfiler())
        {
            profiler->applyLearnedWeights(mPasses);
        }
        PassSchedule schedule(mPasses);
        const auto queues = mDevice->candidates();
        const uint32_t effectiveBatchLimit = eastl::max(1u, mRuntime->maximumPassesPerBatch());
        eastl::vector<uint32_t> initialAvailable(3, 0);
        for (uint32_t q = 0; q < 3; ++q)
        {
            initialAvailable[q] = mDevice->queueLoad(q) * kDefaultPassWeight;
        }
        mBatches = schedule.place(mPasses, effectiveBatchLimit, queues, initialAvailable);
        for (const auto &batch : mBatches)
        {
            mPassQueues.resize(batch.end, batch.queue);
        }
        eastl::vector<GraphPass> ordered;
        ordered.reserve(mPasses.size());
        for (uint32_t index : schedule.order())
        {
            ordered.push_back(eastl::move(mPasses[index]));
        }
        mPasses = eastl::move(ordered);

        const size_t batchCount = mBatches.size();
        mBatchStates.resize(batchCount);
        for (uint32_t b = 0; b < batchCount; ++b)
        {
            const uint32_t queueIndex = mBatches[b].queue;
            if (queueIndex < mQueueBatches.size())
            {
                mQueueBatches[queueIndex].push_back(b);
            }
            const uint32_t begin = batchPassBegin(b);
            for (uint32_t p = begin; p < mBatches[b].end; ++p)
            {
                if (mPasses[p].completionNode != UINT32_MAX)
                {
                    mBatchStates[b].hasCompletionNode = true;
                }
            }
            auto addDep = [&](uint32_t dep)
            {
                if (dep == UINT32_MAX)
                {
                    return;
                }
                auto &dependents = mBatchStates[dep].dependents;
                if (eastl::find(dependents.begin(), dependents.end(), b) == dependents.end())
                {
                    dependents.push_back(b);
                    ++mBatchStates[b].pendingDeps;
                }
            };
            addDep(mBatches[b].previousOnQueue);
            for (uint32_t waitBatch : mBatches[b].waits)
            {
                addDep(waitBatch);
            }
        }
        if (auto *profiler = mRuntime->passWeightProfiler())
        {
            mProfileSession = profiler->beginSession(mPasses, mPassQueues);
        }
        for (size_t b = 0; b < mBatches.size(); ++b)
        {
            mDevice->retainQueueLoad(mBatches[b].queue);
            mBatchStates[b].loadRetained = true;
        }
    }

    uint32_t GpuGraphExecution::batchPassBegin(uint32_t batchIndex) const noexcept
    {
        return batchIndex == 0u ? 0u : mBatches[batchIndex - 1u].end;
    }

    bool GpuGraphExecution::awaitBatchSubmission(
        uint32_t batchIndex, uint32_t queueIndex, const RHI::Submission &submission) noexcept
    {
        mDevice->awaitSubmission(queueIndex, submission, BatchCompletionCallback(mRuntime, shared_from_this(), batchIndex));
        return true;
    }

    void GpuGraphExecution::releaseAllRetainedQueueLoads() noexcept
    {
        for (size_t b = 0u; b < mBatches.size(); ++b)
        {
            if (b < mBatchStates.size() && mBatchStates[b].loadRetained)
            {
                mBatchStates[b].loadRetained = false;
                mDevice->releaseQueueLoad(mBatches[b].queue);
            }
        }
    }

    GpuGraphExecution::~GpuGraphExecution()
    {
        for (auto &state : mBatchStates)
        {
            state.encoders.clear();
        }
        if (mProfileSession.active())
        {
            if (auto *profiler = mRuntime->passWeightProfiler())
            {
                profiler->cancelSession(eastl::move(mProfileSession));
            }
        }
        releaseAllRetainedQueueLoads();
    }

    void GpuGraphExecution::admitLookaheadForQueueLocked(uint32_t queueIndex) noexcept
    {
        if (queueIndex >= mQueueBatches.size())
        {
            return;
        }
        const uint32_t maxLookahead = eastl::max<uint32_t>(1u, mLanes);
        const auto &queueBatches = mQueueBatches[queueIndex];
        while (mQueueAdmitCursor[queueIndex] < queueBatches.size())
        {
            const uint32_t batchIndex = queueBatches[mQueueAdmitCursor[queueIndex]];
            auto &state = mBatchStates[batchIndex];
            if (state.pendingDeps != 0u && mQueueUnsubmittedAdmitted[queueIndex] >= maxLookahead)
            {
                break;
            }
            ++mQueueAdmitCursor[queueIndex];
            if (state.recordingAdmitted)
            {
                continue;
            }
            state.recordingAdmitted = true;
            ++mQueueUnsubmittedAdmitted[queueIndex];
            mUnclaimedReadySlices += state.sliceCount;
            if (state.pendingDeps == 0u)
            {
                mRecordReadyBatches.push_back(batchIndex);
            }
            else
            {
                mLookaheadBatches.push_back(batchIndex);
            }
        }
    }

    uint32_t GpuGraphExecution::initializeBatchSlicesLocked(uint32_t lanes) noexcept
    {
        mLanes = lanes;
        for (uint32_t batchIndex = 0u; batchIndex < mBatches.size(); ++batchIndex)
        {
            const uint32_t begin = batchPassBegin(batchIndex);
            const uint32_t passCount = mBatches[batchIndex].end - begin;
            const uint32_t sliceCount = eastl::min(passCount, lanes);
            auto &state = mBatchStates[batchIndex];
            state.sliceCount = sliceCount;
            state.remainingSlices = sliceCount;
            state.encoders.resize(sliceCount);
        }
        for (uint32_t queueIndex = 0u; queueIndex < mQueueBatches.size(); ++queueIndex)
        {
            admitLookaheadForQueueLocked(queueIndex);
        }
        const uint32_t initialLanes = eastl::min(mLanes, mUnclaimedReadySlices);
        mRecording = initialLanes;
        return initialLanes;
    }

    void GpuGraphExecution::start() noexcept
    {
        uint32_t lanes = eastl::min(mRuntime->maximumInFlight(), static_cast<uint32_t>(mPasses.size()));
        for (const auto &pass : mPasses)
        {
            if (!pass.resources.complete)
            {
                lanes = 1u;
                break;
            }
        }

        uint32_t initialLanes = 0u;
        bool alreadyStopping = false;
        {
            std::lock_guard lock(mMutex);
            mStarted = true;
            alreadyStopping = mStopping.load(eastl::memory_order_acquire);
            if (!alreadyStopping && lanes > 0u)
            {
                initialLanes = initializeBatchSlicesLocked(lanes);
            }
            else
            {
                mLanes = 0u;
                mRecording = 0u;
            }
        }
        if (alreadyStopping || lanes == 0u || initialLanes == 0u)
        {
            tryFinish();
            return;
        }
        scheduleRecordingLanes(initialLanes);
    }

    void GpuGraphExecution::handleRecordingRejection(uint32_t rejectedCount) noexcept
    {
        fail(ExecutionStatus::Failed, "Task executor rejected GPU pass recording.");
        {
            std::lock_guard lock(mMutex);
            mRecording -= rejectedCount;
        }
        tryFinish();
    }

    void GpuGraphExecution::scheduleRecordingLanes(uint32_t count) noexcept
    {
        if (count == 1u)
        {
            ExecutorTask task(RecordingLaneCallback(mRuntime, shared_from_this()));
            if (mRuntime->schedule(eastl::move(task)) != ScheduleResult::Accepted)
            {
                handleRecordingRejection(1u);
            }
            return;
        }
        eastl::vector<ExecutorTask> tasks;
        tasks.reserve(count);
        auto self = shared_from_this();
        for (uint32_t index = 0u; index < count; ++index)
        {
            tasks.emplace_back(RecordingLaneCallback(mRuntime, self));
        }
        const size_t accepted = mRuntime->scheduleBatch(tasks.data(), tasks.size());
        if (accepted < tasks.size())
        {
            handleRecordingRejection(static_cast<uint32_t>(tasks.size() - accepted));
        }
    }

    void GpuGraphExecution::cancel() noexcept
    {
        mStopping.store(true, eastl::memory_order_release);
        bool shouldTryFinish = false;
        {
            std::lock_guard lock(mMutex);
            shouldTryFinish = mStarted;
        }
        if (shouldTryFinish)
        {
            tryFinish();
        }
    }

    void GpuGraphExecution::fail(ExecutionStatus status, const char *diagnostic) noexcept
    {
        {
            std::lock_guard lock(mMutex);
            if (mFailureStatus == ExecutionStatus::Succeeded)
            {
                mFailureStatus = status;
                mFailureDiagnostic = diagnostic != nullptr ? diagnostic : "";
            }
        }
        mStopping.store(true, eastl::memory_order_release);
    }

    bool GpuGraphExecution::claimSliceFromQueueLocked(
        eastl::deque<uint32_t> &queue, uint32_t &outBatchIndex, uint32_t &outSliceIndex) noexcept
    {
        if (queue.empty())
        {
            return false;
        }
        const uint32_t batchIndex = queue.front();
        queue.pop_front();
        auto &state = mBatchStates[batchIndex];
        const uint32_t sliceIndex = state.nextSlice++;
        --mUnclaimedReadySlices;
        if (state.nextSlice < state.sliceCount)
        {
            queue.push_back(batchIndex);
        }
        outBatchIndex = batchIndex;
        outSliceIndex = sliceIndex;
        return true;
    }

    bool GpuGraphExecution::tryClaimSliceLocked(uint32_t &outBatchIndex, uint32_t &outSliceIndex) noexcept
    {
        if (mStopping.load(eastl::memory_order_acquire))
        {
            return false;
        }
        if (claimSliceFromQueueLocked(mRecordReadyBatches, outBatchIndex, outSliceIndex))
        {
            return true;
        }
        return claimSliceFromQueueLocked(mLookaheadBatches, outBatchIndex, outSliceIndex);
    }

    void GpuGraphExecution::record() noexcept
    {
        for (;;)
        {
            uint32_t batchIndex = UINT32_MAX;
            uint32_t sliceIndex = 0u;
            {
                std::lock_guard lock(mMutex);
                if (!tryClaimSliceLocked(batchIndex, sliceIndex))
                {
                    --mRecording;
                    break;
                }
            }
            const uint32_t batchBegin = batchPassBegin(batchIndex);
            const uint32_t batchEnd = mBatches[batchIndex].end;
            const uint32_t passCount = batchEnd - batchBegin;
            const uint32_t sliceCount = mBatchStates[batchIndex].sliceCount;
            const uint32_t base = passCount / sliceCount;
            const uint32_t rem = passCount % sliceCount;
            const uint32_t sliceBegin = batchBegin + sliceIndex * base + eastl::min(sliceIndex, rem);
            const uint32_t sliceEnd = sliceBegin + base + (sliceIndex < rem ? 1u : 0u);

            auto encoder = mDevice->queue(mBatches[batchIndex].queue)->createCommandEncoder();
            bool stopped = false;
            for (uint32_t p = sliceBegin; p < sliceEnd; ++p)
            {
                if (mStopping.load(eastl::memory_order_acquire))
                {
                    stopped = true;
                    break;
                }
                mPasses[p].record(encoder, mProfileSession.timestampWritesFor(p));
            }
            if (stopped)
            {
                continue;
            }
            encoder->end();

            bool submitNow = false;
            {
                std::lock_guard lock(mMutex);
                if (!mStopping.load(eastl::memory_order_acquire))
                {
                    auto &state = mBatchStates[batchIndex];
                    state.encoders[sliceIndex] = eastl::move(encoder);
                    if (--state.remainingSlices == 0u && state.pendingDeps == 0u)
                    {
                        mReadyBatches.push_back(batchIndex);
                        submitNow = true;
                    }
                }
            }
            if (submitNow)
            {
                submitReadyBatches();
            }
        }
        tryFinish();
    }

    bool GpuGraphExecution::popNextSubmitBatchLocked(
        uint32_t &outBatchIndex,
        eastl::vector<RHI::CommandEncoder> &outEncoders,
        eastl::vector<RHI::Submission> &outWaits) noexcept
    {
        if (mReadyBatches.empty() || mStopping.load(eastl::memory_order_acquire))
        {
            return false;
        }
        outBatchIndex = mReadyBatches.back();
        mReadyBatches.pop_back();
        ++mInFlightSubmits;
        outEncoders = eastl::move(mBatchStates[outBatchIndex].encoders);
        const uint32_t begin = batchPassBegin(outBatchIndex);
        for (uint32_t predecessor : mBatches[outBatchIndex].waits)
        {
            outWaits.push_back(*mBatchStates[predecessor].submission);
        }
        for (uint32_t p = begin; p < mBatches[outBatchIndex].end; ++p)
        {
            for (const auto &externalWait : mPasses[p].externalWaits)
            {
                if (externalWait.isValid() && eastl::find(outWaits.begin(), outWaits.end(), externalWait) == outWaits.end())
                {
                    outWaits.push_back(externalWait);
                }
            }
        }
        return true;
    }

    bool GpuGraphExecution::recordBatchSubmissionLocked(uint32_t batchIndex, RHI::Submission submission) noexcept
    {
        auto &state = mBatchStates[batchIndex];
        state.submission = eastl::move(submission);
        state.submitted = true;
        ++mSubmittedBatches;
        const uint32_t queueIndex = mBatches[batchIndex].queue;
        if (queueIndex < mQueueUnsubmittedAdmitted.size() && mQueueUnsubmittedAdmitted[queueIndex] > 0u)
        {
            --mQueueUnsubmittedAdmitted[queueIndex];
        }
        const bool stopping = mStopping.load(eastl::memory_order_acquire);
        const bool trackCompletion = state.hasCompletionNode || state.dependents.empty() || stopping;
        if (trackCompletion)
        {
            state.awaitAttempted = true;
            state.completionTracked = true;
            ++mPendingCompletions;
        }
        if (!stopping)
        {
            for (uint32_t dep : state.dependents)
            {
                auto &depState = mBatchStates[dep];
                if (--depState.pendingDeps == 0u)
                {
                    if (depState.remainingSlices == 0u)
                    {
                        mReadyBatches.push_back(dep);
                    }
                    else if (depState.recordingAdmitted && depState.nextSlice < depState.sliceCount)
                    {
                        const auto lookaheadIt = eastl::find(mLookaheadBatches.begin(), mLookaheadBatches.end(), dep);
                        if (lookaheadIt != mLookaheadBatches.end())
                        {
                            mLookaheadBatches.erase(lookaheadIt);
                            mRecordReadyBatches.push_back(dep);
                        }
                    }
                    else if (!depState.recordingAdmitted)
                    {
                        admitLookaheadForQueueLocked(mBatches[dep].queue);
                    }
                }
            }
            admitLookaheadForQueueLocked(queueIndex);
        }
        return trackCompletion;
    }

    void GpuGraphExecution::submitReadyBatches() noexcept
    {
        for (;;)
        {
            uint32_t batchIndex = UINT32_MAX;
            eastl::vector<RHI::CommandEncoder> encoders;
            eastl::vector<RHI::Submission> waits;
            {
                std::lock_guard lock(mMutex);
                if (!popNextSubmitBatchLocked(batchIndex, encoders, waits))
                {
                    break;
                }
            }

            const uint32_t queueIndex = mBatches[batchIndex].queue;
            const uint32_t batchBeginPass = batchPassBegin(batchIndex);
            const uint32_t batchEndPass = mBatches[batchIndex].end;
            if (mProfileSession.hasBatchQueries(batchBeginPass, batchEndPass))
            {
                auto resolveEncoder = mDevice->queue(queueIndex)->createCommandEncoder();
                mProfileSession.encodeBatchResolve(queueIndex, batchBeginPass, batchEndPass, resolveEncoder);
                resolveEncoder->end();
                encoders.push_back(eastl::move(resolveEncoder));
            }
            RHI::Submission submission;
            {
                auto lock = mDevice->lockQueue(queueIndex);
                submission = mDevice->queue(queueIndex)->submit(encoders, waits);
            }
            encoders.clear();

            RHI::Submission callbackSub = submission;
            bool trackCompletion = false;
            {
                std::lock_guard lock(mMutex);
                trackCompletion = recordBatchSubmissionLocked(batchIndex, eastl::move(submission));
            }
            const bool registered = trackCompletion && awaitBatchSubmission(batchIndex, queueIndex, callbackSub);
            uint32_t wakeLanes = 0u;
            {
                std::lock_guard lock(mMutex);
                if (trackCompletion && !registered)
                {
                    mBatchStates[batchIndex].completionTracked = false;
                    --mPendingCompletions;
                }
                --mInFlightSubmits;
                if (!mStopping.load(eastl::memory_order_acquire) && mRecording < mLanes)
                {
                    const uint32_t neededForOtherLanes = mReadyBatches.empty()
                        ? (mUnclaimedReadySlices > 1u ? mUnclaimedReadySlices - 1u : 0u)
                        : mUnclaimedReadySlices;
                    if (neededForOtherLanes > 0u)
                    {
                        wakeLanes = eastl::min(mLanes - mRecording, neededForOtherLanes);
                        mRecording += wakeLanes;
                    }
                }
            }
            if (wakeLanes > 0u)
            {
                scheduleRecordingLanes(wakeLanes);
            }
        }
    }

    void GpuGraphExecution::onBatchCompleted(uint32_t batch) noexcept
    {
        const bool batchCompleted = !mBatchStates[batch].submission || mBatchStates[batch].submission->isComplete();
        GVM_REQUIRE(batchCompleted, "GPU batch completion callback fired before submission completed.");
        if (!mStopping.load(eastl::memory_order_acquire))
        {
            const uint32_t begin = batchPassBegin(batch);
            for (uint32_t index = begin; index < mBatches[batch].end; ++index)
            {
                if (mPasses[index].completionNode != UINT32_MAX)
                {
                    mProgress(mPasses[index].completionNode);
                }
            }
        }
        {
            std::lock_guard lock(mMutex);
            eastl::vector<uint32_t> releaseStack;
            releaseStack.push_back(batch);
            while (!releaseStack.empty())
            {
                const uint32_t b = releaseStack.back();
                releaseStack.pop_back();
                if (b >= mBatchStates.size() || !mBatchStates[b].loadRetained)
                {
                    continue;
                }
                mBatchStates[b].loadRetained = false;
                mDevice->releaseQueueLoad(mBatches[b].queue);
                const uint32_t prevOnQueue = mBatches[b].previousOnQueue;
                if (prevOnQueue != UINT32_MAX && mBatchStates[prevOnQueue].loadRetained)
                {
                    releaseStack.push_back(prevOnQueue);
                }
                for (uint32_t pred : mBatches[b].waits)
                {
                    if (pred != UINT32_MAX && mBatchStates[pred].loadRetained)
                    {
                        releaseStack.push_back(pred);
                    }
                }
            }
            --mPendingCompletions;
        }
        tryFinish();
    }

    void GpuGraphExecution::collectUncoveredFrontierBatchesLocked(
        eastl::vector<eastl::pair<uint32_t, RHI::Submission>> &outFrontier) noexcept
    {
        for (uint32_t b = 0; b < mBatches.size(); ++b)
        {
            auto &state = mBatchStates[b];
            if (!state.submitted || state.completionTracked || state.awaitAttempted)
            {
                continue;
            }
            bool coveredBySubmittedDependent = false;
            for (uint32_t dep : state.dependents)
            {
                if (mBatchStates[dep].submitted)
                {
                    coveredBySubmittedDependent = true;
                    break;
                }
            }
            if (!coveredBySubmittedDependent && state.submission)
            {
                state.awaitAttempted = true;
                state.completionTracked = true;
                ++mPendingCompletions;
                outFrontier.emplace_back(b, *state.submission);
            }
        }
    }

    void GpuGraphExecution::awaitFrontierBatches(
        const eastl::vector<eastl::pair<uint32_t, RHI::Submission>> &frontierBatches) noexcept
    {
        uint32_t failedRegistrations = 0u;
        for (const auto &entry : frontierBatches)
        {
            const uint32_t batchIndex = entry.first;
            if (!awaitBatchSubmission(batchIndex, mBatches[batchIndex].queue, entry.second))
            {
                std::lock_guard lock(mMutex);
                mBatchStates[batchIndex].completionTracked = false;
                --mPendingCompletions;
                ++failedRegistrations;
            }
        }
        if (failedRegistrations > 0)
        {
            tryFinish();
        }
    }

    void GpuGraphExecution::tryFinish() noexcept
    {
        eastl::vector<eastl::vector<RHI::CommandEncoder>> abandonedEncoders;
        eastl::vector<eastl::pair<uint32_t, RHI::Submission>> frontierBatches;
        eastl::function<void(ExecutionStatus, const char *)> completion;
        ExecutionStatus failureStatus = ExecutionStatus::Succeeded;
        const char *failureDiagnostic = "";
        PassProfileSession finishedProfileSession;
        bool canHarvestProfile = false;
        {
            std::lock_guard lock(mMutex);
            if (mRecording == 0u && mInFlightSubmits == 0u &&
                (mStopping.load(eastl::memory_order_acquire) || mSubmittedBatches == mBatches.size()))
            {
                for (auto &state : mBatchStates)
                {
                    if (!state.encoders.empty())
                    {
                        abandonedEncoders.push_back(eastl::move(state.encoders));
                    }
                }
            }
            const bool readyToFinalize = mStarted && !mCompletionCalled &&
                mRecording == 0u && mInFlightSubmits == 0u && mPendingCompletions == 0u &&
                (mStopping.load(eastl::memory_order_acquire) || mSubmittedBatches == mBatches.size());
            if (readyToFinalize)
            {
                collectUncoveredFrontierBatchesLocked(frontierBatches);
                if (frontierBatches.empty())
                {
                    if (mFailureStatus == ExecutionStatus::Succeeded)
                    {
                        for (uint32_t b = 0u; b < mBatchStates.size(); ++b)
                        {
                            auto &state = mBatchStates[b];
                            if (state.submitted && !state.completionTracked && state.submission && !state.submission->isComplete())
                            {
                                state.awaitAttempted = true;
                                state.completionTracked = true;
                                ++mPendingCompletions;
                                frontierBatches.emplace_back(b, *state.submission);
                            }
                        }
                    }
                    if (frontierBatches.empty())
                    {
                        releaseAllRetainedQueueLoads();
                        mCompletionCalled = true;
                        failureStatus = mFailureStatus;
                        failureDiagnostic = mFailureDiagnostic;
                        canHarvestProfile = mFailureStatus == ExecutionStatus::Succeeded &&
                            !mStopping.load(eastl::memory_order_acquire) &&
                            mSubmittedBatches == mBatches.size();
                        finishedProfileSession = eastl::move(mProfileSession);
                        completion = eastl::move(mCompletion);
                    }
                }
            }
        }
        abandonedEncoders.clear();
        if (!frontierBatches.empty())
        {
            awaitFrontierBatches(frontierBatches);
            return;
        }
        if (finishedProfileSession.active())
        {
            if (auto *profiler = mRuntime->passWeightProfiler())
            {
                if (canHarvestProfile)
                {
                    profiler->harvestSession(eastl::move(finishedProfileSession));
                }
                else
                {
                    profiler->cancelSession(eastl::move(finishedProfileSession));
                }
            }
        }
        if (completion)
        {
            completion(failureStatus, failureDiagnostic);
        }
    }
}
