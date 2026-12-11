#pragma once

#include "TaskGraphDefinition.hpp"
#include "GraphPass.hpp"
#include "../Public/Execution.hpp"
#include "../Public/ITaskExecutor.hpp"
#include <EASTL/deque.h>
#include <EASTL/fixed_vector.h>
#include <EASTL/unordered_map.h>
#include <atomic>
#include <condition_variable>
#include <mutex>

namespace GVM::Core::Private
{
    class TaskRuntimeState;
    class GpuGraphExecution;

    /// Owns one execution's immutable plan, result slots and continuation counters.
    class TaskExecutionState final : public eastl::enable_shared_from_this<TaskExecutionState>
    {
    public:
        /// Creates pending state without publishing work to an executor.
        explicit TaskExecutionState(eastl::shared_ptr<TaskRuntimeState> runtime);
        /// Publishes the preparation job after runtime admission; rejection is terminal.
        void start(eastl::function<TaskGraphOutput()> prepare);
        /// Marks a non-admitted execution rejected without calling its builder.
        void reject();
        /// Reads lifecycle state under the execution lock.
        ExecutionStatus status() const;
        /// Returns a bounded original failure message or the terminal rejection reason.
        eastl::string error() const;
        /// Waits for terminal accounting at a host boundary, with an optional finite timeout.
        bool wait(uint64_t timeoutNanoseconds) const;
        /// Requests cancellation without interrupting a callback that has already started.
        void cancel();
        /// Copies a successful result without waiting, rethrowing an original task failure.
        eastl::any result() const;

    private:
        /// Indexes subresource read and write ranges by RHI resource identity for cross-launch-group hazard detection.
        struct LaunchGroupResourceSet
        {
            /// Stores pruned write and read subresource intervals recorded on one RHI resource.
            struct ResourceIntervals
            {
                eastl::vector<PassResourceAccess> writes;
                eastl::vector<PassResourceAccess> reads;
            };

            eastl::unordered_map<const void *, ResourceIntervals> byResource;

            /// Returns true when access has an overlapping RAW, WAR, or WAW hazard with any recorded interval.
            bool conflictsWith(const PassResourceAccess &access) const;
            /// Inserts access while pruning redundant or covered intervals on the same resource.
            void record(const PassResourceAccess &access);
        };

        /// Tracks one active GPU launch group's resource footprint across all nested subgraphs of a root execution.
        struct SharedActiveGpuGroup
        {
            uint64_t globalId = 0;
            LaunchGroupResourceSet resources;
            bool hasOpaque = false;
        };

        /// Shares task/pass/in-flight budgets and cross-subgraph GPU resource hazard tracking across one root execution tree.
        struct ExecutionBudget
        {
            uint32_t maxInFlight = 1;
            std::atomic<uint32_t> taskCount{0};
            std::atomic<uint32_t> passCount{0};
            std::atomic<uint32_t> inFlightTasks{0};
            std::atomic<bool> hasCpuSlotWaiters{false};
            std::mutex coordinatorMutex;
            uint64_t nextGlobalGpuGroupId = 1;
            eastl::vector<SharedActiveGpuGroup> activeGpuGroups;
            eastl::deque<eastl::weak_ptr<TaskExecutionState>> cpuSlotWaiters;
            eastl::vector<eastl::weak_ptr<TaskExecutionState>> gpuHazardWaiters;
        };

        struct ActiveChildExecution
        {
            uint64_t id = 0;
            uint32_t nodeIndex = 0;
            eastl::shared_ptr<TaskExecutionState> execution;
        };

        struct PendingGpuFragment
        {
            uint32_t nodeIndex = 0;
            RenderNodeFragment fragment;
            bool deferred = false;
            bool opaque = false;
        };

        struct ActiveGpuLaunchGroup
        {
            uint64_t id = 0;
            uint64_t globalId = 0;
            eastl::shared_ptr<GpuGraphExecution> execution;
            eastl::vector<uint32_t> deferredNodes;
            eastl::vector<uint8_t> descendants;
        };

        struct PreparedGpuLaunchGroup
        {
            uint64_t id = 0;
            eastl::vector<RenderNodeFragment> fragments;
        };

        /// Carries one completed child subgraph's terminal payload to its parent without recursive stack frames.
        struct ChildCompletionStep
        {
            eastl::shared_ptr<TaskExecutionState> parent;
            uint32_t parentNodeIndex = 0;
            uint64_t childId = 0;
            ExecutionStatus status = ExecutionStatus::Pending;
            eastl::any finalResult;
            const char *diagnostic = "";
        };

        TaskExecutionState(
            eastl::shared_ptr<TaskRuntimeState> runtime,
            eastl::shared_ptr<ExecutionBudget> budget,
            eastl::shared_ptr<TaskExecutionState> parent,
            uint32_t parentNodeIndex,
            uint64_t childId);

