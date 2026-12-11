#include "MUtilShaders.hpp"

#include <GVMRHI/GVMRHI.hpp>

namespace
{
    /** Shared Metal declarations for indirect-draw command buffer conversion kernels. */
    constexpr const char *kIndirectConvertPreamble = R"(
#include <metal_stdlib>
using namespace metal;
struct IndirectCommandInfo
{
    uint PrimitiveType;
    uint MaxCommandCount;
    uint IterationCount;
    uint MaxThreadsCount;
    uint CommandStride;
    device const uint *Count;
};
struct ICBContainer
{
    command_buffer commandBuffer [[id(0)]];
    uint2 executionRange [[id(1)]];
};
constant primitive_type kPrimitiveTypes[5] = {
    primitive_type::point,
    primitive_type::line,
    primitive_type::line_strip,
    primitive_type::triangle,
    primitive_type::triangle_strip,
};
)";
} // namespace

eastl::string GVM::RHI::Metal::getIndirectIndexedRenderCommandConvertShader(const eastl::string &indexType)
{
    return "#define IndexType " + indexType + "\n" + kIndirectConvertPreamble + R"(
kernel void convertIndirectIndexedCommands(
    uint objectIndex [[thread_position_in_grid]],
    constant IndirectCommandInfo &info [[buffer(0)]],
    device const uint *indirectBuffer [[buffer(1)]],
    device ICBContainer *icb [[buffer(2)]],
    device IndexType *indexBuffer [[buffer(3)]])
{
    const uint maxCommands = info.Count == nullptr ? info.MaxCommandCount : min(info.MaxCommandCount, *info.Count);
    if (objectIndex == 0 && info.Count != nullptr)
    {
        icb->executionRange = uint2(0, maxCommands);
    }
    for (uint it = 0; it < info.IterationCount; ++it)
    {
        const ulong icbIndex = ulong(it) * info.MaxThreadsCount + objectIndex;
        if (icbIndex >= maxCommands)
        {
            return;
        }
        const ulong w = ulong(icbIndex) * info.CommandStride / sizeof(uint);
        const uint indexCount = indirectBuffer[w];
        const uint instanceCount = indirectBuffer[w + 1];
        if (instanceCount > 0 && indexCount > 0 && info.PrimitiveType < 5)
        {
            render_command cmd(icb->commandBuffer, icbIndex);
            cmd.draw_indexed_primitives(
                kPrimitiveTypes[info.PrimitiveType], indexCount,
                indexBuffer + indirectBuffer[w + 2], instanceCount,
                as_type<int>(indirectBuffer[w + 3]), indirectBuffer[w + 4]);
        }
    }
}
)";
}

eastl::string GVM::RHI::Metal::getIndirectRenderCommandConvertShader()
{
    return eastl::string(kIndirectConvertPreamble) + R"(
kernel void convertIndirectCommands(
    uint objectIndex [[thread_position_in_grid]],
    constant IndirectCommandInfo &info [[buffer(0)]],
    device const uint *indirectBuffer [[buffer(1)]],
    device ICBContainer *icb [[buffer(2)]])
{
    const uint maxCommands = info.Count == nullptr ? info.MaxCommandCount : min(info.MaxCommandCount, *info.Count);
    if (objectIndex == 0 && info.Count != nullptr)
    {
        icb->executionRange = uint2(0, maxCommands);
    }
    for (uint it = 0; it < info.IterationCount; ++it)
    {
        const ulong icbIndex = ulong(it) * info.MaxThreadsCount + objectIndex;
        if (icbIndex >= maxCommands)
        {
            return;
        }
        const ulong w = ulong(icbIndex) * info.CommandStride / sizeof(uint);
        const uint instanceCount = indirectBuffer[w + 1];
        if (instanceCount > 0 && info.PrimitiveType < 5)
        {
            render_command cmd(icb->commandBuffer, icbIndex);
            cmd.draw_primitives(
                kPrimitiveTypes[info.PrimitiveType],
                indirectBuffer[w + 2], indirectBuffer[w], instanceCount, indirectBuffer[w + 3]);
        }
    }
}
)";
}

