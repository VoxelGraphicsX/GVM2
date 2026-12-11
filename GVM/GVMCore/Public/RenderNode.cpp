#include "RenderNode.hpp"
#include "../Private/GraphDevice.hpp"
#include "../Private/PassWeightProfiler.hpp"
#include "../Private/RenderSetViewData.hpp"
#include <GVMRHI/GVMAssert.hpp>
#include <GVMRHI/Private/GEnumUtils.hpp>
#include <GVMRHI/Private/MappedBufferScope.hpp>
#include <GVMRHI/Private/TextureCopyFootprint.hpp>
#include <EASTL/algorithm.h>
#include <EASTL/sort.h>
#include <EASTL/unordered_map.h>
#include <cstdio>
#include <limits>
#include <tuple>

namespace GVM::Core
{
    namespace
    {
        /** Heuristic cost increment per draw call beyond the first in one render pass. */
        constexpr uint32_t kExtraRenderDrawWeightStep = 2u;
        /** Caps draw-count weight overhead so large batches do not saturate scheduler weight alone. */
        constexpr uint32_t kMaxExtraRenderDrawWeight = 24u;
        /** Heuristic thread-count cutoffs (64x64 and 512x512) separating small, default, and heavy compute dispatches. */
        constexpr uint64_t kSmallComputeThreadThreshold = 64ull * 64ull;
        constexpr uint64_t kLargeComputeThreadThreshold = 512ull * 512ull;
        /** Minimum geometric reserve floor and doubling factor used before claiming shared execution pass budget. */
        constexpr size_t kInitialPassVectorCapacity = 4u;
        constexpr size_t kPassVectorGrowthFactor = 2u;
        /** Conservative texel sizes used when estimating copy volume for non-host-addressable depth/stencil formats. */
        constexpr uint64_t kStencil8BytesPerTexel = 1u;
        constexpr uint64_t kFallbackOpaqueTexelBytes = sizeof(uint32_t);
        /** Hardware and RHI fillBuffer contract requires 4-byte aligned offsets and sizes. */
        constexpr uint64_t kFillBufferAlignmentBytes = sizeof(uint32_t);
        /** Number of spatial axes (X, Y, Z) checked against queue image-transfer granularity. */
        constexpr uint32_t kTextureAxisCount = 3u;
        /** Formatting buffer for '#' + up to 10-digit decimal uint32_t ordinal + NUL terminator with margin. */
        constexpr size_t kComputeGroupSuffixCapacity = 24u;

        uint16_t estimateRenderWeight(uint32_t drawCount) noexcept
        {
            const uint32_t extra = drawCount > 1u
                ? eastl::min<uint32_t>((drawCount - 1u) * kExtraRenderDrawWeightStep, kMaxExtraRenderDrawWeight)
                : 0u;
            return static_cast<uint16_t>(Private::kDefaultPassWeight + extra);
        }

        template <class PassEncoder, class Fn>
        void recordPass(PassEncoder encoder, Fn &&fn)
        {
            fn(encoder);
            encoder->end();
        }

        RHI::ComputePassEncoder beginTimedComputePass(
            RHI::CommandEncoder &encoder, const eastl::string &label, const RHI::PassTimestampWrites *timestamps)
        {
            RHI::ComputePassDescriptor desc = {.label = label};
            if (timestamps != nullptr)
            {
                desc.timestampWrites = *timestamps;
            }
            return encoder->beginComputePass(desc);
        }

        RHI::RenderPassEncoder beginTimedRenderPass(
            RHI::CommandEncoder &encoder,
            const RHI::RenderPassDescriptor &descriptor,
            const RHI::PassTimestampWrites *timestamps,
            bool explicitTimestamps)
        {
            if (timestamps != nullptr && !explicitTimestamps)
            {
                RHI::RenderPassDescriptor timedDescriptor = descriptor;
                timedDescriptor.timestampWrites = *timestamps;
                return encoder->beginRenderPass(timedDescriptor);
            }
            return encoder->beginRenderPass(descriptor);
        }

        /** Assigns profiling label and FNV key to pass when profileLabel is non-empty. */
        void assignProfileMetadata(Private::GraphPass &pass, eastl::string profileLabel)
        {
            if (profileLabel.empty())
            {
                return;
            }
            pass.profileLabel = eastl::move(profileLabel);
            pass.profileKey = Private::PassWeightProfiler::hashProfileKey(pass.kind, pass.profileLabel);
        }

        /** Inserts view into dst by pointer identity when absent; returns true if newly inserted. */
        bool appendUniqueRenderSetView(
            eastl::vector<eastl::shared_ptr<const Private::RenderSetViewData>> &dst,
            const eastl::shared_ptr<const Private::RenderSetViewData> &view)
        {
            if (view == nullptr)
            {
                return false;
            }
            for (const auto &existing : dst)
            {
                if (existing.get() == view.get())
                {
                    return false;
                }
            }
            dst.push_back(view);
            return true;
        }

        /** Appends src resource accesses and deduplicated RenderSetViewData pointers into dst. */
        void mergePassUsage(Private::PassResourceUsage &dst, const Private::PassResourceUsage &src)
        {
            dst.complete = dst.complete && src.complete;
            dst.accesses.insert(dst.accesses.end(), src.accesses.begin(), src.accesses.end());
            for (const auto &view : src.renderSetViews)
            {
                (void)appendUniqueRenderSetView(dst.renderSetViews, view);
            }
        }

        /// Expands deduplicated RenderSetViewData snapshots into usage.accesses once at pass finalization.
        void expandRenderSetViewAccesses(Private::PassResourceUsage &usage)
        {
            if (usage.renderSetViews.empty())
            {
                return;
            }
            size_t extraCount = 0u;
            for (const auto &view : usage.renderSetViews)
            {
                if (view != nullptr)
                {
                    extraCount += view->cachedReadAccesses.size();
                }
            }
            usage.accesses.reserve(usage.accesses.size() + extraCount);
            for (const auto &view : usage.renderSetViews)
            {
                if (view != nullptr)
                {
                    usage.accesses.insert(
                        usage.accesses.end(),
                        view->cachedReadAccesses.begin(),
                        view->cachedReadAccesses.end());
                }
            }
            usage.renderSetViews.clear();
        }

        /// Deduplicates pass resource accesses in place while merging read+write flags on identical resource ranges.
        void deduplicatePassAccesses(eastl::vector<Private::PassResourceAccess> &accesses)
        {
            if (accesses.size() <= 1u)
            {
                return;
            }
            auto accessKey = [](const Private::PassResourceAccess &a) noexcept
            {
                return std::tuple(
                    a.resource, a.isTexture, a.offset, a.size,
                    a.baseMipLevel, a.mipLevelCount, a.baseArrayLayer, a.arrayLayerCount,
                    static_cast<uint32_t>(a.aspect));
            };
            eastl::sort(accesses.begin(), accesses.end(),
                [&](const auto &lhs, const auto &rhs) noexcept { return accessKey(lhs) < accessKey(rhs); });
            size_t writeIndex = 0u;
            for (size_t readIndex = 1u; readIndex < accesses.size(); ++readIndex)
            {
                if (accessKey(accesses[writeIndex]) == accessKey(accesses[readIndex]))
                {
                    accesses[writeIndex].writes = accesses[writeIndex].writes || accesses[readIndex].writes;
                }
                else
                {
                    ++writeIndex;
                    if (writeIndex != readIndex)
                    {
                        accesses[writeIndex] = accesses[readIndex];
                    }
                }
            }
            accesses.resize(writeIndex + 1u);
        }

