#include "VKBlitPassEncoder.hpp"
#include "VKInstance.hpp"

#include "VKBuffer.hpp"
#include "VKCommandEncoder.hpp"
#include "VKDevice.hpp"
#include "VKEnumUtils.hpp"
#include "VKQueue.hpp"
#include "VKSyncUtils.hpp"
#include "VKTaskDependencyResolver.hpp"
#include "VKTexture.hpp"

#include <GVMRHI/Private/BlitPassValidation.hpp>
#include <GVMRHI/Private/GEnumUtils.hpp>
#include <GVMRHI/Private/TextureCopyFootprint.hpp>

#include <EASTL/algorithm.h>

namespace GVM::RHI::Vulkan
{
    namespace
    {
        /** Applies the shared blit buffer-range validation to a Vulkan buffer using its declared usage. */
        void validateTransferBuffer(
            const char *apiName, const VKBuffer *buffer, uint64_t offset, uint64_t size, Private::TransferDirection direction)
        {
            Private::validateTransferBufferRange(
                apiName, buffer, buffer != nullptr ? buffer->getUsage() : BufferUsage::None, offset, size, direction);
        }

        /** Transitions sampled textures to ShaderReadOnlyOptimal after a blit upload when supported by the queue family. */
        void maybeTransitionSampledOnlyTextureToReadOnly(
            vk::CommandBuffer cb,
            VKTaskDependencyResolver &states,
            VKDevice &device,
            uint32_t queueFamilyIndex,
            VKTexture &texture,
            TextureAspectFlags aspect,
            uint32_t mipLevel,
            uint32_t mipCount,
            uint32_t baseLayer,
            uint32_t layerCount)
        {
            if ((texture.getUsage() & TextureUsage::TextureBinding) == 0u)
            {
                return;
            }
            const vk::QueueFlags flags = device.getCapabilities().getQueueFamilyProperties()[queueFamilyIndex].queueFlags;
            vk::PipelineStageFlags2 dstStages{};
            if ((flags & vk::QueueFlagBits::eGraphics) != vk::QueueFlags{})
            {
                dstStages |= vk::PipelineStageFlagBits2::eVertexShader | vk::PipelineStageFlagBits2::eFragmentShader;
            }
            if ((flags & vk::QueueFlagBits::eCompute) != vk::QueueFlags{})
            {
                dstStages |= vk::PipelineStageFlagBits2::eComputeShader;
            }
            if (dstStages == vk::PipelineStageFlags2{})
            {
                return;
            }
            states.synchronizeTextureSubresources(cb, texture, vk::ImageLayout::eShaderReadOnlyOptimal,
                dstStages, vk::AccessFlagBits2::eShaderSampledRead, aspect, mipLevel, mipCount, baseLayer, layerCount);
        }

        /** Records a multi-mip buffer-to-image upload and restores sampled textures to ShaderReadOnlyOptimal. */
        void recordTextureMipChainCopy(
            vk::CommandBuffer commandBuffer,
            VKTaskDependencyResolver &stateTracker,
            VKDevice &device,
            uint32_t queueFamilyIndex,
            vk::Buffer sourceBuffer,
            uint64_t sourceOffset,
            VKTexture *destinationTexture,
            const eastl::vector<uint64_t> &mipmapOffsetBytes)
        {
            eastl::vector<vk::BufferImageCopy> regions;
            regions.reserve(destinationTexture->getMipLevelCount());
            const uint32_t layerCount = destinationTexture->is3D() ? 1u : destinationTexture->getArrayLayerCount();
            const vk::ImageAspectFlags aspectMask = resolveTextureAspect(destinationTexture->getFormat(), TextureAspect::All);
            for (uint32_t mipLevel = 0; mipLevel < destinationTexture->getMipLevelCount(); ++mipLevel)
            {
                vk::BufferImageCopy region = {};
                region.bufferOffset = sourceOffset + mipmapOffsetBytes[mipLevel];
                region.imageSubresource = {aspectMask, mipLevel, 0u, layerCount};
                region.imageExtent = vk::Extent3D{
                    eastl::max(1u, destinationTexture->getWidth() >> mipLevel),
                    eastl::max(1u, destinationTexture->getHeight() >> mipLevel),
                    destinationTexture->is3D() ? eastl::max(1u, destinationTexture->getDepth() >> mipLevel) : 1u};
                regions.push_back(region);
            }
            stateTracker.synchronizeTextureSubresources(commandBuffer, *destinationTexture,
                vk::ImageLayout::eTransferDstOptimal, vk::PipelineStageFlagBits2::eCopy, vk::AccessFlagBits2::eTransferWrite);
            commandBuffer.copyBufferToImage(sourceBuffer, destinationTexture->getNativeImage(), vk::ImageLayout::eTransferDstOptimal, regions);
            maybeTransitionSampledOnlyTextureToReadOnly(commandBuffer, stateTracker, device, queueFamilyIndex,
                *destinationTexture, TextureAspect::All, 0u, destinationTexture->getMipLevelCount(), 0u, layerCount);
        }
    } // namespace

