#pragma once
#include "GraphResourceTraits.hpp"
#include "../Private/GraphPass.hpp"
#include "../Private/GSync.hpp"
#include <EASTL/fixed_vector.h>
#include <EASTL/string_view.h>
#include <EASTL/tuple.h>
#include <EASTL/type_traits.h>
#include <atomic>
#include <cstring>
#include <mutex>

namespace GVM::Core
{
    namespace Private
    {
        class GraphDevice;

        /// Maps a MapWrite buffer, copies CPU bytes into offset 0, and unmaps safely.
        GVM_CORE_API void writeMappedBuffer(const RHI::Buffer &buffer, const void *data, uint64_t size);
        /// Maps a MapRead buffer, copies GPU bytes from offset into destination, and unmaps safely.
        GVM_CORE_API void readMappedBuffer(const RHI::Buffer &buffer, uint64_t offset, void *destination, uint64_t size);

        /// Evaluates a two-component extent expression once and converts it to a 2D RHI::Extent3D.
        template <class Extent2>
        constexpr RHI::Extent3D makeTextureExtent2D(const Extent2 &extent) noexcept
        {
            return RHI::Extent3D{uint32_t(extent.x), uint32_t(extent.y), 1u};
        }

        /// Evaluates a three-component extent expression once and converts it to a 3D RHI::Extent3D.
        template <class Extent3>
        constexpr RHI::Extent3D makeTextureExtent3D(const Extent3 &extent) noexcept
        {
            return RHI::Extent3D{uint32_t(extent.x), uint32_t(extent.y), uint32_t(extent.z)};
        }
    }

    /// Identifies the texture subresource and optional sub-region targeted by a graph texture readback.
    /// Converts implicitly from RHI::Texture so callers can pass either a handle or an explicit region.
    struct GVM_CORE_API TextureReadbackDescriptor
    {
        RHI::ImageCopyTexture source;
        RHI::Extent3D readSize = {};

        /// Creates an empty texture readback descriptor.
        TextureReadbackDescriptor() = default;
        /// Targets level zero of a live texture handle across its full mip-zero bounds.
        TextureReadbackDescriptor(RHI::Texture texture);
        /// Targets an explicit subresource origin and optional copy extent within a texture.
        TextureReadbackDescriptor(RHI::ImageCopyTexture copySource, RHI::Extent3D extent = {});
    };

    /// Marks TextureReadbackDescriptor as containing GPU resources for TaskGraph compile-time checks.
    template <>
    struct GraphResourceTraits<TextureReadbackDescriptor>
    {
        static constexpr bool containsResources = true;
    };

    /// Retains staging storage and exact byte size produced by RenderNode::prepareTextureReadback.
    struct TextureReadbackStaging
    {
        RHI::Buffer stagingBuffer;
        uint64_t byteCount = 0;
    };

