#pragma once

#include "UGL.h"
#include <cstdint>

using namespace UGL;

/** Vertex payload used by Stage 1 RenderSet specialization regression shaders. */
struct Stage1VertexInput
{
    float4 position [[Attribute0]];
};

/** RenderSet with a bindless texture array to test specialization key operator collision resistance. */
struct Stage1SpecKeyRenderSet : public IRenderSet
{
    constructor(BufferComponent<Stage1VertexInput> vertices [[RenderSetVertexBuffer]],
                BufferComponent<uint> indices [[RenderSetIndexBuffer]],
                (TextureComponent<half4, 16> textures))
    {
    }
};

/** BindGroup output buffer and sampler for Stage 1 specialization and block-alias regressions. */
struct Stage1BindGroupOutput final : public IBindGroup
{
    constructor(Texture2D<float4> texA [[Binding0]],
                Texture2D<float4> texB [[Binding1]],
                Sampler smp [[Binding2]],
                RWStructuredBuffer<float4> out [[Binding3]])
    {
    }
};

/** Helper whose parameter names intentionally shadow shader Args names (data, scale). */
inline float stage1ShadowHelper(float scale, float data)
{
    return scale * 3.0f + data;
}

/** Helper specialized per RenderSet texture slot in BindGroup mode. */
inline float4 stage1SampleSlot(Texture2D<half4> tex, Sampler smp, float2 uv)
{
    return float4(tex->sampleLevel(smp, uv, 0.0f));
}

/**
 * Verifies MSL DeclRef emission prioritizes function parameters and lexical locals (including for-init
 * variables and self-initializing shadowing declarations) over shader Args parameters and resources.
 */
class [[LocalWorkGroupSize(1, 1, 1)]] Stage1ArgsShadowingCompute final : public IComputeClass
{
public:
    constructor(RWStructuredBuffer<float> data [[Args0]],
                float scale [[Args1]],
                uint count [[Args2]])
    {
    }

private:
    void compute(uint3 threadID [[DispatchThreadID]])
    {
        const uint tid = threadID.x;
        float acc = stage1ShadowHelper(2.0f, 5.0f);
        {
            float scale = this->scale * 2.0f;
            acc += scale;
        }
        for (uint count = 0u; count < 2u; ++count)
        {
            acc += float(count);
        }
        data[tid] = acc + scale + float(count);
    }
};

/**
 * Verifies specialization key stems distinguish expressions that differ only in operator punctuation
 * (e.g., tid + 1u vs tid * 1u) so distinct helper specializations never collide.
 */
class [[LocalWorkGroupSize(1, 1, 1)]] Stage1SpecKeyCollisionCompute final : public IComputeClass
{
public:
    constructor(RenderSet<Stage1SpecKeyRenderSet> rs [[Slot0]],
                BindGroup<Stage1BindGroupOutput> outputBg [[Slot1]])
    {
    }

private:
    void compute(uint3 threadID [[DispatchThreadID]])
    {
        const uint tid = threadID.x;
        const float2 uv = float2(0.5f, 0.5f);
        const float4 cAdd = stage1SampleSlot(rs->textures->get(tid + 1u, 0u), outputBg->smp, uv);
        const float4 cMul = stage1SampleSlot(rs->textures->get(tid * 1u, 0u), outputBg->smp, uv);
        outputBg->out[tid] = cAdd + cMul;
    }
};

/**
 * Verifies SPIR-V preserves valid rebinding of an outer texture alias inside a plain lexical { ... } block
 * while still isolating block-local aliases.
 */
class [[LocalWorkGroupSize(1, 1, 1)]] Stage1PlainBlockTextureAliasCompute final : public IComputeClass
{
public:
    constructor(BindGroup<Stage1BindGroupOutput> bg [[Slot0]])
    {
    }

private:
    void compute(uint3 threadID [[DispatchThreadID]])
    {
        const uint tid = threadID.x;
        Texture2D<float4> activeTex = bg->texA;
        {
            activeTex = bg->texB;
        }
        bg->out[tid] = activeTex->sampleLevel(bg->smp, float2(0.5f, 0.5f), 0.0f);
    }
};
