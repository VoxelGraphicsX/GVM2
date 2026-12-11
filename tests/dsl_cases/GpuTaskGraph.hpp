#pragma once
#include "UGL.h"
#include <EASTL/vector.h>

namespace GpuGraphFixture
{
    using namespace UGL;

    using SampleBuffer = Buffer<float, BufferUsage<Storage, CopySrc, CopyDst>>;
    using SampleRange = BufferRange<float, BufferUsage<Storage, CopySrc, CopyDst>>;

    /// Describes CPU-owned inputs to the mixed CPU/GPU graph.
    struct Input
    {
        uint count = 256u;
        float scale = 2.0f;
        float bias = 0.25f;
    };

    /// Generates ordinary CPU values without GPU resources or borrowed storage.
    eastl::vector<float> generate(IN Input input)
    {
        eastl::vector<float> values(input.count);
        for (uint index = 0; index < input.count; ++index)
        {
            values[index] = float(index) / 256.0f;
        }
        return values;
    }

    /// Scales one immutable input range into a separate GPU allocation.
    class [[LocalWorkGroupSize(64, 1, 1)]] Scale final : public IComputeClass
    {
    public:
        /// Captures the complete resource and scalar arguments for one dispatch.
        constructor(StructuredBuffer<float> source [[Args0]], RWStructuredBuffer<float> target [[Args1]],
            uint count [[Args2]], float scale [[Args3]])
        {
        }
    private:
        /// Writes one scaled element for each valid invocation.
        void compute(uint3 id [[DispatchThreadID]])
        {
            if (id.x < count)
            {
                target[id.x] = source[id.x] * scale;
            }
        }
    };

    /// Biases an independent branch of the input dataset.
    class [[LocalWorkGroupSize(64, 1, 1)]] Bias final : public IComputeClass
    {
    public:
        /// Captures independent output storage and the bias value.
        constructor(StructuredBuffer<float> source [[Args0]], RWStructuredBuffer<float> target [[Args1]],
            uint count [[Args2]], float bias [[Args3]])
        {
        }
    private:
        /// Writes one biased element for each valid invocation.
        void compute(uint3 id [[DispatchThreadID]])
        {
            if (id.x < count)
            {
                target[id.x] = source[id.x] + bias;
            }
        }
    };

    /// Combines two independently produced GPU ranges.
    class [[LocalWorkGroupSize(64, 1, 1)]] Add final : public IComputeClass
    {
    public:
        /// Captures both producers and the destination allocation.
        constructor(StructuredBuffer<float> left [[Args0]], StructuredBuffer<float> right [[Args1]],
            RWStructuredBuffer<float> target [[Args2]], uint count [[Args3]])
        {
        }
    private:
        /// Writes the sum after the resource dependency solver orders both producers.
        void compute(uint3 id [[DispatchThreadID]])
        {
            if (id.x < count)
            {
                target[id.x] = left[id.x] + right[id.x];
            }
        }
    };

    /// Uploads CPU values into an existing Buffer managed internally by the execution.
    class Upload final : public IRenderNode<eastl::vector<float>, SampleBuffer>
    {
    public:
        /// Returns an existing buffer handle while GPU execution remains deferred.
        SampleBuffer build(IN eastl::vector<float> values) const
        {
            auto output = createBuffer<SampleBuffer>("GraphInput", uint(values.size()));
            writeBuffer(SampleRange(output, 0u, uint(values.size()) * sizeof(float)), values);
            return output;
        }
    };

    /// Expands one configuration object into three independently recordable compute passes.
    class Filter final : public IRenderNode<SampleBuffer, SampleBuffer>
    {
    public:
        float scale = 2.0f;
        float bias = 0.25f;
        uint elementCount = 256u;
        /// Builds two independent branches and a resource-dependent combine pass.
        SampleBuffer build(IN SampleBuffer input) const
        {
            uint count = elementCount;
            auto scaled = scaleInput(input, count);
            auto biased = createBuffer<SampleBuffer>("Biased", count);
            auto combined = createBuffer<SampleBuffer>("Combined", count);
            computePass("Bias", dispatchThreads<Bias>(input, biased, count, bias, count, 1u, 1u));
            computePass("Combine", dispatchThreads<Add>(scaled, biased, combined, count, count, 1u, 1u));
            return combined;
        }
    private:
        /// Verifies synchronous helper methods receive the same hidden invocation state.
        SampleBuffer scaleInput(IN SampleBuffer input, uint count) const
        {
            auto output = createBuffer<SampleBuffer>("Scaled", count);
            computePass("Scale", dispatchThreads<Scale>(input, output, count, scale, count, 1u, 1u));
            return output;
        }
    };

    /// Reduces the completed readback using ordinary CPU code.
    float sum(IN eastl::vector<float> values)
    {
        float result = 0.0f;
        for (uint index = 0; index < values.size(); ++index)
        {
            result += values[index];
        }
        return result;
    }

    /// Exports a renderer-independent CPU/upload/compute/readback/CPU graph using one add API.
    [[Export]] auto buildGraph(IN Input input)
    {
        TaskGraph graph;
        Filter filter;
        filter.elementCount = input.count;
        filter.scale = input.scale;
        filter.bias = input.bias;
        auto source = graph.add(generate, input);
        auto uploaded = graph.add(Upload{}, source);
        auto filtered = graph.add(filter, uploaded);
        auto copied = graph.add(ReadbackNode<float>{}, filtered);
        return graph.add(sum, copied);
    }

    /// Reuses an earlier launch group's buffer after a CPU readback dependency has completed.
    class ReuseBuffer final : public IRenderNode<SampleBuffer, SampleBuffer>
    {
    public:
        /// Reads the retained original allocation while deriving dispatch size from ordinary CPU values.
        SampleBuffer build(IN SampleBuffer input, IN eastl::vector<float> values) const
        {
            uint count = uint(values.size());
            auto output = createBuffer<SampleBuffer>("Reused", count);
            computePass("Reuse", dispatchThreads<Scale>(input, output, count, 1.0f, count, 1u, 1u));
            return output;
        }
    };

    /// Builds a second GPU launch group from the first launch group's completed owned CPU readback.
    [[Export]] auto buildTwoLaunchGroups(IN Input input)
    {
        TaskGraph graph;
        auto source = graph.add(generate, input);
        auto first = graph.add(Upload{}, source);
        auto intermediate = graph.add(ReadbackNode<float>{}, first);
        auto second = graph.add(ReuseBuffer{}, first, intermediate);
        auto result = graph.add(ReadbackNode<float>{}, second);
        return graph.add(sum, result);
    }

    /// Exposes independently produced buffers through ordinary named output fields.
    struct BranchOutputs
    {
        SampleBuffer scaled;
        SampleBuffer biased;
    };

    /// Builds two outputs without imposing a RenderNode-wide GPU completion fence.
    class Branches final : public IRenderNode<SampleBuffer, BranchOutputs>
    {
    public:
        uint count = 256u;
        /// Produces distinct resource versions that can be projected independently.
        BranchOutputs build(IN SampleBuffer input) const
        {
            BranchOutputs output;
            output.scaled = createBuffer<SampleBuffer>("ProjectedScale", count);
            output.biased = createBuffer<SampleBuffer>("ProjectedBias", count);
            computePass("ProjectedScale", dispatchThreads<Scale>(input, output.scaled, count, 2.0f, count, 1u, 1u));
            computePass("ProjectedBias", dispatchThreads<Bias>(input, output.biased, count, 0.25f, count, 1u, 1u));
            return output;
        }
    };

    /// Connects only one projected GPU output to a typed readback adapter.
    [[Export]] auto buildProjectedGpuGraph(IN Input input)
    {
        TaskGraph graph;
        Branches branches;
        branches.count = input.count;
        auto values = graph.add(generate, input);
        auto uploaded = graph.add(Upload{}, values);
        auto outputs = graph.add(branches, uploaded);
        auto copied = graph.add(ReadbackNode<float>{}, outputs.scaled);
        return graph.add(sum, copied);
    }

    using PreviewTexture = Texture<TextureFormat::RGBA8Unorm,
        TextureUsage<RenderAttachment, TextureBinding, CopySrc>, TextureDimension::e2D>;

    /// Reuses the ordinary framebuffer declaration for graph raster passes.
    struct PreviewFrameBuffer final : public IFrameBuffer
    {
        ColorAttachment<TextureFormat::RGBA8Unorm> color;
    };

    /// Carries procedural clip-space positions between raster stages.
    struct PreviewVertex
    {
        float4 position [[Position]];
    };

