#pragma once

#include "VKCommon.hpp"
#include "VKReadback.hpp"
#include "VKSubmissionManager.hpp"
#include "VKResourceStateDB.hpp"

#include "Private/GVMRHIDefines.hpp"

#include <EASTL/shared_ptr.h>
#include <EASTL/string.h>
#include <EASTL/vector.h>

namespace GVM::RHI::Vulkan
{
    struct VKOwnershipRelease;

    class GVM_RHI_TEST_API VKQueue final : public QueueImpl
    {
    public:
        VKQueue() = default;

        void init(VKDevice *device, uint32_t queueFamilyIndex, vk::Queue queue, const eastl::string &queueName, uint32_t deviceQueueIndex);
        uint32_t getDeviceQueueIndex() const;

        TimestampQuerySupport getTimestampQuerySupport() const override;
        Extent3D getImageTransferGranularity() const override;
        CommandEncoder createCommandEncoder() override;
        void recordHostWrite(VKBuffer &buffer);
        void writeBuffer(BufferRange buffer, void const *data, uint64_t size) override;
        void readBuffer(BufferRange buffer, void *data, uint64_t size) override;
        Readback readBufferAsync(BufferRange source) override;
        Readback readTextureAsync(const ImageCopyTexture &source, const TextureDataLayout &dataLayout, const Extent3D &readSize) override;
        void writeTexture(const ImageCopyTexture &destination, void const *data, uint64_t dataSize, const TextureDataLayout &dataLayout, const Extent3D &writeSize) override;
        void readTexture(const ImageCopyTexture &source, void *data, uint64_t dataSize, const TextureDataLayout &dataLayout, const Extent3D &readSize) override;
        void uploadTexture(Texture destination, void const *data, uint64_t dataStorageBytes, const eastl::vector<uint64_t> &mipmapOffsetBytes) override;
        void uploadTexture(Texture destination, BufferRange bufferRange, const eastl::vector<uint64_t> &mipmapOffsetBytes) override;
        void copyBufferToBuffer(BufferRange source, BufferRange destination) override;
        void copyBufferToTexture(const ImageCopyBuffer &source, const ImageCopyTexture &destination, const Extent3D &copySize) override;
        void copyTextureToBuffer(const ImageCopyTexture &source, const ImageCopyBuffer &destination, const Extent3D &copySize) override;
        void copyBufferToBufferMultipleRegion(Buffer source, Buffer destination, Buffer regions, uint32_t regionCount) override;
        void fillBuffer(BufferRange source, uint8_t value) override;
        void submit(const eastl::vector<CommandEncoder> &encoders) override;
        Submission submit(const eastl::vector<CommandEncoder> &encoders, const eastl::vector<Submission> &waits) override;
        uint64_t submitOwnershipRelease(const VKOwnershipRelease &release);
        vk::SemaphoreSubmitInfo timelineWait(uint64_t value) const;
        void destroy() override;
        void destroyAfterDeviceIdle();
        void pollCompletedSubmissions();
        void waitForSubmission(VKSubmissionSerial serial, const char *waitSource = "unspecified");
        bool waitForOldestPendingSubmission();
        VKSubmissionSerial submitTracked(const vk::SubmitInfo2 &submitInfo);
        [[nodiscard]] bool isSubmissionSignaled(VKSubmissionSerial serial) const;
        [[nodiscard]] bool isRetired(VKSubmissionSerial serial) const;
        void recycleCommandBufferContext(eastl::shared_ptr<VKCommandBufferContext> context);
        [[nodiscard]] eastl::weak_ptr<VKQueueCommandContextPool> getCommandContextPoolHandle() const;

        [[nodiscard]] vk::Queue getNativeQueue() const;
        [[nodiscard]] uint32_t getQueueFamilyIndex() const;
        [[nodiscard]] uint64_t getUserSubmitCount() const;
        [[nodiscard]] uint64_t getBackendSubmitCount() const;
        [[nodiscard]] VKSubmissionSerial getMostRecentSubmissionSerial() const;
        [[nodiscard]] uint64_t getLastRetiredSubmissionId() const;
        [[nodiscard]] VKDevice *getDevice() const;
        [[nodiscard]] const eastl::string &getQueueName() const;
        [[nodiscard]] VKResourceStateDB &getResourceStateDB();
        [[nodiscard]] const VKResourceStateDB &getResourceStateDB() const;
        Logger getLogger() const;
        const eastl::shared_ptr<Internal::LogContext> &getLogContext() const;

