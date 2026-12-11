#include "PixelLocalPassAccess.hpp"

namespace GVM::RHI::Private
{
    namespace
    {
        void validateNoPixelLocalReadWriteOverlap(const PixelLocalPassAttachmentAccess &access) noexcept
        {
            GVM_REQUIRE((access.colorReadMask & access.colorWriteMask) == 0u,
                "Pixel-local pass cannot read and write the same color attachment in one phase; call nextPixelLocalPass() first.");
        }
    } // namespace

    uint64_t makePixelLocalColorAttachmentBit(uint32_t colorAttachmentIndex)
    {
        GVM_REQUIRE(colorAttachmentIndex < 64u, "Pixel-local attachment access masks support up to 64 color attachments.");
        return uint64_t{1u} << colorAttachmentIndex;
    }

    uint64_t makeAllPixelLocalColorAttachmentMask(uint32_t colorAttachmentCount)
    {
        GVM_REQUIRE(colorAttachmentCount <= 64u, "Pixel-local attachment access masks support up to 64 color attachments.");
        return colorAttachmentCount == 64u ? ~uint64_t{0u} : ((uint64_t{1u} << colorAttachmentCount) - 1u);
    }

    bool isPixelLocalColorAttachmentRead(const PixelLocalPassAttachmentAccess &access, uint32_t colorAttachmentIndex)
    {
        return colorAttachmentIndex < 64u && (access.colorReadMask & makePixelLocalColorAttachmentBit(colorAttachmentIndex)) != 0u;
    }

    bool isPixelLocalColorAttachmentWritten(const PixelLocalPassAttachmentAccess &access, uint32_t colorAttachmentIndex)
    {
        return colorAttachmentIndex < 64u && (access.colorWriteMask & makePixelLocalColorAttachmentBit(colorAttachmentIndex)) != 0u;
    }

    bool hasExplicitPixelLocalAttachmentAccess(const PixelLocalPassAttachmentAccess &access)
    {
        return access.colorReadMask != 0u || access.colorWriteMask != 0u || access.depthWrite || access.depthRead;
    }

    bool isPixelLocalRenderPipelineDescriptor(const RenderPipelineDescriptor &descriptor)
    {
        if (hasExplicitPixelLocalAttachmentAccess(descriptor.pixelLocalAttachmentAccess) || descriptor.depthStencil.pixelLocal)
        {
            return true;
        }
        for (const ColorTargetState &target : descriptor.fragment.targets)
        {
            if (target.pixelLocal)
            {
                return true;
            }
        }
        return false;
    }

    PixelLocalPassAttachmentAccess derivePixelLocalAttachmentWriteAccessFromRenderPipelineDescriptor(const RenderPipelineDescriptor &descriptor)
    {
        PixelLocalPassAttachmentAccess access = {};
        for (uint32_t i = 0u; i < descriptor.fragment.targets.size(); ++i)
        {
            if (descriptor.fragment.targets[i].writeMask != ColorWriteMask::None)
            {
                access.colorWriteMask |= makePixelLocalColorAttachmentBit(i);
            }
        }
        access.depthWrite = descriptor.depthStencil.format != TextureFormat::Undefined && descriptor.depthStencil.depthWriteEnabled;
        access.depthRead = descriptor.depthStencil.format != TextureFormat::Undefined && descriptor.depthStencil.depthTestEnabled;
        return access;
    }

    void mergePixelLocalPassAttachmentAccess(PixelLocalPassAttachmentAccess &destination, const PixelLocalPassAttachmentAccess &source)
    {
        destination.colorReadMask |= source.colorReadMask;
        destination.colorWriteMask |= source.colorWriteMask;
        destination.depthWrite = destination.depthWrite || source.depthWrite;
        destination.depthRead = destination.depthRead || source.depthRead;
    }

    void PixelLocalPassAccessBuilder::appendTask(const PixelLocalPassAttachmentAccess &access)
    {
        validateNoPixelLocalReadWriteOverlap(access);
        ensurePass();
        PixelLocalPassAttachmentAccess merged = mPasses.back();
        mergePixelLocalPassAttachmentAccess(merged, access);
        validateNoPixelLocalReadWriteOverlap(merged);
        mPasses.back() = merged;
    }

    void PixelLocalPassAccessBuilder::nextPass()
    {
        ensurePass();
        mPasses.emplace_back();
    }

    eastl::vector<PixelLocalPassAttachmentAccess> PixelLocalPassAccessBuilder::finish()
    {
        ensurePass();
        return mPasses;
    }

    void PixelLocalPassAccessBuilder::ensurePass()
    {
        if (mPasses.empty())
        {
            mPasses.emplace_back();
        }
    }

    eastl::vector<PixelLocalPassAttachmentAccess> normalizePixelLocalPassAttachmentAccesses(
        uint32_t colorAttachmentCount,
        bool hasDepthAttachment,
        bool pixelLocalEnabled,
        uint32_t passCount,
        const eastl::vector<PixelLocalPassAttachmentAccess> &attachmentAccesses)
    {
        const uint32_t resolvedPassCount = passCount == 0u ? 1u : passCount;
        if (pixelLocalEnabled)
        {
            GVM_REQUIRE(attachmentAccesses.size() == resolvedPassCount,
                "Pixel-local render passes require one exact attachmentAccesses entry for each declared pass.");
            return attachmentAccesses;
        }

        eastl::vector<PixelLocalPassAttachmentAccess> normalized;
        normalized.reserve(resolvedPassCount);
        if (attachmentAccesses.empty())
        {
            const PixelLocalPassAttachmentAccess compat = {0u, makeAllPixelLocalColorAttachmentMask(colorAttachmentCount), hasDepthAttachment, hasDepthAttachment};
            normalized.assign(resolvedPassCount, compat);
            return normalized;
        }
        for (uint32_t i = 0u; i < resolvedPassCount; ++i)
        {
            normalized.push_back(i < attachmentAccesses.size() ? attachmentAccesses[i] : PixelLocalPassAttachmentAccess{});
        }
        return normalized;
    }

    bool colorAttachmentWillBeReadBeforeNextWrite(
        const eastl::vector<PixelLocalPassAttachmentAccess> &attachmentAccesses,
        uint32_t startPassIndex,
        uint32_t colorAttachmentIndex)
    {
        for (uint32_t i = startPassIndex; i < attachmentAccesses.size(); ++i)
        {
            if (isPixelLocalColorAttachmentRead(attachmentAccesses[i], colorAttachmentIndex))
            {
                return true;
            }
            if (isPixelLocalColorAttachmentWritten(attachmentAccesses[i], colorAttachmentIndex))
            {
                return false;
            }
        }
        return false;
    }
} // namespace GVM::RHI::Private
