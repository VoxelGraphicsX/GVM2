#include "VKQueue.hpp"
#include "VKReadback.hpp"

#include "Private/TimeUtils.hpp"
#include "VKBlitPassEncoder.hpp"
#include "VKBuffer.hpp"
#include "VKCommandEncoder.hpp"
#include "VKDevice.hpp"
#include "VKDiagnostics.hpp"
#include "VKSwapchain.hpp"
#include "VKSyncUtils.hpp"
#include "VKTaskDependencyResolver.hpp"
#include "VKTexture.hpp"

#include <EASTL/algorithm.h>
#include <EASTL/make_intrusive.h>
#include <EASTL/unordered_set.h>
#include <EASTL/utility.h>

#include <GVMRHI/GVMCpuProbe.hpp>
#include <GVMRHI/Private/RHIBufferContracts.hpp>
#include <GVMRHI/Private/TextureCopyFootprint.hpp>

#include <chrono>
#include <cstdint>
#include <functional>

namespace GVM::RHI::Vulkan
{
    namespace
    {
        constexpr eastl::string_view QueueLogCategory = "gvmrhi.vulkan.queue";
        // High-water mark for tracked submissions; queue-internal commands can expand one frame into multiple submissions.
        constexpr size_t kMaxTrackedSubmissions = 64u;
        constexpr uint64_t kHostGpuWaitTimeoutMilliseconds = 2000u;
        constexpr uint64_t kHostGpuWaitTimeoutNanoseconds = 2'000'000'000ull;

        /** Temporarily unlocks a held recursive mutex lock for a blocking wait and re-acquires it on scope exit. */
        class ScopedUnlock final
        {
        public:
            explicit ScopedUnlock(std::unique_lock<std::recursive_mutex> &lock) : mLock(lock) { mLock.unlock(); }
            ScopedUnlock(const ScopedUnlock &) = delete;
            ScopedUnlock &operator=(const ScopedUnlock &) = delete;
            ~ScopedUnlock() { mLock.lock(); }

        private:
            std::unique_lock<std::recursive_mutex> &mLock;
        };

        /** Ends and clears an optional pass encoder handle. */
        template <typename PassHandle>
        void endAndResetPass(PassHandle &pass)
        {
            if (pass != nullptr)
            {
                pass->end();
                pass = nullptr;
            }
        }

        /** Resolves a WholeSize or explicit transfer size against a BufferRange. */
        uint64_t resolveBufferTransferSize(const BufferRange &range, uint64_t requestedSize, const char *apiName)
        {
            (void)apiName;
            const uint64_t resolved = requestedSize == WholeSize ? range.size : requestedSize;
            GVM_REQUIRE(resolved <= range.size, "VKQueue transfer requested more bytes than the supplied BufferRange.");
            return resolved;
        }

        /** Validates that a Buffer handle refers to a live VKBuffer belonging to device. */
        VKBuffer *validateQueueBuffer(const char *apiName, const Buffer &buffer, const VKDevice *device)
        {
            (void)apiName;
            auto *vkBuffer = static_cast<VKBuffer *>(buffer.get());
            GVM_REQUIRE(vkBuffer != nullptr && !vkBuffer->isDestroyed(), "VKQueue operation requires a live Vulkan buffer.");
            GVM_REQUIRE(&vkBuffer->getDevice() == device, "VKQueue buffer belongs to a different Vulkan device.");
            return vkBuffer;
        }

        /** Validates a texture host transfer target and returns its minimum required byte footprint. */
        uint64_t validateTextureTransferBytes(
            const char *apiName, const Texture &texture, const TextureDataLayout &layout, const Extent3D &extent,
            const void *hostData, uint64_t hostDataSize, bool requireHostData)
        {
            GVM_REQUIRE(!texture.isNull() && (!requireHostData || hostData != nullptr),
                "VKQueue texture transfer requires a valid texture and host data pointer.");
            const uint64_t requiredBytes = Private::computeTextureCopyFootprint(apiName, texture->getFormat(), layout, extent, 1u).minimumDataBytes;
            GVM_REQUIRE(!requireHostData || hostDataSize >= requiredBytes,
                "VKQueue texture transfer dataSize is smaller than the required footprint.");
            return requiredBytes;
        }

        /** Allocates one host-readable staging buffer for a queue readback operation. */
        [[nodiscard]] Buffer createQueueReadbackBuffer(
            VKDevice &device, const eastl::string &queueName, const char *labelSuffix, uint64_t readbackId, uint64_t size)
        {
            return device.createBuffer({.label = queueName + labelSuffix + eastl::to_string(readbackId), .usage = BufferUsage::CopyDst | BufferUsage::MapRead, .size = size});
        }

        /** Adds a binary WSI semaphore once and merges its required pipeline stages. */
        void appendPresentSemaphore(eastl::vector<vk::SemaphoreSubmitInfo> &infos, vk::Semaphore semaphore, vk::PipelineStageFlags2 stageMask)
        {
            for (auto &info : infos)
            {
                if (info.semaphore == semaphore)
                {
                    info.stageMask |= stageMask;
                    return;
                }
            }
            infos.push_back(vk::SemaphoreSubmitInfo{}.setSemaphore(semaphore).setStageMask(stageMask));
        }

        /** Returns the diagnostic submit-kind label for a collected queue batch. */
        [[nodiscard]] const char *selectCollectedSubmitKind(
            size_t commandBufferCount, size_t internalCommandBufferCount, bool includedDeferredCopies)
        {
            if (commandBufferCount <= internalCommandBufferCount)
            {
                return includedDeferredCopies ? "internal_deferred_copy" : "internal_batch";
            }
            if (internalCommandBufferCount == 0u)
            {
                return "user_render";
            }
            return includedDeferredCopies ? "user_render_with_internal_deferred_copy" : "user_render_with_internal_batch";
        }

        /** Locates any pending direct-present swapchain synchronization across submitted encoders. */
        void collectDirectPresentSubmitSync(
            VKQueue *queue, const eastl::vector<CommandEncoder> &encoders,
            VKPresentManager::DirectPresentSubmitSync &outPresentSync)
        {
            const VKPresentManager *presentManager = queue->getDevice() != nullptr ? &queue->getDevice()->getPresentManager() : nullptr;
            if (presentManager == nullptr || !presentManager->hasActive())
            {
                return;
            }
            for (const CommandEncoder &encoder : encoders)
            {
                auto *vkEnc = static_cast<VKCommandEncoder *>(encoder.get());
                if (vkEnc == nullptr)
                {
                    continue;
                }
                VKPresentManager::DirectPresentSubmitSync sync = {};
                if (presentManager->tryFindPendingDirectPresentSubmit(vkEnc->getRetainedTextures(), sync))
                {
                    GVM_REQUIRE(outPresentSync.texture == nullptr || outPresentSync.texture == sync.texture,
                        "VKQueue cannot submit multiple pending direct-present swapchain textures in one submission.");
                    outPresentSync = sync;
                }
            }
        }

