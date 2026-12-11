#pragma once
#include "UGL.h"
using namespace UGL;

/// Declares a minimal RenderSet for TaskGraph CPU ownership validation.
struct CpuForbiddenSet : public IRenderSet
{
    constructor(BufferComponent<float4> vertices [[RenderSetVertexBuffer]],
                BufferComponent<uint> indices [[RenderSetIndexBuffer]])
    {
    }
};

/// Rejects passing a mutable RenderSet<T> into an ordinary CPU graph task.
uint consumeRenderSetOnCpu(RenderSet<CpuForbiddenSet> renderSet)
{
    return 0u;
}

/// Forces CPU callable validation through TaskGraph::add.
[[Export]] auto graphEntry(RenderSet<CpuForbiddenSet> renderSet)
{
    TaskGraph graph;
    return graph.add(consumeRenderSetOnCpu, renderSet);
}
