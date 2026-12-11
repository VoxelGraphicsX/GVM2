#pragma once

#include "VKCommon.hpp"
#include "VKSubmissionTimeline.hpp"
#include <GVMRHI/Private/UploadPageAllocator.hpp>

#include <EASTL/deque.h>
#include <EASTL/functional.h>
#include <EASTL/shared_ptr.h>
#include <EASTL/string.h>
#include <EASTL/vector.h>

#include <EASTL/atomic.h>
#include <chrono>
#include <cstdint>
#include <mutex>

namespace GVM::RHI::Vulkan
{
    struct VKUploadSlice
    {
        vk::Buffer buffer = nullptr;
        uint64_t offset = 0u;
        void *mappedData = nullptr;
    };

    /** One persistently mapped VMA transfer-source staging page and its capacity. */
    struct VKUploadPage
    {
        vk::Buffer buffer = nullptr;
        VmaAllocation allocation = nullptr;
        uint8_t *mappedData = nullptr;
        uint64_t size = 0u;
    };

    /** Stages CPU uploads into persistently mapped VMA pages that recycle after their consuming submissions retire. */
    class VKUploadAllocator final
    {
    public:
        static constexpr uint64_t DefaultAlignment = 256u;

        VKUploadAllocator() = default;
        ~VKUploadAllocator() = default;

        void init(VKDevice *device);
        [[nodiscard]] eastl::optional<VKUploadSlice> tryAllocateAndWrite(const void *data, uint64_t size, uint64_t alignment = DefaultAlignment);
        [[nodiscard]] VKUploadSlice allocateAndWrite(const void *data, uint64_t size, uint64_t alignment = DefaultAlignment);
        void onSubmission(VKSubmissionSerial serial);
        void onCompleted(uint64_t lastRetiredSubmissionId);
        void destroy();

    private:
        VKDevice *mDevice = nullptr;
        Private::UploadPageAllocator<VKUploadPage> mPages;
    };
    /// Owns an encoder's exclusive pool and its body plus lazily allocated submission barriers until retirement.
    struct VKCommandBufferContext
    {
        vk::UniqueCommandPool commandPool;
        vk::CommandBuffer commandBuffer = nullptr;
        vk::CommandBuffer prologue = nullptr;
        vk::CommandBuffer epilogue = nullptr;
    };

    /// Thread-safe free-list pool of per-encoder command pools and primary command buffers.
    class VKQueueCommandContextPool final
    {
    public:
        void init(vk::Device device, uint32_t queueFamilyIndex);
        void destroy();
        [[nodiscard]] eastl::shared_ptr<VKCommandBufferContext> tryAcquire();
        [[nodiscard]] eastl::shared_ptr<VKCommandBufferContext> acquire();
        void recycle(eastl::shared_ptr<VKCommandBufferContext> context);

    private:
        mutable std::mutex mMutex;
        vk::Device mDevice = nullptr;
        uint32_t mQueueFamilyIndex = 0u;
        eastl::vector<eastl::shared_ptr<VKCommandBufferContext>> mAvailableCommandContexts;
    };

    class VKSubmissionManager final
    {
    public:
        struct InFlightSubmission
        {
            uint64_t submissionId = 0u;
            eastl::vector<CommandEncoder> encoders;
            std::chrono::steady_clock::time_point submittedAt = {};
        };

        /** Bundles all inputs for one timeline-tracked Vulkan queue submit2 call. */
        struct TrackedSubmitRequest
        {
            vk::Queue queue = {};
            const eastl::vector<vk::CommandBuffer> *commandBuffers = nullptr;
            const eastl::vector<vk::SemaphoreSubmitInfo> *waitSemaphores = nullptr;
            const eastl::vector<vk::SemaphoreSubmitInfo> *signalSemaphores = nullptr;
            const eastl::vector<CommandEncoder> *encoders = nullptr;
            bool countUserSubmit = false;
            const char *submitKind = nullptr;
        };

        void init(VKDevice &device, const eastl::string &queueName);
        void destroy();

        /** Executes one already-assembled queue submit and begins timeline-backed tracking. */
        [[nodiscard]]
        VKSubmissionSerial executeTrackedSubmit(
            const TrackedSubmitRequest &request,
            eastl::shared_ptr<VKSubmissionState> *completion = nullptr);

        [[nodiscard]]
        size_t getInFlightCount() const;
        /// Returns the next timeline value while the device-wide submission lock is held.
        uint64_t nextValue() const;
        /// Builds a device-side wait for one accepted value on this manager's retained timeline.
        vk::SemaphoreSubmitInfo timelineWait(uint64_t value) const;
        /// Returns the retained queue timeline so host waits can release the device submission lock before blocking.
        [[nodiscard]] const eastl::shared_ptr<VKSubmissionTimeline> &timeline() const;

        [[nodiscard]] uint64_t getUserSubmitCount() const;
        [[nodiscard]] uint64_t getBackendSubmitCount() const;
        [[nodiscard]] VKSubmissionSerial getMostRecentSubmissionSerial() const;
        [[nodiscard]] VKSubmissionSerial getOldestSubmissionSerial() const;
        [[nodiscard]] uint64_t getLastRetiredSubmissionId() const;

        /** Returns whether the submission with the given serial has been retired; serial 0 is always retired. */
        [[nodiscard]] bool isRetired(VKSubmissionSerial serial) const;

        /** Returns whether the submission with the given serial has been signaled on the timeline semaphore. */
        [[nodiscard]] bool isSubmissionSignaled(VKSubmissionSerial serial) const;

        [[nodiscard]] size_t pollCompletedSubmissions(
            const eastl::function<void(InFlightSubmission &submission)> &onRetired);

    private:
        /** Validates that the submission manager is initialized and all request fields are non-null. */
        void validateTrackedSubmitRequest(const TrackedSubmitRequest &request) const;
        /** Records pre-built tracking metadata and submission counters after vkQueueSubmit2 succeeds without allocating. */
        void recordAcceptedSubmission(
            const TrackedSubmitRequest &request,
            eastl::shared_ptr<VKSubmissionState> &&acceptedCompletion,
            eastl::shared_ptr<VKSubmissionState> *outCompletion) noexcept;

        VKDevice *mDevice = nullptr;
        eastl::string mQueueName;
        eastl::deque<InFlightSubmission> mInFlightSubmissions;
        eastl::shared_ptr<VKSubmissionTimeline> mTimeline;
        uint64_t mNextSubmissionId = 1u;
        uint64_t mUserSubmitCount = 0u;
        uint64_t mBackendSubmitCount = 0u;
        VKSubmissionSerial mMostRecentSubmissionSerial = 0u;
        eastl::atomic<uint64_t> mLastRetiredSubmissionId = 0u;
        uint64_t mLastFrontNotReadyLoggedSubmissionId = 0u;
        double mLastFrontNotReadyLoggedAgeMs = 0.0;
    };
} // namespace GVM::RHI::Vulkan
