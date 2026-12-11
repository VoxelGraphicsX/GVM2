#include "GQueue.hpp"
#include "GReadback.hpp"
#include <GVMRHI/GVMAssert.hpp>
#include <GVMRHI/GVMCpuProbe.hpp>
#include <GVMRHI/GVMLogging.hpp>
#include <EASTL/make_intrusive.h>
#include <algorithm>

namespace GVM::Core
{
    namespace
    {
        constexpr eastl::string_view QueueLogCategory = "gvmcore.queue";

        /** Validated subresource copy endpoint and mip extent for QueueProxy texture operations. */
        struct ResolvedQueueTextureCopy
        {
            GVM::RHI::ImageCopyTexture target;
            GVM::RHI::Extent3D extent = {};
        };

        /** Validates a buffer upload or readback range, returning false when size is zero (no-op). */
        bool validateBufferTransferRange(
            const GVM::RHI::BufferRange &buffer,
            const void *data,
            uint64_t size)
        {
            GVM_REQUIRE(!buffer.buffer.isNull(), "QueueProxyImpl buffer transfer received a null buffer.");
            if (size == 0u)
            {
                return false;
            }
            GVM_REQUIRE(data != nullptr, "QueueProxyImpl buffer transfer received a null host pointer for non-zero size.");
            const uint64_t storageSize = buffer.buffer->getStorageSize();
            const uint64_t remainingBytes = buffer.offset >= storageSize ? 0u : (storageSize - buffer.offset);
            const uint64_t boundBytes = std::min(buffer.size, remainingBytes);
            GVM_REQUIRE(size <= boundBytes, "QueueProxyImpl buffer transfer size exceeds BufferRange.");
            return true;
        }

        /** Validates texture, mip level, array layer, and optional host pointer, returning the resolved copy target and extent. */
        ResolvedQueueTextureCopy resolveQueueTextureCopy(
            const GVM::RHI::Texture &texture,
            uint32_t mipLevel,
            uint32_t arrayLayer,
            bool checkHostPointer,
            const void *data,
            uint64_t dataSize)
        {
            GVM_REQUIRE(!texture.isNull(), "QueueProxyImpl texture copy received a null texture.");
            GVM_REQUIRE(mipLevel < texture->getMipLevelCount(), "QueueProxyImpl texture copy mip level exceeds texture mip count.");
            GVM_REQUIRE(!checkHostPointer || data != nullptr || dataSize == 0u,
                        "QueueProxyImpl texture copy received a null host pointer for non-zero transfer.");
            const uint32_t arrayLayerCount = texture->getArrayLayerCount();
            GVM_REQUIRE(arrayLayer < arrayLayerCount, "QueueProxyImpl texture copy array layer offset exceeds texture array layer count.");
            return {
                .target = {
                    .texture = texture,
                    .mipLevel = mipLevel,
                    .origin = {.x = 0u, .y = 0u, .z = arrayLayerCount > 1u ? arrayLayer : 0u},
                },
                .extent = {
                    .width = std::max(1u, texture->getWidth() >> mipLevel),
                    .height = std::max(1u, texture->getHeight() >> mipLevel),
                    .depth = std::max(1u, texture->getDepth() >> mipLevel),
                },
            };
        }

        /** Invokes a deprecated synchronous RHI queue readback helper without emitting caller deprecation noise. */
        template <class TFn>
        void invokeDeprecatedSyncReadback(TFn &&fn)
        {
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#elif defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#endif
            fn();
#if defined(_MSC_VER)
#pragma warning(pop)
#elif defined(__clang__)
#pragma clang diagnostic pop
#endif
        }
    } // namespace

    QueueProxyImpl::QueueProxyImpl(GVM::RHI::Queue queue, GVM::RHI::Logger logger)
        : QueueProxyImpl(nullptr, queue, logger)
    {
    }

    QueueProxyImpl::QueueProxyImpl(GVM::RHI::Device, GVM::RHI::Queue queue, GVM::RHI::Logger logger)
        : mQueue(eastl::move(queue))
        , mLogger(eastl::move(logger))
    {
    }

