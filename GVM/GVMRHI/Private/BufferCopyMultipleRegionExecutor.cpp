#include "Private/BufferCopyMultipleRegionExecutor.hpp"

#include <EASTL/algorithm.h>

namespace GVM::RHI::Private
{
    namespace
    {
        /** Maximum regions encoded per dispatch; 65472 * 12 is a multiple of 256 and stays below the 65535-workgroup guarantee. */
        constexpr uint32_t kMaxRegionsPerDispatch = 65472u;
    } // namespace

    void validateBufferCopyMultipleRegion(const BufferCopyMultipleRegionInputs &inputs)
    {
        if (inputs.regionCount == 0u)
        {
            return;
        }
        GVM_REQUIRE(!inputs.source.isNull() && !inputs.destination.isNull() && !inputs.regions.isNull(),
            "copyBufferToBufferMultipleRegion requires valid source, destination, and region buffers.");
        GVM_REQUIRE(inputs.source.get() != inputs.destination.get(),
            "copyBufferToBufferMultipleRegion does not allow source and destination to be the same buffer.");
        GVM_REQUIRE((inputs.sourceUsage & BufferUsage::Storage) != 0u &&
            (inputs.destinationUsage & BufferUsage::Storage) != 0u &&
            (inputs.regionsUsage & BufferUsage::Storage) != 0u,
            "copyBufferToBufferMultipleRegion requires BufferUsage::Storage on source, destination, and region buffers.");
        GVM_REQUIRE(inputs.regions->getStorageSize() >= static_cast<uint64_t>(inputs.regionCount) * sizeof(BufferCopyRegion),
            "copyBufferToBufferMultipleRegion region buffer is smaller than regionCount * sizeof(BufferCopyRegion).");
    }

    BufferCopyMultipleRegionResources createBufferCopyMultipleRegionResources(
        DeviceImpl &device,
        const BufferCopyMultipleRegionShaderSource &shaderSource)
    {
        GVM_REQUIRE(shaderSource.moduleDescriptor != nullptr && shaderSource.entryPoint != nullptr,
            "createBufferCopyMultipleRegionResources requires a valid shader module descriptor and entry point.");
        static const BindGroupLayoutDescriptor kLayoutDesc = {
            .label = "BufferCopyMultipleRegionBindGroupLayout",
            .entries = {
                {.binding = 0u, .visibility = ShaderStage::Compute, .buffer = {BufferBindingType::Storage, StorageBufferAccess::ReadOnly}},
                {.binding = 1u, .visibility = ShaderStage::Compute, .buffer = {BufferBindingType::Storage, StorageBufferAccess::ReadWrite}},
                {.binding = 2u, .visibility = ShaderStage::Compute, .buffer = {BufferBindingType::Storage, StorageBufferAccess::ReadOnly}},
            },
        };
        BufferCopyMultipleRegionResources res = {};
        res.shaderModule = device.createShaderModule(*shaderSource.moduleDescriptor);
        res.bindGroupLayout = device.createBindGroupLayout(kLayoutDesc);
        res.pipelineLayout = device.createPipelineLayout({"BufferCopyMultipleRegionPipelineLayout", {res.bindGroupLayout}, {}});
        res.pipeline = device.createComputePipeline({"BufferCopyMultipleRegionPipeline", res.pipelineLayout, {res.shaderModule, shaderSource.entryPoint, 64u, 1u, 1u}});
        return res;
    }

    void encodeBufferCopyMultipleRegion(
        DeviceImpl &device,
        ComputePassEncoderImpl &encoder,
        const BufferCopyMultipleRegionResources &resources,
        const BufferCopyMultipleRegionInputs &inputs)
    {
        if (inputs.regionCount == 0u)
        {
            return;
        }
        GVM_REQUIRE(resources.bindGroupLayout != nullptr && resources.pipeline != nullptr,
            "encodeBufferCopyMultipleRegion requires valid retained pipeline resources.");
        encoder.setPipeline(resources.pipeline);
        for (uint64_t base = 0u; base < inputs.regionCount; base += kMaxRegionsPerDispatch)
        {
            const uint32_t chunkCount = static_cast<uint32_t>(eastl::min<uint64_t>(inputs.regionCount - base, kMaxRegionsPerDispatch));
            BindGroup bindGroup = device.createBindGroup({
                .label = "BufferCopyMultipleRegionBindGroup",
                .layout = resources.bindGroupLayout,
                .entries = {
                    {.binding = 0u, .buffer = BufferRange(inputs.source)},
                    {.binding = 1u, .buffer = BufferRange(inputs.destination)},
                    {.binding = 2u, .buffer = BufferRange(inputs.regions, base * sizeof(BufferCopyRegion), chunkCount * sizeof(BufferCopyRegion))},
                },
            });
            encoder.setBindGroup(bindGroup, 0u);
            encoder.dispatchWorkgroups(chunkCount, 1u, 1u);
        }
    }
} // namespace GVM::RHI::Private
