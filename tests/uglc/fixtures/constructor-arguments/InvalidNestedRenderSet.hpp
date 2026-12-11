#pragma once

#include "RenderSetArguments.hpp"

/// Attempts to nest a RenderSetView<T> inside an aggregate Args value struct.
struct InvalidRenderSetHolder
{
    RenderSetView<GeometryArgsRenderSet> nested;
};

/// Rejects nested RenderSetView<T> fields inside Args structs.
class [[LocalWorkGroupSize(1, 1, 1)]] InvalidNestedRenderSet final : public IComputeClass
{
public:
    /// Violates top-level-only RenderSetView<T> placement in Args.
    constructor(InvalidRenderSetHolder holder [[Args0]])
    {
    }

private:
    /// Unused entry body for contract rejection verification.
    void compute(uint3 id [[DispatchThreadID]])
    {
    }
};
