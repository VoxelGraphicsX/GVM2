#pragma once

#include "VKCommon.hpp"
#include <EASTL/vector.h>

namespace GVM::RHI::Vulkan
{
    /// Combines waits on one native timeline while preserving its largest value and all required stages.
    void mergeTimelineWait(eastl::vector<vk::SemaphoreSubmitInfo> &waits, const vk::SemaphoreSubmitInfo &wait);

    [[nodiscard]] vk::AccessFlags2 extractWriteAccessMask(vk::AccessFlags2 accessMask);
    [[nodiscard]] bool isReadOnlyAccess(vk::AccessFlags2 accessMask);
    [[nodiscard]] vk::PipelineStageFlags2 supportedStageMaskForQueueFlags(vk::QueueFlags queueFlags);
    [[nodiscard]] vk::AccessFlags2 supportedAccessMaskForQueueFlags(vk::QueueFlags queueFlags);

    /** Resolved mip/layer/aspect bounds for one Vulkan texture subresource query. */
    struct ResolvedTextureSubresourceRange
    {
        uint32_t baseMipLevel = 0u;
        uint32_t mipLevelCount = 0u;
        uint32_t baseArrayLayer = 0u;
        uint32_t arrayLayerCount = 0u;
        vk::ImageAspectFlags nativeAspectMask = {};

        [[nodiscard]] uint32_t mipLevelEnd() const noexcept
        {
            return baseMipLevel + mipLevelCount;
        }
        [[nodiscard]] uint32_t arrayLayerEnd() const noexcept
        {
            return baseArrayLayer + arrayLayerCount;
        }
    };

    [[nodiscard]] ResolvedTextureSubresourceRange resolveTextureSubresourceRange(
        const VKTexture *texture,
        TextureAspectFlags aspectMask,
        uint32_t baseMipLevel,
        uint32_t mipLevelCount,
        uint32_t baseArrayLayer,
        uint32_t arrayLayerCount);

    [[nodiscard]] inline bool texturePlaneMatches(
        const ResolvedTextureSubresourceRange &range,
        vk::ImageAspectFlagBits planeAspect) noexcept
    {
        return (range.nativeAspectMask & planeAspect) == planeAspect;
    }

    [[nodiscard]] uint32_t resolveTextureSubresourceIndex(const VKTexture *texture, uint32_t mipLevel, uint32_t arrayLayer);
    [[nodiscard]] uint32_t resolveTexturePlaneSubresourceCount(const VKTexture *texture);
    [[nodiscard]] eastl::vector<vk::ImageAspectFlagBits> resolveTexturePlaneAspects(const VKTexture *texture);
    [[nodiscard]] uint32_t resolveImageCopyBaseArrayLayer(const VKTexture *texture, const ImageCopyTexture &copy);
    [[nodiscard]] uint32_t resolveImageCopyLayerCount(const VKTexture *texture, const Extent3D &copySize);
    [[nodiscard]] vk::BufferImageCopy buildBufferImageCopy(
        const VKTexture *texture,
        uint64_t bufferOffset,
        const TextureDataLayout &layout,
        const ImageCopyTexture &copy,
        const Extent3D &copySize);
} // namespace GVM::RHI::Vulkan
