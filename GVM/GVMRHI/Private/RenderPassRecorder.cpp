#include "RenderPassRecorder.hpp"

#include <GVMRHI/Private/GEnumUtils.hpp>

#include <EASTL/algorithm.h>

namespace GVM::RHI::Private
{
    uint32_t RenderPassRecorder::getIndexFormatSize(IndexFormat format) noexcept
    {
        if (format == IndexFormat::Uint16)
        {
            return 2u;
        }
        GVM_REQUIRE(format == IndexFormat::Uint32, "Index binding requires Uint16 or Uint32 index format.");
        return 4u;
    }

    void RenderPassRecorder::init(const RenderPassDescriptor &descriptor)
    {
        clear();
        mDescriptor = descriptor;
        GVM_REQUIRE(!descriptor.colorAttachments.empty() || !descriptor.depthStencilAttachment.view.isNull(),
            "RenderPassEncoder requires at least one attachment.");
        for (const auto &att : descriptor.colorAttachments)
        {
            GVM_REQUIRE(!att.view.isNull(), "RenderPassEncoder received a null color attachment view.");
        }
        mAccessBuilder = PixelLocalPassAccessBuilder{};
        mCurrentPhaseIndex = 0u;
    }

    void RenderPassRecorder::setViewport(float x, float y, float width, float height, float minDepth, float maxDepth)
    {
        mCommands.push_back(RenderSetViewport{x, y, width, height, minDepth, maxDepth});
    }

