#include "MRenderPassEncoder.hpp"
#include "MBindGroup.hpp"
#include "MBuffer.hpp"
#include "MCommandEncoder.hpp"
#include "MDevice.hpp"
#include "MEnumUtils.hpp"
#include "MQuerySet.hpp"
#include "MRenderPipeline.hpp"
#include "MTexture.hpp"
#include <GVMRHI/Private/ArgumentValidation.hpp>
#include <cstdint>

namespace GVM::RHI::Metal
{
    namespace
    {
        bool isBindlessAttachmentView(const TextureView &view) noexcept
        {
            const TextureImpl *tex = !view.isNull() ? view->getSourceTexture() : nullptr;
            return tex != nullptr && (static_cast<const MTexture *>(tex)->getUsage() & TextureUsage::TextureBinding) != 0u;
        }

        const MRenderPipeline &getActivePipeline(const DrawCommandCacheData &cacheData)
        {
            GVM_REQUIRE(cacheData.pipeline != nullptr, "Render draw requires a render pipeline to be bound first.");
            return *static_cast<MRenderPipeline *>(cacheData.pipeline.get());
        }

        uint32_t translatePrimitiveTypeToIndirectToken(MTL::PrimitiveType primitiveType)
        {
            switch (primitiveType)
            {
            case MTL::PrimitiveTypePoint: return MIndirectRenderCommandDrawPrimitiveType::point;
            case MTL::PrimitiveTypeLine: return MIndirectRenderCommandDrawPrimitiveType::line;
            case MTL::PrimitiveTypeLineStrip: return MIndirectRenderCommandDrawPrimitiveType::lineStrip;
            case MTL::PrimitiveTypeTriangle: return MIndirectRenderCommandDrawPrimitiveType::triangle;
            case MTL::PrimitiveTypeTriangleStrip: return MIndirectRenderCommandDrawPrimitiveType::triangleStrip;
            }
            GVM_FATAL("Unsupported Metal primitive type for indirect draw conversion.");
        }
    } // namespace

    MRenderPassEncoder::~MRenderPassEncoder()
    {
        GVM_REQUIRE(mEnded, "MRenderPassEncoder destroyed without calling end().");
    }

    void MRenderPassEncoder::init(MDevice *device, MCommandEncoder *commandEncoder, const RenderPassDescriptor &descriptor)
    {
        mDevice = device;
        mDescriptor = descriptor;
        mEnded = false;
        mRecordingPipeline = nullptr;
        mHasRecordedArguments = false;
        mNativeRenderEncoder = nullptr;
        mWeakCommandEncoder = commandEncoder;
        mCommandBuffer = commandEncoder->getNativeCommandEncoder();
        mArgumentAllocations.clear();
        mIndexBuffers.clear();
        mIndirectDraws.clear();
        mRecorder.init(descriptor);

        for (const auto &att : descriptor.colorAttachments)
        {
            mWeakCommandEncoder->retainTextureView(att.view);
        }
        if (!descriptor.depthStencilAttachment.view.isNull())
        {
            mWeakCommandEncoder->retainTextureView(descriptor.depthStencilAttachment.view);
        }
        const TextureView &primaryView = !descriptor.colorAttachments.empty()
            ? descriptor.colorAttachments[0].view
            : descriptor.depthStencilAttachment.view;
        if (!primaryView.isNull())
        {
            attachmentWidth = primaryView->getWidth();
            attachmentHeight = primaryView->getHeight();
        }
    }