        RHI::Extent3D fullSubresourceExtent(const RHI::TextureImpl &texture, uint32_t mipLevel) noexcept
        {
            const auto dimension = texture.getDimension();
            return {
                .width = eastl::max(1u, texture.getWidth() >> mipLevel),
                .height = dimension == RHI::TextureDimension::e1D ? 1u : eastl::max(1u, texture.getHeight() >> mipLevel),
                .depth = dimension == RHI::TextureDimension::e3D ? eastl::max(1u, texture.getDepth() >> mipLevel) : 1u,
            };
        }

        /// Captures mip-adjusted spatial limits and 3D-vs-layer semantics for one texture transfer endpoint.
        struct ResolvedTextureCopyBounds
        {
            uint32_t mipWidth = 0;
            uint32_t mipHeight = 0;
            uint32_t depthLimit = 0;
            bool is3D = false;
        };

        /// Validates a texture transfer endpoint and returns the copyable bounds at its mip level.
        ResolvedTextureCopyBounds resolveTextureCopyBounds(const char *, const RHI::ImageCopyTexture &endpoint)
        {
            GVM_REQUIRE(!endpoint.texture.isNull(), "RenderNode texture transfer requires a live texture.");
            GVM_REQUIRE(endpoint.mipLevel < endpoint.texture->getMipLevelCount(), "RenderNode texture transfer mip level exceeds mip count.");
            const auto extent = fullSubresourceExtent(*endpoint.texture, endpoint.mipLevel);
            const bool is3D = endpoint.texture->getDimension() == RHI::TextureDimension::e3D;
            const uint32_t depthLimit = is3D ? extent.depth : endpoint.texture->getArrayLayerCount();
            GVM_REQUIRE(endpoint.origin.x <= extent.width && endpoint.origin.y <= extent.height && endpoint.origin.z <= depthLimit,
                "RenderNode texture transfer origin exceeds subresource bounds.");
            return {.mipWidth = extent.width, .mipHeight = extent.height, .depthLimit = depthLimit, .is3D = is3D};
        }

        bool isZeroExtent(const RHI::Extent3D &extent) noexcept
        {
            return extent.width == 0u && extent.height == 0u && extent.depth == 0u;
        }

        bool hasEmptyExtentAxis(const RHI::Extent3D &extent) noexcept
        {
            return extent.width == 0u || extent.height == 0u || extent.depth == 0u;
        }

        bool exceedsExtent(const RHI::Extent3D &extent, const RHI::Extent3D &limit) noexcept
        {
            return extent.width > limit.width || extent.height > limit.height || extent.depth > limit.depth;
        }

        /// Resolves default zero copy extents to remaining subresource bounds and validates explicit extents.
        RHI::Extent3D resolveTextureCopyExtent(
            const char *,
            const RHI::ImageCopyTexture &endpoint,
            const ResolvedTextureCopyBounds &bounds,
            const RHI::Extent3D &requested)
        {
            const RHI::Extent3D remaining = {
                .width = bounds.mipWidth - endpoint.origin.x,
                .height = bounds.mipHeight - endpoint.origin.y,
                .depth = bounds.depthLimit - endpoint.origin.z,
            };
            const RHI::Extent3D resolved = isZeroExtent(requested) ? remaining : requested;
            GVM_REQUIRE(!hasEmptyExtentAxis(resolved), "RenderNode texture transfer requires a non-empty copy extent.");
            GVM_REQUIRE(!exceedsExtent(resolved, remaining), "RenderNode texture transfer extent exceeds subresource bounds.");
            return resolved;
        }

        void validateTextureSubresourceArrayLayer(
            const char *,
            const RHI::TextureImpl &texture,
            uint32_t arrayLayer,
            bool rejectNonZero3DLayerAsInvalidArg)
        {
            const bool is3D = texture.getDimension() == RHI::TextureDimension::e3D;
            if (is3D && rejectNonZero3DLayerAsInvalidArg)
            {
                GVM_REQUIRE(arrayLayer == 0u, "RenderNode 3D textures do not have array layers beyond index zero.");
                return;
            }
            GVM_REQUIRE(arrayLayer < texture.getArrayLayerCount(), "RenderNode array layer exceeds texture layer count.");
        }

        RHI::ImageCopyTexture makeSubresourceCopy(
            const char *context,
            RHI::Texture texture,
            uint32_t mipLevel,
            uint32_t arrayLayer,
            bool rejectNonZero3DLayerAsInvalidArg,
            RHI::Extent3D &outExtent)
        {
            GVM_REQUIRE(!texture.isNull(), "RenderNode texture transfer requires a live texture.");
            GVM_REQUIRE(mipLevel < texture->getMipLevelCount(), "RenderNode mip level exceeds texture mip count.");
            validateTextureSubresourceArrayLayer(context, *texture, arrayLayer, rejectNonZero3DLayerAsInvalidArg);
            const bool is3D = texture->getDimension() == RHI::TextureDimension::e3D;
            outExtent = fullSubresourceExtent(*texture, mipLevel);
            return {
                .texture = eastl::move(texture),
                .mipLevel = mipLevel,
                .origin = {.x = 0u, .y = 0u, .z = is3D ? 0u : arrayLayer},
            };
        }

        /// Estimates transfer byte volume for GPU texture-to-texture scheduling without requiring a host-addressable block size.
        uint64_t estimateTextureCopyBytes(RHI::TextureFormat format, const RHI::Extent3D &extent) noexcept
        {
            const uint64_t blockWidth = eastl::max<uint64_t>(1u, RHI::Private::getTextureBlockWidth(format));
            const uint64_t blockHeight = eastl::max<uint64_t>(1u, RHI::Private::getTextureBlockHeight(format));
            const uint64_t blocksX = (static_cast<uint64_t>(extent.width) + blockWidth - 1u) / blockWidth;
            const uint64_t blocksY = (static_cast<uint64_t>(extent.height) + blockHeight - 1u) / blockHeight;
            uint64_t bytesPerBlock = RHI::Private::tryGetTextureBytesPerBlock(format);
            if (bytesPerBlock == 0u)
            {
                bytesPerBlock = format == RHI::TextureFormat::Stencil8 ? kStencil8BytesPerTexel : kFallbackOpaqueTexelBytes;
            }
            const uint64_t blockCount = blocksX * blocksY * static_cast<uint64_t>(extent.depth);
            return blockCount > ~uint64_t(0) / bytesPerBlock ? ~uint64_t(0) : blockCount * bytesPerBlock;
        }

        bool satisfiesAxisTransferGranularity(
            uint64_t origin,
            uint64_t size,
            uint64_t mipSize,
            uint64_t alignment) noexcept
        {
            if (alignment == 0u)
            {
                return origin == 0u && size == mipSize;
            }
            if (origin % alignment != 0u)
            {
                return false;
            }
            return size % alignment == 0u || origin + size == mipSize;
        }

