#pragma once
#include <GVMRHI/GVMRHI.hpp>
namespace GVM::RHI::Private
{

    struct BlockInfo
    {
        uint64_t width;  // texels per block in X
        uint64_t height; // texels per block in Y
        uint64_t bytes;  // bytes per block
        // bool compressed; // BC/ASTC/etc
    };

    // https://stackoverflow.com/questions/56285630/how-to-set-bytesperrow-parameter-in-replaceregion-when-texture-format-is-compres
    GVM_RHI_API uint64_t getTextureBlockWidth(TextureFormat format);
    GVM_RHI_API uint64_t getTextureBlockHeight(TextureFormat format);
    /** Returns bytes per texel block when format has a portable host block size, or zero otherwise. */
    GVM_RHI_API uint64_t tryGetTextureBytesPerBlock(TextureFormat format) noexcept;
    GVM_RHI_API uint64_t getTextureBytesPerBlock(TextureFormat format);
    GVM_RHI_API BlockInfo getTextureBlockInfo(TextureFormat format);
    GVM_RHI_API uint64_t getIndexBufferElementStorageSizeFromFormat(IndexFormat format);
    /** Resolves native draw-command packing and rejects strides or command counts exceeding a captured range. */
    GVM_RHI_API uint32_t resolveIndirectDrawStride(const BufferRange &range, uint32_t count, uint32_t stride, bool indexed);
    GVM_RHI_API GVM::RHI::TextureViewDimension getTextureViewDimension(GVM::RHI::TextureDimension dim, uint32_t arrayLayers);
    GVM_RHI_API bool isDepthFormat(TextureFormat format);
    /** Returns whether the format carries a stencil aspect. */
    GVM_RHI_API bool hasStencilAspect(TextureFormat format);
    /** Returns whether the format carries a depth or stencil aspect. */
    GVM_RHI_API bool isDepthStencilFormat(TextureFormat format);
    /** Returns the shader scalar class required when sampling a view of the supplied format. */
    GVM_RHI_API TextureSampleType getTextureSampleType(TextureFormat format);

} // namespace GVM::RHI::Private
