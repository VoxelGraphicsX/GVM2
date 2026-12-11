#include "VKRenderPassFramebufferCache.hpp"

#include "VKDiagnostics.hpp"
#include "VKEnumUtils.hpp"
#include "VKTexture.hpp"
#include "Private/PixelLocalPassAccess.hpp"
#include "Private/RHIHashXXH64.hpp"

#include <EASTL/algorithm.h>

namespace GVM::RHI::Vulkan
{
    namespace CacheDetail
    {
        uint64_t hashRenderPassSignature(
            const eastl::vector<RenderPassAttachmentSignature> &colorAttachments,
            const RenderPassAttachmentSignature &depthStencilAttachment,
            uint32_t pixelLocalPassCount,
            const eastl::vector<PixelLocalPassAttachmentAccess> &pixelLocalAttachmentAccesses)
        {
            GVM::RHI::Detail::XXH64State state;
            state.updatePod(static_cast<uint64_t>(colorAttachments.size()));
            for (const RenderPassAttachmentSignature &a : colorAttachments)
            {
                state.updateEnum(a.format);
                state.updateEnum(a.loadOp);
                state.updateEnum(a.storeOp);
                state.updatePod(a.pixelLocal);
            }
            state.updateEnum(depthStencilAttachment.format);
            state.updateEnum(depthStencilAttachment.loadOp);
            state.updateEnum(depthStencilAttachment.storeOp);
            state.updatePod(depthStencilAttachment.pixelLocal);
            state.updatePod(pixelLocalPassCount);
            state.updatePod(static_cast<uint64_t>(pixelLocalAttachmentAccesses.size()));
            for (const PixelLocalPassAttachmentAccess &access : pixelLocalAttachmentAccesses)
            {
                state.updatePod(access.colorReadMask);
                state.updatePod(access.colorWriteMask);
                state.updatePod(access.depthWrite);
            }
            return state.digest();
        }

        uint64_t hashPipelineRenderPassSignature(const PipelineCompatibleRenderPassSignature &signature)
        {
            GVM::RHI::Detail::XXH64State state;
            state.updatePod(static_cast<uint64_t>(signature.colorAttachments.size()));
            for (const RenderPassAttachmentSignature &a : signature.colorAttachments)
            {
                state.updateEnum(a.format);
                state.updatePod(a.pixelLocal);
            }
            state.updateEnum(signature.depthStencilAttachment.format);
            state.updatePod(signature.depthStencilAttachment.pixelLocal);
            state.updatePod(signature.pixelLocalEnabled);
            state.updatePod(signature.pixelLocalAttachmentAccess.colorReadMask);
            state.updatePod(signature.pixelLocalAttachmentAccess.colorWriteMask);
            state.updatePod(signature.pixelLocalAttachmentAccess.depthWrite);
            return state.digest();
        }

        uint64_t hashFramebufferSignature(
            vk::RenderPass renderPass, const eastl::vector<vk::ImageView> &attachments, uint32_t width, uint32_t height, uint32_t layers)
        {
            GVM::RHI::Detail::XXH64State state;
            const VkRenderPass nativePass = static_cast<VkRenderPass>(renderPass);
            state.updatePod(nativePass);
            state.updatePod(static_cast<uint64_t>(attachments.size()));
            for (vk::ImageView attachment : attachments)
            {
                const VkImageView nativeView = static_cast<VkImageView>(attachment);
                state.updatePod(nativeView);
            }
            state.updatePod(width);
            state.updatePod(height);
            state.updatePod(layers);
            return state.digest();
        }
    } // namespace CacheDetail

    namespace
    {
        constexpr eastl::string_view DeviceLogCategory = "gvmrhi.vulkan.device";
        constexpr vk::PipelineStageFlags kDepthTestStages =
            vk::PipelineStageFlagBits::eEarlyFragmentTests | vk::PipelineStageFlagBits::eLateFragmentTests;

        /** Stage and access masks paired together for Vulkan subpass dependency synthesis. */
        struct StageAccessMask
        {
            vk::PipelineStageFlags stages = {};
            vk::AccessFlags access = {};
        };

        /** Transition hazard between two pixel-local subpasses. */
        struct PixelLocalSubpassTransitionHazard
        {
            uint32_t sourcePass = 0u;
            uint32_t destinationPass = 0u;
            PixelLocalPassAttachmentAccess hazards;
        };

        /** Computes Vulkan pipeline stage and access masks for a combination of input-read, color-write, depth-write, and depth-read uses. */
        StageAccessMask makeStageAccessMask(bool inputRead, bool colorWrite, bool depthWrite, bool includeColorReadOnWrite, bool depthRead = false)
        {
            StageAccessMask mask;
            if (inputRead)
            {
                mask.stages |= vk::PipelineStageFlagBits::eFragmentShader;
                mask.access |= vk::AccessFlagBits::eInputAttachmentRead;
            }
            if (colorWrite)
            {
                mask.stages |= vk::PipelineStageFlagBits::eColorAttachmentOutput;
                mask.access |= vk::AccessFlagBits::eColorAttachmentWrite | (includeColorReadOnWrite ? vk::AccessFlags(vk::AccessFlagBits::eColorAttachmentRead) : vk::AccessFlags{});
            }
            if (depthWrite)
            {
                mask.stages |= kDepthTestStages;
                mask.access |= vk::AccessFlagBits::eDepthStencilAttachmentWrite;
            }
            if (depthRead)
            {
                mask.stages |= kDepthTestStages;
                mask.access |= vk::AccessFlagBits::eDepthStencilAttachmentRead;
            }
            return mask;
        }

