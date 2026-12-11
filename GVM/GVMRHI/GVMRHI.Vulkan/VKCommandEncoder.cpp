#include "VKCommandEncoder.hpp"
#include "VKInstance.hpp"

#include "VKBlitPassEncoder.hpp"
#include "VKBuffer.hpp"
#include "VKComputePassEncoder.hpp"
#include "VKDevice.hpp"
#include "VKDiagnostics.hpp"
#include "VKQuerySet.hpp"
#include "VKQueue.hpp"
#include "VKRenderPassEncoder.hpp"
#include "VKTexture.hpp"

#include <EASTL/algorithm.h>

namespace GVM::RHI::Vulkan
{
    namespace
    {
        /** Retains a handle in target once using a deduplication set and an optional last-seen cache pointer. */
        template <typename Handle>
        void retainUniqueHandle(
            Handle handle,
            eastl::unordered_set<const void *> &seen,
            eastl::vector<Handle> &target,
            const void **lastCached = nullptr)
        {
            const void *raw = handle.get();
            if (raw == nullptr || (lastCached != nullptr && raw == *lastCached))
            {
                return;
            }
            if (lastCached != nullptr)
            {
                *lastCached = raw;
            }
            if (seen.insert(raw).second)
            {
                target.push_back(eastl::move(handle));
            }
        }
    } // namespace

    VKCommandEncoder::~VKCommandEncoder()
    {
        GVM_REQUIRE(!mHasOpenPass,
            "VKCommandEncoder destroyed while a pass encoder is still open; call end() on the pass encoder before releasing the command encoder.");
        if (mCommandContext)
        {
            if (!mSubmitted)
            {
                if (auto pool = mCommandContextPool.lock())
                {
                    pool->recycle(eastl::move(mCommandContext));
                }
            }
            mCommandContext.reset();
        }
        mCommandBuffer = nullptr;
        mTransientDescriptorAllocator.clear();
        if (mArgumentStorage != nullptr)
        {
            mArgumentStorage->releasePagesNative();
        }
        mDevice = nullptr;
        mQueue = nullptr;
    }

    void VKCommandEncoder::init(VKQueue &queue, eastl::shared_ptr<VKCommandBufferContext> commandContext)
    {
        mQueue = &queue;
        mDevice = queue.getDevice();
        GVM_REQUIRE(mDevice != nullptr, "VKCommandEncoder::init could not resolve the owning Vulkan device.");
        mCommandContextPool = queue.getCommandContextPoolHandle();
        mCommandContext = eastl::move(commandContext);
        GVM_REQUIRE(static_cast<bool>(mCommandContext), "VKCommandEncoder::init could not acquire a pooled Vulkan command context.");
        mCommandBuffer = mCommandContext->commandBuffer;
        mDevice->setDebugObjectName(vk::ObjectType::eCommandBuffer, reinterpret_cast<uint64_t>(static_cast<VkCommandBuffer>(mCommandBuffer)), "GVM command buffer");
        mTaskDependencyResolver.init(queue);
        mTransientDescriptorAllocator.init(mDevice);
        begin();
    }

    VKTaskDependencyResolver &VKCommandEncoder::getTaskDependencyResolver() { return mTaskDependencyResolver; }
    VKTransientDescriptorAllocator &VKCommandEncoder::getTransientDescriptorAllocator() { return mTransientDescriptorAllocator; }
    vk::CommandBuffer VKCommandEncoder::getNativeCommandBuffer() const { return mCommandBuffer; }
    bool VKCommandEncoder::isEnded() const { return mEnded; }
    bool VKCommandEncoder::isSubmitted() const { return mSubmitted; }
    VKQueue *VKCommandEncoder::getQueue() const { return mQueue; }
    void VKCommandEncoder::begin() { mBegan = true; }
    size_t VKCommandEncoder::getRetainedBufferCount() const { return mRetainedBuffers.size(); }
    size_t VKCommandEncoder::getRetainedTextureCount() const { return mRetainedTextures.size(); }
    const eastl::vector<QuerySet> &VKCommandEncoder::getRetainedQuerySets() const { return mRetainedQuerySets; }
    const eastl::vector<Texture> &VKCommandEncoder::getRetainedTextures() const { return mRetainedTextures; }

