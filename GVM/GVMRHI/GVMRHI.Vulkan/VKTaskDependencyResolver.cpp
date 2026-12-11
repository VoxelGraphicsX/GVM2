#include "VKTaskDependencyResolver.hpp"
#include "VKBuffer.hpp"
#include "VKDevice.hpp"
#include "VKQueue.hpp"
#include "VKResourceStateDB.hpp"
#include "VKSwapchain.hpp"
#include "VKSyncUtils.hpp"
#include "VKTexture.hpp"

#include <EASTL/algorithm.h>

namespace GVM::RHI::Vulkan
{
    namespace
    {
        /** Holds one view's access to a single image cell while a batch is merged, without changing queue state. */
        struct ImageSubresourceAccess
        {
            uint32_t index = 0;
            vk::ImageSubresourceRange range;
            vk::ImageLayout layout = vk::ImageLayout::eUndefined;
            VKAccessScope access;
        };

        /** Resolves RAW/WAW/WAR and read visibility without discarding a producer after its first reader. */
        bool resolveAccess(VKResourceAccessState &state, VKAccessScope next, bool layoutChange, vk::MemoryBarrier2 &barrier)
        {
            const bool write = !isReadOnlyAccess(next.accesses);
            const bool visible = (state.visibleReads.stages & next.stages) == next.stages && (state.visibleReads.accesses & next.accesses) == next.accesses;
            const bool dependency = layoutChange || (write && state.initialized) || (!write && state.hasProducer && !visible);
            if (dependency)
            {
                barrier.srcStageMask = state.producer.stages;
                barrier.srcAccessMask = state.producer.accesses;
                if (write || layoutChange)
                {
                    barrier.srcStageMask |= state.current.stages;
                }
                barrier.dstStageMask = next.stages;
                barrier.dstAccessMask = next.accesses;
                if (!write && !layoutChange)
                {
                    barrier.dstStageMask |= state.visibleReads.stages;
                    barrier.dstAccessMask |= state.visibleReads.accesses;
                }
            }
            if (write)
            {
                state.current = next;
                state.producer = {next.stages, extractWriteAccessMask(next.accesses)};
                state.hasProducer = true;
                state.visibleReads = {};
            }
            else if (layoutChange)
            {
                state.current = next;
                state.producer = {next.stages, {}};
                state.hasProducer = true;
                state.visibleReads = next;
            }
            else
            {
                if (!isReadOnlyAccess(state.current.accesses))
                {
                    state.current = {};
                }
                state.current.stages |= next.stages;
                state.current.accesses |= next.accesses;
                if (dependency)
                {
                    state.visibleReads = {barrier.dstStageMask, barrier.dstAccessMask};
                }
            }
            state.initialized = true;
            return dependency;
        }

        /** Builds a VkBufferMemoryBarrier2 from a resolved dependency barrier and buffer range. */
        vk::BufferMemoryBarrier2 makeBufferBarrier(
            const vk::MemoryBarrier2 &d, vk::Buffer buffer, uint64_t offset, uint64_t size)
        {
            return {d.srcStageMask, d.srcAccessMask, d.dstStageMask, d.dstAccessMask,
                VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, buffer, offset, size};
        }

        /** Builds a VkImageMemoryBarrier2 from a resolved dependency barrier, layouts, and subresource range. */
        vk::ImageMemoryBarrier2 makeImageBarrier(
            const vk::MemoryBarrier2 &d, vk::Image image, vk::ImageLayout oldLayout, vk::ImageLayout newLayout,
            const vk::ImageSubresourceRange &subresourceRange)
        {
            return {d.srcStageMask, d.srcAccessMask, d.dstStageMask, d.dstAccessMask,
                oldLayout, newLayout, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, image, subresourceRange};
        }

