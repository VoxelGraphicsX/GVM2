#include "TaskExecutionState.hpp"
#include "TaskRuntimeState.hpp"
#include "GpuGraphExecution.hpp"
#include "../Public/RenderNode.hpp"

#include <EASTL/algorithm.h>
#include <GVMRHI/GVMAssert.hpp>

namespace GVM::Core::Private
{
    namespace
    {
        /// Bounds the stack-allocated batch of ready CPU tasks claimed per dispatch loop iteration (retained tuning baseline).
        constexpr size_t kDispatchBatchLimit = 32u;

        bool isFragmentOpaque(const RenderNodeFragment &fragment) noexcept
        {
            for (const auto &pass : fragment.passes)
            {
                if (!pass.resources.complete)
                {
                    return true;
                }
            }
            return false;
        }

        void eraseCoveredAccesses(eastl::vector<PassResourceAccess> &list, const PassResourceAccess &cover)
        {
            list.erase(
                eastl::remove_if(list.begin(), list.end(), [&cover](const PassResourceAccess &item)
                {
                    return cover.coversRange(item);
                }),
                list.end());
        }

        /** Releases the heap allocation backing container by swapping it with an empty instance. */
        template <class Container>
        void releaseContainerMemory(Container &container) noexcept
        {
            Container().swap(container);
        }

        /** Erases the first element in container whose member field matches targetId. */
        template <class Container, class MemberPtr>
        void eraseFirstById(Container &container, MemberPtr idMember, uint64_t targetId) noexcept
        {
            for (auto it = container.begin(); it != container.end(); ++it)
            {
                if ((*it).*idMember == targetId)
                {
                    container.erase(it);
                    return;
                }
            }
        }
    }

    TaskExecutionState::TaskExecutionState(eastl::shared_ptr<TaskRuntimeState> runtime)
        : mRuntime(eastl::move(runtime)), mBudget(eastl::make_shared<ExecutionBudget>()), mOwnsRuntimeAdmission(true)
    {
        mBudget->maxInFlight = mRuntime->maximumInFlight();
    }

    TaskExecutionState::TaskExecutionState(
        eastl::shared_ptr<TaskRuntimeState> runtime,
        eastl::shared_ptr<ExecutionBudget> budget,
        eastl::shared_ptr<TaskExecutionState> parent,
        uint32_t parentNodeIndex,
        uint64_t childId)
        : mRuntime(eastl::move(runtime)),
          mBudget(eastl::move(budget)),
          mParent(eastl::move(parent)),
          mParentNodeIndex(parentNodeIndex),
          mChildId(childId),
          mOwnsRuntimeAdmission(false)
    {
    }

    void TaskExecutionState::start(eastl::function<TaskGraphOutput()> builder)
    {
        mBudget->inFlightTasks.store(1u, std::memory_order_relaxed);
        {
            std::lock_guard lock(mMutex);
            mInFlight = 1;
        }
        ExecutorTask task([self = shared_from_this(), builder = eastl::move(builder)]() mutable
        {
            self->prepare(eastl::move(builder));
        });
        const auto accepted = mRuntime->schedule(eastl::move(task));
        if (accepted != ScheduleResult::Accepted)
        {
            scheduleFailed(Preparation, accepted);
        }
    }

    void TaskExecutionState::reject()
    {
        std::lock_guard lock(mMutex);
        mStatus = ExecutionStatus::Rejected;
        mDiagnostic = "TaskRuntime admission is closed or full.";
        mTerminalPublished = true;
        mRuntime.reset();
    }

    ExecutionStatus TaskExecutionState::status() const
    {
        std::lock_guard lock(mMutex);
        return terminalLocked() && !mTerminalPublished ? ExecutionStatus::Running : mStatus;
    }

    eastl::string TaskExecutionState::error() const
    {
        std::lock_guard lock(mMutex);
        return mDiagnostic;
    }

    bool TaskExecutionState::wait(uint64_t timeoutNanoseconds) const
    {
        std::unique_lock lock(mMutex);
        if (mTerminalPublished)
        {
            return true;
        }
        auto runtime = mRuntime;
        const auto completed = [](const void *ctx) noexcept -> bool
        {
            return static_cast<const TaskExecutionState *>(ctx)->mTerminalPublished;
        };
        return runtime->waitCondition(lock, mCompleted, timeoutNanoseconds, completed, this);
    }

    void TaskExecutionState::collectActiveHandlesLocked(
        eastl::vector<eastl::shared_ptr<GpuGraphExecution>> &outGpus,
        eastl::vector<eastl::shared_ptr<TaskExecutionState>> &outChildren) const
    {
        for (const auto &group : mActiveGpuLaunchGroups)
        {
            if (group.execution)
            {
                outGpus.push_back(group.execution);
            }
        }
        for (const auto &child : mActiveChildExecutions)
        {
            if (child.execution)
            {
                outChildren.push_back(child.execution);
            }
        }
    }

    void TaskExecutionState::cancelActiveHandles(
        const eastl::vector<eastl::shared_ptr<GpuGraphExecution>> &gpus,
        eastl::vector<eastl::shared_ptr<TaskExecutionState>> children) noexcept
    {
        for (const auto &gpu : gpus)
        {
            gpu->cancel();
        }
        if (!children.empty())
        {
            cancelSubgraphTrees(eastl::move(children));
        }
    }

    void TaskExecutionState::cancelSingleNode(
        eastl::vector<eastl::shared_ptr<GpuGraphExecution>> &outGpus,
        eastl::vector<eastl::shared_ptr<TaskExecutionState>> &outChildren,
        bool &outTerminal) noexcept
    {
        std::lock_guard lock(mMutex);
        if (terminalLocked())
        {
            outTerminal = false;
            return;
        }
        if (mStopStatus == ExecutionStatus::Pending)
        {
            mStopStatus = ExecutionStatus::Cancelled;
            mDiagnostic = "Task execution was cancelled.";
        }
        collectActiveHandlesLocked(outGpus, outChildren);
        outTerminal = finishLocked();
    }