        /** Collects binary WSI waits/signals without changing caller-owned submit data. */
        void prepareSubmitInfoSynchronization(
            const vk::SubmitInfo2 *submitTemplate, const VKPresentManager::DirectPresentSubmitSync &directPresentSync,
            eastl::vector<vk::SemaphoreSubmitInfo> &waits, eastl::vector<vk::SemaphoreSubmitInfo> &signals)
        {
            if (submitTemplate != nullptr)
            {
                if (submitTemplate->waitSemaphoreInfoCount != 0u)
                {
                    waits.assign(submitTemplate->pWaitSemaphoreInfos, submitTemplate->pWaitSemaphoreInfos + submitTemplate->waitSemaphoreInfoCount);
                }
                if (submitTemplate->signalSemaphoreInfoCount != 0u)
                {
                    signals.assign(submitTemplate->pSignalSemaphoreInfos, submitTemplate->pSignalSemaphoreInfos + submitTemplate->signalSemaphoreInfoCount);
                }
            }
            if (directPresentSync.texture != nullptr)
            {
                appendPresentSemaphore(waits, directPresentSync.acquireSemaphore, directPresentSync.acquireStageMask);
                appendPresentSemaphore(signals, directPresentSync.renderCompleteSemaphore, vk::PipelineStageFlagBits2::eAllCommands);
            }
        }
    } // namespace

    vk::Queue VKQueue::getNativeQueue() const { return mQueue; }
    uint32_t VKQueue::getQueueFamilyIndex() const { return mQueueFamilyIndex; }
    uint64_t VKQueue::getLastRetiredSubmissionId() const { return mSubmissionManager.getLastRetiredSubmissionId(); }
    VKDevice *VKQueue::getDevice() const { return mDevice; }
    const eastl::string &VKQueue::getQueueName() const { return mQueueName; }
    VKResourceStateDB &VKQueue::getResourceStateDB() { return mDevice->getResourceStateDB(); }
    const VKResourceStateDB &VKQueue::getResourceStateDB() const { return mDevice->getResourceStateDB(); }
    const eastl::shared_ptr<Internal::LogContext> &VKQueue::getLogContext() const { return mLogContext; }
    Logger VKQueue::getLogger() const { return mLogger; }
    bool VKQueue::hasPendingInternalCommands() const { return mInternalCopyCommandEncoder != nullptr || mInternalReadbackCommandEncoder != nullptr; }
    eastl::weak_ptr<VKQueueCommandContextPool> VKQueue::getCommandContextPoolHandle() const { return mCommandContextPool; }
    vk::SemaphoreSubmitInfo VKQueue::timelineWait(uint64_t value) const { return mSubmissionManager.timelineWait(value); }
    uint32_t VKQueue::getDeviceQueueIndex() const { return mDeviceQueueIndex; }
    bool VKQueue::isRetired(VKSubmissionSerial serial) const { return mSubmissionManager.isRetired(serial); }
    uint64_t VKQueue::getUserSubmitCount() const { ScopedLock lock(mDevice->submissionMutex()); return mSubmissionManager.getUserSubmitCount(); }
    uint64_t VKQueue::getBackendSubmitCount() const { ScopedLock lock(mDevice->submissionMutex()); return mSubmissionManager.getBackendSubmitCount(); }
    VKSubmissionSerial VKQueue::getMostRecentSubmissionSerial() const { ScopedLock lock(mDevice->submissionMutex()); return mSubmissionManager.getMostRecentSubmissionSerial(); }
    bool VKQueue::isSubmissionSignaled(VKSubmissionSerial serial) const { ScopedLock lock(mDevice->submissionMutex()); return mSubmissionManager.isSubmissionSignaled(serial); }
    void VKQueue::submit(const eastl::vector<CommandEncoder> &encoders) { submitInternal(encoders, nullptr); }
    Submission VKQueue::submit(const eastl::vector<CommandEncoder> &encoders, const eastl::vector<Submission> &waits) { return submitInternal(encoders, &waits); }
    void VKQueue::destroy() { destroyInternal(true); }
    void VKQueue::destroyAfterDeviceIdle() { destroyInternal(false); }
    void VKQueue::ensureUsable(const char *apiName) const { ensureAlive(apiName); }

    Extent3D VKQueue::getImageTransferGranularity() const
    {
        if (mDevice == nullptr)
        {
            return {1u, 1u, 1u};
        }
        const auto &families = mDevice->getCapabilities().getQueueFamilyProperties();
        if (mQueueFamilyIndex >= families.size())
        {
            return {1u, 1u, 1u};
        }
        const auto &g = families[mQueueFamilyIndex].minImageTransferGranularity;
        return {g.width, g.height, g.depth};
    }

    TimestampQuerySupport VKQueue::getTimestampQuerySupport() const
    {
        if (mDevice == nullptr)
        {
            return {};
        }
        TimestampQuerySupport support = mDevice->getTimestampQuerySupport();
        if (support.supported == False)
        {
            return support;
        }
        const auto &families = mDevice->getCapabilities().getQueueFamilyProperties();
        if (mQueueFamilyIndex >= families.size())
        {
            return {};
        }
        const auto &family = families[mQueueFamilyIndex];
        const bool supportsInLineReset = (family.queueFlags & (vk::QueueFlagBits::eGraphics | vk::QueueFlagBits::eCompute)) != vk::QueueFlags{};
        if (family.timestampValidBits == 0u || !supportsInLineReset)
        {
            support.supported = False;
            support.passTimestampWritesSupported = False;
            support.validBits = 0u;
            return support;
        }
        support.validBits = family.timestampValidBits;
        return support;
    }

    void VKQueue::init(VKDevice *device, uint32_t queueFamilyIndex, vk::Queue queue, const eastl::string &queueName, uint32_t deviceQueueIndex)
    {
        GVM_REQUIRE(device != nullptr && queue != vk::Queue{}, "VKQueue::init requires a valid device and queue.");
        mDevice = device;
        mLogger = device->getLogger();
        mLogContext = device->getLogContext();
        mQueueFamilyIndex = queueFamilyIndex;
        mDeviceQueueIndex = deviceQueueIndex;
        mQueue = queue;
        mQueueName = queueName;
        mDestroyed.store(false, eastl::memory_order_release);

        mCommandContextPool = eastl::make_shared<VKQueueCommandContextPool>();
        mCommandContextPool->init(mDevice->getNativeDevice(), queueFamilyIndex);
        mSubmissionManager.init(*mDevice, queueName);
        mUploadAllocator.init(mDevice);
        mPendingReadbackTracker.init(this);
        mInternalCopyCommandEncoder = nullptr;
        mInternalBlitCopyPassEncoder = nullptr;
        mInternalComputeCopyPassEncoder = nullptr;
        mInternalReadbackCommandEncoder = nullptr;
        mInternalReadbackBlitPassEncoder = nullptr;
        const auto &families = mDevice->getCapabilities().getQueueFamilyProperties();
        GVMLogInfo(this, QueueLogCategory,
            "event=queue_init queue={} queue_family_index={} deferred_copy_mode=per_submission_encoder crash_breadcrumbs_macro={} timestamp_valid_bits={}",
            mQueueName.c_str(), mQueueFamilyIndex, false, mQueueFamilyIndex < families.size() ? families[mQueueFamilyIndex].timestampValidBits : 0u);
    }