    /// Writes a GPU-computed input into an ordinary RGBA8 attachment.
    class Preview final : public IRenderClass
    {
    public:
        /// Captures the compute result through immutable draw arguments.
        constructor(StructuredBuffer<float> source [[Args0]])
        {
        }
    private:
        /// Emits a full-screen triangle without vertex buffers.
        PreviewVertex vertex(uint id [[VertexID]])
        {
            PreviewVertex output;
            if (id == 0u)
            {
                output.position = float4(-1.0f, -1.0f, 0.0f, 1.0f);
            }
            else if (id == 1u)
            {
                output.position = float4(3.0f, -1.0f, 0.0f, 1.0f);
            }
            else
            {
                output.position = float4(-1.0f, 3.0f, 0.0f, 1.0f);
            }
            return output;
        }
        /// Stores exact green when the upstream filter produced its expected first element.
        PreviewFrameBuffer fragment(PreviewVertex input)
        {
            PreviewFrameBuffer output;
            output.color = half4(0.0f, source[0] * 4.0f, 0.0f, 1.0f);
            return output;
        }
    };

    /// Converts a raster attachment into an ordinary buffer for the existing readback adapter.
    class [[LocalWorkGroupSize(1, 1, 1)]] ReadPreview final : public IComputeClass
    {
    public:
        /// Captures a sampled view and the one-element destination.
        constructor(Texture2D<float4> source [[Args0]], RWStructuredBuffer<float> target [[Args1]])
        {
        }
    private:
        /// Reads the attachment through its declared sampled-texture role.
        void compute()
        {
            target[0] = source->read(uint2(0u, 0u), 0u).y;
        }
    };

    /// Uses existing texture, view, framebuffer and shader types in a render subgraph.
    class PreviewNode final : public IRenderNode<SampleBuffer, SampleBuffer>
    {
    public:
        /// Records a raster pass followed by a dependent texture-reading compute pass.
        SampleBuffer build(IN SampleBuffer input) const
        {
            auto texture = createTexture<PreviewTexture>("GraphPreview", uint2(1u, 1u));
            auto textureView = view(texture);
            PreviewFrameBuffer framebuffer;
            framebuffer.color = textureView;
            framebuffer.color.loadOp = LoadOp::Clear;
            framebuffer.color.storeOp = StoreOp::Store;
            renderPass("Preview", framebuffer, draw<Preview>(input, 3u, 1u, 0u, 0u));
            auto output = createBuffer<SampleBuffer>("PreviewValue", 1u);
            computePass("ReadPreview", dispatchThreads<ReadPreview>(textureView, output, 1u, 1u, 1u));
            return output;
        }
    };

    /// Exercises upload, compute, raster, sampled-texture compute and CPU readback in one graph.
    [[Export]] auto buildRasterGraph(IN Input input)
    {
        TaskGraph graph;
        Filter filter;
        filter.elementCount = input.count;
        auto values = graph.add(generate, input);
        auto uploaded = graph.add(Upload{}, values);
        auto filtered = graph.add(filter, uploaded);
        auto preview = graph.add(PreviewNode{}, filtered);
        auto copied = graph.add(ReadbackNode<float>{}, preview);
        return graph.add(sum, copied);
    }

    /// Exports an existing buffer handle whose allocation is explicitly destroyed by the host.
    [[Export]] auto buildBuffer(IN Input input)
    {
        TaskGraph graph;
        auto values = graph.add(generate, input);
        return graph.add(Upload{}, values);
    }

    /// Exports named GPU allocations using ordinary output fields and existing resource types.
    [[Export]] auto buildBufferOutputs(IN Input input)
    {
        TaskGraph graph;
        Branches branches;
        branches.count = input.count;
        auto values = graph.add(generate, input);
        auto uploaded = graph.add(Upload{}, values);
        return graph.add(branches, uploaded);
    }

    /// Builds an exported image without adding a graph-specific resource owner type.
    class ImageOutput final : public IRenderNode<SampleBuffer, PreviewTexture>
    {
    public:
        /// Records the image producer while leaving explicit destruction to its successful recipient.
        PreviewTexture build(IN SampleBuffer input) const
        {
            auto texture = createTexture<PreviewTexture>("ExportedPreview", uint2(1u, 1u));
            PreviewFrameBuffer framebuffer;
            framebuffer.color = view(texture);
            renderPass("ExportedPreview", framebuffer, draw<Preview>(input, 3u, 1u, 0u, 0u));
            return texture;
        }
    };

    /// Exports a raster result that remains valid after its execution and runtime are released.
    [[Export]] auto buildImage(IN Input input)
    {
        TaskGraph graph;
        Filter filter;
        filter.elementCount = input.count;
        auto values = graph.add(generate, input);
        auto uploaded = graph.add(Upload{}, values);
        auto filtered = graph.add(filter, uploaded);
        return graph.add(ImageOutput{}, filtered);
    }

    /// Returns two handles to one allocation after its final in-place write.
    class AliasedOutputs final : public IRenderNode<SampleBuffer, BranchOutputs>
    {
    public:
        uint count = 256u;
        /// Copies resource descriptions without claiming to preserve old GPU contents.
        BranchOutputs build(IN SampleBuffer input) const
        {
            BranchOutputs output;
            output.scaled = input;
            computePass("InPlaceScale", dispatchThreads<Scale>(input, input, count, 2.0f, count, 1u, 1u));
            output.biased = input;
            return output;
        }
    };

    /// Reads an aliased output only after the allocation's final producing write.
    [[Export]] auto buildAliasedOutputGraph(IN Input input)
    {
        TaskGraph graph;
        AliasedOutputs aliases;
        aliases.count = input.count;
        auto values = graph.add(generate, input);
        auto uploaded = graph.add(Upload{}, values);
        auto outputs = graph.add(aliases, uploaded);
        auto copied = graph.add(ReadbackNode<float>{}, outputs.scaled);
        return graph.add(sum, copied);
    }

    using Texture1D = Texture<TextureFormat::RGBA8Unorm,
        TextureUsage<CopySrc, CopyDst, TextureBinding>, TextureDimension::e1D>;
    using Texture3D = Texture<TextureFormat::RGBA8Unorm,
        TextureUsage<CopySrc, CopyDst, TextureBinding>, TextureDimension::e3D>;
    using TransientPixelLocalTexture = Texture<TextureFormat::RGBA8Unorm,
        TextureUsage<RenderAttachment, PixelLocalAttachment>, TextureDimension::e2D>;

    /// Exercises explicit RenderNode& authoring, 1D texture creation, writeTexture, and copyTexture.
    class Texture1DNode final : public IRenderNode<eastl::vector<uint8_t>, Texture1D>
    {
    public:
        /// Uploads 1D texels into a staging texture and copies to a fresh 1D destination.
        Texture1D build(RenderNode &node, IN eastl::vector<uint8_t> texels) const
        {
            uint width = uint(texels.size() / 4u);
            auto src = node.createTexture<Texture1D>("GraphTex1DSrc", width);
            auto dst = node.createTexture<Texture1D>("GraphTex1DDst", width);
            uploadImplicit(src, texels);
            copyExplicit(node, src, dst);
            return dst;
        }
    private:
        /// Verifies implicit helper methods remain callable inside explicit-node build methods.
        void uploadImplicit(IN Texture1D destination, IN eastl::vector<uint8_t> texels) const
        {
            writeTexture(destination, texels);
        }
        /// Verifies explicit RenderNode& helper methods receive the forwarded builder reference.
        void copyExplicit(RenderNode &node, IN Texture1D source, IN Texture1D destination) const
        {
            node.copyTexture(source, destination);
        }
    };

    /// Uploads, copies, and reads back a 1D texture through ReadbackTextureNode.
    [[Export]] auto buildTexture1DReadbackGraph(IN eastl::vector<uint8_t> texels)
    {
        TaskGraph graph;
        auto copied = graph.add(Texture1DNode{}, texels);
        return graph.add(ReadbackTextureNode<uint8_t>{}, copied);
    }

    /// Exercises 3D texture creation, writeTexture, and copyTexture with explicit RenderNode&.
    class Texture3DNode final : public IRenderNode<eastl::vector<uint8_t>, Texture3D>
    {
    public:
        uint width = 2u;
        uint height = 2u;
        uint depth = 2u;
        /// Uploads 3D texels and copies them into a second 3D allocation.
        Texture3D build(RenderNode &node, IN eastl::vector<uint8_t> texels) const
        {
            auto src = node.createTexture<Texture3D>("GraphTex3DSrc", uint3(width, height, depth));
            auto dst = node.createTexture<Texture3D>("GraphTex3DDst", uint3(width, height, depth));
            node.writeTexture(src, texels);
            node.copyTexture(src, dst);
            return dst;
        }
    };

