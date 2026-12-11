#pragma once

#include "UGL.h"

using namespace UGL;

using MappedNodeBuffer = Buffer<uint, BufferUsage<Storage, MapWrite>>;

/// Rejects calling host-only resource mapping or destruction methods inside RenderNode::build.
class InvalidResourceMapNode final : public IRenderNode<uint, uint>
{
public:
    /// Attempts to invoke Buffer::map() inside RenderNode::build.
    uint build(RenderNode &node, uint count) const
    {
        auto scratch = node.createBuffer<MappedNodeBuffer>("MappedInRenderNode", count > 0u ? count : 1u);
        scratch->map();
        return count;
    }
};

/// Triggers RenderNode body validation through TaskGraph::add.
[[Export]] auto graphEntry(uint count)
{
    TaskGraph graph;
    return graph.add(InvalidResourceMapNode{}, count);
}
