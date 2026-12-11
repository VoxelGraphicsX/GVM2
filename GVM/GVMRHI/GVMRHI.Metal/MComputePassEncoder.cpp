#include "MComputePassEncoder.hpp"
#include "MBindGroup.hpp"
#include "MBuffer.hpp"
#include "MCommandEncoder.hpp"
#include "MComputePipeline.hpp"
#include "MDevice.hpp"
#include "MEnumUtils.hpp"
#include "MQuerySet.hpp"
#include "MTexture.hpp"
#include <GVMRHI/Private/ArgumentValidation.hpp>
#include <GVMRHI/Private/BufferCopyMultipleRegionExecutor.hpp>

namespace GVM::RHI::Metal
{
    MComputePassEncoder::MComputePassEncoder() = default;

    MComputePassEncoder::~MComputePassEncoder()
    {
        GVM_REQUIRE(mEnded, "MComputePassEncoder destroyed without calling end().");
        if (mNativeComputeEncoder != nullptr)
        {
            mNativeComputeEncoder->release();
            mNativeComputeEncoder = nullptr;
        }
    }

    void MComputePassEncoder::init(MDevice *device, MCommandEncoder *commandEncoder, const ComputePassDescriptor &descriptor)
    {
        const auto autoreleasePool = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
        mDevice = device;
        mWeakCommandEncoder = commandEncoder;
        mCommandBuffer = mWeakCommandEncoder->getNativeCommandEncoder();
        mLabelName = descriptor.label;

        if (!hasMetalPassQueryWrites(descriptor.timestampWrites, descriptor.counterWrites))
        {
            mNativeComputeEncoder = mCommandBuffer->computeCommandEncoder();
        }
        else
        {
            const auto desc = NS::TransferPtr(MTL::ComputePassDescriptor::alloc()->init());
            configureMetalPassQueryWrites(
                "MComputePassEncoder::init", "MComputePassEncoder::init",
                descriptor.timestampWrites, descriptor.counterWrites,
                [&](uint32_t slot, MQuerySet *qs, uint32_t beginIdx, uint32_t endIdx, bool)
                {
                    auto *att = desc->sampleBufferAttachments()->object(slot);
                    att->setSampleBuffer(qs->getNativeCounterSampleBuffer());
                    att->setStartOfEncoderSampleIndex(toMetalCounterSampleIndex(beginIdx));
                    att->setEndOfEncoderSampleIndex(toMetalCounterSampleIndex(endIdx));
                },
                [&](const QuerySet &qs) { mWeakCommandEncoder->retainQuerySet(qs); });
            mNativeComputeEncoder = mCommandBuffer->computeCommandEncoder(desc.get());
        }
        mNativeComputeEncoder->retain();
        if (mWeakCommandEncoder != nullptr)
        {
            if (MTL::Fence *fence = mWeakCommandEncoder->getBindlessWriteFence())
            {
                mNativeComputeEncoder->waitForFence(fence);
            }
        }
        if (!descriptor.label.empty())
        {
            mNativeComputeEncoder->setLabel(NS::String::string(descriptor.label.c_str(), NS::UTF8StringEncoding));
        }
    }

    void MComputePassEncoder::setPipeline(ComputePipeline pipeline)
    {
        GVM_REQUIRE(!mEnded, "MComputePassEncoder::setPipeline called on an ended pass.");
        GVM_REQUIRE(pipeline != nullptr, "MComputePassEncoder::setPipeline requires a non-null compute pipeline.");
        const auto *selected = static_cast<MComputePipeline *>(pipeline.get());
        if (mCacheData.pipeline != pipeline)
        {
            mCacheData.pipeline = pipeline;
            mCacheData.bindgroups.clear();
            mCurrentArguments = nullptr;
            mCurrentArgumentsWriteBindlessTexture = false;
            mCurrentBindGroupWritesBindlessTexture = false;
            mNativeComputeEncoder->setComputePipelineState(selected->getNativePipelineState());
            mLastThreadGroupSize = selected->getLocalThreadGroupSize();
        }
    }