        /** Resolves the optimal attachment layout for a color or depth-stencil format. */
        vk::ImageLayout resolveAttachmentLayout(TextureFormat format)
        {
            return isDepthStencilFormat(format) ? vk::ImageLayout::eDepthStencilAttachmentOptimal : vk::ImageLayout::eColorAttachmentOptimal;
        }

        /** Resolves the initial attachment layout declared to Vulkan before its first subpass use. */
        vk::ImageLayout resolveAttachmentInitialLayout(TextureFormat format, LoadOp loadOp)
        {
            return loadOp == LoadOp::Load ? resolveAttachmentLayout(format) : vk::ImageLayout::eUndefined;
        }

        /** Augments the first pass access mask with implicit attachment writes performed by LoadOp::Clear. */
        eastl::vector<PixelLocalPassAttachmentAccess> resolveEffectivePixelLocalPassAttachmentAccesses(
            const eastl::vector<CacheDetail::RenderPassAttachmentSignature> &colorAttachments,
            const CacheDetail::RenderPassAttachmentSignature &depthStencilAttachment,
            const eastl::vector<PixelLocalPassAttachmentAccess> &attachmentAccesses)
        {
            eastl::vector<PixelLocalPassAttachmentAccess> effective = attachmentAccesses;
            if (effective.empty())
            {
                return effective;
            }
            for (uint32_t i = 0u; i < colorAttachments.size(); ++i)
            {
                if (colorAttachments[i].loadOp == LoadOp::Clear)
                {
                    effective.front().colorWriteMask |= Private::makePixelLocalColorAttachmentBit(i);
                }
            }
            if (depthStencilAttachment.format != TextureFormat::Undefined && depthStencilAttachment.loadOp == LoadOp::Clear)
            {
                effective.front().depthWrite = true;
            }
            return effective;
        }

        /** Merges hazard flags for a (sourcePass -> destinationPass) transition edge. */
        void mergeTransitionHazard(
            eastl::vector<PixelLocalSubpassTransitionHazard> &transitions,
            uint32_t sourcePass, uint32_t destinationPass, const PixelLocalPassAttachmentAccess &hazards)
        {
            if (hazards.colorReadMask == 0u && hazards.colorWriteMask == 0u && !hazards.depthWrite && !hazards.depthRead)
            {
                return;
            }
            for (PixelLocalSubpassTransitionHazard &t : transitions)
            {
                if (t.sourcePass == sourcePass && t.destinationPass == destinationPass)
                {
                    t.hazards.colorReadMask |= hazards.colorReadMask;
                    t.hazards.colorWriteMask |= hazards.colorWriteMask;
                    t.hazards.depthWrite = t.hazards.depthWrite || hazards.depthWrite;
                    t.hazards.depthRead = t.hazards.depthRead || hazards.depthRead;
                    return;
                }
            }
            transitions.push_back({sourcePass, destinationPass, hazards});
        }

        /** Computes all inter-subpass read/write transition hazards across color and depth attachments. */
        eastl::vector<PixelLocalSubpassTransitionHazard> resolvePixelLocalSubpassTransitionHazards(
            const eastl::vector<CacheDetail::RenderPassAttachmentSignature> &colorAttachments,
            const CacheDetail::RenderPassAttachmentSignature &depthStencilAttachment,
            const eastl::vector<PixelLocalPassAttachmentAccess> &attachmentAccesses)
        {
            constexpr uint32_t InvalidPass = static_cast<uint32_t>(-1);
            eastl::vector<PixelLocalSubpassTransitionHazard> transitions;
            transitions.reserve(attachmentAccesses.size());
            for (uint32_t c = 0u; c < colorAttachments.size(); ++c)
            {
                const uint64_t bit = Private::makePixelLocalColorAttachmentBit(c);
                uint32_t prevPass = InvalidPass;
                for (uint32_t p = 0u; p < attachmentAccesses.size(); ++p)
                {
                    const auto &cur = attachmentAccesses[p];
                    if (((cur.colorReadMask | cur.colorWriteMask) & bit) == 0u)
                    {
                        continue;
                    }
                    if (prevPass != InvalidPass)
                    {
                        const auto &prev = attachmentAccesses[prevPass];
                        mergeTransitionHazard(transitions, prevPass, p, {
                            .colorReadMask = (prev.colorReadMask & cur.colorWriteMask) & bit,
                            .colorWriteMask = (prev.colorWriteMask & (cur.colorReadMask | cur.colorWriteMask)) & bit,
                            .depthWrite = false});
                    }
                    prevPass = p;
                }
            }
            if (depthStencilAttachment.format != TextureFormat::Undefined)
            {
                uint32_t prevPass = InvalidPass;
                for (uint32_t p = 0u; p < attachmentAccesses.size(); ++p)
                {
                    const auto &cur = attachmentAccesses[p];
                    if (!cur.depthWrite && !cur.depthRead)
                    {
                        continue;
                    }
                    if (prevPass != InvalidPass)
                    {
                        const auto &prev = attachmentAccesses[prevPass];
                        const bool hasWriteHazard = prev.depthWrite && (cur.depthWrite || cur.depthRead);
                        const bool hasWarHazard = prev.depthRead && cur.depthWrite;
                        if (hasWriteHazard || hasWarHazard)
                        {
                            mergeTransitionHazard(transitions, prevPass, p, {
                                .depthWrite = hasWriteHazard,
                                .depthRead = hasWarHazard});
                        }
                    }
                    prevPass = p;
                }
            }
            return transitions;
        }

