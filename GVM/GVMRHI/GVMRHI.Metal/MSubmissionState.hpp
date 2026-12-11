#pragma once
#include "MDefines.hpp"
#include <GVMRHI/GVMRHI.hpp>
#include <GVMRHI/Private/SubmissionState.hpp>
#include <GVMRHI/Private/TextureCopyFootprint.hpp>
#include <GVMRHI/Private/UploadPageAllocator.hpp>
#include <EASTL/atomic.h>
#include <EASTL/shared_ptr.h>
#include <EASTL/string.h>
#include <EASTL/vector.h>
#include <Metal/Metal.hpp>
#include <condition_variable>
#include <mutex>

namespace GVM::RHI::Metal
{
    struct MCompletionHandlerTracker;

    struct MSubmissionDependency
    {
        MTL::Event *event = nullptr;
        uint64_t value = 0;
    };

    /// Retains native completion and GPU dependency events independently of queue and device wrappers.
    class MSubmissionState final : public Private::SubmissionState, public eastl::enable_shared_from_this<MSubmissionState>
    {
    public:
        MSubmissionState(
            eastl::vector<NS::SharedPtr<MTL::CommandBuffer>> buffers,
            NS::SharedPtr<MTL::Event> event,
            uint64_t eventValue,
            uint64_t deviceId,
            eastl::shared_ptr<MCompletionHandlerTracker> completionTracker = nullptr);
        void arm();
        void setPostCompleteHook(eastl::function<void()> hook);
        uint64_t timelineValue() const noexcept override;
        bool wait(uint64_t timeoutNanoseconds) const override;
        bool hasNativeCompletionCallback() const noexcept override;
        bool tryAddNativeCompletionCallback(eastl::function<void()> callback) override;
        bool waitAny(
            eastl::span<const Submission> submissions,
            const Private::HostTimelineState *hostTimelineState,
            uint64_t hostTargetValue,
            uint64_t timeoutNanoseconds) const override;
        MSubmissionDependency dependency(uint64_t deviceId) const;

        /** Registers a callback invoked once all captured buffers finish; used internally by waitAny. */
        uint64_t addWaiterCallback(eastl::function<void()> callback);
        /** Unregisters a waiter callback token returned by addWaiterCallback. */
        void removeWaiterCallback(uint64_t token) noexcept;

    private:
        struct CallbackEntry
        {
            uint64_t token = 0;
            eastl::function<void()> callback;
        };
        bool checkComplete() const;
        void runPostCompleteIfNeeded() const noexcept;
        void notifyCompletion();

        eastl::vector<NS::SharedPtr<MTL::CommandBuffer>> mBuffers;
        NS::SharedPtr<MTL::Event> mEvent;
        uint64_t mEventValue = 0;
        uint64_t mDeviceId = 0;
        eastl::shared_ptr<MCompletionHandlerTracker> mCompletionTracker;
        mutable std::mutex mMutex;
        mutable std::condition_variable mCompleted;
        uint64_t mNotifications = 0;
        uint64_t mNextCallbackToken = 1u;
        size_t mRemainingBuffers = 0;
        bool mCallbacksFired = false;
        eastl::vector<CallbackEntry> mCallbacks;
        eastl::shared_ptr<MSubmissionState> mCallbackSelfKeepAlive;
        mutable std::once_flag mPostCompleteOnce;
        bool mHasPostCompleteHook = false;
        mutable eastl::function<void()> mPostCompleteHook;
    };

    /// Retains the native storage and completion of a single queued CPU read.
    class MReadbackImpl final : public ReadbackImpl
    {
    public:
        MReadbackImpl(MTL::Buffer *buffer, uint64_t offset, uint64_t size);
        ~MReadbackImpl() override;
        bool isReady() const override;
        void wait() override;
        eastl::span<const uint8_t> getData() const override;
        void assignCommandBuffer(MTL::CommandBuffer &commandBuffer);

    private:
        NS::SharedPtr<MTL::Buffer> mBuffer;
        eastl::atomic<MTL::CommandBuffer *> mCommandBuffer{nullptr};
        uint64_t mOffset;
        uint64_t mSize;
    };

    using MReadback = eastl::intrusive_ptr<MReadbackImpl>;

    /** One backend-owned upload staging page: a MapWrite|CopySrc buffer and its persistent contents pointer. */
    struct MUploadPage
    {
        Buffer buffer;
        uint8_t *mappedData = nullptr;
        uint64_t size = 0;
    };

    /** Stages CPU uploads into Metal staging pages and records the matching blit copies. */
    class MUploadAllocator final
    {
    public:
        MUploadAllocator() = default;
        ~MUploadAllocator() = default;
        void init(MDevice *device, const eastl::string &queueName);
        void writeBufferToCommand(BlitPassEncoder encoder, BufferRange buffer, void const *data, uint64_t size);
        void writeTextureToCommand(
            BlitPassEncoder encoder,
            const ImageCopyTexture &destination,
            void const *data,
            const TextureDataLayout &dataLayout,
            const Extent3D &writeSize,
            const Private::TextureCopyFootprint &footprint);
        void markSubmitted(uint64_t serial);
        void reclaim(uint64_t retiredSerial);
        void destroy();

    private:
        Private::UploadSlice<MUploadPage> allocateSlice(uint64_t size, uint64_t alignment);
        MUploadPage createPage(uint64_t size);
        void destroyPages(eastl::vector<MUploadPage> pages);

        MDevice *mDevice = nullptr;
        eastl::string mQueueName;
        Private::UploadPageAllocator<MUploadPage> mPages;
        uint64_t mNextPageIndex = 0;
    };
} // namespace GVM::RHI::Metal
