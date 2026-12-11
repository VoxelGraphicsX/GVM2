#include "MQueue.hpp"
#include "MBlitPassEncoder.hpp"
#include "MBuffer.hpp"
#include "MCommandEncoder.hpp"
#include "MDevice.hpp"
#include "MEnumUtils.hpp"
#include "MTexture.hpp"
#include <EASTL/make_intrusive.h>
#include <EASTL/unordered_map.h>
#include <GVMRHI/GVMCpuProbe.hpp>
#include <GVMRHI/Private/MappedBufferScope.hpp>
#include <GVMRHI/Private/TextureCopyFootprint.hpp>
#include <algorithm>
#include <cstring>
#include <string>

namespace GVM::RHI::Metal
{
    namespace
    {
        constexpr eastl::string_view QueueProbeCategory = "gvmrhi.metal.queue";

        /** Formats a failed Metal command buffer error message for immediate fatal termination. */
        void appendCommandBufferError(const MCommittedCommandBuffer &entry, std::string &messages)
        {
            const auto *error = entry.commandBuffer->error();
            const auto *loc = error != nullptr ? error->localizedDescription() : nullptr;
            const auto *dbg = error != nullptr ? error->debugDescription() : nullptr;
            if (!messages.empty())
            {
                messages += "; ";
            }
            messages += "Metal command buffer '";
            messages += entry.role;
            messages += "' failed: ";
            messages += loc != nullptr ? loc->cString(NS::UTF8StringEncoding) : "";
            messages += " ";
            messages += dbg != nullptr ? dbg->cString(NS::UTF8StringEncoding) : "";
        }

        /** Ends and clears an active Metal pass encoder handle when non-null. */
        template <typename PassHandle>
        void endAndResetPass(PassHandle &pass)
        {
            if (pass)
            {
                pass->end();
                pass = nullptr;
            }
        }

        /** Returns the localized error text from a Metal command buffer, or fallback if unavailable. */
        const char *commandBufferErrorText(const MTL::CommandBuffer *cb, const char *fallback)
        {
            const auto *error = cb != nullptr ? cb->error() : nullptr;
            const auto *desc = error != nullptr ? error->localizedDescription() : nullptr;
            const char *text = desc != nullptr ? desc->cString(NS::UTF8StringEncoding) : nullptr;
            return text != nullptr ? text : fallback;
        }

        /** Validates texture transfer target, mip level, optional host buffer, and optional CopySrc usage. */
        Private::TextureCopyFootprint validateTextureTransfer(
            const ImageCopyTexture &target,
            const void *data,
            uint64_t dataSize,
            bool checkHostBuffer,
            bool requireCopySrc,
            const TextureDataLayout &layout,
            const Extent3D &size,
            uint64_t rowAlignment,
            const char *apiName)
        {
            GVM_REQUIRE(!target.texture.isNull(), "Texture transfer received a null texture.");
            GVM_REQUIRE(target.mipLevel < target.texture->getMipLevelCount(), "Texture transfer mip level exceeds texture mip count.");
            GVM_REQUIRE(!checkHostBuffer || data != nullptr || dataSize == 0u,
                "Texture transfer received null host data for a non-zero transfer.");
            GVM_REQUIRE(!requireCopySrc || (static_cast<MTexture *>(target.texture.get())->getUsage() & TextureUsage::CopySrc) != 0u,
                "Texture readback requires source texture with TextureUsage::CopySrc.");
            const auto fp = Private::computeTextureCopyFootprint(apiName, target.texture->getFormat(), layout, size, rowAlignment);
            GVM_REQUIRE(!checkHostBuffer || fp.minimumDataBytes <= dataSize,
                "Texture transfer dataSize is smaller than the requested texture region.");
            return fp;
        }

        /** Validates that [offset, offset + size) fits inside range and its underlying buffer storage. */
        void validateTransferRange(const BufferRange &range, uint64_t size, const void *ptr)
        {
            GVM_REQUIRE(!range.buffer.isNull(), "Buffer transfer received a null buffer.");
            if (size == 0u)
            {
                return;
            }
            GVM_REQUIRE(ptr != nullptr, "Buffer transfer received null data for a non-zero transfer.");
            const uint64_t storageSize = range.buffer->getStorageSize();
            const uint64_t remaining = range.offset >= storageSize ? 0u : (storageSize - range.offset);
            GVM_REQUIRE(size <= std::min(range.size, remaining), "Buffer transfer size exceeds the BufferRange.");
        }
    } // namespace