    VKBlitPassEncoder::~VKBlitPassEncoder()
    {
        GVM_REQUIRE(mCommandEncoder == nullptr || mEnded, "VKBlitPassEncoder destroyed without calling end().");
    }

    void VKBlitPassEncoder::init(VKDevice *device, VKCommandEncoder *commandEncoder, const BlitPassDescriptor &descriptor)
    {
        GVM_REQUIRE(device != nullptr && commandEncoder != nullptr, "Vulkan blit pass requires a device and command encoder.");
        mDevice = device;
        mCommandEncoder = commandEncoder;
        mTimestampWrites = descriptor.timestampWrites;
        mLabelName = descriptor.label;
        mCommandEncoder->writePassTimestamp(mTimestampWrites, true, vk::PipelineStageFlagBits2::eTopOfPipe);
        if (mDevice->getInstance()->supportsDebugUtils())
        {
            VkDebugUtilsLabelEXT label = {VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT, nullptr, mLabelName.empty() ? "BlitPass" : mLabelName.c_str(), {}};
            vkCmdBeginDebugUtilsLabelEXT(static_cast<VkCommandBuffer>(mCommandEncoder->getNativeCommandBuffer()), &label);
        }
    }

    void VKBlitPassEncoder::copyBufferToBuffer(BufferRange source, BufferRange destination)
    {
        ensureOpen("copyBufferToBuffer");
        GVM_REQUIRE(!source.buffer.isNull() && !destination.buffer.isNull(), "Buffer copy requires source and destination resources.");
        destination.size = eastl::min(source.size, destination.size);
        if (destination.size == 0u)
        {
            return;
        }
        auto &src = *static_cast<VKBuffer *>(source.buffer.get());
        auto &dst = *static_cast<VKBuffer *>(destination.buffer.get());
        validateTransferBuffer("copyBufferToBuffer", &src, source.offset, destination.size, Private::TransferDirection::Source);
        validateTransferBuffer("copyBufferToBuffer", &dst, destination.offset, destination.size, Private::TransferDirection::Destination);
        mCommandEncoder->retainBuffer(source.buffer);
        mCommandEncoder->retainBuffer(destination.buffer);

        const vk::CommandBuffer cb = mCommandEncoder->getNativeCommandBuffer();
        auto &states = mCommandEncoder->getTaskDependencyResolver();
        states.synchronizeBufferRange(cb, src, source.offset, destination.size,
            vk::PipelineStageFlagBits2::eCopy, vk::AccessFlagBits2::eTransferRead);
        states.synchronizeBufferRange(cb, dst, destination.offset, destination.size,
            vk::PipelineStageFlagBits2::eCopy, vk::AccessFlagBits2::eTransferWrite);
        cb.copyBuffer(src.getNativeBuffer(), dst.getNativeBuffer(), vk::BufferCopy{source.offset, destination.offset, destination.size});
    }