    /// Uploads, copies, and reads back a 3D volume texture through ReadbackTextureNode.
    [[Export]] auto buildTexture3DReadbackGraph(IN eastl::vector<uint8_t> texels)
    {
        TaskGraph graph;
        auto copied = graph.add(Texture3DNode{}, texels);
        return graph.add(ReadbackTextureNode<uint8_t>{}, copied);
    }

    /// Shares one transient pixel-local color attachment with a readable color output.
    struct GraphPixelFrame final : public IFrameBuffer
    {
        PixelLocalColorAttachment<TextureFormat::RGBA8Unorm, PixelLocalAccess::ReadWrite,
            PixelLocalStorage::Transient, PixelLocalLoad::Clear, PixelLocalStore::Discard> albedo;
        ColorAttachment<TextureFormat::RGBA8Unorm> present;
    };

    /// Populates the transient pixel-local albedo attachment during the first subpass.
    class GraphPixelRaster final : public IRenderClass
    {
    public:
        /// Captures the constant color written into the pixel-local albedo slot.
        constructor(float4 color [[Args0]])
        {
        }
    private:
        /// Emits a full-screen triangle without vertex buffers.
        PreviewVertex vertex(uint id [[VertexID]])
        {
            PreviewVertex output;
            if (id == 0u)
            {
                output.position = float4(-1.0f, -1.0f, 0.0f, 1.0f);
            }
            else if (id == 1u)
            {
                output.position = float4(3.0f, -1.0f, 0.0f, 1.0f);
            }
            else
            {
                output.position = float4(-1.0f, 3.0f, 0.0f, 1.0f);
            }
            return output;
        }
        /// Writes the captured color into the transient pixel-local attachment.
        GraphPixelFrame fragment(PreviewVertex input)
        {
            GraphPixelFrame output;
            output.albedo = half4(color);
            return output;
        }
    };

    /// Reads the pixel-local albedo attachment and emits the final color attachment.
    class GraphPixelResolve final : public IPixelLocalRenderClass
    {
    public:
        /// Captures a color bias added on top of the transient pixel-local albedo.
        constructor(float4 bias [[Args0]])
        {
        }
    private:
        /// Combines the transient pixel-local color with the bias into the persistent color attachment.
        GraphPixelFrame pixel(GraphPixelFrame input [[PixelLocalInput]])
        {
            GraphPixelFrame output;
            output.present = input.albedo.read() + half4(bias);
            return output;
        }
    };

    /// Executes a multi-subpass pixelLocalPass inside RenderNode::renderPass.
    class GraphPixelLocalNode final : public IRenderNode<uint, PreviewTexture>
    {
    public:
        /// Allocates transient pixel-local and output attachments and runs two subpasses.
        PreviewTexture build(RenderNode &node, IN uint extent) const
        {
            auto albedo = node.createTexture<TransientPixelLocalTexture>("GraphPixelAlbedo", uint2(extent, extent));
            auto present = node.createTexture<PreviewTexture>("GraphPixelPresent", uint2(extent, extent));
            GraphPixelFrame framebuffer;
            framebuffer.albedo = node.view(albedo);
            framebuffer.present = node.view(present);
            framebuffer.present.loadOp = LoadOp::Clear;
            framebuffer.present.storeOp = StoreOp::Store;
            node.renderPass("GraphPixelLocalPass", framebuffer,
                pixelLocalPass(
                    node.draw<GraphPixelRaster>(float4(0.5f, 0.25f, 0.0f, 1.0f), 3u, 1u, 0u, 0u),
                    nextPixelLocalPass(),
                    node.draw<GraphPixelResolve>(float4(0.25f, 0.5f, 0.25f, 0.0f))));
            return present;
        }
    };

    /// Executes pixelLocalPass inside a TaskGraph RenderNode and reads back the resolved pixels.
    [[Export]] auto buildPixelLocalGraph(IN uint extent)
    {
        TaskGraph graph;
        auto rendered = graph.add(GraphPixelLocalNode{}, extent);
        return graph.add(ReadbackTextureNode<uint8_t>{}, rendered);
    }

    /// Blits a rendered preview texture to a queried swapchain image inside a TaskGraph RenderNode.
    class SwapchainPresentNode final : public IRenderNode<SwapchainQueryResult, uint>
    {
    public:
        /// Records a main-queue swapchain blit from source into swapchainTarget.
        uint build(RenderNode &node, IN SwapchainQueryResult swapchainTarget, IN PreviewTexture source) const
        {
            node.renderToSwapchain(swapchainTarget, source);
            return 1u;
        }
    };

    /// Captures a queried swapchain image and graph parameters for a swapchain presentation entry.
    struct SwapchainPresentInput
    {
        SwapchainQueryResult swapchainTarget;
        Input input;
    };

    /// Exports a graph entry taking a SwapchainPresentInput and presenting a rendered preview texture.
    [[Export]] auto buildSwapchainPresentGraph(IN SwapchainPresentInput request)
    {
        TaskGraph graph;
        Filter filter;
        filter.elementCount = request.input.count;
        auto values = graph.add(generate, request.input);
        auto uploaded = graph.add(Upload{}, values);
        auto filtered = graph.add(filter, uploaded);
        auto rendered = graph.add(ImageOutput{}, filtered);
        return graph.add(SwapchainPresentNode{}, request.swapchainTarget, rendered);
    }

    /// Runs a configurable ALU loop inside a small 64-thread workgroup to exercise profile-guided pass weighting.
    class [[LocalWorkGroupSize(64, 1, 1)]] HeavyIterate final : public IComputeClass
    {
    public:
        /// Captures source, destination, element count, and ALU iteration count.
        constructor(StructuredBuffer<float> source [[Args0]], RWStructuredBuffer<float> target [[Args1]],
            uint count [[Args2]], uint iterations [[Args3]])
        {
        }
    private:
        /// Executes bounded arithmetic iterations per thread so a tiny dispatch produces measurable GPU duration.
        void compute(uint3 id [[DispatchThreadID]])
        {
            if (id.x < count)
            {
                float acc = source[id.x] + 0.125f;
                for (uint step = 0u; step < iterations; ++step)
                {
                    acc = acc * 1.00006103515625f + 0.000244140625f;
                    if (acc > 4.0f)
                    {
                        acc = acc - 2.0f;
                    }
                }
                target[id.x] = acc;
            }
        }
    };

    /// Exercises split multi-dispatch compute passes, heavy small-dispatch compute, and raster passes for GPU timestamp feedback.
    class ProfiledGraphNode final : public IRenderNode<SampleBuffer, SampleBuffer>
    {
    public:
        uint iterations = 16384u;
        /// Emits labeled split compute passes, a heavy 64-thread compute pass, and a raster pass.
        SampleBuffer build(RenderNode &node, IN SampleBuffer input) const
        {
            uint count = 64u;
            auto branchA = node.createBuffer<SampleBuffer>("ProfiledBranchA", count);
            auto branchB = node.createBuffer<SampleBuffer>("ProfiledBranchB", count);
            auto heavyOut = node.createBuffer<SampleBuffer>("ProfiledHeavyOut", count);
            node.computePass("SplitProfiled",
                node.dispatchThreads<Scale>(input, branchA, count, 2.0f, count, 1u, 1u),
                node.dispatchThreads<Bias>(input, branchB, count, 0.5f, count, 1u, 1u));
            node.computePass("HeavySmallDispatch",
                node.dispatchThreads<HeavyIterate>(branchA, heavyOut, count, iterations, count, 1u, 1u));
            auto preview = node.createTexture<PreviewTexture>("ProfiledPreviewTex", uint2(4u, 4u));
            PreviewFrameBuffer fb;
            fb.color = node.view(preview);
            fb.color.loadOp = LoadOp::Clear;
            fb.color.storeOp = StoreOp::Store;
            node.renderPass("PreviewProfiled", fb, node.draw<Preview>(branchB, 3u, 1u, 0u, 0u));
            auto combined = node.createBuffer<SampleBuffer>("ProfiledCombined", count);
            node.computePass("CombineProfiled",
                node.dispatchThreads<Add>(heavyOut, branchB, combined, count, count, 1u, 1u));
            return combined;
        }
    };

    /// Exports a mixed compute+raster graph parameterized by ALU loop iterations for timestamp feedback verification.
    [[Export]] auto buildProfiledGraph(IN uint iterations)
    {
        TaskGraph graph;
        Input input;
        input.count = 64u;
        ProfiledGraphNode profiled;
        profiled.iterations = iterations;
        auto values = graph.add(generate, input);
        auto uploaded = graph.add(Upload{}, values);
        auto out = graph.add(profiled, uploaded);
        auto copied = graph.add(ReadbackNode<float>{}, out);
        return graph.add(sum, copied);
    }