        /** Visits every (plane, mip, layer, flatIndex) matching range on a texture. */
        template <typename Fn>
        void forEachSubresource(
            const VKTexture &texture,
            eastl::span<const vk::ImageAspectFlagBits> planeAspects,
            size_t subresourceCountPerPlane,
            const ResolvedTextureSubresourceRange &range,
            bool filterPlanes,
            Fn &&fn)
        {
            for (size_t plane = 0; plane < planeAspects.size(); ++plane)
            {
                if (filterPlanes && !texturePlaneMatches(range, planeAspects[plane]))
                {
                    continue;
                }
                for (uint32_t mip = range.baseMipLevel; mip < range.mipLevelEnd(); ++mip)
                {
                    for (uint32_t layer = range.baseArrayLayer; layer < range.arrayLayerEnd(); ++layer)
                    {
                        fn(planeAspects[plane], mip, layer,
                            plane * subresourceCountPerPlane + resolveTextureSubresourceIndex(&texture, mip, layer));
                    }
                }
            }
        }

        /** Resets direct-present texture history cells when the present manager claims first use. */
        void applyDirectPresentFirstUse(const VKQueue &queue, const VKTexture &texture, VKResourceTextureState &history, vk::PipelineStageFlags2 stages)
        {
            if (queue.getDevice()->getPresentManager().setDirectPresentFirstUse(texture, stages))
            {
                for (auto &cell : history.subresources)
                {
                    cell.access = {};
                    cell.access.current.stages = stages;
                }
            }
        }

        /** Appends a read-only exit scope into a persistent resource access state without overwriting its producer. */
        void mergeReadOnlyExitState(VKResourceAccessState &target, const VKResourceAccessState &exit)
        {
            if (!isReadOnlyAccess(target.current.accesses))
            {
                target.current = {};
            }
            target.current.stages |= exit.current.stages;
            target.current.accesses |= exit.current.accesses;
            target.initialized = true;
        }

        /** Compares range payloads so adjacent equal intervals can share one state entry. */
        template <class State>
        bool equalBufferAccess(const State &a, const State &b)
        {
            if constexpr (requires { a.queueState; })
            {
                return a.access == b.access && a.queueState == b.queueState;
            }
            return a.access == b.access;
        }

        /** Batches barriers at one dependency point without widening their individual scopes. */
        void emitBarriers(
            vk::CommandBuffer cb,
            const eastl::vector<vk::BufferMemoryBarrier2> &buffers,
            const eastl::vector<vk::ImageMemoryBarrier2> &images)
        {
            if (!buffers.empty() || !images.empty())
            {
                cb.pipelineBarrier2(vk::DependencyInfo{}.setBufferMemoryBarriers(buffers).setImageMemoryBarriers(images));
            }
        }

        /** Tests whether two image barriers share the same layout transition and synchronization scopes. */
        bool sameImageDependency(const vk::ImageMemoryBarrier2 &a, const vk::ImageMemoryBarrier2 &b)
        {
            return a.srcQueueFamilyIndex == VK_QUEUE_FAMILY_IGNORED && a.image == b.image &&
                a.oldLayout == b.oldLayout && a.newLayout == b.newLayout &&
                a.srcStageMask == b.srcStageMask && a.dstStageMask == b.dstStageMask &&
                a.srcAccessMask == b.srcAccessMask && a.dstAccessMask == b.dstAccessMask &&
                a.srcQueueFamilyIndex == b.srcQueueFamilyIndex && a.dstQueueFamilyIndex == b.dstQueueFamilyIndex &&
                a.subresourceRange.aspectMask == b.subresourceRange.aspectMask;
        }

        /** Coalesces consecutive layers only when every synchronization field matches. */
        void appendImageBarrier(eastl::vector<vk::ImageMemoryBarrier2> &barriers, const vk::ImageMemoryBarrier2 &barrier)
        {
            if (!barriers.empty())
            {
                auto &last = barriers.back();
                const auto &a = last.subresourceRange;
                const auto &b = barrier.subresourceRange;
                if (sameImageDependency(last, barrier) && a.baseMipLevel == b.baseMipLevel &&
                    a.levelCount == b.levelCount && a.baseArrayLayer + a.layerCount == b.baseArrayLayer)
                {
                    last.subresourceRange.layerCount += b.layerCount;
                    return;
                }
            }
            barriers.push_back(barrier);
        }