    /// Builds one invocation-local subgraph; configuration objects never store a current context or encoder.
    /// Native C++ builders receive this value by reference; the DSL supplies it as a hidden build parameter.
    class GVM_CORE_API RenderNode final
    {
    public:
        ~RenderNode() = default;
        RenderNode(const RenderNode &) = delete;
        RenderNode &operator=(const RenderNode &) = delete;
        /// Allocates existing buffer storage; successful output retrieval returns an RAII buffer handle to the caller.
        RHI::Buffer createBuffer(const RHI::BufferDescriptor &descriptor);
        /// Allocates existing texture storage; successful output retrieval returns an RAII texture handle to the caller.
        RHI::Texture createTexture(const RHI::TextureDescriptor &descriptor);
        /// Obtains the texture's default view through the serialized object-creation boundary.
        RHI::TextureView view(RHI::Texture texture);
        /// Obtains an explicit subresource texture view through the serialized object-creation boundary.
        RHI::TextureView view(RHI::Texture texture, const RHI::TextureViewDescriptor &descriptor);
        /// Obtains a subresource texture view spanning an explicit mip and array-layer range.
        RHI::TextureView view(RHI::Texture texture, uint32_t baseMipLevel, uint32_t mipLevelCount,
            uint32_t baseArrayLayer = 0u, uint32_t arrayLayerCount = 1u);
        /// Binds an explicit vertex buffer range to slot for subsequent draw tasks in the enclosing render pass.
        RenderPassTaskDescriptor setVertexBuffer(RHI::BufferRange buffer, uint32_t slot = 0u);
        /// Captures an ordered list of dispatches, fusing conflicting serial dispatches while splitting independent ones.
        void computePass(const eastl::string &label, eastl::vector<ComputePassTaskDescriptor> tasks);
        /// Captures an ordered list of blit transfer tasks into a single schedulable pass.
        void blitPass(const eastl::string &label, eastl::vector<BlitPassTaskDescriptor> tasks);
        /// Captures a framebuffer and draw list; distinct graphics passes remain GPU-ordered.
        void renderPass(RHI::RenderPassDescriptor descriptor, eastl::vector<RenderPassTaskDescriptor> tasks);
        /// Copies a graph byte range as its own transfer pass without touching queue pending lists.
        void copyBuffer(RHI::BufferRange source, RHI::BufferRange destination);
        /// Borrows the underlying thread-safe RHI device for resource creation inside graph builders.
        RHI::DeviceImpl &nativeDevice() const;
        /// Fills a graph byte range as its own transfer pass; ranges must be four-byte aligned.
        void fillBuffer(RHI::BufferRange target, uint8_t value);
        /// Snapshots raw CPU bytes into a staging allocation and emits a transfer upload pass into destination.
        void writeTexture(RHI::ImageCopyTexture destination, const void *data, uint64_t dataSize,
            RHI::TextureDataLayout dataLayout = {}, RHI::Extent3D writeSize = {});
        /// Snapshots raw CPU bytes into one mip level and array layer of destination using a transfer pass.
        void writeTexture(RHI::Texture destination, const void *data, uint64_t dataSize,
            uint32_t mipLevel = 0, uint32_t arrayLayer = 0);
        /// Copies a compatible texture subresource or region as its own transfer pass.
        void copyTexture(RHI::ImageCopyTexture source, RHI::ImageCopyTexture destination, RHI::Extent3D copySize = {});
        /// Copies one compatible mip level and array layer between two textures as a transfer pass.
        void copyTexture(RHI::Texture source, uint32_t sourceMipLevel, uint32_t sourceArrayLayer,
            RHI::Texture destination, uint32_t destinationMipLevel, uint32_t destinationArrayLayer);
        /// Copies the full mip-zero bounds between two compatible textures as a transfer pass.
        void copyTexture(RHI::Texture source, RHI::Texture destination);
        /// Attaches an accepted external GPU submission dependency to subsequent passes in this invocation.
        void waitFor(RHI::Submission submission);