    /// Exports a child GPU subgraph that generates and uploads a GPU buffer from a single owned Input parameter.
    [[Export]] auto buildNestedUploadSubgraph(IN Input input)
    {
        TaskGraph graph;
        auto source = graph.add(generate, input);
        return graph.add(Upload{}, source);
    }

    /// Executes an explicit TaskGraph& child GPU subgraph that filters a parent-promoted GPU buffer.
    class NestedFilterSubgraph
    {
    public:
        Task<SampleBuffer> operator()(TaskGraph &sub, IN SampleBuffer input, uint count, float scale, float bias) const
        {
            Filter filter;
            filter.elementCount = count;
            filter.scale = scale;
            filter.bias = bias;
            return sub.add(filter, input);
        }
    };

    /// Invokes both an [[Export]] GPU subgraph and an explicit TaskGraph& GPU subgraph inside a parent GPU TaskGraph.
    [[Export]] auto buildParentNestedGpuGraph(IN Input input)
    {
        TaskGraph graph;
        auto uploaded = graph.add(buildNestedUploadSubgraph, input);
        auto filtered = graph.add(NestedFilterSubgraph{}, uploaded, input.count, input.scale, input.bias);
        auto copied = graph.add(ReadbackNode<float>{}, filtered);
        return graph.add(sum, copied);
    }

    /// Generic user-defined class template wrapping a value or exported GPU allocation handle.
    template <class T>
    struct ResourceBox
    {
        T payload;
        uint count = 0u;
    };

    /// Wraps an allocated GPU buffer inside a generic class template for ownership-transfer verification.
    class BoxedUploadNode final : public IRenderNode<eastl::vector<float>, ResourceBox<SampleBuffer>>
    {
    public:
        /// Allocates and populates a SampleBuffer, returning it inside ResourceBox<SampleBuffer>.
        ResourceBox<SampleBuffer> build(RenderNode &node, IN eastl::vector<float> values) const
        {
            uint count = uint(values.size());
            auto buf = node.createBuffer<SampleBuffer>("BoxedExportBuffer", count);
            node.writeBuffer(SampleRange(buf, 0u, count * sizeof(float)), values);
            ResourceBox<SampleBuffer> boxed;
            boxed.payload = buf;
            boxed.count = count;
            return boxed;
        }
    };

    /// Exports a generic class template containing a graph-created GPU buffer allocation.
    [[Export]] auto buildTemplatedBoxExport(IN Input input)
    {
        TaskGraph graph;
        auto values = graph.add(generate, input);
        return graph.add(BoxedUploadNode{}, values);
    }

    /// Tracks how many times a texture extent expression is evaluated within a render node.
    struct ExtentEvalCounter
    {
        uint calls = 0u;

        /// Advances the invocation counter once and returns a 2D texture extent.
        uint2 next2D()
        {
            calls += 1u;
            return uint2(calls * 2u, calls * 4u);
        }
    };

    /// Verifies 2D createTexture evaluates its extent argument expression exactly once.
    class SingleEvalTextureExtentNode final : public IRenderNode<uint, uint>
    {
    public:
        /// Allocates a 2D PreviewTexture using a stateful extent expression and returns the observed call count.
        uint build(RenderNode &node, uint seed) const
        {
            ExtentEvalCounter counter{seed};
            auto tex = node.createTexture<PreviewTexture>("SingleEvalTex", counter.next2D());
            (void)tex;
            return counter.calls;
        }
    };

    /// Exports single-evaluation verification for 2D createTexture extent lowering.
    [[Export]] auto buildSingleEvalTextureExtentGraph(uint seed)
    {
        TaskGraph graph;
        return graph.add(SingleEvalTextureExtentNode{}, seed);
    }

    /// Carries a borrowed external GPU buffer into an exported graph entry submitted from DSL host code.
    struct BorrowedGpuSubmitInput
    {
        SampleBuffer source;
    };

    /// Reads back a borrowed GPU buffer passed as a root graph entry input.
    [[Export]] auto buildBorrowedBufferReadbackEntry(IN BorrowedGpuSubmitInput input)
    {
        TaskGraph graph;
        auto copied = graph.add(ReadbackNode<float>{}, SampleRange(input.source));
        return graph.add(sum, copied);
    }

    /// Submits an exported graph taking a GPU buffer handle directly from a DSL host function.
    float submitBorrowedBufferInDsl(DeviceImpl &device, BorrowedGpuSubmitInput input)
    {
        TaskRuntime runtime(device);
        auto execution = runtime.submit(buildBorrowedBufferReadbackEntry, input);
        execution.wait();
        return execution.get();
    }

    /// Packed vertex element stored inside GeometryTaskGraphRenderSet and consumed at [[VertexInput0]].
    struct GpuDrivenVertex
    {
        float4 position [[Attribute0]];
        float4 color [[Attribute1]];
    };

    /// Per-entity instance record controlling visibility, placement, and bindless texture selection.
    struct GpuDrivenInstanceData
    {
        float4 offsetAndScale;
        uint visible;
        uint textureSlot;
        uint onlyDefaultPass;
        uint pad;
    };

    /// Standard five-word indexed indirect draw command written by GPU culling.
    struct GpuDrivenIndexedIndirectCommand
    {
        uint indexCount = 0u;
        uint instanceCount = 0u;
        uint firstIndex = 0u;
        int vertexOffset = 0;
        uint firstInstance = 0u;
    };

    /// Geometry and bindless texture RenderSet updated inside TaskGraph and bound via [[Args0]].
    struct GeometryTaskGraphRenderSet : public IRenderSet
    {
        constructor(
            BufferComponent<GpuDrivenVertex> vertices [[RenderSetVertexBuffer]],
            BufferComponent<uint> indices [[RenderSetIndexBuffer]],
            BufferComponent<GpuDrivenInstanceData> instances,
            (TextureComponent<half4, 8> textures))
        {
        }
    };

    /// Samples an entity's bindless mip-zero tint through an IN RenderSetView<T> and IN Sampler helper boundary.
    inline float4 sampleEntityTint(
        IN RenderSetView<GeometryTaskGraphRenderSet> geometry,
        IN Sampler linearSampler,
        uint entity,
        uint slot)
    {
        Texture2D<half4> tex = geometry->textures->get(entity, slot);
        return float4(tex->sampleLevel(linearSampler, float2(0.5f, 0.5f), 0.0f));
    }

    /// Culls RenderSet entities on GPU and emits default-IB and override-IB indirect command streams.
    class [[LocalWorkGroupSize(64, 1, 1)]] GpuDrivenCullCompute final : public IComputeClass
    {
    public:
        /// Binds GeometryTaskGraphRenderSet view at Args0 alongside indirect command, count, sampler, and texture arguments.
        constructor(
            RenderSetView<GeometryTaskGraphRenderSet> geometry [[Args0]],
            RWStructuredBuffer<GpuDrivenIndexedIndirectCommand> defaultCommands [[Args1]],
            RWStructuredBuffer<GpuDrivenIndexedIndirectCommand> overrideCommands [[Args2]],
            RWStructuredBuffer<uint> drawCount [[Args3]],
            Sampler linearSampler [[Args4]],
            Texture2D<TextureFormat::RGBA8Unorm> maskLayer [[Args5]],
            uint totalCmds [[Args6]])
        {
        }

    private:
        /// Emits indirect draw commands for visible entities whose mask and bindless tint alpha are active.
        void compute(uint3 id [[DispatchThreadID]])
        {
            if (id.x >= totalCmds)
            {
                return;
            }
            uint entity = 0u;
            uint instanceIndex = 0u;
            geometry->getRenderEntityCMDParams(id.x, entity, instanceIndex);
            if (!geometry->checkValid(entity))
            {
                return;
            }
            uint indexCount = 0u;
            uint instanceCount = 0u;
            uint firstIndex = 0u;
            int vertexOffset = 0;
            uint globalInstanceBase = 0u;
            geometry->getRenderEntityInfo(entity, indexCount, instanceCount, firstIndex, vertexOffset, globalInstanceBase);
            (void)instanceCount;
            (void)globalInstanceBase;

            auto inst = geometry->instances->get(entity, instanceIndex);
            float4 mask = float4(maskLayer->sampleLevel(linearSampler, float2(0.5f, 0.5f), 0.0f));
            float4 tint = sampleEntityTint(geometry, linearSampler, entity, inst.textureSlot);
            if (inst.visible == 0u || mask.x <= 0.5f || tint.w <= 0.5f)
            {
                return;
            }
            uint slot = atomicAdd(drawCount[0], 1u);

            GpuDrivenIndexedIndirectCommand defCmd;
            defCmd.indexCount = indexCount;
            defCmd.instanceCount = 1u;
            defCmd.firstIndex = firstIndex;
            defCmd.vertexOffset = vertexOffset;
            defCmd.firstInstance = entity;
            defaultCommands[slot] = defCmd;

            GpuDrivenIndexedIndirectCommand ovrCmd;
            ovrCmd.indexCount = 3u;
            ovrCmd.instanceCount = 1u;
            ovrCmd.firstIndex = 0u;
            ovrCmd.vertexOffset = vertexOffset;
            ovrCmd.firstInstance = entity;
            overrideCommands[slot] = ovrCmd;
        }
    };