    CommandEncoder &VKQueue::ensureInternalEncoderLocked(CommandEncoder &slot)
    {
        if (slot == nullptr)
        {
            slot = createCommandEncoderLocked();
        }
        return slot;
    }

    VKBlitPassEncoder &VKQueue::getOrCreateInternalBlitCopyPassLocked()
    {
        endAndResetPass(mInternalComputeCopyPassEncoder);
        if (mInternalBlitCopyPassEncoder == nullptr)
        {
            mInternalBlitCopyPassEncoder = ensureInternalEncoderLocked(mInternalCopyCommandEncoder)->beginBlitPass({});
        }
        return *static_cast<VKBlitPassEncoder *>(mInternalBlitCopyPassEncoder.get());
    }

    ComputePassEncoder VKQueue::getOrCreateInternalComputeCopyPassEncoderLocked()
    {
        endAndResetPass(mInternalBlitCopyPassEncoder);
        if (mInternalComputeCopyPassEncoder == nullptr)
        {
            mInternalComputeCopyPassEncoder = ensureInternalEncoderLocked(mInternalCopyCommandEncoder)->beginComputePass({});
        }
        return mInternalComputeCopyPassEncoder;
    }

    VKBlitPassEncoder &VKQueue::getOrCreateInternalReadbackBlitPassLocked()
    {
        if (mInternalReadbackBlitPassEncoder == nullptr)
        {
            mInternalReadbackBlitPassEncoder = ensureInternalEncoderLocked(mInternalReadbackCommandEncoder)->beginBlitPass({});
        }
        return *static_cast<VKBlitPassEncoder *>(mInternalReadbackBlitPassEncoder.get());
    }

    void VKQueue::appendInternalEncoderLocked(
        CommandEncoder &encoderSlot, BlitPassEncoder &blitPass, ComputePassEncoder *computePass,
        eastl::vector<vk::CommandBuffer> &commandBuffers, eastl::vector<CommandEncoder> &encoders, bool &containsDeferredCopies)
    {
        if (encoderSlot == nullptr)
        {
            return;
        }
        endAndResetPass(blitPass);
        if (computePass != nullptr)
        {
            endAndResetPass(*computePass);
        }
        auto *encoder = static_cast<VKCommandEncoder *>(encoderSlot.get());
        if (!encoder->isEnded())
        {
            encoder->end();
        }
        containsDeferredCopies = true;
        commandBuffers.push_back(encoder->getNativeCommandBuffer());
        encoders.push_back(encoderSlot);
    }

    void VKQueue::destroyInternalPendingCommandsLocked()
    {
        endAndResetPass(mInternalBlitCopyPassEncoder);
        endAndResetPass(mInternalComputeCopyPassEncoder);
        endAndResetPass(mInternalReadbackBlitPassEncoder);
        for (CommandEncoder *slot : {&mInternalCopyCommandEncoder, &mInternalReadbackCommandEncoder})
        {
            if (*slot != nullptr)
            {
                recycleCommandBufferContext(static_cast<VKCommandEncoder *>(slot->get())->takeCommandBufferContext());
                *slot = nullptr;
            }
        }
    }

    void VKQueue::recycleCommandBufferContext(eastl::shared_ptr<VKCommandBufferContext> context)
    {
        if (context && !mDestroyed.load(eastl::memory_order_acquire) && mCommandContextPool)
        {
            mCommandContextPool->recycle(eastl::move(context));
        }
    }

    CommandEncoder VKQueue::createCommandEncoder()
    {
        ensureUsable("VKQueue::createCommandEncoder");
        eastl::shared_ptr<VKCommandBufferContext> context = mCommandContextPool->tryAcquire();
        if (!context)
        {
            if (std::unique_lock<std::recursive_mutex> lock(mDevice->submissionMutex(), std::try_to_lock); lock.owns_lock())
            {
                pollCompletedSubmissions();
            }
            context = mCommandContextPool->acquire();
        }
        CommandEncoder encoder = new VKCommandEncoder();
        static_cast<VKCommandEncoder *>(encoder.get())->init(*this, eastl::move(context));
        return encoder;
    }

    void VKQueue::recordHostWrite(VKBuffer &buffer)
    {
        ScopedLock lock(mDevice->submissionMutex());
        getResourceStateDB().recordExternalBufferUsage(buffer, vk::PipelineStageFlagBits2::eHost, vk::AccessFlagBits2::eHostWrite);
    }

    void VKQueue::writeBuffer(BufferRange buffer, void const *data, uint64_t size)
    {
        ensureUsable("VKQueue::writeBuffer");
        GVM_REQUIRE(data != nullptr && !buffer.buffer.isNull(),
            "VKQueue::writeBuffer requires a valid destination buffer and source data.");
        const uint64_t bytes = resolveBufferTransferSize(buffer, size, "VKQueue::writeBuffer");
        ScopedLock lock(mDevice->submissionMutex());
        (void)validateQueueBuffer("VKQueue::writeBuffer", buffer.buffer, mDevice);
        if (bytes == 0u)
        {
            return;
        }
        const VKUploadSlice slice = allocateUploadSliceLocked(data, bytes);
        getOrCreateInternalBlitCopyPassLocked().copyNativeBufferToBuffer(slice.buffer, slice.offset, {buffer.buffer, buffer.offset, bytes});
    }

    void VKQueue::readBuffer(BufferRange buffer, void *data, uint64_t size)
    {
        ensureUsable("VKQueue::readBuffer");
        GVM_REQUIRE(data != nullptr && !buffer.buffer.isNull(),
            "VKQueue::readBuffer requires a valid source buffer and destination pointer.");
        const uint64_t bytes = resolveBufferTransferSize(buffer, size, "VKQueue::readBuffer");
        ScopedLock lock(mDevice->submissionMutex());
        auto *sourceBuffer = validateQueueBuffer("VKQueue::readBuffer", buffer.buffer, mDevice);
        if (bytes == 0u)
        {
            return;
        }
        const uint64_t readbackId = mReadbackSequence++;
        if (sourceBuffer->isHostVisible() && sourceBuffer->supportsCpuRead() && sourceBuffer->getPersistentMappedData() != nullptr)
        {
            mPendingReadbackTracker.enqueueDirect(readbackId, BufferRange(buffer.buffer, buffer.offset, bytes), data, bytes);
            return;
        }
        Buffer staging = createQueueReadbackBuffer(*mDevice, mQueueName, "_ReadbackBuffer_", readbackId, bytes);
        getOrCreateInternalReadbackBlitPassLocked().copyBufferToBuffer(BufferRange(buffer.buffer, buffer.offset, bytes), BufferRange(staging, 0u, bytes));
        mPendingReadbackTracker.enqueueStaging(readbackId, staging, data, bytes);
    }