        /// Returns true when the texture copy region satisfies the supplied queue image transfer granularity.
        bool satisfiesQueueTransferGranularity(
            const RHI::ImageCopyTexture &copy,
            const ResolvedTextureCopyBounds &bounds,
            const RHI::Extent3D &resolvedExtent,
            const RHI::Extent3D &granularity) noexcept
        {
            const RHI::TextureFormat format = copy.texture->getFormat();
            const bool is1D = copy.texture->getDimension() == RHI::TextureDimension::e1D;
            const uint64_t alignment[kTextureAxisCount] = {
                static_cast<uint64_t>(granularity.width) * RHI::Private::getTextureBlockWidth(format),
                static_cast<uint64_t>(granularity.height) * RHI::Private::getTextureBlockHeight(format),
                static_cast<uint64_t>(granularity.depth),
            };
            const uint64_t origin[kTextureAxisCount] = {copy.origin.x, is1D ? 0u : copy.origin.y, bounds.is3D ? copy.origin.z : 0u};
            const uint64_t size[kTextureAxisCount] = {resolvedExtent.width, is1D ? 1u : resolvedExtent.height, bounds.is3D ? resolvedExtent.depth : 1u};
            const uint64_t mipSize[kTextureAxisCount] = {bounds.mipWidth, bounds.mipHeight, bounds.is3D ? bounds.depthLimit : 1u};
            for (uint32_t axis = 0u; axis < kTextureAxisCount; ++axis)
            {
                if (!satisfiesAxisTransferGranularity(origin[axis], size[axis], mipSize[axis], alignment[axis]))
                {
                    return false;
                }
            }
            return true;
        }

        bool textureTransferRequiresMainQueue(
            Private::GraphDevice &device,
            const RHI::ImageCopyTexture &endpoint,
            const ResolvedTextureCopyBounds &bounds,
            const RHI::Extent3D &resolvedExtent)
        {
            const uint32_t transferQueue = device.candidates().transfer;
            if (transferQueue == 0u)
            {
                return false;
            }
            const RHI::Extent3D granularity = device.queue(transferQueue)->getImageTransferGranularity();
            return RHI::Private::isDepthStencilFormat(endpoint.texture->getFormat()) ||
                !satisfiesQueueTransferGranularity(endpoint, bounds, resolvedExtent, granularity);
        }

        Private::PassResourceAccess makeTextureTransferAccess(
            const RHI::ImageCopyTexture &endpoint,
            const ResolvedTextureCopyBounds &bounds,
            const RHI::Extent3D &resolvedExtent,
            bool writes)
        {
            const uint32_t baseLayer = bounds.is3D ? 0u : endpoint.origin.z;
            const uint32_t layerCount = bounds.is3D ? 1u : resolvedExtent.depth;
            return Private::PassResourceAccess::textureRange(
                endpoint.texture.get(), writes, endpoint.mipLevel, 1u, baseLayer, layerCount, endpoint.aspect);
        }

        /// Returns true when a pass descriptor already carries caller-specified timestamp query writes.
        bool hasCallerTimestampWrites(const RHI::PassTimestampWrites &writes) noexcept
        {
            return writes.querySet != nullptr ||
                RHI::isTimestampQueryIndexEnabled(writes.beginningOfPassWriteIndex) ||
                RHI::isTimestampQueryIndexEnabled(writes.endOfPassWriteIndex);
        }

        Private::GraphPass makeNoopSyncPass()
        {
            Private::GraphPass pass;
            pass.kind = Private::GraphPassKind::Transfer;
            pass.weight = Private::kMinPassWeight;
            pass.resources.complete = true;
            pass.record = [](RHI::CommandEncoder, const RHI::PassTimestampWrites *) {};
            return pass;
        }

        template <class Fn>
        Private::GraphPass makeBlitPass(
            const char *label,
            uint64_t estimatedBytes,
            bool requiresMainQueue,
            eastl::vector<Private::PassResourceAccess> accesses,
            Fn &&encodeBlit)
        {
            Private::GraphPass pass;
            pass.kind = Private::GraphPassKind::Transfer;
            pass.weight = Private::estimateTransferPassWeight(estimatedBytes);
            pass.requiresMainQueue = requiresMainQueue;
            pass.resources = {eastl::move(accesses), true};
            pass.record = [label, encodeBlit = eastl::forward<Fn>(encodeBlit)](
                              RHI::CommandEncoder encoder, const RHI::PassTimestampWrites *)
            {
                recordPass(encoder->beginBlitPass({.label = label}), encodeBlit);
            };
            return pass;
        }

        struct GroupResourceEntry
        {
            eastl::vector<Private::PassResourceAccess> writes;
            eastl::vector<Private::PassResourceAccess> reads;
        };

        bool hasAccessConflict(
            const eastl::vector<Private::PassResourceAccess> &priorAccesses,
            const Private::PassResourceAccess &incoming) noexcept
        {
            for (const auto &prior : priorAccesses)
            {
                if (incoming.conflicts(prior))
                {
                    return true;
                }
            }
            return false;
        }

        bool isAccessCovered(
            const eastl::vector<Private::PassResourceAccess> &priorAccesses,
            const Private::PassResourceAccess &incoming) noexcept
        {
            for (const auto &prior : priorAccesses)
            {
                if (prior.coversRange(incoming))
                {
                    return true;
                }
            }
            return false;
        }

        struct FusedComputeGroup
        {
            eastl::vector<ComputePassTaskDescriptor> tasks;
            Private::PassResourceUsage resources;
            eastl::unordered_map<const void *, GroupResourceEntry> index;
            uint16_t weight = 0u;
            bool hasAnyWrites = false;

            bool hasWriteConflictWithAccess(const Private::PassResourceAccess &access) const noexcept
            {
                if (access.resource == nullptr)
                {
                    return false;
                }
                const auto it = index.find(access.resource);
                if (it == index.end())
                {
                    return false;
                }
                return hasAccessConflict(it->second.writes, access);
            }

            bool hasHazardWith(const Private::PassResourceUsage &incoming) const noexcept
            {
                for (const auto &access : incoming.accesses)
                {
                    if (access.resource == nullptr)
                    {
                        continue;
                    }
                    const auto it = index.find(access.resource);
                    if (it == index.end())
                    {
                        continue;
                    }
                    if (hasAccessConflict(it->second.writes, access))
                    {
                        return true;
                    }
                    if (access.writes && hasAccessConflict(it->second.reads, access))
                    {
                        return true;
                    }
                }
                if (hasAnyWrites)
                {
                    for (const auto &view : incoming.renderSetViews)
                    {
                        if (view == nullptr)
                        {
                            continue;
                        }
                        for (const auto &access : view->cachedReadAccesses)
                        {
                            if (hasWriteConflictWithAccess(access))
                            {
                                return true;
                            }
                        }
                    }
                }
                return false;
            }

            void indexReadAccessOnly(const Private::PassResourceAccess &access)
            {
                if (access.resource == nullptr)
                {
                    return;
                }
                auto &entry = index[access.resource];
                if (!isAccessCovered(entry.writes, access) && !isAccessCovered(entry.reads, access))
                {
                    entry.reads.push_back(access);
                }
            }