    void MComputePassEncoder::setBindGroup(BindGroup group, uint32_t groupIndex)
    {
        GVM_REQUIRE(!mEnded, "MComputePassEncoder::setBindGroup called on an ended pass.");
        GVM_REQUIRE(group != nullptr && groupIndex < MetalBindGroupCount,
            "MComputePassEncoder::setBindGroup requires a valid bind group within MetalBindGroupCount.");
        auto *bindGroup = static_cast<MBindGroup *>(group.get());
        const auto it = mCacheData.bindgroups.find(groupIndex);
        if (it == mCacheData.bindgroups.end() || it->second != group)
        {
            mCacheData.bindgroups[groupIndex] = group;
            if (mWeakCommandEncoder != nullptr)
            {
                mWeakCommandEncoder->retainBindGroup(group);
            }
            bindGroup->trackUsage(mNativeComputeEncoder);
            mNativeComputeEncoder->setBuffer(bindGroup->getNativeBuffer(), 0u, groupIndex);
        }
        if (bindGroup->writesComputeBindless())
        {
            mWroteBindlessTexture = true;
            mCurrentBindGroupWritesBindlessTexture = true;
        }
        else
        {
            mCurrentBindGroupWritesBindlessTexture = false;
            for (const auto &entry : mCacheData.bindgroups)
            {
                auto *boundGroup = static_cast<MBindGroup *>(entry.second.get());
                if (boundGroup != nullptr && boundGroup->writesComputeBindless())
                {
                    mCurrentBindGroupWritesBindlessTexture = true;
                    break;
                }
            }
        }
    }

    void MComputePassEncoder::setArguments(Arguments arguments)
    {
        GVM_REQUIRE(!mEnded, "MComputePassEncoder::setArguments called on an ended pass.");
        GVM_REQUIRE(mCacheData.pipeline != nullptr, "MComputePassEncoder::setArguments requires a bound compute pipeline.");
        auto *snapshot = static_cast<MArguments *>(arguments.get());
        GVM_REQUIRE(snapshot != nullptr, "Compute Args snapshot cannot be null.");
        const auto *pipeline = static_cast<const MComputePipeline *>(mCacheData.pipeline.get());
        GVM_REQUIRE(snapshot->getLayout() == pipeline->getLayout(),
            "Compute Args snapshot does not belong to the selected pipeline layout.");
        const auto allocation = mWeakCommandEncoder->allocateArguments(eastl::move(arguments));
        snapshot->trackUsage(*mNativeComputeEncoder);
        if (allocation.buffer != nullptr)
        {
            mNativeComputeEncoder->setBuffer(allocation.buffer, allocation.offset, MetalArgumentRootBufferIndex);
        }
        mCurrentArguments = snapshot;
        mCurrentArgumentsWriteBindlessTexture = snapshot->writesComputeBindless();
        if (mCurrentArgumentsWriteBindlessTexture)
        {
            mWroteBindlessTexture = true;
        }
    }

    bool MComputePassEncoder::pipelineDeclaresArguments() const
    {
        const auto *pipeline = static_cast<MComputePipeline *>(mCacheData.pipeline.get());
        return pipeline != nullptr && pipeline->getLayout() != nullptr &&
            static_cast<MPipelineLayout *>(pipeline->getLayout().get())->getDescriptor().arguments.byteSize != 0u;
    }

    void MComputePassEncoder::dispatchWorkgroups(uint32_t x, uint32_t y, uint32_t z)
    {
        GVM_REQUIRE(!mEnded, "MComputePassEncoder::dispatchWorkgroups called on an ended pass.");
        GVM_REQUIRE(mCacheData.pipeline != nullptr, "MComputePassEncoder::dispatchWorkgroups requires a bound compute pipeline.");
        Private::requireArgumentSnapshot(pipelineDeclaresArguments(), mCurrentArguments != nullptr);
        if (x == 0u || y == 0u || z == 0u)
        {
            return;
        }
        if (mPendingBindlessTextureBarrier)
        {
            mNativeComputeEncoder->memoryBarrier(MTL::BarrierScopeTextures);
            mPendingBindlessTextureBarrier = false;
        }
        mNativeComputeEncoder->dispatchThreadgroups(MTL::Size(x, y, z), mLastThreadGroupSize);
        if (mCurrentArgumentsWriteBindlessTexture || mCurrentBindGroupWritesBindlessTexture)
        {
            mPendingBindlessTextureBarrier = true;
        }
    }