        /// Validates and installs a TaskGraphOutput plan while enforcing the shared execution task budget.
        void initializePlan(const TaskGraphOutput &output);
        /// Starts ready work on an initialized child subgraph execution without blocking the parent worker.
        void startChild() noexcept;
        /// Applies one completed child subgraph result to this parent state and reports whether this state became terminal.
        void applyChildCompletionStep(ChildCompletionStep &&step, bool &outTerminal) noexcept;
        /// Cleans up terminal execution state; populates outStep and returns true when a parent must be notified iteratively.
        bool prepareTerminalStep(ChildCompletionStep &outStep) noexcept;
        /// Collects currently active GPU executions and child subgraphs under mMutex for lock-free cancellation.
        void collectActiveHandlesLocked(
            eastl::vector<eastl::shared_ptr<GpuGraphExecution>> &outGpus,
            eastl::vector<eastl::shared_ptr<TaskExecutionState>> &outChildren) const;
        /// Cancels collected GPU executions and iteratively cancels child subgraph trees outside mMutex.
        static void cancelActiveHandles(
            const eastl::vector<eastl::shared_ptr<GpuGraphExecution>> &gpus,
            eastl::vector<eastl::shared_ptr<TaskExecutionState>> children) noexcept;
        /// Cancels this state locally under mMutex and collects direct active GPU groups and child subgraphs.
        void cancelSingleNode(
            eastl::vector<eastl::shared_ptr<GpuGraphExecution>> &outGpus,
            eastl::vector<eastl::shared_ptr<TaskExecutionState>> &outChildren,
            bool &outTerminal) noexcept;
        /// Iteratively cancels a list of child subgraph trees without recursion.
        static void cancelSubgraphTrees(eastl::vector<eastl::shared_ptr<TaskExecutionState>> roots) noexcept;
        /// Reserves up to requested slots from the shared root execution in-flight task budget.
        uint32_t tryAcquireSharedInFlightSlots(uint32_t requested, uint32_t maxInFlight) noexcept;
        /// Registers this state in the shared CPU in-flight waiter queue under coordinatorMutex and re-checks slot availability.
        bool registerWaitingAndCheckInFlightAvailable(uint32_t maxInFlight);
        /// Enqueues this state in the shared CPU in-flight waiter queue while coordinatorMutex is already held.
        void registerCpuBudgetWaiterLocked();
        /// Enqueues this state in the shared GPU hazard waiter list while coordinatorMutex is already held.
        void registerGpuBudgetWaiterLocked();
        /// Releases one shared in-flight task slot and wakes throttled CPU states up to the in-flight budget.
        void releaseSharedInFlightSlotAndWake() noexcept;
        /// Removes one completed global GPU group from the shared budget and wakes GPU-throttled states.
        void releaseSharedGpuGroupAndWake(uint64_t globalId) noexcept;
        /// Dispatches queued CPU slot waiters outside locks until shared in-flight capacity is full or no waiters remain.
        void wakeCpuBudgetWaiters() noexcept;
        /// Drains and dispatches states waiting on shared GPU resource hazards outside locks.
        void wakeGpuBudgetWaiters() noexcept;
        /// Returns true if any active GPU launch group has nodeIndex among its DAG descendants.
        bool hasActiveGpuDescendantLocked(uint32_t nodeIndex) const noexcept;
        /// Returns true if any unsubmitted or in-flight parent GPU fragment reaches nodeIndex.
        bool hasUnfinishedGpuAncestorLocked(uint32_t nodeIndex) const;
        /// Builds an isolated plan, allocates stable slots, and makes dependency-free jobs ready.
        void prepare(eastl::function<TaskGraphOutput()> builder) noexcept;
        /// Claims the next GPU launch group and/or ready CPU node batch under mMutex; clears mDispatching when idle.
        bool claimDispatchStepLocked(
            uint32_t *outIndices,
            bool *outClaimsGpuBuild,
            size_t &outCount,
            PreparedGpuLaunchGroup &outPreparedGroup,
            bool &outLaunchGroup);
        /// Claims up to batchLimit ready CPU node indices under mMutex while enforcing the shared in-flight budget.
        size_t claimReadyNodesLocked(uint32_t *outIndices, bool *outClaimsGpuBuild, size_t batchLimit, bool &outRetryImmediately);
        /// Schedules a claimed batch of ready node evaluations onto the runtime executor.
        void scheduleClaimedNodes(const uint32_t *indices, const bool *claimsGpuBuild, size_t count) noexcept;
        /// Publishes ready jobs up to the admission budget and launches non-conflicting GPU launch groups.
        void dispatchReady() noexcept;
        /// Executes an accepted node outside locks, capturing all user exceptions.
        void evaluate(uint32_t index, bool claimedGpuBuild) noexcept;
        /// Completes one accepted job and publishes its successors exactly once.
        void finish(
            uint32_t index,
            eastl::any value,
            bool deferred = false,
            bool completedGpuBuild = false) noexcept;
        /// Collects non-conflicting pending GPU fragments into an active launch group under mMutex.
        bool tryCollectGpuLaunchGroupLocked(PreparedGpuLaunchGroup &outLaunchGroup, bool eagerReadbackOnly);
        /// Propagates external submission waits from selected fragments to their DAG descendants in the same launch group.
        void propagateExternalWaitsLocked(
            eastl::vector<RenderNodeFragment> &fragments,
            const eastl::fixed_vector<uint32_t, 32, true> &nodeIndices) const;
        /// Marks DAG nodes reachable from rootNode: strict descendants when forward is true, or rootNode and ancestors otherwise.
        void markGraphReachableLocked(uint32_t rootNode, bool forward, eastl::vector<uint8_t> &visited) const;
        /// Records the first non-success status and diagnostic while mMutex is held.
        void recordFailureLocked(ExecutionStatus status, const char *diagnostic) noexcept;
        /// Publishes terminal state when terminal is true, or resumes ready work dispatch otherwise.
        void completeOrDispatch(bool terminal) noexcept;
        /// Compiles and launches one collected GPU launch group outside mMutex.
        void beginGpu(PreparedGpuLaunchGroup launchGroup) noexcept;
        /// Makes one completed readback ready and offloads continuation dispatch onto the runtime executor.
        void gpuValueReady(uint32_t index) noexcept;
        /// Runs the offloaded readback continuation on an executor worker and decrements the pending continuation count.
        void dispatchGpuValueReady() noexcept;
        /// Schedules launch group accounting after GPU completion or failure.
        void gpuFinished(uint64_t launchGroupId, ExecutionStatus status, const char *diagnostic) noexcept;
        /// Finalizes launch group accounting after an active GPU launch group drains and unlocks dependent groups.
        void finishGpu(uint64_t launchGroupId, ExecutionStatus status, const char *diagnostic) noexcept;
        /// Publishes one completed value with the execution lock held.
        void publishLocked(uint32_t index, eastl::any value);
        /// Records a scheduling failure for a job that the executor did not accept.
        void scheduleFailed(uint32_t index, ScheduleResult result, bool claimedGpuBuild = false) noexcept;
        /// Selects a terminal outcome only when every accepted job has stopped using its inputs.
        bool finishLocked() noexcept;
        /// Releases inputs and admission before publishing the terminal outcome to host waiters.
        void notifyTerminal() noexcept;
        /// Tests lifecycle state with mMutex held.
        bool terminalLocked() const noexcept;