    GVM::RHI::CommandEncoder &QueueProxyImpl::ensureCommandEncoder()
    {
        if (mCommandEncoder == nullptr)
        {
            mCommandEncoder = mQueue->createCommandEncoder();
        }
        return mCommandEncoder;
    }

    QueueProxyImpl *QueueProxyImpl::renderToSwapchainImpl(
        const GVM::RHI::SwapchainQueryResult &swapchainResult,
        GVM::RHI::Texture sourceTexture,
        const GVM::RHI::RenderToSwapchainDescriptor &descriptor,
        eastl::vector<RenderPassTaskDescriptor> renderPassTasks)
    {
        GVM_REQUIRE(swapchainResult.status == GVM::RHI::SwapchainNextTextureQueryStatus::Success && !swapchainResult.texture.isNull(),
                    "QueueProxyImpl::renderToSwapchain requires a successful SwapchainQueryResult with a valid swapchain texture.");
        GVM_REQUIRE(!sourceTexture.isNull(), "QueueProxyImpl::renderToSwapchain requires a valid source texture.");
        Private::validateOrdinaryRenderPassTaskRange(renderPassTasks, "QueueProxyImpl::renderToSwapchain");

        GVM::RHI::RenderPassDescriptor passDesc = {};
        passDesc.colorAttachments.push_back({
            .view = swapchainResult.texture->createView(),
            .loadOp = GVM::RHI::LoadOp::Clear,
            .storeOp = GVM::RHI::StoreOp::Store,
            .clearValue = {0.0, 0.0, 0.0, 1.0},
        });
        auto pass = preparePassDescriptor(passDesc, "RenderToSwapchain", nullptr)->beginRenderPass(passDesc);
        pass->drawFullscreenTexture(sourceTexture, descriptor);
        for (const auto &task : renderPassTasks)
        {
            task.drawFn(pass);
        }
        pass->end();
        return this;
    }

    QueueProxyImpl *QueueProxyImpl::writeBuffer(GVM::RHI::BufferRange buffer, void const *data, uint64_t size)
    {
        GVMCpuProbeScopeDetail(
            mLogger, QueueLogCategory, "QueueProxyImpl::writeBuffer",
            "size={} offset={} range_size={}", size, buffer.offset, buffer.size);
        if (validateBufferTransferRange(buffer, data, size))
        {
            mQueue->writeBuffer(buffer, data, size);
        }
        return this;
    }

    QueueProxyImpl *QueueProxyImpl::readBuffer(GVM::RHI::BufferRange buffer, void *data, uint64_t size)
    {
        GVMCpuProbeScopeDetail(
            mLogger, QueueLogCategory, "QueueProxyImpl::readBuffer",
            "size={} offset={} range_size={}", size, buffer.offset, buffer.size);
        if (validateBufferTransferRange(buffer, data, size))
        {
            invokeDeprecatedSyncReadback([&]
            {
                mQueue->readBuffer(buffer, data, size);
            });
        }
        return this;
    }

    QueueProxyImpl *QueueProxyImpl::fillBuffer(GVM::RHI::BufferRange source, uint8_t value)
    {
        GVM_REQUIRE(!source.buffer.isNull(), "QueueProxyImpl::fillBuffer received a null destination buffer.");
        mQueue->fillBuffer(source, value);
        return this;
    }

    QueueProxyImpl *QueueProxyImpl::writeTexture(
        GVM::RHI::Texture destination, void const *data, uint64_t dataSize, uint32_t miplevelOffset, uint32_t arrayLayerOffset)
    {
        GVMCpuProbeScopeDetail(
            mLogger, QueueLogCategory, "QueueProxyImpl::writeTexture",
            "data_size={} mip_level={} array_layer={}", dataSize, miplevelOffset, arrayLayerOffset);
        const auto resolved = resolveQueueTextureCopy(
            destination, miplevelOffset, arrayLayerOffset, true, data, dataSize);
        mQueue->writeTexture(resolved.target, data, dataSize, {}, resolved.extent);
        return this;
    }