    void TaskExecutionState::cancelSubgraphTrees(eastl::vector<eastl::shared_ptr<TaskExecutionState>> roots) noexcept
    {
        eastl::vector<eastl::shared_ptr<GpuGraphExecution>> gpusToCancel;
        eastl::vector<eastl::shared_ptr<TaskExecutionState>> terminalStates;
        while (!roots.empty())
        {
            auto current = eastl::move(roots.back());
            roots.pop_back();
            if (!current)
            {
                continue;
            }
            bool nodeTerminal = false;
            current->cancelSingleNode(gpusToCancel, roots, nodeTerminal);
            if (nodeTerminal)
            {
                terminalStates.push_back(eastl::move(current));
            }
        }
        for (const auto &gpu : gpusToCancel)
        {
            gpu->cancel();
        }
        for (const auto &state : terminalStates)
        {
            state->notifyTerminal();
        }
    }

    void TaskExecutionState::cancel()
    {
        bool terminal = false;
        eastl::vector<eastl::shared_ptr<GpuGraphExecution>> activeGpus;
        eastl::vector<eastl::shared_ptr<TaskExecutionState>> activeChildren;
        cancelSingleNode(activeGpus, activeChildren, terminal);
        cancelActiveHandles(activeGpus, eastl::move(activeChildren));
        if (terminal)
        {
            notifyTerminal();
        }
    }

    eastl::any TaskExecutionState::result() const
    {
        std::lock_guard lock(mMutex);
        GVM_REQUIRE(mTerminalPublished && mStatus == ExecutionStatus::Succeeded,
            (mDiagnostic != nullptr && mDiagnostic[0] != '\0')
                ? mDiagnostic
                : "Execution::get requires a terminal successful execution.");
        return mFinalResult;
    }

    void TaskExecutionState::initializePlan(const TaskGraphOutput &output)
    {
        GVM_REQUIRE(static_cast<bool>(output.definition), "Graph entry returned an unbound Task.");
        const uint32_t maxTasks = mRuntime->maximumTasks();
        auto tasks = output.definition->snapshot(maxTasks);
        GVM_REQUIRE(!tasks.empty() && output.index < tasks.size(), "Graph entry returned an invalid producer index.");
        const uint32_t addCount = static_cast<uint32_t>(tasks.size());
        uint32_t currentTasks = mBudget->taskCount.load(std::memory_order_relaxed);
        for (;;)
        {
            GVM_REQUIRE(addCount <= maxTasks && currentTasks <= maxTasks - addCount,
                "TaskGraph exceeds the runtime task budget.");
            if (mBudget->taskCount.compare_exchange_weak(
                    currentTasks, currentTasks + addCount, std::memory_order_relaxed))
            {
                break;
            }
        }

        eastl::vector<eastl::vector<uint32_t>> successors(tasks.size());
        eastl::vector<uint32_t> pending(tasks.size());
        eastl::vector<uint32_t> ready;
        // A readback enters the ready list once for expansion and once for CPU resolution.
        ready.reserve(tasks.size() * 2);
        TaskResults results(tasks.size());
        eastl::vector<eastl::function<eastl::any()>> resolvers(tasks.size());
        eastl::vector<bool> gpuValuesReady(tasks.size(), false);
        uint32_t readyGpuBuilds = 0;
        for (uint32_t index = 0; index < tasks.size(); ++index)
        {
            pending[index] = static_cast<uint32_t>(tasks[index].predecessors.size());
            if (pending[index] == 0)
            {
                ready.push_back(index);
                if (tasks[index].buildsSubgraph)
                {
                    ++readyGpuBuilds;
                }
            }
            for (uint32_t predecessor : tasks[index].predecessors)
            {
                successors[predecessor].push_back(index);
            }
        }

        {
            std::lock_guard lock(mMutex);
            mStatus = ExecutionStatus::Running;
            mTasks = eastl::move(tasks);
            mSuccessors = eastl::move(successors);
            mPending = eastl::move(pending);
            mReady = eastl::move(ready);
            mResults = eastl::move(results);
            mGpuResolvers = eastl::move(resolvers);
            mGpuValuesReady = eastl::move(gpuValuesReady);
            mOutput = output.index;
            mResolveOutput = output.resolve;
            mReadyGpuBuilds = readyGpuBuilds;
            mRemaining = static_cast<uint32_t>(mTasks.size());
            mPrepared = true;
        }
    }

    uint32_t TaskExecutionState::tryAcquireSharedInFlightSlots(uint32_t requested, uint32_t maxInFlight) noexcept
    {
        if (requested == 0u || maxInFlight == 0u)
        {
            return 0u;
        }
        uint32_t observed = mBudget->inFlightTasks.load(std::memory_order_acquire);
        while (observed < maxInFlight)
        {
            const uint32_t grant = eastl::min(requested, maxInFlight - observed);
            if (mBudget->inFlightTasks.compare_exchange_weak(
                    observed, observed + grant, std::memory_order_acq_rel, std::memory_order_acquire))
            {
                return grant;
            }
        }
        return 0u;
    }

    void TaskExecutionState::registerCpuBudgetWaiterLocked()
    {
        if (!mQueuedInCpuSlotWaiters)
        {
            mBudget->cpuSlotWaiters.push_back(shared_from_this());
            mQueuedInCpuSlotWaiters = true;
        }
        mBudget->hasCpuSlotWaiters.store(true, std::memory_order_seq_cst);
    }

    void TaskExecutionState::registerGpuBudgetWaiterLocked()
    {
        if (!mQueuedInGpuHazardWaiters)
        {
            mBudget->gpuHazardWaiters.push_back(shared_from_this());
            mQueuedInGpuHazardWaiters = true;
        }
    }