        static constexpr uint32_t Preparation = UINT32_MAX;
        eastl::shared_ptr<TaskRuntimeState> mRuntime;
        eastl::shared_ptr<ExecutionBudget> mBudget;
        eastl::shared_ptr<TaskExecutionState> mParent;
        uint32_t mParentNodeIndex = 0;
        uint64_t mChildId = 0;
        bool mOwnsRuntimeAdmission = true;
        mutable std::mutex mMutex;
        mutable std::condition_variable mCompleted;
        ExecutionStatus mStatus = ExecutionStatus::Pending;
        ExecutionStatus mStopStatus = ExecutionStatus::Pending;
        const char *mDiagnostic = "";
        eastl::vector<TaskDefinition> mTasks;
        eastl::vector<eastl::vector<uint32_t>> mSuccessors;
        eastl::vector<uint32_t> mPending;
        eastl::vector<uint32_t> mReady;
        eastl::vector<uint32_t> mBlockedTaskSubgraphs;
        TaskResults mResults;
        eastl::vector<PendingGpuFragment> mPendingGpuFragments;
        eastl::vector<eastl::function<eastl::any()>> mGpuResolvers;
        eastl::vector<bool> mGpuValuesReady;
        eastl::vector<ActiveGpuLaunchGroup> mActiveGpuLaunchGroups;
        eastl::vector<ActiveChildExecution> mActiveChildExecutions;
        uint64_t mNextGpuLaunchGroupId = 1;
        uint64_t mNextChildExecutionId = 1;
        eastl::any mFinalResult;
        eastl::function<eastl::any(const eastl::any &)> mResolveOutput;
        uint32_t mOutput = 0;
        uint32_t mInFlight = 0;
        uint32_t mBuildingGpuInFlight = 0;
        uint32_t mReadyGpuBuilds = 0;
        uint32_t mRemaining = 0;
        size_t mReadyCursor = 0;
        bool mPrepared = false;
        bool mDispatching = false;
        bool mGpuValueReadyDispatchScheduled = false;
        bool mQueuedInCpuSlotWaiters = false;
        bool mQueuedInGpuHazardWaiters = false;
        bool mTerminalPublished = false;
    };
}
