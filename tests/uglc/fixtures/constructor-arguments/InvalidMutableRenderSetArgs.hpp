#pragma once

#include "RenderSetArguments.hpp"

/// Rejects a mutable RenderSet<T> parameter in [[Args0]] instead of an immutable RenderSetView<T>.
class [[LocalWorkGroupSize(1, 1, 1)]] InvalidMutableRenderSetArgs final : public IComputeClass
{
public:
    /// Violates the orthogonal Args contract that requires RenderSetView<T>.
    constructor(RenderSet<GeometryArgsRenderSet> geometry [[Args0]])
    {
    }

private:
    /// Unused entry body for contract rejection verification.
    void compute(uint3 id [[DispatchThreadID]])
    {
    }
};
