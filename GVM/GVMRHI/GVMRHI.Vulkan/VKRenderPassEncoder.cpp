#include "VKRenderPassEncoder.hpp"
#include "VKInstance.hpp"
#include <GVMRHI/Private/ArgumentValidation.hpp>
#include <GVMRHI/Private/GEnumUtils.hpp>

#include "Private/PixelLocalPassAccess.hpp"
#include "VKBindGroup.hpp"
#include "VKBindingUtils.hpp"
#include "VKBuffer.hpp"
#include "VKCommandEncoder.hpp"
#include "VKDevice.hpp"
#include "VKDiagnostics.hpp"
#include "VKEnumUtils.hpp"
#include "VKRenderPipeline.hpp"
#include "VKTaskDependencyResolver.hpp"
#include "VKTexture.hpp"

#include <EASTL/algorithm.h>
#include <EASTL/string.h>
#include <EASTL/type_traits.h>

namespace GVM::RHI::Vulkan
{
    namespace
    {
        constexpr eastl::string_view RenderPassEncoderLogCategory = "gvmrhi.vulkan.render_pass_encoder";

        /** Converts a top-left GVM viewport into a Vulkan maintenance1 negative-height viewport so clip-space +Y points upward. */
        [[nodiscard]] vk::Viewport makeVulkanViewport(float x, float y, float width, float height, float minDepth, float maxDepth)
        {
            return vk::Viewport{x, y + height, width, -height, minDepth, maxDepth};
        }

#if GVM_LOGGING_ENABLED
        /** Builds a concise diagnostic summary of a render pass's color and depth attachments. */
        [[nodiscard]] eastl::string buildAttachmentSummary(const RenderPassDescriptor &descriptor)
        {
            eastl::string text;
            auto append = [&](const char *kind, uint32_t index, const VKTextureView &view, LoadOp loadOp, StoreOp storeOp)
            {
                const VKTexture &texture = *view.getTexture();
                if (!text.empty())
                {
                    text += ";";
                }
                text += kind + eastl::to_string(index) + "{view=" + safeLogLabel(view.getLabelName()) +
                    ",tex=" + safeLogLabel(texture.getLabelName()) +
                    ",fmt=" + eastl::to_string(static_cast<uint32_t>(view.getResolvedFormat())) +
                    ",ext=" + eastl::to_string(view.getWidth()) + "x" + eastl::to_string(view.getHeight()) + "x" + eastl::to_string(view.getLayerCount()) +
                    ",load=" + eastl::to_string(static_cast<uint32_t>(loadOp)) +
                    ",store=" + eastl::to_string(static_cast<uint32_t>(storeOp)) + "}";
            };
            for (uint32_t i = 0u; i < descriptor.colorAttachments.size(); ++i)
            {
                if (!descriptor.colorAttachments[i].view.isNull())
                {
                    append("color", i, static_cast<const VKTextureView &>(*descriptor.colorAttachments[i].view.get()),
                        descriptor.colorAttachments[i].loadOp, descriptor.colorAttachments[i].storeOp);
                }
            }
            if (!descriptor.depthStencilAttachment.view.isNull())
            {
                append("depth", 0u, static_cast<const VKTextureView &>(*descriptor.depthStencilAttachment.view.get()),
                    descriptor.depthStencilAttachment.depthLoadOp, descriptor.depthStencilAttachment.depthStoreOp);
            }
            return text.empty() ? eastl::string("<none>") : text;
        }
#endif

        /** Resolves framebuffer views, clear values, pixel-local input mappings, and extent from a RenderPassDescriptor. */
        AttachmentContext resolveAttachments(const RenderPassDescriptor &descriptor)
        {
            AttachmentContext context = {};
            const bool hasDepth = !descriptor.depthStencilAttachment.view.isNull();
            context.imageViews.reserve(descriptor.colorAttachments.size() + (hasDepth ? 1u : 0u));
            context.clearValues.reserve(context.imageViews.capacity());
            size_t clearValueCount = 0u;

            for (uint32_t colorIndex = 0u; colorIndex < descriptor.colorAttachments.size(); ++colorIndex)
            {
                const RenderPassColorAttachment &attachment = descriptor.colorAttachments[colorIndex];
                auto &view = static_cast<VKTextureView &>(*attachment.view.get());
                if (context.width == 0u)
                {
                    context.width = view.getWidth();
                    context.height = view.getHeight();
                    context.layers = view.getLayerCount();
                }
                context.imageViews.push_back(view.getNativeImageView());
                if (attachment.pixelLocal)
                {
                    context.pixelLocalInputImageViews.push_back(view.getNativeImageView());
                    context.pixelLocalInputColorAttachmentIndices.push_back(colorIndex);
                }
                vk::ClearColorValue clearColor = {};
                switch (view.getResolvedFormat())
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
                    clearColor.uint32[0] = static_cast<uint32_t>(attachment.clearValue.r);
                    clearColor.uint32[1] = static_cast<uint32_t>(attachment.clearValue.g);
                    clearColor.uint32[2] = static_cast<uint32_t>(attachment.clearValue.b);
                    clearColor.uint32[3] = static_cast<uint32_t>(attachment.clearValue.a);
                    break;
                case TextureFormat::R8Sint:
                case TextureFormat::R16Sint:
                case TextureFormat::RG8Sint:
                case TextureFormat::R32Sint:
                case TextureFormat::RG16Sint:
                case TextureFormat::RGBA8Sint:
                case TextureFormat::RG32Sint:
                case TextureFormat::RGBA16Sint:
                case TextureFormat::RGBA32Sint:
                    clearColor.int32[0] = static_cast<int32_t>(attachment.clearValue.r);
                    clearColor.int32[1] = static_cast<int32_t>(attachment.clearValue.g);
                    clearColor.int32[2] = static_cast<int32_t>(attachment.clearValue.b);
                    clearColor.int32[3] = static_cast<int32_t>(attachment.clearValue.a);
                    break;
                default:
                    clearColor.float32[0] = static_cast<float>(attachment.clearValue.r);
                    clearColor.float32[1] = static_cast<float>(attachment.clearValue.g);
                    clearColor.float32[2] = static_cast<float>(attachment.clearValue.b);
                    clearColor.float32[3] = static_cast<float>(attachment.clearValue.a);
                    break;
                }
                context.clearValues.push_back(clearColor);
                if (attachment.loadOp == LoadOp::Clear)
                {
                    clearValueCount = context.clearValues.size();
                }
            }
            if (hasDepth)
            {
                auto &view = static_cast<VKTextureView &>(*descriptor.depthStencilAttachment.view.get());
                if (context.width == 0u)
                {
                    context.width = view.getWidth();
                    context.height = view.getHeight();
                    context.layers = view.getLayerCount();
                }
                context.imageViews.push_back(view.getNativeImageView());
                context.clearValues.push_back(vk::ClearDepthStencilValue{descriptor.depthStencilAttachment.depthClearValue, 0u});
                if (descriptor.depthStencilAttachment.depthLoadOp == LoadOp::Clear)
                {
                    clearValueCount = context.clearValues.size();
                }
            }
            context.clearValues.resize(clearValueCount);
            return context;
        }

