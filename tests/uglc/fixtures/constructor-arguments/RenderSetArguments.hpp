#pragma once

#include "UGL.h"
#include <EASTL/vector.h>
#include <cstdint>

using namespace UGL;

/// Describes a 20-byte indexed indirect draw command written by GPU culling.
struct RenderSetArgsIndexedIndirectCommand
{
    uint indexCount = 0u;
    uint instanceCount = 0u;
    uint firstIndex = 0u;
    int baseVertex = 0;
    uint firstInstance = 0u;
};

/// Describes the per-vertex position input consumed by vertex-buffer rasterization.
struct RenderSetArgsVertexInput
{
    float4 position [[Attribute0]];
};

/// Describes the interpolated color payload passed from vertex to fragment stage.
struct RenderSetArgsVaryings
{
    float4 position [[Position]];
    float4 color [[Attribute0]];
};

/// Declares a single RGBA8Unorm color target for RenderSet Args rasterization tests.
struct RenderSetArgsFrameBuffer final : public IFrameBuffer
{
    ColorAttachment<TextureFormat::RGBA8Unorm> color;
};

/// Declares a RenderSet with vertex, 32-bit index, per-entity color, and bindless texture components.
struct GeometryArgsRenderSet : public IRenderSet
{
    /// Declares the vertex, index, per-entity color, and bindless albedo components of GeometryArgsRenderSet.
    constructor(BufferComponent<RenderSetArgsVertexInput> vertices [[RenderSetVertexBuffer]],
                BufferComponent<uint> indices [[RenderSetIndexBuffer]],
                BufferComponent<float4> entityColors,
                (TextureComponent<half4, 8> albedo))
    {
    }
};

/// Declares a RenderSet using a 16-bit unsigned integer index component (IndexFormat::Uint16).
struct Uint16GeometryArgsRenderSet : public IRenderSet
{
    /// Verifies UGLC accepts 16-bit unsigned integer [[RenderSetIndexBuffer]] elements alongside 32-bit indices.
    constructor(BufferComponent<RenderSetArgsVertexInput> vertices [[RenderSetVertexBuffer]],
                BufferComponent<uint16_t> indices [[RenderSetIndexBuffer]])
    {
    }
};

/// Samples a texture handle forwarded directly from a RenderSetView TextureComponent.
inline float4 sampleComponentTextureDirect(IN Texture2D<half4> tex,
                                           IN Sampler linearSampler,
                                           float2 uv)
{
    return float4(tex->sampleLevel(linearSampler, uv, 0.0f));
}

/// Samples entity color and bindless albedo texture through a helper receiving RenderSetView by IN alias.
inline float4 sampleRenderSetMaterial(IN RenderSetView<GeometryArgsRenderSet> geometry,
                                      IN Sampler linearSampler,
                                      uint entityID,
                                      float2 uv)
{
    float4 baseColor = geometry->entityColors->get(entityID, 0u);
    float4 texel = sampleComponentTextureDirect(geometry->albedo->get(entityID, 0u), linearSampler, uv);
    return baseColor * texel;
}

/// Wraps dependent RenderSet<T> and RenderSetView<T> handles inside a user class template.
template <class T>
struct RenderSetTemplateBox
{
    RenderSet<T> set;
    RenderSetView<T> view;
};

/// Emits GPU-culled indexed indirect commands from a pure-Args RenderSetView and inline Args resources.
class [[LocalWorkGroupSize(64, 1, 1)]] RenderSetArgsCullCompute final : public IComputeClass
{
public:
    /// Binds GeometryArgsRenderSet view through pure Args alongside buffers, sampler, and texture.
    constructor(RenderSetView<GeometryArgsRenderSet> geometry [[Args0]],
                RWStructuredBuffer<RenderSetArgsIndexedIndirectCommand> commands [[Args1]],
                RWStructuredBuffer<uint> drawCount [[Args2]],
                Sampler linearSampler [[Args3]],
                Texture2D<TextureFormat::RGBA8Unorm> visibilityMask [[Args4]],
                uint totalCommands [[Args5]])
    {
    }

private:
    /// Culls command entries and populates indexed indirect draw records.
    void compute(uint3 id [[DispatchThreadID]])
    {
        if (id.x >= totalCommands)
        {
            return;
        }
        uint entityID = 0u;
        uint instanceIndex = 0u;
        geometry->getRenderEntityCMDParams(id.x, entityID, instanceIndex);
        if (!geometry->checkValid(entityID))
        {
            return;
        }
        float4 mask = float4(visibilityMask->sampleLevel(linearSampler, float2(0.5f, 0.5f), 0.0f));
        float4 tinted = sampleRenderSetMaterial(geometry, linearSampler, entityID, float2(0.5f, 0.5f));
        if (mask.x + tinted.w > 0.0f)
        {
            uint slot = atomicAdd(drawCount[0], 1u);
            uint indexCount = 0u;
            uint instanceCount = 0u;
            uint firstIndex = 0u;
            int vertexOffset = 0;
            uint globalInstanceBase = 0u;
            geometry->getRenderEntityInfo(entityID, indexCount, instanceCount, firstIndex, vertexOffset, globalInstanceBase);
            RenderSetArgsIndexedIndirectCommand cmd;
            cmd.indexCount = indexCount;
            cmd.instanceCount = 1u;
            cmd.firstIndex = firstIndex;
            cmd.baseVertex = vertexOffset;
            cmd.firstInstance = globalInstanceBase + instanceIndex;
            commands[slot] = cmd;
        }
    }
};

