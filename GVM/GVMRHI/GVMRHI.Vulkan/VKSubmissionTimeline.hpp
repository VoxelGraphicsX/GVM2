#pragma once
#include "VKCommon.hpp"
#include <GVMRHI/Private/SubmissionState.hpp>
#include <EASTL/shared_ptr.h>
#include <EASTL/span.h>
#include <atomic>
#include <mutex>
#include <shared_mutex>

namespace GVM::RHI::Vulkan
{
    class VKDevice;

    /// Pure Vulkan 1.3 timeline-semaphore host timeline state usable with waitAny on any platform.
    class VKHostTimelineState final : public Private::HostTimelineState
    {
    public:
        VKHostTimelineState(vk::Device device, uint64_t deviceId);
        ~VKHostTimelineState() override;

        uint64_t signal() noexcept override;
        uint64_t currentValue() const noexcept override;
        bool wait(uint64_t targetValue, uint64_t timeoutNanoseconds) const override;
        /// Signals any active waitAny and releases the native timeline semaphore before vkDestroyDevice.
        void close() noexcept;
        /// Records the highest host-timeline value waited on so close() can wake blocked waiters.
        void noteWaitTarget(uint64_t targetValue) const noexcept;
        /// Reports whether close() has permanently retired this host timeline.
        [[nodiscard]] bool isClosed() const noexcept;
        /// Returns the shared mutex synchronizing native semaphore lifetime against close().
        [[nodiscard]] std::shared_mutex &lifetimeMutex() const noexcept;
        /// Returns the native Vulkan timeline semaphore handle while lifetimeMutex() is shared-locked.
        [[nodiscard]] vk::Semaphore nativeSemaphore() const noexcept;
        /// Returns the process-unique owning device identifier for same-device validation.
        [[nodiscard]] uint64_t deviceId() const noexcept;

    private:
        mutable std::shared_mutex mLifetimeMutex;
        mutable std::mutex mSignalMutex;
        vk::Device mDevice;
        vk::UniqueSemaphore mSemaphore;
        uint64_t mDeviceId = 0;
        std::atomic<uint64_t> mCurrentValue{0};
        mutable std::atomic<uint64_t> mMaxWaitTarget{0};
        std::atomic<bool> mClosed{false};
    };

    /// Owns a queue timeline and tracks its completion value across close.
    class VKSubmissionTimeline final
    {
    public:
        struct WaitTarget
        {
            const VKSubmissionTimeline *timeline = nullptr;
            uint64_t value = 0;
        };

        /// Creates a timeline for one live device; its owner must close it before destroying that device.
        explicit VKSubmissionTimeline(VKDevice &device);
        /// Releases a previously closed timeline.
        ~VKSubmissionTimeline();
        /// Returns the native semaphore while queue submission lifetime is externally protected.
        vk::Semaphore nativeSemaphore() const;
        /// Returns the process-unique owning device identifier without relying on a reusable pointer.
        [[nodiscard]] uint64_t deviceId() const noexcept;
        /// Queries or waits for a submitted value; fails fast via GVM_FATAL on GPU/driver error or premature close.
        bool wait(uint64_t value, uint64_t timeoutNanoseconds) const;
        /// Reports whether close() has permanently retired this queue timeline.
        [[nodiscard]] bool isClosed() const noexcept;
        /// Waits until any deduplicated sorted timeline target or optional host timeline is satisfied.
        static bool waitAny(
            eastl::span<const WaitTarget> sortedTargets,
            const VKHostTimelineState *hostTimelineState,
            uint64_t hostTargetValue,
            uint64_t timeoutNanoseconds);
        /// Snapshots completion and releases the semaphore after queue idle.
        void close();

    private:
        mutable std::shared_mutex mMutex;
        vk::Device mDevice;
        vk::UniqueSemaphore mSemaphore;
        uint64_t mDeviceId = 0;
        uint64_t mCompletedAtClose = 0;
        std::atomic<bool> mClosed{false};
    };

    /// Associates one accepted submission value with a retained queue timeline.
    class VKSubmissionState final : public Private::SubmissionState
    {
    public:
        VKSubmissionState(eastl::shared_ptr<VKSubmissionTimeline> timeline, uint64_t value);
        uint64_t timelineValue() const noexcept override;
        bool wait(uint64_t timeoutNanoseconds) const override;
        bool waitAny(
            eastl::span<const Submission> submissions,
            const Private::HostTimelineState *hostTimelineState,
            uint64_t hostTargetValue,
            uint64_t timeoutNanoseconds) const override;
        vk::SemaphoreSubmitInfo dependency(uint64_t deviceId) const;

    private:
        eastl::shared_ptr<VKSubmissionTimeline> mTimeline;
        uint64_t mValue;
    };
}
