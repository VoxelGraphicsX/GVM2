#pragma once

#include "ITaskExecutor.hpp"
#include <GVMRHI/GVMAssert.hpp>
#include <marl/event.h>
#include <marl/scheduler.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <concepts>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>
#include <new>
#include <type_traits>

namespace GVM::Core
{
    namespace Detail
    {
        template <typename SchedulerT>
        concept HasMarlCurrentScheduler = requires {
            { SchedulerT::get() } -> std::convertible_to<SchedulerT *>;
        };

        /// Returns the marl::Scheduler currently bound to the calling OS thread, or nullptr if unbound.
        template <typename SchedulerT>
        SchedulerT *boundScheduler() noexcept
        {
            if constexpr (HasMarlCurrentScheduler<SchedulerT>)
            {
                return SchedulerT::get();
            }
            else
            {
                return nullptr;
            }
        }

        /// Prepends node to an intrusive doubly-linked list guarded by the caller's mutex.
        template <typename NodeT>
        void linkIntrusiveNode(NodeT *&head, NodeT *node) noexcept
        {
            node->prev = nullptr;
            node->next = head;
            if (head != nullptr)
            {
                head->prev = node;
            }
            head = node;
        }

        /// Unlinks node from an intrusive doubly-linked list guarded by the caller's mutex.
        template <typename NodeT>
        void unlinkIntrusiveNode(NodeT *&head, NodeT *node) noexcept
        {
            if (node->prev != nullptr)
            {
                node->prev->next = node->next;
            }
            else
            {
                head = node->next;
            }
            if (node->next != nullptr)
            {
                node->next->prev = node->prev;
            }
            node->prev = nullptr;
            node->next = nullptr;
        }
    } // namespace Detail

    /// Optional header-only adapter allowing callers who provide marl to run GVM TaskRuntime on a marl::Scheduler.
    class MarlTaskExecutor final : public ITaskExecutor
    {
    public:
        explicit MarlTaskExecutor(
            marl::Scheduler &scheduler,
            uint32_t reportedConcurrency = 0,
            marl::Task::Flags taskFlags = marl::Task::Flags::None) noexcept
            : mScheduler(scheduler),
              mConcurrency(reportedConcurrency != 0 ? reportedConcurrency : defaultConcurrency(scheduler)),
              mTaskFlags(taskFlags)
        {
        }

        ~MarlTaskExecutor() override
        {
            shutdown();
            std::lock_guard waiterLock(mWaitersMutex);
            while (mFreeWaiters != nullptr)
            {
                FiberWaiter *next = mFreeWaiters->next;
                delete mFreeWaiters;
                mFreeWaiters = next;
            }
        }

        MarlTaskExecutor(const MarlTaskExecutor &) = delete;
        MarlTaskExecutor &operator=(const MarlTaskExecutor &) = delete;

        ScheduleResult trySchedule(ExecutorTask task) noexcept override
        {
            if (!task)
            {
                return ScheduleResult::Unavailable;
            }
            return enqueueTasks(&task, 1u) == 1u ? ScheduleResult::Accepted : ScheduleResult::Stopping;
        }

        size_t scheduleBatch(ExecutorTask *tasks, size_t count) noexcept override
        {
            const size_t validCount = countLeadingValidTasks(tasks, count);
            return validCount == 0u ? 0u : enqueueTasks(tasks, validCount);
        }

        uint32_t concurrency() const noexcept override
        {
            return mConcurrency;
        }