/// Writes indirect compute workgroup counts from GPU draw count for dispatchWorkgroupsIndirect testing.
class [[LocalWorkGroupSize(1, 1, 1)]] RenderSetArgsBuildDispatch final : public IComputeClass
{
public:
    /// Captures the GPU draw-count buffer and destination indirect dispatch buffer.
    constructor(StructuredBuffer<uint> drawCount [[Args0]],
                RWStructuredBuffer<uint4> dispatchArgs [[Args1]])
    {
    }

private:
    /// Converts drawCount[0] into one indirect workgroup triple.
    void compute(uint3 id [[DispatchThreadID]])
    {
        if (id.x == 0u)
        {
            uint count = drawCount[0];
            dispatchArgs[0] = uint4(count > 0u ? count : 1u, 1u, 1u, 0u);
        }
    }
};

/// Rasterizes RenderSetView geometry using [[VertexInput0]] with explicit setVertexBuffer binding.
class RenderSetArgsMeshRender final : public IRenderClass
{
public:
    /// Captures the RenderSetView and sampler for vertex-input rasterization.
    constructor(RenderSetView<GeometryArgsRenderSet> geometry [[Args0]],
                Sampler linearSampler [[Args1]])
    {
    }

private:
    /// Reads vertex attributes from [[VertexInput0]] and per-entity material from RenderSetView.
    RenderSetArgsVaryings vertex(RenderSetArgsVertexInput input [[VertexInput0]],
                                 uint entityID [[RenderEntityID]])
    {
        RenderSetArgsVaryings out;
        out.position = input.position;
        out.color = sampleRenderSetMaterial(geometry, linearSampler, entityID, float2(0.5f, 0.5f));
        return out;
    }

    /// Outputs interpolated material color to RGBA8Unorm target.
    RenderSetArgsFrameBuffer fragment(RenderSetArgsVaryings in)
    {
        RenderSetArgsFrameBuffer fb;
        fb.color = half4(in.color);
        return fb;
    }
};

/// Rasterizes RenderSetView geometry procedurally without [[VertexInput0]].
class RenderSetArgsProceduralRender final : public IRenderClass
{
public:
    /// Captures the RenderSetView and sampler for procedural vertex pulling.
    constructor(RenderSetView<GeometryArgsRenderSet> geometry [[Args0]],
                Sampler linearSampler [[Args1]])
    {
    }

private:
    /// Pulls vertex positions directly from RenderSetView BufferComponent using [[VertexID]].
    RenderSetArgsVaryings vertex(uint vertexID [[VertexID]],
                                 uint entityID [[RenderEntityID]])
    {
        RenderSetArgsVaryings out;
        RenderSetArgsVertexInput pulled = geometry->vertices->get(entityID, vertexID);
        out.position = pulled.position;
        out.color = sampleRenderSetMaterial(geometry, linearSampler, entityID, float2(0.25f, 0.75f));
        return out;
    }

    /// Outputs pulled vertex color to RGBA8Unorm target.
    RenderSetArgsFrameBuffer fragment(RenderSetArgsVaryings in)
    {
        RenderSetArgsFrameBuffer fb;
        fb.color = half4(in.color);
        return fb;
    }
};

using RenderSetCmdBuffer = Buffer<RenderSetArgsIndexedIndirectCommand, BufferUsage<Storage, Indirect>>;
using RenderSetCountBuffer = Buffer<uint, BufferUsage<Storage, Indirect, CopyDst, CopySrc>>;
using RenderSetDispatchBuffer = Buffer<uint4, BufferUsage<Storage, Indirect>>;
using RenderSetIndexOverrideBuffer = Buffer<uint, BufferUsage<Index, CopyDst>>;
using RenderSetTargetTexture = Texture<TextureFormat::RGBA8Unorm, TextureUsage<RenderAttachment, TextureBinding, CopySrc, CopyDst>, TextureDimension::e2D>;

/// Carries a live RenderSet and borrowed sampler into an exported TaskGraph entry.
struct RenderSetGraphInput
{
    RenderSet<GeometryArgsRenderSet> renderSet;
    Sampler linearSampler;
};

/// Executes in-graph culling, indirect compute, multi-mip/array texture views, and explicit VB/IB RenderSetView draws.
class RenderSetGpuDrivenNode final : public IRenderNode<RenderSetView<GeometryArgsRenderSet>, RenderSetCountBuffer>
{
public:
    Sampler linearSampler;