    void VKBlitPassEncoder::copyNativeBufferToBuffer(vk::Buffer sourceBuffer, uint64_t sourceOffset, BufferRange destination)
    {
        ensureOpen("copyNativeBufferToBuffer");
        GVM_REQUIRE(static_cast<bool>(sourceBuffer) && !destination.buffer.isNull(), "Upload copy requires source and destination buffers.");
        if (destination.size == 0u)
        {
            return;
        }
        auto &dst = *static_cast<VKBuffer *>(destination.buffer.get());
        validateTransferBuffer("copyNativeBufferToBuffer", &dst, destination.offset, destination.size, Private::TransferDirection::Destination);
        mCommandEncoder->retainBuffer(destination.buffer);

        const vk::CommandBuffer cb = mCommandEncoder->getNativeCommandBuffer();
        mCommandEncoder->getTaskDependencyResolver().synchronizeBufferRange(cb, dst, destination.offset, destination.size,
            vk::PipelineStageFlagBits2::eCopy, vk::AccessFlagBits2::eTransferWrite);
        cb.copyBuffer(sourceBuffer, dst.getNativeBuffer(), vk::BufferCopy{sourceOffset, destination.offset, destination.size});
    }

    void VKBlitPassEncoder::copyBufferToTexture(const ImageCopyBuffer &source, const ImageCopyTexture &destination, const Extent3D &extent)
    {
        GVM_REQUIRE(!source.buffer.isNull() && !destination.texture.isNull(), "Texture upload requires source and destination resources.");
        copyBufferToTexture(source.buffer, static_cast<VKBuffer *>(source.buffer.get())->getNativeBuffer(), 0u,
            Private::computeTextureCopyFootprint("VKBlitPassEncoder::copyBufferToTexture", destination.texture->getFormat(), source.layout, extent, 1u).minimumDataBytes,
            source.layout, destination, extent);
    }

    void VKBlitPassEncoder::copyTextureToBuffer(const ImageCopyTexture &source, const ImageCopyBuffer &destination, const Extent3D &extent)
    {
        GVM_REQUIRE(!source.texture.isNull() && !destination.buffer.isNull(), "Texture readback requires source and destination resources.");
        copyTextureToBuffer(source, destination.buffer, static_cast<VKBuffer *>(destination.buffer.get())->getNativeBuffer(), 0u,
            Private::computeTextureCopyFootprint("VKBlitPassEncoder::copyTextureToBuffer", source.texture->getFormat(), destination.layout, extent, 1u).minimumDataBytes,
            destination.layout, extent);
    }

    void VKBlitPassEncoder::copyBufferToTexture(
        Buffer source, vk::Buffer nativeSourceBuffer, uint64_t sourceOffset, uint64_t sourceSize,
        const TextureDataLayout &sourceLayout, const ImageCopyTexture &destination, const Extent3D &extent)
    {
        ensureOpen("copyBufferToTexture");
        GVM_REQUIRE(static_cast<bool>(nativeSourceBuffer) && !destination.texture.isNull(), "Texture upload requires a buffer and texture.");
        auto &texture = *static_cast<VKTexture *>(destination.texture.get());
        Private::validateTextureCopyEndpoint("VKBlitPassEncoder::copyBufferToTexture", texture, texture.getUsage(), texture.getCachedArrayLayerCount(), destination, extent, true, true);
        if (extent.width == 0u || extent.height == 0u || extent.depth == 0u)
        {
            return;
        }
        validateTextureTransfer(destination, extent);
        const vk::CommandBuffer cb = mCommandEncoder->getNativeCommandBuffer();
        auto &states = mCommandEncoder->getTaskDependencyResolver();
        if (!source.isNull())
        {
            auto &srcBuf = *static_cast<VKBuffer *>(source.get());
            validateTransferBuffer("copyBufferToTexture", &srcBuf, sourceOffset, sourceSize, Private::TransferDirection::Source);
            mCommandEncoder->retainBuffer(source);
            states.synchronizeBufferRange(cb, srcBuf, sourceOffset, sourceSize,
                vk::PipelineStageFlagBits2::eCopy, vk::AccessFlagBits2::eTransferRead);
        }
        mCommandEncoder->retainTexture(destination.texture);
        const uint32_t baseLayer = resolveImageCopyBaseArrayLayer(&texture, destination);
        const uint32_t layerCount = resolveImageCopyLayerCount(&texture, extent);
        states.synchronizeTextureSubresources(cb, texture, vk::ImageLayout::eTransferDstOptimal,
            vk::PipelineStageFlagBits2::eCopy, vk::AccessFlagBits2::eTransferWrite,
            destination.aspect, destination.mipLevel, 1u, baseLayer, layerCount);
        const auto region = buildBufferImageCopy(&texture, sourceOffset, sourceLayout, destination, extent);
        cb.copyBufferToImage(nativeSourceBuffer, texture.getNativeImage(), vk::ImageLayout::eTransferDstOptimal, region);
        maybeTransitionSampledOnlyTextureToReadOnly(cb, states, *mDevice, mCommandEncoder->getQueue()->getQueueFamilyIndex(),
            texture, destination.aspect, destination.mipLevel, 1u, baseLayer, layerCount);
    }