    bool TaskExecutionState::registerWaitingAndCheckInFlightAvailable(uint32_t maxInFlight)
    {
        std::lock_guard budgetLock(mBudget->coordinatorMutex);
        registerCpuBudgetWaiterLocked();
        return mBudget->inFlightTasks.load(std::memory_order_seq_cst) < maxInFlight;
    }

    void TaskExecutionState::wakeCpuBudgetWaiters() noexcept
    {
        const uint32_t maxInFlight = mBudget->maxInFlight;
        for (;;)
        {
            eastl::shared_ptr<TaskExecutionState> nextState;
            {
                std::lock_guard budgetLock(mBudget->coordinatorMutex);
                while (!mBudget->cpuSlotWaiters.empty())
                {
                    if (mBudget->inFlightTasks.load(std::memory_order_seq_cst) >= maxInFlight)
                    {
                        mBudget->hasCpuSlotWaiters.store(true, std::memory_order_seq_cst);
                        if (mBudget->inFlightTasks.load(std::memory_order_seq_cst) >= maxInFlight)
                        {
                            return;
                        }
                    }
                    auto state = mBudget->cpuSlotWaiters.front().lock();
                    mBudget->cpuSlotWaiters.pop_front();
                    if (state)
                    {
                        state->mQueuedInCpuSlotWaiters = false;
                        nextState = eastl::move(state);
                        break;
                    }
                }
                if (mBudget->cpuSlotWaiters.empty())
                {
                    mBudget->hasCpuSlotWaiters.store(false, std::memory_order_seq_cst);
                }
            }
            if (!nextState)
            {
                return;
            }
            nextState->dispatchReady();
        }
    }

    void TaskExecutionState::wakeGpuBudgetWaiters() noexcept
    {
        eastl::vector<eastl::shared_ptr<TaskExecutionState>> toWake;
        {
            std::lock_guard budgetLock(mBudget->coordinatorMutex);
            eastl::vector<eastl::weak_ptr<TaskExecutionState>> pending;
            pending.swap(mBudget->gpuHazardWaiters);
            toWake.reserve(pending.size());
            for (const auto &weakState : pending)
            {
                if (auto state = weakState.lock())
                {
                    state->mQueuedInGpuHazardWaiters = false;
                    toWake.push_back(eastl::move(state));
                }
            }
        }
        for (const auto &state : toWake)
        {
            state->dispatchReady();
        }
    }

    void TaskExecutionState::releaseSharedInFlightSlotAndWake() noexcept
    {
        mBudget->inFlightTasks.fetch_sub(1u, std::memory_order_seq_cst);
        if (mBudget->hasCpuSlotWaiters.load(std::memory_order_seq_cst))
        {
            wakeCpuBudgetWaiters();
        }
    }

    void TaskExecutionState::releaseSharedGpuGroupAndWake(uint64_t globalId) noexcept
    {
        if (globalId == 0u)
        {
            return;
        }
        bool shouldWake = false;
        {
            std::lock_guard budgetLock(mBudget->coordinatorMutex);
            eraseFirstById(mBudget->activeGpuGroups, &SharedActiveGpuGroup::globalId, globalId);
            shouldWake = !mBudget->gpuHazardWaiters.empty();
        }
        if (shouldWake)
        {
            wakeGpuBudgetWaiters();
        }
    }

    void TaskExecutionState::startChild() noexcept
    {
        dispatchReady();
    }

    void TaskExecutionState::applyChildCompletionStep(ChildCompletionStep &&step, bool &outTerminal) noexcept
    {
        eastl::vector<eastl::shared_ptr<GpuGraphExecution>> failedGpus;
        eastl::vector<eastl::shared_ptr<TaskExecutionState>> failedChildren;
        {
            std::lock_guard lock(mMutex);
            eraseFirstById(mActiveChildExecutions, &ActiveChildExecution::id, step.childId);
            if (step.status != ExecutionStatus::Succeeded)
            {
                recordFailureLocked(
                    step.status == ExecutionStatus::Cancelled
                        ? step.status
                        : ExecutionStatus::Failed,
                    step.diagnostic);
            }
            if (mStopStatus != ExecutionStatus::Pending)
            {
                collectActiveHandlesLocked(failedGpus, failedChildren);
            }
            --mRemaining;
            if (mStopStatus == ExecutionStatus::Pending)
            {
                publishLocked(step.parentNodeIndex, eastl::move(step.finalResult));
            }
            outTerminal = finishLocked();
        }
        cancelActiveHandles(failedGpus, eastl::move(failedChildren));
        if (!outTerminal)
        {
            dispatchReady();
        }
    }

    void TaskExecutionState::prepare(eastl::function<TaskGraphOutput()> builder) noexcept
    {
        bool proceed;
        {
            std::lock_guard lock(mMutex);
            proceed = mStopStatus == ExecutionStatus::Pending;
            mStatus = ExecutionStatus::Running;
        }
        if (proceed)
        {
            const auto output = builder();
            initializePlan(output);
        }
        builder = nullptr;
        finish(Preparation, {});
    }

    bool TaskExecutionState::LaunchGroupResourceSet::conflictsWith(const PassResourceAccess &access) const
    {
        if (access.resource == nullptr)
        {
            return false;
        }
        const auto found = byResource.find(access.resource);
        if (found == byResource.end())
        {
            return false;
        }
        const auto &intervals = found->second;
        for (const auto &priorWrite : intervals.writes)
        {
            if (access.conflicts(priorWrite))
            {
                return true;
            }
        }
        if (access.writes)
        {
            for (const auto &priorRead : intervals.reads)
            {
                if (access.conflicts(priorRead))
                {
                    return true;
                }
            }
        }
        return false;
    }