        /** Binds a graphics descriptor set for groupIndex when a pipeline and layout are active. */
        void bindRenderPassDescriptorBindingIfNeeded(
            vk::CommandBuffer commandBuffer,
            const RenderPipeline &pipelineHandle,
            const PipelineLayout &pipelineLayoutHandle,
            vk::PipelineLayout nativePipelineLayout,
            uint32_t groupIndex,
            const DescriptorBindingState &desiredState,
            DescriptorBindingTable &nativeBoundDescriptorBindings)
        {
            if (pipelineHandle == nullptr || pipelineLayoutHandle == nullptr)
            {
                return;
            }
            bindDescriptorBindingStateIfNeeded(
                commandBuffer, vk::PipelineBindPoint::eGraphics, nativePipelineLayout,
                static_cast<const VKPipelineLayout *>(pipelineLayoutHandle.get()),
                groupIndex, desiredState, nativeBoundDescriptorBindings);
        }

        /** Resolves a shader input-attachment slot to the matching framebuffer attachment context index. */
        uint32_t resolvePixelLocalInputAttachmentContextIndex(
            const AttachmentContext &attachments, const PixelLocalPassAttachmentAccess &access, uint32_t inputAttachmentIndex)
        {
            uint32_t compactInputIndex = 0u;
            for (uint32_t i = 0u; i < attachments.pixelLocalInputColorAttachmentIndices.size(); ++i)
            {
                if (!GVM::RHI::Private::isPixelLocalColorAttachmentRead(access, attachments.pixelLocalInputColorAttachmentIndices[i]))
                {
                    continue;
                }
                if (compactInputIndex == inputAttachmentIndex)
                {
                    return i;
                }
                ++compactInputIndex;
            }
            GVM_FATAL("VKRenderPassEncoder pixelLocal input attachment index exceeds the current pixelLocal pass input range.");
        }

        /** Binds transient Vulkan input-attachment descriptors required by a pixel-local pipeline. */
        void bindPixelLocalInputDescriptors(
            VKDevice &device,
            VKCommandEncoder &commandEncoder,
            vk::CommandBuffer commandBuffer,
            vk::RenderPass renderPass,
            vk::PipelineLayout nativePipelineLayout,
            const RenderPipeline &pipelineHandle,
            const VKRenderPipeline &pipeline,
            const AttachmentContext &attachments,
            const RenderPassDescriptor &descriptor,
            uint32_t currentPixelLocalPassIndex,
            eastl::vector<PixelLocalInputDescriptorCacheEntry> &descriptorCache)
        {
            if (!pipeline.usesPixelLocalInputAttachments())
            {
                return;
            }
            for (const PixelLocalInputDescriptorCacheEntry &entry : descriptorCache)
            {
                if (entry.renderPass == renderPass &&
                    entry.descriptorSetLayout == pipeline.getPixelLocalInputDescriptorSetLayout() &&
                    entry.pixelLocalPassIndex == currentPixelLocalPassIndex &&
                    entry.pipeline == pipelineHandle &&
                    entry.framebufferImageViews == attachments.imageViews)
                {
                    bindDescriptorSet(commandBuffer, vk::PipelineBindPoint::eGraphics, nativePipelineLayout,
                        entry.descriptorSet, pipeline.getPixelLocalInputDescriptorSetIndex());
                    return;
                }
            }

            const auto &inputBindings = pipeline.getPixelLocalInputBindings();
            const auto allocation = commandEncoder.getTransientDescriptorAllocator().allocate(
                pipeline.getPixelLocalInputDescriptorSetLayout(), pipeline.getPixelLocalInputDescriptorPoolSizes());
            const PixelLocalPassAttachmentAccess &access = descriptor.pixelLocal.attachmentAccesses[currentPixelLocalPassIndex];

            eastl::vector<vk::DescriptorImageInfo> imageInfos(inputBindings.size());
            eastl::vector<vk::WriteDescriptorSet> writes;
            writes.reserve(inputBindings.size());
            for (uint32_t index = 0u; index < inputBindings.size(); ++index)
            {
                const uint32_t attachmentContextIndex = resolvePixelLocalInputAttachmentContextIndex(
                    attachments, access, inputBindings[index].inputAttachmentIndex);
                imageInfos[index] = vk::DescriptorImageInfo{
                    nullptr, attachments.pixelLocalInputImageViews[attachmentContextIndex], resolvePixelLocalColorInputLayout()};
                vk::WriteDescriptorSet write = {};
                write.dstSet = allocation.descriptorSet;
                write.dstBinding = inputBindings[index].binding;
                write.descriptorCount = 1u;
                write.descriptorType = vk::DescriptorType::eInputAttachment;
                write.setImageInfo(imageInfos[index]);
                writes.push_back(write);
            }
            device.getNativeDevice().updateDescriptorSets(writes, {});
            bindDescriptorSet(commandBuffer, vk::PipelineBindPoint::eGraphics, nativePipelineLayout,
                allocation.descriptorSet, pipeline.getPixelLocalInputDescriptorSetIndex());
            descriptorCache.push_back({
                renderPass, pipeline.getPixelLocalInputDescriptorSetLayout(), currentPixelLocalPassIndex,
                pipelineHandle, attachments.imageViews, allocation.descriptorSet});
        }

