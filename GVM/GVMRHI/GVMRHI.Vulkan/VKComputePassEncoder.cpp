#include "VKComputePassEncoder.hpp"
#include "VKInstance.hpp"

#include "VKBindGroup.hpp"
#include "VKBindingUtils.hpp"
#include "VKBuffer.hpp"
#include "VKCommandEncoder.hpp"
#include "VKDevice.hpp"
#include "VKDiagnostics.hpp"
#include "VKRenderPipeline.hpp"
#include "VKTaskDependencyResolver.hpp"

#include <GVMRHI/GVMCpuProbe.hpp>
#include <GVMRHI/Private/ArgumentValidation.hpp>
#include <GVMRHI/Private/BufferCopyMultipleRegionExecutor.hpp>

namespace GVM::RHI::Vulkan
{
    namespace
    {
        constexpr eastl::string_view ComputePassEncoderLogCategory = "gvmrhi.vulkan.compute_pass_encoder";
    } // namespace

    VKComputePassEncoder::~VKComputePassEncoder()
    {
        GVM_REQUIRE(mCommandEncoder == nullptr || mEnded, "VKComputePassEncoder destroyed without calling end().");
    }

    void VKComputePassEncoder::init(VKDevice *device, VKCommandEncoder *commandEncoder, const ComputePassDescriptor &descriptor)
    {
        GVM_REQUIRE(device != nullptr && commandEncoder != nullptr,
            "VKComputePassEncoder::init requires a valid device and command encoder.");
        mDevice = device;
        mDiagnostics.begin(device->getLogger());
        mCommandEncoder = commandEncoder;
        mLabelName = descriptor.label;
        mTimestampWrites = descriptor.timestampWrites;
        mCommandEncoder->writePassTimestamp(mTimestampWrites, true, vk::PipelineStageFlagBits2::eTopOfPipe);
        if (mDevice->getInstance()->supportsDebugUtils())
        {
            VkDebugUtilsLabelEXT label = {VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT, nullptr, mLabelName.empty() ? "ComputePass" : mLabelName.c_str(), {}};
            vkCmdBeginDebugUtilsLabelEXT(static_cast<VkCommandBuffer>(mCommandEncoder->getNativeCommandBuffer()), &label);
        }
    }

    void VKComputePassEncoder::setPipeline(ComputePipeline pipeline)
    {
        ensureOpen("VKComputePassEncoder::setPipeline");
        GVM_REQUIRE(pipeline != nullptr, "VKComputePassEncoder::setPipeline requires a valid compute pipeline.");
        auto *pipelineImpl = static_cast<VKComputePipeline *>(pipeline.get());
        mCommandEncoder->retainComputePipeline(pipeline);
        if (mCurrentPipeline == pipeline)
        {
            return;
        }
        const vk::PipelineLayout nativePipelineLayout = pipelineImpl->getNativePipelineLayout();
        if (mNativePipelineLayout != nativePipelineLayout)
        {
            mNativeBoundDescriptorBindings.boundMask = 0u;
        }
        mCurrentPipeline = pipeline;
        mCurrentArguments = {};
        mPipelineImpl = pipelineImpl;
        mPipelineLayout = static_cast<const VKPipelineLayout *>(pipelineImpl->getPipelineLayoutHandle().get());
        mNativePipelineLayout = nativePipelineLayout;
        mCommandEncoder->getNativeCommandBuffer().bindPipeline(vk::PipelineBindPoint::eCompute, mPipelineImpl->getNativePipeline());
        mDiagnostics.recordPipeline(pipelineImpl->getLabelName());
    }

    void VKComputePassEncoder::setArguments(Arguments arguments)
    {
        ensureOpen("VKComputePassEncoder::setArguments");
        auto *snapshot = static_cast<VKArguments *>(arguments.get());
        GVM_REQUIRE(snapshot != nullptr && &snapshot->getDevice() == mDevice &&
            mPipelineImpl != nullptr && snapshot->getLayout() == mPipelineImpl->getPipelineLayoutHandle(),
            "Compute Args snapshot does not belong to the selected pipeline layout.");
        mCurrentArguments = mCommandEncoder->allocateArguments(eastl::move(arguments));
    }