    void TaskExecutionState::LaunchGroupResourceSet::record(const PassResourceAccess &access)
    {
        if (access.resource == nullptr)
        {
            return;
        }
        auto &intervals = byResource[access.resource];
        for (const auto &priorWrite : intervals.writes)
        {
            if (priorWrite.coversRange(access))
            {
                return;
            }
        }
        if (access.writes)
        {
            eraseCoveredAccesses(intervals.writes, access);
            eraseCoveredAccesses(intervals.reads, access);
            intervals.writes.push_back(access);
            return;
        }
        for (const auto &priorRead : intervals.reads)
        {
            if (priorRead.coversRange(access))
            {
                return;
            }
        }
        eraseCoveredAccesses(intervals.reads, access);
        intervals.reads.push_back(access);
    }

    bool TaskExecutionState::hasActiveGpuDescendantLocked(uint32_t nodeIndex) const noexcept
    {
        for (const auto &active : mActiveGpuLaunchGroups)
        {
            if (nodeIndex < active.descendants.size() && active.descendants[nodeIndex] != 0u)
            {
                return true;
            }
        }
        return false;
    }

    bool TaskExecutionState::hasUnfinishedGpuAncestorLocked(uint32_t nodeIndex) const
    {
        if (hasActiveGpuDescendantLocked(nodeIndex))
        {
            return true;
        }
        if (mPendingGpuFragments.empty())
        {
            return false;
        }
        eastl::vector<uint8_t> ancestors(mTasks.size(), 0u);
        markGraphReachableLocked(nodeIndex, false, ancestors);
        for (const auto &entry : mPendingGpuFragments)
        {
            if (entry.nodeIndex < ancestors.size() && ancestors[entry.nodeIndex] != 0u)
            {
                return true;
            }
        }
        return false;
    }

    void TaskExecutionState::markGraphReachableLocked(uint32_t rootNode, bool forward, eastl::vector<uint8_t> &visited) const
    {
        eastl::vector<uint32_t> stack;
        if (!forward)
        {
            if (visited[rootNode] != 0u)
            {
                return;
            }
            visited[rootNode] = 1u;
        }
        stack.push_back(rootNode);
        while (!stack.empty())
        {
            const uint32_t current = stack.back();
            stack.pop_back();
            const auto &neighbors = forward ? mSuccessors[current] : mTasks[current].predecessors;
            for (uint32_t neighbor : neighbors)
            {
                if (visited[neighbor] == 0u)
                {
                    visited[neighbor] = 1u;
                    stack.push_back(neighbor);
                }
            }
        }
    }

    void TaskExecutionState::recordFailureLocked(ExecutionStatus status, const char *diagnostic) noexcept
    {
        if (status != ExecutionStatus::Succeeded && mStopStatus == ExecutionStatus::Pending)
        {
            mStopStatus = status;
            if (diagnostic != nullptr && diagnostic[0] != '\0')
            {
                mDiagnostic = diagnostic;
            }
        }
    }

    void TaskExecutionState::completeOrDispatch(bool terminal) noexcept
    {
        if (terminal)
        {
            notifyTerminal();
        }
        else
        {
            dispatchReady();
        }
    }

    void TaskExecutionState::propagateExternalWaitsLocked(
        eastl::vector<RenderNodeFragment> &fragments,
        const eastl::fixed_vector<uint32_t, 32, true> &nodeIndices) const
    {
        const size_t selectedCount = fragments.size();
        if (selectedCount <= 1u)
        {
            return;
        }
        eastl::vector<uint8_t> descendants;
        for (size_t a = 0; a < selectedCount; ++a)
        {
            const auto &srcWaits = fragments[a].externalWaits;
            if (srcWaits.empty())
            {
                continue;
            }
            descendants.assign(mTasks.size(), 0u);
            markGraphReachableLocked(nodeIndices[a], true, descendants);
            for (size_t b = 0; b < selectedCount; ++b)
            {
                if (a == b || fragments[b].passes.empty() ||
                    nodeIndices[b] >= descendants.size() || descendants[nodeIndices[b]] == 0u)
                {
                    continue;
                }
                for (auto &dstPass : fragments[b].passes)
                {
                    for (const auto &wait : srcWaits)
                    {
                        if (eastl::find(dstPass.externalWaits.begin(), dstPass.externalWaits.end(), wait) ==
                            dstPass.externalWaits.end())
                        {
                            dstPass.externalWaits.push_back(wait);
                        }
                    }
                }
            }
        }
    }

