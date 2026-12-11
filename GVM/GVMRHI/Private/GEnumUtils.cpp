#include "GEnumUtils.hpp"
#include "TextureFormatTable.hpp"
#include <GVMRHI/GVMAssert.hpp>

namespace GVM::RHI::Private
{
    uint32_t resolveIndirectDrawStride(const BufferRange &range, uint32_t count, uint32_t stride, bool indexed)
    {
        const uint32_t commandSize = indexed ? sizeof(IndirectIndexedRenderCommand) : sizeof(IndirectRenderCommand);
        const uint32_t resolved = stride == 0 ? commandSize : stride;
        GVM_REQUIRE(resolved >= commandSize && resolved % 4u == 0u,
            "Indirect draw stride must cover one native command and be aligned to four bytes.");
        GVM_REQUIRE(count == 0u || (uint64_t(count - 1u) * resolved + commandSize <= range.size),
            "Indirect draw commands exceed their captured buffer range.");
        return resolved;
    }

    uint64_t getTextureBlockWidth(TextureFormat format)
    {
        const uint32_t index = static_cast<uint32_t>(format);
        return index < TextureFormatCount ? TextureFormatTable[index].blockWidth : 1u;
    }

    uint64_t getTextureBlockHeight(TextureFormat format)
    {
        const uint32_t index = static_cast<uint32_t>(format);
        return index < TextureFormatCount ? TextureFormatTable[index].blockHeight : 1u;
    }

    uint64_t tryGetTextureBytesPerBlock(TextureFormat format) noexcept
    {
        const uint32_t index = static_cast<uint32_t>(format);
        return index < TextureFormatCount ? TextureFormatTable[index].bytesPerBlock : 0u;
    }

    uint64_t getTextureBytesPerBlock(TextureFormat format)
    {
        const uint64_t bytes = tryGetTextureBytesPerBlock(format);
        GVM_REQUIRE(bytes != 0u, "Unsupported texture format.");
        return bytes;
    }

    BlockInfo getTextureBlockInfo(TextureFormat format)
    {
        return {.width = getTextureBlockWidth(format), .height = getTextureBlockHeight(format), .bytes = getTextureBytesPerBlock(format)};
    }

    uint64_t getIndexBufferElementStorageSizeFromFormat(IndexFormat format)
    {
        switch (format)
        {
        case IndexFormat::Uint16: return 2u;
        case IndexFormat::Uint32: return 4u;
        default:
            GVM_FATAL("Unsupported index format.");
        }
    }

    GVM::RHI::TextureViewDimension getTextureViewDimension(GVM::RHI::TextureDimension dim, uint32_t arrayLayers)
    {
        switch (dim)
        {
        case TextureDimension::e1D: return TextureViewDimension::e1D;
        case TextureDimension::e2D: return arrayLayers > 1u ? TextureViewDimension::e2DArray : TextureViewDimension::e2D;
        case TextureDimension::e3D: return TextureViewDimension::e3D;
        default:
            GVM_FATAL("Unsupported texture dimension.");
        }
    }

    bool isDepthFormat(TextureFormat format)
    {
        const uint32_t index = static_cast<uint32_t>(format);
        return index < TextureFormatCount && TextureFormatTable[index].isDepth;
    }

    bool hasStencilAspect(TextureFormat format)
    {
        const uint32_t index = static_cast<uint32_t>(format);
        return index < TextureFormatCount && TextureFormatTable[index].hasStencil;
    }

    bool isDepthStencilFormat(TextureFormat format)
    {
        return isDepthFormat(format) || hasStencilAspect(format);
    }

    TextureSampleType getTextureSampleType(TextureFormat format)
    {
        switch (format)
        {
        case TextureFormat::R8Uint:
        case TextureFormat::R16Uint:
        case TextureFormat::RG8Uint:
        case TextureFormat::R32Uint:
        case TextureFormat::RG16Uint:
        case TextureFormat::RGBA8Uint:
        case TextureFormat::RGB10A2Uint:
        case TextureFormat::RG32Uint:
        case TextureFormat::RGBA16Uint:
        case TextureFormat::RGBA32Uint:
            return TextureSampleType::Uint;
        case TextureFormat::R8Sint:
        case TextureFormat::R16Sint:
        case TextureFormat::RG8Sint:
        case TextureFormat::R32Sint:
        case TextureFormat::RG16Sint:
        case TextureFormat::RGBA8Sint:
        case TextureFormat::RG32Sint:
        case TextureFormat::RGBA16Sint:
        case TextureFormat::RGBA32Sint:
            return TextureSampleType::Sint;
        default:
            return isDepthFormat(format) ? TextureSampleType::Depth : TextureSampleType::Float;
        }
    }
} // namespace GVM::RHI::Private