    void VKComputePassEncoder::setBindGroup(BindGroup group, uint32_t groupIndex)
    {
        ensureOpen("VKComputePassEncoder::setBindGroup");
        GVM_REQUIRE(group != nullptr && groupIndex < VKMaxBindGroupCount,
            "VKComputePassEncoder::setBindGroup requires a valid bind group and index.");
        mCommandEncoder->retainBindGroup(group);

        const DescriptorBindingState desiredState = {group, nullptr, vk::DescriptorSet{}, false};
        const DescriptorBindingState *existing = getDescriptorBinding(mDescriptorBindings, groupIndex);
        if (existing == nullptr || !areDescriptorBindingStatesEquivalent(*existing, desiredState))
        {
            setDescriptorBinding(mDescriptorBindings, groupIndex, desiredState);
            mDiagnostics.recordBindGroup(static_cast<VKBindGroup *>(group.get())->getLabelName());
        }
    }

    void VKComputePassEncoder::dispatchWorkgroups(uint32_t x, uint32_t y, uint32_t z)
    {
        ensureOpen("VKComputePassEncoder::dispatchWorkgroups");
        GVM_REQUIRE(mPipelineImpl != nullptr, "VKComputePassEncoder::dispatchWorkgroups requires a bound compute pipeline.");
        prepareAndBindForDispatch(nullptr, 0u);
        mCommandEncoder->getNativeCommandBuffer().dispatch(x, y, z);
        mDiagnostics.recordDispatch(x, y, z);
    }

    void VKComputePassEncoder::dispatchWorkgroupsIndirect(BufferRange indirectBuffer)
    {
        ensureOpen("VKComputePassEncoder::dispatchWorkgroupsIndirect");
        GVM_REQUIRE(mPipelineImpl != nullptr, "VKComputePassEncoder::dispatchWorkgroupsIndirect requires a bound compute pipeline.");
        auto &source = resolveBufferRange(*mDevice, indirectBuffer, BufferUsage::Indirect, 4u);
        GVM_REQUIRE(indirectBuffer.size >= sizeof(VkDispatchIndirectCommand),
            "Indirect dispatch buffer range must hold at least VkDispatchIndirectCommand.");
        mCommandEncoder->retainBuffer(indirectBuffer.buffer);
        prepareAndBindForDispatch(&source, indirectBuffer.offset);
        mCommandEncoder->getNativeCommandBuffer().dispatchIndirect(source.getNativeBuffer(), indirectBuffer.offset);
        mDiagnostics.recordIndirectDispatch();
    }

    void VKComputePassEncoder::copyBufferToBufferMultipleRegion(Buffer source, Buffer destination, Buffer regions, uint32_t regionCount)
    {
        ensureOpen("VKComputePassEncoder::copyBufferToBufferMultipleRegion");
        if (regionCount == 0u)
        {
            return;
        }
        GVM_REQUIRE(!source.isNull() && !destination.isNull() && !regions.isNull(),
            "VKComputePassEncoder::copyBufferToBufferMultipleRegion requires valid source, destination, and region buffers.");
        auto *srcBuffer = static_cast<VKBuffer *>(source.get());
        auto *dstBuffer = static_cast<VKBuffer *>(destination.get());
        auto *regionsBuffer = static_cast<VKBuffer *>(regions.get());
        GVM_REQUIRE(!srcBuffer->isDestroyed() && &srcBuffer->getDevice() == mDevice &&
            !dstBuffer->isDestroyed() && &dstBuffer->getDevice() == mDevice &&
            !regionsBuffer->isDestroyed() && &regionsBuffer->getDevice() == mDevice,
            "VKComputePassEncoder::copyBufferToBufferMultipleRegion requires live buffers from the same device.");
        Private::BufferCopyMultipleRegionInputs inputs = {};
        inputs.source = source;
        inputs.destination = destination;
        inputs.regions = regions;
        inputs.sourceUsage = srcBuffer->getUsage();
        inputs.destinationUsage = dstBuffer->getUsage();
        inputs.regionsUsage = regionsBuffer->getUsage();
        inputs.regionCount = regionCount;
        Private::validateBufferCopyMultipleRegion(inputs);
        Private::encodeBufferCopyMultipleRegion(*mDevice, *this, mDevice->getOrCreateBufferCopyMultipleRegionResources(), inputs);
    }