    void RenderPassRecorder::setScissorRect(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
    {
        mCommands.push_back(RenderSetScissorRect{x, y, width, height});
    }

    void RenderPassRecorder::setPipeline(RenderPipeline pipeline, const RenderPipelineDescriptor *pipelineDescriptor)
    {
        GVM_REQUIRE(pipeline != nullptr, "RenderPassEncoder::setPipeline requires a valid pipeline.");
        mPipelineDescriptor = pipelineDescriptor;
        mCommands.push_back(RenderSetPipeline{eastl::move(pipeline)});
    }

    void RenderPassRecorder::setArguments(uint32_t payload)
    {
        GVM_REQUIRE(mPipelineDescriptor != nullptr, "RenderPassEncoder::setArguments requires a bound pipeline.");
        mCommands.push_back(RenderSetArguments{payload});
    }

    void RenderPassRecorder::setBindGroup(BindGroup group, uint32_t groupIndex)
    {
        GVM_REQUIRE(group != nullptr, "RenderPassEncoder::setBindGroup requires a valid bind group.");
        mCommands.push_back(RenderSetBindGroup{eastl::move(group), groupIndex});
    }

    void RenderPassRecorder::setVertexBuffer(BufferRange buffer, uint32_t slot)
    {
        GVM_REQUIRE(!buffer.buffer.isNull(), "RenderPassEncoder::setVertexBuffer requires a valid buffer.");
        mCommands.push_back(RenderSetVertexBuffer{eastl::move(buffer), slot});
    }

    void RenderPassRecorder::setIndexBuffer(BufferRange buffer, IndexFormat format, uint32_t payload)
    {
        (void)getIndexFormatSize(format);
        mIndexFormat = format;
        mCommands.push_back(RenderSetIndexBuffer{eastl::move(buffer), format, payload});
    }

    void RenderPassRecorder::draw(uint32_t vertexCount, uint32_t instanceCount, uint32_t firstVertex, uint32_t firstInstance)
    {
        GVM_REQUIRE(mPipelineDescriptor != nullptr, "RenderPassEncoder::draw requires a bound pipeline.");
        recordPixelLocalDrawAccess();
        mCommands.push_back(RenderDraw{vertexCount, instanceCount, firstVertex, firstInstance});
    }

    void RenderPassRecorder::drawIndexed(uint32_t indexCount, uint32_t instanceCount, uint32_t firstIndex, int32_t baseVertex, uint32_t firstInstance)
    {
        GVM_REQUIRE(mPipelineDescriptor != nullptr, "RenderPassEncoder::drawIndexed requires a bound pipeline.");
        GVM_REQUIRE(mIndexFormat != IndexFormat::Undefined, "RenderPassEncoder::drawIndexed requires a bound index buffer.");
        recordPixelLocalDrawAccess();
        mCommands.push_back(RenderDrawIndexed{indexCount, instanceCount, firstIndex, baseVertex, firstInstance});
    }

    void RenderPassRecorder::drawIndirect(BufferRange commands, uint32_t count, uint32_t stride, bool indexed, uint32_t payload)
    {
        GVM_REQUIRE(mPipelineDescriptor != nullptr, "RenderPassEncoder::drawIndirect requires a bound pipeline.");
        stride = resolveIndirectDrawStride(commands, count, stride, indexed);
        recordPixelLocalDrawAccess();
        mCommands.push_back(RenderDrawIndirect{eastl::move(commands), BufferRange{}, count, stride, indexed, payload});
    }

    bool RenderPassRecorder::drawIndirectCount(BufferRange commands, BufferRange counter, uint32_t maxDrawCount, uint32_t stride, bool indexed, uint32_t payload)
    {
        GVM_REQUIRE(mPipelineDescriptor != nullptr, "RenderPassEncoder::drawIndirectCount requires a bound pipeline.");
        stride = resolveIndirectDrawStride(commands, maxDrawCount, stride, indexed);
        GVM_REQUIRE(counter.size >= sizeof(uint32_t), "Indirect count requires at least one aligned uint32.");
        if (maxDrawCount == 0u)
        {
            return false;
        }
        counter.size = sizeof(uint32_t);
        recordPixelLocalDrawAccess();
        mCommands.push_back(RenderDrawIndirect{eastl::move(commands), eastl::move(counter), maxDrawCount, stride, indexed, payload});
        return true;
    }

    void RenderPassRecorder::drawPixels()
    {
        GVM_REQUIRE(mPipelineDescriptor != nullptr, "RenderPassEncoder::drawPixels requires a bound pipeline.");
        recordPixelLocalDrawAccess();
        mCommands.push_back(RenderDrawPixels{});
    }

    void RenderPassRecorder::nextPixelLocalPass()
    {
        const uint32_t passCount = mDescriptor.pixelLocal.enabled ? eastl::max(1u, mDescriptor.pixelLocal.passCount) : 1u;
        GVM_REQUIRE(mCurrentPhaseIndex + 1u < passCount, "RenderPassEncoder::nextPixelLocalPass exceeded declared pixelLocal pass count.");
        mAccessBuilder.nextPass();
        ++mCurrentPhaseIndex;
        mPipelineDescriptor = nullptr;
        mCommands.push_back(RenderNextPixelLocalPass{});
    }

    eastl::vector<PixelLocalPassAttachmentAccess> RenderPassRecorder::end()
    {
        const uint32_t passCount = mDescriptor.pixelLocal.enabled ? eastl::max(1u, mDescriptor.pixelLocal.passCount) : 1u;
        GVM_REQUIRE(passCount <= 1u || mCurrentPhaseIndex + 1u == passCount,
            "RenderPassEncoder::end called before all declared pixelLocal passes were reached.");
        return mDescriptor.pixelLocal.enabled ? mAccessBuilder.finish() : eastl::vector<PixelLocalPassAttachmentAccess>{};
    }

    eastl::span<const RenderCommand> RenderPassRecorder::getCommands() const
    {
        return {mCommands.data(), mCommands.size()};
    }

    void RenderPassRecorder::clear()
    {
        mDescriptor = {};
        mCommands.clear();
        mPipelineDescriptor = nullptr;
        mIndexFormat = IndexFormat::Undefined;
    }

    void RenderPassRecorder::recordPixelLocalDrawAccess()
    {
        if (!mDescriptor.pixelLocal.enabled || mPipelineDescriptor == nullptr)
        {
            return;
        }
        const PixelLocalPassAttachmentAccess access = hasExplicitPixelLocalAttachmentAccess(mPipelineDescriptor->pixelLocalAttachmentAccess)
            ? mPipelineDescriptor->pixelLocalAttachmentAccess
            : derivePixelLocalAttachmentWriteAccessFromRenderPipelineDescriptor(*mPipelineDescriptor);
        mAccessBuilder.appendTask(access);
    }
} // namespace GVM::RHI::Private
