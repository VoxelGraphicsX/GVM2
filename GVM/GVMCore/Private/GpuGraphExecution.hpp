#pragma once
#include "GraphPass.hpp"
#include "GraphDevice.hpp"
#include "PassSchedule.hpp"
#include "PassWeightProfiler.hpp"
#include "../Public/Execution.hpp"
#include <EASTL/atomic.h>
#include <EASTL/deque.h>
#include <EASTL/optional.h>
#include <array>
#include <mutex>

namespace GVM::Core::Private
{
    class TaskRuntimeState;
    /// Records one expanded GPU launch group on the injected executor and submits bounded ordered batches.
    class GpuGraphExecution final : public eastl::enable_shared_from_this<GpuGraphExecution>
    {
    public:
        /// Takes ownership of immutable pass captures before any recording callback is scheduled.
        GpuGraphExecution(eastl::shared_ptr<TaskRuntimeState> runtime, eastl::vector<RenderNodeFragment> fragments,
            eastl::function<void(uint32_t)> progress,
            eastl::function<void(ExecutionStatus, const char *)> completion);
        /// Releases any retained per-queue load counters on destruction.
        ~GpuGraphExecution();
        /// Starts a bounded number of recording lanes on the runtime's existing executor.
        void start() noexcept;
        /// Stops unstarted recordings and submissions while retaining already accepted GPU work.
        void cancel() noexcept;
    private:
        class BatchCompletionCallback;
        class RecordingLaneCallback;

        /// Aggregates per-batch recording, dependency, submission, and completion tracking into one cache-friendly record.
        struct BatchRuntimeState
        {
            uint32_t sliceCount = 0u;
            uint32_t nextSlice = 0u;
            uint32_t remainingSlices = 0u;
            uint32_t pendingDeps = 0u;
            eastl::vector<RHI::CommandEncoder> encoders;
            eastl::vector<uint32_t> dependents;
            eastl::optional<RHI::Submission> submission;
            bool recordingAdmitted = false;
            bool hasCompletionNode = false;
            bool completionTracked = false;
            bool awaitAttempted = false;
            bool submitted = false;
            bool loadRetained = false;
        };

        /// Returns the first pass index belonging to batchIndex.
        uint32_t batchPassBegin(uint32_t batchIndex) const noexcept;
        /// Registers a completion callback for submission or waits synchronously on registration failure; returns true if registered.
        bool awaitBatchSubmission(uint32_t batchIndex, uint32_t queueIndex, const RHI::Submission &submission) noexcept;
        /// Releases all retained queue-load counters across mBatches.
        void releaseAllRetainedQueueLoads() noexcept;
        /// Admits unsubmitted batches on queueIndex into recording queues up to the per-queue lookahead bound under mMutex.
        void admitLookaheadForQueueLocked(uint32_t queueIndex) noexcept;
        /// Initializes per-batch recording slices and initial lookahead windows under mMutex; returns the initial lane count.
        uint32_t initializeBatchSlicesLocked(uint32_t lanes) noexcept;
        /// Claims the next slice from queue, prioritizing dependency-ready batches before lookahead batches under mMutex.
        bool claimSliceFromQueueLocked(eastl::deque<uint32_t> &queue, uint32_t &outBatchIndex, uint32_t &outSliceIndex) noexcept;
        /// Claims the next contiguous pass slice from any admitted batch in priority order under mMutex.
        bool tryClaimSliceLocked(uint32_t &outBatchIndex, uint32_t &outSliceIndex) noexcept;
        /// Records an executor rejection for rejectedCount lanes and triggers completion checks.
        void handleRecordingRejection(uint32_t rejectedCount) noexcept;
        /// Schedules additional recording lanes on the runtime executor when work becomes claimable.
        void scheduleRecordingLanes(uint32_t count) noexcept;
        /// Records independent contiguous pass slices without waiting on GPU dependencies.
        void record() noexcept;
        /// Collects waits and encoders for the next submit-ready batch under mMutex; returns false if none ready.
        bool popNextSubmitBatchLocked(
            uint32_t &outBatchIndex,
            eastl::vector<RHI::CommandEncoder> &outEncoders,
            eastl::vector<RHI::Submission> &outWaits) noexcept;
        /// Records a completed submission under mMutex, unblocks dependent batches, and returns whether completion tracking is needed.
        bool recordBatchSubmissionLocked(uint32_t batchIndex, RHI::Submission submission) noexcept;
        /// Submits batches whose slices and predecessors have finished outside mMutex.
        void submitReadyBatches() noexcept;
        /// Handles completion of one tracked batch from GraphDevice::awaitSubmission.
        void onBatchCompleted(uint32_t batch) noexcept;
        /// Collects submitted leaf batches whose completions were not yet tracked under mMutex.
        void collectUncoveredFrontierBatchesLocked(eastl::vector<eastl::pair<uint32_t, RHI::Submission>> &outFrontier) noexcept;
        /// Registers await callbacks for uncovered frontier batches outside mMutex.
        void awaitFrontierBatches(const eastl::vector<eastl::pair<uint32_t, RHI::Submission>> &frontierBatches) noexcept;
        /// Fires the launch group completion callback once all recordings, submits, and GPU completions drain.
        void tryFinish() noexcept;
        /// Stores the first failure status and diagnostic and prevents additional command recording or submission.
        void fail(ExecutionStatus status, const char *diagnostic) noexcept;

        eastl::shared_ptr<TaskRuntimeState> mRuntime;
        eastl::shared_ptr<GraphDevice> mDevice;
        PassProfileSession mProfileSession;
        eastl::vector<GraphPass> mPasses;
        eastl::vector<PassBatch> mBatches;
        eastl::vector<uint32_t> mPassQueues;
        eastl::vector<BatchRuntimeState> mBatchStates;
        std::array<eastl::vector<uint32_t>, 3> mQueueBatches{};
        std::array<uint32_t, 3> mQueueAdmitCursor{};
        std::array<uint32_t, 3> mQueueUnsubmittedAdmitted{};
        eastl::deque<uint32_t> mRecordReadyBatches;
        eastl::deque<uint32_t> mLookaheadBatches;
        eastl::vector<uint32_t> mReadyBatches;
        eastl::function<void(uint32_t)> mProgress;
        eastl::function<void(ExecutionStatus, const char *)> mCompletion;
        std::mutex mMutex;
        ExecutionStatus mFailureStatus = ExecutionStatus::Succeeded;
        const char *mFailureDiagnostic = "";
        eastl::atomic<bool> mStopping{false};
        uint32_t mLanes = 1;
        uint32_t mRecording = 0;
        uint32_t mUnclaimedReadySlices = 0;
        uint32_t mInFlightSubmits = 0;
        uint32_t mPendingCompletions = 0;
        uint32_t mSubmittedBatches = 0;
        bool mStarted = false;
        bool mCompletionCalled = false;
    };
}
