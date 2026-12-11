#pragma once
#include "UGL.h"
using namespace UGL;

/// Declares a minimal RenderSet whose host-only mutation methods cannot run inside IRenderNode::build.
struct NodeForbiddenSet : public IRenderSet
{
    constructor(BufferComponent<float4> vertices [[RenderSetVertexBuffer]],
                BufferComponent<uint> indices [[RenderSetIndexBuffer]])
    {
    }
};

/// Rejects an IRenderNode invoking a host-only RenderSet mutation method instead of prepareUpdate().
class InvalidRawRenderSetNode final : public IRenderNode<RenderSet<NodeForbiddenSet>, uint>
{
public:
    /// Attempts to call host-only RenderSet::update() inside RenderNode::build.
    uint build(RenderNode &node, RenderSet<NodeForbiddenSet> renderSet) const
    {
        renderSet->update();
        return 0u;
    }
};

/// Triggers RenderNode signature validation through TaskGraph::add.
[[Export]] auto graphEntry(RenderSet<NodeForbiddenSet> renderSet)
{
    TaskGraph graph;
    return graph.add(InvalidRawRenderSetNode{}, renderSet);
}
