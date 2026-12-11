#include "BlitPassValidation.hpp"
#include "GEnumUtils.hpp"

#include <EASTL/algorithm.h>

namespace GVM::RHI::Private
{
    void validateTransferBufferRange(const char *, const BufferImpl *buffer, BufferUsageFlags usage, uint64_t offset, uint64_t size, TransferDirection direction)
    {
        GVM_REQUIRE(buffer != nullptr, "Transfer buffer operation requires a valid buffer.");
        const BufferUsageFlags permittedUsage = direction == TransferDirection::Source
            ? (BufferUsage::CopySrc | BufferUsage::MapWrite)
            : (BufferUsage::CopyDst | BufferUsage::MapRead | BufferUsage::QueryResolve);
        GVM_REQUIRE((usage & permittedUsage) != 0u, "Transfer buffer lacks required CopySrc/CopyDst usage.");
        const uint64_t bufferSize = buffer->getStorageSize();
        GVM_REQUIRE(offset <= bufferSize && size <= bufferSize - offset, "Transfer range exceeds buffer bounds.");
    }

    void validateFillBufferRange(const BufferRange &destination)
    {
        GVM_REQUIRE(!destination.buffer.isNull() && destination.offset % 4u == 0u && destination.size % 4u == 0u,
            "fillBuffer requires a valid buffer and 4-byte aligned offset and size.");
    }

    void validateTextureCopyAspect(const char *, TextureFormat format, TextureAspectFlags aspect, bool rejectPartialCombinedAspect)
    {
        (void)rejectPartialCombinedAspect;
        const bool hasDepth = isDepthFormat(format);
        GVM_REQUIRE(!hasStencilAspect(format) && aspect != TextureAspect::StencilOnly,
            "Stencil texture formats and aspects are not supported yet.");
        GVM_REQUIRE(aspect == TextureAspect::All || aspect == TextureAspect::DepthOnly,
            "Unsupported TextureAspect mask.");
        GVM_REQUIRE(aspect != TextureAspect::DepthOnly || hasDepth, "DepthOnly aspect requires a depth format.");
    }

    void validateTextureCopyEndpoint(
        const char *apiName,
        const TextureImpl &texture,
        TextureUsageFlags usage,
        uint32_t arrayLayerCount,
        const ImageCopyTexture &endpoint,
        const Extent3D &copySize,
        bool isDestination,
        bool validateAspect)
    {
        const TextureUsageFlags requiredUsage = isDestination ? TextureUsage::CopyDst : TextureUsage::CopySrc;
        GVM_REQUIRE((usage & requiredUsage) != 0u, "Texture copy endpoint lacks required CopySrc/CopyDst usage.");
        if (validateAspect)
        {
            validateTextureCopyAspect(apiName, texture.getFormat(), endpoint.aspect, true);
        }
        GVM_REQUIRE(endpoint.mipLevel < texture.getMipLevelCount(), "Texture copy mip level exceeds mipLevelCount.");
        if (copySize.width == 0u || copySize.height == 0u || copySize.depth == 0u)
        {
            return;
        }
        const uint32_t mipWidth = eastl::max(1u, texture.getWidth() >> endpoint.mipLevel);
        const uint32_t mipHeight = texture.getDimension() == TextureDimension::e1D ? 1u : eastl::max(1u, texture.getHeight() >> endpoint.mipLevel);
        GVM_REQUIRE(endpoint.origin.x <= mipWidth && copySize.width <= mipWidth - endpoint.origin.x &&
            endpoint.origin.y <= mipHeight && copySize.height <= mipHeight - endpoint.origin.y,
            "Texture copy extent exceeds mip level bounds.");
        if (texture.getDimension() == TextureDimension::e3D)
        {
            const uint32_t mipDepth = eastl::max(1u, texture.getDepth() >> endpoint.mipLevel);
            GVM_REQUIRE(endpoint.origin.z <= mipDepth && copySize.depth <= mipDepth - endpoint.origin.z,
                "3D texture copy depth extent exceeds mip level bounds.");
        }
        else
        {
            GVM_REQUIRE(endpoint.origin.z <= arrayLayerCount && copySize.depth <= arrayLayerCount - endpoint.origin.z,
                "Texture copy array layer range exceeds arrayLayerCount.");
        }
    }
} // namespace GVM::RHI::Private