    void VKCommandEncoder::notifyPassEnded() noexcept
    {
        mHasOpenPass = false;
    }

    void VKCommandEncoder::ensureNativeBegun()
    {
        if (mNativeBegun)
        {
            return;
        }
        vk::CommandBufferBeginInfo beginInfo = {};
        beginInfo.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit;
        vkCheck(mCommandBuffer.begin(beginInfo), "vkBeginCommandBuffer");
        mNativeBegun = true;
    }

    RenderPassEncoder VKCommandEncoder::beginRenderPass(const RenderPassDescriptor &pass)
    {
        GVM_REQUIRE(static_cast<bool>(mDevice->getCapabilities().getQueueFamilyProperties()[mQueue->getQueueFamilyIndex()].queueFlags & vk::QueueFlagBits::eGraphics),
            "The selected Vulkan queue cannot record render passes.");
        ensureCanBeginPass("VKCommandEncoder::beginRenderPass");
        ensureNativeBegun();
        RenderPassEncoder encoder = new VKRenderPassEncoder();
        static_cast<VKRenderPassEncoder *>(encoder.get())->init(mDevice, this, pass);
        mHasOpenPass = true;
        return encoder;
    }

    BlitPassEncoder VKCommandEncoder::beginBlitPass(const BlitPassDescriptor &pass)
    {
        ensureCanBeginPass("VKCommandEncoder::beginBlitPass");
        ensureNativeBegun();
        BlitPassEncoder encoder = new VKBlitPassEncoder();
        static_cast<VKBlitPassEncoder *>(encoder.get())->init(mDevice, this, pass);
        mHasOpenPass = true;
        return encoder;
    }

    ComputePassEncoder VKCommandEncoder::beginComputePass(const ComputePassDescriptor &pass)
    {
        GVM_REQUIRE(static_cast<bool>(mDevice->getCapabilities().getQueueFamilyProperties()[mQueue->getQueueFamilyIndex()].queueFlags & vk::QueueFlagBits::eCompute),
            "Compute passes require a compute-capable queue family.");
        ensureCanBeginPass("VKCommandEncoder::beginComputePass");
        ensureNativeBegun();
        ComputePassEncoder encoder = new VKComputePassEncoder();
        static_cast<VKComputePassEncoder *>(encoder.get())->init(mDevice, this, pass);
        mHasOpenPass = true;
        return encoder;
    }