        /** Compacts adjacent mip ranges and merges disjoint aspects on identical subresource ranges. */
        void coalesceImageBarriers(eastl::vector<vk::ImageMemoryBarrier2> &barriers)
        {
            size_t count = 0;
            for (size_t index = 0; index < barriers.size(); ++index)
            {
                const auto &barrier = barriers[index];
                if (count != 0)
                {
                    auto &last = barriers[count - 1];
                    auto &a = last.subresourceRange;
                    const auto &b = barrier.subresourceRange;
                    if (sameImageDependency(last, barrier) && a.baseMipLevel + a.levelCount == b.baseMipLevel &&
                        a.baseArrayLayer == b.baseArrayLayer && a.layerCount == b.layerCount)
                    {
                        a.levelCount += b.levelCount;
                        continue;
                    }
                }
                if (count != index)
                {
                    barriers[count] = barrier;
                }
                ++count;
            }
            barriers.resize(count);

            count = 0;
            for (size_t index = 0; index < barriers.size(); ++index)
            {
                const auto &barrier = barriers[index];
                bool merged = false;
                if (barrier.srcQueueFamilyIndex == VK_QUEUE_FAMILY_IGNORED && barrier.dstQueueFamilyIndex == VK_QUEUE_FAMILY_IGNORED)
                {
                    for (size_t prev = 0; prev < count; ++prev)
                    {
                        auto &existing = barriers[prev];
                        const auto &a = existing.subresourceRange;
                        const auto &b = barrier.subresourceRange;
                        if (existing.srcQueueFamilyIndex == VK_QUEUE_FAMILY_IGNORED &&
                            existing.dstQueueFamilyIndex == VK_QUEUE_FAMILY_IGNORED &&
                            existing.image == barrier.image && existing.oldLayout == barrier.oldLayout &&
                            existing.newLayout == barrier.newLayout && a.baseMipLevel == b.baseMipLevel &&
                            a.levelCount == b.levelCount && a.baseArrayLayer == b.baseArrayLayer &&
                            a.layerCount == b.layerCount && (a.aspectMask & b.aspectMask) == vk::ImageAspectFlags{})
                        {
                            existing.subresourceRange.aspectMask |= b.aspectMask;
                            existing.srcStageMask |= barrier.srcStageMask;
                            existing.srcAccessMask |= barrier.srcAccessMask;
                            existing.dstStageMask |= barrier.dstStageMask;
                            existing.dstAccessMask |= barrier.dstAccessMask;
                            merged = true;
                            break;
                        }
                    }
                }
                if (!merged)
                {
                    if (count != index)
                    {
                        barriers[count] = barrier;
                    }
                    ++count;
                }
            }
            barriers.resize(count);
        }
    } // namespace

    bool VKTaskDependencyResolver::AccessSummary::operator==(const AccessSummary &) const = default;

    void VKTaskDependencyResolver::reset()
    {
        mQueue = nullptr;
        mBuffers.clear();
        mTextures.clear();
        mDiagnostics.reset();
    }

    void VKTaskDependencyResolver::init(const VKQueue &queue)
    {
        reset();
        mQueue = &queue;
    }

    eastl::vector<VKTaskDependencyResolver::BufferSummary> &VKTaskDependencyResolver::bufferSummary(VKBuffer &buffer)
    {
        auto [entry, inserted] = mBuffers.try_emplace(&buffer);
        if (inserted)
        {
            entry->second.push_back({0, buffer.getStorageSize(), {}});
        }
        return entry->second;
    }

