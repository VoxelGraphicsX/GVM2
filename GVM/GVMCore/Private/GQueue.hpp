#pragma once
#include "GSync.hpp"
#include <GVMRHI/GVMRHI.hpp>
#include "GReadback.hpp"
#include <type_traits>
namespace GVM::Core
{
    /**
     * Records render, compute and blit passes onto one RHI queue and executes them together with the
     * buffer/texture transfer methods. Queued writes are hoisted ahead of every pass of the next
     * submit and execute in call order among themselves; queued reads resolve after that submission
     * completes.
     */
    class GVM_CORE_API QueueProxyImpl final : public GVM::RHI::RefCountedObject
    {
    private:
        GVM::RHI::Queue mQueue;
        GVM::RHI::CommandEncoder mCommandEncoder;
        GVM::RHI::Logger mLogger;

        /** Ensures mCommandEncoder is initialized on mQueue and returns it. */
        GVM::RHI::CommandEncoder &ensureCommandEncoder();

        /** Ends and submits the pending command encoder, if one is currently recording. */
        void submitRecordedPasses();

        /** Records a Swapchain fullscreen blit plus optional ordinary overlay tasks on mQueue. */
        QueueProxyImpl *renderToSwapchainImpl(
            const GVM::RHI::SwapchainQueryResult &swapchainResult,
            GVM::RHI::Texture sourceTexture,
            const GVM::RHI::RenderToSwapchainDescriptor &descriptor,
            eastl::vector<RenderPassTaskDescriptor> renderPassTasks);

        /** Applies label and optional timestamp/counter profiler writes to a pass descriptor and ensures mCommandEncoder. */
        template <class TDesc>
        GVM::RHI::CommandEncoder &preparePassDescriptor(
            TDesc &descriptor,
            const eastl::string &label,
            const GVM::RHI::GpuTimestampFrameProfiler::Scope *timestampScope)
        {
            descriptor.label = label;
            if (timestampScope != nullptr)
            {
                descriptor.timestampWrites = timestampScope->timestampWrites;
                descriptor.counterWrites = timestampScope->counterWrites;
            }
            return ensureCommandEncoder();
        }

        /** Records one render pass from variadic task phases with optional timestamp/counter scope. */
        template <typename T, class... Args>
            requires((... && Private::RenderPassPhase<Args>))
        QueueProxyImpl *renderPassImpl(const eastl::string &label, const T &framebuffer,
            const GVM::RHI::GpuTimestampFrameProfiler::Scope *timestampScope, Args &&...args)
        {
            const Private::RenderPassPhaseCounter phaseCounter = Private::resolveRenderPassPhaseCounter("QueueProxyImpl::renderPass", args...);
            auto descriptor = framebuffer.getRenderPassDescriptor();
            descriptor.pixelLocal.enabled = phaseCounter.hasPixelLocalPhase;
            descriptor.pixelLocal.passCount = phaseCounter.phaseCount;
            auto pass = preparePassDescriptor(descriptor, label, timestampScope)->beginRenderPass(descriptor);
            Private::RenderPassPhaseState phaseState = {};
            (Private::encodeRenderPassPhase(pass, phaseState, args), ...);
            pass->end();
            return this;
        }

        /** Records one render pass from an ordinary task range with optional timestamp/counter scope. */
        template <typename T>
        QueueProxyImpl *renderPassImpl(const eastl::string &label, const T &framebuffer,
            const GVM::RHI::GpuTimestampFrameProfiler::Scope *timestampScope,
            const Private::TaskArrayRange<RenderPassTaskDescriptor> auto &tasks)
        {
            if (tasks.empty())
            {
                return this;
            }
            Private::validateOrdinaryRenderPassTaskRange(tasks, "QueueProxyImpl::renderPass");
            auto descriptor = framebuffer.getRenderPassDescriptor();
            auto pass = preparePassDescriptor(descriptor, label, timestampScope)->beginRenderPass(descriptor);
            for (const auto &task : tasks)
            {
                task.drawFn(pass);
            }
            pass->end();
            return this;
        }

        /** Records one compute pass from a task range with optional timestamp/counter scope. */
        QueueProxyImpl *computePassImpl(const eastl::string &label,
            const GVM::RHI::GpuTimestampFrameProfiler::Scope *timestampScope,
            const Private::TaskArrayRange<ComputePassTaskDescriptor> auto &tasks)
        {
            GVM::RHI::ComputePassDescriptor descriptor = {};
            auto pass = preparePassDescriptor(descriptor, label, timestampScope)->beginComputePass(descriptor);
            for (const auto &task : tasks)
            {
                task.dispatchFn(pass);
            }
            pass->end();
            return this;
        }

        /** Records one blit pass from a task range with optional timestamp/counter scope. */
        QueueProxyImpl *blitPassImpl(const eastl::string &label,
            const GVM::RHI::GpuTimestampFrameProfiler::Scope *timestampScope,
            const Private::TaskArrayRange<BlitPassTaskDescriptor> auto &tasks)
        {
            GVM::RHI::BlitPassDescriptor descriptor = {};
            auto pass = preparePassDescriptor(descriptor, label, timestampScope)->beginBlitPass(descriptor);
            for (const auto &task : tasks)
            {
                task.blitFn(pass);
            }
            pass->end();
            return this;
        }