    void VKCommandEncoder::resolveQuerySet(QuerySet querySet, uint32_t firstQuery, uint32_t queryCount, BufferRange destination)
    {
        ensureCanBeginPass("VKCommandEncoder::resolveQuerySet");
        if (queryCount == 0u)
        {
            return;
        }
        auto *vkQuerySet = static_cast<VKQuerySet *>(querySet.get());
        GVM_REQUIRE(vkQuerySet != nullptr && vkQuerySet->getType() == QueryType::Timestamp,
            "VKCommandEncoder::resolveQuerySet requires a valid Vulkan timestamp query set.");
        GVM_REQUIRE(firstQuery <= vkQuerySet->getCount() && queryCount <= (vkQuerySet->getCount() - firstQuery),
            "VKCommandEncoder::resolveQuerySet query range exceeds the query set count.");
        auto *destinationBuffer = static_cast<VKBuffer *>(destination.buffer.get());
        GVM_REQUIRE(destinationBuffer != nullptr && (destinationBuffer->getUsage() & BufferUsage::QueryResolve) != 0u,
            "VKCommandEncoder::resolveQuerySet requires a Vulkan destination buffer with BufferUsage::QueryResolve.");
        GVM_REQUIRE((destination.offset % sizeof(uint64_t)) == 0u,
            "VKCommandEncoder::resolveQuerySet requires an 8-byte aligned destination offset.");
        const uint64_t resolveBytes = static_cast<uint64_t>(queryCount) * sizeof(uint64_t);
        const uint64_t storageSize = destinationBuffer->getStorageSize();
        GVM_REQUIRE(destination.offset <= storageSize,
            "VKCommandEncoder::resolveQuerySet destination offset exceeds the buffer size.");
        const uint64_t remainingSize = storageSize - destination.offset;
        const uint64_t destinationSize = destination.size == WholeSize ? remainingSize : destination.size;
        GVM_REQUIRE(destinationSize >= resolveBytes && remainingSize >= resolveBytes,
            "VKCommandEncoder::resolveQuerySet destination buffer range is too small.");

        ensureNativeBegun();
        retainQuerySet(querySet);
        retainBuffer(destination.buffer);
        // Order prior vkCmdResetQueryPool/vkCmdWriteTimestamp2 and cover drivers that lower 64-bit query resolve via compute.
        vk::MemoryBarrier2 queryBarrier = {};
        queryBarrier.srcStageMask = vk::PipelineStageFlagBits2::eAllCommands;
        queryBarrier.srcAccessMask = vk::AccessFlagBits2::eMemoryWrite;
        queryBarrier.dstStageMask = vk::PipelineStageFlagBits2::eAllCommands;
        queryBarrier.dstAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite;
        vk::DependencyInfo queryDependency = {};
        queryDependency.memoryBarrierCount = 1u;
        queryDependency.pMemoryBarriers = &queryBarrier;
        mCommandBuffer.pipelineBarrier2(queryDependency);
        mTaskDependencyResolver.synchronizeBufferRange(mCommandBuffer, *destinationBuffer, destination.offset,
            resolveBytes, vk::PipelineStageFlagBits2::eAllCommands,
            vk::AccessFlagBits2::eTransferWrite | vk::AccessFlagBits2::eMemoryWrite);
        mCommandBuffer.copyQueryPoolResults(vkQuerySet->getNativeQueryPool(),
            firstQuery, queryCount, destinationBuffer->getNativeBuffer(), destination.offset, sizeof(uint64_t),
            vk::QueryResultFlagBits::e64 | vk::QueryResultFlagBits::eWait);
    }

    void VKCommandEncoder::end()
    {
        ensureRecordable("VKCommandEncoder::end");
        GVM_REQUIRE(!mHasOpenPass, "VKCommandEncoder::end cannot close a command buffer while a pass encoder is still open.");
        if (mEnded)
        {
            return;
        }
        ensureNativeBegun();
        mTaskDependencyResolver.finalize(mCommandBuffer);
        vkCheck(mCommandBuffer.end(), "vkEndCommandBuffer");
        mEnded = true;
    }

    void VKCommandEncoder::recordSubmissionBarriers(
        vk::CommandBuffer &commandBuffer,
        const eastl::vector<vk::BufferMemoryBarrier2> &buffers,
        const eastl::vector<vk::ImageMemoryBarrier2> &images)
    {
        if (!commandBuffer)
        {
            vk::CommandBufferAllocateInfo allocation{mCommandContext->commandPool.get(), vk::CommandBufferLevel::ePrimary, 1u};
            vkCheck(mDevice->getNativeDevice().allocateCommandBuffers(&allocation, &commandBuffer), "vkAllocateCommandBuffers");
        }
        vk::CommandBufferBeginInfo begin = {};
        begin.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit;
        vkCheck(commandBuffer.begin(begin), "vkBeginCommandBuffer");
        vk::DependencyInfo dependency = {};
        dependency.bufferMemoryBarrierCount = static_cast<uint32_t>(buffers.size());
        dependency.pBufferMemoryBarriers = buffers.data();
        dependency.imageMemoryBarrierCount = static_cast<uint32_t>(images.size());
        dependency.pImageMemoryBarriers = images.data();
        commandBuffer.pipelineBarrier2(dependency);
        vkCheck(commandBuffer.end(), "vkEndCommandBuffer");
    }