        /** Finds the final subpass that reads or writes each color and depth attachment. */
        eastl::vector<PixelLocalPassAttachmentAccess> resolveLastUseAccessByPass(
            const eastl::vector<CacheDetail::RenderPassAttachmentSignature> &colorAttachments,
            const CacheDetail::RenderPassAttachmentSignature &depthStencilAttachment,
            const eastl::vector<PixelLocalPassAttachmentAccess> &attachmentAccesses)
        {
            eastl::vector<PixelLocalPassAttachmentAccess> lastUse(attachmentAccesses.size());
            if (attachmentAccesses.empty())
            {
                return lastUse;
            }
            for (uint32_t c = 0u; c < colorAttachments.size(); ++c)
            {
                const uint64_t bit = Private::makePixelLocalColorAttachmentBit(c);
                for (size_t p = attachmentAccesses.size(); p-- > 0u;)
                {
                    const uint64_t r = attachmentAccesses[p].colorReadMask & bit;
                    const uint64_t w = attachmentAccesses[p].colorWriteMask & bit;
                    if (r != 0u || w != 0u)
                    {
                        lastUse[p].colorReadMask |= r;
                        lastUse[p].colorWriteMask |= w;
                        break;
                    }
                }
            }
            if (depthStencilAttachment.format != TextureFormat::Undefined)
            {
                for (size_t p = attachmentAccesses.size(); p-- > 0u;)
                {
                    if (attachmentAccesses[p].depthWrite || attachmentAccesses[p].depthRead)
                    {
                        lastUse[p].depthWrite = attachmentAccesses[p].depthWrite;
                        lastUse[p].depthRead = attachmentAccesses[p].depthRead;
                        break;
                    }
                }
            }
            return lastUse;
        }