    public:
        QueueProxyImpl(GVM::RHI::Queue queue, GVM::RHI::Logger logger = nullptr);
        QueueProxyImpl(GVM::RHI::Device device, GVM::RHI::Queue queue, GVM::RHI::Logger logger = nullptr);

        template <typename T, class... Args>
            requires((... && Private::RenderPassPhase<Args>))
        QueueProxyImpl *renderPass(const eastl::string &label, const T &framebuffer, Args &&...args)
        {
            return renderPassImpl(label, framebuffer, nullptr, args...);
        }
        template <typename T, class... Args>
            requires((... && Private::RenderPassPhase<Args>))
        QueueProxyImpl *renderPass(const eastl::string &label, const T &framebuffer, const GVM::RHI::GpuTimestampFrameProfiler::Scope &timestampScope, Args &&...args)
        {
            return renderPassImpl(label, framebuffer, &timestampScope, args...);
        }
        template <typename T>
        QueueProxyImpl *renderPass(const eastl::string &label, const T &framebuffer, const Private::TaskArrayRange<RenderPassTaskDescriptor> auto &tasks)
        {
            return renderPassImpl(label, framebuffer, nullptr, tasks);
        }
        template <typename T>
        QueueProxyImpl *renderPass(const eastl::string &label, const T &framebuffer, const GVM::RHI::GpuTimestampFrameProfiler::Scope &timestampScope, const Private::TaskArrayRange<RenderPassTaskDescriptor> auto &tasks)
        {
            return renderPassImpl(label, framebuffer, &timestampScope, tasks);
        }

        template <class... Args>
            requires((... && std::is_same_v<std::remove_cvref_t<Args>, ComputePassTaskDescriptor>))
        QueueProxyImpl *computePass(const eastl::string &label, Args &&...args)
        {
            return computePassImpl(label, nullptr, eastl::vector<ComputePassTaskDescriptor>{args...});
        }
        template <class... Args>
            requires((... && std::is_same_v<std::remove_cvref_t<Args>, ComputePassTaskDescriptor>))
        QueueProxyImpl *computePass(const eastl::string &label, const GVM::RHI::GpuTimestampFrameProfiler::Scope &timestampScope, Args &&...args)
        {
            return computePassImpl(label, &timestampScope, eastl::vector<ComputePassTaskDescriptor>{args...});
        }

        QueueProxyImpl *computePass(const eastl::string &label, const Private::TaskArrayRange<ComputePassTaskDescriptor> auto &tasks)
        {
            return tasks.empty() ? this : computePassImpl(label, nullptr, tasks);
        }
        QueueProxyImpl *computePass(const eastl::string &label, const GVM::RHI::GpuTimestampFrameProfiler::Scope &timestampScope, const Private::TaskArrayRange<ComputePassTaskDescriptor> auto &tasks)
        {
            return tasks.empty() ? this : computePassImpl(label, &timestampScope, tasks);
        }
        template <class... Args>
            requires((... && std::is_same_v<std::remove_cvref_t<Args>, BlitPassTaskDescriptor>))
        QueueProxyImpl *blitPass(const eastl::string &label, Args &&...args)
        {
            return blitPassImpl(label, nullptr, eastl::vector<BlitPassTaskDescriptor>{args...});
        }
        template <class... Args>
            requires((... && std::is_same_v<std::remove_cvref_t<Args>, BlitPassTaskDescriptor>))
        QueueProxyImpl *blitPass(const eastl::string &label, const GVM::RHI::GpuTimestampFrameProfiler::Scope &timestampScope, Args &&...args)
        {
            return blitPassImpl(label, &timestampScope, eastl::vector<BlitPassTaskDescriptor>{args...});
        }

