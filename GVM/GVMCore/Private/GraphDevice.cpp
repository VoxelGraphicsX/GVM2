#include "GraphDevice.hpp"
#include <EASTL/algorithm.h>
#include <EASTL/fixed_vector.h>
#include <GVMRHI/GVMAssert.hpp>

namespace GVM::Core::Private
{
    namespace
    {
        /** Invokes and immediately clears every non-empty completion callback in callbacks. */
        void invokeAndClearCallbacks(eastl::vector<eastl::function<void()>> &callbacks) noexcept
        {
            for (auto &callback : callbacks)
            {
                if (callback)
                {
                    callback();
                    callback = nullptr;
                }
            }
        }
    } // namespace

    GraphDevice::GraphDevice(RHI::DeviceImpl &device)
        : mDevice(device)
    {
        mQueues.push_back(device.getQueue({.prefer = RHI::QueuePreference::Graphics}));
        GVM_REQUIRE(mQueues.front() != nullptr, "GPU graph runtime requires a graphics-capable queue.");
        for (const auto preference : {RHI::QueuePreference::Compute, RHI::QueuePreference::Transfer})
        {
            auto *candidate = device.getQueue({.prefer = preference});
            GVM_REQUIRE(candidate != nullptr, "GPU graph requires a compatible queue for each pass kind.");
            const auto found = eastl::find(mQueues.begin(), mQueues.end(), candidate);
            const auto index = static_cast<uint32_t>(found - mQueues.begin());
            if (found == mQueues.end())
            {
                mQueues.push_back(candidate);
            }
            (preference == RHI::QueuePreference::Compute ? mCandidates.compute : mCandidates.transfer) = index;
        }
    }

    GraphDevice::~GraphDevice()
    {
        std::thread toJoin;
        {
            std::lock_guard lock(mBridgeMutex);
            mBridgeStopping = true;
            if (mBridgeInKernelWait && mHostTimeline.isValid())
            {
                (void)mHostTimeline.signal();
            }
            mBridgeCv.notify_all();
            if (mBridgeThread.joinable())
            {
                toJoin = std::move(mBridgeThread);
            }
        }
        if (toJoin.joinable())
        {
            toJoin.join();
        }
    }

    eastl::shared_ptr<GraphDevice> GraphDevice::acquire(RHI::DeviceImpl &device)
    {
        static std::mutex registryMutex;
        static eastl::vector<eastl::weak_ptr<GraphDevice>> devices;
        std::lock_guard lock(registryMutex);
        for (auto current = devices.begin(); current != devices.end();)
        {
            if (const auto retained = current->lock())
            {
                if (&retained->mDevice == &device)
                {
                    return retained;
                }
                ++current;
            }
            else
            {
                current = devices.erase(current);
            }
        }
        auto result = eastl::shared_ptr<GraphDevice>(new GraphDevice(device));
        devices.push_back(result);
        return result;
    }

    RHI::DeviceImpl &GraphDevice::device() const { return mDevice; }
    RHI::Queue GraphDevice::queue(uint32_t index) const
    {
        GVM_REQUIRE(index < mQueues.size(), "GraphDevice::queue index out of range.");
        return mQueues[index];
    }
    PassQueues GraphDevice::candidates() const { return mCandidates; }

    uint32_t GraphDevice::queueLoad(uint32_t index) const
    {
        return index < mQueueLoads.size() ? mQueueLoads[index].load(std::memory_order_relaxed) : 0u;
    }

    void GraphDevice::retainQueueLoad(uint32_t index)
    {
        if (index < mQueueLoads.size())
        {
            mQueueLoads[index].fetch_add(1u, std::memory_order_relaxed);
        }
    }

    void GraphDevice::releaseQueueLoad(uint32_t index)
    {
        if (index < mQueueLoads.size())
        {
            mQueueLoads[index].fetch_sub(1u, std::memory_order_relaxed);
        }
    }

    std::unique_lock<std::mutex> GraphDevice::lockQueue(uint32_t index)
    {
        GVM_REQUIRE(index < mQueues.size() && index < mQueueMutexes.size(), "GraphDevice queue index out of range.");
        return std::unique_lock<std::mutex>(mQueueMutexes[index]);
    }