    void VKComputePassEncoder::prepareAndBindForDispatch(VKBuffer *indirectBuffer, uint64_t indirectOffset)
    {
        const bool declaresArgs = mPipelineLayout != nullptr && mPipelineLayout->getDescriptor().arguments.byteSize != 0u;
        Private::requireArgumentSnapshot(declaresArgs, mCurrentArguments.arguments != nullptr);
        const vk::CommandBuffer commandBuffer = mCommandEncoder->getNativeCommandBuffer();
        mScratchBufferSyncRequests.clear();
        eastl::span<const VKTaskDependencyResolver::BufferRangeSyncRequest> bufferSyncUses;
        if (mCurrentArguments.arguments != nullptr)
        {
            bufferSyncUses = mCurrentArguments.arguments->getBufferUses();
        }
        if (indirectBuffer != nullptr)
        {
            mScratchBufferSyncRequests.assign(bufferSyncUses.begin(), bufferSyncUses.end());
            mScratchBufferSyncRequests.push_back({indirectBuffer, indirectOffset,
                sizeof(VkDispatchIndirectCommand), vk::PipelineStageFlagBits2::eDrawIndirect, vk::AccessFlagBits2::eIndirectCommandRead});
            bufferSyncUses = {mScratchBufferSyncRequests.data(), mScratchBufferSyncRequests.size()};
        }

        if (mCurrentArguments.arguments != nullptr)
        {
            const auto &snapshot = *mCurrentArguments.arguments;
            if (snapshot.getTextureUses().empty())
            {
                if (!bufferSyncUses.empty())
                {
                    if (mScratchBufferSyncRequests.empty())
                    {
                        mScratchBufferSyncRequests.assign(bufferSyncUses.begin(), bufferSyncUses.end());
                    }
                    mCommandEncoder->getTaskDependencyResolver().synchronizeBufferRanges(
                        commandBuffer, {mScratchBufferSyncRequests.data(), mScratchBufferSyncRequests.size()});
                }
            }
            else
            {
                prepareBindGroupBindings(commandBuffer, mCommandEncoder->getTaskDependencyResolver(), {},
                    vk::PipelineStageFlagBits2::eComputeShader, nullptr, snapshot.getTextureUses(), bufferSyncUses);
            }
            if (const auto table = snapshot.getResourceTable())
            {
                const DescriptorBindingState desired{nullptr, nullptr, table, true};
                bindCompatibleDescriptorBindingStateIfNeeded(commandBuffer, vk::PipelineBindPoint::eCompute,
                    mNativePipelineLayout, 0, desired, mNativeBoundDescriptorBindings);
            }
            if (mCurrentArguments.address != 0u)
            {
                commandBuffer.pushConstants(mNativePipelineLayout, ArgumentShaderStages, 0u, 8u, &mCurrentArguments.address);
            }
        }
        else
        {
            preparePassBindings(commandBuffer, bufferSyncUses);
        }
    }