            void mergeAccess(const Private::PassResourceAccess &access)
            {
                if (access.resource == nullptr)
                {
                    resources.accesses.push_back(access);
                    return;
                }
                auto &entry = index[access.resource];
                if (isAccessCovered(entry.writes, access))
                {
                    return;
                }
                if (access.writes)
                {
                    hasAnyWrites = true;
                    entry.writes.push_back(access);
                    resources.accesses.push_back(access);
                    return;
                }
                if (!isAccessCovered(entry.reads, access))
                {
                    entry.reads.push_back(access);
                    resources.accesses.push_back(access);
                }
            }

            void mergeAccesses(const Private::PassResourceUsage &incoming)
            {
                for (const auto &access : incoming.accesses)
                {
                    mergeAccess(access);
                }
                for (const auto &view : incoming.renderSetViews)
                {
                    if (appendUniqueRenderSetView(resources.renderSetViews, view))
                    {
                        for (const auto &access : view->cachedReadAccesses)
                        {
                            indexReadAccessOnly(access);
                        }
                    }
                }
            }
        };

        bool validateComputeTasks(const eastl::vector<ComputePassTaskDescriptor> &tasks)
        {
            bool allComplete = true;
            for (const auto &task : tasks)
            {
                GVM_REQUIRE(static_cast<bool>(task.dispatchFn), "Compute pass contains an empty dispatch.");
                allComplete = allComplete && task.resources.complete;
                for (const auto &access : task.resources.accesses)
                {
                    allComplete = allComplete && access.resource != nullptr;
                }
                for (const auto &view : task.resources.renderSetViews)
                {
                    allComplete = allComplete && (view == nullptr || view->cachedReadAccessesComplete);
                }
            }
            return allComplete;
        }

        bool canFuseTaskWithLastGroup(
            const eastl::vector<FusedComputeGroup> &groups,
            const Private::PassResourceUsage &incoming) noexcept
        {
            if (groups.empty() || !groups.back().hasHazardWith(incoming))
            {
                return false;
            }
            for (size_t earlier = 0u; earlier + 1u < groups.size(); ++earlier)
            {
                if (groups[earlier].hasHazardWith(incoming))
                {
                    return false;
                }
            }
            return true;
        }

        eastl::vector<FusedComputeGroup> buildFusedComputeGroups(eastl::vector<ComputePassTaskDescriptor> &tasks)
        {
            eastl::vector<FusedComputeGroup> groups;
            groups.reserve(tasks.size());
            for (auto &task : tasks)
            {
                const uint16_t taskWeight = eastl::max<uint16_t>(Private::kMinPassWeight, task.weight);
                if (canFuseTaskWithLastGroup(groups, task.resources))
                {
                    auto &back = groups.back();
                    back.mergeAccesses(task.resources);
                    back.weight = static_cast<uint16_t>(
                        eastl::min<uint32_t>(Private::kMaxPassWeight, uint32_t(back.weight) + taskWeight));
                    back.tasks.push_back(eastl::move(task));
                }
                else
                {
                    FusedComputeGroup nextGroup;
                    nextGroup.resources.complete = true;
                    nextGroup.mergeAccesses(task.resources);
                    nextGroup.weight = taskWeight;
                    nextGroup.tasks.push_back(eastl::move(task));
                    groups.push_back(eastl::move(nextGroup));
                }
            }
            return groups;
        }

        eastl::string formatComputeGroupProfileLabel(
            const eastl::string &label,
            uint32_t groupOrdinal,
            uint32_t totalGroups)
        {
            if (totalGroups <= 1u)
            {
                return label;
            }
            char suffix[kComputeGroupSuffixCapacity]{};
            std::snprintf(suffix, sizeof(suffix), "#%u", groupOrdinal);
            return label + suffix;
        }

        void validateSwapchainRenderInputs(
            const RHI::SwapchainQueryResult &swapchainResult,
            const RHI::Texture &sourceTexture,
            const eastl::vector<RenderPassTaskDescriptor> &tasks)
        {
            GVM_REQUIRE(swapchainResult.status == RHI::SwapchainNextTextureQueryStatus::Success && !swapchainResult.texture.isNull(),
                "RenderNode::renderToSwapchain requires a successful SwapchainQueryResult with a valid swapchain texture.");
            GVM_REQUIRE(!sourceTexture.isNull(), "RenderNode::renderToSwapchain requires a valid source texture.");
            Private::validateOrdinaryRenderPassTaskRange(tasks, "RenderNode::renderToSwapchain");
        }

        void copyTextureUploadPayload(
            const RHI::Buffer &staging,
            const uint8_t *sourceBytes,
            const RHI::Private::TextureCopyFootprint &footprint,
            const RHI::Extent3D &resolvedExtent,
            uint64_t tightSliceBytes,
            uint64_t stagingBytes)
        {
            if (footprint.bytesPerRow == footprint.tightRowBytes && footprint.rowsPerImage == footprint.blocksY)
            {
                Private::writeMappedBuffer(staging, sourceBytes, stagingBytes);
                return;
            }
            RHI::Private::MappedBufferScope mappedBuffer(staging);
            auto *mapped = static_cast<uint8_t *>(mappedBuffer.getMappedRange(0, stagingBytes));
            GVM_REQUIRE(mapped != nullptr, "RenderNode::writeTexture failed to map staging buffer.");
            for (uint32_t slice = 0u; slice < resolvedExtent.depth; ++slice)
            {
                const uint8_t *sliceSource = sourceBytes + slice * footprint.bytesPerImage;
                uint8_t *sliceDst = mapped + slice * tightSliceBytes;
                for (uint32_t row = 0u; row < footprint.blocksY; ++row)
                {
                    std::memcpy(
                        sliceDst + row * footprint.tightRowBytes,
                        sliceSource + row * footprint.bytesPerRow,
                        footprint.tightRowBytes);
                }
            }
        }

        struct MergedBlitTasks
        {
            Private::PassResourceUsage resources;
            uint16_t weight = 0u;
            bool requiresMainQueue = false;
            bool requiresComputeCapableQueue = false;
        };

        MergedBlitTasks mergeBlitTaskMetadata(const eastl::vector<BlitPassTaskDescriptor> &tasks)
        {
            MergedBlitTasks merged;
            merged.resources.complete = true;
            uint32_t totalWeight = 0u;
            for (const auto &task : tasks)
            {
                GVM_REQUIRE(static_cast<bool>(task.blitFn), "Blit pass contains an empty task.");
                mergePassUsage(merged.resources, task.resources);
                totalWeight += task.weight > 0u ? task.weight : Private::kDefaultPassWeight;
                merged.requiresMainQueue = merged.requiresMainQueue || task.requiresMainQueue;
                merged.requiresComputeCapableQueue = merged.requiresComputeCapableQueue || task.requiresComputeCapableQueue;
            }
            merged.weight = static_cast<uint16_t>(eastl::min<uint32_t>(totalWeight, Private::kMaxPassWeight));
            return merged;
        }
    } // namespace

