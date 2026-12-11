#include "VKDiagnostics.hpp"

#include "VKDevice.hpp"
#include "VKQueue.hpp"

#include <EASTL/algorithm.h>

namespace GVM::RHI::Vulkan
{
#if GVM_LOGGING_ENABLED
    void appendUniqueLogLabel(eastl::vector<eastl::string> &labels, const eastl::string &label)
    {
        const eastl::string resolvedLabel = label.empty() ? eastl::string("<unlabeled>") : label;
        if (eastl::find(labels.begin(), labels.end(), resolvedLabel) == labels.end())
        {
            labels.push_back(resolvedLabel);
        }
    }

    eastl::string buildLogLabelList(const eastl::vector<eastl::string> &labels, size_t limit)
    {
        if (labels.empty())
        {
            return "<none>";
        }
        eastl::string text;
        const size_t resolvedLimit = eastl::min(limit, labels.size());
        for (size_t index = 0u; index < resolvedLimit; ++index)
        {
            if (index != 0u)
            {
                text += "|";
            }
            text += labels[index];
        }
        if (labels.size() > resolvedLimit)
        {
            text += "|...";
        }
        return text;
    }

    void VKComputePassDiagnostics::emitEndOfPassLog(
        VKDevice *device, const void *commandEncoder, vk::CommandBuffer commandBuffer, const eastl::string &passLabel, size_t bindGroupCount) const
    {
        GVMLogTrace(
            device, "gvmrhi.vulkan.compute_pass_encoder",
            "event=compute_pass_end command_encoder_ptr={} command_buffer_ptr={} pass_label={} pipeline_switches={} unique_pipelines={} pipeline_labels={} unique_bind_groups={} bind_group_labels={} dispatch_count={} indirect_dispatch_count={} last_dispatch={}x{}x{} last_dispatch_indirect={} bind_group_count_final={}",
            commandEncoder, reinterpret_cast<void *>(static_cast<VkCommandBuffer>(commandBuffer)), safeLogLabel(passLabel),
            mPipelineSwitchCount, mEncounteredPipelineLabels.size(), buildLogLabelList(mEncounteredPipelineLabels),
            mEncounteredBindGroupLabels.size(), buildLogLabelList(mEncounteredBindGroupLabels),
            mDispatchCount, mIndirectDispatchCount,
            mHasDispatch ? mLastDispatchX : 0u, mHasDispatch ? mLastDispatchY : 0u, mHasDispatch ? mLastDispatchZ : 0u,
            mHasDispatch && mLastDispatchWasIndirect, bindGroupCount);
    }

    void VKRenderPassReplayDiagnostics::emitEndOfReplayLog(
        VKDevice *device, const void *commandEncoder, vk::CommandBuffer commandBuffer, const eastl::string &passLabel,
        vk::RenderPass renderPass, vk::Framebuffer framebuffer) const
    {
        GVMLogTrace(
            device, "gvmrhi.vulkan.render_pass_encoder",
            "event=render_pass_record_end command_encoder_ptr={} command_buffer_ptr={} pass_label={} render_pass_ptr={} framebuffer_ptr={} pipeline_switches={} unique_pipelines={} pipeline_labels={} bind_group_sets={} unique_bind_groups={} bind_group_labels={} draw_count={} draw_indexed_count={} draw_indirect_count={} draw_indexed_indirect_count={}",
            commandEncoder, reinterpret_cast<void *>(static_cast<VkCommandBuffer>(commandBuffer)), safeLogLabel(passLabel),
            reinterpret_cast<void *>(static_cast<VkRenderPass>(renderPass)),
            reinterpret_cast<void *>(static_cast<VkFramebuffer>(framebuffer)),
            mPipelineSwitchCount, mPipelineLabels.size(), buildLogLabelList(mPipelineLabels),
            mBindGroupSetCount, mBindGroupLabels.size(), buildLogLabelList(mBindGroupLabels),
            mDrawCount, mDrawIndexedCount, mDrawIndirectCount, mDrawIndexedIndirectCount);
    }

    void TaskDependencyResolverDiagnostics::emitFinalize(const VKQueue &queue, size_t trackedBuffers, size_t trackedTextures)
    {
        constexpr eastl::string_view logCategory = "gvmrhi.vulkan.command_resource_state_tracker";
        GVMLogDebug(&queue, logCategory,
            "event=command_resource_state_tracker_finalize buffer_prepare_calls={} buffer_barriers={} buffer_pipeline_barrier_calls={} buffer_write_barriers={} texture_prepare_calls={} texture_prepare_subresources={} texture_barriers={} texture_barrier_subresources={} texture_layout_barriers={} tracked_buffers={} tracked_textures={}",
            mBufferPrepareCalls, mBufferBarrierCount, mBufferPipelineBarrierCallCount, mBufferWriteBarrierCount,
            mTexturePrepareCalls, mTexturePrepareSubresourceCount, mTextureBarrierCount,
            mTextureBarrierSubresourceCount, mTextureLayoutBarrierCount, trackedBuffers, trackedTextures);
        GVMCpuProbeValueU64(&queue, logCategory, "vulkan_resource_state.buffer_barrier_count", mBufferBarrierCount);
        GVMCpuProbeValueU64(&queue, logCategory, "vulkan_resource_state.texture_barrier_count", mTextureBarrierCount);
        reset();
    }
#endif
} // namespace GVM::RHI::Vulkan