    bool TaskExecutionState::tryCollectGpuLaunchGroupLocked(PreparedGpuLaunchGroup &outLaunchGroup, bool eagerReadbackOnly)
    {
        if (mPendingGpuFragments.empty())
        {
            return false;
        }
        std::unique_lock budgetLock(mBudget->coordinatorMutex);
        for (const auto &sharedActive : mBudget->activeGpuGroups)
        {
            if (sharedActive.hasOpaque)
            {
                registerGpuBudgetWaiterLocked();
                return false;
            }
        }

        eastl::vector<uint8_t> reachesDeferred;
        eastl::vector<uint8_t> reachesSubgraph;
        if (eagerReadbackOnly)
        {
            bool hasPendingDeferred = !mBlockedTaskSubgraphs.empty();
            for (const auto &entry : mPendingGpuFragments)
            {
                if (entry.deferred)
                {
                    hasPendingDeferred = true;
                    break;
                }
            }
            if (!hasPendingDeferred)
            {
                return false;
            }
            reachesDeferred.assign(mTasks.size(), 0u);
            reachesSubgraph.assign(mTasks.size(), 0u);
            for (const auto &entry : mPendingGpuFragments)
            {
                if (entry.deferred)
                {
                    markGraphReachableLocked(entry.nodeIndex, false, reachesDeferred);
                }
            }
            for (uint32_t blockedSubgraph : mBlockedTaskSubgraphs)
            {
                markGraphReachableLocked(blockedSubgraph, false, reachesSubgraph);
            }
        }

        ActiveGpuLaunchGroup activeGroup;
        activeGroup.id = mNextGpuLaunchGroupId;
        activeGroup.descendants.assign(mTasks.size(), 0u);
        LaunchGroupResourceSet groupResources;
        bool groupHasOpaque = false;

        eastl::vector<uint8_t> blockedDescendants;
        LaunchGroupResourceSet blockedResources;
        eastl::fixed_vector<uint8_t, 32, true> selected(mPendingGpuFragments.size(), 0u);
        bool blockedHasOpaque = false;
        bool anyHeldBack = false;
        bool heldBackBySharedGpu = false;
        bool anySelected = false;
        bool collectedDeferred = false;
        bool collectedSubgraphUnblocker = false;

        auto recordFragmentResources = [](const RenderNodeFragment &fragment, LaunchGroupResourceSet &target)
        {
            for (const auto &pass : fragment.passes)
            {
                for (const auto &access : pass.resources.accesses)
                {
                    target.record(access);
                }
            }
        };

        for (size_t idx = 0; idx < mPendingGpuFragments.size(); ++idx)
        {
            const auto &entry = mPendingGpuFragments[idx];
            const bool reachesBlockedSubgraph = eagerReadbackOnly && reachesSubgraph[entry.nodeIndex] != 0u;
            const bool reachesDeferredTarget = !eagerReadbackOnly ||
                reachesDeferred[entry.nodeIndex] != 0u ||
                reachesBlockedSubgraph;
            const bool isBlockedDescendant = !blockedDescendants.empty() && blockedDescendants[entry.nodeIndex] != 0u;

            bool conflicts = !reachesDeferredTarget ||
                (entry.opaque && anyHeldBack) ||
                blockedHasOpaque ||
                isBlockedDescendant;
            if (!conflicts && entry.opaque && !mBudget->activeGpuGroups.empty())
            {
                conflicts = true;
                heldBackBySharedGpu = true;
            }
            if (!conflicts && hasActiveGpuDescendantLocked(entry.nodeIndex))
            {
                conflicts = true;
            }
            if (!conflicts && !entry.opaque)
            {
                for (const auto &pass : entry.fragment.passes)
                {
                    for (const auto &access : pass.resources.accesses)
                    {
                        if (blockedResources.conflictsWith(access))
                        {
                            conflicts = true;
                            break;
                        }
                        for (const auto &sharedActive : mBudget->activeGpuGroups)
                        {
                            if (sharedActive.resources.conflictsWith(access))
                            {
                                conflicts = true;
                                heldBackBySharedGpu = true;
                                break;
                            }
                        }
                        if (conflicts)
                        {
                            break;
                        }
                    }
                    if (conflicts)
                    {
                        break;
                    }
                }
            }

            if (conflicts)
            {
                anyHeldBack = true;
                blockedHasOpaque = blockedHasOpaque || entry.opaque;
                if (blockedDescendants.empty())
                {
                    blockedDescendants.assign(mTasks.size(), 0u);
                }
                markGraphReachableLocked(entry.nodeIndex, true, blockedDescendants);
                recordFragmentResources(entry.fragment, blockedResources);
            }
            else
            {
                selected[idx] = 1u;
                anySelected = true;
                groupHasOpaque = groupHasOpaque || entry.opaque;
                if (entry.deferred)
                {
                    collectedDeferred = true;
                    activeGroup.deferredNodes.push_back(entry.nodeIndex);
                }
                if (reachesBlockedSubgraph)
                {
                    collectedSubgraphUnblocker = true;
                }
                markGraphReachableLocked(entry.nodeIndex, true, activeGroup.descendants);
                recordFragmentResources(entry.fragment, groupResources);
            }
        }

        if (heldBackBySharedGpu)
        {
            registerGpuBudgetWaiterLocked();
        }
        if (!anySelected || (eagerReadbackOnly && !collectedDeferred && !collectedSubgraphUnblocker))
        {
            return false;
        }

        outLaunchGroup.id = mNextGpuLaunchGroupId++;
        outLaunchGroup.fragments.clear();
        eastl::fixed_vector<uint32_t, 32, true> selectedNodeIndices;
        uint32_t flattenedPassOffset = 0u;
        size_t writePos = 0;
        for (size_t idx = 0; idx < mPendingGpuFragments.size(); ++idx)
        {
            if (selected[idx] != 0u)
            {
                auto &frag = mPendingGpuFragments[idx].fragment;
                const uint32_t fragPassCount = static_cast<uint32_t>(frag.passes.size());
                if (flattenedPassOffset > 0u)
                {
                    for (auto &pass : frag.passes)
                    {
                        for (uint32_t &pred : pass.controlPredecessors)
                        {
                            pred += flattenedPassOffset;
                        }
                    }
                }
                selectedNodeIndices.push_back(mPendingGpuFragments[idx].nodeIndex);
                flattenedPassOffset += fragPassCount;
                outLaunchGroup.fragments.push_back(eastl::move(frag));
            }
            else
            {
                if (writePos != idx)
                {
                    mPendingGpuFragments[writePos] = eastl::move(mPendingGpuFragments[idx]);
                }
                ++writePos;
            }
        }
        mPendingGpuFragments.resize(writePos);
        propagateExternalWaitsLocked(outLaunchGroup.fragments, selectedNodeIndices);

        const uint64_t globalId = mBudget->nextGlobalGpuGroupId++;
        activeGroup.globalId = globalId;
        mBudget->activeGpuGroups.push_back(SharedActiveGpuGroup{
            globalId,
            eastl::move(groupResources),
            groupHasOpaque,
        });
        budgetLock.unlock();

        mActiveGpuLaunchGroups.push_back(eastl::move(activeGroup));
        return true;
    }