    void MQueue::init(MDevice *device, const eastl::string &queueName, MTL::CommandQueue *native, uint32_t maxCommandBufferCount)
    {
        GVMCpuProbeScopeDetail(device, QueueProbeCategory, "MQueue::init", "queue={} frame_count={}",
            queueName.c_str(), device != nullptr ? device->MAX_FRAME_COUNT : 0);
        mDevice = device;
        if (mDevice != nullptr)
        {
            if (native != nullptr)
            {
                mNativeQueue = native->retain();
                mMaxCommandBufferCount = maxCommandBufferCount != 0u ? maxCommandBufferCount : 64u;
            }
            else
            {
                mNativeQueue = mDevice->getNativeDevice()->newCommandQueue(DefaultMaxCommandBufferCount);
                mMaxCommandBufferCount = mNativeQueue != nullptr ? DefaultMaxCommandBufferCount : 64u;
                if (mNativeQueue == nullptr)
                {
                    mNativeQueue = mDevice->getNativeDevice()->newCommandQueue();
                }
            }
            GVM_REQUIRE(mNativeQueue != nullptr, "Metal could not allocate its main command queue.");
            mNativeQueue->setLabel(NS::String::string(queueName.c_str(), NS::UTF8StringEncoding));
            mDevice->attachResidencySetToQueue(mNativeQueue);
            mQueueEvent = NS::TransferPtr(mDevice->getNativeDevice()->newEvent());
            mBindlessSyncEvent = NS::TransferPtr(mDevice->getNativeDevice()->newEvent());
            GVM_REQUIRE(mQueueEvent.get() != nullptr && mBindlessSyncEvent.get() != nullptr,
                "Metal could not allocate queue synchronization events.");
            mNextEventValue = 1u;
            mNextBindlessEventValue = 1u;
            mPendingBindlessWaitValue = 0u;
        }
        mQueueName = queueName;
        mUploadAllocator.init(mDevice, mQueueName);
    }

    TimestampQuerySupport MQueue::getTimestampQuerySupport() const
    {
        return mDevice != nullptr ? mDevice->getTimestampQuerySupport() : TimestampQuerySupport{};
    }

    uint32_t MQueue::getMaxUnsubmittedCommandEncoderCount() const { return eastl::max(8u, mMaxCommandBufferCount / 2u); }
    MTL::CommandQueue *MQueue::getNativeQueue() const { return mNativeQueue; }
    MDevice *MQueue::getDevice() const { return mDevice; }

    CommandEncoder MQueue::createCommandEncoder()
    {
        GVM_REQUIRE(mDevice != nullptr && mNativeQueue != nullptr,
            "MQueue::createCommandEncoder called on a destroyed or uninitialized Metal queue.");
        mDevice->ensureUsable("MQueue::createCommandEncoder");
        const auto autoreleasePool = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
        GVMCpuProbeScopeDetail(mDevice, QueueProbeCategory, "MQueue::createCommandEncoder", "queue={}", mQueueName.c_str());
        const auto cmdDesc = NS::TransferPtr(MTL::CommandBufferDescriptor::alloc()->init());
        cmdDesc->setErrorOptions(MTL::CommandBufferErrorOptionEncoderExecutionStatus);
        auto encoder = eastl::make_intrusive<MCommandEncoder>();
        encoder->init(mDevice, mNativeQueue->commandBuffer(cmdDesc.get()), {});
        return encoder;
    }

    Buffer MQueue::createReadbackStagingBuffer(const char *suffix, uint64_t bytes)
    {
        return mDevice->createBuffer({
            mQueueName + suffix + eastl::to_string(mReadbackSerial++),
            BufferUsage::CopyDst | BufferUsage::MapRead,
            bytes,
        });
    }

    void MQueue::writeBuffer(BufferRange buffer, void const *data, uint64_t size)
    {
        std::lock_guard lock(mSubmitMutex);
        mDevice->ensureUsable("MQueue::writeBuffer");
        validateTransferRange(buffer, size, data);
        if (size != 0u)
        {
            mUploadAllocator.writeBufferToCommand(getOrCreateTopBlitPassEncoder(), buffer, data, size);
        }
    }

    void MQueue::readBuffer(BufferRange buffer, void *data, uint64_t size)
    {
        std::lock_guard lock(mSubmitMutex);
        mDevice->ensureUsable("MQueue::readBuffer");
        GVMCpuProbeScopeDetail(mDevice, QueueProbeCategory, "MQueue::readBuffer",
            "queue={} size={} offset={} range_size={}", mQueueName.c_str(), size, buffer.offset, buffer.size);
        validateTransferRange(buffer, size, data);
        if (size == 0u)
        {
            return;
        }
        auto *srcBuf = static_cast<MBuffer *>(buffer.buffer.get());
        if ((srcBuf->getUsage() & BufferUsage::MapRead) != 0u)
        {
            ensureCommandEncoder(mReadbackCommandEncoder);
            mPendingBufferReadbacks.push_back({BufferRange(buffer.buffer, buffer.offset, size), Buffer(), data, size, true});
            return;
        }
        GVM_REQUIRE((srcBuf->getUsage() & BufferUsage::CopySrc) != 0u,
            "MQueue::readBuffer requires the source buffer to support MapRead or CopySrc.");
        Buffer staging = createReadbackStagingBuffer("_ReadbackBuffer_", size);
        getOrCreateReadbackBlitPassEncoder()->copyBufferToBuffer(BufferRange(buffer.buffer, buffer.offset, size), BufferRange(staging, 0u, size));
        mPendingBufferReadbacks.push_back({BufferRange(), staging, data, size, false});
    }