        /** Builds a VkRenderPass for an ordinary or multi-subpass pixel-local render pass signature. */
        vk::UniqueRenderPass createCachedRenderPass(
            vk::Device device,
            const eastl::vector<CacheDetail::RenderPassAttachmentSignature> &colorAttachments,
            const CacheDetail::RenderPassAttachmentSignature &depthStencilAttachment,
            uint32_t pixelLocalPassCount, bool pixelLocalEnabled,
            const eastl::vector<PixelLocalPassAttachmentAccess> &pixelLocalAttachmentAccesses)
        {
            const bool hasDepth = depthStencilAttachment.format != TextureFormat::Undefined;
            eastl::vector<vk::AttachmentDescription> attachments;
            attachments.reserve(colorAttachments.size() + (hasDepth ? 1u : 0u));
            const uint32_t renderPassCount = pixelLocalPassCount == 0u ? 1u : pixelLocalPassCount;
            const eastl::vector<PixelLocalPassAttachmentAccess> accesses = CacheDetail::normalizeVulkanPixelLocalAttachmentAccesses(
                colorAttachments, depthStencilAttachment, pixelLocalEnabled, renderPassCount, pixelLocalAttachmentAccesses);
            const eastl::vector<PixelLocalPassAttachmentAccess> effective =
                resolveEffectivePixelLocalPassAttachmentAccesses(colorAttachments, depthStencilAttachment, accesses);

            for (const CacheDetail::RenderPassAttachmentSignature &c : colorAttachments)
            {
                attachments.push_back({{}, translateTextureFormat(c.format), vk::SampleCountFlagBits::e1,
                    translateLoadOp(c.loadOp), translateStoreOp(c.storeOp), vk::AttachmentLoadOp::eDontCare, vk::AttachmentStoreOp::eDontCare,
                    resolveAttachmentInitialLayout(c.format, c.loadOp), resolveAttachmentLayout(c.format)});
            }
            uint32_t depthIndex = VK_ATTACHMENT_UNUSED;
            if (hasDepth)
            {
                depthIndex = static_cast<uint32_t>(attachments.size());
                attachments.push_back({{}, translateTextureFormat(depthStencilAttachment.format), vk::SampleCountFlagBits::e1,
                    translateLoadOp(depthStencilAttachment.loadOp), translateStoreOp(depthStencilAttachment.storeOp),
                    translateLoadOp(depthStencilAttachment.loadOp), translateStoreOp(depthStencilAttachment.storeOp),
                    resolveAttachmentInitialLayout(depthStencilAttachment.format, depthStencilAttachment.loadOp),
                    resolveAttachmentLayout(depthStencilAttachment.format)});
            }

            eastl::vector<eastl::vector<vk::AttachmentReference>> colorRefsPerPass(renderPassCount);
            eastl::vector<eastl::vector<vk::AttachmentReference>> inputRefsPerPass(renderPassCount);
            eastl::vector<eastl::vector<uint32_t>> preservePerPass(renderPassCount);
            eastl::vector<vk::AttachmentReference> depthRefs(renderPassCount);
            eastl::vector<vk::SubpassDescription> subpasses(renderPassCount);
            uint64_t writtenBefore = 0u;

            for (uint32_t p = 0u; p < renderPassCount; ++p)
            {
                const PixelLocalPassAttachmentAccess &access = effective[p];
                auto &colorRefs = colorRefsPerPass[p];
                auto &inputRefs = inputRefsPerPass[p];
                auto &preserve = preservePerPass[p];
                colorRefs.reserve(colorAttachments.size());

                for (uint32_t c = 0u; c < colorAttachments.size(); ++c)
                {
                    const bool reads = Private::isPixelLocalColorAttachmentRead(access, c);
                    const bool readsPL = colorAttachments[c].pixelLocal && reads;
                    const bool writes = Private::isPixelLocalColorAttachmentWritten(access, c);
                    if (!readsPL && !writes)
                    {
                        colorRefs.push_back({VK_ATTACHMENT_UNUSED, vk::ImageLayout::eUndefined});
                    }
                    else
                    {
                        colorRefs.push_back({c, (readsPL || reads) ? resolvePixelLocalColorInputLayout() : vk::ImageLayout::eColorAttachmentOptimal});
                    }
                    if (renderPassCount > 1u && p > 0u && readsPL)
                    {
                        inputRefs.push_back({c, resolvePixelLocalColorInputLayout()});
                    }
                    const uint64_t bit = Private::makePixelLocalColorAttachmentBit(c);
                    if ((writtenBefore & bit) != 0u && ((access.colorReadMask | access.colorWriteMask) & bit) == 0u &&
                        Private::colorAttachmentWillBeReadBeforeNextWrite(effective, p + 1u, c))
                    {
                        preserve.push_back(c);
                    }
                }
                if (hasDepth)
                {
                    depthRefs[p] = {depthIndex, vk::ImageLayout::eDepthStencilAttachmentOptimal};
                }
                subpasses[p] = vk::SubpassDescription{
                    {}, vk::PipelineBindPoint::eGraphics,
                    static_cast<uint32_t>(inputRefs.size()), inputRefs.data(),
                    static_cast<uint32_t>(colorRefs.size()), colorRefs.data(),
                    nullptr, hasDepth && (access.depthWrite || access.depthRead) ? &depthRefs[p] : nullptr,
                    static_cast<uint32_t>(preserve.size()), preserve.data()};
                writtenBefore |= access.colorWriteMask;
            }

            const eastl::vector<vk::SubpassDependency> deps =
                CacheDetail::buildPixelLocalSubpassDependencies(colorAttachments, depthStencilAttachment, effective);
            return vkUnwrap(device.createRenderPassUnique(vk::RenderPassCreateInfo{
                {}, static_cast<uint32_t>(attachments.size()), attachments.data(),
                static_cast<uint32_t>(subpasses.size()), subpasses.data(),
                static_cast<uint32_t>(deps.size()), deps.data()}), "vkCreateRenderPass");
        }

        /** Extracts the pipeline-compatible render pass signature from a RenderPipelineDescriptor. */
        CacheDetail::PipelineCompatibleRenderPassSignature makePipelineCompatibleRenderPassSignature(const RenderPipelineDescriptor &descriptor)
        {
            CacheDetail::PipelineCompatibleRenderPassSignature sig;
            sig.colorAttachments.reserve(descriptor.fragment.targets.size());
            for (const ColorTargetState &target : descriptor.fragment.targets)
            {
                sig.colorAttachments.push_back({target.format, LoadOp::Undefined, StoreOp::Store, target.pixelLocal});
            }
            sig.depthStencilAttachment = {descriptor.depthStencil.format, LoadOp::Undefined, StoreOp::Store, descriptor.depthStencil.pixelLocal};
            sig.pixelLocalEnabled = Private::isPixelLocalRenderPipelineDescriptor(descriptor);
            if (sig.pixelLocalEnabled)
            {
                sig.pixelLocalAttachmentAccess = Private::hasExplicitPixelLocalAttachmentAccess(descriptor.pixelLocalAttachmentAccess)
                    ? descriptor.pixelLocalAttachmentAccess
                    : Private::derivePixelLocalAttachmentWriteAccessFromRenderPipelineDescriptor(descriptor);
            }
            return sig;
        }
    } // namespace