    void VKBlitPassEncoder::copyTextureToBuffer(
        const ImageCopyTexture &source, Buffer destination, vk::Buffer nativeDestinationBuffer,
        uint64_t destinationOffset, uint64_t destinationSize, const TextureDataLayout &destinationLayout, const Extent3D &extent)
    {
        ensureOpen("copyTextureToBuffer");
        GVM_REQUIRE(!source.texture.isNull() && static_cast<bool>(nativeDestinationBuffer), "Texture readback requires a texture and buffer.");
        auto &texture = *static_cast<VKTexture *>(source.texture.get());
        Private::validateTextureCopyEndpoint("VKBlitPassEncoder::copyTextureToBuffer", texture, texture.getUsage(), texture.getCachedArrayLayerCount(), source, extent, false, true);
        if (extent.width == 0u || extent.height == 0u || extent.depth == 0u)
        {
            return;
        }
        validateTextureTransfer(source, extent);
        const vk::CommandBuffer cb = mCommandEncoder->getNativeCommandBuffer();
        auto &states = mCommandEncoder->getTaskDependencyResolver();
        const uint32_t baseLayer = resolveImageCopyBaseArrayLayer(&texture, source);
        const uint32_t layerCount = resolveImageCopyLayerCount(&texture, extent);
        states.synchronizeTextureSubresources(cb, texture, vk::ImageLayout::eTransferSrcOptimal,
            vk::PipelineStageFlagBits2::eCopy, vk::AccessFlagBits2::eTransferRead,
            source.aspect, source.mipLevel, 1u, baseLayer, layerCount);
        if (!destination.isNull())
        {
            auto &dstBuf = *static_cast<VKBuffer *>(destination.get());
            validateTransferBuffer("copyTextureToBuffer", &dstBuf, destinationOffset, destinationSize, Private::TransferDirection::Destination);
            mCommandEncoder->retainBuffer(destination);
            states.synchronizeBufferRange(cb, dstBuf, destinationOffset, destinationSize,
                vk::PipelineStageFlagBits2::eCopy, vk::AccessFlagBits2::eTransferWrite);
        }
        mCommandEncoder->retainTexture(source.texture);
        const auto region = buildBufferImageCopy(&texture, destinationOffset, destinationLayout, source, extent);
        cb.copyImageToBuffer(texture.getNativeImage(), vk::ImageLayout::eTransferSrcOptimal, nativeDestinationBuffer, region);
        if (destination.isNull())
        {
            vk::BufferMemoryBarrier2 barrier = {};
            barrier.srcStageMask = vk::PipelineStageFlagBits2::eCopy;
            barrier.srcAccessMask = vk::AccessFlagBits2::eTransferWrite;
            barrier.dstStageMask = vk::PipelineStageFlagBits2::eHost;
            barrier.dstAccessMask = vk::AccessFlagBits2::eHostRead;
            barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.buffer = nativeDestinationBuffer;
            barrier.offset = destinationOffset;
            barrier.size = destinationSize;
            vk::DependencyInfo dependency = {};
            dependency.bufferMemoryBarrierCount = 1u;
            dependency.pBufferMemoryBarriers = &barrier;
            cb.pipelineBarrier2(dependency);
        }
    }

    void VKBlitPassEncoder::copyBufferToTextureMipChain(BufferRange source, Texture destination, const eastl::vector<uint64_t> &offsets)
    {
        GVM_REQUIRE(!source.buffer.isNull(), "Mip copy requires a source buffer.");
        copyBufferToTextureMipChain(source.buffer, static_cast<VKBuffer *>(source.buffer.get())->getNativeBuffer(), source.offset, source.size, destination, offsets);
    }