        /// Packs ordinary dispatch descriptors into one logical compute pass.
        template <class... Tasks>
            requires((eastl::is_same_v<Tasks, ComputePassTaskDescriptor>) && ...)
        void computePass(const eastl::string &label, Tasks... tasks)
        {
            computePass(label, eastl::vector<ComputePassTaskDescriptor>{eastl::move(tasks)...});
        }
        /// Packs ordinary blit descriptors into one logical blit pass.
        template <class... Tasks>
            requires((eastl::is_same_v<Tasks, BlitPassTaskDescriptor>) && ...)
        void blitPass(const eastl::string &label, Tasks... tasks)
        {
            blitPass(label, eastl::vector<BlitPassTaskDescriptor>{eastl::move(tasks)...});
        }
        /// Captures a generated framebuffer and its ordinary or pixel-local draw phases by value.
        template <class Framebuffer, class... Tasks>
            requires((Private::RenderPassPhase<Tasks>) && ...)
        void renderPass(const eastl::string &label, const Framebuffer &framebuffer, Tasks... tasks)
        {
            RHI::RenderPassDescriptor descriptor;
            if constexpr (eastl::is_same_v<Framebuffer, RHI::RenderPassDescriptor>)
            {
                descriptor = framebuffer;
            }
            else
            {
                descriptor = framebuffer.getRenderPassDescriptor();
            }
            descriptor.label = label;
            const Private::RenderPassPhaseCounter phaseCounter =
                Private::resolveRenderPassPhaseCounter("RenderNode::renderPass", tasks...);
            descriptor.pixelLocal.enabled = phaseCounter.hasPixelLocalPhase;
            descriptor.pixelLocal.passCount = phaseCounter.phaseCount;
            Private::PassResourceUsage taskResources;
            taskResources.complete = true;
            uint32_t drawCount = 0u;
            (collectRenderPhaseResources(taskResources, drawCount, tasks), ...);
            auto packedTasks = eastl::make_tuple(eastl::move(tasks)...);
            renderPassWithEncoder(eastl::move(descriptor), eastl::move(taskResources), drawCount,
                [packedTasks = eastl::move(packedTasks)](RHI::RenderPassEncoder render)
                {
                    Private::RenderPassPhaseState phaseState = {};
                    eastl::apply([&](const auto &...phase)
                    {
                        (Private::encodeRenderPassPhase(render, phaseState, phase), ...);
                    }, packedTasks);
                });
        }
        /// Blits a rendered texture onto a queried swapchain image and appends optional ordinary overlay draws on the main queue.
        template <class... Tasks>
            requires((eastl::is_same_v<Tasks, RenderPassTaskDescriptor>) && ...)
        void renderToSwapchain(const RHI::SwapchainQueryResult &swapchainResult, RHI::Texture sourceTexture,
            const RHI::RenderToSwapchainDescriptor &descriptor, Tasks... tasks)
        {
            renderToSwapchainImpl(swapchainResult, eastl::move(sourceTexture), descriptor,
                eastl::vector<RenderPassTaskDescriptor>{eastl::move(tasks)...});
        }
        /// Blits a rendered texture onto a queried swapchain image with default presentation options on the main queue.
        template <class... Tasks>
            requires((eastl::is_same_v<Tasks, RenderPassTaskDescriptor>) && ...)
        void renderToSwapchain(const RHI::SwapchainQueryResult &swapchainResult, RHI::Texture sourceTexture, Tasks... tasks)
        {
            renderToSwapchainImpl(swapchainResult, eastl::move(sourceTexture), RHI::RenderToSwapchainDescriptor{},
                eastl::vector<RenderPassTaskDescriptor>{eastl::move(tasks)...});
        }
        /// Copies owned CPU elements into a retained staging allocation and emits a transfer pass.
        template <class T>
        void writeBuffer(RHI::BufferRange destination, const eastl::vector<T> &values)
        {
            static_assert(eastl::is_trivially_copyable_v<T>, "GPU uploads require trivially copyable elements.");
            upload(eastl::move(destination), values.data(), values.size() * sizeof(T));
        }
        /// Copies one trivially copyable CPU value into a retained staging allocation and emits a transfer pass.
        template <class T>
            requires(eastl::is_trivially_copyable_v<T> && !eastl::is_pointer_v<T>)
        void writeBuffer(RHI::BufferRange destination, const T &value)
        {
            upload(eastl::move(destination), &value, sizeof(T));
        }
        /// Copies owned CPU texels into a retained staging allocation and emits a transfer pass into destination.
        template <class T>
        void writeTexture(RHI::ImageCopyTexture destination, const eastl::vector<T> &values,
            RHI::TextureDataLayout dataLayout = {}, RHI::Extent3D writeSize = {})
        {
            static_assert(eastl::is_trivially_copyable_v<T>, "GPU uploads require trivially copyable elements.");
            writeTexture(eastl::move(destination), values.data(), values.size() * sizeof(T), dataLayout, writeSize);
        }
        /// Copies owned CPU texels into one mip level and array layer of destination using a transfer pass.
        template <class T>
        void writeTexture(RHI::Texture destination, const eastl::vector<T> &values,
            uint32_t mipLevel = 0, uint32_t arrayLayer = 0)
        {
            static_assert(eastl::is_trivially_copyable_v<T>, "GPU uploads require trivially copyable elements.");
            writeTexture(eastl::move(destination), values.data(), values.size() * sizeof(T), mipLevel, arrayLayer);
        }
        /// Creates an immutable Args shader dispatch from creation inputs followed by three thread counts.
        template <class Shader, class... Arguments>
        ComputePassTaskDescriptor dispatchThreads(Arguments... arguments)
        {
            constexpr size_t createCount = resolveCreationArgumentCount<Shader, sizeof...(Arguments), 3u>();
            static_assert(sizeof...(Arguments) - createCount == 3u,
                "RenderNode::dispatchThreads requires exactly three thread-count arguments after shader constructor arguments.");
            auto values = eastl::make_tuple(eastl::move(arguments)...);
            return dispatch<Shader>(values, eastl::make_index_sequence<createCount>{});
        }
        /// Creates an immutable indirect compute dispatch from creation inputs followed by an indirect workgroup buffer.
        template <class Shader, class... Arguments>
        ComputePassTaskDescriptor dispatchWorkgroupsIndirect(Arguments... arguments)
        {
            return invokeControlShaderMethod<Shader, 1u, 1u>(
                [](Shader &shader, auto &...forwarded)
                {
                    return shader.dispatchWorkgroupsIndirect(forwarded...);
                },
                eastl::move(arguments)...);
        }
        /// Captures a raster or pixel-local shader invocation; ordinary raster shaders append four draw arguments.
        template <class Shader, class... Arguments>
        RenderPassTaskDescriptor draw(Arguments... arguments)
        {
            auto values = eastl::make_tuple(eastl::move(arguments)...);
            auto invokeDraw = [](Shader &shader, auto &...forwarded)
            {
                return shader.draw(forwarded...);
            };
            if constexpr (isPixelLocalDrawTuple<Shader, decltype(values)>(eastl::make_index_sequence<sizeof...(Arguments)>{}))
            {
                return captureShaderMethod<Shader>(
                    values, eastl::make_index_sequence<sizeof...(Arguments)>{}, eastl::make_index_sequence<0u>{}, invokeDraw);
            }
            else
            {
                constexpr size_t createCount = resolveCreationArgumentCount<Shader, sizeof...(Arguments), 4u>();
                static_assert(sizeof...(Arguments) - createCount == 4u,
                    "RenderNode::draw requires exactly four draw-control arguments after shader constructor arguments.");
                return captureShaderMethod<Shader>(
                    values, eastl::make_index_sequence<createCount>{}, eastl::make_index_sequence<4u>{}, invokeDraw);
            }
        }
        /// Captures an indexed raster shader invocation from creation inputs followed by explicit index-buffer and draw controls.
        template <class Shader, class... Arguments>
        RenderPassTaskDescriptor drawIndexed(Arguments... arguments)
        {
            return invokeControlShaderMethod<Shader, 7u, 7u>(
                [](Shader &shader, auto &...forwarded)
                {
                    return shader.drawIndexed(forwarded...);
                },
                eastl::move(arguments)...);
        }
        /// Captures an indirect non-indexed raster shader invocation from creation inputs followed by indirect controls.
        template <class Shader, class... Arguments>
        RenderPassTaskDescriptor drawIndirect(Arguments... arguments)
        {
            return invokeControlShaderMethod<Shader, 2u, 3u>(
                [](Shader &shader, auto &...forwarded)
                {
                    return shader.drawIndirect(forwarded...);
                },
                eastl::move(arguments)...);
        }
        /// Captures an indexed indirect raster shader invocation from creation inputs followed by explicit index-buffer and indirect controls.
        template <class Shader, class... Arguments>
        RenderPassTaskDescriptor drawIndexedIndirect(Arguments... arguments)
        {
            return invokeControlShaderMethod<Shader, 4u, 5u>(
                [](Shader &shader, auto &...forwarded)
                {
                    return shader.drawIndexedIndirect(forwarded...);
                },
                eastl::move(arguments)...);
        }
        /// Captures a GPU-counted indirect non-indexed raster invocation from creation inputs followed by indirect-count controls.
        template <class Shader, class... Arguments>
        RenderPassTaskDescriptor drawIndirectCount(Arguments... arguments)
        {
            return invokeControlShaderMethod<Shader, 3u, 4u>(
                [](Shader &shader, auto &...forwarded)
                {
                    return shader.drawIndirectCount(forwarded...);
                },
                eastl::move(arguments)...);
        }
        /// Captures a GPU-counted indexed indirect raster invocation from creation inputs followed by explicit index-buffer and indirect-count controls.
        template <class Shader, class... Arguments>
        RenderPassTaskDescriptor drawIndexedIndirectCount(Arguments... arguments)
        {
            return invokeControlShaderMethod<Shader, 5u, 6u>(
                [](Shader &shader, auto &...forwarded)
                {
                    return shader.drawIndexedIndirectCount(forwarded...);
                },
                eastl::move(arguments)...);
        }