    Readback VKQueue::readBufferAsync(BufferRange source)
    {
        ensureUsable("VKQueue::readBufferAsync");
        GVM_REQUIRE(!source.buffer.isNull(), "VKQueue::readBufferAsync requires a valid source buffer.");
        ScopedLock lock(mDevice->submissionMutex());
        auto *sourceBuffer = validateQueueBuffer("VKQueue::readBufferAsync", source.buffer, mDevice);
        const uint64_t bytes = resolveBufferRangeSize("VKQueue::readBufferAsync", sourceBuffer, source.offset, source.size);
        auto readback = VKReadback(new VKReadbackImpl(mSubmissionManager.timeline()));
        if (bytes == 0u)
        {
            return readback;
        }
        const uint64_t readbackId = mReadbackSequence++;
        if (sourceBuffer->isHostVisible() && sourceBuffer->supportsCpuRead() && sourceBuffer->getPersistentMappedData() != nullptr)
        {
            readback->initDirect(source.buffer, source.offset, bytes);
            mPendingReadbackTracker.enqueueAsyncDirect(readbackId, readback, BufferRange(source.buffer, source.offset, bytes));
            return readback;
        }
        Buffer staging = createQueueReadbackBuffer(*mDevice, mQueueName, "_ReadbackBuffer_", readbackId, bytes);
        readback->initStaging(staging, bytes);
        getOrCreateInternalReadbackBlitPassLocked().copyBufferToBuffer(BufferRange(source.buffer, source.offset, bytes), BufferRange(staging, 0u, bytes));
        mPendingReadbackTracker.enqueueAsyncStaging(readbackId, readback, staging);
        return readback;
    }

    Readback VKQueue::readTextureAsync(const ImageCopyTexture &source, const TextureDataLayout &dataLayout, const Extent3D &readSize)
    {
        ensureUsable("VKQueue::readTextureAsync");
        const uint64_t requiredBytes = validateTextureTransferBytes("VKQueue::readTextureAsync", source.texture, dataLayout, readSize, nullptr, 0u, false);
        GVM_REQUIRE((static_cast<const VKTexture *>(source.texture.get())->getUsage() & TextureUsage::CopySrc) != 0u,
            "VKQueue::readTextureAsync requires TextureUsage::CopySrc on the source texture.");
        ScopedLock lock(mDevice->submissionMutex());
        auto readback = VKReadback(new VKReadbackImpl(mSubmissionManager.timeline()));
        if (readSize.width == 0u || readSize.height == 0u || readSize.depth == 0u)
        {
            return readback;
        }
        const uint64_t readbackId = mReadbackSequence++;
        Buffer staging = createQueueReadbackBuffer(*mDevice, mQueueName, "_ReadbackTextureBuffer_", readbackId, requiredBytes);
        readback->initStaging(staging, requiredBytes - dataLayout.offset, dataLayout.offset);
        getOrCreateInternalReadbackBlitPassLocked().copyTextureToBuffer(
            source, staging, static_cast<VKBuffer *>(staging.get())->getNativeBuffer(), 0u, requiredBytes, dataLayout, readSize);
        mPendingReadbackTracker.enqueueAsyncStaging(readbackId, readback, staging);
        return readback;
    }

    void VKQueue::writeTexture(const ImageCopyTexture &destination, void const *data, uint64_t dataSize, const TextureDataLayout &dataLayout, const Extent3D &writeSize)
    {
        ensureUsable("VKQueue::writeTexture");
        const uint64_t requiredBytes = validateTextureTransferBytes("VKQueue::writeTexture", destination.texture, dataLayout, writeSize, data, dataSize, true);
        if (writeSize.width == 0u || writeSize.height == 0u || writeSize.depth == 0u)
        {
            return;
        }
        ScopedLock lock(mDevice->submissionMutex());
        const VKUploadSlice slice = allocateUploadSliceLocked(data, requiredBytes);
        getOrCreateInternalBlitCopyPassLocked().copyBufferToTexture({}, slice.buffer, slice.offset, requiredBytes, dataLayout, destination, writeSize);
    }

    void VKQueue::readTexture(const ImageCopyTexture &source, void *data, uint64_t dataSize, const TextureDataLayout &dataLayout, const Extent3D &readSize)
    {
        ensureUsable("VKQueue::readTexture");
        const uint64_t requiredBytes = validateTextureTransferBytes("VKQueue::readTexture", source.texture, dataLayout, readSize, data, dataSize, true);
        if (readSize.width == 0u || readSize.height == 0u || readSize.depth == 0u)
        {
            return;
        }
        ScopedLock lock(mDevice->submissionMutex());
        const uint64_t readbackId = mReadbackSequence++;
        Buffer staging = createQueueReadbackBuffer(*mDevice, mQueueName, "_ReadbackTextureBuffer_", readbackId, requiredBytes);
        getOrCreateInternalReadbackBlitPassLocked().copyTextureToBuffer(
            source, staging, static_cast<VKBuffer *>(staging.get())->getNativeBuffer(), 0u, requiredBytes, dataLayout, readSize);
        const uint64_t copyBytes = requiredBytes - dataLayout.offset;
        mPendingReadbackTracker.enqueueStaging(
            readbackId, staging, static_cast<uint8_t *>(data) + dataLayout.offset, copyBytes, dataLayout.offset);
    }

    void VKQueue::uploadTexture(Texture destination, void const *data, uint64_t dataStorageBytes, const eastl::vector<uint64_t> &mipmapOffsetBytes)
    {
        ensureUsable("VKQueue::uploadTexture");
        GVM_REQUIRE(data != nullptr && !destination.isNull(),
            "VKQueue::uploadTexture requires a valid destination texture and source data.");
        GVM_REQUIRE(mipmapOffsetBytes.size() >= destination->getMipLevelCount(),
            "VKQueue::uploadTexture requires one mip offset per destination mip level.");
        ScopedLock lock(mDevice->submissionMutex());
        const VKUploadSlice slice = allocateUploadSliceLocked(data, dataStorageBytes);
        getOrCreateInternalBlitCopyPassLocked().copyBufferToTextureMipChain({}, slice.buffer, slice.offset, dataStorageBytes, destination, mipmapOffsetBytes);
    }

    void VKQueue::uploadTexture(Texture destination, BufferRange bufferRange, const eastl::vector<uint64_t> &mipmapOffsetBytes)
    {
        ensureUsable("VKQueue::uploadTexture");
        GVM_REQUIRE(!destination.isNull() && !bufferRange.buffer.isNull(),
            "VKQueue::uploadTexture requires a valid destination texture and source buffer.");
        GVM_REQUIRE(mipmapOffsetBytes.size() >= destination->getMipLevelCount(),
            "VKQueue::uploadTexture requires one mip offset per destination mip level.");
        ScopedLock lock(mDevice->submissionMutex());
        getOrCreateInternalBlitCopyPassLocked().copyBufferToTextureMipChain(bufferRange, destination, mipmapOffsetBytes);
    }