    void VKBlitPassEncoder::copyBufferToTextureMipChain(
        Buffer source, vk::Buffer nativeSourceBuffer, uint64_t sourceOffset, uint64_t sourceSize,
        Texture destination, const eastl::vector<uint64_t> &offsets)
    {
        ensureOpen("copyBufferToTextureMipChain");
        GVM_REQUIRE(static_cast<bool>(nativeSourceBuffer) && !destination.isNull() &&
            offsets.size() >= static_cast<VKTexture *>(destination.get())->getMipLevelCount(),
            "Mip copy requires a valid buffer, texture, and one offset per mip.");
        auto &dstTex = *static_cast<VKTexture *>(destination.get());
        GVM_REQUIRE((dstTex.getUsage() & TextureUsage::CopyDst) != 0u,
            "VKBlitPassEncoder::copyBufferToTextureMipChain requires TextureUsage::CopyDst on destination texture.");
        const uint32_t layerCount = dstTex.is3D() ? 1u : dstTex.getCachedArrayLayerCount();
        for (uint32_t mipLevel = 0u; mipLevel < dstTex.getMipLevelCount(); ++mipLevel)
        {
            const Extent3D mipExtent = {
                eastl::max(1u, dstTex.getWidth() >> mipLevel),
                eastl::max(1u, dstTex.getHeight() >> mipLevel),
                dstTex.is3D() ? eastl::max(1u, dstTex.getDepth() >> mipLevel) : layerCount};
            const auto fp = Private::computeTextureCopyFootprint(
                "VKBlitPassEncoder::copyBufferToTextureMipChain", dstTex.getFormat(), {.offset = offsets[mipLevel]}, mipExtent, 1u);
            GVM_REQUIRE(fp.minimumDataBytes <= sourceSize,
                "VKBlitPassEncoder::copyBufferToTextureMipChain source buffer range is smaller than mip data footprint.");
        }
        const vk::CommandBuffer cb = mCommandEncoder->getNativeCommandBuffer();
        auto &states = mCommandEncoder->getTaskDependencyResolver();
        if (!source.isNull())
        {
            auto &srcBuf = *static_cast<VKBuffer *>(source.get());
            validateTransferBuffer("copyBufferToTextureMipChain", &srcBuf, sourceOffset, sourceSize, Private::TransferDirection::Source);
            mCommandEncoder->retainBuffer(source);
            states.synchronizeBufferRange(cb, srcBuf, sourceOffset, sourceSize,
                vk::PipelineStageFlagBits2::eCopy, vk::AccessFlagBits2::eTransferRead);
        }
        mCommandEncoder->retainTexture(destination);
        recordTextureMipChainCopy(cb, states, *mDevice, mCommandEncoder->getQueue()->getQueueFamilyIndex(),
            nativeSourceBuffer, sourceOffset, static_cast<VKTexture *>(destination.get()), offsets);
    }