    size_t TaskExecutionState::claimReadyNodesLocked(
        uint32_t *outIndices,
        bool *outClaimsGpuBuild,
        size_t batchLimit,
        bool &outRetryImmediately)
    {
        const uint32_t maxInFlight = mRuntime->maximumInFlight();
        if (mReadyCursor >= mReady.size() || mInFlight >= maxInFlight)
        {
            return 0u;
        }
        const size_t localBudget = maxInFlight - mInFlight;
        const size_t available = mReady.size() - mReadyCursor;
        const uint32_t requested = static_cast<uint32_t>(eastl::min(batchLimit, eastl::min(localBudget, available)));
        const size_t count = tryAcquireSharedInFlightSlots(requested, maxInFlight);
        if (count == 0u)
        {
            outRetryImmediately = registerWaitingAndCheckInFlightAvailable(maxInFlight);
            return 0u;
        }
        for (size_t index = 0u; index < count; ++index)
        {
            const uint32_t nodeIndex = mReady[mReadyCursor++];
            outIndices[index] = nodeIndex;
            outClaimsGpuBuild[index] = false;
            if (mTasks[nodeIndex].buildsSubgraph && !mGpuValuesReady[nodeIndex])
            {
                --mReadyGpuBuilds;
                ++mBuildingGpuInFlight;
                outClaimsGpuBuild[index] = true;
            }
        }
        mInFlight += static_cast<uint32_t>(count);
        return count;
    }

    void TaskExecutionState::scheduleClaimedNodes(
        const uint32_t *indices,
        const bool *claimsGpuBuild,
        size_t count) noexcept
    {
        ExecutorTask tasks[kDispatchBatchLimit];
        auto self = shared_from_this();
        for (size_t index = 0u; index < count; ++index)
        {
            const uint32_t nodeIndex = indices[index];
            const bool claimedGpu = claimsGpuBuild[index];
            tasks[index] = ExecutorTask([self, nodeIndex, claimedGpu]
            {
                self->evaluate(nodeIndex, claimedGpu);
            });
        }
        const size_t accepted = mRuntime->scheduleBatch(tasks, count);
        for (size_t index = accepted; index < count; ++index)
        {
            scheduleFailed(indices[index], ScheduleResult::Unavailable, claimsGpuBuild[index]);
        }
    }

    bool TaskExecutionState::claimDispatchStepLocked(
        uint32_t *outIndices,
        bool *outClaimsGpuBuild,
        size_t &outCount,
        PreparedGpuLaunchGroup &outPreparedGroup,
        bool &outLaunchGroup)
    {
        if (terminalLocked() || mStopStatus != ExecutionStatus::Pending)
        {
            mDispatching = false;
            return false;
        }
        if (!mPendingGpuFragments.empty())
        {
            const bool eagerReadbackOnly = (mBuildingGpuInFlight > 0 || mReadyGpuBuilds > 0);
            outLaunchGroup = tryCollectGpuLaunchGroupLocked(outPreparedGroup, eagerReadbackOnly);
        }
        bool retryImmediately = false;
        outCount = claimReadyNodesLocked(outIndices, outClaimsGpuBuild, kDispatchBatchLimit, retryImmediately);
        if (!outLaunchGroup && outCount == 0u && !retryImmediately)
        {
            mDispatching = false;
            return false;
        }
        return true;
    }

    void TaskExecutionState::dispatchReady() noexcept
    {
        {
            std::lock_guard lock(mMutex);
            if (mDispatching || terminalLocked())
            {
                return;
            }
            mDispatching = true;
        }
        for (;;)
        {
            uint32_t indices[kDispatchBatchLimit];
            bool claimsGpuBuild[kDispatchBatchLimit];
            size_t count = 0u;
            bool launchGroup = false;
            PreparedGpuLaunchGroup preparedGroup;
            {
                std::lock_guard lock(mMutex);
                if (!claimDispatchStepLocked(indices, claimsGpuBuild, count, preparedGroup, launchGroup))
                {
                    return;
                }
            }
            if (launchGroup)
            {
                beginGpu(eastl::move(preparedGroup));
            }
            if (count > 0u)
            {
                scheduleClaimedNodes(indices, claimsGpuBuild, count);
            }
        }
    }

    void TaskExecutionState::evaluate(uint32_t index, bool claimedGpuBuild) noexcept
    {
        eastl::any value;
        bool deferred = false;
        eastl::shared_ptr<TaskExecutionState> childToStart;
        bool proceed;
        eastl::function<eastl::any()> resolve;
        {
            std::lock_guard lock(mMutex);
            proceed = mStopStatus == ExecutionStatus::Pending;
            if (proceed && !claimedGpuBuild && mGpuValuesReady[index])
            {
                resolve = eastl::move(mGpuResolvers[index]);
            }
        }
        if (proceed)
        {
            if (resolve)
            {
                value = resolve();
            }
            else if (mTasks[index].buildsTaskSubgraph)
            {
                auto buildSubgraph = eastl::move(mTasks[index].evaluateSubgraph);
                TaskGraphOutput subOutput = buildSubgraph(mResults);
                eastl::shared_ptr<TaskExecutionState> child;
                {
                    std::lock_guard lock(mMutex);
                    if (mStopStatus == ExecutionStatus::Pending)
                    {
                        const uint64_t childId = mNextChildExecutionId++;
                        child = eastl::shared_ptr<TaskExecutionState>(
                            new TaskExecutionState(mRuntime, mBudget, shared_from_this(), index, childId));
                    }
                }
                if (child)
                {
                    child->initializePlan(subOutput);
                    std::lock_guard lock(mMutex);
                    if (mStopStatus == ExecutionStatus::Pending)
                    {
                        mActiveChildExecutions.push_back(ActiveChildExecution{child->mChildId, index, child});
                        deferred = true;
                        childToStart = eastl::move(child);
                    }
                }
            }
            else if (mTasks[index].buildsSubgraph)
            {
                RenderNode node(mRuntime->gpuDevice(), mRuntime->maximumPasses(), &mBudget->passCount);
                value = mTasks[index].evaluate(mResults, &node);
                auto fragment = node.finish();
                GVM_REQUIRE(!fragment.resolve || !fragment.passes.empty(), "A GPU readback requires a producing pass.");
                const bool opaque = isFragmentOpaque(fragment);
                std::lock_guard lock(mMutex);
                if (mStopStatus == ExecutionStatus::Pending)
                {
                    deferred = bool(fragment.resolve);
                    if (deferred)
                    {
                        fragment.passes.back().completionNode = index;
                        mGpuResolvers[index] = eastl::move(fragment.resolve);
                    }
                    if (!fragment.passes.empty())
                    {
                        mPendingGpuFragments.push_back(PendingGpuFragment{index, eastl::move(fragment), deferred, opaque});
                    }
                }
            }
            else
            {
                auto operation = eastl::move(mTasks[index].evaluate);
                value = operation(mResults, nullptr);
            }
        }
        finish(index, eastl::move(value), deferred, claimedGpuBuild);
        if (childToStart)
        {
            childToStart->startChild();
        }
    }