    TextureReadbackDescriptor::TextureReadbackDescriptor(RHI::Texture texture)
        : source{.texture = eastl::move(texture)}
    {
    }

    TextureReadbackDescriptor::TextureReadbackDescriptor(RHI::ImageCopyTexture copySource, RHI::Extent3D extent)
        : source(eastl::move(copySource))
        , readSize(extent)
    {
    }

    RenderNode::RenderNode(eastl::shared_ptr<Private::GraphDevice> device, uint32_t maximumPasses,
        std::atomic<uint32_t> *sharedPassCount)
        : mDevice(eastl::move(device)), mMaximumPasses(maximumPasses), mSharedPassCount(sharedPassCount)
    {
        GVM_REQUIRE(static_cast<bool>(mDevice), "A RenderNode requires a TaskRuntime constructed with a device.");
    }

    RHI::DeviceImpl &RenderNode::nativeDevice() const
    {
        return mDevice->device();
    }

    uint16_t RenderNode::estimateComputeWeight(uint64_t x, uint64_t y, uint64_t z) noexcept
    {
        if (x == 0ull || y == 0ull || z == 0ull)
        {
            return Private::kSmallTransferPassWeight;
        }
        constexpr uint64_t kMax = std::numeric_limits<uint64_t>::max();
        const uint64_t xy = x > kMax / y ? kMax : x * y;
        const uint64_t threads = xy > kMax / z ? kMax : xy * z;
        if (threads < kSmallComputeThreadThreshold)
        {
            return Private::kSmallTransferPassWeight;
        }
        return threads <= kLargeComputeThreadThreshold ? Private::kDefaultPassWeight : Private::kLargeTransferPassWeight;
    }

    Private::RenderNodeFragment RenderNode::finish()
    {
        if (mHasUnattachedExternalWaits)
        {
            Private::GraphPass waitPass = makeNoopSyncPass();
            for (uint32_t priorIndex = 0u; priorIndex < static_cast<uint32_t>(mFragment.passes.size()); ++priorIndex)
            {
                waitPass.controlPredecessors.push_back(priorIndex);
            }
            append(eastl::move(waitPass));
        }
        mFragment.externalWaits = mPendingExternalWaits;
        return eastl::move(mFragment);
    }

    void RenderNode::checkPassBudgetBeforeAppend() const
    {
        if (mSharedPassCount != nullptr)
        {
            GVM_REQUIRE(mSharedPassCount->load(std::memory_order_relaxed) < mMaximumPasses,
                "GPU graph exceeds the execution pass budget.");
            return;
        }
        GVM_REQUIRE(mFragment.passes.size() < mMaximumPasses, "RenderNode exceeds the runtime pass budget.");
    }

    void RenderNode::attachPendingExternalWaits(Private::GraphPass &pass)
    {
        if (mPendingExternalWaits.empty())
        {
            return;
        }
        for (const auto &wait : mPendingExternalWaits)
        {
            if (eastl::find(pass.externalWaits.begin(), pass.externalWaits.end(), wait) == pass.externalWaits.end())
            {
                pass.externalWaits.push_back(wait);
            }
        }
        mHasUnattachedExternalWaits = false;
    }

    void RenderNode::claimSharedPassBudget()
    {
        if (mSharedPassCount == nullptr)
        {
            return;
        }
        uint32_t current = mSharedPassCount->load(std::memory_order_relaxed);
        for (;;)
        {
            GVM_REQUIRE(current < mMaximumPasses, "GPU graph exceeds the execution pass budget.");
            if (mSharedPassCount->compare_exchange_weak(current, current + 1u, std::memory_order_relaxed))
            {
                break;
            }
        }
    }

    void RenderNode::append(Private::GraphPass pass)
    {
        checkPassBudgetBeforeAppend();
        expandRenderSetViewAccesses(pass.resources);
        deduplicatePassAccesses(pass.resources.accesses);
        if (pass.resources.complete)
        {
            for (const auto &access : pass.resources.accesses)
            {
                if (access.resource == nullptr)
                {
                    pass.resources.complete = false;
                    break;
                }
            }
        }
        attachPendingExternalWaits(pass);
        // Pre-grow geometrically when full before atomically claiming budget so push_back cannot reallocate.
        if (mFragment.passes.size() == mFragment.passes.capacity())
        {
            mFragment.passes.reserve(eastl::max<size_t>(
                kInitialPassVectorCapacity, mFragment.passes.capacity() * kPassVectorGrowthFactor));
        }
        claimSharedPassBudget();
        mFragment.passes.push_back(eastl::move(pass));
    }

    namespace Private
    {
        void writeMappedBuffer(const RHI::Buffer &buffer, const void *data, uint64_t size)
        {
            RHI::Private::MappedBufferScope mappedBuffer(buffer);
            void *mapped = mappedBuffer.getMappedRange(0, size);
            GVM_REQUIRE(mapped != nullptr, "Graph buffer upload failed to obtain mapped pointer.");
            std::memcpy(mapped, data, static_cast<size_t>(size));
        }

        void readMappedBuffer(const RHI::Buffer &buffer, uint64_t offset, void *destination, uint64_t size)
        {
            RHI::Private::MappedBufferScope mappedBuffer(buffer);
            const void *mapped = mappedBuffer.getConstMappedRange(offset, size);
            GVM_REQUIRE(mapped != nullptr, "Graph buffer readback failed to obtain mapped pointer.");
            std::memcpy(destination, mapped, static_cast<size_t>(size));
        }
    } // namespace Private

    RHI::Buffer RenderNode::createBuffer(const RHI::BufferDescriptor &descriptor)
    {
        GVM_REQUIRE(descriptor.size != 0u, "Graph buffer allocations must be nonempty.");
        return mDevice->device().createBuffer(descriptor);
    }

    RHI::Texture RenderNode::createTexture(const RHI::TextureDescriptor &descriptor)
    {
        return mDevice->device().createTexture(descriptor);
    }

    RHI::TextureView RenderNode::view(RHI::Texture texture)
    {
        GVM_REQUIRE(!texture.isNull(), "Graph texture view requires a live texture.");
        return texture->createView();
    }

    RHI::TextureView RenderNode::view(RHI::Texture texture, const RHI::TextureViewDescriptor &descriptor)
    {
        GVM_REQUIRE(!texture.isNull(), "Graph texture view requires a live texture.");
        return texture->createView(descriptor);
    }

    RHI::TextureView RenderNode::view(RHI::Texture texture, uint32_t baseMipLevel, uint32_t mipLevelCount,
        uint32_t baseArrayLayer, uint32_t arrayLayerCount)
    {
        RHI::TextureViewDescriptor descriptor = {};
        descriptor.baseMipLevel = baseMipLevel;
        descriptor.mipLevelCount = mipLevelCount;
        descriptor.baseArrayLayer = baseArrayLayer;
        descriptor.arrayLayerCount = arrayLayerCount;
        return view(eastl::move(texture), descriptor);
    }