    void MQueue::writeTexture(const ImageCopyTexture &dst, void const *data, uint64_t dataSize, const TextureDataLayout &layout, const Extent3D &size)
    {
        std::lock_guard lock(mSubmitMutex);
        writeTextureLocked(dst, data, dataSize, layout, size);
    }

    void MQueue::writeTextureLocked(const ImageCopyTexture &dst, void const *data, uint64_t dataSize, const TextureDataLayout &layout, const Extent3D &size)
    {
        mDevice->ensureUsable("MQueue::writeTexture");
        const auto fp = validateTextureTransfer(dst, data, dataSize, true, false, layout, size, Detail::MetalTextureBytesPerRowAlignment, "MQueue::writeTexture");
        if (size.width == 0u || size.height == 0u || size.depth == 0u)
        {
            return;
        }
        mUploadAllocator.writeTextureToCommand(getOrCreateTopBlitPassEncoder(), dst, data, layout, size, fp);
    }

    void MQueue::readTexture(const ImageCopyTexture &src, void *data, uint64_t dataSize, const TextureDataLayout &layout, const Extent3D &readSize)
    {
        std::lock_guard lock(mSubmitMutex);
        mDevice->ensureUsable("MQueue::readTexture");
        const auto fp = validateTextureTransfer(src, data, dataSize, true, true, layout, readSize, Detail::MetalTextureBytesPerRowAlignment, "MQueue::readTexture");
        if (readSize.width == 0u || readSize.height == 0u || readSize.depth == 0u)
        {
            return;
        }
        Buffer staging = createReadbackStagingBuffer("_ReadbackTextureBuffer_", fp.stagingBytes);
        getOrCreateReadbackBlitPassEncoder()->copyTextureToBuffer(
            src, {{0u, static_cast<uint32_t>(fp.stagingBytesPerRow), static_cast<uint32_t>(fp.rowsPerImage)}, staging}, readSize);
        mPendingTextureReadbacks.push_back({
            staging, static_cast<uint8_t *>(data) + layout.offset, fp.tightRowBytes,
            fp.stagingBytesPerRow, fp.stagingBytesPerImage, fp.bytesPerRow, fp.bytesPerImage, fp.blocksY, readSize.depth,
        });
    }

    void MQueue::uploadTexture(Texture dst, void const *data, uint64_t dataStorageBytes, const eastl::vector<uint64_t> &mipOffsets)
    {
        std::lock_guard lock(mSubmitMutex);
        mDevice->ensureUsable("MQueue::uploadTexture");
        GVM_REQUIRE(!dst.isNull() && data != nullptr && mipOffsets.size() >= dst->getMipLevelCount(),
            "MQueue::uploadTexture requires a valid destination texture, source data, and mip offsets.");
        for (uint32_t level = 0u; level < dst->getMipLevelCount(); ++level)
        {
            const uint32_t mipDepth = dst->getDimension() == TextureDimension::e3D
                ? eastl::max(1u, dst->getDepth() >> level)
                : dst->getArrayLayerCount();
            const Extent3D size = {eastl::max(1u, dst->getWidth() >> level), eastl::max(1u, dst->getHeight() >> level), mipDepth};
            writeTextureLocked({.texture = dst, .mipLevel = level}, data, dataStorageBytes, {.offset = mipOffsets[level]}, size);
        }
    }