    /// Populates indirect workgroup arguments and records an indirect-dispatch verification marker.
    class [[LocalWorkGroupSize(1, 1, 1)]] GpuDrivenIndirectDispatchCompute final : public IComputeClass
    {
    public:
        /// Captures drawCount, indirect workgroup buffer, verification output, and execution phase mode.
        constructor(
            RWStructuredBuffer<uint> drawCount [[Args0]],
            RWStructuredBuffer<uint4> dispatchArgs [[Args1]],
            RWStructuredBuffer<uint> verifiedMarker [[Args2]],
            uint mode [[Args3]])
        {
        }

    private:
        /// Writes a single-workgroup indirect command in mode 0 and records drawCount * 10 + 7 in mode 1.
        void compute(uint3 id [[DispatchThreadID]])
        {
            if (id.x != 0u)
            {
                return;
            }
            if (mode == 0u)
            {
                dispatchArgs[0] = uint4(1u, 1u, 1u, 0u);
            }
            else
            {
                verifiedMarker[0] = drawCount[0] * 10u + 7u;
            }
        }
    };

    /// Interpolants shared by the mesh-input and procedural RenderSet raster shaders.
    struct GpuDrivenVaryings
    {
        float4 position [[Position]];
        float4 color [[Attribute0]];
    };

    /// Single RGBA8Unorm color target used by the GPU-driven RenderSet verification pass.
    struct GpuDrivenFrameBuffer final : public IFrameBuffer
    {
        ColorAttachment<TextureFormat::RGBA8Unorm> color;
    };

    /// Raster shader with [[VertexInput0]] that exercises explicit RenderSetView vertex buffer binding.
    class GpuDrivenMeshShader final : public IRenderClass
    {
    public:
        /// Captures the RenderSetView, sampler, clip-space column offset, and pass selector.
        constructor(
            RenderSetView<GeometryTaskGraphRenderSet> geometry [[Args0]],
            Sampler linearSampler [[Args1]],
            float2 clipOffset [[Args2]],
            uint passIndex [[Args3]])
        {
        }

    private:
        /// Transforms the hardware-fetched vertex and modulates its color by the entity's bindless texture.
        GpuDrivenVaryings vertex(GpuDrivenVertex in [[VertexInput0]], uint entity [[InstanceID]])
        {
            GpuDrivenVaryings out;
            auto inst = geometry->instances->get(entity, 0u);
            if (passIndex != 0u && inst.onlyDefaultPass != 0u)
            {
                out.position = float4(4.0f, 4.0f, 0.5f, 1.0f);
                out.color = float4(0.0f, 0.0f, 0.0f, 0.0f);
                return out;
            }
            float4 tint = sampleEntityTint(geometry, linearSampler, entity, inst.textureSlot);
            float2 pos = in.position.xy * inst.offsetAndScale.zw + inst.offsetAndScale.xy + clipOffset;
            out.position = float4(pos.x, pos.y, 0.5f, 1.0f);
            out.color = in.color * tint;
            return out;
        }

        /// Writes modulated vertex color to the RGBA8Unorm attachment.
        GpuDrivenFrameBuffer fragment(GpuDrivenVaryings in)
        {
            GpuDrivenFrameBuffer fb;
            fb.color = half4(in.color);
            return fb;
        }
    };

    /// Procedural raster shader without [[VertexInput0]] that pulls vertices manually from RenderSetView storage.
    class GpuDrivenProceduralShader final : public IRenderClass
    {
    public:
        /// Captures the RenderSetView, sampler, and clip-space column offset without requiring a bound vertex buffer.
        constructor(
            RenderSetView<GeometryTaskGraphRenderSet> geometry [[Args0]],
            Sampler linearSampler [[Args1]],
            float2 clipOffset [[Args2]])
        {
        }

    private:
        /// Fetches vertex attributes directly from geometry->vertices using [[VertexID]] and swizzles Red to Blue.
        GpuDrivenVaryings vertex(uint vertexId [[VertexID]], uint entity [[InstanceID]])
        {
            GpuDrivenVaryings out;
            auto inst = geometry->instances->get(entity, 0u);
            if (inst.onlyDefaultPass != 0u)
            {
                out.position = float4(4.0f, 4.0f, 0.5f, 1.0f);
                out.color = float4(0.0f, 0.0f, 0.0f, 0.0f);
                return out;
            }
            GpuDrivenVertex pulled = geometry->vertices->getRaw(vertexId);
            float4 tint = sampleEntityTint(geometry, linearSampler, entity, inst.textureSlot);
            float2 pos = pulled.position.xy * inst.offsetAndScale.zw + inst.offsetAndScale.xy + clipOffset;
            out.position = float4(pos.x, pos.y, 0.5f, 1.0f);
            out.color = float4(pulled.color.z, pulled.color.y, pulled.color.x, pulled.color.w) * tint;
            return out;
        }

        /// Writes procedurally pulled and tinted color to the RGBA8Unorm attachment.
        GpuDrivenFrameBuffer fragment(GpuDrivenVaryings in)
        {
            GpuDrivenFrameBuffer fb;
            fb.color = half4(in.color);
            return fb;
        }
    };

    using GpuDrivenCmdBuffer = Buffer<GpuDrivenIndexedIndirectCommand, BufferUsage<Storage, Indirect>>;
    using GpuDrivenUintBuffer = Buffer<uint, BufferUsage<Storage, Indirect, CopyDst, CopySrc>>;
    using GpuDrivenDispatchBuffer = Buffer<uint4, BufferUsage<Storage, Indirect>>;
    using GpuDrivenIndexBuffer = Buffer<uint, BufferUsage<Index, CopyDst>>;
    using GpuDrivenColorTexture = Texture<TextureFormat::RGBA8Unorm,
        TextureUsage<RenderAttachment, TextureBinding, CopySrc, CopyDst>, TextureDimension::e2D>;

    /// Bundles the GPU outputs produced by GpuDrivenPipelineNode for downstream readback tasks.
    struct GpuDrivenNodeOutputs
    {
        GpuDrivenUintBuffer drawCount;
        GpuDrivenUintBuffer verifiedMarker;
        GpuDrivenColorTexture renderedTarget;
    };

    /// Carries a live RenderSet and borrowed sampler into the exported GPU-driven TaskGraph entry.
    struct GpuDrivenGraphInput
    {
        RenderSet<GeometryTaskGraphRenderSet> renderSet;
        Sampler linearSampler;
    };

    /// Aggregates CPU-readback counts, indirect-dispatch marker, and rendered RGBA8 pixels.
    struct GpuDrivenGraphResult
    {
        uint visibleDrawCount = 0u;
        uint indirectDispatchMarker = 0u;
        eastl::vector<uint8_t> pixels;
    };

    /// Executes GPU culling, indirect compute dispatch, multi-mip/array texture views, and all three RenderSet draw modes.
    class GpuDrivenPipelineNode final : public IRenderNode<RenderSetView<GeometryTaskGraphRenderSet>, GpuDrivenNodeOutputs>
    {
    public:
        Sampler linearSampler;