    bool GraphDevice::hasPendingCompletionsLocked() const noexcept
    {
        for (const auto &queueEntries : mPendingCompletions)
        {
            if (!queueEntries.empty())
            {
                return true;
            }
        }
        return false;
    }

    void GraphDevice::awaitSubmission(
        uint32_t queueIndex,
        RHI::Submission submission,
        eastl::function<void()> callback)
    {
        if (!callback)
        {
            return;
        }
        if (!submission.isValid())
        {
            callback();
            return;
        }
        if (submission.hasNativeCompletionCallback())
        {
            if (submission.tryAddNativeCompletionCallback(callback))
            {
                return;
            }
        }
        if (submission.isComplete())
        {
            callback();
            return;
        }

        GVM_REQUIRE(queueIndex < mPendingCompletions.size(), "GraphDevice::awaitSubmission queue index out of range.");
        const uint64_t serial = submission.timelineValue();
        bool fireInline = false;
        {
            std::lock_guard lock(mBridgeMutex);
            if (mBridgeStopping)
            {
                fireInline = true;
            }
            else
            {
                if (!mBridgeStarted)
                {
                    mHostTimeline = mDevice.createHostTimeline();
                    mBridgeThread = std::thread(&GraphDevice::runCompletionBridge, this);
                    mBridgeStarted = true;
                }
                auto &entries = mPendingCompletions[queueIndex];
                auto pos = entries.end();
                while (pos != entries.begin())
                {
                    auto prev = pos;
                    --prev;
                    if (prev->serial <= serial)
                    {
                        break;
                    }
                    pos = prev;
                }
                entries.insert(pos, PendingCompletion{serial, eastl::move(submission), eastl::move(callback)});
                const uint64_t newMin = entries.front().serial;
                if (mBridgeInKernelWait && newMin < mWaitedMinSerial[queueIndex] && mHostTimeline.isValid())
                {
                    (void)mHostTimeline.signal();
                }
                else if (!mBridgeInKernelWait)
                {
                    mBridgeCv.notify_one();
                }
            }
        }
        if (fireInline && callback)
        {
            callback();
        }
    }

    void GraphDevice::runCompletionBridge() noexcept
    {
        for (;;)
        {
            eastl::fixed_vector<RHI::Submission, 3, true> activeSubmissions;
            uint64_t hostTarget = 0;
            {
                std::unique_lock lock(mBridgeMutex);
                mBridgeCv.wait(lock, [this] { return mBridgeStopping || hasPendingCompletionsLocked(); });
                if (mBridgeStopping)
                {
                    break;
                }
                mWaitedMinSerial.fill(std::numeric_limits<uint64_t>::max());
                for (size_t q = 0; q < mPendingCompletions.size(); ++q)
                {
                    if (!mPendingCompletions[q].empty())
                    {
                        activeSubmissions.push_back(mPendingCompletions[q].front().submission);
                        mWaitedMinSerial[q] = mPendingCompletions[q].front().serial;
                    }
                }
                hostTarget = mHostTimeline.isValid() ? (mHostTimeline.currentValue() + 1u) : 0u;
                mBridgeInKernelWait = true;
            }

            (void)RHI::waitAny(
                eastl::span<const RHI::Submission>(activeSubmissions.data(), activeSubmissions.size()),
                mHostTimeline.isValid() ? &mHostTimeline : nullptr,
                hostTarget);

            eastl::vector<eastl::function<void()>> ready;
            {
                std::lock_guard lock(mBridgeMutex);
                mBridgeInKernelWait = false;
                mWaitedMinSerial.fill(std::numeric_limits<uint64_t>::max());
                for (auto &entries : mPendingCompletions)
                {
                    while (!entries.empty() && entries.front().submission.isComplete())
                    {
                        ready.push_back(eastl::move(entries.front().callback));
                        entries.pop_front();
                    }
                }
            }
            invokeAndClearCallbacks(ready);
        }

        eastl::vector<eastl::function<void()>> remaining;
        {
            std::lock_guard lock(mBridgeMutex);
            for (auto &entries : mPendingCompletions)
            {
                while (!entries.empty())
                {
                    remaining.push_back(eastl::move(entries.front().callback));
                    entries.pop_front();
                }
            }
        }
        invokeAndClearCallbacks(remaining);
    }
} // namespace GVM::Core::Private