    void VKCommandEncoder::appendSubmissionCommands(VKResourceStateDB &state, eastl::vector<vk::CommandBuffer> &commands)
    {
        GVM_REQUIRE(mEnded && !mSubmitted, "Submission reconciliation requires a closed, unsubmitted encoder.");
        eastl::vector<vk::BufferMemoryBarrier2> buffers;
        eastl::vector<vk::ImageMemoryBarrier2> images;
        mTaskDependencyResolver.prepareSubmission(state, buffers, images);
        if (!buffers.empty() || !images.empty())
        {
            recordSubmissionBarriers(mCommandContext->prologue, buffers, images);
            commands.push_back(mCommandContext->prologue);
        }
        commands.push_back(mCommandBuffer);
    }

    void VKCommandEncoder::recordOwnershipRelease(const VKOwnershipRelease &release)
    {
        for (const auto &buffer : release.bufferOwners)
        {
            retainBuffer(buffer);
        }
        for (const auto &texture : release.imageOwners)
        {
            retainTexture(texture);
        }
        recordSubmissionBarriers(mCommandBuffer, release.buffers, release.images);
        mNativeBegun = true;
        mEnded = true;
    }

    void VKCommandEncoder::appendPresentTransition(VKResourceStateDB &state, const VKTexture &texture, eastl::vector<vk::CommandBuffer> &commands)
    {
        eastl::vector<vk::ImageMemoryBarrier2> images;
        mTaskDependencyResolver.preparePresent(state, texture, images);
        if (!images.empty())
        {
            recordSubmissionBarriers(mCommandContext->epilogue, {}, images);
            commands.push_back(mCommandContext->epilogue);
        }
    }

    void VKCommandEncoder::retainBindGroup(BindGroup g) { retainUniqueHandle(eastl::move(g), mRetainedHandleSet, mRetainedBindGroups, &mLastRetainedBindGroup); }
    void VKCommandEncoder::retainRenderPipeline(RenderPipeline p) { retainUniqueHandle(eastl::move(p), mRetainedHandleSet, mRetainedRenderPipelines); }
    void VKCommandEncoder::retainComputePipeline(ComputePipeline p) { retainUniqueHandle(eastl::move(p), mRetainedHandleSet, mRetainedComputePipelines); }
    void VKCommandEncoder::retainNativeResource(eastl::shared_ptr<void> r)
    {
        if (r)
        {
            mRetainedNativeResources.push_back(eastl::move(r));
        }
    }
    void VKCommandEncoder::retainBuffer(Buffer b)
    {
        if (mDevice != nullptr)
        {
            retainUniqueHandle(eastl::move(b), mRetainedHandleSet, mRetainedBuffers, &mLastRetainedBuffer);
        }
    }
    void VKCommandEncoder::retainTextureView(TextureView v)
    {
        if (mDevice != nullptr)
        {
            retainUniqueHandle(eastl::move(v), mRetainedHandleSet, mRetainedTextureViews, &mLastRetainedTextureView);
        }
    }

    void VKCommandEncoder::retainQuerySet(QuerySet querySet)
    {
        const void *raw = querySet.get();
        if (raw == nullptr || mRetainedHandleSet.find(raw) != mRetainedHandleSet.end())
        {
            return;
        }
        if (querySet->getType() == QueryType::Timestamp)
        {
            const TimestampQuerySupport queueSupport = mQueue->getTimestampQuerySupport();
            GVM_REQUIRE(queueSupport.supported != False && queueSupport.validBits != 0u,
                "The selected Vulkan queue does not support timestamp queries.");
        }
        mRetainedHandleSet.insert(raw);
        mRetainedQuerySets.push_back(eastl::move(querySet));
    }

    void VKCommandEncoder::releaseRetainedResourceReferences()
    {
        mRetainedBuffers.clear();
        mRetainedTextures.clear();
        mRetainedTextureViews.clear();
        mRetainedHandleSet.clear();
        mLastRetainedBuffer = nullptr;
        mLastRetainedTexture = nullptr;
        mLastRetainedTextureView = nullptr;
        mLastRetainedBindGroup = nullptr;
    }