    VKTaskDependencyResolver::TextureSummary &VKTaskDependencyResolver::textureSummary(VKTexture &texture)
    {
        auto [entry, inserted] = mTextures.try_emplace(&texture);
        if (inserted)
        {
            auto &summary = entry->second;
            summary.planeAspects = resolveTexturePlaneAspects(&texture);
            summary.subresourceCountPerPlane = resolveTexturePlaneSubresourceCount(&texture);
            summary.subresources.resize(summary.planeAspects.size() * summary.subresourceCountPerPlane);
        }
        return entry->second;
    }

    bool VKTaskDependencyResolver::advance(AccessSummary &summary, VKAccessScope next, bool layoutChange, vk::MemoryBarrier2 &barrier)
    {
        if (!summary.exit.hasProducer)
        {
            summary.entry.stages |= next.stages;
            summary.entry.accesses |= next.accesses;
            summary.exclusiveEntry = summary.exclusiveEntry || layoutChange || !isReadOnlyAccess(next.accesses);
        }
        return resolveAccess(summary.exit, next, layoutChange, barrier);
    }

    bool VKTaskDependencyResolver::advanceImage(AccessSummary &summary, vk::ImageLayout layout, VKAccessScope next, vk::MemoryBarrier2 &barrier)
    {
        if (!summary.exit.initialized)
        {
            summary.entryLayout = layout;
            summary.layout = layout;
        }
        return advance(summary, next, summary.layout != layout, barrier);
    }

    void VKTaskDependencyResolver::synchronizeBufferRange(
        vk::CommandBuffer cb, VKBuffer &buffer, uint64_t offset, uint64_t size, vk::PipelineStageFlags2 stages, vk::AccessFlags2 accesses)
    {
        BufferRangeSyncRequest singleRequest = {&buffer, offset, size, stages, accesses};
        synchronizeBufferRanges(cb, eastl::span<BufferRangeSyncRequest>(&singleRequest, 1u));
    }

    void VKTaskDependencyResolver::synchronizeBufferRanges(vk::CommandBuffer cb, eastl::span<BufferRangeSyncRequest> requests)
    {
        if (requests.empty())
        {
            return;
        }
        eastl::sort(requests.begin(), requests.end(), [](const auto &left, const auto &right)
        {
            if (left.buffer != right.buffer)
            {
                return reinterpret_cast<uintptr_t>(left.buffer) < reinterpret_cast<uintptr_t>(right.buffer);
            }
            return left.offset != right.offset ? left.offset < right.offset : left.size < right.size;
        });
        size_t requestCount = 0;
        for (auto request : requests)
        {
            GVM_REQUIRE(request.buffer != nullptr && static_cast<bool>(request.requiredStageMask),
                "Buffer access requires a resource and explicit pipeline stages.");
            request.size = resolveBufferRangeSize("synchronizeBufferRanges", request.buffer, request.offset, request.size);
            if (request.size == 0)
            {
                continue;
            }
            if (requestCount != 0)
            {
                auto &previous = requests[requestCount - 1];
                if (previous.buffer == request.buffer && previous.offset == request.offset && previous.size == request.size)
                {
                    previous.requiredStageMask |= request.requiredStageMask;
                    previous.requiredAccessMask |= request.requiredAccessMask;
                    continue;
                }
            }
            requests[requestCount++] = request;
        }
        requests = requests.first(requestCount);

        eastl::vector<vk::BufferMemoryBarrier2> barriers;
        for (size_t firstRequest = 0; firstRequest < requests.size();)
        {
            auto &buffer = *requests[firstRequest].buffer;
            auto &ranges = bufferSummary(buffer);
            size_t requestEnd = firstRequest;
            while (requestEnd < requests.size() && requests[requestEnd].buffer == &buffer)
            {
                const auto &request = requests[requestEnd++];
                splitBufferRangeStates(ranges, request.offset);
                splitBufferRangeStates(ranges, request.offset + request.size);
                mDiagnostics.recordBufferPrepare();
            }
            for (auto &range : ranges)
            {
                VKAccessScope next;
                for (size_t index = firstRequest; index < requestEnd; ++index)
                {
                    const auto &request = requests[index];
                    if (request.offset >= range.offset + range.size)
                    {
                        break;
                    }
                    if (request.offset + request.size > range.offset)
                    {
                        next.stages |= request.requiredStageMask;
                        next.accesses |= request.requiredAccessMask;
                    }
                }
                vk::MemoryBarrier2 dependency = {};
                if (!next.stages || !advance(range.access, next, false, dependency))
                {
                    continue;
                }
                barriers.push_back(makeBufferBarrier(dependency, buffer.getNativeBuffer(), range.offset, range.size));
                mDiagnostics.recordBufferBarrier(!isReadOnlyAccess(dependency.srcAccessMask) || !isReadOnlyAccess(dependency.dstAccessMask));
            }
            mergeAdjacentBufferRangeStates(ranges, equalBufferAccess<BufferSummary>);
            firstRequest = requestEnd;
        }
        if (!barriers.empty())
        {
            mDiagnostics.recordBufferPipelineBarrierCall();
        }
        emitBarriers(cb, barriers, {});
    }

