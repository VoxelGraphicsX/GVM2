#pragma once

#include "VKCommon.hpp"

#include <EASTL/string.h>
#include <EASTL/vector.h>

namespace GVM::RHI::Vulkan
{
    class VKBlitPassEncoder final : public BlitPassEncoderImpl
    {
    public:
        VKBlitPassEncoder() = default;
        ~VKBlitPassEncoder() override;

        void init(VKDevice *device, VKCommandEncoder *commandEncoder, const BlitPassDescriptor &descriptor);

        void copyBufferToBuffer(BufferRange source, BufferRange destination) override;
        void copyBufferToTexture(const ImageCopyBuffer &source, const ImageCopyTexture &destination, const Extent3D &copySize) override;
        void copyTextureToBuffer(const ImageCopyTexture &source, const ImageCopyBuffer &destination, const Extent3D &copySize) override;
        /// Records a subresource copy between two compatible Vulkan textures.
        void copyTextureToTexture(const ImageCopyTexture &source, const ImageCopyTexture &destination, const Extent3D &copySize) override;
        void fillBuffer(BufferRange source, uint8_t value) override;
        void end() override;

        void copyNativeBufferToBuffer(vk::Buffer sourceBuffer, uint64_t sourceOffset, BufferRange destination);
        void copyBufferToTexture(
            Buffer source,
            vk::Buffer nativeSourceBuffer,
            uint64_t sourceOffset,
            uint64_t sourceSize,
            const TextureDataLayout &sourceLayout,
            const ImageCopyTexture &destination,
            const Extent3D &copySize);
        void copyTextureToBuffer(
            const ImageCopyTexture &source,
            Buffer destination,
            vk::Buffer nativeDestinationBuffer,
            uint64_t destinationOffset,
            uint64_t destinationSize,
            const TextureDataLayout &destinationLayout,
            const Extent3D &copySize);
        void copyBufferToTextureMipChain(BufferRange source, Texture destination, const eastl::vector<uint64_t> &mipmapOffsetBytes);
        void copyBufferToTextureMipChain(
            Buffer source,
            vk::Buffer nativeSourceBuffer,
            uint64_t sourceOffset,
            uint64_t sourceSize,
            Texture destination,
            const eastl::vector<uint64_t> &mipmapOffsetBytes);

    private:
        void ensureOpen(const char *apiName) const;
        /// Rejects image regions that the selected queue family's transfer granularity cannot execute.
        void validateTextureTransfer(const ImageCopyTexture &texture, const Extent3D &extent) const;

        VKDevice *mDevice = nullptr;
        VKCommandEncoder *mCommandEncoder = nullptr;
        PassTimestampWrites mTimestampWrites = {};
        eastl::string mLabelName;
        bool mEnded = false;
    };
} // namespace GVM::RHI::Vulkan