        /// Records culling, indirect compute, and default-IB / override-IB / procedural-pull indirect draws.
        GpuDrivenNodeOutputs build(RenderNode &node, IN RenderSetView<GeometryTaskGraphRenderSet> geometry) const
        {
            uint totalCmds = uint(geometry.getCMDParamsCount());
            int maxEntities = geometry.getMaxEntityCount();
            uint capacity = totalCmds > 0u ? totalCmds : uint(maxEntities > 0 ? maxEntities : 1);

            auto defaultCommands = node.createBuffer<GpuDrivenCmdBuffer>("GpuDrivenDefaultCmds", capacity);
            auto overrideCommands = node.createBuffer<GpuDrivenCmdBuffer>("GpuDrivenOverrideCmds", capacity);
            auto drawCount = node.createBuffer<GpuDrivenUintBuffer>("GpuDrivenDrawCount", 1u);
            auto verifiedMarker = node.createBuffer<GpuDrivenUintBuffer>("GpuDrivenVerifiedMarker", 1u);
            auto dispatchArgs = node.createBuffer<GpuDrivenDispatchBuffer>("GpuDrivenDispatchArgs", 1u);
            auto overrideIndices = node.createBuffer<GpuDrivenIndexBuffer>("GpuDrivenOverrideIndices", 3u);

            node.writeBuffer(drawCount, 0u);
            node.writeBuffer(verifiedMarker, 0u);
            eastl::vector<uint> greenTriangleIndices = {3u, 4u, 5u};
            node.writeBuffer(overrideIndices, greenTriangleIndices);

            auto maskArray = node.createTexture<GpuDrivenColorTexture>("GpuDrivenMaskArray", uint2(2u, 2u), 2u, 2u);
            eastl::vector<uint> activeMaskTexels(4u, 0xFFFFFFFFu);
            node.writeTexture(maskArray, activeMaskTexels, 0u, 0u);
            node.copyTexture(maskArray, 0u, 0u, maskArray, 0u, 1u);
            auto maskLayerView = node.view(maskArray, 0u, 1u, 1u, 1u);

            if (totalCmds > 0u)
            {
                node.computePass("GpuDrivenCull",
                    node.dispatchThreads<GpuDrivenCullCompute>(
                        geometry, defaultCommands, overrideCommands, drawCount, linearSampler, maskLayerView, totalCmds,
                        totalCmds, 1u, 1u));
            }
            node.computePass("GpuDrivenBuildIndirectDispatch",
                node.dispatchThreads<GpuDrivenIndirectDispatchCompute>(
                    drawCount, dispatchArgs, verifiedMarker, 0u, 1u, 1u, 1u));
            node.computePass("GpuDrivenRunIndirectDispatch",
                node.dispatchWorkgroupsIndirect<GpuDrivenIndirectDispatchCompute>(
                    drawCount, dispatchArgs, verifiedMarker, 1u, dispatchArgs));

            auto colorTarget = node.createTexture<GpuDrivenColorTexture>("GpuDrivenColorTarget", uint2(4u, 1u), 2u, 1u);
            TextureViewDescriptor mipZeroDesc;
            mipZeroDesc.label = "GpuDrivenColorTargetMip0";
            mipZeroDesc.baseMipLevel = 0u;
            mipZeroDesc.mipLevelCount = 1u;
            mipZeroDesc.baseArrayLayer = 0u;
            mipZeroDesc.arrayLayerCount = 1u;

            GpuDrivenFrameBuffer fb;
            fb.color = node.view(colorTarget, mipZeroDesc);
            fb.color.loadOp = LoadOp::Clear;
            fb.color.storeOp = StoreOp::Store;
            node.renderPass("GpuDrivenDrawAllModes", fb,
                node.setVertexBuffer(geometry.vertexBuffer(), 0u),
                node.drawIndexedIndirectCount<GpuDrivenMeshShader>(
                    geometry, linearSampler, float2(-0.75f, 0.0f), 0u,
                    geometry.indexBuffer(), geometry.indexFormat(), defaultCommands, drawCount, capacity),
                node.drawIndexedIndirectCount<GpuDrivenMeshShader>(
                    geometry, linearSampler, float2(-0.25f, 0.0f), 1u,
                    overrideIndices, IndexFormat::Uint32, overrideCommands, drawCount, capacity, 0u),
                node.drawIndexedIndirectCount<GpuDrivenProceduralShader>(
                    geometry, linearSampler, float2(0.25f, 0.0f),
                    geometry.indexBuffer(), geometry.indexFormat(), defaultCommands, drawCount, capacity));

            auto resolvedOutput = node.createTexture<GpuDrivenColorTexture>("GpuDrivenResolvedOutput", uint2(4u, 1u), 1u, 1u);
            node.copyTexture(colorTarget, 0u, 0u, resolvedOutput, 0u, 0u);

            GpuDrivenNodeOutputs outputs;
            outputs.drawCount = drawCount;
            outputs.verifiedMarker = verifiedMarker;
            outputs.renderedTarget = resolvedOutput;
            return outputs;
        }
    };

    /// Packages readback buffers and pixels into one owned GpuDrivenGraphResult.
    inline GpuDrivenGraphResult summarizeGpuDrivenOutputs(
        IN eastl::vector<uint> drawCounts,
        IN eastl::vector<uint> markers,
        IN eastl::vector<uint8_t> pixels)
    {
        GpuDrivenGraphResult summary;
        if (!drawCounts.empty())
        {
            summary.visibleDrawCount = drawCounts[0];
        }
        if (!markers.empty())
        {
            summary.indirectDispatchMarker = markers[0];
        }
        summary.pixels = pixels;
        return summary;
    }

    /// Updates GeometryTaskGraphRenderSet via standard compute/blit passes and emits its RenderSetView.
    class PrepareGeometryTaskGraphSetNode final
        : public IRenderNode<RenderSet<GeometryTaskGraphRenderSet>, RenderSetView<GeometryTaskGraphRenderSet>>
    {
    public:
        RenderSetView<GeometryTaskGraphRenderSet> build(RenderNode &node, IN RenderSet<GeometryTaskGraphRenderSet> renderSet) const
        {
            auto update = renderSet->prepareUpdate();
            node.computePass("RenderSetUpdate", update.computeTasks);
            node.blitPass("RenderSetTextureUpload", update.blitTasks);
            return update.view;
        }
    };

    /// Updates a RenderSet in-graph and runs the GPU-driven culling, indirect compute, and indirect raster pipeline.
    [[Export]] auto buildGpuDrivenRenderSetGraph(IN GpuDrivenGraphInput input)
    {
        TaskGraph graph;
        auto geometry = graph.add(PrepareGeometryTaskGraphSetNode{}, input.renderSet);
        GpuDrivenPipelineNode pipeline;
        pipeline.linearSampler = input.linearSampler;
        auto outputs = graph.add(pipeline, geometry);
        auto countReadback = graph.add(ReadbackNode<uint>{}, outputs.drawCount);
        auto markerReadback = graph.add(ReadbackNode<uint>{}, outputs.verifiedMarker);
        auto pixelReadback = graph.add(ReadbackTextureNode<uint8_t>{}, outputs.renderedTarget);
        return graph.add(summarizeGpuDrivenOutputs, countReadback, markerReadback, pixelReadback);
    }

    /// Carries an already-captured RenderSetView snapshot and sampler into an exported TaskGraph entry.
    struct GpuDrivenViewInput
    {
        RenderSetView<GeometryTaskGraphRenderSet> view;
        Sampler linearSampler;
    };

    /// Forwards a borrowed RenderSetView through a nested TaskGraph subgraph into GpuDrivenPipelineNode.
    inline auto runGpuDrivenViewSubgraph(
        TaskGraph &sub,
        IN RenderSetView<GeometryTaskGraphRenderSet> view,
        IN Sampler linearSampler)
    {
        GpuDrivenPipelineNode pipeline;
        pipeline.linearSampler = linearSampler;
        return sub.add(pipeline, view);
    }

    /// Executes the GPU-driven pipeline against a retained RenderSetView snapshot across nested subgraphs.
    [[Export]] auto buildGpuDrivenFromViewGraph(IN GpuDrivenViewInput input)
    {
        TaskGraph graph;
        auto outputs = graph.add(runGpuDrivenViewSubgraph, input.view, input.linearSampler);
        auto countReadback = graph.add(ReadbackNode<uint>{}, outputs.drawCount);
        auto markerReadback = graph.add(ReadbackNode<uint>{}, outputs.verifiedMarker);
        auto pixelReadback = graph.add(ReadbackTextureNode<uint8_t>{}, outputs.renderedTarget);
        return graph.add(summarizeGpuDrivenOutputs, countReadback, markerReadback, pixelReadback);
    }

    /// Declares a RenderSet with sparse optional BufferComponent and distinct/unaligned multi-mip TextureComponents.
    struct SparseAndMipRenderSet : public IRenderSet
    {
        /// Declares vertex, index, optional payload, two-mip RGBA8, and unaligned R8Unorm components.
        constructor(
            BufferComponent<float4> vertices [[RenderSetVertexBuffer]],
            BufferComponent<uint> indices [[RenderSetIndexBuffer]],
            BufferComponent<uint> optionalPayload,
            (TextureComponent<half4, 8> colorMips),
            (TextureComponent<half4, 8> unalignedR8Mips))
        {
        }
    };