        /** Synchronizes non-transient render pass attachments and resolves cached VkRenderPass + VkFramebuffer. */
        [[nodiscard]] RenderPassSetup prepareRenderPassSetup(
            VKDevice &device,
            VKCommandEncoder &commandEncoder,
            vk::CommandBuffer commandBuffer,
            VKTaskDependencyResolver &stateTracker,
            const RenderPassDescriptor &descriptor)
        {
            RenderPassSetup setup = {};
            setup.attachments = resolveAttachments(descriptor);
            auto syncAttachment = [&](VKTextureView &view, vk::ImageLayout layout, vk::PipelineStageFlags2 stages, vk::AccessFlags2 access)
            {
                if (view.getTexture()->getDescriptor().storageMode == TextureStorageMode::TransientAttachment)
                {
                    return;
                }
                const auto &vd = view.getDescriptor();
                stateTracker.synchronizeTextureSubresources(commandBuffer, *view.getTexture(), layout, stages, access,
                    vd.aspect, vd.baseMipLevel, vd.mipLevelCount, vd.baseArrayLayer, vd.arrayLayerCount);
            };
            for (const auto &attachment : descriptor.colorAttachments)
            {
                syncAttachment(static_cast<VKTextureView &>(*attachment.view.get()),
                    vk::ImageLayout::eColorAttachmentOptimal, vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                    vk::AccessFlagBits2::eColorAttachmentRead | vk::AccessFlagBits2::eColorAttachmentWrite);
            }
            if (!descriptor.depthStencilAttachment.view.isNull())
            {
                syncAttachment(static_cast<VKTextureView &>(*descriptor.depthStencilAttachment.view.get()),
                    vk::ImageLayout::eDepthStencilAttachmentOptimal,
                    vk::PipelineStageFlagBits2::eEarlyFragmentTests | vk::PipelineStageFlagBits2::eLateFragmentTests,
                    vk::AccessFlagBits2::eDepthStencilAttachmentRead | vk::AccessFlagBits2::eDepthStencilAttachmentWrite);
            }
            setup.renderPass = device.getRenderPassFramebufferCache().getOrCreateRenderPass(descriptor);
            setup.framebuffer = device.getRenderPassFramebufferCache().getOrCreateFramebuffer(
                setup.renderPass, setup.attachments.imageViews, setup.attachments.width, setup.attachments.height, setup.attachments.layers);
            commandEncoder.retainNativeResource(eastl::static_pointer_cast<void>(setup.framebuffer.owner));
            return setup;
        }