    void VKCommandEncoder::retainTexture(Texture texture)
    {
        const void *raw = texture.get();
        if (raw == nullptr || mDevice == nullptr || raw == mLastRetainedTexture)
        {
            return;
        }
        if (mRetainedHandleSet.find(raw) != mRetainedHandleSet.end())
        {
            mLastRetainedTexture = raw;
            return;
        }
        GVM_REQUIRE(!static_cast<VKTexture *>(texture.get())->isExternalImage() || mQueue == mDevice->getMainQueueImpl(),
            "External presentation images require the graphics queue.");
        mLastRetainedTexture = raw;
        mRetainedHandleSet.insert(raw);
        mRetainedTextures.push_back(eastl::move(texture));
    }

    void VKCommandEncoder::validateEndPassTimestamp(const PassTimestampWrites &timestampWrites) const
    {
        GVM_REQUIRE(timestampWrites.querySet == nullptr || timestampWrites.endOfPassWriteIndex == QuerySetIndexUndefined ||
            !hasWrittenTimestampQuery(timestampWrites.querySet, timestampWrites.endOfPassWriteIndex),
            "VKCommandEncoder::writePassTimestamp cannot write the same query index twice in one command encoder.");
    }

    void VKCommandEncoder::writePassTimestamp(const PassTimestampWrites &timestampWrites, bool beginning, vk::PipelineStageFlagBits2 stage)
    {
        if (timestampWrites.querySet == nullptr ||
            (timestampWrites.beginningOfPassWriteIndex == QuerySetIndexUndefined && timestampWrites.endOfPassWriteIndex == QuerySetIndexUndefined))
        {
            return;
        }
        const uint32_t writeIndex = beginning ? timestampWrites.beginningOfPassWriteIndex : timestampWrites.endOfPassWriteIndex;
        GVM_REQUIRE(writeIndex == QuerySetIndexUndefined || !hasWrittenTimestampQuery(timestampWrites.querySet, writeIndex),
            "VKCommandEncoder::writePassTimestamp cannot write the same query index twice in one command encoder.");
        auto *querySet = static_cast<VKQuerySet *>(timestampWrites.querySet.get());
        if (beginning)
        {
            GVM_REQUIRE(timestampWrites.beginningOfPassWriteIndex != timestampWrites.endOfPassWriteIndex,
                "Pass timestamp begin and end indices must be distinct.");
            const TimestampQuerySupport support = mQueue->getTimestampQuerySupport();
            GVM_REQUIRE(support.supported != False && support.passTimestampWritesSupported != False && support.validBits != 0u,
                "Pass timestamps are unsupported on the selected queue family.");
            GVM_REQUIRE(querySet != nullptr && querySet->getType() == QueryType::Timestamp,
                "Pass timestamps require a Vulkan timestamp query set.");
            for (uint32_t index : {timestampWrites.beginningOfPassWriteIndex, timestampWrites.endOfPassWriteIndex})
            {
                GVM_REQUIRE(index == QuerySetIndexUndefined || index < querySet->getCount(),
                    "Pass timestamp index exceeds the query set count.");
            }
            ensureNativeBegun();
            resetPassTimestampQueriesIfNeeded(*querySet, timestampWrites.querySet, timestampWrites);
        }
        if (writeIndex == QuerySetIndexUndefined)
        {
            return;
        }
        ensureNativeBegun();
        retainQuerySet(timestampWrites.querySet);
        mCommandBuffer.writeTimestamp2(stage, querySet->getNativeQueryPool(), writeIndex);
        mWrittenTimestampQueries.push_back(WrittenTimestampQuery{timestampWrites.querySet.get(), writeIndex});
    }

    VKArgumentAllocation VKCommandEncoder::allocateArguments(Arguments arguments)
    {
        ensureRecordable("VKCommandEncoder::allocateArguments");
        if (mArgumentStorage == nullptr)
        {
            mArgumentStorage = eastl::make_unique<VKArgumentStorage>(*mDevice);
        }
        return mArgumentStorage->allocate(eastl::move(arguments));
    }