    void VKTaskDependencyResolver::synchronizeTextureViews(vk::CommandBuffer cb, eastl::vector<TextureSubresourceSyncRequest> requests)
    {
        if (requests.empty())
        {
            return;
        }
        eastl::sort(requests.begin(), requests.end(), [](const auto &left, const auto &right)
        {
            return reinterpret_cast<uintptr_t>(left.view->getTexture()) < reinterpret_cast<uintptr_t>(right.view->getTexture());
        });
        eastl::vector<ImageSubresourceAccess> cells;
        eastl::vector<vk::ImageMemoryBarrier2> barriers;
        for (size_t first = 0; first < requests.size();)
        {
            auto &texture = *requests[first].view->getTexture();
            auto &state = textureSummary(texture);
            cells.clear();
            size_t end = first;
            while (end < requests.size() && requests[end].view->getTexture() == &texture)
            {
                const auto &request = requests[end++];
                const auto &view = request.view->getDescriptor();
                const auto range = resolveTextureSubresourceRange(
                    &texture, view.aspect, view.baseMipLevel, view.mipLevelCount, view.baseArrayLayer, view.arrayLayerCount);
                mDiagnostics.recordTexturePrepare();
                forEachSubresource(texture, state.planeAspects, state.subresourceCountPerPlane, range, true,
                    [&](vk::ImageAspectFlagBits aspect, uint32_t mip, uint32_t layer, size_t idx)
                    {
                        cells.push_back({static_cast<uint32_t>(idx), {aspect, mip, 1, layer, 1}, request.layout, {request.stages, request.accesses}});
                    });
            }
            eastl::sort(cells.begin(), cells.end(), [](const auto &left, const auto &right)
            {
                return left.index != right.index ? left.index < right.index
                    : static_cast<uint32_t>(left.layout) < static_cast<uint32_t>(right.layout);
            });
            for (size_t index = 0; index < cells.size();)
            {
                auto use = cells[index++];
                while (index < cells.size() && cells[index].index == use.index)
                {
                    const auto &other = cells[index++];
                    GVM_REQUIRE(other.layout == use.layout,
                        "Vulkan texture subresource cannot be bound with conflicting layouts in the same pass or dispatch.");
                    use.access.stages |= other.access.stages;
                    use.access.accesses |= other.access.accesses;
                }
                auto &cell = state.subresources[use.index];
                mDiagnostics.recordTexturePrepareSubresource();
                vk::MemoryBarrier2 dependency{};
                if (!advanceImage(cell, use.layout, use.access, dependency))
                {
                    continue;
                }
                mDiagnostics.recordTextureBarrierSubresource(cell.layout != use.layout);
                appendImageBarrier(barriers, makeImageBarrier(dependency, texture.getNativeImage(), cell.layout, use.layout, use.range));
                cell.layout = use.layout;
            }
            first = end;
        }
        coalesceImageBarriers(barriers);
        mDiagnostics.recordTextureBarriers(barriers.size());
        emitBarriers(cb, {}, barriers);
    }