    void VKQueue::copyBufferToBuffer(BufferRange source, BufferRange destination)
    {
        ensureUsable("VKQueue::copyBufferToBuffer");
        ScopedLock lock(mDevice->submissionMutex());
        getOrCreateInternalBlitCopyPassLocked().copyBufferToBuffer(source, destination);
    }

    void VKQueue::copyBufferToTexture(const ImageCopyBuffer &source, const ImageCopyTexture &destination, const Extent3D &copySize)
    {
        ensureUsable("VKQueue::copyBufferToTexture");
        ScopedLock lock(mDevice->submissionMutex());
        const vk::Buffer nativeBuf = source.buffer.isNull() ? vk::Buffer{} : static_cast<VKBuffer *>(source.buffer.get())->getNativeBuffer();
        const uint64_t size = destination.texture.isNull() ? 0u
            : Private::computeTextureCopyFootprint("VKQueue::copyBufferToTexture", destination.texture->getFormat(), source.layout, copySize, 1u).minimumDataBytes;
        getOrCreateInternalBlitCopyPassLocked().copyBufferToTexture(source.buffer, nativeBuf, 0u, size, source.layout, destination, copySize);
    }

    void VKQueue::copyTextureToBuffer(const ImageCopyTexture &source, const ImageCopyBuffer &destination, const Extent3D &copySize)
    {
        ensureUsable("VKQueue::copyTextureToBuffer");
        ScopedLock lock(mDevice->submissionMutex());
        const vk::Buffer nativeBuf = destination.buffer.isNull() ? vk::Buffer{} : static_cast<VKBuffer *>(destination.buffer.get())->getNativeBuffer();
        const uint64_t size = source.texture.isNull() ? 0u
            : Private::computeTextureCopyFootprint("VKQueue::copyTextureToBuffer", source.texture->getFormat(), destination.layout, copySize, 1u).minimumDataBytes;
        getOrCreateInternalReadbackBlitPassLocked().copyTextureToBuffer(source, destination.buffer, nativeBuf, 0u, size, destination.layout, copySize);
    }

    void VKQueue::copyBufferToBufferMultipleRegion(Buffer source, Buffer destination, Buffer regions, uint32_t regionCount)
    {
        ensureUsable("VKQueue::copyBufferToBufferMultipleRegion");
        if (regionCount == 0u)
        {
            return;
        }
        ScopedLock lock(mDevice->submissionMutex());
        getOrCreateInternalComputeCopyPassEncoderLocked()->copyBufferToBufferMultipleRegion(source, destination, regions, regionCount);
    }

    void VKQueue::fillBuffer(BufferRange source, uint8_t value)
    {
        ensureUsable("VKQueue::fillBuffer");
        ScopedLock lock(mDevice->submissionMutex());
        getOrCreateInternalBlitCopyPassLocked().fillBuffer(source, value);
    }

    Submission VKQueue::submitInternal(const eastl::vector<CommandEncoder> &encoders, const eastl::vector<Submission> *waits)
    {
        ensureUsable("VKQueue::submit");
        GVMCpuProbeScopeDetail(this, QueueLogCategory, "VKQueue::submit",
            "queue={} requested_encoders={} pending_readbacks_before={}", mQueueName.c_str(), encoders.size(), mPendingReadbackTracker.pendingCount());

        VKSubmissionSerial readbackWaitSerial = 0u;
        eastl::shared_ptr<VKSubmissionState> completion;
        eastl::vector<vk::SemaphoreSubmitInfo> dependencies;
        if (waits != nullptr)
        {
            for (const auto &dependency : *waits)
            {
                const auto state = eastl::static_pointer_cast<VKSubmissionState>(getSubmissionState(dependency));
                GVM_REQUIRE(static_cast<bool>(state), "Submission dependency requires a valid Vulkan submission.");
                mergeTimelineWait(dependencies, state->dependency(mDevice->getDeviceId()));
            }
            for (const auto &encoder : encoders)
            {
                const auto *native = static_cast<const VKCommandEncoder *>(encoder.get());
                GVM_REQUIRE(native != nullptr && native->getQueue() == this && native->isEnded(),
                    "Submission requires closed encoders from this queue.");
            }
        }

        {
            std::unique_lock<std::recursive_mutex> lock(mDevice->submissionMutex());
            pollCompletedSubmissions();
            enforceTrackedSubmissionLimit(lock);
            for (const CommandEncoder &encoder : encoders)
            {
                auto *vkEnc = static_cast<VKCommandEncoder *>(encoder.get());
                GVM_REQUIRE(!encoder || (vkEnc != nullptr && vkEnc->getQueue() == this),
                    "Vulkan encoder belongs to a different queue.");
                GVM_REQUIRE(vkEnc == nullptr || !vkEnc->isSubmitted(),
                    "Vulkan command encoder was already submitted.");
            }
            for (uint32_t i = 0u; i < mDevice->queueCount(); ++i)
            {
                auto &other = mDevice->queue(i);
                if (&other == this)
                {
                    continue;
                }
                other.pollCompletedSubmissions();
                const uint64_t value = mPendingReadbackTracker.lastDirectWriter(getResourceStateDB(), i);
                if (value > other.mSubmissionManager.getLastRetiredSubmissionId())
                {
                    mergeTimelineWait(dependencies, other.timelineWait(value));
                }
            }

            eastl::vector<vk::CommandBuffer> commandBuffers;
            eastl::vector<CommandEncoder> submittedEncoders;
            commandBuffers.reserve(encoders.size() + 2u);
            submittedEncoders.reserve(encoders.size() + 2u);

            bool hasDeferredCopies = false;
            appendInternalEncoderLocked(mInternalCopyCommandEncoder, mInternalBlitCopyPassEncoder, &mInternalComputeCopyPassEncoder, commandBuffers, submittedEncoders, hasDeferredCopies);
            const size_t headInternalCount = commandBuffers.size();
            for (const CommandEncoder &encoder : encoders)
            {
                if (encoder == nullptr)
                {
                    continue;
                }
                auto *vkEnc = static_cast<VKCommandEncoder *>(encoder.get());
                if (!vkEnc->isEnded())
                {
                    vkEnc->end();
                }
                commandBuffers.push_back(vkEnc->getNativeCommandBuffer());
                submittedEncoders.push_back(encoder);
            }
            const size_t userCount = commandBuffers.size() - headInternalCount;
            appendInternalEncoderLocked(mInternalReadbackCommandEncoder, mInternalReadbackBlitPassEncoder, nullptr, commandBuffers, submittedEncoders, hasDeferredCopies);
            const size_t internalCount = commandBuffers.size() - userCount;

            VKSubmissionSerial serial = 0u;
            if (!commandBuffers.empty() || waits != nullptr || !dependencies.empty())
            {
                const auto submitInfo = vk::SubmitInfo2{}.setWaitSemaphoreInfos(dependencies);
                serial = submitRecordedCommandBuffersLocked(
                    commandBuffers, submittedEncoders, commandBuffers.size() > internalCount, &submitInfo,
                    selectCollectedSubmitKind(commandBuffers.size(), internalCount, hasDeferredCopies),
                    waits != nullptr ? &completion : nullptr);
            }

            const bool assignedReadbacks = assignPendingReadbackCompletionLocked(serial, readbackWaitSerial);
            if (serial == 0u && !assignedReadbacks)
            {
                GVMCpuProbeInstantDetail(this, QueueLogCategory, "queue.submit.noop", "queue={}", mQueueName.c_str());
                GVMLogDebug(this, QueueLogCategory, "event=queue_submit_noop queue={}", mQueueName.c_str());
            }
            processCompletedSubmissionCleanupLocked();
        }

        mDevice->getObjectCache().releaseUnreferenced();
        if (readbackWaitSerial != 0u)
        {
            if (!mSubmissionManager.isRetired(readbackWaitSerial))
            {
                eastl::shared_ptr<VKSubmissionTimeline> timeline;
                {
                    ScopedLock lock(mDevice->submissionMutex());
                    pollCompletedSubmissions();
                    if (!mSubmissionManager.isRetired(readbackWaitSerial) && mSubmissionManager.getInFlightCount() > 0u)
                    {
                        timeline = mSubmissionManager.timeline();
                    }
                }
                if (timeline != nullptr)
                {
                    if (!timeline->wait(readbackWaitSerial, kHostGpuWaitTimeoutNanoseconds))
                    {
                        {
                            ScopedLock lock(mDevice->submissionMutex());
                            mPendingReadbackTracker.discardHostCopiesUpTo(readbackWaitSerial);
                        }
                        GVMLogError(this, QueueLogCategory, "event=submission_wait_timeout queue={} target_submission_id={} timeout_ms={} wait_source=readback_resolve",
                            mQueueName.c_str(), readbackWaitSerial, kHostGpuWaitTimeoutMilliseconds);
                        flushLogger(mDevice != nullptr ? mDevice->getLogger() : Logger{});
                        GVM_FATAL("VKQueue::submit timed out waiting for synchronous readback completion.");
                    }
                }
            }
            ScopedLock lock(mDevice->submissionMutex());
            pollCompletedSubmissions();
        }
        return completion ? makeSubmission(eastl::move(completion)) : Submission{};
    }