        QueueProxyImpl *blitPass(const eastl::string &label, const Private::TaskArrayRange<BlitPassTaskDescriptor> auto &tasks)
        {
            return tasks.empty() ? this : blitPassImpl(label, nullptr, tasks);
        }
        QueueProxyImpl *blitPass(const eastl::string &label, const GVM::RHI::GpuTimestampFrameProfiler::Scope &timestampScope, const Private::TaskArrayRange<BlitPassTaskDescriptor> auto &tasks)
        {
            return tasks.empty() ? this : blitPassImpl(label, &timestampScope, tasks);
        }
        template <class... Args>
            requires((... && std::is_same_v<std::remove_cvref_t<Args>, RenderPassTaskDescriptor>))
        QueueProxyImpl *renderToSwapchain(const GVM::RHI::SwapchainQueryResult &swapchainResult,
                                          GVM::RHI::Texture sourceTexture,
                                          const GVM::RHI::RenderToSwapchainDescriptor &descriptor,
                                          Args &&...args)
        {
            return renderToSwapchainImpl(
                swapchainResult, eastl::move(sourceTexture), descriptor, eastl::vector<RenderPassTaskDescriptor>{args...});
        }
        template <class... Args>
            requires((... && std::is_same_v<std::remove_cvref_t<Args>, RenderPassTaskDescriptor>))
        QueueProxyImpl *renderToSwapchain(const GVM::RHI::SwapchainQueryResult &swapchainResult, GVM::RHI::Texture sourceTexture, Args &&...args)
        {
            return renderToSwapchainImpl(
                swapchainResult, eastl::move(sourceTexture), GVM::RHI::RenderToSwapchainDescriptor{}, eastl::vector<RenderPassTaskDescriptor>{args...});
        }
        /**
         * Queues an upload of `size` bytes into `buffer`. The write is hoisted ahead of every pass
         * of the next `submit()` and executes in call order relative to the other queued writes.
         * Returns `this` for chaining.
         */
        QueueProxyImpl *writeBuffer(GVM::RHI::BufferRange buffer, void const *data, uint64_t size);
        /**
         * Queues a readback of `size` bytes from `buffer` into `data`. The read resolves after the
         * next `submit()` executes it, so `data` is not valid until that submission completes.
         * Returns `this` for chaining.
         */
        [[deprecated("Use readBufferAsync/readTextureAsync (GpuReadback): the destination pointer must outlive the executing submission")]] QueueProxyImpl *readBuffer(GVM::RHI::BufferRange buffer, void *data, uint64_t size);
        /**
         * Queues an upload of one trivially copyable value, such as a struct or a fixed-size array, into
         * `buffer`; `sizeof(T)` bytes are copied before the call returns. Returns `this` for chaining.
         */
        template <class T>
            requires(std::is_trivially_copyable_v<T> && !std::is_pointer_v<T>)
        QueueProxyImpl *writeBuffer(GVM::RHI::BufferRange buffer, const T &value)
        {
            return writeBuffer(buffer, &value, sizeof(T));
        }
        /**
         * Queues a readback of `sizeof(T)` bytes from `buffer` into `destination`, a trivially copyable
         * value such as a struct or a fixed-size array. `destination` must stay alive until the next
         * `submit()` that executes the read completes. Returns `this` for chaining.
         */
        template <class T>
            requires(std::is_trivially_copyable_v<T> && !std::is_pointer_v<T> && !std::is_const_v<T>)
        QueueProxyImpl *readBuffer(GVM::RHI::BufferRange buffer, T &destination)
        {
            return readBuffer(buffer, &destination, sizeof(T));
        }
        /// Queues a buffer readback executed by the next submission; the returned GpuReadback becomes ready once that submission completes.
        template <class T>
        GpuReadback<T> readBufferAsync(GVM::RHI::BufferRange source)
        {
            return GpuReadback<T>(mQueue->readBufferAsync(source));
        }
        /// Queues a texture readback executed by the next submission; the returned GpuReadback becomes ready once that submission completes.
        GpuReadback<uint8_t> readTextureAsync(GVM::RHI::Texture source, uint32_t miplevelOffset = 0, uint32_t arrayLayerOffset = 0);
        /**
         * Queues a fill of `source` with `data`. The fill is hoisted ahead of every pass of the
         * next `submit()` and executes in call order relative to the other queued writes.
         * Returns `this` for chaining.
         */
        QueueProxyImpl *fillBuffer(GVM::RHI::BufferRange source, uint8_t value);
        /**
         * Queues an upload of `dataSize` bytes into `destination`. The write is hoisted ahead of
         * every pass of the next `submit()` and executes in call order relative to the other
         * queued writes. Returns `this` for chaining.
         */
        QueueProxyImpl *writeTexture(GVM::RHI::Texture destination, void const *data, uint64_t dataSize, uint32_t miplevelOffset = 0, uint32_t arrayLayerOffset = 0);
        /**
         * Queues a readback of `dataSize` bytes from `source` into `data`. The read resolves after
         * the next `submit()` executes it, so `data` is not valid until that submission completes.
         * Returns `this` for chaining.
         */
        [[deprecated("Use readBufferAsync/readTextureAsync (GpuReadback): the destination pointer must outlive the executing submission")]] QueueProxyImpl *readTexture(GVM::RHI::Texture source, void *data, uint64_t dataSize, uint32_t miplevelOffset = 0, uint32_t arrayLayerOffset = 0);
        QueueProxyImpl *resolveTimestampProfiler(GVM::RHI::GpuTimestampFrameProfiler &profiler);
        QueueProxyImpl *resolvePassCounterProfiler(GVM::RHI::GpuPassCounterFrameProfiler &profiler);

        void submit();
    };

    GVM_CORE_API BlitPassTaskDescriptor fillBuffer(GVM::RHI::BufferRange source, uint8_t value);
    GVM_CORE_API BlitPassTaskDescriptor copyBufferToBuffer(GVM::RHI::Buffer src, uint64_t srcOffsetBytes, GVM::RHI::Buffer dst, uint64_t dstOffsetBytes, uint64_t copyBytes);

    using QueueProxy = eastl::intrusive_ptr<QueueProxyImpl>;


} // namespace GVM::Core
