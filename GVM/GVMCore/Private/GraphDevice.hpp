#pragma once
#include <GVMRHI/GVMRHI.hpp>
#include <EASTL/deque.h>
#include <EASTL/functional.h>
#include <EASTL/shared_ptr.h>
#include <array>
#include <atomic>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <thread>
#include "PassSchedule.hpp"

namespace GVM::Core::Private
{
    /// Serializes native object construction and per-queue submission for graphs sharing one borrowed device.
    class GVM_CORE_TEST_API GraphDevice final
    {
    public:
        /// Stops any active completion bridge before releasing borrowed device state.
        ~GraphDevice();
        /// Acquires the shared graph-side synchronization domain; the RHI device must outlive all graph resources.
        static eastl::shared_ptr<GraphDevice> acquire(RHI::DeviceImpl &device);
        /// Borrows the thread-safe native RHI device.
        RHI::DeviceImpl &device() const;
        /// Returns a deduplicated physical candidate; index zero denotes the canonical graphics queue.
        RHI::Queue queue(uint32_t index = 0) const;
        /// Returns deduplicated candidates used only inside the physical pass planner.
        PassQueues candidates() const;
        /// Returns active planned batch load for one deduplicated queue index.
        uint32_t queueLoad(uint32_t index) const;
        /// Increments active planned batch load for one deduplicated queue index.
        void retainQueueLoad(uint32_t index);
        /// Decrements active planned batch load for one deduplicated queue index.
        void releaseQueueLoad(uint32_t index);
        /// Locks submission on one deduplicated physical queue lane independently of other queues.
        std::unique_lock<std::mutex> lockQueue(uint32_t index);
        /// Routes completion via native RHI push callbacks when supported or a lazy deduplicated RHI::waitAny bridge.
        void awaitSubmission(uint32_t queueIndex, RHI::Submission submission, eastl::function<void()> callback);

    private:
        struct PendingCompletion
        {
            uint64_t serial = 0;
            RHI::Submission submission;
            eastl::function<void()> callback;
        };

        /// Resolves device queue preferences once before worker callbacks are published.
        explicit GraphDevice(RHI::DeviceImpl &device);
        bool hasPendingCompletionsLocked() const noexcept;
        void runCompletionBridge() noexcept;

        RHI::DeviceImpl &mDevice;
        eastl::vector<RHI::Queue> mQueues;
        PassQueues mCandidates;
        std::array<std::mutex, 3> mQueueMutexes;
        std::array<std::atomic<uint32_t>, 3> mQueueLoads{};

        std::mutex mBridgeMutex;
        std::condition_variable mBridgeCv;
        RHI::HostTimeline mHostTimeline;
        std::array<eastl::deque<PendingCompletion>, 3> mPendingCompletions;
        std::array<uint64_t, 3> mWaitedMinSerial{
            std::numeric_limits<uint64_t>::max(),
            std::numeric_limits<uint64_t>::max(),
            std::numeric_limits<uint64_t>::max()};
        std::thread mBridgeThread;
        bool mBridgeStarted = false;
        bool mBridgeInKernelWait = false;
        bool mBridgeStopping = false;
    };
}