eastl::string GVM::RHI::Metal::getCopyBufferToBufferMultipleRegion()
{
    return R"(
#include <metal_stdlib>
using namespace metal;
struct BufferCopyMultipleRegionBindGroup
{
    const device uint *sourceWords [[id(0)]];
    device atomic_uint *destinationWords [[id(1)]];
    const device uint *regionValues [[id(2)]];
};
static inline uint readSrcByte(const device uint *src, uint byteOffset)
{
    return (src[byteOffset >> 2u] >> ((byteOffset & 3u) * 8u)) & 0xFFu;
}
static inline uint readSrcWord(const device uint *src, uint byteOffset)
{
    const uint wordIndex = byteOffset >> 2u;
    const uint rem = byteOffset & 3u;
    if (rem == 0u)
    {
        return src[wordIndex];
    }
    const uint shift = rem * 8u;
    return (src[wordIndex] >> shift) | (src[wordIndex + 1u] << (32u - shift));
}
static inline void writePartialDstWord(
    const device uint *src, device atomic_uint *dst, uint dstWord, uint dstByteStart, uint byteCount, uint srcByteStart)
{
    uint mask = 0u;
    uint value = 0u;
    for (uint b = 0u; b < byteCount; ++b)
    {
        const uint shift = (dstByteStart + b) * 8u;
        mask |= (0xFFu << shift);
        value |= (readSrcByte(src, srcByteStart + b) << shift);
    }
    uint expected = atomic_load_explicit(&dst[dstWord], memory_order_relaxed);
    while (!atomic_compare_exchange_weak_explicit(&dst[dstWord], &expected, (expected & ~mask) | value, memory_order_relaxed, memory_order_relaxed)) {}
}
kernel void executeCopyBufferCommands(
    uint3 groupID [[threadgroup_position_in_grid]],
    uint3 localID [[thread_position_in_threadgroup]],
    const constant BufferCopyMultipleRegionBindGroup *bg [[buffer(0)]])
{
    const uint base = groupID.x * 3u;
    const uint srcBegin = bg->regionValues[base];
    const uint dstBegin = bg->regionValues[base + 1u];
    const uint byteSize = bg->regionValues[base + 2u];
    if (byteSize == 0u)
    {
        return;
    }
    const uint dstEnd = dstBegin + byteSize;
    const uint firstWord = dstBegin >> 2u;
    const uint lastWord = (dstEnd - 1u) >> 2u;
    if (firstWord == lastWord)
    {
        if (localID.x == 0u)
        {
            if (byteSize == 4u)
            {
                atomic_store_explicit(&bg->destinationWords[firstWord], readSrcWord(bg->sourceWords, srcBegin), memory_order_relaxed);
            }
            else
            {
                writePartialDstWord(bg->sourceWords, bg->destinationWords, firstWord, dstBegin & 3u, byteSize, srcBegin);
            }
        }
        return;
    }
    if (localID.x == 0u)
    {
        const uint headOffset = dstBegin & 3u;
        if (headOffset != 0u)
        {
            writePartialDstWord(bg->sourceWords, bg->destinationWords, firstWord, headOffset, 4u - headOffset, srcBegin);
        }
        const uint tailBytes = dstEnd & 3u;
        if (tailBytes != 0u)
        {
            writePartialDstWord(bg->sourceWords, bg->destinationWords, lastWord, 0u, tailBytes, srcBegin + (byteSize - tailBytes));
        }
    }
    const uint fullBeginWord = (dstBegin >> 2u) + (((dstBegin & 3u) != 0u) ? 1u : 0u);
    const uint fullEndWord = dstEnd >> 2u;
    const uint fullWordCount = fullEndWord - fullBeginWord;
    const uint fullSrcStart = srcBegin + ((fullBeginWord << 2u) - dstBegin);
    for (uint i = localID.x; i < fullWordCount; i += 64u)
    {
        atomic_store_explicit(&bg->destinationWords[fullBeginWord + i], readSrcWord(bg->sourceWords, fullSrcStart + (i << 2u)), memory_order_relaxed);
    }
}
)";
}

eastl::string GVM::RHI::Metal::getFullscreenTextureVertexShader()
{
    return R"(
#include <metal_stdlib>
using namespace metal;
struct FullscreenTextureVertexOutput { float4 pos [[position]]; float2 texCoord [[user(locn0)]]; };
vertex FullscreenTextureVertexOutput vertexMain(uint vid [[vertex_id]])
{
    float2 uv = float2((vid << 1) & 2, vid & 2);
    FullscreenTextureVertexOutput output;
    output.pos = float4(uv * 2.0 - 1.0, 0.0, 1.0);
    output.pos.y = -output.pos.y;
    output.texCoord = uv;
    return output;
}
)";
}

eastl::string GVM::RHI::Metal::getFullscreenTextureFragmentShader()
{
    return R"(
#include <metal_stdlib>
using namespace metal;
struct FullscreenTextureVertexOutput { float4 pos [[position]]; float2 texCoord [[user(locn0)]]; };
struct FullscreenTextureFrameBuffer { float4 color [[color(0)]]; };
struct FullscreenTextureBindGroup { texture2d<float> sourceTexture [[id(0)]]; sampler sourceSampler [[id(1)]]; };
fragment FullscreenTextureFrameBuffer fragmentMain(
    FullscreenTextureVertexOutput input [[stage_in]],
    const constant FullscreenTextureBindGroup *bindGroup [[buffer(0)]])
{
    return {bindGroup->sourceTexture.sample(bindGroup->sourceSampler, input.texCoord)};
}
fragment FullscreenTextureFrameBuffer fragmentMainFlipped(
    FullscreenTextureVertexOutput input [[stage_in]],
    const constant FullscreenTextureBindGroup *bindGroup [[buffer(0)]])
{
    return {bindGroup->sourceTexture.sample(bindGroup->sourceSampler, float2(input.texCoord.x, 1.0 - input.texCoord.y))};
}
)";
}
