#include "PassResourceAccess.hpp"

namespace GVM::Core::Private
{
    PassResourceAccess PassResourceAccess::buffer(RHI::BufferRange range, bool writes)
    {
        return {range.buffer.get(), range.offset, range.size, writes};
    }

    PassResourceAccess PassResourceAccess::texture(RHI::TextureView view, bool writes)
    {
        if (view.isNull())
        {
            return {nullptr, 0, UINT64_MAX, writes, true};
        }
        const auto desc = view->getViewDescriptor();
        return textureRange(
            view->getSourceTexture(),
            writes,
            desc.baseMipLevel,
            desc.mipLevelCount,
            desc.baseArrayLayer,
            desc.arrayLayerCount,
            desc.aspect);
    }

    PassResourceAccess PassResourceAccess::textureRange(const RHI::TextureImpl *texture, bool writes,
        uint32_t baseMipLevel, uint32_t mipLevelCount,
        uint32_t baseArrayLayer, uint32_t arrayLayerCount,
        RHI::TextureAspectFlags aspect)
    {
        return {
            texture,
            0,
            UINT64_MAX,
            writes,
            true,
            baseMipLevel,
            mipLevelCount,
            baseArrayLayer,
            arrayLayerCount,
            aspect,
        };
    }

    namespace
    {
        /** Computes the exclusive end of a texture mip or layer subrange, treating count == 0 as unbounded. */
        uint64_t textureSubrangeEnd(uint32_t base, uint32_t count) noexcept
        {
            return count == 0u ? UINT64_MAX : static_cast<uint64_t>(base) + count;
        }

        /** Reports whether two texture mip or layer subranges intersect. */
        bool textureSubrangesOverlap(uint32_t aBase, uint32_t aCount, uint32_t bBase, uint32_t bCount) noexcept
        {
            return static_cast<uint64_t>(aBase) < textureSubrangeEnd(bBase, bCount) &&
                static_cast<uint64_t>(bBase) < textureSubrangeEnd(aBase, aCount);
        }

        /** Reports whether [outerBase, outerBase + outerCount) completely contains [innerBase, innerBase + innerCount). */
        bool textureSubrangeCovers(uint32_t outerBase, uint32_t outerCount, uint32_t innerBase, uint32_t innerCount) noexcept
        {
            return outerBase <= innerBase &&
                textureSubrangeEnd(outerBase, outerCount) >= textureSubrangeEnd(innerBase, innerCount);
        }
    } // namespace

    bool PassResourceAccess::conflicts(const PassResourceAccess &other) const
    {
        if (resource != other.resource || (!writes && !other.writes))
        {
            return false;
        }
        if (isTexture || other.isTexture)
        {
            if (isTexture != other.isTexture)
            {
                return true;
            }
            const bool aspectMatches = aspect == RHI::TextureAspect::All ||
                other.aspect == RHI::TextureAspect::All ||
                (aspect & other.aspect) != 0;
            return aspectMatches &&
                textureSubrangesOverlap(baseMipLevel, mipLevelCount, other.baseMipLevel, other.mipLevelCount) &&
                textureSubrangesOverlap(baseArrayLayer, arrayLayerCount, other.baseArrayLayer, other.arrayLayerCount);
        }
        if (size == 0 || other.size == 0)
        {
            return false;
        }
        return offset <= other.offset ? other.offset - offset < size : offset - other.offset < other.size;
    }

    bool PassResourceAccess::coversRange(const PassResourceAccess &inner) const
    {
        if (resource == nullptr || resource != inner.resource)
        {
            return false;
        }
        if (isTexture || inner.isTexture)
        {
            if (!isTexture || !inner.isTexture)
            {
                return false;
            }
            const bool aspectCovers = aspect == RHI::TextureAspect::All ||
                (inner.aspect != RHI::TextureAspect::All && (aspect & inner.aspect) == inner.aspect);
            return aspectCovers &&
                textureSubrangeCovers(baseMipLevel, mipLevelCount, inner.baseMipLevel, inner.mipLevelCount) &&
                textureSubrangeCovers(baseArrayLayer, arrayLayerCount, inner.baseArrayLayer, inner.arrayLayerCount);
        }
        if (size == 0 || inner.size == 0 || offset > inner.offset)
        {
            return false;
        }
        const uint64_t delta = inner.offset - offset;
        return delta <= size && inner.size <= size - delta;
    }
}