    private:
        using InFlightSubmission = VKSubmissionManager::InFlightSubmission;
        void destroyInternal(bool waitDeviceIdle);
        Submission submitInternal(const eastl::vector<CommandEncoder> &encoders, const eastl::vector<Submission> *waits);
        void ensureAlive(const char *apiName) const;
        void ensureUsable(const char *apiName) const;
        CommandEncoder createCommandEncoderLocked();
        void enforceTrackedSubmissionLimit(std::unique_lock<std::recursive_mutex> &lock);
        void waitForTimelineSerialUnlocked(const VKSubmissionTimeline &timeline, VKSubmissionSerial serial, const char *waitSource);
        void waitAndPollTimeline(const eastl::shared_ptr<VKSubmissionTimeline> &timeline, VKSubmissionSerial serial, const char *waitSource);
        void handleRetiredSubmissionLocked(InFlightSubmission &submission);
        eastl::shared_ptr<VKCommandBufferContext> acquireCommandBufferContextLocked();
        [[nodiscard]] VKUploadSlice allocateUploadSliceLocked(const void *data, uint64_t size);
        CommandEncoder &ensureInternalEncoderLocked(CommandEncoder &slot);
        [[nodiscard]] VKBlitPassEncoder &getOrCreateInternalBlitCopyPassLocked();
        [[nodiscard]] ComputePassEncoder getOrCreateInternalComputeCopyPassEncoderLocked();
        [[nodiscard]] VKBlitPassEncoder &getOrCreateInternalReadbackBlitPassLocked();
        void appendInternalEncoderLocked(
            CommandEncoder &encoderSlot, BlitPassEncoder &blitPass, ComputePassEncoder *computePass,
            eastl::vector<vk::CommandBuffer> &commandBuffers, eastl::vector<CommandEncoder> &encoders, bool &containsDeferredCopies);
        void destroyInternalPendingCommandsLocked();
        [[nodiscard]] bool hasPendingInternalCommands() const;
        [[nodiscard]] bool assignPendingReadbackCompletionLocked(VKSubmissionSerial submissionSerial, VKSubmissionSerial &outAssignedSerial);
        void processCompletedSubmissionCleanupLocked();
        [[nodiscard]] VKSubmissionSerial submitRecordedCommandBuffersLocked(
            const eastl::vector<vk::CommandBuffer> &commandBuffers, const eastl::vector<CommandEncoder> &encoders,
            bool noteUserSubmit, const vk::SubmitInfo2 *submitTemplate,
            const char *submitKind, eastl::shared_ptr<VKSubmissionState> *completion = nullptr);

        VKDevice *mDevice = nullptr;
        Logger mLogger;
        eastl::shared_ptr<Internal::LogContext> mLogContext;
        eastl::string mQueueName;
        vk::Queue mQueue;
        uint32_t mQueueFamilyIndex = 0u;
        uint32_t mDeviceQueueIndex = 0u;
        eastl::shared_ptr<VKQueueCommandContextPool> mCommandContextPool = eastl::make_shared<VKQueueCommandContextPool>();
        CommandEncoder mInternalCopyCommandEncoder;
        BlitPassEncoder mInternalBlitCopyPassEncoder;
        ComputePassEncoder mInternalComputeCopyPassEncoder;
        CommandEncoder mInternalReadbackCommandEncoder;
        BlitPassEncoder mInternalReadbackBlitPassEncoder;

        VKSubmissionManager mSubmissionManager;
        VKUploadAllocator mUploadAllocator;
        VKPendingReadbackTracker mPendingReadbackTracker;
        uint64_t mReadbackSequence = 0u;
        eastl::atomic<bool> mDestroyed{false};
    };
} // namespace GVM::RHI::Vulkan
