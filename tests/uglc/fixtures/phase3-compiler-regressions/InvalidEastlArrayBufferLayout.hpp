#pragma once

#include "UGL.h"
#include <EASTL/array.h>
#include <array>

using namespace UGL;

/** Deliberately mismatched Host/shader layout (float3 + uint). */
struct Phase3BadArrayBufferElement
{
    float3 value;
    uint tag;
};

/** Passes eastl::array<StructuredBuffer<BadLayout>, 2> to verify validator recurses into eastl::array and std::array. */
class [[LocalWorkGroupSize(1, 1, 1)]] InvalidEastlArrayBufferLayoutCompute final : public IComputeClass
{
public:
    constructor((eastl::array<StructuredBuffer<Phase3BadArrayBufferElement>, 2> inputs [[Args0]]),
                (std::array<StructuredBuffer<Phase3BadArrayBufferElement>, 2> stdInputs [[Args1]]),
                RWStructuredBuffer<uint> out [[Args2]])
    {
    }

private:
    void compute(uint3 threadID [[DispatchThreadID]])
    {
        const uint tid = threadID.x;
        out[tid] = stdInputs[0][tid].tag + stdInputs[1][tid].tag;
    }
};