        bool waitCondition(
            std::unique_lock<std::mutex> &lock,
            std::condition_variable &condition,
            uint64_t timeoutNanoseconds,
            WaitPredicate predicate,
            const void *context) const noexcept override
        {
            if (predicate(context))
            {
                return true;
            }
            if (timeoutNanoseconds == 0)
            {
                return false;
            }
            if (Detail::boundScheduler<marl::Scheduler>() == nullptr)
            {
                return ITaskExecutor::waitCondition(lock, condition, timeoutNanoseconds, predicate, context);
            }

            FiberWaiter *waiter = acquireWaiter(condition);
            if (waiter == nullptr)
            {
                return ITaskExecutor::waitCondition(lock, condition, timeoutNanoseconds, predicate, context);
            }
            WaiterReleaseGuard releaseGuard{this, waiter};

            const auto started = std::chrono::steady_clock::now();
            for (;;)
            {
                if (predicate(context))
                {
                    return true;
                }
                if (timeoutNanoseconds == std::numeric_limits<uint64_t>::max())
                {
                    lock.unlock();
                    waiter->event.wait();
                    lock.lock();
                }
                else
                {
                    const auto elapsed = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now() - started).count());
                    if (elapsed >= timeoutNanoseconds)
                    {
                        return false;
                    }
                    constexpr uint64_t kMaxWaitSliceNs = 3'600'000'000'000ull;
                    const auto remaining = std::min(timeoutNanoseconds - elapsed, kMaxWaitSliceNs);
                    lock.unlock();
                    (void)waiter->event.wait_for(std::chrono::nanoseconds(remaining));
                    lock.lock();
                    if (predicate(context))
                    {
                        return true;
                    }
                    const auto afterElapsed = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now() - started).count());
                    if (afterElapsed >= timeoutNanoseconds)
                    {
                        return false;
                    }
                }
            }
        }

        void notifyCondition(std::condition_variable &condition) const noexcept override
        {
            condition.notify_all();
            std::lock_guard waiterLock(mWaitersMutex);
            for (FiberWaiter *w = mWaitersHead; w != nullptr; w = w->next)
            {
                if (w->condition == &condition)
                {
                    w->event.signal();
                }
            }
        }

        /// Marks the executor stopping and drains all accepted tasks. Must not be called from inside a task running on this executor.
        void shutdown() noexcept
        {
            {
                std::lock_guard lock(mDrainMutex);
                mStopping.store(true, std::memory_order_seq_cst);
            }
            std::unique_lock lock(mDrainMutex);
            const auto drained = [](const void *ctx) noexcept -> bool
            {
                return static_cast<const MarlTaskExecutor *>(ctx)->mInFlight.load(std::memory_order_seq_cst) == 0;
            };
            (void)waitCondition(lock, mDrained, std::numeric_limits<uint64_t>::max(), drained, this);
        }

    private:
        struct FiberWaiter
        {
            const std::condition_variable *condition = nullptr;
            marl::Event event{marl::Event::Mode::Auto};
            FiberWaiter *prev = nullptr;
            FiberWaiter *next = nullptr;
        };

        struct WaiterReleaseGuard
        {
            const MarlTaskExecutor *self = nullptr;
            FiberWaiter *node = nullptr;
            ~WaiterReleaseGuard() { self->releaseWaiter(node); }
        };

        FiberWaiter *acquireWaiter(const std::condition_variable &condition) const noexcept
        {
            std::lock_guard waiterLock(mWaitersMutex);
            FiberWaiter *node = mFreeWaiters;
            if (node != nullptr)
            {
                mFreeWaiters = node->next;
                node->event.clear();
            }
            else
            {
                node = new (std::nothrow) FiberWaiter{};
                if (node == nullptr)
                {
                    return nullptr;
                }
            }
            node->condition = &condition;
            Detail::linkIntrusiveNode(mWaitersHead, node);
            return node;
        }

        void releaseWaiter(FiberWaiter *node) const noexcept
        {
            std::lock_guard waiterLock(mWaitersMutex);
            Detail::unlinkIntrusiveNode(mWaitersHead, node);
            node->condition = nullptr;
            node->next = mFreeWaiters;
            mFreeWaiters = node;
        }

        struct alignas(std::max_align_t) BatchBlock
        {
            struct Slot
            {
                BatchBlock *block = nullptr;
                ExecutorTask task{};
                std::atomic<bool> inFlightOwned{false};

                void releaseSlotInFlight() noexcept
                {
                    if (inFlightOwned.exchange(false, std::memory_order_acq_rel) &&
                        block != nullptr &&
                        block->executor != nullptr)
                    {
                        block->executor->releaseInFlight();
                    }
                }
            };

            MarlTaskExecutor *executor = nullptr;
            size_t slotCount = 0;
            std::atomic<size_t> refs{1};

            Slot *slots() noexcept { return reinterpret_cast<Slot *>(this + 1); }

            static BatchBlock *allocate(MarlTaskExecutor *exec, size_t count) noexcept
            {
                static_assert(alignof(BatchBlock) >= alignof(Slot));
                static_assert(sizeof(BatchBlock) % alignof(Slot) == 0);
                if (count > (std::numeric_limits<size_t>::max() - sizeof(BatchBlock)) / sizeof(Slot))
                {
                    return nullptr;
                }
                const size_t totalBytes = sizeof(BatchBlock) + count * sizeof(Slot);
                void *raw = ::operator new(totalBytes, std::align_val_t{alignof(BatchBlock)}, std::nothrow);
                if (raw == nullptr)
                {
                    return nullptr;
                }
                auto *block = ::new (raw) BatchBlock{exec, count, 1};
                Slot *items = block->slots();
                for (size_t i = 0; i < count; ++i)
                {
                    ::new (static_cast<void *>(&items[i])) Slot{block, ExecutorTask{}, false};
                }
                return block;
            }

            void retain() noexcept { refs.fetch_add(1, std::memory_order_relaxed); }

            void release() noexcept
            {
                if (refs.fetch_sub(1, std::memory_order_acq_rel) == 1)
                {
                    Slot *items = slots();
                    for (size_t i = 0; i < slotCount; ++i)
                    {
                        items[i].releaseSlotInFlight();
                        items[i].~Slot();
                    }
                    this->~BatchBlock();
                    ::operator delete(static_cast<void *>(this), std::align_val_t{alignof(BatchBlock)});
                }
            }
        };

        class SlotHandle final
        {
        public:
            SlotHandle() noexcept = default;
            explicit SlotHandle(BatchBlock::Slot *slot) noexcept : mSlot(slot) {}
            SlotHandle(const SlotHandle &other) noexcept : mSlot(other.mSlot)
            {
                if (mSlot != nullptr)
                {
                    mSlot->block->retain();
                }
            }
            SlotHandle(SlotHandle &&other) noexcept : mSlot(other.mSlot) { other.mSlot = nullptr; }
            SlotHandle &operator=(const SlotHandle &other) noexcept
            {
                SlotHandle copy(other);
                std::swap(mSlot, copy.mSlot);
                return *this;
            }
            SlotHandle &operator=(SlotHandle &&other) noexcept
            {
                SlotHandle moved(std::move(other));
                std::swap(mSlot, moved.mSlot);
                return *this;
            }
            ~SlotHandle()
            {
                if (mSlot != nullptr)
                {
                    mSlot->block->release();
                }
            }
            void operator()() const noexcept
            {
                if (mSlot != nullptr && mSlot->task)
                {
                    mSlot->task.execute();
                    mSlot->releaseSlotInFlight();
                }
            }

        private:
            BatchBlock::Slot *mSlot = nullptr;
        };

        size_t enqueueTasks(ExecutorTask *tasks, size_t count) noexcept
        {
            if (mStopping.load(std::memory_order_acquire))
            {
                return 0u;
            }
            GVM_REQUIRE((static_cast<uint32_t>(mTaskFlags) & static_cast<uint32_t>(marl::Task::Flags::SameThread)) == 0u ||
                       Detail::boundScheduler<marl::Scheduler>() == &mScheduler,
                       "MarlTaskExecutor::SameThread requires calling thread to be bound to mScheduler.");
            mInFlight.fetch_add(count, std::memory_order_seq_cst);
            if (mStopping.load(std::memory_order_seq_cst))
            {
                releaseInFlightCount(count);
                return 0u;
            }
            BatchBlock *block = BatchBlock::allocate(this, count);
            if (block == nullptr)
            {
                releaseInFlightCount(count);
                return 0u;
            }
            for (size_t index = 0u; index < count; ++index)
            {
                BatchBlock::Slot &slot = block->slots()[index];
                slot.task = std::move(tasks[index]);
                slot.inFlightOwned.store(true, std::memory_order_relaxed);
                block->retain();
                SlotHandle handle(&slot);
                mScheduler.enqueue(marl::Task(std::move(handle), mTaskFlags));
            }
            block->release();
            return count;
        }

        static uint32_t defaultConcurrency(const marl::Scheduler &scheduler) noexcept
        {
            const int count = scheduler.config().workerThread.count;
            return count > 0 ? static_cast<uint32_t>(count) : 1u;
        }

        static size_t countLeadingValidTasks(const ExecutorTask *tasks, size_t count) noexcept
        {
            if (tasks == nullptr)
            {
                return 0;
            }
            size_t validCount = 0;
            while (validCount < count && static_cast<bool>(tasks[validCount]))
            {
                ++validCount;
            }
            return validCount;
        }

        void releaseInFlightCount(size_t count) noexcept
        {
            if (count == 0u)
            {
                return;
            }
            uint64_t current = mInFlight.load(std::memory_order_acquire);
            while (current > count)
            {
                if (mInFlight.compare_exchange_weak(
                        current, current - count, std::memory_order_acq_rel, std::memory_order_acquire))
                {
                    return;
                }
            }
            std::lock_guard lock(mDrainMutex);
            const uint64_t prev = mInFlight.fetch_sub(count, std::memory_order_seq_cst);
            if (mStopping.load(std::memory_order_relaxed) && (prev - count) == 0u)
            {
                notifyCondition(mDrained);
            }
        }

        void releaseInFlight() noexcept { releaseInFlightCount(1u); }

        marl::Scheduler &mScheduler;
        uint32_t mConcurrency;
        marl::Task::Flags mTaskFlags;
        std::atomic<bool> mStopping{false};
        std::atomic<uint64_t> mInFlight{0};
        mutable std::mutex mWaitersMutex;
        mutable FiberWaiter *mWaitersHead = nullptr;
        mutable FiberWaiter *mFreeWaiters = nullptr;
        std::mutex mDrainMutex;
        std::condition_variable mDrained;
    };
} // namespace GVM::Core
