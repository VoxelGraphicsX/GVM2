#pragma once
#include "VKCommon.hpp"
#include <EASTL/algorithm.h>
#include <EASTL/array.h>
#include <EASTL/unordered_map.h>
#include <EASTL/utility.h>
#include <EASTL/vector.h>

namespace GVM::RHI::Vulkan
{
    [[nodiscard]]
    uint64_t resolveBufferRangeSize(const char *context, const VKBuffer *buffer, uint64_t offset, uint64_t size);

    [[nodiscard]]
    bool bufferRangesOverlap(uint64_t lhsOffset, uint64_t lhsSize, uint64_t rhsOffset, uint64_t rhsSize) noexcept;

    /** Splits any range interval straddling splitOffset into two adjacent entries. */
    template <typename StateList>
    void splitBufferRangeStates(StateList &states, uint64_t splitOffset)
    {
        if (splitOffset == 0u)
        {
            return;
        }
        for (size_t index = 0u; index < states.size(); ++index)
        {
            auto &state = states[index];
            const uint64_t stateEnd = state.offset + state.size;
            if (splitOffset <= state.offset || splitOffset >= stateEnd)
            {
                continue;
            }
            auto tail = state;
            tail.offset = splitOffset;
            tail.size = stateEnd - splitOffset;
            state.size = splitOffset - state.offset;
            states.insert(states.begin() + (index + 1u), tail);
            return;
        }
    }

    /** Compacts adjacent equivalent intervals in place; the caller must preserve offset order. */
    template <typename StateList, typename PayloadMatches>
    void mergeAdjacentBufferRangeStates(StateList &states, const PayloadMatches &payloadMatches)
    {
        if (states.empty())
        {
            return;
        }
        size_t count = 0u;
        for (size_t index = 0u; index < states.size(); ++index)
        {
            const auto &state = states[index];
            if (state.size == 0u)
            {
                continue;
            }
            if (count != 0u)
            {
                auto &last = states[count - 1u];
                if (payloadMatches(last, state) && last.offset + last.size == state.offset)
                {
                    last.size += state.size;
                    continue;
                }
            }
            if (count != index)
            {
                states[count] = state;
            }
            ++count;
        }
        states.resize(count);
    }

    /// Describes an execution scope and the memory accesses within it.
    struct VKAccessScope
    {
        vk::PipelineStageFlags2 stages = {};
        vk::AccessFlags2 accesses = {};
        bool operator==(const VKAccessScope &) const = default;
    };

    /// Tracks readers and the latest write/transition, with read visibility reusable only inside one encoder.
    struct VKResourceAccessState
    {
        VKAccessScope current;
        VKAccessScope producer;
        /// Caches encoder-local read barriers; shared submission history must leave this scope empty.
        VKAccessScope visibleReads;
        bool initialized = false;
        bool hasProducer = false;
        bool operator==(const VKResourceAccessState &) const = default;
    };

    /// Stores one resource range's accepted write/transition, independent reader timelines, and queue-family ownership.
    struct VKResourceQueueState
    {
        uint32_t lastExclusiveQueueId = UINT32_MAX;
        uint64_t lastExclusiveValue = 0;
        eastl::array<uint64_t, MaxDeviceQueues> lastReadValues{};
        uint32_t ownerFamily = VK_QUEUE_FAMILY_IGNORED;
        uint32_t releaseQueueId = UINT32_MAX;
    };

    /// Compares all queue progress and ownership before adjacent resource ranges may share one state entry.
    bool operator==(const VKResourceQueueState &left, const VKResourceQueueState &right);

    /// Tracks one non-overlapping byte interval in the queue's buffer state.
    struct VKResourceBufferState
    {
        VKBuffer *buffer = nullptr;
        uint64_t offset = 0, size = 0;
        VKResourceAccessState access;
        VKResourceQueueState queueState;
    };

    /// Tracks the actual layout and access history of one image subresource.
    struct VKImageSubresourceState
    {
        vk::ImageLayout layout = vk::ImageLayout::eUndefined;
        VKResourceAccessState access;
        VKResourceQueueState queueState;
    };

    /// Stores independent aspect/mip/layer cells; updates never replace unrelated layers.
    struct VKResourceTextureState
    {
        eastl::vector<vk::ImageAspectFlagBits> planeAspects;
        uint32_t subresourceCountPerPlane = 0;
        eastl::vector<VKImageSubresourceState> subresources;
    };

    /// Describes one source-family release and the exact allocations its native barriers must keep alive.
    struct VKOwnershipRelease
    {
        eastl::array<uint64_t, MaxDeviceQueues> waits{};
        eastl::vector<vk::BufferMemoryBarrier2> buffers;
        eastl::vector<vk::ImageMemoryBarrier2> images;
        eastl::vector<Buffer> bufferOwners;
        eastl::vector<Texture> imageOwners;
    };

