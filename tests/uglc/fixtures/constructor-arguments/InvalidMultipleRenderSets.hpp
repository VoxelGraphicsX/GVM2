#pragma once

#include "RenderSetArguments.hpp"

/// Rejects an Args shader class that declares more than one RenderSetView<T> parameter.
class [[LocalWorkGroupSize(1, 1, 1)]] InvalidMultipleRenderSets final : public IComputeClass
{
public:
    /// Violates the single-RenderSetView-per-shader Args contract.
    constructor(RenderSetView<GeometryArgsRenderSet> primary [[Args0]],
                RenderSetView<GeometryArgsRenderSet> secondary [[Args1]])
    {
    }

private:
    /// Unused entry body for contract rejection verification.
    void compute(uint3 id [[DispatchThreadID]])
    {
    }
};