    /// Samples a non-argument Texture2D directly at an explicit mip level through a specialized helper.
    inline float4 sampleDirectMipLevel(IN Texture2D<half4> tex, IN Sampler mipSampler, float lod)
    {
        return float4(tex->sampleLevel(mipSampler, float2(0.5f, 0.5f), lod));
    }

    /// Verifies sparse component checkValid, overlapping buffer updates, distinct mips, unaligned mips, and single-layer copies.
    class [[LocalWorkGroupSize(1, 1, 1)]] SparseMipVerifyCompute final : public IComputeClass
    {
    public:
        /// Binds SparseAndMipRenderSet alongside four single-layer 2D views, a mip-enabled sampler, and output words.
        constructor(
            RenderSetView<SparseAndMipRenderSet> geometry [[Args0]],
            Sampler mipSampler [[Args1]],
            Texture2D<TextureFormat::RGBA8Unorm> layer0 [[Args2]],
            Texture2D<TextureFormat::RGBA8Unorm> layer1 [[Args3]],
            Texture2D<TextureFormat::RGBA8Unorm> layer2 [[Args4]],
            Texture2D<TextureFormat::RGBA8Unorm> layer3 [[Args5]],
            RWStructuredBuffer<uint> outWords [[Args6]])
        {
        }

    private:
        /// Records 14 diagnostic words covering P1-6, P1-7, P1-9, P2-1, and P2-8.
        void compute()
        {
            outWords[0] = geometry->optionalPayload->checkValid(0u) ? 1u : 0u;
            outWords[1] = geometry->optionalPayload->checkValid(1u) ? 1u : 0u;
            outWords[2] = geometry->vertices->checkValid(1u) ? 1u : 0u;

            outWords[3] = geometry->optionalPayload->get(0u, 0u);
            outWords[4] = geometry->optionalPayload->get(0u, 1u);
            outWords[5] = geometry->optionalPayload->get(0u, 2u);
            outWords[6] = geometry->optionalPayload->get(0u, 3u);

            float4 mip0Color = sampleDirectMipLevel(geometry->colorMips->get(0u, 0u), mipSampler, 0.0f);
            float4 mip1Color = sampleDirectMipLevel(geometry->colorMips->get(0u, 0u), mipSampler, 1.0f);
            outWords[7] = uint(mip0Color.x * 255.0f + 0.5f);
            outWords[8] = uint(mip1Color.y * 255.0f + 0.5f);

            float4 r8Mip0 = sampleDirectMipLevel(geometry->unalignedR8Mips->get(0u, 0u), mipSampler, 0.0f);
            float4 r8Mip1 = sampleDirectMipLevel(geometry->unalignedR8Mips->get(0u, 0u), mipSampler, 1.0f);
            outWords[9] = uint(r8Mip0.x * 255.0f + 0.5f);
            outWords[10] = uint(r8Mip1.x * 255.0f + 0.5f);

            float4 c0 = float4(layer0->sampleLevel(mipSampler, float2(0.5f, 0.5f), 0.0f));
            float4 c1 = float4(layer1->sampleLevel(mipSampler, float2(0.5f, 0.5f), 0.0f));
            float4 c2 = float4(layer2->sampleLevel(mipSampler, float2(0.5f, 0.5f), 0.0f));
            float4 c3 = float4(layer3->sampleLevel(mipSampler, float2(0.5f, 0.5f), 0.0f));
            outWords[11] = uint(c0.x * 255.0f + 0.5f) + (uint(c1.x * 255.0f + 0.5f) << 8u);
            outWords[12] = uint(c2.x * 255.0f + 0.5f);
            outWords[13] = uint(c3.x * 255.0f + 0.5f);
        }
    };

    /// Carries SparseAndMipRenderSet and a mip-enabled sampler into the exported verification graph.
    struct SparseMipGraphInput
    {
        RenderSet<SparseAndMipRenderSet> renderSet;
        Sampler mipSampler;
    };

    /// Runs single-layer 2D array copyTexture and SparseMipVerifyCompute inside one RenderNode.
    class SparseMipVerifyNode final : public IRenderNode<RenderSetView<SparseAndMipRenderSet>, GpuDrivenUintBuffer>
    {
    public:
        Sampler mipSampler;

        /// Populates four array layers, copies layer 1 to layer 2 without touching layer 3, and dispatches verification.
        GpuDrivenUintBuffer build(RenderNode &node, IN RenderSetView<SparseAndMipRenderSet> geometry) const
        {
            auto outWords = node.createBuffer<GpuDrivenUintBuffer>("SparseMipOutWords", 14u);
            auto arrayTex = node.createTexture<GpuDrivenColorTexture>("FourLayerCopyArray", uint2(2u, 2u), 1u, 4u);

            eastl::vector<uint> p0(4u, 0xFF00000Bu);
            eastl::vector<uint> p1(4u, 0xFF000016u);
            eastl::vector<uint> p2(4u, 0xFF000021u);
            eastl::vector<uint> p3(4u, 0xFF00002Cu);
            node.writeTexture(arrayTex, p0, 0u, 0u);
            node.writeTexture(arrayTex, p1, 0u, 1u);
            node.writeTexture(arrayTex, p2, 0u, 2u);
            node.writeTexture(arrayTex, p3, 0u, 3u);

            node.copyTexture(arrayTex, 0u, 1u, arrayTex, 0u, 2u);

            auto v0 = node.view(arrayTex, 0u, 1u, 0u, 1u);
            auto v1 = node.view(arrayTex, 0u, 1u, 1u, 1u);
            auto v2 = node.view(arrayTex, 0u, 1u, 2u, 1u);
            auto v3 = node.view(arrayTex, 0u, 1u, 3u, 1u);

            node.computePass("VerifySparseMipAndLayerCopy",
                node.dispatchThreads<SparseMipVerifyCompute>(
                    geometry, mipSampler, v0, v1, v2, v3, outWords, 1u, 1u, 1u));
            return outWords;
        }
    };

    /// Identity helper returning the readback uint vector as the final graph result.
    inline eastl::vector<uint> returnObservedWords(IN eastl::vector<uint> words)
    {
        return words;
    }

    /// Updates SparseAndMipRenderSet via standard compute/blit passes and emits its RenderSetView.
    class PrepareSparseAndMipSetNode final
        : public IRenderNode<RenderSet<SparseAndMipRenderSet>, RenderSetView<SparseAndMipRenderSet>>
    {
    public:
        RenderSetView<SparseAndMipRenderSet> build(RenderNode &node, IN RenderSet<SparseAndMipRenderSet> renderSet) const
        {
            auto update = renderSet->prepareUpdate();
            node.computePass("RenderSetUpdate", update.computeTasks);
            node.blitPass("RenderSetTextureUpload", update.blitTasks);
            return update.view;
        }
    };

    /// Updates SparseAndMipRenderSet in-graph and reads back all 14 verification words.
    [[Export]] auto buildSparseMipRenderSetGraph(IN SparseMipGraphInput input)
    {
        TaskGraph graph;
        auto geometry = graph.add(PrepareSparseAndMipSetNode{}, input.renderSet);
        SparseMipVerifyNode verifyNode;
        verifyNode.mipSampler = input.mipSampler;
        auto outWords = graph.add(verifyNode, geometry);
        auto readback = graph.add(ReadbackNode<uint>{}, outWords);
        return graph.add(returnObservedWords, readback);
    }

    /// Reproduces Round-2 Astra #3: two helper calls with distinct texture slots plus local alias dynamic-slot mutation.
    class [[LocalWorkGroupSize(1, 1, 1)]] AstraR2TextureSelectCompute final : public IComputeClass
    {
    public:
        /// Binds SparseAndMipRenderSet, a sampler, and a 6-word output buffer.
        constructor(
            RenderSetView<SparseAndMipRenderSet> geometry [[Args0]],
            Sampler mipSampler [[Args1]],
            RWStructuredBuffer<uint> outWords [[Args2]])
        {
        }