    VKSubmissionSerial VKQueue::submitTracked(const vk::SubmitInfo2 &submitInfo)
    {
        const char *submitKind = "tracked_external";
        ensureUsable("VKQueue::submitTracked");
        GVMCpuProbeScopeDetail(this, QueueLogCategory, "VKQueue::submitTracked",
            "queue={} command_buffers={} submit_kind={}",
            mQueueName.c_str(), submitInfo.commandBufferInfoCount, submitKind);
        GVMCpuProbeValueU64(this, QueueLogCategory, "queue.submit_tracked.command_buffer_count", submitInfo.commandBufferInfoCount);

        std::unique_lock<std::recursive_mutex> lock(mDevice->submissionMutex());
        pollCompletedSubmissions();
        enforceTrackedSubmissionLimit(lock);
        GVM_REQUIRE(!hasPendingInternalCommands() && !mPendingReadbackTracker.hasUnsubmitted(),
            "VKQueue::submitTracked cannot bypass explicit user submit while queue-internal commands or pending readbacks exist.");

        eastl::vector<vk::CommandBuffer> commandBuffers;
        commandBuffers.reserve(submitInfo.commandBufferInfoCount);
        for (uint32_t i = 0u; i < submitInfo.commandBufferInfoCount; ++i)
        {
            commandBuffers.push_back(submitInfo.pCommandBufferInfos[i].commandBuffer);
        }
        const eastl::vector<CommandEncoder> noEncoders;
        const VKSubmissionSerial serial = submitRecordedCommandBuffersLocked(commandBuffers, noEncoders, false, &submitInfo, submitKind);
        if (serial == 0u)
        {
            GVMCpuProbeInstantDetail(this, QueueLogCategory, "queue.submit.noop", "queue={}", mQueueName.c_str());
            GVMLogDebug(this, QueueLogCategory, "event=queue_submit_noop queue={}", mQueueName.c_str());
        }
        processCompletedSubmissionCleanupLocked();
        return serial;
    }

    uint64_t VKQueue::submitOwnershipRelease(const VKOwnershipRelease &release)
    {
        ensureUsable("VKQueue::submitOwnershipRelease");
        ScopedLock lock(mDevice->submissionMutex());
        pollCompletedSubmissions();
        const auto encoder = createCommandEncoderLocked();
        auto &native = *static_cast<VKCommandEncoder *>(encoder.get());
        native.recordOwnershipRelease(release);
        eastl::vector<vk::SemaphoreSubmitInfo> waits;
        for (uint32_t i = 0u; i < mDevice->queueCount(); ++i)
        {
            if (i != mDeviceQueueIndex && release.waits[i] != 0u)
            {
                mergeTimelineWait(waits, mDevice->queue(i).timelineWait(release.waits[i]));
            }
        }
        const eastl::vector<vk::CommandBuffer> releaseBuffers = {native.getNativeCommandBuffer()};
        const eastl::vector<vk::SemaphoreSubmitInfo> emptySignals;
        const eastl::vector<CommandEncoder> releaseEncoders = {encoder};
        const VKSubmissionSerial serial = mSubmissionManager.executeTrackedSubmit({
            .queue = mQueue, .commandBuffers = &releaseBuffers, .waitSemaphores = &waits,
            .signalSemaphores = &emptySignals, .encoders = &releaseEncoders,
            .countUserSubmit = false, .submitKind = "ownership_release",
        });
        native.onSubmitted();
        return serial;
    }

