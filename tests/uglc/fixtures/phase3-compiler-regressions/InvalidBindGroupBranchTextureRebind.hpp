#pragma once

#include "UGL.h"

using namespace UGL;

/** BindGroup exposing two textures for testing BindGroup branch texture rebind rejection. */
struct Phase3TwoTexturesBG final : public IBindGroup
{
    constructor(Texture2D<float4> texA [[Binding0]],
                Texture2D<float4> texB [[Binding1]],
                Sampler smp [[Binding2]],
                RWStructuredBuffer<float4> out [[Binding3]])
    {
    }
};

/** Rebinds an outer opaque texture alias inside a branch in BindGroup mode (must be diagnosed). */
class [[LocalWorkGroupSize(1, 1, 1)]] InvalidBindGroupBranchTextureRebindCompute final : public IComputeClass
{
public:
    constructor(BindGroup<Phase3TwoTexturesBG> bg [[Slot0]])
    {
    }

private:
    void compute(uint3 threadID [[DispatchThreadID]])
    {
        const uint tid = threadID.x;
        Texture2D<float4> selected = bg->texA;
        if (tid > 0u)
        {
            selected = bg->texB;
        }
        bg->out[tid] = selected->sampleLevel(bg->smp, float2(0.5f, 0.5f), 0.0f);
    }
};
