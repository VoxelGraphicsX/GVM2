#pragma once
#include <TargetConditionals.h>
#include <cstdint>

namespace GVM::RHI::Metal
{
    class MInstance;
    class MSwapchain;
    class MDevice;
    class MQueue;
    class MQuerySet;
    class MBuffer;
    class MTexture;
    class MTextureView;
    class MCommandEncoder;
    class MComputePassEncoder;
    class MRenderPassEncoder;
    class MBlitPassEncoder;
    class MShaderModule;
    class MComputePipeline;
    class MRenderPipeline;
    class MPipelineLayout;
    class MBindGroupLayout;
    class MBindGroup;
    class MSampler;

    /** Fixed per-stage Metal buffer table layout shared by render/compute passes and UGLC. */
    inline constexpr uint32_t MetalBufferTableSize = 31;
    inline constexpr uint32_t MetalBindGroupCount = 8;
    inline constexpr uint32_t MetalArgumentRootBufferIndex = MetalBindGroupCount;
    inline constexpr uint32_t MetalMaxVertexBufferCount = MetalBufferTableSize - MetalArgumentRootBufferIndex - 1;
    /** Returns the Metal buffer index of RHI vertex buffer slot `slot` (top-down from table end). */
    inline constexpr uint32_t metalVertexBufferIndex(uint32_t slot)
    {
        return MetalBufferTableSize - 1 - slot;
    }
} // namespace GVM::RHI::Metal