    void VKTaskDependencyResolver::synchronizeTextureSubresources(
        vk::CommandBuffer cb, VKTexture &texture, vk::ImageLayout layout, vk::PipelineStageFlags2 stages, vk::AccessFlags2 accesses,
        TextureAspectFlags aspect, uint32_t mip, uint32_t mipCount, uint32_t layer, uint32_t layerCount)
    {
        GVM_REQUIRE(texture.getNativeImage() && (static_cast<bool>(stages) || layout == vk::ImageLayout::ePresentSrcKHR || layout == vk::ImageLayout::eShaderReadOnlyOptimal),
            "Image access requires a live image and explicit pipeline stages.");
        auto &state = textureSummary(texture);
        mDiagnostics.recordTexturePrepare();
        const auto range = resolveTextureSubresourceRange(&texture, aspect, mip, mipCount, layer, layerCount);
        eastl::vector<vk::ImageMemoryBarrier2> barriers;
        forEachSubresource(texture, state.planeAspects, state.subresourceCountPerPlane, range, true,
            [&](vk::ImageAspectFlagBits aspectBit, uint32_t m, uint32_t l, size_t idx)
            {
                auto &cell = state.subresources[idx];
                mDiagnostics.recordTexturePrepareSubresource();
                vk::MemoryBarrier2 dependency = {};
                if (advanceImage(cell, layout, {stages, accesses}, dependency))
                {
                    mDiagnostics.recordTextureBarrierSubresource(cell.layout != layout);
                    appendImageBarrier(barriers, makeImageBarrier(dependency, texture.getNativeImage(), cell.layout, layout, {aspectBit, m, 1, l, 1}));
                    cell.layout = layout;
                }
            });
        coalesceImageBarriers(barriers);
        mDiagnostics.recordTextureBarriers(barriers.size());
        emitBarriers(cb, {}, barriers);
    }