    RenderPassTaskDescriptor RenderNode::setVertexBuffer(RHI::BufferRange buffer, uint32_t slot)
    {
        buffer = RHI::BufferRange(buffer.buffer, buffer.offset, buffer.size);
        GVM_REQUIRE(!buffer.buffer.isNull() && buffer.size != 0u,
            "RenderNode::setVertexBuffer requires a live non-empty vertex buffer range.");
        RenderPassTaskDescriptor task;
        task.resources = {{Private::PassResourceAccess::buffer(buffer, false)}, true};
        task.drawFn = [buffer = eastl::move(buffer), slot](RHI::RenderPassEncoder render)
        {
            render->setVertexBuffer(buffer, slot);
        };
        return task;
    }

    void RenderNode::waitFor(RHI::Submission submission)
    {
        GVM_REQUIRE(submission.isValid(), "RenderNode::waitFor requires a valid Submission.");
        if (eastl::find(mPendingExternalWaits.begin(), mPendingExternalWaits.end(), submission) == mPendingExternalWaits.end())
        {
            mPendingExternalWaits.push_back(eastl::move(submission));
        }
        mHasUnattachedExternalWaits = true;
    }

    void RenderNode::emitComputePassGroup(
        const eastl::string &label,
        eastl::vector<ComputePassTaskDescriptor> groupTasks,
        Private::PassResourceUsage groupResources,
        uint16_t groupWeight,
        uint32_t groupOrdinal,
        uint32_t totalGroups)
    {
        Private::GraphPass pass;
        pass.kind = Private::GraphPassKind::Compute;
        pass.weight = groupWeight;
        pass.resources = eastl::move(groupResources);
        if (!label.empty())
        {
            assignProfileMetadata(pass, formatComputeGroupProfileLabel(label, groupOrdinal, totalGroups));
        }
        pass.record = [label, groupTasks = eastl::move(groupTasks)](
                          RHI::CommandEncoder encoder, const RHI::PassTimestampWrites *timestamps)
        {
            recordPass(beginTimedComputePass(encoder, label, timestamps), [&](const RHI::ComputePassEncoder &compute)
            {
                for (const auto &task : groupTasks)
                {
                    task.dispatchFn(compute);
                }
            });
        };
        append(eastl::move(pass));
    }

    void RenderNode::computePass(const eastl::string &label, eastl::vector<ComputePassTaskDescriptor> tasks)
    {
        if (tasks.empty())
        {
            return;
        }
        const bool allComplete = validateComputeTasks(tasks);
        if (allComplete && tasks.size() > 1u)
        {
            eastl::vector<FusedComputeGroup> groups = buildFusedComputeGroups(tasks);
            const uint32_t totalGroups = static_cast<uint32_t>(groups.size());
            for (uint32_t idx = 0u; idx < totalGroups; ++idx)
            {
                emitComputePassGroup(
                    label, eastl::move(groups[idx].tasks), eastl::move(groups[idx].resources), groups[idx].weight, idx, totalGroups);
            }
            return;
        }
        Private::PassResourceUsage combinedResources;
        combinedResources.complete = true;
        uint32_t totalWeight = 0u;
        for (const auto &task : tasks)
        {
            mergePassUsage(combinedResources, task.resources);
            totalWeight = eastl::min<uint32_t>(
                Private::kMaxPassWeight, totalWeight + eastl::max<uint16_t>(Private::kMinPassWeight, task.weight));
        }
        emitComputePassGroup(label, eastl::move(tasks), eastl::move(combinedResources), static_cast<uint16_t>(totalWeight), 0u, 1u);
    }

    void RenderNode::collectRenderPhaseResources(Private::PassResourceUsage &usage, uint32_t &drawCount, const RenderPassTaskDescriptor &task)
    {
        GVM_REQUIRE(static_cast<bool>(task.drawFn), "Graph render passes require valid draw tasks.");
        ++drawCount;
        mergePassUsage(usage, task.resources);
    }

    void RenderNode::collectRenderPhaseResources(Private::PassResourceUsage &usage, uint32_t &drawCount, const PixelLocalPassTaskDescriptor &tasks)
    {
        for (const auto &subpass : tasks.pixelLocalPasses)
        {
            for (const auto &task : subpass)
            {
                collectRenderPhaseResources(usage, drawCount, task);
            }
        }
    }

    void RenderNode::renderPassWithEncoder(RHI::RenderPassDescriptor descriptor, Private::PassResourceUsage taskResources,
        uint32_t drawCount, eastl::function<void(RHI::RenderPassEncoder)> encodeTasks)
    {
        Private::GraphPass pass;
        pass.kind = Private::GraphPassKind::Render;
        pass.weight = estimateRenderWeight(drawCount);
        const bool explicitTimestamps = hasCallerTimestampWrites(descriptor.timestampWrites);
        pass.hasExplicitTimestampWrites = explicitTimestamps;
        assignProfileMetadata(pass, descriptor.label);
        pass.resources.complete = taskResources.complete;
        for (const auto &attachment : descriptor.colorAttachments)
        {
            if (!attachment.view.isNull())
            {
                pass.resources.accesses.push_back(Private::PassResourceAccess::texture(attachment.view, true));
            }
        }
        if (!descriptor.depthStencilAttachment.view.isNull())
        {
            pass.resources.accesses.push_back(Private::PassResourceAccess::texture(descriptor.depthStencilAttachment.view, true));
        }
        pass.resources.accesses.insert(pass.resources.accesses.end(),
            taskResources.accesses.begin(), taskResources.accesses.end());
        pass.resources.renderSetViews = eastl::move(taskResources.renderSetViews);
        pass.record = [descriptor = eastl::move(descriptor), encodeTasks = eastl::move(encodeTasks), explicitTimestamps](
                          RHI::CommandEncoder encoder, const RHI::PassTimestampWrites *timestamps)
        {
            recordPass(beginTimedRenderPass(encoder, descriptor, timestamps, explicitTimestamps),
                [&](const RHI::RenderPassEncoder &render)
            {
                auto target = !descriptor.colorAttachments.empty()
                    ? descriptor.colorAttachments.front().view
                    : descriptor.depthStencilAttachment.view;
                if (!target.isNull())
                {
                    render->setViewport(0.0f, 0.0f, float(target->getWidth()), float(target->getHeight()), 0.0f, 1.0f);
                    render->setScissorRect(0, 0, target->getWidth(), target->getHeight());
                }
                encodeTasks(render);
            });
        };
        append(eastl::move(pass));
    }

    void RenderNode::renderPass(RHI::RenderPassDescriptor descriptor, eastl::vector<RenderPassTaskDescriptor> tasks)
    {
        GVM_REQUIRE(!descriptor.pixelLocal.enabled, "Graph render passes currently require ordinary framebuffer attachments.");
        Private::PassResourceUsage taskResources;
        taskResources.complete = true;
        uint32_t drawCount = 0u;
        for (const auto &task : tasks)
        {
            GVM_REQUIRE(static_cast<bool>(task.drawFn) && task.phaseRequirement != RenderPassPhaseRequirement::PixelLocalOnly,
                "Graph render passes require ordinary draw tasks.");
            collectRenderPhaseResources(taskResources, drawCount, task);
        }
        renderPassWithEncoder(eastl::move(descriptor), eastl::move(taskResources), drawCount,
            [tasks = eastl::move(tasks)](RHI::RenderPassEncoder render)
            {
                for (const auto &task : tasks)
                {
                    task.drawFn(render);
                }
            });
    }

