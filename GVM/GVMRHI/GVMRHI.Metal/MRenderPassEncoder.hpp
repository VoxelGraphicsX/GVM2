#pragma once
#include "MDefines.hpp"
#include "MArguments.hpp"
#include "MBuffer.hpp"
#include <EASTL/array.h>
#include <EASTL/unordered_map.h>
#include <GVMRHI/GVMRHI.hpp>
#include <GVMRHI/Private/RenderPassRecorder.hpp>
#include <Metal/Metal.hpp>

namespace GVM::RHI::Metal
{
    struct MIndirectIndexedRenderCommandConvertOptions;

    /** Captures the render state visible to one recorded command during indirect preparation and replay. */
    struct DrawCommandCacheData
    {
        bool hasIndexBuffer = false;
        BufferRange indexBuffer;
        IndexFormat indexFormat = IndexFormat::Undefined;
        uint32_t indexBufferPayload = 0;
        RenderPipeline pipeline = nullptr;
        eastl::unordered_map<uint32_t, BindGroup> bindgroups;
    };

    /** Holds the native indirect resources one recorded indirect draw resolves and replays. */
    struct MIndirectDrawState
    {
        NS::SharedPtr<MTL::Buffer> nativeIndirectBuffer;
        NS::SharedPtr<MTL::Buffer> nativeCountBuffer;
        eastl::shared_ptr<NativeIndirectCommandBufferCache> indirectCommands;
        NativeIndirectCommandBuffer nativeAllocation;
    };

    class MRenderPassEncoder final : public RenderPassEncoderImpl
    {
    public:
        MRenderPassEncoder() = default;
        ~MRenderPassEncoder() override;
        void init(MDevice *device, MCommandEncoder *commandEncoder, const RenderPassDescriptor &descriptor);
        void setScissorRect(uint32_t x, uint32_t y, uint32_t width, uint32_t height) override;
        void setViewport(float x, float y, float width, float height, float minDepth, float maxDepth) override;
        void drawFullscreenTexture(Texture source, const RenderToSwapchainDescriptor &descriptor) override;
        void setPipeline(RenderPipeline pipeline) override;
        void setBindGroup(BindGroup group, uint32_t groupIndex) override;
        void setArguments(Arguments arguments) override;
        void setVertexBuffer(BufferRange buffer, uint32_t slot) override;
        void setIndexBuffer(BufferRange buffer, IndexFormat format) override;
        void draw(uint32_t vertexCount, uint32_t instanceCount, uint32_t firstVertex, uint32_t firstInstance) override;
        void drawIndexed(uint32_t indexCount, uint32_t instanceCount, uint32_t firstIndex, int32_t baseVertex, uint32_t firstInstance) override;
        void drawIndirect(BufferRange buffer, uint32_t indirectCommandCount, uint32_t stride) override;
        void drawIndexedIndirect(BufferRange indirectBuffer, uint32_t indirectCommandCount, uint32_t stride) override;
        void drawIndirectCount(BufferRange indirectBuffer, BufferRange countBuffer, uint32_t maxDrawCount, uint32_t stride) override;
        void drawIndexedIndirectCount(BufferRange indirectBuffer, BufferRange countBuffer, uint32_t maxDrawCount, uint32_t stride) override;
        void drawPixels() override;
        void nextPixelLocalPass() override;
        void end() override;

    private:
        using IndirectConversionCounts = eastl::unordered_map<MTL::Buffer *, eastl::array<uint32_t, 2>>;

        /** Returns whether the currently recorded render pipeline declares an Args layout. */
        bool recordingPipelineDeclaresArguments() const;

        void recordDrawIndirectCommon(BufferRange indirectBuffer, uint32_t count, uint32_t stride, bool indexed);
        void recordDrawIndirectCountCommon(BufferRange indirectBuffer, BufferRange countBuffer, uint32_t maxDrawCount, uint32_t stride, bool indexed);
        void prepareIndirectCommands();
        void prepareIndirectDraw(const Private::RenderDrawIndirect &draw, MIndirectDrawState &entry,
            const DrawCommandCacheData &state, IndirectConversionCounts &counts,
            eastl::vector<MIndirectIndexedRenderCommandConvertOptions> &options);
        void beginNativeRenderPass(MCommandEncoder &commandEncoder);
        void replayCommand();
        void setBindGroupInternal(const Private::RenderSetBindGroup &descriptor, const DrawCommandCacheData &cacheData);
        void drawIndirectInternal(const Private::RenderDrawIndirect &descriptor, const DrawCommandCacheData &cacheData);

        MTL::RenderCommandEncoder *mNativeRenderEncoder = nullptr;
        Private::RenderPassRecorder mRecorder;
        eastl::vector<MArgumentAllocation> mArgumentAllocations;
        eastl::vector<NS::SharedPtr<MTL::Buffer>> mIndexBuffers;
        eastl::vector<MIndirectDrawState> mIndirectDraws;
        RenderPassDescriptor mDescriptor;
        uint32_t attachmentWidth = 0;
        uint32_t attachmentHeight = 0;
        bool mEnded = false;
        bool mWroteBindlessTexture = false;
        const MRenderPipeline *mRecordingPipeline = nullptr;
        bool mHasRecordedArguments = false;
        MDevice *mDevice = nullptr;
        MTL::CommandBuffer *mCommandBuffer = nullptr;
        MCommandEncoder *mWeakCommandEncoder = nullptr;
    };
} // namespace GVM::RHI::Metal