    void MQueue::uploadTexture(Texture dst, BufferRange bufferRange, const eastl::vector<uint64_t> &mipOffsets)
    {
        std::lock_guard lock(mSubmitMutex);
        mDevice->ensureUsable("MQueue::uploadTexture");
        GVM_REQUIRE(!dst.isNull() && !bufferRange.buffer.isNull() && mipOffsets.size() >= dst->getMipLevelCount(),
            "MQueue::uploadTexture requires a valid destination texture, source buffer, and mip offsets.");
        GVM_REQUIRE((bufferRange.offset % Detail::TextureDataLayoutOffsetAlignment) == 0u,
            "MQueue::uploadTexture source offset must be a multiple of 4 bytes.");
        const uint64_t storageSize = bufferRange.buffer->getStorageSize();
        const uint64_t available = bufferRange.size == WholeSize ? (bufferRange.offset <= storageSize ? storageSize - bufferRange.offset : 0u) : bufferRange.size;
        GVM_REQUIRE(bufferRange.offset <= storageSize && available <= storageSize - bufferRange.offset,
            "MQueue::uploadTexture source range exceeds its buffer allocation.");
        for (uint32_t level = 0u; level < dst->getMipLevelCount(); ++level)
        {
            const uint32_t mipDepth = dst->getDimension() == TextureDimension::e3D
                ? eastl::max(1u, dst->getDepth() >> level)
                : dst->getArrayLayerCount();
            const Extent3D size = {eastl::max(1u, dst->getWidth() >> level), eastl::max(1u, dst->getHeight() >> level), mipDepth};
            TextureDataLayout layout = {.offset = mipOffsets[level]};
            const auto fp = Private::computeTextureCopyFootprint("MQueue::uploadTexture", dst->getFormat(), layout, size, 1u);
            GVM_REQUIRE(fp.minimumDataBytes <= available, "MQueue::uploadTexture dataSize is smaller than the requested texture region.");
            layout.offset += bufferRange.offset;
            layout.bytesPerRow = static_cast<uint32_t>(fp.bytesPerRow);
            layout.rowsPerImage = static_cast<uint32_t>(fp.rowsPerImage);
            copyBufferToTextureLocked({layout, bufferRange.buffer}, {.texture = dst, .mipLevel = level}, size);
        }
    }

    void MQueue::copyBufferToBuffer(BufferRange src, BufferRange dst)
    {
        std::lock_guard lock(mSubmitMutex);
        mDevice->ensureUsable("MQueue::copyBufferToBuffer");
        getOrCreateTopBlitPassEncoder()->copyBufferToBuffer(src, dst);
    }

    void MQueue::copyBufferToTexture(const ImageCopyBuffer &src, const ImageCopyTexture &dst, const Extent3D &size)
    {
        std::lock_guard lock(mSubmitMutex);
        copyBufferToTextureLocked(src, dst, size);
    }

    void MQueue::copyBufferToTextureLocked(const ImageCopyBuffer &src, const ImageCopyTexture &dst, const Extent3D &size)
    {
        mDevice->ensureUsable("MQueue::copyBufferToTexture");
        getOrCreateTopBlitPassEncoder()->copyBufferToTexture(src, dst, size);
    }

    void MQueue::copyTextureToBuffer(const ImageCopyTexture &src, const ImageCopyBuffer &dst, const Extent3D &size)
    {
        std::lock_guard lock(mSubmitMutex);
        mDevice->ensureUsable("MQueue::copyTextureToBuffer");
        getOrCreateReadbackBlitPassEncoder()->copyTextureToBuffer(src, dst, size);
    }

    void MQueue::copyBufferToBufferMultipleRegion(Buffer src, Buffer dst, Buffer regions, uint32_t regionCount)
    {
        std::lock_guard lock(mSubmitMutex);
        mDevice->ensureUsable("MQueue::copyBufferToBufferMultipleRegion");
        if (regionCount != 0u)
        {
            getOrCreateComputeCopyPassEncoder()->copyBufferToBufferMultipleRegion(src, dst, regions, regionCount);
        }
    }

    void MQueue::fillBuffer(BufferRange source, uint8_t value)
    {
        std::lock_guard lock(mSubmitMutex);
        mDevice->ensureUsable("MQueue::fillBuffer");
        getOrCreateTopBlitPassEncoder()->fillBuffer(source, value);
    }

    Readback MQueue::readBufferAsync(BufferRange source)
    {
        std::lock_guard lock(mSubmitMutex);
        mDevice->ensureUsable("MQueue::readBufferAsync");
        GVM_REQUIRE(!source.buffer.isNull(), "MQueue::readBufferAsync received a null source buffer.");
        const uint64_t storageSize = source.buffer->getStorageSize();
        const uint64_t remaining = source.offset >= storageSize ? 0u : (storageSize - source.offset);
        const uint64_t readSize = source.size == WholeSize ? remaining : std::min(source.size, remaining);
        if (readSize == 0u)
        {
            return MReadback(new MReadbackImpl(nullptr, 0u, 0u));
        }
        auto *srcBuf = static_cast<MBuffer *>(source.buffer.get());
        if ((srcBuf->getUsage() & BufferUsage::MapRead) != 0u)
        {
            MReadback rb(new MReadbackImpl(srcBuf->getNativeBuffer(), source.offset, readSize));
            ensureCommandEncoder(mReadbackCommandEncoder);
            mPendingAsyncReadbacks.push_back(rb);
            return rb;
        }
        GVM_REQUIRE((srcBuf->getUsage() & BufferUsage::CopySrc) != 0u,
            "MQueue::readBufferAsync requires the source buffer to support MapRead or CopySrc.");
        Buffer staging = createReadbackStagingBuffer("_ReadbackBuffer_", readSize);
        getOrCreateReadbackBlitPassEncoder()->copyBufferToBuffer(BufferRange(source.buffer, source.offset, readSize), BufferRange(staging, 0u, readSize));
        MReadback rb(new MReadbackImpl(static_cast<MBuffer *>(staging.get())->getNativeBuffer(), 0u, readSize));
        mPendingAsyncReadbacks.push_back(rb);
        return rb;
    }

