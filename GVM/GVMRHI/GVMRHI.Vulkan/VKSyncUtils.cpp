#include "VKSyncUtils.hpp"
#include "VKEnumUtils.hpp"
#include "VKTexture.hpp"
#include <GVMRHI/Private/GEnumUtils.hpp>
#include <EASTL/algorithm.h>

namespace GVM::RHI::Vulkan
{
    void mergeTimelineWait(eastl::vector<vk::SemaphoreSubmitInfo> &waits, const vk::SemaphoreSubmitInfo &wait)
    {
        for (auto &entry : waits)
        {
            if (entry.semaphore == wait.semaphore)
            {
                entry.value = eastl::max(entry.value, wait.value);
                entry.stageMask |= wait.stageMask;
                return;
            }
        }
        waits.push_back(wait);
    }

    vk::AccessFlags2 extractWriteAccessMask(vk::AccessFlags2 accessMask)
    {
        static constexpr vk::AccessFlags2 kWriteAccessMask =
            vk::AccessFlagBits2::eShaderWrite | vk::AccessFlagBits2::eShaderStorageWrite | vk::AccessFlagBits2::eTransferWrite |
            vk::AccessFlagBits2::eColorAttachmentWrite | vk::AccessFlagBits2::eDepthStencilAttachmentWrite |
            vk::AccessFlagBits2::eMemoryWrite | vk::AccessFlagBits2::eHostWrite;
        return accessMask & kWriteAccessMask;
    }

    bool isReadOnlyAccess(vk::AccessFlags2 accessMask) { return extractWriteAccessMask(accessMask) == vk::AccessFlags2{}; }

    vk::PipelineStageFlags2 supportedStageMaskForQueueFlags(vk::QueueFlags queueFlags)
    {
        const bool hasGraphics = static_cast<bool>(queueFlags & vk::QueueFlagBits::eGraphics);
        const bool hasCompute = static_cast<bool>(queueFlags & vk::QueueFlagBits::eCompute);
        if (hasGraphics && hasCompute)
        {
            return ~vk::PipelineStageFlags2{};
        }
        vk::PipelineStageFlags2 stages =
            vk::PipelineStageFlagBits2::eTopOfPipe | vk::PipelineStageFlagBits2::eBottomOfPipe |
            vk::PipelineStageFlagBits2::eHost | vk::PipelineStageFlagBits2::eAllCommands;
        if (hasGraphics || hasCompute || static_cast<bool>(queueFlags & vk::QueueFlagBits::eTransfer))
        {
            stages |= vk::PipelineStageFlagBits2::eTransfer | vk::PipelineStageFlagBits2::eCopy |
                vk::PipelineStageFlagBits2::eClear | vk::PipelineStageFlagBits2::eAllTransfer;
        }
        if (hasCompute)
        {
            stages |= vk::PipelineStageFlagBits2::eDrawIndirect | vk::PipelineStageFlagBits2::eComputeShader |
                vk::PipelineStageFlagBits2::eAccelerationStructureBuildKHR | vk::PipelineStageFlagBits2::eRayTracingShaderKHR;
        }
        if (hasGraphics)
        {
            stages |= vk::PipelineStageFlagBits2::eDrawIndirect | vk::PipelineStageFlagBits2::eVertexInput |
                vk::PipelineStageFlagBits2::eVertexAttributeInput | vk::PipelineStageFlagBits2::eIndexInput |
                vk::PipelineStageFlagBits2::eVertexShader | vk::PipelineStageFlagBits2::eTessellationControlShader |
                vk::PipelineStageFlagBits2::eTessellationEvaluationShader | vk::PipelineStageFlagBits2::eGeometryShader |
                vk::PipelineStageFlagBits2::eFragmentShader | vk::PipelineStageFlagBits2::eEarlyFragmentTests |
                vk::PipelineStageFlagBits2::eLateFragmentTests | vk::PipelineStageFlagBits2::eColorAttachmentOutput |
                vk::PipelineStageFlagBits2::eAllGraphics | vk::PipelineStageFlagBits2::ePreRasterizationShaders |
                vk::PipelineStageFlagBits2::eBlit | vk::PipelineStageFlagBits2::eResolve;
        }
        return stages;
    }