    void RenderNode::renderToSwapchainImpl(const RHI::SwapchainQueryResult &swapchainResult, RHI::Texture sourceTexture,
        const RHI::RenderToSwapchainDescriptor &descriptor, eastl::vector<RenderPassTaskDescriptor> tasks)
    {
        validateSwapchainRenderInputs(swapchainResult, sourceTexture, tasks);
        RHI::RenderPassDescriptor passDescriptor = {};
        passDescriptor.label = "RenderToSwapchain";
        passDescriptor.colorAttachments.push_back({
            .view = swapchainResult.texture->createView(),
            .loadOp = RHI::LoadOp::Clear,
            .storeOp = RHI::StoreOp::Store,
            .clearValue = {0.0, 0.0, 0.0, 1.0},
        });
        Private::GraphPass pass;
        pass.kind = Private::GraphPassKind::Render;
        assignProfileMetadata(pass, passDescriptor.label);
        pass.requiresMainQueue = true;
        pass.resources.complete = true;
        pass.resources.accesses.push_back(Private::PassResourceAccess::textureRange(sourceTexture.get(), false));
        pass.resources.accesses.push_back(Private::PassResourceAccess::textureRange(swapchainResult.texture.get(), true));
        uint32_t drawCount = 1u;
        for (const auto &task : tasks)
        {
            collectRenderPhaseResources(pass.resources, drawCount, task);
        }
        pass.weight = estimateRenderWeight(drawCount);
        pass.record = [passDescriptor = eastl::move(passDescriptor), sourceTexture = eastl::move(sourceTexture),
            descriptor, tasks = eastl::move(tasks)](
                          RHI::CommandEncoder encoder, const RHI::PassTimestampWrites *timestamps)
        {
            recordPass(beginTimedRenderPass(encoder, passDescriptor, timestamps, false),
                [&](const RHI::RenderPassEncoder &render)
            {
                render->drawFullscreenTexture(sourceTexture, descriptor);
                for (const auto &task : tasks)
                {
                    task.drawFn(render);
                }
            });
        };
        append(eastl::move(pass));
    }

    void RenderNode::copyBuffer(RHI::BufferRange source, RHI::BufferRange destination)
    {
        source = RHI::BufferRange(source.buffer, source.offset, source.size);
        destination = RHI::BufferRange(destination.buffer, destination.offset, destination.size);
        GVM_REQUIRE(source.size == destination.size && source.size != 0u,
            "Graph copies require equal nonempty buffer ranges.");
        const uint64_t copyBytes = source.size;
        eastl::vector<Private::PassResourceAccess> accesses = {
            Private::PassResourceAccess::buffer(source, false),
            Private::PassResourceAccess::buffer(destination, true),
        };
        append(makeBlitPass("GraphCopy", copyBytes, false, eastl::move(accesses),
            [source = eastl::move(source), destination = eastl::move(destination)](const RHI::BlitPassEncoder &copy)
            {
                copy->copyBufferToBuffer(source, destination);
            }));
    }

    void RenderNode::fillBuffer(RHI::BufferRange target, uint8_t value)
    {
        GVM_REQUIRE(!target.buffer.isNull(), "RenderNode::fillBuffer requires a non-null buffer.");
        target = RHI::BufferRange(target.buffer, target.offset, target.size);
        GVM_REQUIRE(target.size != 0u, "RenderNode::fillBuffer requires a non-empty buffer range.");
        GVM_REQUIRE((target.offset % kFillBufferAlignmentBytes) == 0u && (target.size % kFillBufferAlignmentBytes) == 0u,
            "Graph fills require four-byte aligned ranges.");
        const uint64_t fillBytes = target.size;
        eastl::vector<Private::PassResourceAccess> accesses = {Private::PassResourceAccess::buffer(target, true)};
        append(makeBlitPass("GraphFill", fillBytes, false, eastl::move(accesses),
            [target = eastl::move(target), value](const RHI::BlitPassEncoder &copy)
            {
                copy->fillBuffer(target, value);
            }));
    }

    void RenderNode::writeTexture(RHI::ImageCopyTexture destination, const void *data, uint64_t dataSize,
        RHI::TextureDataLayout dataLayout, RHI::Extent3D writeSize)
    {
        const auto bounds = resolveTextureCopyBounds("RenderNode::writeTexture", destination);
        const auto resolvedExtent = resolveTextureCopyExtent("RenderNode::writeTexture", destination, bounds, writeSize);
        GVM_REQUIRE(data != nullptr, "RenderNode::writeTexture requires non-null source data.");
        const auto footprint = RHI::Private::computeTextureCopyFootprint(
            "RenderNode::writeTexture", destination.texture->getFormat(), dataLayout, resolvedExtent, 1u);
        GVM_REQUIRE(footprint.minimumDataBytes <= dataSize,
            "RenderNode::writeTexture dataSize is smaller than the requested texture region.");
        const uint64_t tightSliceBytes = footprint.tightRowBytes * footprint.blocksY;
        const uint64_t stagingBytes = tightSliceBytes * resolvedExtent.depth;
        RHI::Buffer staging = createBuffer({
            .label = "GraphTextureUpload",
            .usage = RHI::BufferUsage::MapWrite | RHI::BufferUsage::CopySrc,
            .size = stagingBytes,
        });
        const auto *sourceBytes = static_cast<const uint8_t *>(data) + dataLayout.offset;
        copyTextureUploadPayload(staging, sourceBytes, footprint, resolvedExtent, tightSliceBytes, stagingBytes);
        const bool requiresMainQueue = textureTransferRequiresMainQueue(*mDevice, destination, bounds, resolvedExtent);
        eastl::vector<Private::PassResourceAccess> accesses = {
            Private::PassResourceAccess::buffer(staging, false),
            makeTextureTransferAccess(destination, bounds, resolvedExtent, true),
        };
        append(makeBlitPass("GraphTextureUpload", stagingBytes, requiresMainQueue, eastl::move(accesses),
            [stagingBuffer = eastl::move(staging), destination = eastl::move(destination), resolvedExtent](const RHI::BlitPassEncoder &copy)
            {
                copy->copyBufferToTexture({.layout = {}, .buffer = stagingBuffer}, destination, resolvedExtent);
            }));
    }

    void RenderNode::writeTexture(RHI::Texture destination, const void *data, uint64_t dataSize,
        uint32_t mipLevel, uint32_t arrayLayer)
    {
        RHI::Extent3D extent = {};
        const auto target = makeSubresourceCopy(
            "RenderNode::writeTexture", eastl::move(destination), mipLevel, arrayLayer, false, extent);
        writeTexture(target, data, dataSize, {}, extent);
    }

