#pragma once

#include "UGL.h"
#include <EASTL/array.h>
#include <cstdint>

using namespace UGL;

/** Exercises float3[4] storage array stride (16 bytes in std430) in SPIR-V. */
struct Phase3Float3ArrayRecord
{
    float3 a[4];
    float b;
};

/** Vertex payload used to satisfy RenderSet vertex-buffer attribute contracts. */
struct Phase3VertexInput
{
    float4 position [[Attribute0]];
};

/** RenderSet used in BindGroup mode to exercise float3[4] SPIR-V std430 ArrayStride 16. */
struct Phase3Float3RenderSet : public IRenderSet
{
    constructor(BufferComponent<Phase3VertexInput> vertices [[RenderSetVertexBuffer]],
                BufferComponent<uint> indices [[RenderSetIndexBuffer]],
                BufferComponent<Phase3Float3ArrayRecord> float3Records,
                (TextureComponent<half4, 16> textures))
    {
    }
};

/** RenderSet used in Args mode for RenderSetView .get() side-effect materialization and C-array Host fields. */
struct Phase3RenderSet : public IRenderSet
{
    constructor(BufferComponent<Phase3VertexInput> vertices [[RenderSetVertexBuffer]],
                BufferComponent<uint> indices [[RenderSetIndexBuffer]],
                BufferComponent<uint> values,
                (TextureComponent<half4, 16> textures))
    {
    }
};

/** BindGroup output buffer and sampler used by BindGroup specialization and RenderSet tests. */
struct Phase3BindGroupOutput final : public IBindGroup
{
    constructor(RWStructuredBuffer<float4> out [[Binding0]],
                Sampler smp [[Binding1]])
    {
    }
};

/** Host struct verifying C-style array fields of RenderSetView preserve qualifiers, names, and extents. */
struct Phase3RenderSetViewArrayHost
{
    UGL::RenderSetView<Phase3RenderSet> views[2];
    const UGL::RenderSetView<Phase3RenderSet> constViews[2];
};

/** Helper used inside an infinite for-loop body to verify no spurious init promotion. */
inline int phase3StepCounter(uint acc)
{
    return int(acc + 1u);
}

/** Helper receiving a Texture2D parameter specialized per RenderSet texture slot in BindGroup mode. */
inline float4 phase3SampleSpecializedSlot(Texture2D<half4> tex, Sampler smp, float2 uv)
{
    return float4(tex->sampleLevel(smp, uv, 0.0f));
}

/** Helper accepting non-const INOUT Texture2D and Sampler references to verify Metal omits invalid thread&. */
inline float4 phase3SampleByNonConstRef(INOUT Texture2D<float4> &tex, INOUT Sampler &smp, float2 uv)
{
    return tex->sampleLevel(smp, uv, 0.0f);
}

/**
 * Verifies:
 * 1) SPIR-V ArrayStride == 16 for struct { float3 a[4]; float b; } + spirv-val pass.
 * 2) MSL DeviceMemoryBarrier / DeviceMemoryBarrierWithGroupSync include mem_flags::mem_texture.
 * 3) BindGroup specialization keys distinguish rs->textures->get(0u, 0u) vs get(0u, 1u).
 * 4) for (;;) { int x = step(); ... } keeps x inside the loop body.
 */
class [[LocalWorkGroupSize(1, 1, 1)]] Phase3BindGroupAndLayoutCompute final : public IComputeClass
{
public:
    constructor(RenderSet<Phase3Float3RenderSet> rs [[Slot0]],
                BindGroup<Phase3BindGroupOutput> outputBg [[Slot1]])
    {
    }

private:
    void compute(uint3 threadID [[DispatchThreadID]])
    {
        const uint tid = threadID.x;
        DeviceMemoryBarrier();
        DeviceMemoryBarrierWithGroupSync();

        Phase3Float3ArrayRecord rec = rs->float3Records->get(tid, 0u);
        uint acc = 0u;
        for (;;)
        {
            int x = phase3StepCounter(acc);
            acc += uint(x);
            if (acc >= 4u)
            {
                break;
            }
        }

        const float2 uv = float2(0.5f, 0.5f);
        const float4 c0 = phase3SampleSpecializedSlot(rs->textures->get(0u, 0u), outputBg->smp, uv);
        const float4 c1 = phase3SampleSpecializedSlot(rs->textures->get(0u, 1u), outputBg->smp, uv);
        outputBg->out[tid] = c0 + c1 + float4(rec.a[0].x, rec.a[1].y, rec.b, float(acc));
    }
};