    void VKQueue::destroyInternal(bool waitDeviceIdle)
    {
        if (mDestroyed.exchange(true, eastl::memory_order_acq_rel))
        {
            return;
        }
        size_t inFlightCount = 0u;
        size_t pendingReadbackCount = 0u;
        bool hasPendingDeferredCopies = false;
        if (mDevice != nullptr)
        {
            ScopedLock lock(mDevice->submissionMutex());
            inFlightCount = mSubmissionManager.getInFlightCount();
            pendingReadbackCount = mPendingReadbackTracker.pendingCount();
            hasPendingDeferredCopies = hasPendingInternalCommands();
        }
        GVMLogWarn(this, QueueLogCategory,
            "event=queue_destroy_begin queue={} in_flight={} pending_readbacks={} has_pending_deferred_copy={}",
            mQueueName.c_str(), inFlightCount, pendingReadbackCount, hasPendingDeferredCopies);

        if (waitDeviceIdle && mDevice != nullptr && mDevice->getNativeDevice())
        {
            const auto start = std::chrono::steady_clock::now();
            vkCheck(mDevice->getNativeDevice().waitIdle(), "vkDeviceWaitIdle");
            GVMLogWarn(this, QueueLogCategory, "event=queue_destroy_wait_idle_end queue={} duration_ms={:.3f}",
                mQueueName.c_str(), Internal::elapsedMilliseconds(start));
        }

        if (mDevice != nullptr)
        {
            ScopedLock lock(mDevice->submissionMutex());
            (void)mSubmissionManager.pollCompletedSubmissions(
                std::bind(&VKQueue::handleRetiredSubmissionLocked, this, std::placeholders::_1));
            processCompletedSubmissionCleanupLocked();
            destroyInternalPendingCommandsLocked();
            mPendingReadbackTracker.destroy(mDevice);
            mSubmissionManager.destroy();
            if (mCommandContextPool)
            {
                mCommandContextPool->destroy();
            }
            mUploadAllocator.destroy();
        }
        else
        {
            mUploadAllocator.destroy();
        }
        mQueue = nullptr;
        GVMLogWarn(this, QueueLogCategory, "event=queue_destroy_end queue={}", mQueueName.c_str());
        if (mLogger != nullptr)
        {
            mLogger->flush();
        }
        mLogger = nullptr;
        mLogContext.reset();
    }

    void VKQueue::waitAndPollTimeline(const eastl::shared_ptr<VKSubmissionTimeline> &timeline, VKSubmissionSerial serial, const char *waitSource)
    {
        if (timeline)
        {
            waitForTimelineSerialUnlocked(*timeline, serial, waitSource);
        }
        ScopedLock lock(mDevice->submissionMutex());
        pollCompletedSubmissions();
    }

    void VKQueue::waitForSubmission(VKSubmissionSerial serial, const char *waitSource)
    {
        ensureAlive("VKQueue::waitForSubmission");
        if (mSubmissionManager.isRetired(serial))
        {
            ScopedLock lock(mDevice->submissionMutex());
            processCompletedSubmissionCleanupLocked();
            return;
        }
        eastl::shared_ptr<VKSubmissionTimeline> timeline;
        {
            ScopedLock lock(mDevice->submissionMutex());
            GVMCpuProbeScopeDetail(this, QueueLogCategory, "VKQueue::waitForSubmission",
                "queue={} target_submission_id={} pending_readbacks={} wait_source={}",
                mQueueName.c_str(), serial, mPendingReadbackTracker.pendingCount(), waitSource != nullptr ? waitSource : "unspecified");
            pollCompletedSubmissions();
            if (mSubmissionManager.isRetired(serial) || mSubmissionManager.getInFlightCount() == 0u)
            {
                return;
            }
            timeline = mSubmissionManager.timeline();
        }
        waitAndPollTimeline(timeline, serial, waitSource);
    }

    bool VKQueue::waitForOldestPendingSubmission()
    {
        VKSubmissionSerial oldestSerial = 0u;
        eastl::shared_ptr<VKSubmissionTimeline> timeline;
        {
            ScopedLock lock(mDevice->submissionMutex());
            pollCompletedSubmissions();
            oldestSerial = mSubmissionManager.getOldestSubmissionSerial();
            if (oldestSerial == 0u)
            {
                return false;
            }
            timeline = mSubmissionManager.timeline();
        }
        waitAndPollTimeline(timeline, oldestSerial, "oldest_pending_submission");
        return true;
    }

    void VKQueue::ensureAlive(const char *apiName) const
    {
        (void)apiName;
        GVM_REQUIRE(!mDestroyed.load(eastl::memory_order_acquire) && mDevice != nullptr,
            "Vulkan queue API was called on a destroyed queue.");
    }

    CommandEncoder VKQueue::createCommandEncoderLocked()
    {
        CommandEncoder encoder = new VKCommandEncoder();
        static_cast<VKCommandEncoder *>(encoder.get())->init(*this, acquireCommandBufferContextLocked());
        return encoder;
    }

    void VKQueue::pollCompletedSubmissions()
    {
        GVMCpuProbeScopeDetail(this, QueueLogCategory, "VKQueue::pollCompletedSubmissions",
            "queue={} in_flight_before={} pending_readbacks_before={}",
            mQueueName.c_str(), mSubmissionManager.getInFlightCount(), mPendingReadbackTracker.pendingCount());
        const size_t retired = mSubmissionManager.pollCompletedSubmissions(std::bind(&VKQueue::handleRetiredSubmissionLocked, this, std::placeholders::_1));
        GVMCpuProbeValueU64(this, QueueLogCategory, "queue.poll_completed.retired_submission_count", retired);
        processCompletedSubmissionCleanupLocked();
        if (retired > 0u)
        {
            GVMLogDebug(this, QueueLogCategory,
                "event=queue_poll_completed queue={} retired_submission_count={} in_flight_after={} pending_readbacks_after={}",
                mQueueName.c_str(), retired, mSubmissionManager.getInFlightCount(), mPendingReadbackTracker.pendingCount());
        }
    }

    void VKQueue::enforceTrackedSubmissionLimit(std::unique_lock<std::recursive_mutex> &lock)
    {
        while (mSubmissionManager.getInFlightCount() >= kMaxTrackedSubmissions)
        {
            const VKSubmissionSerial oldest = mSubmissionManager.getOldestSubmissionSerial();
            const eastl::shared_ptr<VKSubmissionTimeline> timeline = mSubmissionManager.timeline();
            if (oldest == 0u || !timeline)
            {
                break;
            }
            const size_t inFlightBefore = mSubmissionManager.getInFlightCount();
            GVMLogWarn(this, QueueLogCategory, "event=queue_submission_limit_wait_begin queue={} in_flight={} limit={} oldest_submission_id={}",
                mQueueName.c_str(), inFlightBefore, kMaxTrackedSubmissions, oldest);
            GVMCpuProbeScopeDetail(this, QueueLogCategory, "VKQueue::enforceTrackedSubmissionLimit.waitForSubmission",
                "queue={} target_submission_id={} in_flight_before={} limit={} wait_source={}",
                mQueueName.c_str(), oldest, inFlightBefore, kMaxTrackedSubmissions, "tracked_submission_limit");
            {
                ScopedUnlock unlocked(lock);
                waitForTimelineSerialUnlocked(*timeline, oldest, "tracked_submission_limit");
            }
            ensureUsable("VKQueue::enforceTrackedSubmissionLimit");
            pollCompletedSubmissions();
            GVMLogWarn(this, QueueLogCategory, "event=queue_submission_limit_wait_end queue={} in_flight_after={} limit={} oldest_submission_id={}",
                mQueueName.c_str(), mSubmissionManager.getInFlightCount(), kMaxTrackedSubmissions, oldest);
        }
    }