    namespace CacheDetail
    {
        eastl::vector<PixelLocalPassAttachmentAccess> normalizeVulkanPixelLocalAttachmentAccesses(
            const eastl::vector<RenderPassAttachmentSignature> &colorAttachments,
            const RenderPassAttachmentSignature &depthStencilAttachment,
            bool pixelLocalEnabled, uint32_t renderPassCount,
            const eastl::vector<PixelLocalPassAttachmentAccess> &attachmentAccesses)
        {
            return Private::normalizePixelLocalPassAttachmentAccesses(
                static_cast<uint32_t>(colorAttachments.size()), depthStencilAttachment.format != TextureFormat::Undefined,
                pixelLocalEnabled, renderPassCount, attachmentAccesses);
        }

        eastl::vector<vk::SubpassDependency> buildPixelLocalSubpassDependencies(
            const eastl::vector<RenderPassAttachmentSignature> &colorAttachments,
            const RenderPassAttachmentSignature &depthStencilAttachment,
            const eastl::vector<PixelLocalPassAttachmentAccess> &attachmentAccesses)
        {
            const uint32_t passCount = static_cast<uint32_t>(attachmentAccesses.size());
            eastl::vector<PixelLocalPassAttachmentAccess> effective =
                resolveEffectivePixelLocalPassAttachmentAccesses(colorAttachments, depthStencilAttachment, attachmentAccesses);
            const eastl::vector<PixelLocalPassAttachmentAccess> lastShaderUses =
                resolveLastUseAccessByPass(colorAttachments, depthStencilAttachment, effective);
            for (uint32_t p = 0u; p < passCount; ++p)
            {
                effective[p].colorWriteMask |= lastShaderUses[p].colorReadMask;
            }

            eastl::vector<vk::SubpassDependency> deps;
            deps.reserve(passCount * 2u + 2u);
            const StageAccessMask firstWrite = makeStageAccessMask(
                false, effective.front().colorWriteMask != 0u, effective.front().depthWrite, true, effective.front().depthRead);
            if (firstWrite.stages != vk::PipelineStageFlags{})
            {
                deps.push_back({VK_SUBPASS_EXTERNAL, 0u, vk::PipelineStageFlagBits::eBottomOfPipe, firstWrite.stages, {}, firstWrite.access, vk::DependencyFlagBits::eByRegion});
            }
            for (const PixelLocalSubpassTransitionHazard &t : resolvePixelLocalSubpassTransitionHazards(colorAttachments, depthStencilAttachment, effective))
            {
                const auto &src = effective[t.sourcePass];
                const auto &dst = effective[t.destinationPass];
                const StageAccessMask srcMask = makeStageAccessMask(
                    (src.colorReadMask & t.hazards.colorReadMask) != 0u,
                    (src.colorWriteMask & t.hazards.colorWriteMask) != 0u,
                    t.hazards.depthWrite && src.depthWrite,
                    false,
                    t.hazards.depthRead && src.depthRead);
                const StageAccessMask dstMask = makeStageAccessMask(
                    (dst.colorReadMask & t.hazards.colorWriteMask) != 0u,
                    (dst.colorWriteMask & (t.hazards.colorWriteMask | t.hazards.colorReadMask)) != 0u,
                    (t.hazards.depthWrite || t.hazards.depthRead) && dst.depthWrite,
                    true,
                    t.hazards.depthWrite && dst.depthRead);
                if (srcMask.stages != vk::PipelineStageFlags{} && dstMask.stages != vk::PipelineStageFlags{})
                {
                    deps.push_back({t.sourcePass, t.destinationPass, srcMask.stages, dstMask.stages, srcMask.access, dstMask.access, vk::DependencyFlagBits::eByRegion});
                }
            }
            constexpr vk::PipelineStageFlags kFinalStages =
                vk::PipelineStageFlagBits::eFragmentShader | vk::PipelineStageFlagBits::eTransfer |
                vk::PipelineStageFlagBits::eColorAttachmentOutput | kDepthTestStages;
            constexpr vk::AccessFlags kFinalAccess =
                vk::AccessFlagBits::eShaderRead | vk::AccessFlagBits::eTransferRead |
                vk::AccessFlagBits::eColorAttachmentRead | vk::AccessFlagBits::eColorAttachmentWrite |
                vk::AccessFlagBits::eDepthStencilAttachmentRead | vk::AccessFlagBits::eDepthStencilAttachmentWrite;
            const eastl::vector<PixelLocalPassAttachmentAccess> lastUse = resolveLastUseAccessByPass(colorAttachments, depthStencilAttachment, effective);
            for (uint32_t p = 0u; p < passCount; ++p)
            {
                const StageAccessMask srcMask = makeStageAccessMask(
                    lastUse[p].colorReadMask != 0u, lastUse[p].colorWriteMask != 0u, lastUse[p].depthWrite, false, lastUse[p].depthRead);
                if (srcMask.stages != vk::PipelineStageFlags{} && srcMask.access != vk::AccessFlags{})
                {
                    deps.push_back({p, VK_SUBPASS_EXTERNAL, srcMask.stages, kFinalStages, srcMask.access, kFinalAccess, vk::DependencyFlagBits::eByRegion});
                }
            }
            return deps;
        }
    } // namespace CacheDetail

