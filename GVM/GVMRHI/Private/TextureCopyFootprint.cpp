#include "TextureCopyFootprint.hpp"

#include "GEnumUtils.hpp"

namespace GVM::RHI::Private
{
    namespace
    {
        uint64_t mulChecked(uint64_t left, uint64_t right) noexcept
        {
            GVM_REQUIRE(right == 0u || left <= ~uint64_t(0) / right, "Texture transfer byte size overflow.");
            return left * right;
        }

        uint64_t addChecked(uint64_t left, uint64_t right) noexcept
        {
            GVM_REQUIRE(left <= ~uint64_t(0) - right, "Texture transfer byte size overflow.");
            return left + right;
        }

        uint64_t alignChecked(uint64_t value, uint64_t alignment) noexcept
        {
            if (alignment <= 1u)
            {
                return value;
            }
            const uint64_t rem = value % alignment;
            return addChecked(value, rem == 0u ? 0u : alignment - rem);
        }
    } // namespace

    TextureCopyFootprint computeTextureCopyFootprint(
        const char *,
        TextureFormat format,
        const TextureDataLayout &layout,
        const Extent3D &size,
        uint64_t stagingRowAlignment)
    {
        GVM_REQUIRE((layout.offset % 4u) == 0u, "Texture transfer layout.offset must be a multiple of 4 bytes.");

        const BlockInfo blockInfo = getTextureBlockInfo(format);
        const uint32_t blocksX = static_cast<uint32_t>((static_cast<uint64_t>(size.width) + blockInfo.width - 1u) / blockInfo.width);
        const uint32_t blocksY = static_cast<uint32_t>((static_cast<uint64_t>(size.height) + blockInfo.height - 1u) / blockInfo.height);
        const uint64_t tightRowBytes = static_cast<uint64_t>(blocksX) * blockInfo.bytes;
        const uint64_t bytesPerRow = layout.bytesPerRow != 0u ? layout.bytesPerRow : tightRowBytes;
        const uint64_t rowsPerImage = layout.rowsPerImage != 0u ? layout.rowsPerImage : blocksY;

        GVM_REQUIRE(bytesPerRow >= tightRowBytes, "Texture transfer bytesPerRow is smaller than tightly packed row size.");
        GVM_REQUIRE((bytesPerRow % blockInfo.bytes) == 0u, "Texture transfer bytesPerRow must be a multiple of texel-block bytes.");
        GVM_REQUIRE(rowsPerImage >= blocksY, "Texture transfer rowsPerImage is smaller than block row count.");

        const uint64_t bytesPerImage = mulChecked(rowsPerImage, bytesPerRow);
        const uint64_t minimumDataBytes = addChecked(
            addChecked(
                addChecked(layout.offset, mulChecked(size.depth != 0u ? size.depth - 1u : 0u, bytesPerImage)),
                mulChecked(blocksY != 0u ? blocksY - 1u : 0u, bytesPerRow)),
            tightRowBytes);
        const uint64_t stagingBytesPerRow = alignChecked(bytesPerRow, stagingRowAlignment);
        GVM_REQUIRE(stagingBytesPerRow <= uint64_t(0xffffffffu), "Texture transfer row stride exceeds 32-bit range.");
        const uint64_t stagingBytesPerImage = mulChecked(rowsPerImage, stagingBytesPerRow);
        const uint64_t stagingBytes = mulChecked(stagingBytesPerImage, size.depth);

        return {
            .blocksX = blocksX,
            .blocksY = blocksY,
            .tightRowBytes = tightRowBytes,
            .bytesPerRow = bytesPerRow,
            .rowsPerImage = rowsPerImage,
            .bytesPerImage = bytesPerImage,
            .minimumDataBytes = minimumDataBytes,
            .stagingBytesPerRow = stagingBytesPerRow,
            .stagingBytesPerImage = stagingBytesPerImage,
            .stagingBytes = stagingBytes,
        };
    }
} // namespace GVM::RHI::Private