    void VKTaskDependencyResolver::prepareSubmission(
        VKResourceStateDB &state, eastl::vector<vk::BufferMemoryBarrier2> &buffers, eastl::vector<vk::ImageMemoryBarrier2> &images) const
    {
        const uint32_t queueIndex = mQueue->getDeviceQueueIndex();
        vk::QueueFlags queueFlags = vk::QueueFlagBits::eGraphics | vk::QueueFlagBits::eCompute | vk::QueueFlagBits::eTransfer;
        if (const auto *device = mQueue->getDevice(); device != nullptr)
        {
            const auto &families = device->getCapabilities().getQueueFamilyProperties();
            if (mQueue->getQueueFamilyIndex() < families.size())
            {
                queueFlags = families[mQueue->getQueueFamilyIndex()].queueFlags;
            }
        }
        const vk::PipelineStageFlags2 supportedStages = supportedStageMaskForQueueFlags(queueFlags);
        const vk::AccessFlags2 supportedAccesses = supportedAccessMaskForQueueFlags(queueFlags);

        auto sanitizeIncoming = [&](const VKResourceAccessState &sharedAccess, const VKResourceQueueState &previous)
        {
            VKResourceAccessState incoming = sharedAccess;
            incoming.visibleReads = {};
            const bool foreignProducer = previous.lastExclusiveValue != 0 && previous.lastExclusiveQueueId != queueIndex;
            const bool hasLocalReads = queueIndex < MaxDeviceQueues && previous.lastReadValues[queueIndex] != 0;
            bool hasForeignReads = false;
            for (uint32_t q = 0; q < MaxDeviceQueues; ++q)
            {
                if (q != queueIndex && previous.lastReadValues[q] != 0)
                {
                    hasForeignReads = true;
                    break;
                }
            }
            const bool hostProducer = sharedAccess.hasProducer &&
                static_cast<bool>(sharedAccess.producer.stages & vk::PipelineStageFlagBits2::eHost);
            if (foreignProducer && !hostProducer)
            {
                incoming.producer = {};
                incoming.hasProducer = false;
                if (!hasLocalReads)
                {
                    incoming.current = {};
                    // Chain subsequent queue-local layout transitions onto the incoming timeline semaphore wait.
                    incoming.current.stages = vk::PipelineStageFlagBits2::eAllCommands & supportedStages;
                }
            }
            else if (hasForeignReads && !hasLocalReads && isReadOnlyAccess(incoming.current.accesses))
            {
                incoming.current = {};
                incoming.current.stages = vk::PipelineStageFlagBits2::eAllCommands & supportedStages;
            }
            incoming.producer.stages &= supportedStages;
            incoming.producer.accesses &= supportedAccesses;
            incoming.current.stages &= supportedStages;
            incoming.current.accesses &= supportedAccesses;
            incoming.initialized = incoming.hasProducer ||
                incoming.current.stages != vk::PipelineStageFlags2{} ||
                incoming.current.accesses != vk::AccessFlags2{};
            return incoming;
        };

        for (const auto &entry : mBuffers)
        {
            auto &buffer = *entry.first;
            const auto &local = entry.second;
            auto &ranges = state.editBuffer(buffer);
            for (const auto &range : local)
            {
                splitBufferRangeStates(ranges, range.offset);
                splitBufferRangeStates(ranges, range.offset + range.size);
            }
            size_t localIndex = 0;
            for (auto &range : ranges)
            {
                while (local[localIndex].offset + local[localIndex].size <= range.offset)
                {
                    ++localIndex;
                }
                const auto &summary = local[localIndex].access;
                if (!summary.exit.initialized)
                {
                    continue;
                }
                vk::MemoryBarrier2 dependency{};
                const auto previous = range.queueState;
                const bool transfer = state.prepareQueueAccess(range.queueState, summary.exit.hasProducer, false);
                if (transfer)
                {
                    range.access = {};
                }
                VKResourceAccessState incoming = transfer ? VKResourceAccessState{} : sanitizeIncoming(range.access, previous);
                if (resolveAccess(incoming, summary.entry, false, dependency) || transfer)
                {
                    vk::BufferMemoryBarrier2 barrier = makeBufferBarrier(dependency, buffer.getNativeBuffer(), range.offset, range.size);
                    if (transfer)
                    {
                        state.transferOwnership(barrier, buffer, previous);
                    }
                    buffers.push_back(barrier);
                }
                if (summary.exit.hasProducer)
                {
                    range.access = summary.exit;
                }
                else
                {
                    mergeReadOnlyExitState(range.access, summary.exit);
                }
                range.access.visibleReads = {};
            }
            mergeAdjacentBufferRangeStates(ranges, equalBufferAccess<VKResourceBufferState>);
        }

        for (const auto &entry : mTextures)
        {
            auto &texture = *entry.first;
            const auto &local = entry.second;
            auto &history = state.editTexture(texture);
            vk::PipelineStageFlags2 entryStages{};
            for (const auto &summary : local.subresources)
            {
                entryStages |= summary.entry.stages;
            }
            applyDirectPresentFirstUse(*mQueue, texture, history, entryStages);
            const auto range = resolveTextureSubresourceRange(&texture, TextureAspect::All, 0, 0, 0, 0);
            forEachSubresource(texture, local.planeAspects, local.subresourceCountPerPlane, range, false,
                [&](vk::ImageAspectFlagBits aspectBit, uint32_t mip, uint32_t layer, size_t index)
                {
                    const auto &summary = local.subresources[index];
                    if (!summary.exit.initialized)
                    {
                        return;
                    }
                    auto &cell = history.subresources[index];
                    vk::MemoryBarrier2 dependency{};
                    const bool exclusive = summary.exclusiveEntry && isReadOnlyAccess(summary.entry.accesses);
                    const bool layoutChange = cell.layout != summary.entryLayout;
                    const auto previous = cell.queueState;
                    const bool transfer = state.prepareQueueAccess(cell.queueState, layoutChange || summary.exit.hasProducer, false);
                    if (transfer)
                    {
                        cell.access = {};
                    }
                    VKResourceAccessState incoming = transfer ? VKResourceAccessState{} : sanitizeIncoming(cell.access, previous);
                    if (resolveAccess(incoming, summary.entry, layoutChange || exclusive, dependency) || transfer)
                    {
                        vk::ImageMemoryBarrier2 barrier = makeImageBarrier(
                            dependency, texture.getNativeImage(), cell.layout, summary.entryLayout, {aspectBit, mip, 1, layer, 1});
                        if (transfer)
                        {
                            state.transferOwnership(barrier, texture, previous);
                        }
                        appendImageBarrier(images, barrier);
                    }
                    if (summary.exit.hasProducer)
                    {
                        cell.access = summary.exit;
                    }
                    else if (layoutChange || exclusive)
                    {
                        cell.access = incoming;
                        cell.access.current.stages |= summary.exit.current.stages;
                        cell.access.current.accesses |= summary.exit.current.accesses;
                    }
                    else
                    {
                        mergeReadOnlyExitState(cell.access, summary.exit);
                    }
                    cell.access.visibleReads = {};
                    cell.layout = summary.layout;
                });
        }
        coalesceImageBarriers(images);
    }

