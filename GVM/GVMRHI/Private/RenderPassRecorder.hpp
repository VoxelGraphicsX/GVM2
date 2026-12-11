#pragma once

#include <GVMRHI/GVMRHI.hpp>
#include <GVMRHI/Private/PixelLocalPassAccess.hpp>

#include <EASTL/span.h>
#include <EASTL/variant.h>
#include <EASTL/vector.h>

#include <cstdint>

namespace GVM::RHI::Private
{
    /** Deferred viewport assignment replayed verbatim by the backend. */
    struct RenderSetViewport
    {
        float x = 0.0f;
        float y = 0.0f;
        float width = 0.0f;
        float height = 0.0f;
        float minDepth = 0.0f;
        float maxDepth = 1.0f;
    };

    /** Deferred scissor assignment replayed verbatim by the backend. */
    struct RenderSetScissorRect
    {
        uint32_t x = 0;
        uint32_t y = 0;
        uint32_t width = 0;
        uint32_t height = 0;
    };

    /** Deferred pipeline selection; replay resolves the native pipeline from the retained handle. */
    struct RenderSetPipeline
    {
        RenderPipeline pipeline = nullptr;
    };

    /** Deferred Args binding; payload indexes the backend-owned allocation side table. */
    struct RenderSetArguments
    {
        uint32_t payload = 0;
    };

    /** Deferred bind-group assignment at one pipeline-layout index. */
    struct RenderSetBindGroup
    {
        BindGroup group = nullptr;
        uint32_t index = 0;
    };

    /** Deferred vertex-buffer binding at one input slot. */
    struct RenderSetVertexBuffer
    {
        BufferRange buffer;
        uint32_t slot = 0;
    };

    /** Deferred index-buffer binding; payload indexes the backend-owned native buffer side table. */
    struct RenderSetIndexBuffer
    {
        BufferRange buffer;
        IndexFormat format = IndexFormat::Undefined;
        uint32_t payload = 0;
    };

    /** Deferred ordinary draw call. */
    struct RenderDraw
    {
        uint32_t vertexCount = 0;
        uint32_t instanceCount = 0;
        uint32_t firstVertex = 0;
        uint32_t firstInstance = 0;
    };

    /** Deferred indexed draw call. */
    struct RenderDrawIndexed
    {
        uint32_t indexCount = 0;
        uint32_t instanceCount = 0;
        uint32_t firstIndex = 0;
        int32_t baseVertex = 0;
        uint32_t firstInstance = 0;
    };

    /** Deferred indirect draw, indexed or ordinary, optionally GPU-counted; counter.buffer is null when not counted. */
    struct RenderDrawIndirect
    {
        BufferRange commands;
        BufferRange counter;
        uint32_t maxCount = 0;
        uint32_t stride = 0;
        bool indexed = false;
        uint32_t payload = 0;
    };

    /** Deferred fullscreen pixel-local draw for framebuffer-fetch pipelines. */
    struct RenderDrawPixels
    {
    };

    /** Deferred pixel-local pass boundary inside one render pass. */
    struct RenderNextPixelLocalPass
    {
    };

    /** One backend-neutral deferred render command; each backend maps it to native lowering during replay. */
    using RenderCommand = eastl::variant<
        RenderSetViewport,
        RenderSetScissorRect,
        RenderSetPipeline,
        RenderSetArguments,
        RenderSetBindGroup,
        RenderSetVertexBuffer,
        RenderSetIndexBuffer,
        RenderDraw,
        RenderDrawIndexed,
        RenderDrawIndirect,
        RenderDrawPixels,
        RenderNextPixelLocalPass>;

    /** Owns the deferred render command list and per-phase pixel-local access metadata for one render pass. */
    class RenderPassRecorder
    {
    public:
        /** Returns the byte size of one index element; terminates on non-concrete formats. */
        static uint32_t getIndexFormatSize(IndexFormat format) noexcept;

        /** Resets recorded state for a new render pass descriptor. */
        void init(const RenderPassDescriptor &descriptor);

        void setViewport(float x, float y, float width, float height, float minDepth, float maxDepth);
        void setScissorRect(uint32_t x, uint32_t y, uint32_t width, uint32_t height);
        void setPipeline(RenderPipeline pipeline, const RenderPipelineDescriptor *pipelineDescriptor);
        void setArguments(uint32_t payload);
        void setBindGroup(BindGroup group, uint32_t groupIndex);
        void setVertexBuffer(BufferRange buffer, uint32_t slot);
        void setIndexBuffer(BufferRange buffer, IndexFormat format, uint32_t payload);
        void draw(uint32_t vertexCount, uint32_t instanceCount, uint32_t firstVertex, uint32_t firstInstance);
        void drawIndexed(uint32_t indexCount, uint32_t instanceCount, uint32_t firstIndex, int32_t baseVertex, uint32_t firstInstance);
        void drawIndirect(BufferRange commands, uint32_t count, uint32_t stride, bool indexed, uint32_t payload);
        bool drawIndirectCount(BufferRange commands, BufferRange counter, uint32_t maxDrawCount, uint32_t stride, bool indexed, uint32_t payload);
        void drawPixels();
        void nextPixelLocalPass();
        /** Finalizes pixel-local pass accesses (empty when pixelLocal is disabled). */
        eastl::vector<PixelLocalPassAttachmentAccess> end();
        /** Returns the recorded command list for backend replay. */
        eastl::span<const RenderCommand> getCommands() const;
        /** Releases all recorded commands and transient state after backend replay finishes. */
        void clear();

    private:
        void recordPixelLocalDrawAccess();

        RenderPassDescriptor mDescriptor = {};
        eastl::vector<RenderCommand> mCommands;
        const RenderPipelineDescriptor *mPipelineDescriptor = nullptr;
        IndexFormat mIndexFormat = IndexFormat::Undefined;
        PixelLocalPassAccessBuilder mAccessBuilder;
        uint32_t mCurrentPhaseIndex = 0u;
    };
} // namespace GVM::RHI::Private