    Readback MQueue::readTextureAsync(const ImageCopyTexture &src, const TextureDataLayout &layout, const Extent3D &readSize)
    {
        std::lock_guard lock(mSubmitMutex);
        mDevice->ensureUsable("MQueue::readTextureAsync");
        const auto fp = validateTextureTransfer(src, nullptr, 0u, false, true, layout, readSize, 1u, "MQueue::readTextureAsync");
        if (readSize.width == 0u || readSize.height == 0u || readSize.depth == 0u)
        {
            return MReadback(new MReadbackImpl(nullptr, 0u, 0u));
        }
        Buffer staging = createReadbackStagingBuffer("_ReadbackTextureBuffer_", fp.minimumDataBytes);
        getOrCreateReadbackBlitPassEncoder()->copyTextureToBuffer(
            src, {{layout.offset, static_cast<uint32_t>(fp.bytesPerRow), static_cast<uint32_t>(fp.rowsPerImage)}, staging}, readSize);
        const uint64_t payloadBytes = fp.minimumDataBytes - layout.offset;
        MReadback rb(new MReadbackImpl(static_cast<MBuffer *>(staging.get())->getNativeBuffer(), layout.offset, payloadBytes));
        mPendingAsyncReadbacks.push_back(rb);
        return rb;
    }

    void MQueue::submit(const eastl::vector<CommandEncoder> &encoders) { submitBatch(encoders, nullptr); }
    Submission MQueue::submit(const eastl::vector<CommandEncoder> &encoders, const eastl::vector<Submission> &waits) { return submitBatch(encoders, &waits); }

    Submission MQueue::submitBatch(const eastl::vector<CommandEncoder> &encoders, const eastl::vector<Submission> *waits)
    {
        std::lock_guard lock(mSubmitMutex);
        mDevice->ensureUsable("MQueue::submit");
        const auto autoreleasePool = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
        GVMCpuProbeScopeDetail(mDevice, QueueProbeCategory, "MQueue::submit",
            "queue={} user_encoders={} pending_buffer_readbacks={} pending_texture_readbacks={}",
            mQueueName.c_str(), encoders.size(), mPendingBufferReadbacks.size(), mPendingTextureReadbacks.size());
        GVMCpuProbeValueU64(mDevice, QueueProbeCategory, "metal_queue.submit.user_encoder_count", encoders.size());

        for (const auto &encoder : encoders)
        {
            const auto *native = static_cast<const MCommandEncoder *>(encoder.get());
            GVM_REQUIRE(native != nullptr, "Submission requires non-null Metal command encoders.");
            native->validateSubmission(*mNativeQueue, waits != nullptr);
        }

        CommandEncoder dependencyEncoder;
        CommandEncoder completionEncoder;
        eastl::shared_ptr<MSubmissionState> completion;
        if (waits != nullptr)
        {
            eastl::unordered_map<MTL::Event *, uint64_t> waitMap;
            for (const auto &dependency : *waits)
            {
                const auto state = eastl::static_pointer_cast<MSubmissionState>(getSubmissionState(dependency));
                const auto dep = state->dependency(mDevice->getDeviceId());
                if (dep.event != nullptr && dep.event != mQueueEvent.get())
                {
                    auto &maxVal = waitMap[dep.event];
                    maxVal = eastl::max(maxVal, dep.value);
                }
            }
            if (!waitMap.empty())
            {
                dependencyEncoder = createCommandEncoder();
                auto *cb = static_cast<MCommandEncoder *>(dependencyEncoder.get())->getNativeCommandEncoder();
                for (const auto &[event, value] : waitMap)
                {
                    cb->encodeWait(event, value);
                }
                dependencyEncoder->end();
            }
            const uint64_t signalValue = mNextEventValue++;
            auto signalOn = [&](const CommandEncoder &enc)
            {
                static_cast<MCommandEncoder *>(enc.get())->getNativeCommandEncoder()->encodeSignalEvent(mQueueEvent.get(), signalValue);
            };
            if (mReadbackCommandEncoder != nullptr)
            {
                closeReadbackPass();
                mReadbackCommandEncoder->end();
                signalOn(mReadbackCommandEncoder);
            }
            else if (!encoders.empty())
            {
                signalOn(encoders.back());
            }
            else if (mWriteBufferCommandEncoder != nullptr)
            {
                closeWritePasses();
                mWriteBufferCommandEncoder->end();
                signalOn(mWriteBufferCommandEncoder);
            }
            else
            {
                completionEncoder = createCommandEncoder();
                signalOn(completionEncoder);
                completionEncoder->end();
            }

            eastl::vector<NS::SharedPtr<MTL::CommandBuffer>> buffers;
            buffers.reserve(encoders.size() + 4u);
            auto pushBuf = [&](const CommandEncoder &enc)
            {
                if (enc)
                {
                    buffers.push_back(NS::RetainPtr(static_cast<MCommandEncoder *>(enc.get())->getNativeCommandEncoder()));
                }
            };
            pushBuf(dependencyEncoder);
            pushBuf(mWriteBufferCommandEncoder);
            for (const auto &enc : encoders)
            {
                pushBuf(enc);
            }
            pushBuf(mReadbackCommandEncoder);
            pushBuf(completionEncoder);
            completion = eastl::make_shared<MSubmissionState>(
                eastl::move(buffers), NS::RetainPtr(mQueueEvent.get()), signalValue,
                mDevice->getDeviceId(), mDevice->getCompletionHandlerTracker());
#if !TARGET_OS_OSX
            eastl::vector<MDeferredQueryResolve> deferredQueries;
            for (const auto &enc : encoders)
            {
                auto pending = static_cast<MCommandEncoder *>(enc.get())->takePendingQueryResolves();
                for (auto &entry : pending)
                {
                    deferredQueries.push_back(eastl::move(entry));
                }
            }
            if (!deferredQueries.empty())
            {
                completion->setPostCompleteHook([resolves = eastl::move(deferredQueries)]() mutable
                {
                    executeDeferredQueryResolves(resolves);
                });
            }
#endif
            completion->arm();
        }

        submitInternal(encoders, dependencyEncoder, completionEncoder);
        const auto waitCb = mLastCommittedEncoder != nullptr
            ? NS::RetainPtr(mLastCommittedEncoder->getNativeCommandEncoder())
            : NS::SharedPtr<MTL::CommandBuffer>{};
        mUploadAllocator.markSubmitted(mNextSubmitSerial);
        postSubmit();
        finalizePendingReadbacks(waitCb.get());
        mDevice->getObjectCache().releaseUnreferenced();
        pollCommittedCommandBuffers();
        return completion ? makeSubmission(eastl::move(completion)) : Submission{};
    }