    void VKTaskDependencyResolver::preparePresent(
        VKResourceStateDB &state, const VKTexture &texture, eastl::vector<vk::ImageMemoryBarrier2> &images) const
    {
        auto &history = state.editTexture(texture);
        applyDirectPresentFirstUse(*mQueue, texture, history, vk::PipelineStageFlagBits2::eColorAttachmentOutput);
        const auto range = resolveTextureSubresourceRange(&texture, TextureAspect::All, 0, 0, 0, 0);
        forEachSubresource(texture, history.planeAspects, history.subresourceCountPerPlane, range, false,
            [&](vk::ImageAspectFlagBits aspectBit, uint32_t mip, uint32_t layer, size_t index)
            {
                auto &cell = history.subresources[index];
                vk::MemoryBarrier2 dependency{};
                if (resolveAccess(cell.access, {}, cell.layout != vk::ImageLayout::ePresentSrcKHR, dependency))
                {
                    appendImageBarrier(images, makeImageBarrier(
                        dependency, texture.getNativeImage(), cell.layout, vk::ImageLayout::ePresentSrcKHR, {aspectBit, mip, 1, layer, 1}));
                    cell.layout = vk::ImageLayout::ePresentSrcKHR;
                }
            });
        coalesceImageBarriers(images);
    }

    void VKTaskDependencyResolver::finalize(vk::CommandBuffer cb)
    {
        eastl::vector<vk::BufferMemoryBarrier2> barriers;
        const VKAccessScope hostRead{vk::PipelineStageFlagBits2::eHost, vk::AccessFlagBits2::eHostRead};
        for (auto &entry : mBuffers)
        {
            auto *buffer = entry.first;
            if (!buffer->supportsCpuRead())
            {
                continue;
            }
            auto &ranges = entry.second;
            for (auto &range : ranges)
            {
                vk::MemoryBarrier2 dependency{};
                if (!range.access.exit.initialized || !advance(range.access, hostRead, false, dependency))
                {
                    continue;
                }
                barriers.push_back(makeBufferBarrier(dependency, buffer->getNativeBuffer(), range.offset, range.size));
                mDiagnostics.recordBufferBarrier(true);
            }
            mergeAdjacentBufferRangeStates(ranges, equalBufferAccess<BufferSummary>);
        }
        if (!barriers.empty())
        {
            mDiagnostics.recordBufferPipelineBarrierCall();
        }
        emitBarriers(cb, barriers, {});
        mDiagnostics.emitFinalize(*mQueue, mBuffers.size(), mTextures.size());
    }
} // namespace GVM::RHI::Vulkan