/**
 * Verifies monotonic alias analysis does not misclassify branch-rebound buffers as provenReadOnly.
 */
class [[LocalWorkGroupSize(1, 1, 1)]] Phase3BranchBufferAliasCompute final : public IComputeClass
{
public:
    constructor(RWStructuredBuffer<uint> bufA [[Args0]],
                RWStructuredBuffer<uint> bufB [[Args1]],
                uint flag [[Args2]])
    {
    }

private:
    void compute(uint3 threadID [[DispatchThreadID]])
    {
        const uint tid = threadID.x;
        RWStructuredBuffer<uint> target = bufA;
        if (flag != 0u)
        {
            target = bufB;
        }
        target[tid] = 42u;
    }
};

/**
 * Verifies RenderSetView .get(idx++, 0u) materializes non-trivial operands once instead of cloning side effects.
 */
class [[LocalWorkGroupSize(1, 1, 1)]] Phase3GetSideEffectCompute final : public IComputeClass
{
public:
    constructor(RenderSetView<Phase3RenderSet> rs [[Args0]],
                RWStructuredBuffer<uint> out [[Args1]])
    {
    }

private:
    void compute(uint3 threadID [[DispatchThreadID]])
    {
        uint idx = threadID.x;
        const uint value = rs->values->get(idx++, 0u);
        out[threadID.x] = value + idx;
    }
};

/**
 * Verifies unified MSL texture emission for Args RWTexture3D::read (no LOD), Texture3D::sampleGrad (gradient3d),
 * and non-const Texture2D& / Sampler& helper parameters.
 */
class [[LocalWorkGroupSize(1, 1, 1)]] Phase3ArgsTexture3DCompute final : public IComputeClass
{
public:
    constructor(RWTexture3D<TextureFormat::RGBA8Unorm> rwVol [[Args0]],
                Texture3D<float4> vol [[Args1]],
                Texture2D<float4> tex2d [[Args2]],
                Sampler smp [[Args3]],
                RWStructuredBuffer<float4> out [[Args4]])
    {
    }

private:
    void compute(uint3 threadID [[DispatchThreadID]])
    {
        const uint tid = threadID.x;
        const float4 fromStorage = float4(rwVol->read(uint3(0u, 0u, 0u)));
        const float4 fromGrad = vol->sampleGrad(smp, float3(0.5f, 0.5f, 0.5f), float3(0.1f, 0.0f, 0.0f), float3(0.0f, 0.1f, 0.0f));
        Texture2D<float4> localTex = tex2d;
        Sampler localSmp = smp;
        const float4 fromRef = phase3SampleByNonConstRef(localTex, localSmp, float2(0.5f, 0.5f));
        out[tid] = fromStorage + fromGrad + fromRef;
    }
};

/** Framebuffer used by 0-param and indirect-stride raster contract shaders. */
struct Phase3ColorFrameBuffer final : public IFrameBuffer
{
    ColorAttachment<TextureFormat::RGBA8Unorm> color;
};

/** Varyings used by 0-param and indirect-stride raster contract shaders. */
struct Phase3SimpleVaryings
{
    float4 position [[Position]];
};

/** Verifies a 0-parameter render shader emits both default and (GVM::RHI::Device) constructors. */
class Phase3ZeroParamRenderPass final : public IRenderClass
{
public:
    constructor()
    {
    }

private:
    Phase3SimpleVaryings vertex(uint vertexID [[VertexID]])
    {
        Phase3SimpleVaryings out;
        out.position = float4(float(vertexID), 0.0f, 0.0f, 1.0f);
        return out;
    }

    Phase3ColorFrameBuffer fragment(Phase3SimpleVaryings input)
    {
        Phase3ColorFrameBuffer fb;
        fb.color = half4(1.0f, 0.0f, 0.0f, 1.0f);
        return fb;
    }
};

/** Verifies generated Args drawIndirect and drawIndexedIndirect default stride to 0. */
class Phase3IndirectStrideRenderPass final : public IRenderClass
{
public:
    constructor(StructuredBuffer<float4> colors [[Args0]])
    {
    }

private:
    Phase3SimpleVaryings vertex(uint vertexID [[VertexID]])
    {
        Phase3SimpleVaryings out;
        out.position = colors[vertexID];
        return out;
    }

    Phase3ColorFrameBuffer fragment(Phase3SimpleVaryings input)
    {
        Phase3ColorFrameBuffer fb;
        fb.color = half4(0.0f, 1.0f, 0.0f, 1.0f);
        return fb;
    }
};