    void VKBlitPassEncoder::copyTextureToTexture(const ImageCopyTexture &source, const ImageCopyTexture &destination, const Extent3D &copySize)
    {
        ensureOpen("copyTextureToTexture");
        GVM_REQUIRE(!source.texture.isNull() && !destination.texture.isNull(),
            "Texture-to-texture copy requires source and destination textures.");
        auto &src = *static_cast<VKTexture *>(source.texture.get());
        auto &dst = *static_cast<VKTexture *>(destination.texture.get());
        Private::validateTextureCopyEndpoint("VKBlitPassEncoder::copyTextureToTexture", src, src.getUsage(), src.getCachedArrayLayerCount(), source, copySize, false, false);
        Private::validateTextureCopyEndpoint("VKBlitPassEncoder::copyTextureToTexture", dst, dst.getUsage(), dst.getCachedArrayLayerCount(), destination, copySize, true, false);
        if (copySize.width == 0u || copySize.height == 0u || copySize.depth == 0u)
        {
            return;
        }
        const vk::ImageAspectFlags srcAspect = resolveTextureAspect(src.getFormat(), source.aspect);
        const vk::ImageAspectFlags dstAspect = resolveTextureAspect(dst.getFormat(), destination.aspect);
        if (&src == &dst && source.mipLevel == destination.mipLevel)
        {
            GVM_REQUIRE((srcAspect & dstAspect) == vk::ImageAspectFlags{} ||
                source.origin.z >= destination.origin.z + copySize.depth ||
                destination.origin.z >= source.origin.z + copySize.depth,
                "Texture-to-texture copy cannot overlap subresources within the same texture.");
        }
        validateTextureTransfer(source, copySize);
        validateTextureTransfer(destination, copySize);
        mCommandEncoder->retainTexture(source.texture);
        mCommandEncoder->retainTexture(destination.texture);

        const vk::CommandBuffer cb = mCommandEncoder->getNativeCommandBuffer();
        auto &states = mCommandEncoder->getTaskDependencyResolver();
        const uint32_t srcBaseLayer = resolveImageCopyBaseArrayLayer(&src, source);
        const uint32_t srcLayerCount = resolveImageCopyLayerCount(&src, copySize);
        const uint32_t dstBaseLayer = resolveImageCopyBaseArrayLayer(&dst, destination);
        const uint32_t dstLayerCount = resolveImageCopyLayerCount(&dst, copySize);
        const bool same3D = (&src == &dst) && src.is3D() && (source.mipLevel == destination.mipLevel) &&
            ((srcAspect & dstAspect) != vk::ImageAspectFlags{});
        const vk::ImageLayout srcLayout = same3D ? vk::ImageLayout::eGeneral : vk::ImageLayout::eTransferSrcOptimal;
        const vk::ImageLayout dstLayout = same3D ? vk::ImageLayout::eGeneral : vk::ImageLayout::eTransferDstOptimal;
        if (same3D)
        {
            const TextureAspectFlags combined = (source.aspect == destination.aspect)
                ? TextureAspectFlags(source.aspect) : TextureAspectFlags(TextureAspect::All);
            states.synchronizeTextureSubresources(cb, src, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eCopy,
                vk::AccessFlagBits2::eTransferRead | vk::AccessFlagBits2::eTransferWrite,
                combined, source.mipLevel, 1u, srcBaseLayer, srcLayerCount);
        }
        else
        {
            states.synchronizeTextureSubresources(cb, src, srcLayout, vk::PipelineStageFlagBits2::eCopy,
                vk::AccessFlagBits2::eTransferRead, source.aspect, source.mipLevel, 1u, srcBaseLayer, srcLayerCount);
            states.synchronizeTextureSubresources(cb, dst, dstLayout, vk::PipelineStageFlagBits2::eCopy,
                vk::AccessFlagBits2::eTransferWrite, destination.aspect, destination.mipLevel, 1u, dstBaseLayer, dstLayerCount);
        }
        vk::ImageCopy region = {};
        region.srcSubresource = vk::ImageSubresourceLayers{srcAspect, source.mipLevel, srcBaseLayer, srcLayerCount};
        region.srcOffset = vk::Offset3D{static_cast<int32_t>(source.origin.x),
            static_cast<int32_t>(src.getDimension() == TextureDimension::e1D ? 0u : source.origin.y),
            static_cast<int32_t>(src.is3D() ? source.origin.z : 0u)};
        region.dstSubresource = vk::ImageSubresourceLayers{dstAspect, destination.mipLevel, dstBaseLayer, dstLayerCount};
        region.dstOffset = vk::Offset3D{static_cast<int32_t>(destination.origin.x),
            static_cast<int32_t>(dst.getDimension() == TextureDimension::e1D ? 0u : destination.origin.y),
            static_cast<int32_t>(dst.is3D() ? destination.origin.z : 0u)};
        region.extent = vk::Extent3D{copySize.width,
            (src.getDimension() == TextureDimension::e1D && dst.getDimension() == TextureDimension::e1D) ? 1u : copySize.height,
            (src.is3D() || dst.is3D()) ? copySize.depth : 1u};
        cb.copyImage(src.getNativeImage(), srcLayout, dst.getNativeImage(), dstLayout, region);
        maybeTransitionSampledOnlyTextureToReadOnly(cb, states, *mDevice, mCommandEncoder->getQueue()->getQueueFamilyIndex(),
            dst, destination.aspect, destination.mipLevel, 1u, dstBaseLayer, dstLayerCount);
    }