    void VKComputePassEncoder::end()
    {
        if (mEnded)
        {
            return;
        }
        ensureOpen("VKComputePassEncoder::end");
        const vk::CommandBuffer commandBuffer = mCommandEncoder->getNativeCommandBuffer();
        mCommandEncoder->validateEndPassTimestamp(mTimestampWrites);
        if (mDevice->getInstance()->supportsDebugUtils())
        {
            vkCmdEndDebugUtilsLabelEXT(static_cast<VkCommandBuffer>(commandBuffer));
        }
        mCommandEncoder->writePassTimestamp(mTimestampWrites, false, vk::PipelineStageFlagBits2::eBottomOfPipe);
        mDiagnostics.emitEndOfPassLog(mDevice, static_cast<void *>(mCommandEncoder), commandBuffer, mLabelName, countDescriptorBindings(mDescriptorBindings));
        mCommandEncoder->notifyPassEnded();
        mEnded = true;
        mCurrentPipeline = nullptr;
        mCurrentArguments = {};
        mPipelineImpl = nullptr;
        mPipelineLayout = nullptr;
        mNativePipelineLayout = nullptr;
        mDescriptorBindings = {};
        mNativeBoundDescriptorBindings = {};
        mTimestampWrites = {};
    }

    void VKComputePassEncoder::preparePassBindings(
        vk::CommandBuffer commandBuffer,
        eastl::span<const VKTaskDependencyResolver::BufferRangeSyncRequest> bufferSyncRequests)
    {
        mScratchCompatibleBindings.clear();
        mScratchBindGroupsToPrepare.clear();
        for (uint32_t groupIndex = 0u; groupIndex < VKMaxBindGroupCount; ++groupIndex)
        {
            const DescriptorBindingState *bindingState = getDescriptorBinding(mDescriptorBindings, groupIndex);
            if (bindingState == nullptr || !isDescriptorBindingStateCompatibleWithPipelineLayout(*bindingState, mPipelineLayout, groupIndex))
            {
                continue;
            }
            mScratchCompatibleBindings.emplace_back(groupIndex, bindingState);
            if (!bindingState->descriptorSetOverride && bindingState->group != nullptr)
            {
                mScratchBindGroupsToPrepare.push_back(static_cast<const VKBindGroup *>(bindingState->group.get()));
            }
        }
        BindGroupPrepareCache bindGroupPrepareCache;
        const PreparedBindGroupBindings preparedBindGroups = prepareBindGroupBindings(
            commandBuffer, mCommandEncoder->getTaskDependencyResolver(), mScratchBindGroupsToPrepare,
            vk::PipelineStageFlagBits2::eComputeShader, &bindGroupPrepareCache, {}, bufferSyncRequests);
        GVMLogDebug(mDevice, ComputePassEncoderLogCategory,
            "event=compute_pass_prepare_bindings pass_label={} compatible_bindings={} bind_groups_to_prepare={} prepared_bind_groups={} texture_prepare_keys={} buffer_prepare_keys={}",
            safeLogLabel(mLabelName), mScratchCompatibleBindings.size(), mScratchBindGroupsToPrepare.size(),
            preparedBindGroups.size(), bindGroupPrepareCache.textureCount, bindGroupPrepareCache.bufferCount);
        GVMCpuProbeInstantDetail(mDevice, ComputePassEncoderLogCategory, "compute_pass.prepare_bindings",
            "pass_label={} compatible_bindings={} bind_groups_to_prepare={} prepared_bind_groups={} texture_prepare_keys={} buffer_prepare_keys={}",
            safeLogLabel(mLabelName), mScratchCompatibleBindings.size(), mScratchBindGroupsToPrepare.size(),
            preparedBindGroups.size(), bindGroupPrepareCache.textureCount, bindGroupPrepareCache.bufferCount);
        for (const auto &binding : mScratchCompatibleBindings)
        {
            bindCompatibleDescriptorBindingStateIfNeeded(commandBuffer, vk::PipelineBindPoint::eCompute,
                mNativePipelineLayout, binding.first, *binding.second, mNativeBoundDescriptorBindings);
        }
    }

    void VKComputePassEncoder::ensureOpen(const char *apiName) const
    {
        (void)apiName;
        GVM_REQUIRE(!mEnded && mDevice != nullptr && mCommandEncoder != nullptr,
            "Vulkan compute pass API was called on an ended pass encoder.");
    }
} // namespace GVM::RHI::Vulkan
