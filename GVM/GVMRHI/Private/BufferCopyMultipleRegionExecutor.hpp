#pragma once

#include <GVMRHI/GVMRHI.hpp>

namespace GVM::RHI::Private
{
    /** Backend shader descriptor and entry point for the shared arbitrary-byte multi-region copy kernel. */
    struct BufferCopyMultipleRegionShaderSource
    {
        const ShaderModuleDescriptor *moduleDescriptor = nullptr;
        const char *entryPoint = nullptr;
    };

    /** Device-retained shader, layouts, and compute pipeline for copyBufferToBufferMultipleRegion. */
    struct BufferCopyMultipleRegionResources
    {
        ShaderModule shaderModule = {};
        BindGroupLayout bindGroupLayout = {};
        PipelineLayout pipelineLayout = {};
        ComputePipeline pipeline = {};
    };

    /** Backend-resolved inputs of one copyBufferToBufferMultipleRegion call. */
    struct BufferCopyMultipleRegionInputs
    {
        Buffer source;
        Buffer destination;
        Buffer regions;
        BufferUsageFlags sourceUsage = 0;
        BufferUsageFlags destinationUsage = 0;
        BufferUsageFlags regionsUsage = 0;
        uint32_t regionCount = 0;
    };

    /** Verifies buffer preconditions for one multi-region buffer copy without iterating regions on the CPU. */
    void validateBufferCopyMultipleRegion(const BufferCopyMultipleRegionInputs &inputs);

    /**
     * Builds the immutable shader module, layouts, and compute pipeline retained by a backend device so
     * DeviceObjectCache::releaseUnreferenced never evicts the hot multi-region copy pipeline across frames.
     */
    BufferCopyMultipleRegionResources createBufferCopyMultipleRegionResources(
        DeviceImpl &device,
        const BufferCopyMultipleRegionShaderSource &shaderSource);

    /**
     * Encodes a validated BufferCopyRegion list onto encoder using the device-retained pipeline resources.
     *
     * Shader contract:
     * - Bind group 0 has three bindings: binding 0 source (ReadOnly Storage), binding 1 destination
     *   (ReadWrite Storage), binding 2 regions (ReadOnly Storage).
     * - Each region occupies three uint32 values: srcOffset, dstOffset, and size, all in bytes.
     * - Workgroup size is 64x1x1, 1 workgroup per region; interior aligned 4-byte words copy at full
     *   bandwidth while partial head/tail bytes update atomically so disjoint regions sharing a word never race.
     * - Overwrites the encoder's active compute pipeline and bind group 0.
     */
    void encodeBufferCopyMultipleRegion(
        DeviceImpl &device,
        ComputePassEncoderImpl &encoder,
        const BufferCopyMultipleRegionResources &resources,
        const BufferCopyMultipleRegionInputs &inputs);
} // namespace GVM::RHI::Private