    VKRenderPassFramebufferCache::FramebufferOwner::~FramebufferOwner()
    {
        destroy();
    }

    void VKRenderPassFramebufferCache::FramebufferOwner::destroy() noexcept
    {
        if (framebuffer == vk::Framebuffer{})
        {
            return;
        }
        if (device)
        {
            device.destroyFramebuffer(framebuffer);
        }
        framebuffer = nullptr;
        device = nullptr;
    }

    void VKRenderPassFramebufferCache::ensureAlive(const char *apiName) const
    {
        (void)apiName;
        GVM_REQUIRE(!mDestroyed && static_cast<bool>(mDevice), "VKRenderPassFramebufferCache was called on a destroyed Vulkan device.");
    }

    void VKRenderPassFramebufferCache::init(vk::Device device, Logger logger)
    {
        mDevice = device;
        mLogger = logger;
        mDestroyed = false;
        mPipelineRenderPassCache.clear();
        mRenderPassCache.clear();
        mRenderPassByHandle.clear();
        mFramebufferCache.clear();
        mFramebufferAccessSerial = 0u;
    }

    void VKRenderPassFramebufferCache::destroy()
    {
        eastl::vector<eastl::shared_ptr<FramebufferOwner>> retired;
        {
            ScopedLock lock(mCacheMutex);
            mDestroyed = true;
            retired.reserve(mFramebufferCache.size());
            for (auto &cached : mFramebufferCache)
            {
                retired.push_back(eastl::move(cached.second.owner));
            }
            mFramebufferCache.clear();
            mRenderPassByHandle.clear();
            mRenderPassCache.clear();
            mPipelineRenderPassCache.clear();
            mFramebufferAccessSerial = 0u;
            mDevice = nullptr;
            mLogger = nullptr;
        }
        for (const auto &owner : retired)
        {
            if (owner != nullptr)
            {
                owner->destroy();
            }
        }
    }

    vk::RenderPass VKRenderPassFramebufferCache::getOrCreateRenderPass(const RenderPassDescriptor &descriptor)
    {
        ensureAlive("VKRenderPassFramebufferCache::getOrCreateRenderPass");
        ScopedLock lock(mCacheMutex);
        const vk::RenderPass renderPass = getOrCreateRenderPassImpl(descriptor);
        GVMLogDebug(mLogger, DeviceLogCategory, "event=device_get_or_create_render_pass_end label={} render_pass_ptr={}",
            safeLogLabel(descriptor.label), reinterpret_cast<void *>(static_cast<VkRenderPass>(renderPass)));
        return renderPass;
    }

    vk::RenderPass VKRenderPassFramebufferCache::getOrCreateRenderPassImpl(const RenderPassDescriptor &descriptor)
    {
        eastl::vector<CacheDetail::RenderPassAttachmentSignature> colorAttachments;
        colorAttachments.reserve(descriptor.colorAttachments.size());
        for (const RenderPassColorAttachment &a : descriptor.colorAttachments)
        {
            GVM_REQUIRE(!a.view.isNull(), "VKRenderPassFramebufferCache::getOrCreateRenderPass received a null color attachment view.");
            colorAttachments.push_back({static_cast<const VKTextureView &>(*a.view.get()).getResolvedFormat(), a.loadOp, a.storeOp, a.pixelLocal});
        }
        CacheDetail::RenderPassAttachmentSignature depthAttachment = {};
        if (!descriptor.depthStencilAttachment.view.isNull())
        {
            depthAttachment = {
                static_cast<const VKTextureView &>(*descriptor.depthStencilAttachment.view.get()).getResolvedFormat(),
                descriptor.depthStencilAttachment.depthLoadOp, descriptor.depthStencilAttachment.depthStoreOp, descriptor.depthStencilAttachment.pixelLocal};
        }
        const uint32_t plPassCount = descriptor.pixelLocal.enabled ? (descriptor.pixelLocal.passCount == 0u ? 1u : descriptor.pixelLocal.passCount) : 1u;
        const eastl::vector<PixelLocalPassAttachmentAccess> plAccesses = CacheDetail::normalizeVulkanPixelLocalAttachmentAccesses(
            colorAttachments, depthAttachment, descriptor.pixelLocal.enabled, plPassCount, descriptor.pixelLocal.attachmentAccesses);
        const uint64_t hash = CacheDetail::hashRenderPassSignature(colorAttachments, depthAttachment, plPassCount, plAccesses);
        if (CachedRenderPass *cached = mRenderPassCache.findMatching(hash, [&](const CachedRenderPass &c)
        {
            return c.colorAttachments == colorAttachments && c.depthStencilAttachment == depthAttachment &&
                c.pixelLocalPassCount == plPassCount && c.pixelLocalAttachmentAccesses == plAccesses;
        }))
        {
            return cached->renderPass.get();
        }
        vk::UniqueRenderPass created = createCachedRenderPass(mDevice, colorAttachments, depthAttachment, plPassCount, descriptor.pixelLocal.enabled, plAccesses);
        eastl::vector<PixelLocalPassAttachmentAccess> effective =
            resolveEffectivePixelLocalPassAttachmentAccesses(colorAttachments, depthAttachment, plAccesses);
        eastl::vector<vk::SubpassDependency> deps =
            CacheDetail::buildPixelLocalSubpassDependencies(colorAttachments, depthAttachment, effective);
        const CachedRenderPass &inserted = mRenderPassCache.insert(
            hash, {eastl::move(colorAttachments), depthAttachment, plPassCount, eastl::move(plAccesses), eastl::move(effective), eastl::move(deps), eastl::move(created)});
        mRenderPassByHandle.emplace(static_cast<VkRenderPass>(inserted.renderPass.get()), &inserted);
        return inserted.renderPass.get();
    }

