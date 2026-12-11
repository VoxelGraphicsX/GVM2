#pragma once
#include "GRenderSetInternalCommand.hpp"
#include "RenderSetViewData.hpp"
#include <EASTL/vector.h>
#include <xGEFoundation/xMath.hpp>

namespace GVM::Core
{
    /**
     * Batches disjoint arbitrary-byte buffer copy regions destined for one RenderSet backing buffer.
     * Both Host MainQueue and TaskGraph ComputePass paths execute this exact region list via the
     * shared arbitrary-byte RHI compute copy kernel (zero unaligned blit fallback).
     */
    struct GVM_CORE_API RenderComponentBatchedCopyCommand
    {
        static constexpr uint32_t MaxCopyBytesPerRegion = 64u * 1024u;

        RenderComponentHandle targetComponent = 0;
        eastl::vector<GVM::RHI::BufferCopyRegion> regions;
        GVM::RHI::Buffer gpuCommandBuffer;
        uint64_t totalBytes = 0u;

        void create(GVM::RHI::Device device);

        /** Resolves any overlapping destination intervals so only the latest recorded source slice survives per byte. */
        void resolveOverlappingRegions();

        void add(uint32_t tSrcOffset, uint32_t tDstOffset, uint32_t tSize);

        [[nodiscard]] bool isEmpty() const noexcept
        {
            return regions.empty();
        }

        [[nodiscard]] uint32_t regionCount() const noexcept
        {
            return static_cast<uint32_t>(regions.size());
        }

        [[nodiscard]] const GVM::RHI::Buffer &gpuBuffer() const noexcept
        {
            return gpuCommandBuffer;
        }

        void destroy();
    };

} // namespace GVM::Core