    /// Owns device resource history at the tail of scheduled work, mutated directly under the device submission lock.
    class GVM_RHI_TEST_API VKResourceStateDB final
    {
    public:
        /// Returns mutable byte-range state for the buffer.
        eastl::vector<VKResourceBufferState> &editBuffer(VKBuffer &buffer);
        /// Returns mutable image state for the texture.
        VKResourceTextureState &editTexture(const VKTexture &texture);
        /// Returns an aggregate snapshot for backend diagnostics and testing.
        bool tryGetCurrentBufferState(const VKBuffer &buffer, VKResourceBufferState &outState) const;
        /// Finds the last accepted writer on one queue that overlaps a mapped host read.
        uint64_t lastBufferWriter(const VKBuffer &buffer, uint64_t offset, uint64_t size, uint32_t lane) const;
        /// Queries a uniform image range for native presentation operations.
        bool tryGetSharedTextureStateForTransition(const VKTexture &texture, TextureAspectFlags aspect, uint32_t mip, uint32_t mipCount, uint32_t layer, uint32_t layerCount, vk::ImageLayout &layout, vk::PipelineStageFlags2 &stages, vk::AccessFlags2 &accesses) const;
        /// Records host-side access to a byte range outside a command encoder.
        void recordExternalBufferUsage(VKBuffer &buffer, uint64_t offset, uint64_t size, vk::PipelineStageFlags2 stages, vk::AccessFlags2 accesses);
        /// Records host-side access to the complete buffer.
        void recordExternalBufferUsage(VKBuffer &buffer, vk::PipelineStageFlags2 stages, vk::AccessFlags2 accesses);
        /// Publishes a native WSI transition in queue order.
        void recordExternalTextureState(VKTexture &texture, TextureAspectFlags aspect, uint32_t mip, uint32_t mipCount, uint32_t layer, uint32_t layerCount, vk::ImageLayout layout, vk::PipelineStageFlags2 stages, vk::AccessFlags2 accesses);
        /// Removes a physically retired buffer from state tracking.
        void discardBufferState(const VKBuffer &buffer);
        /// Removes a physically retired texture from state tracking.
        void discardTextureState(const VKTexture &texture);
        /// Clears resource history when the owning device is initialized or destroyed.
        void reset();
        /// Begins tracking one submission directly on this state DB while the caller holds the device submission lock.
        void beginSubmission(uint32_t queueIndex, uint32_t queueFamily, uint64_t value);
        /// Collects required foreign waits and updates one range's use; returns whether ownership changes family.
        bool prepareQueueAccess(VKResourceQueueState &state, bool exclusive, bool concurrent = false);
        /// Returns required timeline values indexed by device queue; values from different queues are independent.
        const eastl::array<uint64_t, MaxDeviceQueues> &queueWaitValues() const;
        /// Pairs a consuming buffer acquire with the matching source-family release.
        void transferOwnership(vk::BufferMemoryBarrier2 &acquire, const VKBuffer &buffer, const VKResourceQueueState &previous);
        /// Pairs a consuming image acquire with the identical release range and layout transition.
        void transferOwnership(vk::ImageMemoryBarrier2 &acquire, const VKTexture &texture, const VKResourceQueueState &previous);
        /// Submits any release commands and merges required foreign timeline values before consumer acceptance.
        void prepareQueueWaits(VKDevice &device, const eastl::vector<CommandEncoder> &users, eastl::vector<vk::SemaphoreSubmitInfo> &waits);
        /// Accepts query timeline usage and clears per-submission staging after native submission succeeds.
        void endSubmission() noexcept;

    private:
        /// Creates the initial undefined cells for a newly encountered image.
        static VKResourceTextureState makeTextureState(const VKTexture &texture);
        /// Accumulates all old-family accesses before the selected source queue releases ownership.
        VKOwnershipRelease &prepareOwnershipRelease(const VKResourceQueueState &previous);

        eastl::unordered_map<const VKBuffer *, eastl::vector<VKResourceBufferState>> mBuffers;
        eastl::unordered_map<const VKTexture *, VKResourceTextureState> mTextures;
        uint32_t mQueueIndex = UINT32_MAX;
        uint32_t mQueueFamily = VK_QUEUE_FAMILY_IGNORED;
        uint64_t mValue = 0u;
        eastl::array<uint64_t, MaxDeviceQueues> mForeignWaits{};
        eastl::vector<VKQuerySet *> mQueries;
        eastl::array<VKOwnershipRelease, MaxDeviceQueues> mReleases;
    };
} // namespace GVM::RHI::Vulkan