    vk::RenderPass VKRenderPassFramebufferCache::getOrCreatePipelineRenderPass(const RenderPipelineDescriptor &descriptor)
    {
        ensureAlive("VKRenderPassFramebufferCache::getOrCreatePipelineRenderPass");
        ScopedLock lock(mCacheMutex);
        const CacheDetail::PipelineCompatibleRenderPassSignature sig = makePipelineCompatibleRenderPassSignature(descriptor);
        const uint64_t hash = CacheDetail::hashPipelineRenderPassSignature(sig);
        if (CachedPipelineRenderPass *cached = mPipelineRenderPassCache.findMatching(hash, [&](const CachedPipelineRenderPass &c) { return c.signature == sig; }))
        {
            return cached->renderPass.get();
        }
        eastl::vector<PixelLocalPassAttachmentAccess> accesses;
        if (sig.pixelLocalEnabled)
        {
            accesses.push_back(sig.pixelLocalAttachmentAccess);
        }
        vk::UniqueRenderPass created = createCachedRenderPass(mDevice, sig.colorAttachments, sig.depthStencilAttachment, 1u, sig.pixelLocalEnabled, accesses);
        return mPipelineRenderPassCache.insert(hash, {sig, eastl::move(created)}).renderPass.get();
    }

    bool VKRenderPassFramebufferCache::isPipelineRenderPassCompatible(vk::RenderPass renderPass, const RenderPipelineDescriptor &descriptor) const
    {
        ensureAlive("VKRenderPassFramebufferCache::isPipelineRenderPassCompatible");
        ScopedLock lock(mCacheMutex);
        const auto found = mRenderPassByHandle.find(static_cast<VkRenderPass>(renderPass));
        if (found == mRenderPassByHandle.end())
        {
            return false;
        }
        const CachedRenderPass &actual = *found->second;
        const auto sig = makePipelineCompatibleRenderPassSignature(descriptor);
        if (actual.pixelLocalPassCount != 1u || actual.colorAttachments.size() != sig.colorAttachments.size() ||
            actual.depthStencilAttachment.format != sig.depthStencilAttachment.format ||
            actual.depthStencilAttachment.pixelLocal != sig.depthStencilAttachment.pixelLocal)
        {
            return false;
        }
        for (size_t i = 0u; i < actual.colorAttachments.size(); ++i)
        {
            if (actual.colorAttachments[i].format != sig.colorAttachments[i].format ||
                actual.colorAttachments[i].pixelLocal != sig.colorAttachments[i].pixelLocal)
            {
                return false;
            }
        }
        const auto expectedAccesses = CacheDetail::normalizeVulkanPixelLocalAttachmentAccesses(
            sig.colorAttachments, sig.depthStencilAttachment, sig.pixelLocalEnabled, 1u,
            sig.pixelLocalEnabled ? eastl::vector<PixelLocalPassAttachmentAccess>{sig.pixelLocalAttachmentAccess} : eastl::vector<PixelLocalPassAttachmentAccess>{});
        const auto expectedEff = resolveEffectivePixelLocalPassAttachmentAccesses(sig.colorAttachments, sig.depthStencilAttachment, expectedAccesses);
        return expectedEff == actual.effectiveAccesses &&
            CacheDetail::buildPixelLocalSubpassDependencies(sig.colorAttachments, sig.depthStencilAttachment, expectedEff) == actual.subpassDependencies;
    }

    VKRenderPassFramebufferCache::FramebufferEntry *VKRenderPassFramebufferCache::findCachedFramebufferLocked(
        uint64_t hash, vk::RenderPass renderPass, const eastl::vector<vk::ImageView> &attachments, uint32_t width, uint32_t height, uint32_t layers)
    {
        return mFramebufferCache.findMatching(hash, [&](const FramebufferEntry &c)
        {
            return c.renderPass == renderPass && c.attachments == attachments && c.width == width && c.height == height && c.layers == layers;
        });
    }

    eastl::shared_ptr<VKRenderPassFramebufferCache::FramebufferOwner> VKRenderPassFramebufferCache::createFramebufferOwner(
        vk::Device nativeDevice,
        vk::RenderPass renderPass, const eastl::vector<vk::ImageView> &attachments, uint32_t width, uint32_t height, uint32_t layers)
    {
        auto owner = eastl::make_shared<FramebufferOwner>();
        owner->device = nativeDevice;
        owner->framebuffer = vkUnwrap(nativeDevice.createFramebuffer(vk::FramebufferCreateInfo{
            {}, renderPass, static_cast<uint32_t>(attachments.size()), attachments.data(), width, height, layers}),
            "vkCreateFramebuffer");
        return owner;
    }