    void MComputePassEncoder::dispatchWorkgroupsIndirect(BufferRange indirectBuffer)
    {
        GVM_REQUIRE(!mEnded, "MComputePassEncoder::dispatchWorkgroupsIndirect called on an ended pass.");
        auto &source = resolveBufferRange(*mDevice, indirectBuffer, BufferUsage::Indirect, 4u);
        GVM_REQUIRE(indirectBuffer.size >= 12u, "Indirect dispatch buffer range must be at least 12 bytes.");
        if (mWeakCommandEncoder != nullptr)
        {
            mWeakCommandEncoder->retainBuffer(indirectBuffer.buffer);
        }
        recordDispatchIndirect(*source.getNativeBuffer(), indirectBuffer.offset);
    }

    void MComputePassEncoder::copyBufferToBufferMultipleRegion(Buffer source, Buffer destination, Buffer regions, uint32_t regionCount)
    {
        GVM_REQUIRE(!mEnded, "MComputePassEncoder::copyBufferToBufferMultipleRegion called on an ended pass.");
        if (regionCount == 0u)
        {
            return;
        }
        auto *srcBuf = static_cast<MBuffer *>(source.get());
        auto *dstBuf = static_cast<MBuffer *>(destination.get());
        auto *regBuf = static_cast<MBuffer *>(regions.get());
        GVM_REQUIRE(srcBuf != nullptr && srcBuf->getNativeBuffer() != nullptr && &srcBuf->getDevice() == mDevice &&
            dstBuf != nullptr && dstBuf->getNativeBuffer() != nullptr && &dstBuf->getDevice() == mDevice &&
            regBuf != nullptr && regBuf->getNativeBuffer() != nullptr && &regBuf->getDevice() == mDevice,
            "MComputePassEncoder::copyBufferToBufferMultipleRegion requires live buffers from the same device.");
        Private::BufferCopyMultipleRegionInputs inputs = {};
        inputs.source = source;
        inputs.destination = destination;
        inputs.regions = regions;
        inputs.sourceUsage = srcBuf->getUsage();
        inputs.destinationUsage = dstBuf->getUsage();
        inputs.regionsUsage = regBuf->getUsage();
        inputs.regionCount = regionCount;
        Private::validateBufferCopyMultipleRegion(inputs);
        if (mWeakCommandEncoder != nullptr)
        {
            mWeakCommandEncoder->retainBuffer(source);
            mWeakCommandEncoder->retainBuffer(destination);
            mWeakCommandEncoder->retainBuffer(regions);
        }
        Private::encodeBufferCopyMultipleRegion(*mDevice, *this, mDevice->getOrCreateBufferCopyMultipleRegionResources(), inputs);
    }

    void MComputePassEncoder::recordDispatchIndirect(MTL::Buffer &buffer, uint64_t offset)
    {
        GVM_REQUIRE(!mEnded && mCacheData.pipeline != nullptr,
            "Indirect dispatch requires a pipeline on an open compute pass.");
        Private::requireArgumentSnapshot(pipelineDeclaresArguments(), mCurrentArguments != nullptr);
        GVM_REQUIRE(buffer.device() == mDevice->getNativeDevice(),
            "Indirect dispatch requires a native buffer from the same device.");
        if (mPendingBindlessTextureBarrier)
        {
            mNativeComputeEncoder->memoryBarrier(MTL::BarrierScopeTextures);
            mPendingBindlessTextureBarrier = false;
        }
        mNativeComputeEncoder->dispatchThreadgroups(&buffer, offset, mLastThreadGroupSize);
        if (mCurrentArgumentsWriteBindlessTexture || mCurrentBindGroupWritesBindlessTexture)
        {
            mPendingBindlessTextureBarrier = true;
        }
    }

    void MComputePassEncoder::end()
    {
        if (mEnded)
        {
            return;
        }
        if (mWroteBindlessTexture && mWeakCommandEncoder != nullptr)
        {
            if (MTL::Fence *fence = mWeakCommandEncoder->acquireBindlessWriteFence())
            {
                mNativeComputeEncoder->updateFence(fence);
            }
        }
        mNativeComputeEncoder->endEncoding();
        if (mWeakCommandEncoder != nullptr)
        {
            mWeakCommandEncoder->notifyPassEnded();
        }
        mCurrentArguments = nullptr;
        mCacheData = {};
        mCurrentArgumentsWriteBindlessTexture = false;
        mCurrentBindGroupWritesBindlessTexture = false;
        mPendingBindlessTextureBarrier = false;
        mEnded = true;
    }
} // namespace GVM::RHI::Metal