    /// Builds culling and indirect raster passes against an immutable RenderSetView.
    RenderSetCountBuffer build(RenderNode &node, IN RenderSetView<GeometryArgsRenderSet> geometry) const
    {
        uint totalCmds = uint(geometry.getCMDParamsCount());
        int maxEntities = geometry.getMaxEntityCount();
        uint capacity = totalCmds > 0u ? totalCmds : uint(maxEntities > 0 ? maxEntities : 1);
        auto commands = node.createBuffer<RenderSetCmdBuffer>("IndirectCmds", capacity);
        auto drawCount = node.createBuffer<RenderSetCountBuffer>("DrawCount", 1u);
        auto dispatchArgs = node.createBuffer<RenderSetDispatchBuffer>("DispatchArgs", 1u);
        auto overrideIndices = node.createBuffer<RenderSetIndexOverrideBuffer>("OverrideIndices", 3u);
        node.writeBuffer(drawCount, 0u);
        eastl::vector<uint> triangleIndices = {0u, 1u, 2u};
        node.writeBuffer(overrideIndices, triangleIndices);

        auto maskArray = node.createTexture<RenderSetTargetTexture>("MaskMipArray", uint2(4u, 4u), 2u, 2u);
        eastl::vector<uint> whiteTexels(16u, 0xFFFFFFFFu);
        node.writeTexture(maskArray, whiteTexels, 0u, 0u);
        node.copyTexture(maskArray, 0u, 0u, maskArray, 0u, 1u);
        auto maskLayerView = node.view(maskArray, 0u, 1u, 1u, 1u);

        node.computePass("CullGeometry",
            node.dispatchThreads<RenderSetArgsCullCompute>(
                geometry, commands, drawCount, linearSampler, maskLayerView, capacity, capacity, 1u, 1u));
        node.computePass("BuildIndirectDispatch",
            node.dispatchThreads<RenderSetArgsBuildDispatch>(drawCount, dispatchArgs, 1u, 1u, 1u));
        node.computePass("IndirectFollowup",
            node.dispatchWorkgroupsIndirect<RenderSetArgsBuildDispatch>(drawCount, dispatchArgs, dispatchArgs));

        auto colorTarget = node.createTexture<RenderSetTargetTexture>("ColorTarget", uint2(8u, 8u), 2u, 1u);
        RenderSetArgsFrameBuffer fb;
        fb.color = node.view(colorTarget, 0u, 1u, 0u, 1u);
        fb.color.loadOp = LoadOp::Clear;
        fb.color.storeOp = StoreOp::Store;
        node.renderPass("DrawAllModes", fb,
            node.setVertexBuffer(geometry.vertexBuffer(), 0u),
            node.drawIndexedIndirectCount<RenderSetArgsMeshRender>(
                geometry, linearSampler, geometry.indexBuffer(), geometry.indexFormat(), commands, drawCount, capacity),
            node.drawIndexedIndirectCount<RenderSetArgsMeshRender>(
                geometry, linearSampler, overrideIndices, IndexFormat::Uint32, commands, drawCount, capacity, 20u),
            node.drawIndexedIndirectCount<RenderSetArgsProceduralRender>(
                geometry, linearSampler, geometry.indexBuffer(), geometry.indexFormat(), commands, drawCount, capacity));
        return drawCount;
    }
};

/// Reduces readback draw count on CPU.
inline uint readFirstCount(IN eastl::vector<uint> counts)
{
    if (counts.empty())
    {
        return 0u;
    }
    return counts[0];
}

/// Updates a RenderSet through standard compute and blit passes and yields its immutable RenderSetView.
class RenderSetPrepareNode final : public IRenderNode<RenderSet<GeometryArgsRenderSet>, RenderSetView<GeometryArgsRenderSet>>
{
public:
    /// Drains pending RenderSet mutations into compute and blit passes and returns the next RenderSetView.
    RenderSetView<GeometryArgsRenderSet> build(RenderNode &node, IN RenderSet<GeometryArgsRenderSet> renderSet) const
    {
        auto update = renderSet->prepareUpdate();
        node.computePass("RenderSetUpdate", update.computeTasks);
        node.blitPass("RenderSetTextureUpload", update.blitTasks);
        return update.view;
    }
};

/// Exports an end-to-end TaskGraph updating a RenderSet in-graph and consuming its RenderSetView.
[[Export]] auto buildRenderSetArgsGraph(IN RenderSetGraphInput input)
{
    TaskGraph graph;
    auto geometry = graph.add(RenderSetPrepareNode{}, input.renderSet);
    RenderSetGpuDrivenNode renderNode;
    renderNode.linearSampler = input.linearSampler;
    auto countBuffer = graph.add(renderNode, geometry);
    auto readback = graph.add(ReadbackNode<uint>{}, countBuffer);
    return graph.add(readFirstCount, readback);
}