    void VKQueue::waitForTimelineSerialUnlocked(const VKSubmissionTimeline &timeline, VKSubmissionSerial serial, const char *waitSource)
    {
        if (timeline.wait(serial, kHostGpuWaitTimeoutNanoseconds))
        {
            return;
        }
        GVMLogError(this, QueueLogCategory, "event=submission_wait_timeout queue={} target_submission_id={} timeout_ms={} wait_source={}",
            mQueueName.c_str(), serial, kHostGpuWaitTimeoutMilliseconds, waitSource != nullptr ? waitSource : "unspecified");
        flushLogger(mDevice != nullptr ? mDevice->getLogger() : Logger{});
        GVM_FATAL("VKSubmissionManager::waitForSubmission timed out waiting for Vulkan timeline semaphore.");
    }

    void VKQueue::handleRetiredSubmissionLocked(InFlightSubmission &submission)
    {
#if GVM_LOGGING_ENABLED
        GVMLogDebug(this, QueueLogCategory,
            "event=queue_submission_retire queue={} submission_id={} encoders={} lifetime_ms={:.3f}",
            mQueueName.c_str(), submission.submissionId, submission.encoders.size(),
            Internal::elapsedMilliseconds(submission.submittedAt));
#endif
        for (const CommandEncoder &encoder : submission.encoders)
        {
            if (auto *vkEnc = static_cast<VKCommandEncoder *>(encoder.get()); vkEnc != nullptr)
            {
                vkEnc->onExecutionCompleted();
                recycleCommandBufferContext(vkEnc->takeCommandBufferContext());
            }
        }
    }

    eastl::shared_ptr<VKCommandBufferContext> VKQueue::acquireCommandBufferContextLocked()
    {
        if (auto reused = mCommandContextPool->tryAcquire())
        {
            return reused;
        }
        if (mSubmissionManager.getInFlightCount() > 0u)
        {
            pollCompletedSubmissions();
        }
        return mCommandContextPool->acquire();
    }

    VKUploadSlice VKQueue::allocateUploadSliceLocked(const void *data, uint64_t size)
    {
        if (auto slice = mUploadAllocator.tryAllocateAndWrite(data, size))
        {
            return *slice;
        }
        if (mSubmissionManager.getInFlightCount() > 0u)
        {
            pollCompletedSubmissions();
        }
        return mUploadAllocator.allocateAndWrite(data, size);
    }

    bool VKQueue::assignPendingReadbackCompletionLocked(VKSubmissionSerial submissionSerial, VKSubmissionSerial &outAssignedSerial)
    {
        if (!mPendingReadbackTracker.hasUnsubmitted())
        {
            return false;
        }
        const VKSubmissionSerial serial = submissionSerial != 0u ? submissionSerial : mSubmissionManager.getMostRecentSubmissionSerial();
        mPendingReadbackTracker.assignUnassignedSubmissionSerial(serial);
        outAssignedSerial = mPendingReadbackTracker.lastHostCopySerial();
        return true;
    }

    void VKQueue::processCompletedSubmissionCleanupLocked()
    {
        const uint64_t lastRetired = mSubmissionManager.getLastRetiredSubmissionId();
        mUploadAllocator.onCompleted(lastRetired);
        mPendingReadbackTracker.resolveCompleted(mDevice, lastRetired);
    }

    VKSubmissionSerial VKQueue::submitRecordedCommandBuffersLocked(
        const eastl::vector<vk::CommandBuffer> &commandBuffers, const eastl::vector<CommandEncoder> &encoders,
        bool noteUserSubmit, const vk::SubmitInfo2 *submitTemplate,
        const char *submitKind, eastl::shared_ptr<VKSubmissionState> *completion)
    {
        GVMCpuProbeScopeDetail(this, QueueLogCategory, "VKQueue::submitRecordedCommandBuffersLocked",
            "queue={} command_buffers={} encoders={} submit_kind={}",
            mQueueName.c_str(), commandBuffers.size(), encoders.size(), submitKind);
        GVMCpuProbeValueU64(this, QueueLogCategory, "queue.submit_recorded.command_buffer_count", commandBuffers.size());

        VKPresentManager::DirectPresentSubmitSync presentSync = {};
        eastl::vector<vk::SemaphoreSubmitInfo> waits;
        eastl::vector<vk::SemaphoreSubmitInfo> signals;
        collectDirectPresentSubmitSync(this, encoders, presentSync);

        const bool hasDirectPresent = presentSync.texture != nullptr;
        auto &stateDB = getResourceStateDB();
        stateDB.beginSubmission(mDeviceQueueIndex, mQueueFamilyIndex, mSubmissionManager.nextValue());
        eastl::vector<vk::CommandBuffer> orderedCommands;
        orderedCommands.reserve(encoders.size() * 2u + 1u);
        for (const auto &encoder : encoders)
        {
            static_cast<VKCommandEncoder *>(encoder.get())->appendSubmissionCommands(stateDB, orderedCommands);
        }
        if (hasDirectPresent)
        {
            static_cast<VKCommandEncoder *>(encoders.back().get())->appendPresentTransition(stateDB, *presentSync.texture, orderedCommands);
            GVM_REQUIRE(mDevice->getPresentManager().tryGetDirectPresentSubmitSync(presentSync.texture, presentSync),
                "Direct-present acquisition disappeared during submission.");
        }
        prepareSubmitInfoSynchronization(submitTemplate, presentSync, waits, signals);
        stateDB.prepareQueueWaits(*mDevice, encoders, waits);
        const auto &submittedBuffers = encoders.empty() ? commandBuffers : orderedCommands;

        const VKSubmissionSerial serial = mSubmissionManager.executeTrackedSubmit({
            .queue = mQueue, .commandBuffers = &submittedBuffers, .waitSemaphores = &waits,
            .signalSemaphores = &signals, .encoders = &encoders,
            .countUserSubmit = noteUserSubmit, .submitKind = submitKind,
        }, completion);

        stateDB.endSubmission();
        if (noteUserSubmit && mDevice != nullptr && mDevice->getAllocator() != nullptr)
        {
            vmaSetCurrentFrameIndex(mDevice->getAllocator(), static_cast<uint32_t>(serial));
        }
        mInternalCopyCommandEncoder = nullptr;
        mInternalReadbackCommandEncoder = nullptr;
        if (hasDirectPresent)
        {
            mDevice->getPresentManager().setDirectPresentSubmissionArmed(presentSync.texture);
        }

        GVMLogDebug(this, QueueLogCategory,
            "event=queue_track_submission queue={} submission_id={} encoders={} in_flight_after={}",
            mQueueName.c_str(), serial, encoders.size(), mSubmissionManager.getInFlightCount());
        for (const CommandEncoder &encoder : encoders)
        {
            if (auto *vkEnc = static_cast<VKCommandEncoder *>(encoder.get()); vkEnc != nullptr)
            {
                vkEnc->onSubmitted();
            }
        }
        mUploadAllocator.onSubmission(serial);
        GVMCpuProbeValueU64(this, QueueLogCategory, "queue.track_submission.in_flight_after", mSubmissionManager.getInFlightCount());
        return serial;
    }
} // namespace GVM::RHI::Vulkan