    VKRenderPassFramebufferCache::FramebufferHandle VKRenderPassFramebufferCache::getOrCreateFramebuffer(
        vk::RenderPass renderPass, const eastl::vector<vk::ImageView> &attachments, uint32_t width, uint32_t height, uint32_t layers)
    {
        GVM_REQUIRE(renderPass != vk::RenderPass{} && !attachments.empty() && width != 0u && height != 0u && layers != 0u,
            "VKRenderPassFramebufferCache::getOrCreateFramebuffer requires a valid render pass, attachments, and non-zero extent.");
        const uint64_t hash = CacheDetail::hashFramebufferSignature(renderPass, attachments, width, height, layers);
        eastl::vector<eastl::shared_ptr<FramebufferOwner>> retiredToDrop;
        vk::Device nativeDevice = nullptr;
        {
            ScopedLock lock(mCacheMutex);
            ensureAlive("VKRenderPassFramebufferCache::getOrCreateFramebuffer");
            if (FramebufferEntry *cached = findCachedFramebufferLocked(hash, renderPass, attachments, width, height, layers))
            {
                cached->lastUsedSerial = ++mFramebufferAccessSerial;
                return {cached->owner != nullptr ? cached->owner->framebuffer : vk::Framebuffer{}, cached->owner};
            }
            nativeDevice = mDevice;
        }

        auto createdOwner = createFramebufferOwner(nativeDevice, renderPass, attachments, width, height, layers);
        FramebufferHandle result = {};
        {
            ScopedLock lock(mCacheMutex);
            ensureAlive("VKRenderPassFramebufferCache::getOrCreateFramebuffer");
            if (FramebufferEntry *existing = findCachedFramebufferLocked(hash, renderPass, attachments, width, height, layers))
            {
                existing->lastUsedSerial = ++mFramebufferAccessSerial;
                retiredToDrop.push_back(eastl::move(createdOwner));
                result = {existing->owner != nullptr ? existing->owner->framebuffer : vk::Framebuffer{}, existing->owner};
            }
            else
            {
                trimFramebufferCache(retiredToDrop);
                FramebufferEntry &inserted = mFramebufferCache.insert(
                    hash, FramebufferEntry{renderPass, attachments, width, height, layers, ++mFramebufferAccessSerial, eastl::move(createdOwner)});
                result = {inserted.owner != nullptr ? inserted.owner->framebuffer : vk::Framebuffer{}, inserted.owner};
            }
        }
        GVMLogDebug(mLogger, DeviceLogCategory, "event=device_get_or_create_framebuffer_end render_pass_ptr={} framebuffer_ptr={} owner_ptr={}",
            reinterpret_cast<void *>(static_cast<VkRenderPass>(renderPass)),
            reinterpret_cast<void *>(static_cast<VkFramebuffer>(result.framebuffer)), static_cast<void *>(result.owner.get()));
        return result;
    }

    void VKRenderPassFramebufferCache::invalidateFramebufferCacheForImageView(vk::ImageView imageView)
    {
        if (imageView == vk::ImageView{})
        {
            return;
        }
        eastl::vector<eastl::shared_ptr<FramebufferOwner>> retiredToDrop;
        {
            ScopedLock lock(mCacheMutex);
            mFramebufferCache.eraseIf([&](FramebufferEntry &cached)
            {
                if (eastl::find(cached.attachments.begin(), cached.attachments.end(), imageView) == cached.attachments.end())
                {
                    return false;
                }
                if (cached.owner != nullptr)
                {
                    retiredToDrop.push_back(eastl::move(cached.owner));
                }
                return true;
            });
        }
    }

    size_t VKRenderPassFramebufferCache::getFramebufferCacheSize() const { ScopedLock lock(mCacheMutex); return mFramebufferCache.size(); }
    size_t VKRenderPassFramebufferCache::getRenderPassCacheSize() const { ScopedLock lock(mCacheMutex); return mRenderPassCache.size(); }
    size_t VKRenderPassFramebufferCache::getPipelineCompatibleRenderPassCacheSize() const { ScopedLock lock(mCacheMutex); return mPipelineRenderPassCache.size(); }

    void VKRenderPassFramebufferCache::trimFramebufferCache(eastl::vector<eastl::shared_ptr<FramebufferOwner>> &evicted)
    {
        while (mFramebufferCache.size() >= MaxFramebufferCacheEntries)
        {
            auto oldestIt = mFramebufferCache.begin();
            if (oldestIt == mFramebufferCache.end())
            {
                break;
            }
            for (auto it = mFramebufferCache.begin(); it != mFramebufferCache.end(); ++it)
            {
                if (it->second.lastUsedSerial < oldestIt->second.lastUsedSerial)
                {
                    oldestIt = it;
                }
            }
            evicted.push_back(oldestIt->second.owner);
            mFramebufferCache.erase(oldestIt);
        }
    }
} // namespace GVM::RHI::Vulkan
