#pragma once

#include "UGL.h"

using namespace UGL;

/// Rejects a RenderSet declaration whose [[RenderSetIndexBuffer]] field is not BufferComponent<uint>.
struct InvalidRenderSetIndexElement : public IRenderSet
{
    /// Uses float instead of 32-bit unsigned integer for [[RenderSetIndexBuffer]].
    constructor(BufferComponent<float4> vertices [[RenderSetVertexBuffer]],
                BufferComponent<float> indices [[RenderSetIndexBuffer]])
    {
    }
};