    void TaskExecutionState::finish(
        uint32_t index,
        eastl::any value,
        bool deferred,
        bool completedGpuBuild) noexcept
    {
        bool terminal;
        eastl::vector<eastl::shared_ptr<GpuGraphExecution>> failedGpus;
        eastl::vector<eastl::shared_ptr<TaskExecutionState>> failedChildren;
        {
            std::lock_guard lock(mMutex);
            if (mStopStatus != ExecutionStatus::Pending)
            {
                collectActiveHandlesLocked(failedGpus, failedChildren);
            }
            --mInFlight;
            if (index != Preparation)
            {
                if (completedGpuBuild)
                {
                    --mBuildingGpuInFlight;
                }
                if (!deferred)
                {
                    --mRemaining;
                    if (mStopStatus == ExecutionStatus::Pending)
                    {
                        publishLocked(index, eastl::move(value));
                    }
                }
            }
            terminal = finishLocked();
        }
        releaseSharedInFlightSlotAndWake();
        cancelActiveHandles(failedGpus, eastl::move(failedChildren));
        completeOrDispatch(terminal);
    }

    void TaskExecutionState::publishLocked(uint32_t index, eastl::any value)
    {
        mResults[index] = eastl::move(value);
        for (uint32_t successor : mSuccessors[index])
        {
            if (--mPending[successor] == 0)
            {
                if (mTasks[successor].buildsTaskSubgraph && hasUnfinishedGpuAncestorLocked(successor))
                {
                    mBlockedTaskSubgraphs.push_back(successor);
                }
                else
                {
                    mReady.push_back(successor);
                    if (mTasks[successor].buildsSubgraph && !mGpuValuesReady[successor])
                    {
                        ++mReadyGpuBuilds;
                    }
                }
            }
        }
    }

    void TaskExecutionState::beginGpu(PreparedGpuLaunchGroup launchGroup) noexcept
    {
        const uint64_t launchGroupId = launchGroup.id;
        auto gpu = eastl::make_shared<GpuGraphExecution>(mRuntime, eastl::move(launchGroup.fragments),
            [self = shared_from_this()](uint32_t index) { self->gpuValueReady(index); },
            [self = shared_from_this(), launchGroupId](ExecutionStatus status, const char *diagnostic)
            {
                self->gpuFinished(launchGroupId, status, diagnostic);
            });
        bool cancelled = false;
        {
            std::lock_guard lock(mMutex);
            cancelled = mStopStatus != ExecutionStatus::Pending;
            if (!cancelled)
            {
                for (auto &active : mActiveGpuLaunchGroups)
                {
                    if (active.id == launchGroupId)
                    {
                        active.execution = gpu;
                        break;
                    }
                }
            }
        }
        if (cancelled)
        {
            gpu.reset();
            gpuFinished(launchGroupId, ExecutionStatus::Succeeded, "");
            return;
        }
        gpu->start();
    }

    void TaskExecutionState::gpuValueReady(uint32_t index) noexcept
    {
        eastl::shared_ptr<TaskRuntimeState> runtime;
        bool shouldScheduleOffload = false;
        {
            std::lock_guard lock(mMutex);
            if (mStopStatus != ExecutionStatus::Pending || mGpuValuesReady[index])
            {
                return;
            }
            mGpuValuesReady[index] = true;
            mReady.push_back(index);
            const uint32_t maxInFlight = mRuntime->maximumInFlight();
            if (!mGpuValueReadyDispatchScheduled && !mDispatching &&
                (mInFlight < maxInFlight || !mPendingGpuFragments.empty()))
            {
                mGpuValueReadyDispatchScheduled = true;
                ++mInFlight;
                runtime = mRuntime;
                shouldScheduleOffload = true;
            }
        }
        if (!shouldScheduleOffload)
        {
            return;
        }
        ExecutorTask task([self = shared_from_this()] { self->dispatchGpuValueReady(); });
        if (!runtime || runtime->schedule(eastl::move(task)) != ScheduleResult::Accepted)
        {
            dispatchGpuValueReady();
        }
    }

    void TaskExecutionState::dispatchGpuValueReady() noexcept
    {
        bool terminal = false;
        {
            std::lock_guard lock(mMutex);
            mGpuValueReadyDispatchScheduled = false;
            --mInFlight;
            terminal = finishLocked();
        }
        completeOrDispatch(terminal);
    }

    void TaskExecutionState::gpuFinished(uint64_t launchGroupId, ExecutionStatus status, const char *diagnostic) noexcept
    {
        {
            std::lock_guard lock(mMutex);
            ++mInFlight;
        }
        ExecutorTask task([self = shared_from_this(), launchGroupId, status, diagnostic]
        {
            self->finishGpu(launchGroupId, status, diagnostic);
        });
        if (mRuntime->schedule(eastl::move(task)) != ScheduleResult::Accepted)
        {
            finishGpu(
                launchGroupId,
                status != ExecutionStatus::Succeeded ? status : ExecutionStatus::Failed,
                (diagnostic != nullptr && diagnostic[0] != '\0') ? diagnostic : "Task executor rejected GPU completion continuation.");
        }
    }