    void MQueue::destroy()
    {
        eastl::deque<MCommittedCommandBuffer> committedToWait;
        eastl::shared_ptr<MCompletionHandlerTracker> completionTracker;
        {
            std::lock_guard lock(mSubmitMutex);
            committedToWait.swap(mCommittedCommandBuffers);
            if (mDevice != nullptr)
            {
                completionTracker = mDevice->getCompletionHandlerTracker();
            }
        }
        for (const auto &committed : committedToWait)
        {
            committed.commandBuffer->waitUntilCompleted();
            if (committed.commandBuffer->status() == MTL::CommandBufferStatusError)
            {
                GVM_FATAL(commandBufferErrorText(committed.commandBuffer.get(), "Metal submission failed during queue destruction."));
            }
        }
        committedToWait.clear();
        if (completionTracker != nullptr)
        {
            completionTracker->waitUntilIdle();
        }
        std::lock_guard lock(mSubmitMutex);
        GVMCpuProbeScopeDetail(mDevice, QueueProbeCategory, "MQueue::destroy",
            "queue={} pending_buffer_readbacks={} pending_texture_readbacks={}",
            mQueueName.c_str(), mPendingBufferReadbacks.size(), mPendingTextureReadbacks.size());
        closeWritePasses();
        closeReadbackPass();
        mPendingAsyncReadbacks.clear();
        mPendingBufferReadbacks.clear();
        mPendingTextureReadbacks.clear();
        mUploadAllocator.destroy();
        mWriteBufferCommandEncoder = nullptr;
        mReadbackCommandEncoder = nullptr;
        mLastCommittedEncoder = nullptr;
        mCommittedCommandBuffers.clear();
        mQueueEvent.reset();
        mBindlessSyncEvent.reset();
        mPendingBindlessWaitValue = 0u;
        if (mNativeQueue != nullptr)
        {
            if (mDevice != nullptr)
            {
                mDevice->detachResidencySetFromQueue(mNativeQueue);
            }
            mNativeQueue->release();
            mNativeQueue = nullptr;
        }
    }

    CommandEncoder &MQueue::ensureCommandEncoder(CommandEncoder &slot)
    {
        if (!slot)
        {
            slot = createCommandEncoder();
        }
        return slot;
    }

    void MQueue::closeWritePasses()
    {
        endAndResetPass(mWriteBufferBlitPassEncoder);
        endAndResetPass(mComputeCopyPassEncoder);
    }

