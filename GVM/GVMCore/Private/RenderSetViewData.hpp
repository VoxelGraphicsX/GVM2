#pragma once

#include "PassResourceAccess.hpp"
#include <EASTL/shared_ptr.h>
#include <EASTL/vector.h>
#include <GVMRHI/GVMRHI.hpp>
#include <atomic>
#include <cstdint>

namespace GVM::Core::Private
{
    /** Frozen GPU bindings for a single RenderSet component within one published RenderSetView generation. */
    struct RenderSetViewComponentData final
    {
        RHI::Buffer indexBuffer;
        RHI::Buffer dataBuffer;
        RHI::Buffer bindlessHandleBuffer;
        eastl::shared_ptr<const eastl::vector<RHI::TextureView>> liveTextureViews;
    };

    /**
     * Generation-frozen GPU binding snapshot of a RenderSet for one published generation.
     * Retains the generation's backing buffers and texture views via ref-counted RHI handles
     * (supporting concurrent read-only passes within that generation and surviving buffer reallocation)
     * while observing explicit owner invalidation through ownerAlive (set false on RenderSet::destroy()).
     * Cross-update write/read ordering follows the GPU-timeline serial update contract via TaskGraph
     * resource edges or GPU queue/Submission synchronization.
     */
    struct GVM_CORE_API RenderSetViewData final
    {
        RHI::Device device = nullptr;
        eastl::shared_ptr<const std::atomic<bool>> ownerAlive;
        uint64_t generation = 0u;
        uint64_t cmdParamsCount = 0u;
        int maxEntityCount = 0;
        RHI::IndexFormat indexFormat = RHI::IndexFormat::Uint32;

        RHI::Buffer vertexBuffer;
        RHI::Buffer indexBuffer;
        RHI::Buffer accessBoundsBuffer;
        RHI::Buffer entityInfoBuffer;
        RHI::Buffer cmdParamsBuffer;
        eastl::vector<RenderSetViewComponentData> components;
        eastl::vector<PassResourceAccess> cachedReadAccesses;
        bool cachedReadAccessesComplete = true;

        /** Precomputes deduplicated read-only pass accesses for this immutable view generation. */
        void rebuildCachedReadAccesses();

        /** Reports whether the originating RenderSet has not been explicitly destroyed. */
        [[nodiscard]] bool isOwnerAlive() const noexcept;
    };
} // namespace GVM::Core::Private