        /** Sets full-attachment default viewport and scissor on the command buffer. */
        void setFullAttachmentViewportAndScissor(vk::CommandBuffer commandBuffer, const AttachmentContext &attachments)
        {
            commandBuffer.setViewport(0u, makeVulkanViewport(0.0f, 0.0f, static_cast<float>(attachments.width), static_cast<float>(attachments.height), 0.0f, 1.0f));
            commandBuffer.setScissor(0u, vk::Rect2D{vk::Offset2D{0, 0}, vk::Extent2D{attachments.width, attachments.height}});
        }
    } // namespace

    VKRenderPassEncoder::~VKRenderPassEncoder()
    {
        GVM_REQUIRE(mCommandEncoder == nullptr || mEnded, "VKRenderPassEncoder destroyed without calling end().");
    }

    void VKRenderPassEncoder::init(VKDevice *device, VKCommandEncoder *commandEncoder, const RenderPassDescriptor &descriptor)
    {
        GVM_REQUIRE(device != nullptr && commandEncoder != nullptr,
            "VKRenderPassEncoder::init requires a valid device and command encoder.");
        mDevice = device;
        mCommandEncoder = commandEncoder;
        mDescriptor = descriptor;
        mLabelName = descriptor.label;
        mRecorder.init(descriptor);

        mCommandEncoder->writePassTimestamp(descriptor.timestampWrites, true, vk::PipelineStageFlagBits2::eTopOfPipe);
        auto retainView = [&](const TextureView &view)
        {
            if (!view.isNull())
            {
                mCommandEncoder->retainTextureView(view);
                mCommandEncoder->retainTexture(Texture(static_cast<VKTextureView *>(view.get())->getTexture()));
            }
        };
        for (const auto &attachment : descriptor.colorAttachments)
        {
            retainView(attachment.view);
        }
        retainView(descriptor.depthStencilAttachment.view);
    }

    void VKRenderPassEncoder::setScissorRect(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
    {
        ensureOpen("VKRenderPassEncoder::setScissorRect");
        mRecorder.setScissorRect(x, y, width, height);
    }

    void VKRenderPassEncoder::setViewport(float x, float y, float width, float height, float minDepth, float maxDepth)
    {
        ensureOpen("VKRenderPassEncoder::setViewport");
        mRecorder.setViewport(x, y, width, height, minDepth, maxDepth);
    }

    void VKRenderPassEncoder::drawFullscreenTexture(Texture source, const RenderToSwapchainDescriptor &descriptor)
    {
        ensureOpen("VKRenderPassEncoder::drawFullscreenTexture");
        GVM_REQUIRE(!source.isNull() && !mDescriptor.colorAttachments.empty() && !mDescriptor.colorAttachments[0].view.isNull(),
            "VKRenderPassEncoder::drawFullscreenTexture requires a source texture and color attachment 0.");
        auto *targetView = static_cast<VKTextureView *>(mDescriptor.colorAttachments[0].view.get());
        setViewport(0.0f, 0.0f, static_cast<float>(targetView->getWidth()), static_cast<float>(targetView->getHeight()), 0.0f, 1.0f);
        setScissorRect(0u, 0u, targetView->getWidth(), targetView->getHeight());
        enqueueExplicitSampledTexture(source);
        mCommandEncoder->retainTexture(source);
        mDevice->getFullscreenTextureExecutor().encode(*this, source, targetView->getResolvedFormat(), descriptor);
    }

    void VKRenderPassEncoder::setPipeline(RenderPipeline pipeline)
    {
        ensureOpen("VKRenderPassEncoder::setPipeline");
        GVM_REQUIRE(pipeline != nullptr, "VKRenderPassEncoder::setPipeline requires a valid render pipeline.");
        auto *selected = static_cast<VKRenderPipeline *>(pipeline.get());
        mRecorder.setPipeline(pipeline, &selected->getDescriptor());
        if (mRecordingPipeline != selected)
        {
            mCurrentArguments = nullptr;
        }
        mRecordingPipeline = selected;
        mCommandEncoder->retainRenderPipeline(pipeline);
    }

    void VKRenderPassEncoder::setArguments(Arguments arguments)
    {
        ensureOpen("VKRenderPassEncoder::setArguments");
        auto *snapshot = static_cast<VKArguments *>(arguments.get());
        GVM_REQUIRE(snapshot != nullptr && &snapshot->getDevice() == mDevice &&
            mRecordingPipeline != nullptr && snapshot->getLayout() == mRecordingPipeline->getPipelineLayoutHandle(),
            "Render Args snapshot does not belong to the selected pipeline layout.");
        const auto allocation = mCommandEncoder->allocateArguments(eastl::move(arguments));
        const uint32_t payload = static_cast<uint32_t>(mArgumentAllocations.size());
        mRecorder.setArguments(payload);
        mArgumentAllocations.push_back(allocation);
        const auto &bufferUses = snapshot->getBufferUses();
        mPendingBufferPreparations.insert(mPendingBufferPreparations.end(), bufferUses.begin(), bufferUses.end());
        mCurrentArguments = snapshot;
    }

    void VKRenderPassEncoder::setBindGroup(BindGroup group, uint32_t groupIndex)
    {
        ensureOpen("VKRenderPassEncoder::setBindGroup");
        GVM_REQUIRE(group != nullptr && groupIndex < VKMaxBindGroupCount,
            "VKRenderPassEncoder::setBindGroup requires a valid bind group and index.");
        mRecorder.setBindGroup(group, groupIndex);
        mCommandEncoder->retainBindGroup(group);
        enqueueBindGroupPreparation(group);
    }

    void VKRenderPassEncoder::setVertexBuffer(BufferRange buffer, uint32_t slot)
    {
        ensureOpen("VKRenderPassEncoder::setVertexBuffer");
        mRecorder.setVertexBuffer(buffer, slot);
        mCommandEncoder->retainBuffer(buffer.buffer);
        mPendingBufferPreparations.push_back({
            static_cast<VKBuffer *>(buffer.buffer.get()), buffer.offset, buffer.size,
            vk::PipelineStageFlagBits2::eVertexInput, vk::AccessFlagBits2::eVertexAttributeRead});
    }

    void VKRenderPassEncoder::setIndexBuffer(BufferRange buffer, IndexFormat format)
    {
        ensureOpen("VKRenderPassEncoder::setIndexBuffer");
        auto &source = resolveBufferRange(*mDevice, buffer, BufferUsage::Index, Private::RenderPassRecorder::getIndexFormatSize(format));
        mRecorder.setIndexBuffer(buffer, format, 0u);
        mPendingBufferPreparations.push_back({&source, buffer.offset, buffer.size,
            vk::PipelineStageFlagBits2::eIndexInput, vk::AccessFlagBits2::eIndexRead});
        mCommandEncoder->retainBuffer(buffer.buffer);
    }

    void VKRenderPassEncoder::draw(uint32_t vertexCount, uint32_t instanceCount, uint32_t firstVertex, uint32_t firstInstance)
    {
        ensureOpen("VKRenderPassEncoder::draw");
        mRecorder.draw(vertexCount, instanceCount, firstVertex, firstInstance);
        enqueueArgumentTextures();
    }

    void VKRenderPassEncoder::drawIndexed(uint32_t indexCount, uint32_t instanceCount, uint32_t firstIndex, int32_t baseVertex, uint32_t firstInstance)
    {
        ensureOpen("VKRenderPassEncoder::drawIndexed");
        mRecorder.drawIndexed(indexCount, instanceCount, firstIndex, baseVertex, firstInstance);
        enqueueArgumentTextures();
    }

    void VKRenderPassEncoder::drawIndirectImpl(const char *apiName, BufferRange indirectBuffer, uint32_t indirectCommandCount, uint32_t stride, bool indexed)
    {
        ensureOpen(apiName);
        if (indirectCommandCount == 0u)
        {
            return;
        }
        auto &source = resolveBufferRange(*mDevice, indirectBuffer, BufferUsage::Indirect, 4u);
        mRecorder.drawIndirect(indirectBuffer, indirectCommandCount, stride, indexed, 0u);
        mPendingBufferPreparations.push_back({&source, indirectBuffer.offset, indirectBuffer.size,
            vk::PipelineStageFlagBits2::eDrawIndirect, vk::AccessFlagBits2::eIndirectCommandRead});
        enqueueArgumentTextures();
        mCommandEncoder->retainBuffer(indirectBuffer.buffer);
    }

    void VKRenderPassEncoder::drawIndirectCountImpl(const char *apiName, BufferRange indirectBuffer, BufferRange countBuffer, uint32_t maxDrawCount, uint32_t stride, bool indexed)
    {
        ensureOpen(apiName);
        auto &source = resolveBufferRange(*mDevice, indirectBuffer, BufferUsage::Indirect, 4u);
        auto &counter = resolveBufferRange(*mDevice, countBuffer, BufferUsage::Indirect, 4u);
        if (!mRecorder.drawIndirectCount(indirectBuffer, countBuffer, maxDrawCount, stride, indexed, 0u))
        {
            return;
        }
        mPendingBufferPreparations.push_back({&source, indirectBuffer.offset, indirectBuffer.size,
            vk::PipelineStageFlagBits2::eDrawIndirect, vk::AccessFlagBits2::eIndirectCommandRead});
        mPendingBufferPreparations.push_back({&counter, countBuffer.offset, sizeof(uint32_t),
            vk::PipelineStageFlagBits2::eDrawIndirect, vk::AccessFlagBits2::eIndirectCommandRead});
        enqueueArgumentTextures();
        mCommandEncoder->retainBuffer(indirectBuffer.buffer);
        if (indirectBuffer.buffer != countBuffer.buffer)
        {
            mCommandEncoder->retainBuffer(countBuffer.buffer);
        }
    }

    void VKRenderPassEncoder::drawIndirect(BufferRange buf, uint32_t count, uint32_t stride) { drawIndirectImpl("VKRenderPassEncoder::drawIndirect", buf, count, stride, false); }
    void VKRenderPassEncoder::drawIndexedIndirect(BufferRange buf, uint32_t count, uint32_t stride) { drawIndirectImpl("VKRenderPassEncoder::drawIndexedIndirect", buf, count, stride, true); }
    void VKRenderPassEncoder::drawIndirectCount(BufferRange buf, BufferRange cnt, uint32_t maxCount, uint32_t stride) { drawIndirectCountImpl("VKRenderPassEncoder::drawIndirectCount", buf, cnt, maxCount, stride, false); }
    void VKRenderPassEncoder::drawIndexedIndirectCount(BufferRange buf, BufferRange cnt, uint32_t maxCount, uint32_t stride) { drawIndirectCountImpl("VKRenderPassEncoder::drawIndexedIndirectCount", buf, cnt, maxCount, stride, true); }

    void VKRenderPassEncoder::drawPixels()
    {
        ensureOpen("VKRenderPassEncoder::drawPixels");
        mRecorder.drawPixels();
        enqueueArgumentTextures();
    }

    void VKRenderPassEncoder::nextPixelLocalPass()
    {
        ensureOpen("VKRenderPassEncoder::nextPixelLocalPass");
        mRecordingPipeline = nullptr;
        mCurrentArguments = nullptr;
        mRecorder.nextPixelLocalPass();
    }

    void VKRenderPassEncoder::end()
    {
        ensureOpen("VKRenderPassEncoder::end");
        mDescriptor.pixelLocal.attachmentAccesses = mRecorder.end();
        mCommandEncoder->validateEndPassTimestamp(mDescriptor.timestampWrites);
        const PassTimestampWrites endTimestampWrites = mDescriptor.timestampWrites;
        replayRenderPass();
        mCommandEncoder->writePassTimestamp(endTimestampWrites, false, vk::PipelineStageFlagBits2::eBottomOfPipe);
        mCommandEncoder->notifyPassEnded();
        mEnded = true;
    }

    void VKRenderPassEncoder::replayRenderPass()
    {
        vk::CommandBuffer commandBuffer = mCommandEncoder->getNativeCommandBuffer();
        const RenderPassSetup renderPassSetup = prepareRenderPassSetup(
            *mDevice, *mCommandEncoder, commandBuffer, mCommandEncoder->getTaskDependencyResolver(), mDescriptor);

        ReplayState state = {};
        VKRenderPassReplayDiagnostics diagnostics = {};
        diagnostics.begin(mDevice->getLogger());
        eastl::vector<PixelLocalInputDescriptorCacheEntry> pixelLocalInputDescriptorCache;
        ReplayContext context = {commandBuffer, mCommandEncoder, &renderPassSetup, &state, &pixelLocalInputDescriptorCache, &diagnostics};
        beginReplay(context);

        for (const Private::RenderCommand &command : mRecorder.getCommands())
        {
            eastl::visit([&](const auto &cmd)
            {
                using T = eastl::decay_t<decltype(cmd)>;
                if constexpr (eastl::is_same_v<T, Private::RenderSetScissorRect>)
                {
                    commandBuffer.setScissor(0u, vk::Rect2D{vk::Offset2D{static_cast<int32_t>(cmd.x), static_cast<int32_t>(cmd.y)}, vk::Extent2D{cmd.width, cmd.height}});
                }
                else if constexpr (eastl::is_same_v<T, Private::RenderSetViewport>)
                {
                    commandBuffer.setViewport(0u, makeVulkanViewport(cmd.x, cmd.y, cmd.width, cmd.height, cmd.minDepth, cmd.maxDepth));
                }
                else if constexpr (eastl::is_same_v<T, Private::RenderSetPipeline>)
                {
                    replaySetPipeline(context, cmd);
                }
                else if constexpr (eastl::is_same_v<T, Private::RenderSetArguments>)
                {
                    replaySetArguments(context, cmd);
                }
                else if constexpr (eastl::is_same_v<T, Private::RenderSetBindGroup>)
                {
                    replaySetBindGroup(context, cmd);
                }
                else if constexpr (eastl::is_same_v<T, Private::RenderSetVertexBuffer>)
                {
                    const vk::DeviceSize offset = cmd.buffer.offset;
                    commandBuffer.bindVertexBuffers(cmd.slot, static_cast<VKBuffer *>(cmd.buffer.buffer.get())->getNativeBuffer(), offset);
                }
                else if constexpr (eastl::is_same_v<T, Private::RenderSetIndexBuffer>)
                {
                    commandBuffer.bindIndexBuffer(static_cast<VKBuffer *>(cmd.buffer.buffer.get())->getNativeBuffer(), cmd.buffer.offset, translateIndexFormat(cmd.format));
                }
                else if constexpr (eastl::is_same_v<T, Private::RenderDraw>)
                {
                    diagnostics.recordDraw();
                    commandBuffer.draw(cmd.vertexCount, cmd.instanceCount, cmd.firstVertex, cmd.firstInstance);
                }
                else if constexpr (eastl::is_same_v<T, Private::RenderDrawIndexed>)
                {
                    diagnostics.recordDrawIndexed();
                    commandBuffer.drawIndexed(cmd.indexCount, cmd.instanceCount, cmd.firstIndex, cmd.baseVertex, cmd.firstInstance);
                }
                else if constexpr (eastl::is_same_v<T, Private::RenderDrawIndirect>)
                {
                    replayDrawIndirect(context, cmd);
                }
                else if constexpr (eastl::is_same_v<T, Private::RenderDrawPixels>)
                {
                    replayDrawPixels(context, cmd);
                }
                else if constexpr (eastl::is_same_v<T, Private::RenderNextPixelLocalPass>)
                {
                    replayNextPixelLocalPass(context, cmd);
                }
            }, command);
        }

        endReplay(context);
        mRecorder.clear();
        mArgumentAllocations.clear();
        mPendingBindGroupPreparations.clear();
        mPendingBufferPreparations.clear();
        mPendingArgumentTextures.clear();
        mArgumentTextureIndices.clear();
        mExplicitSampledTextures.clear();
        mDescriptor = {};
        mRecordingPipeline = nullptr;
        mCurrentArguments = nullptr;
    }

    void VKRenderPassEncoder::beginReplay(ReplayContext &context)
    {
        vk::CommandBuffer commandBuffer = context.commandBuffer;
        if (mDevice->getInstance()->supportsDebugUtils())
        {
            VkDebugUtilsLabelEXT label = {};
            label.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT;
            label.pLabelName = mLabelName.empty() ? "RenderPass" : mLabelName.c_str();
            vkCmdBeginDebugUtilsLabelEXT(static_cast<VkCommandBuffer>(commandBuffer), &label);
        }
        const RenderPassSetup &setup = *context.setup;
        auto &stateTracker = context.commandEncoder->getTaskDependencyResolver();

        for (const auto &[_, sampledTextureHandle] : mExplicitSampledTextures)
        {
            if (!sampledTextureHandle.isNull())
            {
                stateTracker.synchronizeTextureSubresources(commandBuffer, *static_cast<VKTexture *>(sampledTextureHandle.get()),
                    vk::ImageLayout::eShaderReadOnlyOptimal, vk::PipelineStageFlagBits2::eFragmentShader, vk::AccessFlagBits2::eShaderRead);
            }
        }
        eastl::vector<const VKBindGroup *> bindGroupsToPrepare;
        bindGroupsToPrepare.reserve(mPendingBindGroupPreparations.size());
        for (const auto &[bindGroup, _] : mPendingBindGroupPreparations)
        {
            if (bindGroup != nullptr)
            {
                bindGroupsToPrepare.push_back(bindGroup);
            }
        }
        prepareBindGroupBindings(commandBuffer, stateTracker, bindGroupsToPrepare, vk::PipelineStageFlagBits2::eAllGraphics,
            nullptr, mPendingArgumentTextures, mPendingBufferPreparations);

#if GVM_LOGGING_ENABLED
        GVMLogTrace(mDevice, RenderPassEncoderLogCategory,
            "event=render_pass_record_begin command_encoder_ptr={} command_buffer_ptr={} pass_label={} render_pass_ptr={} framebuffer_ptr={} framebuffer_owner_ptr={} color_attachment_count={} has_depth_attachment={} attachments={}",
            static_cast<void *>(context.commandEncoder), reinterpret_cast<void *>(static_cast<VkCommandBuffer>(commandBuffer)),
            safeLogLabel(mLabelName), reinterpret_cast<void *>(static_cast<VkRenderPass>(setup.renderPass)),
            reinterpret_cast<void *>(static_cast<VkFramebuffer>(setup.framebuffer.framebuffer)),
            static_cast<void *>(setup.framebuffer.owner.get()), mDescriptor.colorAttachments.size(),
            !mDescriptor.depthStencilAttachment.view.isNull(), buildAttachmentSummary(mDescriptor));
#endif

        vk::RenderPassBeginInfo beginInfo = {};
        beginInfo.renderPass = setup.renderPass;
        beginInfo.framebuffer = setup.framebuffer.framebuffer;
        beginInfo.renderArea.extent = vk::Extent2D{setup.attachments.width, setup.attachments.height};
        beginInfo.clearValueCount = static_cast<uint32_t>(setup.attachments.clearValues.size());
        beginInfo.pClearValues = setup.attachments.clearValues.data();

        commandBuffer.beginRenderPass(beginInfo, vk::SubpassContents::eInline);
        setFullAttachmentViewportAndScissor(commandBuffer, setup.attachments);
    }

    void VKRenderPassEncoder::endReplay(ReplayContext &context)
    {
        context.commandBuffer.endRenderPass();
        if (mDevice->getInstance()->supportsDebugUtils())
        {
            vkCmdEndDebugUtilsLabelEXT(static_cast<VkCommandBuffer>(context.commandBuffer));
        }
        context.diagnostics->emitEndOfReplayLog(mDevice, static_cast<void *>(context.commandEncoder),
            context.commandBuffer, mLabelName, context.setup->renderPass, context.setup->framebuffer.framebuffer);
    }

    void VKRenderPassEncoder::enqueueBindGroupPreparation(BindGroup group)
    {
        if (group != nullptr)
        {
            mPendingBindGroupPreparations[static_cast<VKBindGroup *>(group.get())] = group;
        }
    }

    void VKRenderPassEncoder::enqueueArgumentTextures()
    {
        const bool declaresArgs = mRecordingPipeline != nullptr &&
            mRecordingPipeline->getPipelineLayoutHandle() != nullptr &&
            static_cast<const VKPipelineLayout *>(mRecordingPipeline->getPipelineLayoutHandle().get())->getDescriptor().arguments.byteSize != 0u;
        Private::requireArgumentSnapshot(declaresArgs, mCurrentArguments != nullptr);
        if (mCurrentArguments == nullptr)
        {
            return;
        }
        for (const auto &use : mCurrentArguments->getTextureUses())
        {
            auto &indices = mArgumentTextureIndices[use.view->getTexture()];
            bool merged = false;
            for (const auto index : indices)
            {
                auto &pending = mPendingArgumentTextures[index];
                if (pending.view == use.view && pending.layout == use.layout)
                {
                    mergeTextureSyncRequest(pending, use);
                    merged = true;
                    break;
                }
            }
            if (!merged)
            {
                indices.push_back(mPendingArgumentTextures.size());
                mPendingArgumentTextures.push_back(use);
            }
        }
    }

    void VKRenderPassEncoder::enqueueExplicitSampledTexture(Texture texture)
    {
        if (!texture.isNull())
        {
            mExplicitSampledTextures[static_cast<VKTexture *>(texture.get())] = texture;
        }
    }

    void VKRenderPassEncoder::ensureOpen(const char *apiName) const
    {
        (void)apiName;
        GVM_REQUIRE(!mEnded && mDevice != nullptr && mCommandEncoder != nullptr,
            "Vulkan render pass API was called on an ended pass encoder.");
    }

    void VKRenderPassEncoder::replaySetPipeline(ReplayContext &context, const Private::RenderSetPipeline &cmd)
    {
        vk::CommandBuffer commandBuffer = context.commandBuffer;
        auto &state = *context.state;
        const RenderPassSetup &setup = *context.setup;
        if (state.pipeline == cmd.pipeline)
        {
            return;
        }
        auto &pipeline = static_cast<VKRenderPipeline &>(*cmd.pipeline);
        const vk::PipelineLayout previousPipelineLayout = state.nativePipelineLayout;
        state.pipeline = cmd.pipeline;
        state.pipelineLayout = pipeline.getPipelineLayoutHandle();
        state.nativePipelineLayout = pipeline.getNativePipelineLayout();
        context.diagnostics->recordPipelineSwitch(pipeline.getLabelName());
        commandBuffer.bindPipeline(vk::PipelineBindPoint::eGraphics,
            pipeline.getNativePipelineForRenderPassSubpass(setup.renderPass, state.currentPixelLocalPassIndex));
        bindPixelLocalInputDescriptors(*mDevice, *context.commandEncoder, commandBuffer, setup.renderPass,
            state.nativePipelineLayout, cmd.pipeline, pipeline, setup.attachments, mDescriptor,
            state.currentPixelLocalPassIndex, *context.pixelLocalInputDescriptorCache);

        if (previousPipelineLayout != state.nativePipelineLayout)
        {
            state.nativeBoundDescriptorBindings.boundMask = 0u;
            for (uint32_t groupIndex = 0u; groupIndex < VKMaxBindGroupCount; ++groupIndex)
            {
                if (const DescriptorBindingState *desiredState = getDescriptorBinding(state.descriptorBindings, groupIndex))
                {
                    bindRenderPassDescriptorBindingIfNeeded(commandBuffer, state.pipeline, state.pipelineLayout,
                        state.nativePipelineLayout, groupIndex, *desiredState, state.nativeBoundDescriptorBindings);
                }
            }
        }
    }

    void VKRenderPassEncoder::replaySetArguments(ReplayContext &context, const Private::RenderSetArguments &cmd)
    {
        auto &state = *context.state;
        const VKArgumentAllocation &allocation = mArgumentAllocations[cmd.payload];
        if (const auto table = allocation.arguments->getResourceTable())
        {
            const DescriptorBindingState desired{nullptr, nullptr, table, true};
            bindCompatibleDescriptorBindingStateIfNeeded(context.commandBuffer, vk::PipelineBindPoint::eGraphics,
                state.nativePipelineLayout, 0u, desired, state.nativeBoundDescriptorBindings);
        }
        if (allocation.address != 0u)
        {
            context.commandBuffer.pushConstants(state.nativePipelineLayout, ArgumentShaderStages, 0u, 8u, &allocation.address);
        }
    }

    void VKRenderPassEncoder::replaySetBindGroup(ReplayContext &context, const Private::RenderSetBindGroup &cmd)
    {
        auto &state = *context.state;
        const DescriptorBindingState desiredState = {cmd.group, nullptr, vk::DescriptorSet{}, false};
        const DescriptorBindingState *existing = getDescriptorBinding(state.descriptorBindings, cmd.index);
        if (existing != nullptr && areDescriptorBindingStatesEquivalent(*existing, desiredState))
        {
            if (state.pipeline != nullptr)
            {
                bindRenderPassDescriptorBindingIfNeeded(context.commandBuffer, state.pipeline, state.pipelineLayout,
                    state.nativePipelineLayout, cmd.index, desiredState, state.nativeBoundDescriptorBindings);
            }
            return;
        }
        setDescriptorBinding(state.descriptorBindings, cmd.index, desiredState);
        context.diagnostics->recordBindGroupSet(cmd.group != nullptr ? static_cast<const VKBindGroup &>(*cmd.group).getLabelName() : eastl::string{});
        bindRenderPassDescriptorBindingIfNeeded(context.commandBuffer, state.pipeline, state.pipelineLayout,
            state.nativePipelineLayout, cmd.index, desiredState, state.nativeBoundDescriptorBindings);
    }

    void VKRenderPassEncoder::replayDrawIndirect(ReplayContext &context, const Private::RenderDrawIndirect &cmd)
    {
        context.diagnostics->recordDrawIndirect(cmd.indexed);
        const vk::Buffer cmdBuf = static_cast<VKBuffer *>(cmd.commands.buffer.get())->getNativeBuffer();
        if (!cmd.counter.buffer.isNull())
        {
            const vk::Buffer countBuf = static_cast<VKBuffer *>(cmd.counter.buffer.get())->getNativeBuffer();
            if (cmd.indexed)
            {
                context.commandBuffer.drawIndexedIndirectCount(cmdBuf, cmd.commands.offset, countBuf, cmd.counter.offset, cmd.maxCount, cmd.stride);
            }
            else
            {
                context.commandBuffer.drawIndirectCount(cmdBuf, cmd.commands.offset, countBuf, cmd.counter.offset, cmd.maxCount, cmd.stride);
            }
        }
        else if (cmd.indexed)
        {
            const uint32_t stride = cmd.stride == 0u ? static_cast<uint32_t>(sizeof(IndirectIndexedRenderCommand)) : cmd.stride;
            context.commandBuffer.drawIndexedIndirect(cmdBuf, cmd.commands.offset, cmd.maxCount, stride);
        }
        else
        {
            const uint32_t stride = cmd.stride == 0u ? static_cast<uint32_t>(sizeof(IndirectRenderCommand)) : cmd.stride;
            context.commandBuffer.drawIndirect(cmdBuf, cmd.commands.offset, cmd.maxCount, stride);
        }
    }

    void VKRenderPassEncoder::replayDrawPixels(ReplayContext &context, const Private::RenderDrawPixels &)
    {
        setFullAttachmentViewportAndScissor(context.commandBuffer, context.setup->attachments);
        context.diagnostics->recordDraw();
        context.commandBuffer.draw(3u, 1u, 0u, 0u);
    }

    void VKRenderPassEncoder::replayNextPixelLocalPass(ReplayContext &context, const Private::RenderNextPixelLocalPass &)
    {
        auto &state = *context.state;
        context.commandBuffer.nextSubpass(vk::SubpassContents::eInline);
        ++state.currentPixelLocalPassIndex;
        state.pipeline = nullptr;
        state.pipelineLayout = nullptr;
        state.nativePipelineLayout = nullptr;
        state.nativeBoundDescriptorBindings.boundMask = 0u;
        setFullAttachmentViewportAndScissor(context.commandBuffer, context.setup->attachments);
    }
} // namespace GVM::RHI::Vulkan