    void MQueue::closeReadbackPass() { endAndResetPass(mReadbackBlitPassEncoder); }

    BlitPassEncoder MQueue::getOrCreateTopBlitPassEncoder()
    {
        endAndResetPass(mComputeCopyPassEncoder);
        if (!mWriteBufferBlitPassEncoder)
        {
            mWriteBufferBlitPassEncoder = ensureCommandEncoder(mWriteBufferCommandEncoder)->beginBlitPass({});
        }
        return mWriteBufferBlitPassEncoder;
    }

    ComputePassEncoder MQueue::getOrCreateComputeCopyPassEncoder()
    {
        endAndResetPass(mWriteBufferBlitPassEncoder);
        if (!mComputeCopyPassEncoder)
        {
            mComputeCopyPassEncoder = ensureCommandEncoder(mWriteBufferCommandEncoder)->beginComputePass({});
        }
        return mComputeCopyPassEncoder;
    }

    BlitPassEncoder MQueue::getOrCreateReadbackBlitPassEncoder()
    {
        if (!mReadbackBlitPassEncoder)
        {
            mReadbackBlitPassEncoder = ensureCommandEncoder(mReadbackCommandEncoder)->beginBlitPass({});
        }
        return mReadbackBlitPassEncoder;
    }

    void MQueue::trackCommittedCommandBuffer(MCommandEncoder &encoder, const char *role, uint64_t submitSerial)
    {
        if (auto *native = encoder.getNativeCommandEncoder())
        {
            mCommittedCommandBuffers.push_back({NS::RetainPtr(native), role, submitSerial});
            mLastCommittedSubmitSerial = submitSerial;
        }
    }

    void MQueue::pollCommittedCommandBuffers()
    {
        std::string messages;
        for (auto it = mCommittedCommandBuffers.begin(); it != mCommittedCommandBuffers.end();)
        {
            const MTL::CommandBufferStatus status = it->commandBuffer->status();
            if (status == MTL::CommandBufferStatusCompleted)
            {
                it = mCommittedCommandBuffers.erase(it);
                continue;
            }
            if (status == MTL::CommandBufferStatusError)
            {
                appendCommandBufferError(*it, messages);
                it = mCommittedCommandBuffers.erase(it);
                continue;
            }
            ++it;
        }
        mRetiredSubmitSerial = mCommittedCommandBuffers.empty()
            ? mLastCommittedSubmitSerial
            : mCommittedCommandBuffers.front().submitSerial - 1u;
        mUploadAllocator.reclaim(mRetiredSubmitSerial);
        if (!messages.empty())
        {
            GVM_FATAL(messages.c_str());
        }
    }

    void MQueue::commitBindlessWaitIfNeeded()
    {
        if (mPendingBindlessWaitValue == 0u || !mBindlessSyncEvent)
        {
            return;
        }
        CommandEncoder waitEncoder = createCommandEncoder();
        static_cast<MCommandEncoder *>(waitEncoder.get())->getNativeCommandEncoder()->encodeWait(mBindlessSyncEvent.get(), mPendingBindlessWaitValue);
        waitEncoder->end();
        commitCommandEncoder(waitEncoder, "bindless_wait", false);
        mPendingBindlessWaitValue = 0u;
    }

    void MQueue::encodeBindlessSignalIfNeeded(const CommandEncoder &encoder)
    {
        auto *metalEnc = static_cast<MCommandEncoder *>(encoder.get());
        if (metalEnc != nullptr && metalEnc->wroteBindlessTexture() && mBindlessSyncEvent)
        {
            const uint64_t barrierVal = mNextBindlessEventValue++;
            metalEnc->getNativeCommandEncoder()->encodeSignalEvent(mBindlessSyncEvent.get(), barrierVal);
            mPendingBindlessWaitValue = barrierVal;
        }
    }

    void MQueue::submitInternal(const eastl::vector<CommandEncoder> &encoders, const CommandEncoder &dependency, const CommandEncoder &completion)
    {
        GVMCpuProbeScopeDetail(mDevice, QueueProbeCategory, "MQueue::submitInternal",
            "queue={} user_encoders={} has_write={} has_readback={}",
            mQueueName.c_str(), encoders.size(), mWriteBufferCommandEncoder != nullptr, mReadbackCommandEncoder != nullptr);
        mLastCommittedEncoder = nullptr;
        if (dependency)
        {
            commitCommandEncoder(dependency, "dependency", false);
        }
        if (mWriteBufferCommandEncoder != nullptr)
        {
            closeWritePasses();
            commitBindlessWaitIfNeeded();
            encodeBindlessSignalIfNeeded(mWriteBufferCommandEncoder);
            commitCommandEncoder(mWriteBufferCommandEncoder, "write", true);
        }
        for (const auto &encoder : encoders)
        {
            commitBindlessWaitIfNeeded();
            encodeBindlessSignalIfNeeded(encoder);
            commitCommandEncoder(encoder, "user", false);
        }
        if (mReadbackCommandEncoder != nullptr)
        {
            closeReadbackPass();
            commitBindlessWaitIfNeeded();
            commitCommandEncoder(mReadbackCommandEncoder, "readback", true);
            auto *nativeRb = static_cast<MCommandEncoder *>(mReadbackCommandEncoder.get())->getNativeCommandEncoder();
            for (auto &asyncRb : mPendingAsyncReadbacks)
            {
                asyncRb->assignCommandBuffer(*nativeRb);
            }
            mPendingAsyncReadbacks.clear();
        }
        if (completion)
        {
            commitCommandEncoder(completion, "completion", false);
        }
    }