    void VKBlitPassEncoder::fillBuffer(BufferRange destination, uint8_t value)
    {
        ensureOpen("fillBuffer");
        Private::validateFillBufferRange(destination);
        auto &buffer = *static_cast<VKBuffer *>(destination.buffer.get());
        validateTransferBuffer("fillBuffer", &buffer, destination.offset, destination.size, Private::TransferDirection::Destination);
        if (destination.size == 0u)
        {
            return;
        }
        mCommandEncoder->retainBuffer(destination.buffer);

        const vk::CommandBuffer cb = mCommandEncoder->getNativeCommandBuffer();
        mCommandEncoder->getTaskDependencyResolver().synchronizeBufferRange(cb, buffer, destination.offset, destination.size,
            vk::PipelineStageFlagBits2::eClear, vk::AccessFlagBits2::eTransferWrite);
        cb.fillBuffer(buffer.getNativeBuffer(), destination.offset, destination.size, static_cast<uint32_t>(value) * 0x01010101u);
    }

    void VKBlitPassEncoder::end()
    {
        if (mEnded)
        {
            return;
        }
        ensureOpen("end");
        mCommandEncoder->validateEndPassTimestamp(mTimestampWrites);
        if (mDevice->getInstance()->supportsDebugUtils())
        {
            vkCmdEndDebugUtilsLabelEXT(static_cast<VkCommandBuffer>(mCommandEncoder->getNativeCommandBuffer()));
        }
        mCommandEncoder->writePassTimestamp(mTimestampWrites, false, vk::PipelineStageFlagBits2::eBottomOfPipe);
        mCommandEncoder->notifyPassEnded();
        mTimestampWrites = {};
        mEnded = true;
    }

    void VKBlitPassEncoder::ensureOpen(const char *apiName) const
    {
        (void)apiName;
        GVM_REQUIRE(!mEnded && mDevice != nullptr && mCommandEncoder != nullptr,
            "Vulkan blit pass API was called on an ended pass encoder.");
    }

    void VKBlitPassEncoder::validateTextureTransfer(const ImageCopyTexture &copy, const Extent3D &extent) const
    {
        const auto granularity = mDevice->getCapabilities().getQueueFamilyProperties()[
            mCommandEncoder->getQueue()->getQueueFamilyIndex()].minImageTransferGranularity;
        if (granularity.width == 1u && granularity.height == 1u && granularity.depth == 1u)
        {
            return;
        }
        const auto &texture = *static_cast<VKTexture *>(copy.texture.get());
        GVM_REQUIRE(copy.mipLevel < texture.getMipLevelCount(), "Texture copy mip level exceeds the texture mip count.");
        const auto block = Private::getTextureBlockInfo(texture.getFormat());
        const uint64_t alignment[] = {granularity.width * block.width, granularity.height * block.height, granularity.depth};
        const uint64_t origin[] = {copy.origin.x, texture.getDimension() == TextureDimension::e1D ? 0u : copy.origin.y,
            texture.is3D() ? copy.origin.z : 0u};
        const uint64_t size[] = {extent.width, texture.getDimension() == TextureDimension::e1D ? 1u : extent.height,
            texture.is3D() ? extent.depth : 1u};
        const uint64_t mipSize[] = {eastl::max(1u, texture.getWidth() >> copy.mipLevel),
            eastl::max(1u, texture.getHeight() >> copy.mipLevel), texture.is3D() ? eastl::max(1u, texture.getDepth() >> copy.mipLevel) : 1u};
        for (uint32_t axis = 0u; axis < 3u; ++axis)
        {
            const bool wholeMip = origin[axis] == 0u && size[axis] == mipSize[axis];
            if (alignment[axis] == 0u)
            {
                GVM_REQUIRE(wholeMip, "The selected transfer queue requires whole-mip image copies.");
            }
            else
            {
                GVM_REQUIRE(origin[axis] % alignment[axis] == 0u &&
                    (size[axis] % alignment[axis] == 0u || origin[axis] + size[axis] == mipSize[axis]),
                    "Texture copy region does not satisfy the selected queue family's transfer granularity.");
            }
        }
    }
} // namespace GVM::RHI::Vulkan
