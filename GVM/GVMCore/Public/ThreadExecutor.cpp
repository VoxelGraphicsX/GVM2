#include "ThreadExecutor.hpp"

#include <EASTL/algorithm.h>
#include <GVMRHI/GVMAssert.hpp>

namespace GVM::Core
{
    namespace
    {
        /// Tracks the active worker identity bound to the current OS thread.
        struct WorkerThreadTag
        {
            const ThreadExecutor *owner = nullptr;
            uint32_t index = UINT32_MAX;
        };

        /// Decrements the executor's active-producer counter when leaving a scheduling scope,
        /// waking sleeping workers if shutdown is waiting for the last concurrent producer to drain.
        struct ProducerGuard
        {
            std::atomic<uint32_t> &counter;
            const std::atomic<bool> &stopping;
            std::mutex &wakeMutex;
            std::condition_variable &wakeCv;

            ~ProducerGuard()
            {
                if (counter.fetch_sub(1, std::memory_order_seq_cst) == 1 &&
                    stopping.load(std::memory_order_seq_cst))
                {
                    {
                        std::lock_guard lock(wakeMutex);
                    }
                    wakeCv.notify_all();
                }
            }
        };

        thread_local WorkerThreadTag tCurrentWorker;
    } // namespace

    /// Shuts down already-started worker threads if constructor thread launch throws.
    struct ThreadExecutor::StartupShutdownGuard
    {
        ThreadExecutor *executor = nullptr;
        ~StartupShutdownGuard()
        {
            if (executor != nullptr)
            {
                executor->shutdown();
            }
        }
    };

    ThreadExecutor::ThreadExecutor(uint32_t workerCount, uint32_t maximumQueuedTasks)
        : mMaximumQueuedTasks(maximumQueuedTasks)
    {
        GVM_REQUIRE(maximumQueuedTasks != 0u, "ThreadExecutor requires a nonzero queue capacity.");
        if (workerCount == 0)
        {
            workerCount = eastl::max(1u, std::thread::hardware_concurrency());
        }
        mQueues.reserve(workerCount);
        for (uint32_t index = 0; index < workerCount; ++index)
        {
            mQueues.push_back(eastl::make_unique<WorkerQueue>());
        }
        mWorkers.reserve(workerCount);
        StartupShutdownGuard startupGuard{this};
        for (uint32_t index = 0; index < workerCount; ++index)
        {
            mWorkers.emplace_back(&ThreadExecutor::consume, this, index);
        }
        startupGuard.executor = nullptr;
    }

    ThreadExecutor::~ThreadExecutor()
    {
        shutdown();
    }

    size_t ThreadExecutor::reserveCapacity(size_t desired) noexcept
    {
        if (desired == 0)
        {
            return 0;
        }
        if (mMaximumQueuedTasks == std::numeric_limits<uint32_t>::max())
        {
            return desired;
        }
        size_t current = mReservedCount.load(std::memory_order_relaxed);
        for (;;)
        {
            if (current >= mMaximumQueuedTasks)
            {
                return 0;
            }
            const size_t available = mMaximumQueuedTasks - current;
            const size_t take = desired < available ? desired : available;
            if (mReservedCount.compare_exchange_weak(
                    current,
                    current + take,
                    std::memory_order_acq_rel,
                    std::memory_order_relaxed))
            {
                return take;
            }
        }
    }

    void ThreadExecutor::wakeWorkers(size_t count) noexcept
    {
        const uint32_t sleeping = mSleepingWorkers.load(std::memory_order_seq_cst);
        if (sleeping == 0 || count == 0)
        {
            return;
        }
        {
            std::lock_guard lock(mWakeMutex);
        }
        if (count >= mWorkers.size() || count >= sleeping)
        {
            mWakeCv.notify_all();
        }
        else
        {
            for (size_t i = 0; i < count; ++i)
            {
                mWakeCv.notify_one();
            }
        }
    }

    ScheduleResult ThreadExecutor::trySchedule(ExecutorTask task) noexcept
    {
        if (!task)
        {
            return ScheduleResult::Unavailable;
        }
        mActiveProducers.fetch_add(1, std::memory_order_seq_cst);
        ProducerGuard guard{mActiveProducers, mStopping, mWakeMutex, mWakeCv};

        if (mStopping.load(std::memory_order_seq_cst))
        {
            return ScheduleResult::Stopping;
        }
        if (reserveCapacity(1u) == 0u)
        {
            return ScheduleResult::Unavailable;
        }
        enqueueReservedBatch(&task, 1u);
        wakeWorkers(1u);
        return ScheduleResult::Accepted;
    }