    void MQueue::commitCommandEncoder(const CommandEncoder &encoder, const char *role, bool endEncoder)
    {
        auto *metalEnc = static_cast<MCommandEncoder *>(encoder.get());
        if (endEncoder)
        {
            metalEnc->end();
        }
        trackCommittedCommandBuffer(*metalEnc, role, mNextSubmitSerial);
        metalEnc->commit();
        mLastCommittedEncoder = metalEnc;
    }

    void MQueue::finalizePendingReadbacks(MTL::CommandBuffer *waitCommandBuffer)
    {
        GVMCpuProbeScopeDetail(mDevice, QueueProbeCategory, "MQueue::finalizePendingReadbacks",
            "queue={} pending_buffer_readbacks={} pending_texture_readbacks={} has_wait_command_buffer={}",
            mQueueName.c_str(), mPendingBufferReadbacks.size(), mPendingTextureReadbacks.size(), waitCommandBuffer != nullptr);
        if (mPendingBufferReadbacks.empty() && mPendingTextureReadbacks.empty())
        {
            return;
        }
        eastl::vector<PendingBufferReadback> pendingBuffers;
        eastl::vector<PendingTextureReadback> pendingTextures;
        pendingBuffers.swap(mPendingBufferReadbacks);
        pendingTextures.swap(mPendingTextureReadbacks);
        GVMCpuProbeValueU64(mDevice, QueueProbeCategory, "metal_queue.readback.pending_buffer_count", pendingBuffers.size());
        GVMCpuProbeValueU64(mDevice, QueueProbeCategory, "metal_queue.readback.pending_texture_count", pendingTextures.size());

        bool needsHostCopy = false;
        for (const auto &p : pendingBuffers)
        {
            needsHostCopy |= p.destination != nullptr;
        }
        for (const auto &p : pendingTextures)
        {
            needsHostCopy |= p.destination != nullptr;
        }
        if (needsHostCopy && waitCommandBuffer != nullptr)
        {
            waitCommandBuffer->waitUntilCompleted();
            if (waitCommandBuffer->status() == MTL::CommandBufferStatusError)
            {
                GVM_FATAL(commandBufferErrorText(
                    waitCommandBuffer, "Metal command buffer failed before synchronous readback."));
            }
        }
        for (const auto &p : pendingBuffers)
        {
            if (p.destination == nullptr)
            {
                continue;
            }
            Private::MappedBufferScope mapped(p.usesDirectMapping ? p.source.buffer : p.stagingBuffer);
            const void *ptr = mapped.getConstMappedRange(p.source.offset, p.size);
            GVM_REQUIRE(ptr != nullptr, "MQueue::finalizePendingReadbacks received a null mapped pointer while resolving buffer readback.");
            std::memcpy(p.destination, ptr, p.size);
        }
        for (const auto &p : pendingTextures)
        {
            if (p.destination == nullptr)
            {
                continue;
            }
            Private::MappedBufferScope mapped(p.stagingBuffer);
            const auto *ptr = static_cast<const uint8_t *>(mapped.getConstMappedRange(0u, WholeMapSize));
            GVM_REQUIRE(ptr != nullptr, "MQueue::finalizePendingReadbacks received a null mapped pointer while resolving texture readback.");
            Detail::copyTextureRows(ptr, static_cast<uint8_t *>(p.destination), p.tightRowBytes,
                p.stagingBytesPerRow, p.stagingBytesPerImage, p.destinationBytesPerRow, p.destinationBytesPerImage, p.rowCount, p.depth);
        }
    }

    void MQueue::postSubmit()
    {
        mWriteBufferCommandEncoder = nullptr;
        mWriteBufferBlitPassEncoder = nullptr;
        mComputeCopyPassEncoder = nullptr;
        mReadbackCommandEncoder = nullptr;
        mReadbackBlitPassEncoder = nullptr;
        mLastCommittedEncoder = nullptr;
        ++mNextSubmitSerial;
    }
} // namespace GVM::RHI::Metal