    void VKCommandEncoder::onSubmitted()
    {
        if (mDevice == nullptr || mSubmitted)
        {
            return;
        }
        mSubmitted = true;
        if (mArgumentStorage != nullptr)
        {
            mArgumentStorage->markSubmitted();
        }
    }

    void VKCommandEncoder::onExecutionCompleted()
    {
        if (mDevice == nullptr || mExecutionCompleted)
        {
            return;
        }
        releaseRetainedResourceReferences();
        mRetainedBindGroups.clear();
        mRetainedRenderPipelines.clear();
        mRetainedComputePipelines.clear();
        mRetainedQuerySets.clear();
        mRetainedNativeResources.clear();
        if (mArgumentStorage != nullptr)
        {
            mArgumentStorage->complete();
        }
        mTransientDescriptorAllocator.clear();
        mTaskDependencyResolver.reset();
        mResetTimestampQueryRanges.clear();
        mWrittenTimestampQueries.clear();
        mExecutionCompleted = true;
    }

    eastl::shared_ptr<VKCommandBufferContext> VKCommandEncoder::takeCommandBufferContext()
    {
        mCommandBuffer = nullptr;
        return eastl::move(mCommandContext);
    }

    void VKCommandEncoder::ensureRecordable(const char *apiName) const
    {
        (void)apiName;
        GVM_REQUIRE(mBegan && mDevice != nullptr && mQueue != nullptr,
            "Vulkan command encoder API was called on an uninitialized encoder.");
    }

    void VKCommandEncoder::ensureCanBeginPass(const char *apiName) const
    {
        ensureRecordable(apiName);
        GVM_REQUIRE(!mEnded, "Vulkan command encoder API was called after end().");
        GVM_REQUIRE(!mHasOpenPass, "Vulkan command encoder cannot nest pass encoders.");
    }

    void VKCommandEncoder::resetPassTimestampQueriesIfNeeded(VKQuerySet &vkQuerySet, QuerySet querySet, const PassTimestampWrites &timestampWrites)
    {
        uint32_t pending[2] = {};
        uint32_t pendingCount = 0u;
        for (uint32_t index : {timestampWrites.beginningOfPassWriteIndex, timestampWrites.endOfPassWriteIndex})
        {
            if (index == QuerySetIndexUndefined || hasResetTimestampQuery(querySet, index))
            {
                continue;
            }
            GVM_REQUIRE(!hasWrittenTimestampQuery(querySet, index),
                "VKCommandEncoder cannot reset a timestamp query after it has been written.");
            pending[pendingCount++] = index;
        }
        if (pendingCount == 0u)
        {
            return;
        }
        if (pendingCount == 2u && pending[1] < pending[0])
        {
            eastl::swap(pending[0], pending[1]);
        }
        const auto emitReset = [&](uint32_t first, uint32_t count)
        {
            mCommandBuffer.resetQueryPool(vkQuerySet.getNativeQueryPool(), first, count);
            mResetTimestampQueryRanges.push_back(ResetTimestampQueryRange{querySet, first, count});
        };
        if (pendingCount == 2u && pending[1] == pending[0] + 1u)
        {
            emitReset(pending[0], 2u);
        }
        else
        {
            for (uint32_t i = 0u; i < pendingCount; ++i)
            {
                emitReset(pending[i], 1u);
            }
        }
    }

    bool VKCommandEncoder::hasResetTimestampQuery(const QuerySet &querySet, uint32_t index) const
    {
        for (const ResetTimestampQueryRange &range : mResetTimestampQueryRanges)
        {
            if (range.querySet == querySet && index >= range.firstIndex && index < range.firstIndex + range.count)
            {
                return true;
            }
        }
        return false;
    }

    bool VKCommandEncoder::hasWrittenTimestampQuery(const QuerySet &querySet, uint32_t index) const
    {
        for (const WrittenTimestampQuery &writtenQuery : mWrittenTimestampQueries)
        {
            if (writtenQuery.querySet == querySet.get() && writtenQuery.index == index)
            {
                return true;
            }
        }
        return false;
    }
} // namespace GVM::RHI::Vulkan
