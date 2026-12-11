#pragma once

#include "UGL.h"

using namespace UGL;

/** BindGroup exposing one texture for testing BindGroup local-variable helper argument rejection. */
struct Phase3LocalTexHelperBG final : public IBindGroup
{
    constructor(Texture2D<float4> texA [[Binding0]],
                Sampler smp [[Binding1]],
                RWStructuredBuffer<float4> out [[Binding2]])
    {
    }
};

/** Helper accepting a Texture2D parameter in BindGroup mode. */
inline float4 phase3SampleHelper(Texture2D<float4> tex, Sampler smp, float2 uv)
{
    return tex->sampleLevel(smp, uv, 0.0f);
}

/** Passes a caller-local texture variable into a BindGroup helper (must be diagnosed). */
class [[LocalWorkGroupSize(1, 1, 1)]] InvalidBindGroupLocalTextureHelperArgCompute final : public IComputeClass
{
public:
    constructor(BindGroup<Phase3LocalTexHelperBG> bg [[Slot0]])
    {
    }

private:
    void compute(uint3 threadID [[DispatchThreadID]])
    {
        Texture2D<float4> localTex = bg->texA;
        bg->out[threadID.x] = phase3SampleHelper(localTex, bg->smp, float2(0.5f, 0.5f));
    }
};