    QueueProxyImpl *QueueProxyImpl::readTexture(
        GVM::RHI::Texture source, void *data, uint64_t dataSize, uint32_t miplevelOffset, uint32_t arrayLayerOffset)
    {
        GVMCpuProbeScopeDetail(
            mLogger, QueueLogCategory, "QueueProxyImpl::readTexture",
            "data_size={} mip_level={} array_layer={}", dataSize, miplevelOffset, arrayLayerOffset);
        const auto resolved = resolveQueueTextureCopy(
            source, miplevelOffset, arrayLayerOffset, true, data, dataSize);
        invokeDeprecatedSyncReadback([&]
        {
            mQueue->readTexture(resolved.target, data, dataSize, {}, resolved.extent);
        });
        return this;
    }

    GpuReadback<uint8_t> QueueProxyImpl::readTextureAsync(
        GVM::RHI::Texture source, uint32_t miplevelOffset, uint32_t arrayLayerOffset)
    {
        const auto resolved = resolveQueueTextureCopy(
            source, miplevelOffset, arrayLayerOffset, false, nullptr, 0u);
        return GpuReadback<uint8_t>(mQueue->readTextureAsync(resolved.target, GVM::RHI::TextureDataLayout{}, resolved.extent));
    }

    QueueProxyImpl *QueueProxyImpl::resolveTimestampProfiler(GVM::RHI::GpuTimestampFrameProfiler &profiler)
    {
        if (profiler.getUsedQueryCount() != 0u)
        {
            profiler.resolve(ensureCommandEncoder());
        }
        return this;
    }

    QueueProxyImpl *QueueProxyImpl::resolvePassCounterProfiler(GVM::RHI::GpuPassCounterFrameProfiler &profiler)
    {
        if (profiler.getUsedQueryCount() != 0u)
        {
            profiler.resolve(ensureCommandEncoder());
        }
        return this;
    }

    void QueueProxyImpl::submit()
    {
        GVMCpuProbeScopeDetail(
            mLogger, QueueLogCategory, "QueueProxyImpl::submit",
            "has_command_encoder={}", mCommandEncoder != nullptr);
        GVMLogDebug(mLogger, QueueLogCategory, "event=queue_submit_begin has_command_encoder={}", mCommandEncoder != nullptr);

        const uint32_t submittedEncoderCount = mCommandEncoder != nullptr ? 1u : 0u;
        if (mCommandEncoder != nullptr)
        {
            submitRecordedPasses();
        }
        else
        {
            // An empty submit still flushes transfers hoisted into the queue.
            mQueue->submit({});
        }
        GVMLogDebug(mLogger, QueueLogCategory, "event=queue_submit_end submitted_encoder_count={}", submittedEncoderCount);
    }

    void QueueProxyImpl::submitRecordedPasses()
    {
        if (mCommandEncoder == nullptr)
        {
            return;
        }
        GVM::RHI::CommandEncoder encoder = eastl::move(mCommandEncoder);
        encoder->end();
        mQueue->submit({encoder});
    }

    BlitPassTaskDescriptor fillBuffer(GVM::RHI::BufferRange source, uint8_t value)
    {
        BlitPassTaskDescriptor desp;
        desp.blitFn = [=](GVM::RHI::BlitPassEncoder passEncoder)
        {
            passEncoder->fillBuffer(source, value);
        };
        return desp;
    }

    BlitPassTaskDescriptor copyBufferToBuffer(
        GVM::RHI::Buffer src, uint64_t srcOffsetBytes, GVM::RHI::Buffer dst, uint64_t dstOffsetBytes, uint64_t copyBytes)
    {
        BlitPassTaskDescriptor desp;
        desp.blitFn = [=](GVM::RHI::BlitPassEncoder passEncoder)
        {
            passEncoder->copyBufferToBuffer(
                RHI::BufferRange(src, srcOffsetBytes, copyBytes),
                RHI::BufferRange(dst, dstOffsetBytes, copyBytes));
        };
        return desp;
    }

} // namespace GVM::Core