    void RenderNode::copyTexture(RHI::ImageCopyTexture source, RHI::ImageCopyTexture destination, RHI::Extent3D copySize)
    {
        const auto srcBounds = resolveTextureCopyBounds("RenderNode::copyTexture source", source);
        const auto dstBounds = resolveTextureCopyBounds("RenderNode::copyTexture destination", destination);
        RHI::Extent3D resolvedExtent = copySize;
        if (isZeroExtent(resolvedExtent))
        {
            resolvedExtent = {
                .width = eastl::min(srcBounds.mipWidth - source.origin.x, dstBounds.mipWidth - destination.origin.x),
                .height = eastl::min(srcBounds.mipHeight - source.origin.y, dstBounds.mipHeight - destination.origin.y),
                .depth = eastl::min(srcBounds.depthLimit - source.origin.z, dstBounds.depthLimit - destination.origin.z),
            };
        }
        resolvedExtent = resolveTextureCopyExtent("RenderNode::copyTexture source", source, srcBounds, resolvedExtent);
        resolvedExtent = resolveTextureCopyExtent("RenderNode::copyTexture destination", destination, dstBounds, resolvedExtent);
        const uint64_t estimatedBytes = estimateTextureCopyBytes(source.texture->getFormat(), resolvedExtent);
        const bool requiresMainQueue =
            textureTransferRequiresMainQueue(*mDevice, source, srcBounds, resolvedExtent) ||
            textureTransferRequiresMainQueue(*mDevice, destination, dstBounds, resolvedExtent);
        eastl::vector<Private::PassResourceAccess> accesses = {
            makeTextureTransferAccess(source, srcBounds, resolvedExtent, false),
            makeTextureTransferAccess(destination, dstBounds, resolvedExtent, true),
        };
        append(makeBlitPass("GraphTextureCopy", estimatedBytes, requiresMainQueue, eastl::move(accesses),
            [source = eastl::move(source), destination = eastl::move(destination), resolvedExtent](const RHI::BlitPassEncoder &copy)
            {
                copy->copyTextureToTexture(source, destination, resolvedExtent);
            }));
    }

    void RenderNode::copyTexture(RHI::Texture source, uint32_t sourceMipLevel, uint32_t sourceArrayLayer,
        RHI::Texture destination, uint32_t destinationMipLevel, uint32_t destinationArrayLayer)
    {
        RHI::Extent3D srcExtent = {};
        RHI::Extent3D dstExtent = {};
        auto srcCopy = makeSubresourceCopy(
            "RenderNode::copyTexture source", eastl::move(source), sourceMipLevel, sourceArrayLayer, true, srcExtent);
        auto dstCopy = makeSubresourceCopy(
            "RenderNode::copyTexture destination", eastl::move(destination), destinationMipLevel, destinationArrayLayer, true, dstExtent);
        GVM_REQUIRE(srcExtent.width == dstExtent.width && srcExtent.height == dstExtent.height && srcExtent.depth == dstExtent.depth,
            "RenderNode::copyTexture requires matching source and destination subresource dimensions.");
        copyTexture(eastl::move(srcCopy), eastl::move(dstCopy), srcExtent);
    }

    void RenderNode::copyTexture(RHI::Texture source, RHI::Texture destination)
    {
        copyTexture(RHI::ImageCopyTexture{.texture = eastl::move(source)}, RHI::ImageCopyTexture{.texture = eastl::move(destination)}, {});
    }

    void RenderNode::blitPass(const eastl::string &label, eastl::vector<BlitPassTaskDescriptor> tasks)
    {
        if (tasks.empty())
        {
            return;
        }
        MergedBlitTasks merged = mergeBlitTaskMetadata(tasks);
        Private::GraphPass pass;
        pass.kind = Private::GraphPassKind::Transfer;
        pass.requiresMainQueue = merged.requiresMainQueue;
        pass.requiresComputeCapableQueue = merged.requiresComputeCapableQueue;
        pass.weight = merged.weight;
        pass.resources = eastl::move(merged.resources);
        assignProfileMetadata(pass, label);
        pass.record = [label, tasks = eastl::move(tasks)](
                          RHI::CommandEncoder encoder, const RHI::PassTimestampWrites *)
        {
            recordPass(encoder->beginBlitPass({.label = label}), [&](const RHI::BlitPassEncoder &blit)
            {
                for (const auto &task : tasks)
                {
                    task.blitFn(blit);
                }
            });
        };
        append(eastl::move(pass));
    }

    void RenderNode::upload(RHI::BufferRange destination, const void *data, uint64_t size)
    {
        GVM_REQUIRE(!destination.buffer.isNull(), "RenderNode::upload requires a non-null destination buffer.");
        destination = RHI::BufferRange(destination.buffer, destination.offset, destination.size);
        GVM_REQUIRE(size == destination.size && size != 0u && data != nullptr,
            "Graph upload bytes must match the destination range.");
        RHI::Buffer staging = createBuffer({.label = "GraphUpload", .usage = RHI::BufferUsage::MapWrite | RHI::BufferUsage::CopySrc, .size = size});
        Private::writeMappedBuffer(staging, data, size);
        copyBuffer(staging, destination);
    }

    RHI::Buffer RenderNode::prepareReadback(RHI::BufferRange source)
    {
        source = RHI::BufferRange(source.buffer, source.offset, source.size);
        RHI::Buffer staging = createBuffer({.label = "GraphReadback", .usage = RHI::BufferUsage::MapRead | RHI::BufferUsage::CopyDst, .size = source.size});
        copyBuffer(source, staging);
        return staging;
    }

    TextureReadbackStaging RenderNode::prepareTextureReadback(const TextureReadbackDescriptor &source)
    {
        const auto bounds = resolveTextureCopyBounds("RenderNode::prepareTextureReadback", source.source);
        const auto resolvedExtent = resolveTextureCopyExtent("RenderNode::prepareTextureReadback", source.source, bounds, source.readSize);
        const auto footprint = RHI::Private::computeTextureCopyFootprint(
            "RenderNode::prepareTextureReadback", source.source.texture->getFormat(), {}, resolvedExtent, 1u);
        GVM_REQUIRE(footprint.stagingBytes != 0u, "Graph texture readback requires a non-empty byte size.");
        RHI::Buffer staging = createBuffer({
            .label = "GraphTextureReadback",
            .usage = RHI::BufferUsage::MapRead | RHI::BufferUsage::CopyDst,
            .size = footprint.stagingBytes,
        });
        const bool requiresMainQueue = textureTransferRequiresMainQueue(*mDevice, source.source, bounds, resolvedExtent);
        eastl::vector<Private::PassResourceAccess> accesses = {
            makeTextureTransferAccess(source.source, bounds, resolvedExtent, false),
            Private::PassResourceAccess::buffer(staging, true),
        };
        auto stagingBuffer = staging;
        auto copySource = source.source;
        append(makeBlitPass("GraphTextureReadback", footprint.stagingBytes, requiresMainQueue, eastl::move(accesses),
            [copySource = eastl::move(copySource), stagingBuffer = eastl::move(stagingBuffer), resolvedExtent](const RHI::BlitPassEncoder &copy)
            {
                copy->copyTextureToBuffer(copySource, {.layout = {}, .buffer = stagingBuffer}, resolvedExtent);
            }));
        return {
            .stagingBuffer = eastl::move(staging),
            .byteCount = footprint.stagingBytes,
        };
    }

    void RenderNode::resolveAfterGpu(eastl::function<eastl::any()> resolver)
    {
        GVM_REQUIRE(!mFragment.resolve, "One node invocation may publish only one readback result.");
        mFragment.resolve = eastl::move(resolver);
    }
}
