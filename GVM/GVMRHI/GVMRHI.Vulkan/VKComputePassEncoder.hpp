#pragma once

#include "VKBindingUtils.hpp"
#include "VKArguments.hpp"
#include "VKCommon.hpp"
#include "VKDiagnostics.hpp"

#include <EASTL/string.h>
#include <EASTL/vector.h>

namespace GVM::RHI::Vulkan
{
    class VKComputePassEncoder final : public ComputePassEncoderImpl
    {
    public:
        VKComputePassEncoder() = default;
        ~VKComputePassEncoder() override;

        void init(VKDevice *device, VKCommandEncoder *commandEncoder, const ComputePassDescriptor &descriptor);

        void setPipeline(ComputePipeline pipeline) override;
        /** Records immutable Args for the current pipeline. */
        void setArguments(Arguments arguments) override;
        void setBindGroup(BindGroup group, uint32_t groupIndex) override;
        void dispatchWorkgroups(uint32_t x, uint32_t y, uint32_t z) override;
        void dispatchWorkgroupsIndirect(BufferRange indirectBuffer) override;
        void copyBufferToBufferMultipleRegion(Buffer source, Buffer destination, Buffer regions, uint32_t regionCount) override;
        void end() override;

    private:
        /** Synchronizes resources and binds descriptors/push constants directly onto the command buffer before a dispatch. */
        void prepareAndBindForDispatch(VKBuffer *indirectBuffer, uint64_t indirectOffset);
        void preparePassBindings(vk::CommandBuffer commandBuffer,
            eastl::span<const VKTaskDependencyResolver::BufferRangeSyncRequest> bufferSyncRequests);
        void ensureOpen(const char *apiName) const;

        VKDevice *mDevice = nullptr;
        VKCommandEncoder *mCommandEncoder = nullptr;
        PassTimestampWrites mTimestampWrites = {};
        ComputePipeline mCurrentPipeline = nullptr;
        VKArgumentAllocation mCurrentArguments;
        const VKComputePipeline *mPipelineImpl = nullptr;
        const VKPipelineLayout *mPipelineLayout = nullptr;
        vk::PipelineLayout mNativePipelineLayout = nullptr;
        DescriptorBindingTable mDescriptorBindings;
        DescriptorBindingTable mNativeBoundDescriptorBindings;
        eastl::vector<VKTaskDependencyResolver::BufferRangeSyncRequest> mScratchBufferSyncRequests;
        eastl::vector<eastl::pair<uint32_t, const DescriptorBindingState *>> mScratchCompatibleBindings;
        eastl::vector<const VKBindGroup *> mScratchBindGroupsToPrepare;
        VKComputePassDiagnostics mDiagnostics = {};
        bool mEnded = false;
    };
} // namespace GVM::RHI::Vulkan