    void ThreadExecutor::enqueueReservedBatch(ExecutorTask *tasks, size_t reserved) noexcept
    {
        const uint32_t queueCount = static_cast<uint32_t>(mQueues.size());
        const bool isLocalWorker = tCurrentWorker.owner == this && tCurrentWorker.index < queueCount;
        if (isLocalWorker)
        {
            auto &localQueue = *mQueues[tCurrentWorker.index];
            std::lock_guard lock(localQueue.mutex);
            for (size_t index = 0; index < reserved; ++index)
            {
                localQueue.tasks.push_back(std::move(tasks[index]));
            }
            mQueuedCount.fetch_add(reserved, std::memory_order_seq_cst);
            return;
        }
        const uint32_t startQueue = mNextQueue.fetch_add(static_cast<uint32_t>(reserved), std::memory_order_relaxed) % queueCount;
        const size_t basePerQueue = reserved / queueCount;
        const size_t remainder = reserved % queueCount;
        size_t pushed = 0;
        for (uint32_t queueOffset = 0; queueOffset < queueCount && pushed < reserved; ++queueOffset)
        {
            const size_t quota = basePerQueue + (queueOffset < remainder ? 1u : 0u);
            if (quota == 0)
            {
                break;
            }
            const uint32_t target = (startQueue + queueOffset) % queueCount;
            std::lock_guard lock(mQueues[target]->mutex);
            const size_t chunkEnd = pushed + quota;
            for (; pushed < chunkEnd; ++pushed)
            {
                mQueues[target]->tasks.push_back(std::move(tasks[pushed]));
            }
            mQueuedCount.fetch_add(quota, std::memory_order_seq_cst);
        }
    }

    size_t ThreadExecutor::scheduleBatch(ExecutorTask *tasks, size_t count) noexcept
    {
        if (tasks == nullptr || count == 0)
        {
            return 0;
        }
        mActiveProducers.fetch_add(1, std::memory_order_seq_cst);
        ProducerGuard guard{mActiveProducers, mStopping, mWakeMutex, mWakeCv};

        if (mStopping.load(std::memory_order_seq_cst))
        {
            return 0;
        }
        size_t validCount = 0;
        while (validCount < count && static_cast<bool>(tasks[validCount]))
        {
            ++validCount;
        }
        if (validCount == 0)
        {
            return 0;
        }
        const size_t reserved = reserveCapacity(validCount);
        if (reserved == 0)
        {
            return 0;
        }
        enqueueReservedBatch(tasks, reserved);
        wakeWorkers(reserved);
        return reserved;
    }

    uint32_t ThreadExecutor::concurrency() const noexcept
    {
        return static_cast<uint32_t>(mWorkers.size());
    }

    bool ThreadExecutor::popFromQueue(
        WorkerQueue &queue, bool fromBack, bool tryLock, bool bounded, ExecutorTask &outTask) noexcept
    {
        std::unique_lock lock(queue.mutex, std::defer_lock);
        if (tryLock ? !lock.try_lock() : (lock.lock(), false))
        {
            return false;
        }
        if (queue.tasks.empty())
        {
            return false;
        }
        if (fromBack)
        {
            outTask = std::move(queue.tasks.back());
            queue.tasks.pop_back();
        }
        else
        {
            outTask = std::move(queue.tasks.front());
            queue.tasks.pop_front();
        }
        mQueuedCount.fetch_sub(1, std::memory_order_release);
        if (bounded)
        {
            mReservedCount.fetch_sub(1, std::memory_order_release);
        }
        return true;
    }

    bool ThreadExecutor::tryPopOrSteal(uint32_t workerIndex, ExecutorTask &outTask) noexcept
    {
        const uint32_t queueCount = static_cast<uint32_t>(mQueues.size());
        const bool bounded = mMaximumQueuedTasks != std::numeric_limits<uint32_t>::max();
        if (popFromQueue(*mQueues[workerIndex], true, false, bounded, outTask))
        {
            return true;
        }
        for (const bool tryLockOnly : {true, false})
        {
            for (uint32_t offset = 1u; offset < queueCount; ++offset)
            {
                const uint32_t victimIndex = (workerIndex + offset) % queueCount;
                if (popFromQueue(*mQueues[victimIndex], false, tryLockOnly, bounded, outTask))
                {
                    return true;
                }
            }
        }
        return false;
    }

    void ThreadExecutor::consume(uint32_t workerIndex)
    {
        tCurrentWorker = {this, workerIndex};
        for (;;)
        {
            ExecutorTask task;
            if (tryPopOrSteal(workerIndex, task))
            {
                task.execute();
                continue;
            }
            if (mStopping.load(std::memory_order_seq_cst) &&
                mActiveProducers.load(std::memory_order_seq_cst) == 0 &&
                mQueuedCount.load(std::memory_order_seq_cst) == 0)
            {
                return;
            }
            mSleepingWorkers.fetch_add(1, std::memory_order_seq_cst);
            if (mQueuedCount.load(std::memory_order_seq_cst) == 0 &&
                !(mStopping.load(std::memory_order_seq_cst) && mActiveProducers.load(std::memory_order_seq_cst) == 0))
            {
                std::unique_lock lock(mWakeMutex);
                mWakeCv.wait(lock, [this]
                {
                    return (mStopping.load(std::memory_order_seq_cst) &&
                               mActiveProducers.load(std::memory_order_seq_cst) == 0) ||
                        mQueuedCount.load(std::memory_order_seq_cst) > 0;
                });
            }
            mSleepingWorkers.fetch_sub(1, std::memory_order_seq_cst);
        }
    }

    void ThreadExecutor::shutdown() noexcept
    {
        std::lock_guard shutdownLock(mShutdownMutex);
        mStopping.store(true, std::memory_order_seq_cst);
        while (mActiveProducers.load(std::memory_order_seq_cst) != 0)
        {
            std::this_thread::yield();
        }
        {
            std::lock_guard lock(mWakeMutex);
        }
        mWakeCv.notify_all();
        for (auto &worker : mWorkers)
        {
            if (worker.joinable())
            {
                worker.join();
            }
        }
    }
}