    private:
        /// Samples slot 0 and slot 1 through sampleDirectMipLevel and checks local alias slot freezing.
        void compute()
        {
            float4 slot0Mip0 = sampleDirectMipLevel(geometry->colorMips->get(0u, 0u), mipSampler, 0.0f);
            float4 slot1Mip0 = sampleDirectMipLevel(geometry->colorMips->get(0u, 1u), mipSampler, 0.0f);
            outWords[0] = uint(slot0Mip0.x * 255.0f + 0.5f);
            outWords[1] = uint(slot1Mip0.z * 255.0f + 0.5f);

            uint dynamicSlot = 0u;
            auto aliasedTex = geometry->colorMips->get(0u, dynamicSlot);
            dynamicSlot = 1u;
            float4 aliasedColor = float4(aliasedTex->sampleLevel(mipSampler, float2(0.5f, 0.5f), 0.0f));
            float4 aliasedHelperColor = sampleDirectMipLevel(aliasedTex, mipSampler, 0.0f);
            outWords[2] = uint(aliasedColor.x * 255.0f + 0.5f);
            outWords[3] = uint(aliasedColor.z * 255.0f + 0.5f);
            outWords[4] = uint(aliasedHelperColor.x * 255.0f + 0.5f);
            outWords[5] = uint(aliasedHelperColor.z * 255.0f + 0.5f);
        }
    };

    /// Dispatches AstraR2TextureSelectCompute into a 6-word output buffer.
    class AstraR2TextureSelectNode final : public IRenderNode<RenderSetView<SparseAndMipRenderSet>, GpuDrivenUintBuffer>
    {
    public:
        Sampler mipSampler;

        /// Allocates a 6-word output buffer and dispatches AstraR2TextureSelectCompute.
        GpuDrivenUintBuffer build(RenderNode &node, IN RenderSetView<SparseAndMipRenderSet> geometry) const
        {
            auto outWords = node.createBuffer<GpuDrivenUintBuffer>("AstraR2TextureSelectOut", 6u);
            node.computePass("VerifyRenderSetTextureHelperSpecialization",
                node.dispatchThreads<AstraR2TextureSelectCompute>(geometry, mipSampler, outWords, 1u, 1u, 1u));
            return outWords;
        }
    };

    /// Updates SparseAndMipRenderSet in-graph and reads back the 4 texture-selection verification words.
    [[Export]] auto buildAstraR2TextureSelectGraph(IN SparseMipGraphInput input)
    {
        TaskGraph graph;
        auto geometry = graph.add(PrepareSparseAndMipSetNode{}, input.renderSet);
        AstraR2TextureSelectNode verifyNode;
        verifyNode.mipSampler = input.mipSampler;
        auto outWords = graph.add(verifyNode, geometry);
        auto readback = graph.add(ReadbackNode<uint>{}, outWords);
        return graph.add(returnObservedWords, readback);
    }

    /// High-capacity 4096-texture RenderSet verifying P0-1 O(1) bindless handle-buffer ABI on Metal and Vulkan.
    struct LargeBindless4096RenderSet : public IRenderSet
    {
        constructor(
            BufferComponent<float4> vertices [[RenderSetVertexBuffer]],
            BufferComponent<uint> indices [[RenderSetIndexBuffer]],
            (TextureComponent<half4, 4096> textures))
        {
        }
    };

    /// Packs an RGBA float4 color into 0xAABBGGRR bytes for exact CPU readback checks.
    inline uint packBindlessColor(IN float4 c)
    {
        uint r = uint(clamp(c.x, 0.0f, 1.0f) * 255.0f + 0.5f);
        uint g = uint(clamp(c.y, 0.0f, 1.0f) * 255.0f + 0.5f);
        uint b = uint(clamp(c.z, 0.0f, 1.0f) * 255.0f + 0.5f);
        uint a = uint(clamp(c.w, 0.0f, 1.0f) * 255.0f + 0.5f);
        return r | (g << 8u) | (b << 16u) | (a << 24u);
    }

    /// Samples low, mid, high, and fallback (4096) slots from a 4096-capacity TextureComponent in O(1) Args space.
    class [[LocalWorkGroupSize(1, 1, 1)]] LargeBindless4096SampleCompute final : public IComputeClass
    {
    public:
        /// Binds LargeBindless4096RenderSet view, sampler, output buffer, and target entity indices.
        constructor(
            RenderSetView<LargeBindless4096RenderSet> scene [[Args0]],
            Sampler linearSampler [[Args1]],
            RWStructuredBuffer<uint> outWords [[Args2]],
            uint entity0 [[Args3]],
            uint entity1 [[Args4]],
            uint entity2 [[Args5]],
            uint invalidEntity [[Args6]],
            uint spinIterations [[Args7]])
        {
        }

    private:
        /// Executes optional spin work (for overlapping frames-in-flight testing) and reads vertex + bindless textures.
        void compute()
        {
            float accum = 0.0f;
            for (uint i = 0u; i < spinIterations; ++i)
            {
                accum = accum * 0.9999f + float(i & 7u) * 0.0001f;
            }
            float tinyOffset = accum * 0.0f;
            float4 c0 = float4(scene->textures->get(entity0, 0u)->sampleLevel(linearSampler, float2(0.5f + tinyOffset, 0.5f), 0.0f));
            float4 c1 = float4(scene->textures->get(entity1, 0u)->sampleLevel(linearSampler, float2(0.5f, 0.5f), 0.0f));
            float4 c2 = float4(scene->textures->get(entity2, 0u)->sampleLevel(linearSampler, float2(0.5f, 0.5f), 0.0f));
            float4 cFallback = float4(scene->textures->get(invalidEntity, 0u)->sampleLevel(linearSampler, float2(0.5f, 0.5f), 0.0f));
            float4 v0 = scene->vertices->get(entity0, 0u);
            outWords[0] = packBindlessColor(c0);
            outWords[1] = packBindlessColor(c1);
            outWords[2] = packBindlessColor(c2);
            outWords[3] = packBindlessColor(cFallback);
            outWords[4] = uint(v0.x + 0.5f + tinyOffset);
        }
    };

    /// Carries LargeBindless4096RenderSet sampling parameters into the exported benchmark graph entry.
    struct LargeBindless4096GraphInput
    {
        RenderSet<LargeBindless4096RenderSet> renderSet;
        Sampler linearSampler;
        uint entity0 = 0u;
        uint entity1 = 0u;
        uint entity2 = 0u;
        uint invalidEntity = 9999u;
        uint spinIterations = 0u;
    };

    /// Dispatches LargeBindless4096SampleCompute against a LargeBindless4096RenderSet view.
    class LargeBindless4096Node final : public IRenderNode<RenderSetView<LargeBindless4096RenderSet>, GpuDrivenUintBuffer>
    {
    public:
        Sampler linearSampler;
        uint entity0 = 0u;
        uint entity1 = 0u;
        uint entity2 = 0u;
        uint invalidEntity = 9999u;
        uint spinIterations = 0u;

        /// Allocates a 5-word output buffer and dispatches LargeBindless4096SampleCompute.
        GpuDrivenUintBuffer build(RenderNode &node, IN RenderSetView<LargeBindless4096RenderSet> scene) const
        {
            auto outWords = node.createBuffer<GpuDrivenUintBuffer>("LargeBindless4096Out", 5u);
            node.computePass("VerifyLargeBindless4096",
                node.dispatchThreads<LargeBindless4096SampleCompute>(
                    scene, linearSampler, outWords, entity0, entity1, entity2, invalidEntity, spinIterations, 1u, 1u, 1u));
            return outWords;
        }
    };

    /// Updates LargeBindless4096RenderSet via standard compute/blit passes and emits its RenderSetView.
    class PrepareLargeBindless4096SetNode final
        : public IRenderNode<RenderSet<LargeBindless4096RenderSet>, RenderSetView<LargeBindless4096RenderSet>>
    {
    public:
        RenderSetView<LargeBindless4096RenderSet> build(RenderNode &node, IN RenderSet<LargeBindless4096RenderSet> renderSet) const
        {
            auto update = renderSet->prepareUpdate();
            node.computePass("RenderSetUpdate", update.computeTasks);
            node.blitPass("RenderSetTextureUpload", update.blitTasks);
            return update.view;
        }
    };

    /// Updates LargeBindless4096RenderSet in-graph and reads back 5 verification words.
    [[Export]] auto buildLargeBindless4096Graph(IN LargeBindless4096GraphInput input)
    {
        TaskGraph graph;
        auto scene = graph.add(PrepareLargeBindless4096SetNode{}, input.renderSet);
        LargeBindless4096Node sampleNode;
        sampleNode.linearSampler = input.linearSampler;
        sampleNode.entity0 = input.entity0;
        sampleNode.entity1 = input.entity1;
        sampleNode.entity2 = input.entity2;
        sampleNode.invalidEntity = input.invalidEntity;
        sampleNode.spinIterations = input.spinIterations;
        auto outWords = graph.add(sampleNode, scene);
        auto readback = graph.add(ReadbackNode<uint>{}, outWords);
        return graph.add(returnObservedWords, readback);
    }

}