    void MRenderPassEncoder::setScissorRect(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
    {
        GVM_REQUIRE(!mEnded, "MRenderPassEncoder::setScissorRect called on a closed render pass.");
        mRecorder.setScissorRect(x, y, width, height);
    }

    void MRenderPassEncoder::setViewport(float x, float y, float width, float height, float minDepth, float maxDepth)
    {
        GVM_REQUIRE(!mEnded, "MRenderPassEncoder::setViewport called on a closed render pass.");
        mRecorder.setViewport(x, y, width, height, minDepth, maxDepth);
    }

    void MRenderPassEncoder::drawFullscreenTexture(Texture source, const RenderToSwapchainDescriptor &descriptor)
    {
        GVM_REQUIRE(!mEnded, "MRenderPassEncoder::drawFullscreenTexture called on a closed render pass.");
        GVM_REQUIRE(!mDescriptor.colorAttachments.empty() && !mDescriptor.colorAttachments[0].view.isNull(),
            "MRenderPassEncoder::drawFullscreenTexture requires a color attachment.");
        mWeakCommandEncoder->retainTexture(source);
        auto *targetView = static_cast<MTextureView *>(mDescriptor.colorAttachments[0].view.get());
        setViewport(0.0f, 0.0f, static_cast<float>(attachmentWidth), static_cast<float>(attachmentHeight), 0.0f, 1.0f);
        setScissorRect(0u, 0u, attachmentWidth, attachmentHeight);
        mDevice->getFullscreenTextureExecutor().encode(*this, source, targetView->getFormat(), descriptor);
    }

    bool MRenderPassEncoder::recordingPipelineDeclaresArguments() const
    {
        if (mRecordingPipeline == nullptr || mRecordingPipeline->getDescriptor().layout == nullptr)
        {
            return false;
        }
        const auto *layout = static_cast<const MPipelineLayout *>(mRecordingPipeline->getDescriptor().layout.get());
        return layout->getDescriptor().arguments.byteSize != 0u;
    }

    void MRenderPassEncoder::setPipeline(RenderPipeline pipeline)
    {
        GVM_REQUIRE(!mEnded, "MRenderPassEncoder::setPipeline called on a closed render pass.");
        GVM_REQUIRE(pipeline != nullptr, "MRenderPassEncoder::setPipeline requires a non-null render pipeline.");
        auto *impl = static_cast<MRenderPipeline *>(pipeline.get());
        if (mRecordingPipeline != impl)
        {
            mRecordingPipeline = impl;
            mHasRecordedArguments = false;
        }
        mRecorder.setPipeline(pipeline, &impl->getDescriptor());
    }

    void MRenderPassEncoder::setArguments(Arguments arguments)
    {
        GVM_REQUIRE(!mEnded, "MRenderPassEncoder::setArguments called on a closed render pass.");
        GVM_REQUIRE(mRecordingPipeline != nullptr, "MRenderPassEncoder::setArguments requires a bound render pipeline.");
        auto *snapshot = static_cast<MArguments *>(arguments.get());
        GVM_REQUIRE(snapshot != nullptr, "MRenderPassEncoder::setArguments requires a non-null Args snapshot.");
        GVM_REQUIRE(snapshot->getLayout() == mRecordingPipeline->getDescriptor().layout,
            "Render Args snapshot does not belong to the selected pipeline layout.");
        const auto allocation = mWeakCommandEncoder->allocateArguments(eastl::move(arguments));
        mRecorder.setArguments(static_cast<uint32_t>(mArgumentAllocations.size()));
        mArgumentAllocations.push_back(allocation);
        mHasRecordedArguments = true;
    }

    void MRenderPassEncoder::setBindGroup(BindGroup group, uint32_t groupIndex)
    {
        GVM_REQUIRE(!mEnded, "MRenderPassEncoder::setBindGroup called on a closed render pass.");
        GVM_REQUIRE(group != nullptr && groupIndex < MetalBindGroupCount,
            "MRenderPassEncoder::setBindGroup requires a valid bind group within MetalBindGroupCount.");
        mRecorder.setBindGroup(group, groupIndex);
        mWeakCommandEncoder->retainBindGroup(group);
    }

    void MRenderPassEncoder::setVertexBuffer(BufferRange buffer, uint32_t slot)
    {
        GVM_REQUIRE(!mEnded, "MRenderPassEncoder::setVertexBuffer called on a closed render pass.");
        GVM_REQUIRE(slot < MetalMaxVertexBufferCount, "MRenderPassEncoder::setVertexBuffer slot exceeds MetalMaxVertexBufferCount.");
        (void)resolveBufferRange(*mDevice, buffer, BufferUsage::Vertex, 1u);
        mRecorder.setVertexBuffer(buffer, slot);
        mWeakCommandEncoder->retainBuffer(buffer.buffer);
    }

    void MRenderPassEncoder::setIndexBuffer(BufferRange buffer, IndexFormat format)
    {
        GVM_REQUIRE(!mEnded, "MRenderPassEncoder::setIndexBuffer called on a closed render pass.");
        auto &source = resolveBufferRange(*mDevice, buffer, BufferUsage::Index, Private::RenderPassRecorder::getIndexFormatSize(format));
        mRecorder.setIndexBuffer(buffer, format, static_cast<uint32_t>(mIndexBuffers.size()));
        mIndexBuffers.push_back(NS::RetainPtr(source.getNativeBuffer()));
        mWeakCommandEncoder->retainBuffer(buffer.buffer);
    }

    void MRenderPassEncoder::draw(uint32_t vertexCount, uint32_t instanceCount, uint32_t firstVertex, uint32_t firstInstance)
    {
        GVM_REQUIRE(!mEnded, "MRenderPassEncoder::draw called on a closed render pass.");
        Private::requireArgumentSnapshot(recordingPipelineDeclaresArguments(), mHasRecordedArguments);
        mRecorder.draw(vertexCount, instanceCount, firstVertex, firstInstance);
    }

    void MRenderPassEncoder::drawIndexed(uint32_t indexCount, uint32_t instanceCount, uint32_t firstIndex, int32_t baseVertex, uint32_t firstInstance)
    {
        GVM_REQUIRE(!mEnded, "MRenderPassEncoder::drawIndexed called on a closed render pass.");
        Private::requireArgumentSnapshot(recordingPipelineDeclaresArguments(), mHasRecordedArguments);
        mRecorder.drawIndexed(indexCount, instanceCount, firstIndex, baseVertex, firstInstance);
    }

    void MRenderPassEncoder::recordDrawIndirectCommon(BufferRange indirectBuffer, uint32_t count, uint32_t stride, bool indexed)
    {
        GVM_REQUIRE(!mEnded, "MRenderPassEncoder::drawIndirect called on a closed render pass.");
        Private::requireArgumentSnapshot(recordingPipelineDeclaresArguments(), mHasRecordedArguments);
        if (count == 0u)
        {
            return;
        }
        auto &source = resolveBufferRange(*mDevice, indirectBuffer, BufferUsage::Indirect, 4u);
        mRecorder.drawIndirect(indirectBuffer, count, stride, indexed, static_cast<uint32_t>(mIndirectDraws.size()));
        MIndirectDrawState entry;
        entry.nativeIndirectBuffer = NS::RetainPtr(source.getNativeBuffer());
        if (indexed || count > 1u)
        {
            entry.indirectCommands = source.getIndirectCommandCache();
        }
        mIndirectDraws.push_back(eastl::move(entry));
        mWeakCommandEncoder->retainBuffer(indirectBuffer.buffer);
    }

    void MRenderPassEncoder::recordDrawIndirectCountCommon(
        BufferRange indirectBuffer, BufferRange countBuffer, uint32_t maxDrawCount, uint32_t stride, bool indexed)
    {
        GVM_REQUIRE(!mEnded, "MRenderPassEncoder::drawIndirectCount called on a closed render pass.");
        Private::requireArgumentSnapshot(recordingPipelineDeclaresArguments(), mHasRecordedArguments);
        GVM_REQUIRE(maxDrawCount <= mDevice->getMaxIndirectCountDraws(),
            "MRenderPassEncoder::drawIndirectCount maxDrawCount exceeds Metal device limit.");
        auto &source = resolveBufferRange(*mDevice, indirectBuffer, BufferUsage::Indirect, 4u);
        auto &counter = resolveBufferRange(*mDevice, countBuffer, BufferUsage::Indirect, 4u);
        if (!mRecorder.drawIndirectCount(indirectBuffer, countBuffer, maxDrawCount, stride, indexed, static_cast<uint32_t>(mIndirectDraws.size())))
        {
            return;
        }
        MIndirectDrawState entry;
        entry.nativeIndirectBuffer = NS::RetainPtr(source.getNativeBuffer());
        entry.nativeCountBuffer = NS::RetainPtr(counter.getNativeBuffer());
        entry.indirectCommands = source.getIndirectCommandCache();
        mIndirectDraws.push_back(eastl::move(entry));
        mWeakCommandEncoder->retainBuffer(indirectBuffer.buffer);
        mWeakCommandEncoder->retainBuffer(countBuffer.buffer);
    }

    void MRenderPassEncoder::drawIndirect(BufferRange b, uint32_t n, uint32_t s) { recordDrawIndirectCommon(b, n, s, false); }
    void MRenderPassEncoder::drawIndexedIndirect(BufferRange b, uint32_t n, uint32_t s) { recordDrawIndirectCommon(b, n, s, true); }
    void MRenderPassEncoder::drawIndirectCount(BufferRange b, BufferRange c, uint32_t n, uint32_t s) { recordDrawIndirectCountCommon(b, c, n, s, false); }
    void MRenderPassEncoder::drawIndexedIndirectCount(BufferRange b, BufferRange c, uint32_t n, uint32_t s) { recordDrawIndirectCountCommon(b, c, n, s, true); }

    void MRenderPassEncoder::drawPixels()
    {
        GVM_REQUIRE(!mEnded, "MRenderPassEncoder::drawPixels called on a closed render pass.");
        Private::requireArgumentSnapshot(recordingPipelineDeclaresArguments(), mHasRecordedArguments);
        mRecorder.drawPixels();
    }

    void MRenderPassEncoder::nextPixelLocalPass()
    {
        GVM_REQUIRE(!mEnded, "MRenderPassEncoder::nextPixelLocalPass called on a closed render pass.");
        mRecordingPipeline = nullptr;
        mHasRecordedArguments = false;
        mRecorder.nextPixelLocalPass();
    }

    void MRenderPassEncoder::prepareIndirectCommands()
    {
        if (mIndirectDraws.empty())
        {
            return;
        }
        eastl::vector<MIndirectIndexedRenderCommandConvertOptions> options;
        IndirectConversionCounts conversionCounts;
        DrawCommandCacheData state{};
        for (const auto &command : mRecorder.getCommands())
        {
            if (const auto *ib = eastl::get_if<Private::RenderSetIndexBuffer>(&command))
            {
                state.indexBuffer = ib->buffer;
                state.indexFormat = ib->format;
                state.indexBufferPayload = ib->payload;
                state.hasIndexBuffer = true;
            }
            else if (const auto *pipe = eastl::get_if<Private::RenderSetPipeline>(&command))
            {
                state.pipeline = pipe->pipeline;
            }
            else if (const auto *draw = eastl::get_if<Private::RenderDrawIndirect>(&command))
            {
                prepareIndirectDraw(*draw, mIndirectDraws[draw->payload], state, conversionCounts, options);
            }
        }
        if (!options.empty())
        {
            mDevice->getIndirectIndexedRenderCommandConvertShaderExecutor()->execute(*mCommandBuffer, mDescriptor.label, options);
        }
    }

    void MRenderPassEncoder::prepareIndirectDraw(const Private::RenderDrawIndirect &draw,
        MIndirectDrawState &entry, const DrawCommandCacheData &state, IndirectConversionCounts &counts,
        eastl::vector<MIndirectIndexedRenderCommandConvertOptions> &options)
    {
        const auto &pipeline = getActivePipeline(state);
        if (!draw.indexed && draw.maxCount <= 1u && draw.counter.buffer.isNull())
        {
            return;
        }
        MIndirectIndexedRenderCommandConvertOptions conv{
            .indirectCommandCount = draw.maxCount,
            .indirectCommandStride = draw.stride,
            .indirectRenderCommandDrawPrimitiveType = translatePrimitiveTypeToIndirectToken(pipeline.getPrimitiveType()),
            .commandType = draw.indexed ? MTL::IndirectCommandTypeDrawIndexed : MTL::IndirectCommandTypeDraw,
            .indirectBuffer = draw.commands,
            .nativeIndirectBuffer = entry.nativeIndirectBuffer.get(),
        };
        if (draw.indexed)
        {
            conv.indexType = translateIndexFormatToMTL(state.indexFormat);
            conv.indexBuffer = state.indexBuffer;
            conv.nativeIndexBuffer = mIndexBuffers[state.indexBufferPayload].get();
        }
        if (!draw.counter.buffer.isNull())
        {
            conv.nativeCountBuffer = entry.nativeCountBuffer.get();
            conv.countAddress = conv.nativeCountBuffer->gpuAddress() + draw.counter.offset;
        }
        const uint32_t slot = counts[conv.nativeIndirectBuffer][conv.commandType == MTL::IndirectCommandTypeDraw ? 0u : 1u]++;
        entry.nativeAllocation = getOrCreateNativeICB(*mDevice, *entry.indirectCommands, conv.indirectCommandCount, conv.commandType, *mCommandBuffer->commandQueue(), slot);
        conv.nativeICB = entry.nativeAllocation.commands.get();
        conv.nativeICBArgumentBuffer = entry.nativeAllocation.argumentBuffer.get();
        options.push_back(conv);
    }

    void MRenderPassEncoder::beginNativeRenderPass(MCommandEncoder &commandEncoder)
    {
        const auto nativePass = NS::TransferPtr(MTL::RenderPassDescriptor::alloc()->init());
        for (size_t i = 0u; i < mDescriptor.colorAttachments.size(); ++i)
        {
            const auto &att = mDescriptor.colorAttachments[i];
            auto *cad = nativePass->colorAttachments()->object(i);
            cad->setClearColor(translateClearColorToMTL(att.clearValue));
            cad->setLoadAction(translateLoadActionToMTL(att.loadOp));
            cad->setStoreAction(translateStoreActionToMTL(att.storeOp));
            cad->setTexture(static_cast<MTextureView *>(att.view.get())->getNativeTextureView());
            if (isBindlessAttachmentView(att.view))
            {
                mWroteBindlessTexture = true;
            }
        }
        if (!mDescriptor.depthStencilAttachment.view.isNull())
        {
            const auto &ds = mDescriptor.depthStencilAttachment;
            auto *dad = nativePass->depthAttachment();
            dad->setClearDepth(static_cast<double>(ds.depthClearValue));
            dad->setLoadAction(translateLoadActionToMTL(ds.depthLoadOp));
            dad->setStoreAction(translateStoreActionToMTL(ds.depthStoreOp));
            dad->setTexture(static_cast<MTextureView *>(ds.view.get())->getNativeTextureView());
            if (isBindlessAttachmentView(ds.view))
            {
                mWroteBindlessTexture = true;
            }
        }
        configureMetalPassQueryWrites(
            "MRenderPassEncoder::end", "MRenderPassEncoder::init",
            mDescriptor.timestampWrites, mDescriptor.counterWrites,
            [&](uint32_t slot, MQuerySet *qs, uint32_t beginIdx, uint32_t endIdx, bool isTimestamp)
            {
                auto *att = nativePass->sampleBufferAttachments()->object(slot);
                att->setSampleBuffer(qs->getNativeCounterSampleBuffer());
                att->setStartOfVertexSampleIndex(toMetalCounterSampleIndex(beginIdx));
                att->setEndOfVertexSampleIndex(MTL::CounterDontSample);
                att->setStartOfFragmentSampleIndex(MTL::CounterDontSample);
                att->setEndOfFragmentSampleIndex(toMetalCounterSampleIndex(endIdx));
            },
            [&](const QuerySet &qs) { commandEncoder.retainQuerySet(qs); });

        mNativeRenderEncoder = mCommandBuffer->renderCommandEncoder(nativePass.get());
        GVM_REQUIRE(mNativeRenderEncoder != nullptr, "MRenderPassEncoder failed to create a native Metal render command encoder.");
        if (MTL::Fence *fence = commandEncoder.getBindlessWriteFence())
        {
            mNativeRenderEncoder->waitForFence(fence, MTL::RenderStageVertex | MTL::RenderStageFragment);
        }
        if (!mDescriptor.label.empty())
        {
            mNativeRenderEncoder->setLabel(NS::String::string(mDescriptor.label.c_str(), NS::UTF8StringEncoding));
        }
    }

    void MRenderPassEncoder::end()
    {
        GVM_REQUIRE(!mEnded && mDevice != nullptr && mWeakCommandEncoder != nullptr && mCommandBuffer != nullptr,
            "MRenderPassEncoder::end called on a closed or uninitialized render pass encoder.");
        const auto autoreleasePool = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
        (void)mRecorder.end();
        auto &commandEncoder = *mWeakCommandEncoder;
        prepareIndirectCommands();
        beginNativeRenderPass(commandEncoder);
        replayCommand();
        if (mWroteBindlessTexture)
        {
            if (MTL::Fence *fence = commandEncoder.acquireBindlessWriteFence())
            {
                mNativeRenderEncoder->updateFence(fence, MTL::RenderStageFragment);
            }
        }
        mNativeRenderEncoder->endEncoding();
        mNativeRenderEncoder = nullptr;
        commandEncoder.notifyPassEnded();
        mRecorder.clear();
        mArgumentAllocations.clear();
        mIndexBuffers.clear();
        mIndirectDraws.clear();
        mDescriptor = {};
        mRecordingPipeline = nullptr;
        mHasRecordedArguments = false;
        mEnded = true;
    }

    void MRenderPassEncoder::replayCommand()
    {
        DrawCommandCacheData cacheData{};
        for (const auto &cmd : mRecorder.getCommands())
        {
            eastl::visit([&](const auto &arg)
            {
                using T = std::decay_t<decltype(arg)>;
                if constexpr (std::is_same_v<T, Private::RenderSetScissorRect>)
                {
                    const uint32_t cx = std::min(arg.x, attachmentWidth);
                    const uint32_t cy = std::min(arg.y, attachmentHeight);
                    mNativeRenderEncoder->setScissorRect(MTL::ScissorRect{cx, cy, std::min(arg.width, attachmentWidth - cx), std::min(arg.height, attachmentHeight - cy)});
                }
                else if constexpr (std::is_same_v<T, Private::RenderSetViewport>)
                {
                    mNativeRenderEncoder->setViewport(MTL::Viewport{arg.x, arg.y, arg.width, arg.height, arg.minDepth, arg.maxDepth});
                }
                else if constexpr (std::is_same_v<T, Private::RenderSetPipeline>)
                {
                    if (cacheData.pipeline != arg.pipeline)
                    {
                        cacheData.pipeline = arg.pipeline;
                        cacheData.bindgroups.clear();
                        auto *mpipe = static_cast<MRenderPipeline *>(arg.pipeline.get());
                        mNativeRenderEncoder->setRenderPipelineState(mpipe->getNativePipelineState());
                        if (auto *depth = mpipe->getNativeDepthState())
                        {
                            mNativeRenderEncoder->setDepthStencilState(depth);
                        }
                        mNativeRenderEncoder->setCullMode(mpipe->getCullMode());
                        mNativeRenderEncoder->setFrontFacingWinding(mpipe->getFrontFaceWinding());
                        mNativeRenderEncoder->setDepthBias(mpipe->getDepthBias(), mpipe->getDepthBiasSlopeScale(), mpipe->getDepthBiasClamp());
                    }
                }
                else if constexpr (std::is_same_v<T, Private::RenderSetBindGroup>)
                {
                    const auto it = cacheData.bindgroups.find(arg.index);
                    if (it == cacheData.bindgroups.end() || it->second != arg.group)
                    {
                        cacheData.bindgroups[arg.index] = arg.group;
                        setBindGroupInternal(arg, cacheData);
                    }
                }
                else if constexpr (std::is_same_v<T, Private::RenderSetArguments>)
                {
                    const auto &alloc = mArgumentAllocations[arg.payload];
                    auto *snapshot = static_cast<MArguments *>(alloc.arguments.get());
                    snapshot->trackUsage(*mNativeRenderEncoder);
                    if (snapshot->writesRenderBindless())
                    {
                        mWroteBindlessTexture = true;
                    }
                    if (alloc.buffer != nullptr)
                    {
                        mNativeRenderEncoder->setVertexBuffer(alloc.buffer, alloc.offset, MetalArgumentRootBufferIndex);
                        mNativeRenderEncoder->setFragmentBuffer(alloc.buffer, alloc.offset, MetalArgumentRootBufferIndex);
                    }
                }
                else if constexpr (std::is_same_v<T, Private::RenderSetVertexBuffer>)
                {
                    mNativeRenderEncoder->setVertexBuffer(static_cast<MBuffer *>(arg.buffer.buffer.get())->getNativeBuffer(), arg.buffer.offset, metalVertexBufferIndex(arg.slot));
                }
                else if constexpr (std::is_same_v<T, Private::RenderSetIndexBuffer>)
                {
                    cacheData.indexBuffer = arg.buffer;
                    cacheData.indexFormat = arg.format;
                    cacheData.indexBufferPayload = arg.payload;
                    cacheData.hasIndexBuffer = true;
                }
                else if constexpr (std::is_same_v<T, Private::RenderDraw>)
                {
                    mNativeRenderEncoder->drawPrimitives(getActivePipeline(cacheData).getPrimitiveType(), arg.firstVertex, arg.vertexCount, arg.instanceCount, arg.firstInstance);
                }
                else if constexpr (std::is_same_v<T, Private::RenderDrawIndexed>)
                {
                    const uint64_t elemSize = Private::RenderPassRecorder::getIndexFormatSize(cacheData.indexFormat);
                    mNativeRenderEncoder->drawIndexedPrimitives(getActivePipeline(cacheData).getPrimitiveType(), arg.indexCount,
                        translateIndexFormatToMTL(cacheData.indexFormat), mIndexBuffers[cacheData.indexBufferPayload].get(),
                        cacheData.indexBuffer.offset + uint64_t(arg.firstIndex) * elemSize, arg.instanceCount, arg.baseVertex, arg.firstInstance);
                }
                else if constexpr (std::is_same_v<T, Private::RenderDrawIndirect>)
                {
                    drawIndirectInternal(arg, cacheData);
                }
                else if constexpr (std::is_same_v<T, Private::RenderDrawPixels>)
                {
                    mNativeRenderEncoder->drawPrimitives(MTL::PrimitiveTypeTriangle, NS::UInteger(0), NS::UInteger(3));
                }
            }, cmd);
        }
    }

    void MRenderPassEncoder::setBindGroupInternal(const Private::RenderSetBindGroup &descriptor, const DrawCommandCacheData &cacheData)
    {
        auto *metalGroup = static_cast<MBindGroup *>(descriptor.group.get());
        auto *renderPipeline = static_cast<MRenderPipeline *>(cacheData.pipeline.get());
        const ShaderStageFlags vis = static_cast<MBindGroupLayout *>(metalGroup->getDescriptor().layout.get())->getVisibilityMask();
        const bool bindVert = (vis & ShaderStage::Vertex) != 0u || (renderPipeline != nullptr && renderPipeline->usesVertexArgumentBuffer(descriptor.index));
        const bool bindFrag = (vis & ShaderStage::Fragment) != 0u || (renderPipeline != nullptr && renderPipeline->usesFragmentArgumentBuffer(descriptor.index));
        metalGroup->trackUsage(mNativeRenderEncoder, (bindVert ? MTL::RenderStageVertex : 0) | (bindFrag ? MTL::RenderStageFragment : 0));
        if (metalGroup->writesRenderBindless())
        {
            mWroteBindlessTexture = true;
        }
        if (bindVert)
        {
            mNativeRenderEncoder->setVertexBuffer(metalGroup->getNativeBuffer(), 0u, descriptor.index);
        }
        if (bindFrag)
        {
            mNativeRenderEncoder->setFragmentBuffer(metalGroup->getNativeBuffer(), 0u, descriptor.index);
        }
    }

    void MRenderPassEncoder::drawIndirectInternal(const Private::RenderDrawIndirect &descriptor, const DrawCommandCacheData &cacheData)
    {
        const auto &pipeline = getActivePipeline(cacheData);
        const MIndirectDrawState &entry = mIndirectDraws[descriptor.payload];
        if (!descriptor.indexed && descriptor.maxCount == 1u && descriptor.counter.buffer.isNull())
        {
            mNativeRenderEncoder->drawPrimitives(pipeline.getPrimitiveType(), entry.nativeIndirectBuffer.get(), descriptor.commands.offset);
            return;
        }
        if (descriptor.indexed && cacheData.hasIndexBuffer && cacheData.indexBufferPayload < mIndexBuffers.size())
        {
            if (MTL::Buffer *nativeIb = mIndexBuffers[cacheData.indexBufferPayload].get())
            {
                mNativeRenderEncoder->useResource(nativeIb, MTL::ResourceUsageRead, MTL::RenderStageVertex);
            }
        }
        if (!descriptor.counter.buffer.isNull())
        {
            mNativeRenderEncoder->executeCommandsInBuffer(entry.nativeAllocation.commands.get(),
                entry.nativeAllocation.argumentBuffer.get(), NativeIndirectCommandBuffer::ExecutionRangeOffset);
        }
        else
        {
            mNativeRenderEncoder->executeCommandsInBuffer(entry.nativeAllocation.commands.get(), NS::Range(0, descriptor.maxCount));
        }
    }
} // namespace GVM::RHI::Metal
