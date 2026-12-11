#include "VKSubmissionTimeline.hpp"
#include "VKDevice.hpp"
#include <EASTL/algorithm.h>
#include <EASTL/fixed_vector.h>
#include <EASTL/vector.h>
#include <functional>

namespace GVM::RHI::Vulkan
{
    namespace
    {
        constexpr uint64_t kMaxSemaphoreStep = 0x3FFFFFFFull;

        /** Computes the steady-clock deadline for a bounded wait timeout, or max() for an infinite wait. */
        std::chrono::steady_clock::time_point computeWaitDeadline(uint64_t timeoutNanoseconds, bool &outInfinite)
        {
            outInfinite = timeoutNanoseconds == std::numeric_limits<uint64_t>::max();
            if (outInfinite)
            {
                return std::chrono::steady_clock::time_point::max();
            }
            const auto now = std::chrono::steady_clock::now();
            const uint64_t maxNs = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::time_point::max() - now).count());
            return now + std::chrono::nanoseconds(eastl::min(timeoutNanoseconds, maxNs));
        }

        /** Computes remaining nanoseconds before deadline; returns false when the deadline has already expired. */
        bool computeRemainingWaitSlice(bool infinite, std::chrono::steady_clock::time_point deadline, uint64_t &outSliceNs)
        {
            if (infinite)
            {
                outSliceNs = std::numeric_limits<uint64_t>::max();
                return true;
            }
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline)
            {
                return false;
            }
            outSliceNs = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - now).count());
            return true;
        }

        /** Checks whether any semaphore in the prefix has reached its required timeline value; fails fast on Vulkan errors. */
        bool checkAnySignaled(
            vk::Device device,
            eastl::span<const vk::Semaphore> semaphores,
            eastl::span<const uint64_t> values,
            size_t count) noexcept
        {
            for (size_t i = 0; i < count; ++i)
            {
                const auto rv = device.getSemaphoreCounterValue(semaphores[i]);
                vkCheck(rv.result, "vkGetSemaphoreCounterValue");
                if (rv.value >= values[i])
                {
                    return true;
                }
            }
            return false;
        }

        /** Computes the bounded next wait step on a host timeline semaphore. */
        uint64_t nextHostWaitStep(uint64_t current, uint64_t target)
        {
            return (target - current > kMaxSemaphoreStep) ? (current + kMaxSemaphoreStep) : target;
        }
    } // namespace

    VKHostTimelineState::VKHostTimelineState(vk::Device device, uint64_t deviceId)
        : mDevice(device), mDeviceId(deviceId)
    {
        const auto typeInfo = vk::SemaphoreTypeCreateInfo{}.setSemaphoreType(vk::SemaphoreType::eTimeline).setInitialValue(0);
        mSemaphore = vkUnwrap(mDevice.createSemaphoreUnique(vk::SemaphoreCreateInfo{}.setPNext(&typeInfo)), "vkCreateSemaphore");
    }

    VKHostTimelineState::~VKHostTimelineState() { close(); }

    void VKHostTimelineState::noteWaitTarget(uint64_t targetValue) const noexcept
    {
        uint64_t observed = mMaxWaitTarget.load(std::memory_order_seq_cst);
        while (observed < targetValue &&
               !mMaxWaitTarget.compare_exchange_weak(observed, targetValue, std::memory_order_seq_cst, std::memory_order_seq_cst))
        {
        }
    }

    bool VKHostTimelineState::isClosed() const noexcept { return mClosed.load(std::memory_order_seq_cst); }
    std::shared_mutex &VKHostTimelineState::lifetimeMutex() const noexcept { return mLifetimeMutex; }
    vk::Semaphore VKHostTimelineState::nativeSemaphore() const noexcept { return mSemaphore.get(); }
    uint64_t VKHostTimelineState::deviceId() const noexcept { return mDeviceId; }
    uint64_t VKHostTimelineState::currentValue() const noexcept { return mCurrentValue.load(std::memory_order_acquire); }

    uint64_t VKHostTimelineState::signal() noexcept
    {
        std::shared_lock lifetimeLock(mLifetimeMutex);
        std::lock_guard signalLock(mSignalMutex);
        if (mClosed.load(std::memory_order_seq_cst))
        {
            return mCurrentValue.load(std::memory_order_acquire);
        }
        const uint64_t next = mCurrentValue.fetch_add(1u, std::memory_order_acq_rel) + 1u;
        if (!mDevice || !mSemaphore)
        {
            return next;
        }
        vkCheck(mDevice.signalSemaphore(vk::SemaphoreSignalInfo{}.setSemaphore(mSemaphore.get()).setValue(next)), "vkSignalSemaphore");
        return next;
    }

    bool VKHostTimelineState::wait(uint64_t targetValue, uint64_t timeoutNanoseconds) const
    {
        if (currentValue() >= targetValue || mClosed.load(std::memory_order_acquire))
        {
            return true;
        }
        if (timeoutNanoseconds == 0u)
        {
            return false;
        }
        bool infinite = false;
        const auto deadline = computeWaitDeadline(timeoutNanoseconds, infinite);

        std::shared_lock lifetimeLock(mLifetimeMutex);
        for (;;)
        {
            const uint64_t current = currentValue();
            if (!mSemaphore || mClosed.load(std::memory_order_acquire) || current >= targetValue)
            {
                return true;
            }
            uint64_t sliceNs = 0u;
            if (!computeRemainingWaitSlice(infinite, deadline, sliceNs))
            {
                return false;
            }
            const uint64_t stepTarget = nextHostWaitStep(current, targetValue);
            noteWaitTarget(stepTarget);
            if (mClosed.load(std::memory_order_seq_cst) || currentValue() >= targetValue)
            {
                return true;
            }
            const vk::Semaphore semaphore = mSemaphore.get();
            const vk::Result waitResult = mDevice.waitSemaphores(vk::SemaphoreWaitInfo{}.setSemaphores(semaphore).setValues(stepTarget), sliceNs);
            if (mClosed.load(std::memory_order_acquire) || currentValue() >= targetValue)
            {
                return true;
            }
            if (waitResult == vk::Result::eTimeout)
            {
                return false;
            }
            vkCheck(waitResult, "vkWaitSemaphores");
        }
    }

    void VKHostTimelineState::close() noexcept
    {
        if (mClosed.exchange(true, std::memory_order_seq_cst))
        {
            return;
        }
        {
            std::shared_lock lifetimeLock(mLifetimeMutex);
            std::lock_guard signalLock(mSignalMutex);
            const uint64_t wakeTarget = eastl::max(mCurrentValue.load(std::memory_order_seq_cst) + 1u, mMaxWaitTarget.load(std::memory_order_seq_cst));
            mCurrentValue.store(wakeTarget, std::memory_order_release);
            if (mDevice && mSemaphore)
            {
                const auto counter = mDevice.getSemaphoreCounterValue(mSemaphore.get());
                if (counter.result == vk::Result::eSuccess)
                {
                    uint64_t signaled = counter.value;
                    while (signaled < wakeTarget)
                    {
                        signaled += eastl::min(wakeTarget - signaled, kMaxSemaphoreStep);
                        if (mDevice.signalSemaphore(vk::SemaphoreSignalInfo{}.setSemaphore(mSemaphore.get()).setValue(signaled)) != vk::Result::eSuccess)
                        {
                            break;
                        }
                    }
                }
            }
        }
        std::unique_lock lifetimeLock(mLifetimeMutex);
        mSemaphore.reset();
        mDevice = nullptr;
    }

    VKSubmissionTimeline::VKSubmissionTimeline(VKDevice &device)
        : mDevice(device.getNativeDevice()), mDeviceId(device.getDeviceId())
    {
        const auto type = vk::SemaphoreTypeCreateInfo{}.setSemaphoreType(vk::SemaphoreType::eTimeline);
        mSemaphore = vkUnwrap(mDevice.createSemaphoreUnique(vk::SemaphoreCreateInfo{}.setPNext(&type)), "vkCreateSemaphore");
    }

    VKSubmissionTimeline::~VKSubmissionTimeline() = default;
    vk::Semaphore VKSubmissionTimeline::nativeSemaphore() const { return mSemaphore.get(); }
    uint64_t VKSubmissionTimeline::deviceId() const noexcept { return mDeviceId; }
    bool VKSubmissionTimeline::isClosed() const noexcept { return mClosed.load(std::memory_order_acquire); }

    bool VKSubmissionTimeline::wait(uint64_t value, uint64_t timeoutNanoseconds) const
    {
        std::shared_lock lock(mMutex);
        if (!mSemaphore)
        {
            GVM_REQUIRE(value <= mCompletedAtClose, "Queue closed before its accepted submission completed.");
            return true;
        }
        if (timeoutNanoseconds == 0u)
        {
            const auto counter = mDevice.getSemaphoreCounterValue(mSemaphore.get());
            vkCheck(counter.result, "vkGetSemaphoreCounterValue");
            return counter.value >= value;
        }
        const auto semaphore = mSemaphore.get();
        const vk::Result waitResult = mDevice.waitSemaphores(vk::SemaphoreWaitInfo{}.setSemaphores(semaphore).setValues(value), timeoutNanoseconds);
        if (waitResult == vk::Result::eSuccess)
        {
            return true;
        }
        if (waitResult == vk::Result::eTimeout)
        {
            return false;
        }
        vkCheck(waitResult, "vkWaitSemaphores");
        return false;
    }

    bool VKSubmissionTimeline::waitAny(
        eastl::span<const WaitTarget> sortedTargets,
        const VKHostTimelineState *hostTimelineState,
        uint64_t hostTargetValue,
        uint64_t timeoutNanoseconds)
    {
        if (sortedTargets.empty())
        {
            return hostTimelineState != nullptr ? hostTimelineState->wait(hostTargetValue, timeoutNanoseconds) : true;
        }
        eastl::fixed_vector<std::shared_lock<std::shared_mutex>, 4, true> timelineLocks;
        timelineLocks.reserve(sortedTargets.size());
        for (const auto &target : sortedTargets)
        {
            timelineLocks.emplace_back(target.timeline->mMutex);
        }

        std::shared_lock<std::shared_mutex> hostTimelineLock;
        if (hostTimelineState != nullptr && hostTargetValue > 0u)
        {
            if (hostTimelineState->currentValue() >= hostTargetValue || hostTimelineState->isClosed())
            {
                return true;
            }
            hostTimelineLock = std::shared_lock<std::shared_mutex>(hostTimelineState->lifetimeMutex());
            if (!hostTimelineState->nativeSemaphore() || hostTimelineState->isClosed() || hostTimelineState->currentValue() >= hostTargetValue)
            {
                return true;
            }
        }

        const uint64_t deviceId = sortedTargets.front().timeline->mDeviceId;
        GVM_REQUIRE(hostTimelineState == nullptr || hostTargetValue == 0u || hostTimelineState->deviceId() == deviceId,
            "RHI::waitAny HostTimeline must belong to the same device.");

        vk::Device nativeDevice = nullptr;
        eastl::fixed_vector<vk::Semaphore, 5, true> semaphores;
        eastl::fixed_vector<uint64_t, 5, true> values;
        for (const auto &target : sortedTargets)
        {
            GVM_REQUIRE(target.timeline->mDeviceId == deviceId,
                "RHI::waitAny submissions must belong to the same device.");
            if (!target.timeline->mSemaphore)
            {
                GVM_REQUIRE(target.value <= target.timeline->mCompletedAtClose,
                    "Queue closed before its accepted submission completed.");
                return true;
            }
            nativeDevice = target.timeline->mDevice;
            semaphores.push_back(target.timeline->mSemaphore.get());
            values.push_back(target.value);
        }

        if (timeoutNanoseconds == 0u)
        {
            return checkAnySignaled(nativeDevice, semaphores, values, semaphores.size());
        }

        bool infinite = false;
        const auto deadline = computeWaitDeadline(timeoutNanoseconds, infinite);
        const size_t gpuCount = semaphores.size();
        for (;;)
        {
            semaphores.resize(gpuCount);
            values.resize(gpuCount);
            if (hostTimelineState != nullptr && hostTargetValue > 0u)
            {
                const uint64_t currentHost = hostTimelineState->currentValue();
                if (hostTimelineState->isClosed() || currentHost >= hostTargetValue)
                {
                    return true;
                }
                if (hostTimelineState->nativeSemaphore())
                {
                    const uint64_t stepTarget = nextHostWaitStep(currentHost, hostTargetValue);
                    hostTimelineState->noteWaitTarget(stepTarget);
                    if (hostTimelineState->isClosed() || hostTimelineState->currentValue() >= hostTargetValue)
                    {
                        return true;
                    }
                    semaphores.push_back(hostTimelineState->nativeSemaphore());
                    values.push_back(stepTarget);
                }
            }

            uint64_t sliceNs = 0u;
            if (!computeRemainingWaitSlice(infinite, deadline, sliceNs))
            {
                return false;
            }
            const auto waitInfo = vk::SemaphoreWaitInfo{}.setFlags(vk::SemaphoreWaitFlagBits::eAny).setSemaphores(semaphores).setValues(values);
            const vk::Result waitResult = nativeDevice.waitSemaphores(waitInfo, sliceNs);
            if (waitResult == vk::Result::eSuccess)
            {
                if (semaphores.size() == gpuCount || hostTimelineState->isClosed() || hostTimelineState->currentValue() >= hostTargetValue)
                {
                    return true;
                }
                if (checkAnySignaled(nativeDevice, semaphores, values, gpuCount))
                {
                    return true;
                }
                continue;
            }
            if (waitResult != vk::Result::eTimeout)
            {
                vkCheck(waitResult, "vkWaitSemaphores");
            }
            return false;
        }
    }

    void VKSubmissionTimeline::close()
    {
        std::lock_guard lock(mMutex);
        mClosed.store(true, std::memory_order_release);
        if (mSemaphore)
        {
            const auto counter = mDevice.getSemaphoreCounterValue(mSemaphore.get());
            vkCheck(counter.result, "vkGetSemaphoreCounterValue");
            mCompletedAtClose = counter.value;
            mSemaphore.reset();
            mDevice = nullptr;
        }
    }

    VKSubmissionState::VKSubmissionState(eastl::shared_ptr<VKSubmissionTimeline> timeline, uint64_t value)
        : mTimeline(eastl::move(timeline)), mValue(value) {}

    uint64_t VKSubmissionState::timelineValue() const noexcept { return mValue; }
    bool VKSubmissionState::wait(uint64_t timeoutNanoseconds) const { return mTimeline->wait(mValue, timeoutNanoseconds); }

    bool VKSubmissionState::waitAny(
        eastl::span<const Submission> submissions,
        const Private::HostTimelineState *hostTimelineState,
        uint64_t hostTargetValue,
        uint64_t timeoutNanoseconds) const
    {
        const VKHostTimelineState *vkHostTimeline = nullptr;
        if (hostTimelineState != nullptr && hostTargetValue > 0u)
        {
            vkHostTimeline = static_cast<const VKHostTimelineState *>(hostTimelineState);
        }
        eastl::fixed_vector<VKSubmissionTimeline::WaitTarget, 4, true> targets;
        for (const auto &sub : submissions)
        {
            const auto *vkPeer = static_cast<const VKSubmissionState *>(Private::submissionStateOf(sub).get());
            GVM_REQUIRE(vkPeer != nullptr, "RHI::waitAny submissions require valid Vulkan submission state.");
            const VKSubmissionTimeline *tl = vkPeer->mTimeline.get();
            auto existing = eastl::find_if(targets.begin(), targets.end(), [tl](const auto &t) { return t.timeline == tl; });
            if (existing != targets.end())
            {
                existing->value = eastl::min(existing->value, vkPeer->mValue);
            }
            else
            {
                targets.push_back({tl, vkPeer->mValue});
            }
        }
        eastl::sort(targets.begin(), targets.end(), [](const auto &a, const auto &b)
        {
            return std::less<const VKSubmissionTimeline *>{}(a.timeline, b.timeline);
        });
        return VKSubmissionTimeline::waitAny({targets.data(), targets.size()}, vkHostTimeline, hostTargetValue, timeoutNanoseconds);
    }

    vk::SemaphoreSubmitInfo VKSubmissionState::dependency(uint64_t deviceId) const
    {
        GVM_REQUIRE(mTimeline->deviceId() == deviceId, "Submission dependency belongs to a different device.");
        return vk::SemaphoreSubmitInfo{}.setSemaphore(mTimeline->nativeSemaphore()).setValue(mValue)
            .setStageMask(vk::PipelineStageFlagBits2::eAllCommands);
    }
} // namespace GVM::RHI::Vulkan
