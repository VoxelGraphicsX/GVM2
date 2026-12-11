#pragma once
#include "MDefines.hpp"
#include "MSubmissionState.hpp"
#include <EASTL/deque.h>
#include <EASTL/unique_ptr.h>
#include <EASTL/vector.h>
#include <GVMRHI/GVMRHI.hpp>
#include <Metal/Metal.hpp>
#include <mutex>

namespace GVM::RHI::Metal
{
    /** Retains a committed Metal command buffer together with the queue role that produced it. */
    struct MCommittedCommandBuffer
    {
        NS::SharedPtr<MTL::CommandBuffer> commandBuffer;
        const char *role = "";
        uint64_t submitSerial = 0;
    };

    class GVM_RHI_TEST_API MQueue final : public QueueImpl
    {
    public:
        static constexpr uint32_t DefaultMaxCommandBufferCount = 512u;

        MQueue() = default;
        void init(MDevice *device, const eastl::string &queueName, MTL::CommandQueue *native = nullptr, uint32_t maxCommandBufferCount = 0u);
        TimestampQuerySupport getTimestampQuerySupport() const override;
        uint32_t getMaxUnsubmittedCommandEncoderCount() const override;
        CommandEncoder createCommandEncoder() override;
        void writeBuffer(BufferRange buffer, void const *data, uint64_t size) override;
        void readBuffer(BufferRange buffer, void *data, uint64_t size) override;
        void writeTexture(const ImageCopyTexture &destination, void const *data, uint64_t dataSize, const TextureDataLayout &dataLayout, const Extent3D &writeSize) override;
        void readTexture(const ImageCopyTexture &source, void *data, uint64_t dataSize, const TextureDataLayout &dataLayout, const Extent3D &readSize) override;
        void uploadTexture(Texture destination, void const *data, uint64_t dataStorageBytes, const eastl::vector<uint64_t> &mipmapOffsetBytes) override;
        void uploadTexture(Texture destination, BufferRange bufferRange, const eastl::vector<uint64_t> &mipmapOffsetBytes) override;
        void copyBufferToBuffer(BufferRange source, BufferRange destination) override;
        void copyBufferToTexture(const ImageCopyBuffer &source, const ImageCopyTexture &destination, const Extent3D &copySize) override;
        void copyTextureToBuffer(const ImageCopyTexture &source, const ImageCopyBuffer &destination, const Extent3D &copySize) override;
        void copyBufferToBufferMultipleRegion(Buffer source, Buffer destination, Buffer regions, uint32_t regionCount) override;
        void fillBuffer(BufferRange source, uint8_t value) override;
        Readback readBufferAsync(BufferRange source) override;
        Readback readTextureAsync(const ImageCopyTexture &source, const TextureDataLayout &dataLayout, const Extent3D &readSize) override;
        void submit(const eastl::vector<CommandEncoder> &encoders) override;
        Submission submit(const eastl::vector<CommandEncoder> &encoders, const eastl::vector<Submission> &waits) override;
        void destroy() override;
        MTL::CommandQueue *getNativeQueue() const;
        [[nodiscard]] MDevice *getDevice() const;

    private:
        struct PendingBufferReadback
        {
            BufferRange source;
            Buffer stagingBuffer;
            void *destination = nullptr;
            uint64_t size = 0;
            bool usesDirectMapping = false;
        };

        struct PendingTextureReadback
        {
            Buffer stagingBuffer;
            void *destination = nullptr;
            uint64_t tightRowBytes = 0;
            uint64_t stagingBytesPerRow = 0;
            uint64_t stagingBytesPerImage = 0;
            uint64_t destinationBytesPerRow = 0;
            uint64_t destinationBytesPerImage = 0;
            uint32_t rowCount = 0;
            uint32_t depth = 1;
        };

        Submission submitBatch(const eastl::vector<CommandEncoder> &encoders, const eastl::vector<Submission> *waits);
        void writeTextureLocked(const ImageCopyTexture &destination, void const *data, uint64_t dataSize, const TextureDataLayout &dataLayout, const Extent3D &writeSize);
        void copyBufferToTextureLocked(const ImageCopyBuffer &source, const ImageCopyTexture &destination, const Extent3D &copySize);
        Buffer createReadbackStagingBuffer(const char *suffix, uint64_t bytes);
        CommandEncoder &ensureCommandEncoder(CommandEncoder &slot);
        void closeWritePasses();
        void closeReadbackPass();
        BlitPassEncoder getOrCreateTopBlitPassEncoder();
        ComputePassEncoder getOrCreateComputeCopyPassEncoder();
        BlitPassEncoder getOrCreateReadbackBlitPassEncoder();
        void trackCommittedCommandBuffer(MCommandEncoder &encoder, const char *role, uint64_t submitSerial);
        void pollCommittedCommandBuffers();
        void commitCommandEncoder(const CommandEncoder &encoder, const char *role, bool endEncoder);
        void commitBindlessWaitIfNeeded();
        void encodeBindlessSignalIfNeeded(const CommandEncoder &encoder);
        void submitInternal(const eastl::vector<CommandEncoder> &encoders, const CommandEncoder &dependency, const CommandEncoder &completion);
        void finalizePendingReadbacks(MTL::CommandBuffer *waitCommandBuffer);
        void postSubmit();

        std::mutex mSubmitMutex;
        MUploadAllocator mUploadAllocator;
        eastl::string mQueueName;
        MTL::CommandQueue *mNativeQueue = nullptr;
        CommandEncoder mWriteBufferCommandEncoder;
        BlitPassEncoder mWriteBufferBlitPassEncoder;
        ComputePassEncoder mComputeCopyPassEncoder;
        CommandEncoder mReadbackCommandEncoder;
        BlitPassEncoder mReadbackBlitPassEncoder;
        MDevice *mDevice = nullptr;
        eastl::vector<PendingBufferReadback> mPendingBufferReadbacks;
        eastl::vector<PendingTextureReadback> mPendingTextureReadbacks;
        eastl::vector<MReadback> mPendingAsyncReadbacks;
        uint64_t mReadbackSerial = 0;
        uint64_t mNextSubmitSerial = 1;
        uint64_t mLastCommittedSubmitSerial = 0;
        uint64_t mRetiredSubmitSerial = 0;
        NS::SharedPtr<MTL::Event> mQueueEvent;
        uint64_t mNextEventValue = 1;
        NS::SharedPtr<MTL::Event> mBindlessSyncEvent;
        uint64_t mNextBindlessEventValue = 1;
        uint64_t mPendingBindlessWaitValue = 0;
        uint32_t mMaxCommandBufferCount = 64u;
        MCommandEncoder *mLastCommittedEncoder = nullptr;
        eastl::deque<MCommittedCommandBuffer> mCommittedCommandBuffers;
    };
} // namespace GVM::RHI::Metal