        /// Starts an isolated invocation with a finite pass budget and a borrowed opaque Private::GraphDevice domain.
        RenderNode(eastl::shared_ptr<Private::GraphDevice> device, uint32_t maximumPasses,
            std::atomic<uint32_t> *sharedPassCount = nullptr);
        /// Transfers the frozen fragment exactly once after build completes successfully.
        Private::RenderNodeFragment finish();
        /// Emits a staging copy for a typed readback node and returns the ref-counted MapRead buffer.
        RHI::Buffer prepareReadback(RHI::BufferRange source);
        /// Emits a tightly packed texture-to-buffer staging copy for a typed texture readback node.
        TextureReadbackStaging prepareTextureReadback(const TextureReadbackDescriptor &source);
        /// Publishes a typed CPU resolver that runs only after this fragment's GPU completion.
        void resolveAfterGpu(eastl::function<eastl::any()> resolver);

    private:
        /// Resolves the creation argument prefix length from generated shader metadata or a control suffix fallback.
        template <class Shader, size_t TotalCount, size_t FallbackControlCount, size_t FallbackMinControlCount = FallbackControlCount>
        static constexpr size_t resolveCreationArgumentCount() noexcept
        {
            if constexpr (requires { Shader::UGLConstructorArgumentCount; })
            {
                static_assert(TotalCount >= Shader::UGLConstructorArgumentCount,
                    "Shader invocation is missing required constructor arguments.");
                return Shader::UGLConstructorArgumentCount;
            }
            else if constexpr (FallbackMinControlCount < FallbackControlCount &&
                               TotalCount == FallbackMinControlCount &&
                               eastl::is_constructible_v<Shader, RHI::Device>)
            {
                return 0u;
            }
            else
            {
                static_assert(TotalCount >= FallbackControlCount,
                    "Shader invocation is missing required execution control arguments.");
                return TotalCount - FallbackControlCount;
            }
        }
        /// Reports whether Shader exposes a zero-control pixel-local draw method for the normalized argument tuple.
        template <class Shader, class Tuple, size_t... Indices>
        static constexpr bool isPixelLocalDrawTuple(eastl::index_sequence<Indices...>) noexcept
        {
            return requires(RHI::Device device, Tuple &tuple)
            {
                Shader(device, eastl::get<Indices>(tuple)...).draw(eastl::get<Indices>(tuple)...);
            };
        }
        /// Estimates static compute pass cost from total dispatched threads.
        static uint16_t estimateComputeWeight(uint64_t x, uint64_t y, uint64_t z) noexcept;
        /// Validates per-execution and per-node pass limits before modifying fragment state.
        void checkPassBudgetBeforeAppend() const;
        /// Attaches queued external submission waits onto an outgoing pass without duplicates.
        void attachPendingExternalWaits(Private::GraphPass &pass);
        /// Atomically reserves one slot in the shared execution pass budget when present.
        void claimSharedPassBudget();
        /// Enforces the runtime's per-execution pass limit before appending another operation.
        void append(Private::GraphPass pass);
        /// Emits one fused or standalone compute task group as a schedulable graph pass.
        void emitComputePassGroup(const eastl::string &label, eastl::vector<ComputePassTaskDescriptor> groupTasks,
            Private::PassResourceUsage groupResources, uint16_t groupWeight, uint32_t groupOrdinal, uint32_t totalGroups);
        /// Snapshots host bytes synchronously, then captures an upload pass.
        void upload(RHI::BufferRange destination, const void *data, uint64_t size);
        /// Validates and collects resource accesses and draw count from an ordinary render task descriptor.
        static void collectRenderPhaseResources(Private::PassResourceUsage &usage, uint32_t &drawCount, const RenderPassTaskDescriptor &task);
        /// Validates and collects resource accesses and draw count from every subpass in a pixel-local task group.
        static void collectRenderPhaseResources(Private::PassResourceUsage &usage, uint32_t &drawCount, const PixelLocalPassTaskDescriptor &tasks);
        /// Records one render pass from framebuffer attachment accesses, task resources, and an encoder callback.
        void renderPassWithEncoder(RHI::RenderPassDescriptor descriptor, Private::PassResourceUsage taskResources,
            uint32_t drawCount, eastl::function<void(RHI::RenderPassEncoder)> encodeTasks);
        /// Records a main-queue swapchain fullscreen blit and optional ordinary overlay draws.
        void renderToSwapchainImpl(const RHI::SwapchainQueryResult &swapchainResult, RHI::Texture sourceTexture,
            const RHI::RenderToSwapchainDescriptor &descriptor, eastl::vector<RenderPassTaskDescriptor> tasks);
        /// Constructs shader objects directly on the thread-safe native RHI device while retaining immutable argument snapshots.
        template <class Shader, class Tuple, size_t... Indices>
        ComputePassTaskDescriptor dispatch(Tuple &values, eastl::index_sequence<Indices...>)
        {
            Shader shader(&nativeDevice(), eastl::get<Indices>(values)...);
            auto task = shader.dispatchThreads(eastl::get<Indices>(values)...,
                eastl::get<sizeof...(Indices)>(values), eastl::get<sizeof...(Indices) + 1>(values),
                eastl::get<sizeof...(Indices) + 2>(values));
            if constexpr (
                eastl::is_convertible_v<decltype(eastl::get<sizeof...(Indices)>(values)), uint64_t> &&
                eastl::is_convertible_v<decltype(eastl::get<sizeof...(Indices) + 1>(values)), uint64_t> &&
                eastl::is_convertible_v<decltype(eastl::get<sizeof...(Indices) + 2>(values)), uint64_t>)
            {
                task.weight = estimateComputeWeight(
                    static_cast<uint64_t>(eastl::get<sizeof...(Indices)>(values)),
                    static_cast<uint64_t>(eastl::get<sizeof...(Indices) + 1>(values)),
                    static_cast<uint64_t>(eastl::get<sizeof...(Indices) + 2>(values)));
            }
            return task;
        }
        /// Validates control-argument count and delegates construction plus method invocation to captureShaderMethod.
        template <class Shader, size_t MinControl, size_t MaxControl, class Invoker, class... Arguments>
        auto invokeControlShaderMethod(Invoker &&invoker, Arguments &&...arguments)
        {
            constexpr size_t createCount = resolveCreationArgumentCount<Shader, sizeof...(Arguments), MaxControl, MinControl>();
            constexpr size_t controlCount = sizeof...(Arguments) - createCount;
            static_assert(controlCount >= MinControl && controlCount <= MaxControl,
                "RenderNode shader invocation received an invalid number of control arguments after shader constructor arguments.");
            auto values = eastl::make_tuple(eastl::move(arguments)...);
            return captureShaderMethod<Shader>(
                values,
                eastl::make_index_sequence<createCount>{},
                eastl::make_index_sequence<controlCount>{},
                eastl::forward<Invoker>(invoker));
        }
        /// Constructs a generated Shader directly on the thread-safe native RHI device and invokes invoker with constructor and control arguments.
        template <class Shader, class Tuple, size_t... CreateIndices, size_t... ControlIndices, class Invoker>
        auto captureShaderMethod(
            Tuple &values,
            eastl::index_sequence<CreateIndices...>,
            eastl::index_sequence<ControlIndices...>,
            Invoker &&invoker)
        {
            Shader shader(&nativeDevice(), eastl::get<CreateIndices>(values)...);
            return invoker(
                shader,
                eastl::get<CreateIndices>(values)...,
                eastl::get<sizeof...(CreateIndices) + ControlIndices>(values)...);
        }

        eastl::shared_ptr<Private::GraphDevice> mDevice;
        Private::RenderNodeFragment mFragment;
        eastl::vector<RHI::Submission> mPendingExternalWaits;
        bool mHasUnattachedExternalWaits = false;
        uint32_t mMaximumPasses;
        std::atomic<uint32_t> *mSharedPassCount = nullptr;
    };
}