    vk::AccessFlags2 supportedAccessMaskForQueueFlags(vk::QueueFlags queueFlags)
    {
        const bool hasGraphics = static_cast<bool>(queueFlags & vk::QueueFlagBits::eGraphics);
        const bool hasCompute = static_cast<bool>(queueFlags & vk::QueueFlagBits::eCompute);
        if (hasGraphics && hasCompute)
        {
            return ~vk::AccessFlags2{};
        }
        vk::AccessFlags2 accesses =
            vk::AccessFlagBits2::eHostRead | vk::AccessFlagBits2::eHostWrite |
            vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite;
        if (hasGraphics || hasCompute || static_cast<bool>(queueFlags & vk::QueueFlagBits::eTransfer))
        {
            accesses |= vk::AccessFlagBits2::eTransferRead | vk::AccessFlagBits2::eTransferWrite;
        }
        if (hasCompute)
        {
            accesses |= vk::AccessFlagBits2::eIndirectCommandRead | vk::AccessFlagBits2::eUniformRead |
                vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite |
                vk::AccessFlagBits2::eShaderSampledRead | vk::AccessFlagBits2::eShaderStorageRead |
                vk::AccessFlagBits2::eShaderStorageWrite | vk::AccessFlagBits2::eAccelerationStructureReadKHR |
                vk::AccessFlagBits2::eAccelerationStructureWriteKHR;
        }
        if (hasGraphics)
        {
            accesses |= vk::AccessFlagBits2::eIndirectCommandRead | vk::AccessFlagBits2::eIndexRead |
                vk::AccessFlagBits2::eVertexAttributeRead | vk::AccessFlagBits2::eUniformRead |
                vk::AccessFlagBits2::eInputAttachmentRead | vk::AccessFlagBits2::eShaderRead |
                vk::AccessFlagBits2::eShaderWrite | vk::AccessFlagBits2::eShaderSampledRead |
                vk::AccessFlagBits2::eShaderStorageRead | vk::AccessFlagBits2::eShaderStorageWrite |
                vk::AccessFlagBits2::eColorAttachmentRead | vk::AccessFlagBits2::eColorAttachmentWrite |
                vk::AccessFlagBits2::eDepthStencilAttachmentRead | vk::AccessFlagBits2::eDepthStencilAttachmentWrite;
        }
        return accesses;
    }

    ResolvedTextureSubresourceRange resolveTextureSubresourceRange(
        const VKTexture *texture, TextureAspectFlags aspectMask,
        uint32_t baseMipLevel, uint32_t mipLevelCount, uint32_t baseArrayLayer, uint32_t arrayLayerCount)
    {
        if (texture == nullptr)
        {
            return {};
        }
        return {
            .baseMipLevel = baseMipLevel,
            .mipLevelCount = mipLevelCount == 0u ? (texture->getMipLevelCount() - baseMipLevel) : mipLevelCount,
            .baseArrayLayer = baseArrayLayer,
            .arrayLayerCount = arrayLayerCount == 0u ? (texture->getCachedArrayLayerCount() - baseArrayLayer) : arrayLayerCount,
            .nativeAspectMask = resolveTextureAspect(texture->getFormat(), aspectMask),
        };
    }

    uint32_t resolveTextureSubresourceIndex(const VKTexture *texture, uint32_t mipLevel, uint32_t arrayLayer)
    {
        return mipLevel * texture->getCachedArrayLayerCount() + arrayLayer;
    }

    uint32_t resolveTexturePlaneSubresourceCount(const VKTexture *texture)
    {
        return texture == nullptr ? 0u : texture->getMipLevelCount() * texture->getCachedArrayLayerCount();
    }

    eastl::vector<vk::ImageAspectFlagBits> resolveTexturePlaneAspects(const VKTexture *texture)
    {
        eastl::vector<vk::ImageAspectFlagBits> aspects;
        if (texture == nullptr)
        {
            return aspects;
        }
        const vk::ImageAspectFlags mask = resolveTextureAspect(texture->getFormat(), TextureAspect::All);
        for (vk::ImageAspectFlagBits plane : {vk::ImageAspectFlagBits::eColor, vk::ImageAspectFlagBits::eDepth, vk::ImageAspectFlagBits::eStencil})
        {
            if ((mask & plane) == plane)
            {
                aspects.push_back(plane);
            }
        }
        return aspects;
    }

    uint32_t resolveImageCopyBaseArrayLayer(const VKTexture *texture, const ImageCopyTexture &copy) { return texture->is3D() ? 0u : copy.origin.z; }
    uint32_t resolveImageCopyLayerCount(const VKTexture *texture, const Extent3D &copySize) { return texture->is3D() ? 1u : copySize.depth; }

    vk::BufferImageCopy buildBufferImageCopy(
        const VKTexture *texture, uint64_t bufferOffset, const TextureDataLayout &layout, const ImageCopyTexture &copy, const Extent3D &copySize)
    {
        uint32_t rowLength = 0u;
        if (layout.bytesPerRow != 0u)
        {
            const Private::BlockInfo blockInfo = Private::getTextureBlockInfo(texture->getFormat());
            GVM_REQUIRE((layout.bytesPerRow % blockInfo.bytes) == 0u, "Texture copy bytesPerRow violates block alignment.");
            rowLength = static_cast<uint32_t>((layout.bytesPerRow / blockInfo.bytes) * blockInfo.width);
        }
        return {
            bufferOffset + layout.offset, rowLength,
            layout.rowsPerImage == 0u ? 0u : static_cast<uint32_t>(static_cast<uint64_t>(layout.rowsPerImage) * Private::getTextureBlockHeight(texture->getFormat())),
            {resolveTextureAspect(texture->getFormat(), copy.aspect), copy.mipLevel, resolveImageCopyBaseArrayLayer(texture, copy), resolveImageCopyLayerCount(texture, copySize)},
            {static_cast<int32_t>(copy.origin.x), static_cast<int32_t>(texture->getDimension() == TextureDimension::e1D ? 0u : copy.origin.y), static_cast<int32_t>(texture->is3D() ? copy.origin.z : 0u)},
            {copySize.width, texture->getDimension() == TextureDimension::e1D ? 1u : copySize.height, texture->is3D() ? copySize.depth : 1u},
        };
    }
} // namespace GVM::RHI::Vulkan
