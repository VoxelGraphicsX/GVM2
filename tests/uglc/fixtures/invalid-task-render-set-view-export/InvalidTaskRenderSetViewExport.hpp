#pragma once
#include "UGL.h"
using namespace UGL;

/// Declares a minimal RenderSet whose borrowed RenderSetView<T> must not escape as a root graph export.
struct ViewExportForbiddenSet : public IRenderSet
{
    constructor(BufferComponent<float4> vertices [[RenderSetVertexBuffer]],
                BufferComponent<uint> indices [[RenderSetIndexBuffer]])
    {
    }
};

/// Prepares a RenderSet update inside a render node and returns its immutable view.
class PrepareViewExportForbiddenNode final : public IRenderNode<RenderSet<ViewExportForbiddenSet>, RenderSetView<ViewExportForbiddenSet>>
{
public:
    RenderSetView<ViewExportForbiddenSet> build(RenderNode &node, RenderSet<ViewExportForbiddenSet> renderSet) const
    {
        auto update = renderSet->prepareUpdate();
        node.computePass("RenderSetUpdate", update.computeTasks);
        node.blitPass("RenderSetTextureUpload", update.blitTasks);
        return update.view;
    }
};

/// Rejects exporting a borrowed RenderSetView<T> as the final Execution output.
[[Export]] auto graphEntry(RenderSet<ViewExportForbiddenSet> renderSet)
{
    TaskGraph graph;
    return graph.add(PrepareViewExportForbiddenNode{}, renderSet);
}