    void TaskExecutionState::finishGpu(uint64_t launchGroupId, ExecutionStatus status, const char *diagnostic) noexcept
    {
        bool terminal;
        uint64_t finishedGlobalId = 0;
        eastl::shared_ptr<GpuGraphExecution> completedGpu;
        eastl::vector<eastl::shared_ptr<GpuGraphExecution>> failedGpus;
        eastl::vector<eastl::shared_ptr<TaskExecutionState>> failedChildren;
        {
            std::lock_guard lock(mMutex);
            recordFailureLocked(status, diagnostic);
            for (auto it = mActiveGpuLaunchGroups.begin(); it != mActiveGpuLaunchGroups.end(); ++it)
            {
                if (it->id == launchGroupId)
                {
                    for (uint32_t index : it->deferredNodes)
                    {
                        if (!mGpuValuesReady[index])
                        {
                            --mRemaining;
                            mGpuResolvers[index] = nullptr;
                            if (mStopStatus == ExecutionStatus::Pending)
                            {
                                mStopStatus = ExecutionStatus::Failed;
                                mDiagnostic = "GPU launch group completed without its observable result.";
                            }
                        }
                    }
                    finishedGlobalId = it->globalId;
                    completedGpu = eastl::move(it->execution);
                    mActiveGpuLaunchGroups.erase(it);
                    break;
                }
            }
            if (mStopStatus != ExecutionStatus::Pending)
            {
                collectActiveHandlesLocked(failedGpus, failedChildren);
            }
            else if (!mBlockedTaskSubgraphs.empty())
            {
                size_t writePos = 0;
                for (size_t i = 0; i < mBlockedTaskSubgraphs.size(); ++i)
                {
                    const uint32_t nodeIdx = mBlockedTaskSubgraphs[i];
                    if (!hasUnfinishedGpuAncestorLocked(nodeIdx))
                    {
                        mReady.push_back(nodeIdx);
                    }
                    else
                    {
                        mBlockedTaskSubgraphs[writePos++] = nodeIdx;
                    }
                }
                mBlockedTaskSubgraphs.resize(writePos);
            }
            --mInFlight;
            terminal = finishLocked();
        }
        completedGpu.reset();
        releaseSharedGpuGroupAndWake(finishedGlobalId);
        cancelActiveHandles(failedGpus, eastl::move(failedChildren));
        completeOrDispatch(terminal);
    }

    void TaskExecutionState::scheduleFailed(uint32_t index, ScheduleResult result, bool claimedGpuBuild) noexcept
    {
        {
            std::lock_guard lock(mMutex);
            if (mStopStatus == ExecutionStatus::Pending)
            {
                mStopStatus = index == Preparation ? ExecutionStatus::Rejected : ExecutionStatus::Failed;
                mDiagnostic = result == ScheduleResult::Stopping ? "Task executor is stopping." : "Task executor could not accept ready work.";
            }
        }
        finish(index, {}, false, claimedGpuBuild);
    }

    bool TaskExecutionState::finishLocked() noexcept
    {
        if (terminalLocked() || mInFlight != 0 || !mActiveGpuLaunchGroups.empty() || !mActiveChildExecutions.empty())
        {
            return false;
        }
        if (mStopStatus != ExecutionStatus::Pending)
        {
            mStatus = mStopStatus;
            return true;
        }
        if (mPrepared && mRemaining == 0 && mPendingGpuFragments.empty() && mBlockedTaskSubgraphs.empty())
        {
            mFinalResult = mResolveOutput ? mResolveOutput(mResults[mOutput]) : eastl::move(mResults[mOutput]);
            mStatus = ExecutionStatus::Succeeded;
            return true;
        }
        return false;
    }

    bool TaskExecutionState::prepareTerminalStep(ChildCompletionStep &outStep) noexcept
    {
        releaseContainerMemory(mTasks);
        releaseContainerMemory(mSuccessors);
        releaseContainerMemory(mPending);
        releaseContainerMemory(mReady);
        releaseContainerMemory(mBlockedTaskSubgraphs);
        releaseContainerMemory(mResults);
        mResolveOutput = nullptr;
        releaseContainerMemory(mPendingGpuFragments);
        releaseContainerMemory(mGpuResolvers);
        releaseContainerMemory(mGpuValuesReady);
        releaseContainerMemory(mActiveGpuLaunchGroups);
        releaseContainerMemory(mActiveChildExecutions);

        if (mParent)
        {
            outStep.parent = eastl::move(mParent);
            outStep.parentNodeIndex = mParentNodeIndex;
            outStep.childId = mChildId;
            outStep.finalResult = eastl::move(mFinalResult);
            {
                std::lock_guard lock(mMutex);
                outStep.status = mStatus;
                outStep.diagnostic = mDiagnostic;
                mTerminalPublished = true;
                mRuntime.reset();
            }
            return true;
        }

        eastl::shared_ptr<TaskRuntimeState> runtime;
        {
            std::lock_guard lock(mMutex);
            runtime = mRuntime;
        }
        runtime->beginCallbackDrain();
        if (mOwnsRuntimeAdmission)
        {
            runtime->complete();
        }
        {
            std::lock_guard lock(mMutex);
            mTerminalPublished = true;
            mRuntime.reset();
        }
        runtime->notifyCondition(mCompleted);
        runtime->endCallbackDrain();
        return false;
    }

    void TaskExecutionState::notifyTerminal() noexcept
    {
        TaskExecutionState *current = this;
        eastl::shared_ptr<TaskExecutionState> keepCurrentAlive;
        for (;;)
        {
            ChildCompletionStep step;
            if (!current->prepareTerminalStep(step))
            {
                return;
            }
            auto parent = step.parent;
            bool parentTerminal = false;
            parent->applyChildCompletionStep(eastl::move(step), parentTerminal);
            if (!parentTerminal)
            {
                return;
            }
            keepCurrentAlive = eastl::move(parent);
            current = keepCurrentAlive.get();
        }
    }

    bool TaskExecutionState::terminalLocked() const noexcept
    {
        return mStatus != ExecutionStatus::Pending && mStatus != ExecutionStatus::Running;
    }
}
