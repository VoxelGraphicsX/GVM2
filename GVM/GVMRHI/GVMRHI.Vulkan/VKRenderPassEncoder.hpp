#pragma once

#include "VKBindingUtils.hpp"
#include "VKArguments.hpp"
#include "VKCommon.hpp"
#include "VKRenderPassFramebufferCache.hpp"
#include "VKDiagnostics.hpp"

#include <GVMRHI/Private/RenderPassRecorder.hpp>

#include <EASTL/unordered_map.h>
#include <EASTL/vector.h>

namespace GVM::RHI::Vulkan
{
    /** Attachment views, clear values, and render-area metadata prepared for one render-pass replay. */
    struct AttachmentContext
    {
        eastl::vector<vk::ImageView> imageViews;
        eastl::vector<vk::ClearValue> clearValues;
        eastl::vector<vk::ImageView> pixelLocalInputImageViews;
        eastl::vector<uint32_t> pixelLocalInputColorAttachmentIndices;
        uint32_t width = 0u;
        uint32_t height = 0u;
        uint32_t layers = 1u;
    };

    /** Resolved render pass and framebuffer pair used to replay one recorded render pass. */
    struct RenderPassSetup
    {
        AttachmentContext attachments = {};
        vk::RenderPass renderPass = nullptr;
        VKRenderPassFramebufferCache::FramebufferHandle framebuffer = {};
    };

    /** Stores one transient pixel-local input descriptor set that is valid for the active command encoder frame. */
    struct PixelLocalInputDescriptorCacheEntry
    {
        vk::RenderPass renderPass = nullptr;
        vk::DescriptorSetLayout descriptorSetLayout = nullptr;
        uint32_t pixelLocalPassIndex = 0u;
        RenderPipeline pipeline = nullptr;
        eastl::vector<vk::ImageView> framebufferImageViews;
        vk::DescriptorSet descriptorSet = nullptr;
    };

    class VKRenderPassEncoder final : public RenderPassEncoderImpl
    {
    public:
        VKRenderPassEncoder() = default;
        ~VKRenderPassEncoder() override;

        void init(VKDevice *device, VKCommandEncoder *commandEncoder, const RenderPassDescriptor &descriptor);

        void setScissorRect(uint32_t x, uint32_t y, uint32_t width, uint32_t height) override;
        void setViewport(float x, float y, float width, float height, float minDepth, float maxDepth) override;
        void drawFullscreenTexture(Texture source, const RenderToSwapchainDescriptor &descriptor) override;
        void setPipeline(RenderPipeline pipeline) override;
        /** Captures the selected pipeline's Args and records their immutable root address. */
        void setArguments(Arguments arguments) override;
        void setBindGroup(BindGroup group, uint32_t groupIndex) override;
        void setVertexBuffer(BufferRange buffer, uint32_t slot) override;
        void setIndexBuffer(BufferRange buffer, IndexFormat format) override;
        void draw(uint32_t vertexCount, uint32_t instanceCount, uint32_t firstVertex, uint32_t firstInstance) override;
        void drawIndexed(uint32_t indexCount, uint32_t instanceCount, uint32_t firstIndex, int32_t baseVertex, uint32_t firstInstance) override;
        void drawIndirect(BufferRange indirectBuffer, uint32_t indirectCommandCount, uint32_t stride) override;
        void drawIndexedIndirect(BufferRange indirectBuffer, uint32_t indirectCommandCount, uint32_t stride) override;
        /** Records a GPU-counted draw with explicit command and counter ranges. */
        void drawIndirectCount(BufferRange indirectBuffer, BufferRange countBuffer, uint32_t maxDrawCount, uint32_t stride) override;
        /** Records indexed GPU-counted work with explicit command and counter ranges. */
        void drawIndexedIndirectCount(BufferRange indirectBuffer, BufferRange countBuffer, uint32_t maxDrawCount, uint32_t stride) override;
        void drawPixels() override;
        void nextPixelLocalPass() override;
        void end() override;

    private:
        /// Tracks active pipeline, descriptor bindings, and subpass index while replaying render commands.
        struct ReplayState
        {
            RenderPipeline pipeline = nullptr;
            PipelineLayout pipelineLayout = nullptr;
            vk::PipelineLayout nativePipelineLayout = nullptr;
            DescriptorBindingTable descriptorBindings;
            DescriptorBindingTable nativeBoundDescriptorBindings;
            uint32_t currentPixelLocalPassIndex = 0u;
        };

        /// Bundles the per-replay state shared by the extracted replay member functions.
        struct ReplayContext
        {
            vk::CommandBuffer commandBuffer;
            VKCommandEncoder *commandEncoder;
            const RenderPassSetup *setup;
            ReplayState *state;
            eastl::vector<PixelLocalInputDescriptorCacheEntry> *pixelLocalInputDescriptorCache;
            VKRenderPassReplayDiagnostics *diagnostics;
        };

        void replayRenderPass();
        void drawIndirectImpl(const char *apiName, BufferRange indirectBuffer, uint32_t indirectCommandCount, uint32_t stride, bool indexed);
        void drawIndirectCountImpl(const char *apiName, BufferRange indirectBuffer, BufferRange countBuffer, uint32_t maxDrawCount, uint32_t stride, bool indexed);
        void beginReplay(ReplayContext &context);
        void endReplay(ReplayContext &context);
        void replaySetPipeline(ReplayContext &context, const Private::RenderSetPipeline &typedCommand);
        void replaySetArguments(ReplayContext &context, const Private::RenderSetArguments &typedCommand);
        void replaySetBindGroup(ReplayContext &context, const Private::RenderSetBindGroup &typedCommand);
        void replayDrawIndirect(ReplayContext &context, const Private::RenderDrawIndirect &typedCommand);
        void replayDrawPixels(ReplayContext &context, const Private::RenderDrawPixels &typedCommand);
        void replayNextPixelLocalPass(ReplayContext &context, const Private::RenderNextPixelLocalPass &typedCommand);
        void enqueueBindGroupPreparation(BindGroup group);
        void enqueueArgumentTextures();
        void enqueueExplicitSampledTexture(Texture texture);
        void ensureOpen(const char *apiName) const;

        VKDevice *mDevice = nullptr;
        VKCommandEncoder *mCommandEncoder = nullptr;
        RenderPassDescriptor mDescriptor = {};
        Private::RenderPassRecorder mRecorder;
        eastl::vector<VKArgumentAllocation> mArgumentAllocations;
        eastl::unordered_map<const VKBindGroup *, BindGroup> mPendingBindGroupPreparations;
        eastl::vector<VKTaskDependencyResolver::BufferRangeSyncRequest> mPendingBufferPreparations;
        VKRenderPipeline *mRecordingPipeline = nullptr;
        VKArguments *mCurrentArguments = nullptr;
        eastl::vector<VKTaskDependencyResolver::TextureSubresourceSyncRequest> mPendingArgumentTextures;
        eastl::unordered_map<const VKTexture *, eastl::vector<size_t>> mArgumentTextureIndices;
        eastl::unordered_map<const VKTexture *, Texture> mExplicitSampledTextures;
        bool mEnded = false;
    };
} // namespace GVM::RHI::Vulkan
