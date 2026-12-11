// dear imgui: Renderer for GVM RHI (Metal / Vulkan)
#ifndef IMGUI_DISABLE
#include "imgui_impl_GVM.h"
#include "ImGui_ImplGVM_VulkanShaders.hpp"
#include <GVMRHI/GVMAssert.hpp>
#include <EASTL/unordered_map.h>
#include <EASTL/utility.h>
#include <EASTL/vector.h>
#include <cstring>
#include <limits.h>

namespace
{
    /** Dear ImGui upstream WebGPU backend headroom added on initial allocation and vertex buffer growth. */
    constexpr size_t kVertexBufferGrowthReserve = 5000u;
    /** Dear ImGui upstream WebGPU backend headroom added on initial allocation and index buffer growth. */
    constexpr size_t kIndexBufferGrowthReserve = 10000u;
    /** WebGPU/RHI writeBuffer and vertex/index buffer copy size alignment requirement in bytes. */
    constexpr size_t kBufferCopyAlignmentBytes = sizeof(uint32_t);
    /** Std140 / Metal / Vulkan constant buffer alignment requirement in bytes for the ImGui Uniforms block. */
    constexpr size_t kUniformBufferAlignmentBytes = 16u;
    /** Standard sRGB display transfer gamma applied when rendering into sRGB render target formats. */
    constexpr float kSrgbOutputGamma = 2.2f;
    /** Linear output gamma applied when rendering into non-sRGB render target formats. */
    constexpr float kLinearOutputGamma = 1.0f;

    /** Rounds a byte count up to a power-of-two alignment. */
    constexpr size_t alignUpBytes(size_t size, size_t alignment) noexcept
    {
        return (size + (alignment - 1u)) & ~(alignment - 1u);
    }

    /** Minimal Metal vertex shader matching ImGuiVertexShaderSpirv; Unorm8x4 color arrives already normalized in [0, 1]. */
    constexpr const char *kVertexShaderSrcMetal = R"(
#include <metal_stdlib>
using namespace metal;

struct ImGuiUniforms
{
    float4x4 mvp;
    float gamma;
};

struct ImGuiCommonBindGroup
{
    constant ImGuiUniforms* uniforms [[id(0)]];
    sampler sampler0 [[id(1)]];
};

struct ImGuiVertexInput
{
    float2 position [[attribute(0)]];
    float2 uv [[attribute(1)]];
    float4 color [[attribute(2)]];
};

struct ImGuiVertexOutput
{
    float4 pos [[position]];
    float4 color [[user(locn0)]];
    float2 texCoord [[user(locn1)]];
};

vertex ImGuiVertexOutput vertexMain(
    ImGuiVertexInput vInput [[stage_in]],
    const constant ImGuiCommonBindGroup* bindGroup0 [[buffer(0)]])
{
    ImGuiVertexOutput out;
    out.pos = bindGroup0->uniforms->mvp * float4(vInput.position, 0.0f, 1.0f);
    out.texCoord = vInput.uv;
    out.color = vInput.color;
    return out;
}
)";

    /** Minimal Metal fragment shader matching ImGuiFragmentShaderSpirv. */
    constexpr const char *kFragmentShaderSrcMetal = R"(
#include <metal_stdlib>
using namespace metal;

struct ImGuiUniforms
{
    float4x4 mvp;
    float gamma;
};

struct ImGuiCommonBindGroup
{
    constant ImGuiUniforms* uniforms [[id(0)]];
    sampler sampler0 [[id(1)]];
};

struct ImGuiImageBindGroup
{
    texture2d<float> texture0 [[id(0)]];
};

struct ImGuiVertexOutput
{
    float4 pos [[position]];
    float4 color [[user(locn0)]];
    float2 texCoord [[user(locn1)]];
};

struct ImGuiFragmentOutput
{
    float4 color [[color(0)]];
};

fragment ImGuiFragmentOutput fragmentMain(
    ImGuiVertexOutput vertexIn [[stage_in]],
    const constant ImGuiCommonBindGroup* bindGroup0 [[buffer(0)]],
    const constant ImGuiImageBindGroup* bindGroup1 [[buffer(1)]])
{
    ImGuiFragmentOutput out;
    out.color = bindGroup1->texture0.sample(bindGroup0->sampler0, vertexIn.texCoord) * vertexIn.color;
    return out;
}
)";
} // namespace

/** Owns the RHI texture and default 2D view backing an ImTextureData object. */
struct ImGui_ImplGVM_Texture
{
    GVM::RHI::Texture Texture;
    GVM::RHI::TextureView TextureView;
};

/** Cached texture bind group keyed by TextureView implementation pointer. */
struct ImageBindGroupEntry
{
    GVM::RHI::TextureView textureView;
    GVM::RHI::BindGroup bindGroup;
    uint64_t lastUsedGeneration = 0;
};

/** Device-scoped resources shared across frames in flight. */
struct RenderResources
{
    GVM::RHI::Sampler Sampler;
    GVM::RHI::BindGroupLayout CommonBindGroupLayout = nullptr;
    eastl::unordered_map<const GVM::RHI::TextureViewImpl *, ImageBindGroupEntry> ImageBindGroups;
    GVM::RHI::BindGroupLayout ImageBindGroupLayout = nullptr;
};

/** Per-frame-in-flight dynamic buffers and common uniform bind group. */
struct FrameResources
{
    GVM::RHI::Buffer IndexBuffer;
    GVM::RHI::Buffer VertexBuffer;
    GVM::RHI::Buffer Uniforms;
    GVM::RHI::BindGroup CommonBindGroup = nullptr;
    eastl::vector<ImDrawIdx> IndexBufferHost;
    eastl::vector<ImDrawVert> VertexBufferHost;

    /** Releases all GPU and host resources owned by this frame slot. */
    void reset()
    {
        CommonBindGroup.reset();
        Uniforms.reset();
        IndexBuffer.reset();
        VertexBuffer.reset();
        IndexBufferHost.clear();
        VertexBufferHost.clear();
    }
};

/** Host mirror of the ImGui projection and gamma uniform block. */
struct Uniforms
{
    float MVP[4][4];
    float Gamma;
};

/** Backend state stored in ImGuiIO::BackendRendererUserData. */
struct ImGui_ImplGVM_Data
{
    ImGui_ImplGVM_InitInfo initInfo;
    GVM::RHI::Device GVMDevice = nullptr;
    GVM::RHI::Queue defaultQueue = nullptr;
    GVM::RHI::TextureFormat renderTargetFormat = GVM::RHI::TextureFormat::Undefined;
    GVM::RHI::TextureFormat depthStencilFormat = GVM::RHI::TextureFormat::Undefined;
    GVM::RHI::RenderPipeline pipelineState = nullptr;

    RenderResources renderResources;
    eastl::vector<FrameResources> frameResources;
    unsigned int numFramesInFlight = 0;
    unsigned int frameIndex = UINT_MAX;
    uint64_t renderGeneration = 0;
};

/** Immutable draw-pass parameters shared across ImGui draw command recording helpers. */
struct ImGuiDrawPassContext
{
    ImGui_ImplGVM_Data *bd = nullptr;
    ImDrawData *drawData = nullptr;
    GVM::RHI::RenderPassEncoder passEncoder;
    FrameResources *frameResources = nullptr;
    int fbWidth = 0;
    int fbHeight = 0;
};

/** Returns the active ImGui GVM renderer backend state, or nullptr if uninitialized. */
static ImGui_ImplGVM_Data *ImGui_ImplGVM_GetBackendData()
{
    return ImGui::GetCurrentContext() ? static_cast<ImGui_ImplGVM_Data *>(ImGui::GetIO().BackendRendererUserData) : nullptr;
}

/** Creates a Metal or Vulkan shader module for the active ImGui backend. */
static GVM::RHI::ShaderModule ImGui_ImplGVM_CreateShaderModule(
    ImGui_ImplGVM_Data *bd,
    const char *label,
    const char *metal_source,
    const uint32_t *vulkan_spirv,
    size_t vulkan_spirv_word_count)
{
    GVM::RHI::ShaderModuleDescriptor desc = {};
    desc.label = label;
    switch (bd->initInfo.BackendType)
    {
    case GVM::RHI::GraphicsBackend::Metal:
        desc.code = metal_source;
        break;
    case GVM::RHI::GraphicsBackend::Vulkan:
        GVM_REQUIRE(vulkan_spirv != nullptr && vulkan_spirv_word_count > 0u,
                    "Missing Vulkan SPIR-V payload for ImGui shader.");
        desc.spirv.assign(vulkan_spirv, vulkan_spirv + vulkan_spirv_word_count);
        break;
    default:
        GVM_FATAL("ImGui_ImplGVM: unimplemented graphics backend.");
    }
    return bd->GVMDevice->createShaderModule(desc);
}

/** Returns whether a color render target format applies hardware sRGB encoding. */
static bool ImGui_ImplGVM_IsSrgbFormat(GVM::RHI::TextureFormat format) noexcept
{
    return format == GVM::RHI::TextureFormat::BGRA8UnormSrgb ||
           format == GVM::RHI::TextureFormat::RGBA8UnormSrgb;
}

/** Ensures the frame slot has a dedicated uniform buffer and common bind group. */
static bool ImGui_ImplGVM_EnsureFrameUniformResources(ImGui_ImplGVM_Data *bd, FrameResources *fr)
{
    if (!fr->Uniforms.isNull() && fr->CommonBindGroup != nullptr)
    {
        return true;
    }
    if (bd->renderResources.CommonBindGroupLayout == nullptr || bd->renderResources.Sampler.isNull())
    {
        return false;
    }
    const size_t uniform_bytes = alignUpBytes(sizeof(Uniforms), kUniformBufferAlignmentBytes);
    GVM::RHI::BufferDescriptor ub_desc = {
        "Dear ImGui Uniform buffer",
        GVM::RHI::BufferUsage::CopyDst | GVM::RHI::BufferUsage::Uniform,
        uniform_bytes};
    fr->Uniforms = bd->GVMDevice->createBuffer(ub_desc);
    if (fr->Uniforms.isNull())
    {
        return false;
    }
    GVM::RHI::BindGroupDescriptor common_bg_descriptor = {};
    common_bg_descriptor.layout = bd->renderResources.CommonBindGroupLayout;
    common_bg_descriptor.entries = {
        GVM::RHI::BindGroupEntry{.binding = 0, .buffer = GVM::RHI::BufferRange(fr->Uniforms, 0, uniform_bytes)},
        GVM::RHI::BindGroupEntry{.binding = 1, .sampler = bd->renderResources.Sampler},
    };
    fr->CommonBindGroup = bd->GVMDevice->createBindGroup(common_bg_descriptor);
    return fr->CommonBindGroup != nullptr;
}

/** Uploads the orthographic projection and binds pipeline, vertex/index buffers, and common bind group. */
static void ImGui_ImplGVM_SetupRenderState(
    ImGui_ImplGVM_Data *bd,
    ImDrawData *draw_data,
    GVM::RHI::RenderPassEncoder ctx,
    FrameResources *fr)
{
    const float L = draw_data->DisplayPos.x;
    const float R = draw_data->DisplayPos.x + draw_data->DisplaySize.x;
    const float T = draw_data->DisplayPos.y;
    const float B = draw_data->DisplayPos.y + draw_data->DisplaySize.y;
    if (R == L || T == B)
    {
        return;
    }
    Uniforms uniforms = {};
    const float mvp[4][4] = {
        {2.0f / (R - L), 0.0f, 0.0f, 0.0f},
        {0.0f, 2.0f / (T - B), 0.0f, 0.0f},
        {0.0f, 0.0f, 0.5f, 0.0f},
        {(R + L) / (L - R), (T + B) / (B - T), 0.5f, 1.0f},
    };
    std::memcpy(uniforms.MVP, mvp, sizeof(uniforms.MVP));
    uniforms.Gamma = ImGui_ImplGVM_IsSrgbFormat(bd->renderTargetFormat) ? kSrgbOutputGamma : kLinearOutputGamma;
    bd->defaultQueue->writeBuffer(fr->Uniforms, &uniforms, sizeof(Uniforms));

    const float viewportWidth = draw_data->FramebufferScale.x * draw_data->DisplaySize.x;
    const float viewportHeight = draw_data->FramebufferScale.y * draw_data->DisplaySize.y;
    ctx->setViewport(0.0f, 0.0f, viewportWidth, viewportHeight, 0.0f, 1.0f);
    ctx->setVertexBuffer(fr->VertexBuffer, 0);
    ctx->setIndexBuffer(fr->IndexBuffer, sizeof(ImDrawIdx) == 2 ? GVM::RHI::IndexFormat::Uint16 : GVM::RHI::IndexFormat::Uint32);
    ctx->setPipeline(bd->pipelineState);
    ctx->setBindGroup(fr->CommonBindGroup, 0);
}

/** Ensures per-frame vertex, index, and uniform buffers have sufficient capacity for draw_data. */
static bool ImGui_ImplGVM_EnsureFrameBuffers(ImGui_ImplGVM_Data *bd, FrameResources *fr, const ImDrawData *draw_data)
{
    if (!ImGui_ImplGVM_EnsureFrameUniformResources(bd, fr))
    {
        return false;
    }
    const size_t requiredVtx = static_cast<size_t>(draw_data->TotalVtxCount);
    if (fr->VertexBuffer.isNull() || fr->VertexBufferHost.size() < requiredVtx)
    {
        fr->VertexBuffer.reset();
        const size_t nextCapacity = requiredVtx + kVertexBufferGrowthReserve;
        const size_t vb_bytes = alignUpBytes(nextCapacity * sizeof(ImDrawVert), kBufferCopyAlignmentBytes);
        GVM::RHI::BufferDescriptor vb_desc = {
            "Dear ImGui Vertex buffer",
            GVM::RHI::BufferUsage::CopyDst | GVM::RHI::BufferUsage::Vertex,
            vb_bytes};
        fr->VertexBuffer = bd->GVMDevice->createBuffer(vb_desc);
        if (fr->VertexBuffer.isNull())
        {
            return false;
        }
        fr->VertexBufferHost.resize(nextCapacity);
    }
    const size_t requiredIdx = static_cast<size_t>(draw_data->TotalIdxCount);
    if (fr->IndexBuffer.isNull() || fr->IndexBufferHost.size() < requiredIdx)
    {
        fr->IndexBuffer.reset();
        const size_t ib_bytes = alignUpBytes((requiredIdx + kIndexBufferGrowthReserve) * sizeof(ImDrawIdx), kBufferCopyAlignmentBytes);
        const size_t nextCapacity = ib_bytes / sizeof(ImDrawIdx);
        GVM::RHI::BufferDescriptor ib_desc = {
            "Dear ImGui Index buffer",
            GVM::RHI::BufferUsage::CopyDst | GVM::RHI::BufferUsage::Index,
            ib_bytes};
        fr->IndexBuffer = bd->GVMDevice->createBuffer(ib_desc);
        if (fr->IndexBuffer.isNull())
        {
            return false;
        }
        fr->IndexBufferHost.resize(nextCapacity);
    }
    return true;
}

/** Copies all ImGui draw lists into the frame slot's staging arrays and uploads them to the GPU. */
static void ImGui_ImplGVM_UploadFrameBuffers(ImGui_ImplGVM_Data *bd, FrameResources *fr, const ImDrawData *draw_data)
{
    ImDrawVert *vtx_dst = fr->VertexBufferHost.data();
    ImDrawIdx *idx_dst = fr->IndexBufferHost.data();
    for (const ImDrawList *draw_list : draw_data->CmdLists)
    {
        if (draw_list->VtxBuffer.Size > 0)
        {
            std::memcpy(vtx_dst, draw_list->VtxBuffer.Data, static_cast<size_t>(draw_list->VtxBuffer.Size) * sizeof(ImDrawVert));
            vtx_dst += draw_list->VtxBuffer.Size;
        }
        if (draw_list->IdxBuffer.Size > 0)
        {
            std::memcpy(idx_dst, draw_list->IdxBuffer.Data, static_cast<size_t>(draw_list->IdxBuffer.Size) * sizeof(ImDrawIdx));
            idx_dst += draw_list->IdxBuffer.Size;
        }
    }
    const size_t vb_raw_size =
        static_cast<size_t>(reinterpret_cast<char *>(vtx_dst) - reinterpret_cast<char *>(fr->VertexBufferHost.data()));
    const size_t vb_write_size = alignUpBytes(vb_raw_size, kBufferCopyAlignmentBytes);
    const size_t ib_raw_size =
        static_cast<size_t>(reinterpret_cast<char *>(idx_dst) - reinterpret_cast<char *>(fr->IndexBufferHost.data()));
    const size_t ib_write_size = alignUpBytes(ib_raw_size, kBufferCopyAlignmentBytes);
    if (ib_write_size > ib_raw_size)
    {
        std::memset(reinterpret_cast<char *>(fr->IndexBufferHost.data()) + ib_raw_size, 0, ib_write_size - ib_raw_size);
    }
    if (vb_write_size > 0u)
    {
        bd->defaultQueue->writeBuffer(fr->VertexBuffer, fr->VertexBufferHost.data(), vb_write_size);
    }
    if (ib_write_size > 0u)
    {
        bd->defaultQueue->writeBuffer(fr->IndexBuffer, fr->IndexBufferHost.data(), ib_write_size);
    }
}

/** Looks up or lazily builds the slot-1 bind group for an ImGui texture ID. */
static GVM::RHI::BindGroup ImGui_ImplGVM_GetOrCreateImageBindGroup(ImGui_ImplGVM_Data *bd, ImTextureID tex_id)
{
    if (tex_id == ImTextureID_Invalid)
    {
        return {};
    }
    const GVM::RHI::TextureView &tex_view = *reinterpret_cast<const GVM::RHI::TextureView *>(tex_id);
    if (tex_view.isNull())
    {
        return {};
    }
    const GVM::RHI::TextureViewImpl *tex_key = tex_view.get();
    auto &image_bind_groups = bd->renderResources.ImageBindGroups;
    auto it = image_bind_groups.find(tex_key);
    if (it == image_bind_groups.end())
    {
        GVM::RHI::BindGroupDescriptor image_bg_descriptor = {};
        image_bg_descriptor.layout = bd->renderResources.ImageBindGroupLayout;
        image_bg_descriptor.entries = {GVM::RHI::BindGroupEntry{.binding = 0, .textureView = tex_view}};
        ImageBindGroupEntry entry;
        entry.textureView = tex_view;
        entry.bindGroup = bd->GVMDevice->createBindGroup(image_bg_descriptor);
        entry.lastUsedGeneration = bd->renderGeneration;
        it = image_bind_groups.emplace(tex_key, eastl::move(entry)).first;
    }
    else
    {
        it->second.lastUsedGeneration = bd->renderGeneration;
    }
    return it->second.bindGroup;
}

/** Clamps an ImGui clip rect to integer framebuffer bounds and rejects empty rectangles. */
static bool ImGui_ImplGVM_ClampScissorRect(
    const ImVec4 &clip_rect,
    const ImVec2 &clip_off,
    const ImVec2 &clip_scale,
    int fb_width,
    int fb_height,
    uint32_t out_rect[4]) noexcept
{
    ImVec2 clip_min((clip_rect.x - clip_off.x) * clip_scale.x, (clip_rect.y - clip_off.y) * clip_scale.y);
    ImVec2 clip_max((clip_rect.z - clip_off.x) * clip_scale.x, (clip_rect.w - clip_off.y) * clip_scale.y);
    if (clip_min.x < 0.0f)
    {
        clip_min.x = 0.0f;
    }
    if (clip_min.y < 0.0f)
    {
        clip_min.y = 0.0f;
    }
    if (clip_max.x > static_cast<float>(fb_width))
    {
        clip_max.x = static_cast<float>(fb_width);
    }
    if (clip_max.y > static_cast<float>(fb_height))
    {
        clip_max.y = static_cast<float>(fb_height);
    }
    if (clip_max.x <= clip_min.x || clip_max.y <= clip_min.y)
    {
        return false;
    }
    const uint32_t min_x = static_cast<uint32_t>(clip_min.x);
    const uint32_t min_y = static_cast<uint32_t>(clip_min.y);
    const uint32_t max_x = static_cast<uint32_t>(clip_max.x);
    const uint32_t max_y = static_cast<uint32_t>(clip_max.y);
    if (max_x <= min_x || max_y <= min_y)
    {
        return false;
    }
    out_rect[0] = min_x;
    out_rect[1] = min_y;
    out_rect[2] = max_x - min_x;
    out_rect[3] = max_y - min_y;
    return true;
}

/** Records a single ImDrawCmd into the active render pass encoder. */
static void ImGui_ImplGVM_DrawCommand(
    const ImGuiDrawPassContext &ctx,
    const ImDrawList *draw_list,
    const ImDrawCmd *pcmd,
    int global_vtx_offset,
    int global_idx_offset)
{
    if (pcmd->UserCallback != nullptr)
    {
        if (pcmd->UserCallback == ImDrawCallback_ResetRenderState)
        {
            ImGui_ImplGVM_SetupRenderState(ctx.bd, ctx.drawData, ctx.passEncoder, ctx.frameResources);
        }
        else
        {
            pcmd->UserCallback(draw_list, pcmd);
        }
        return;
    }
    GVM::RHI::BindGroup image_bind_group = ImGui_ImplGVM_GetOrCreateImageBindGroup(ctx.bd, pcmd->GetTexID());
    if (image_bind_group == nullptr)
    {
        return;
    }
    ctx.passEncoder->setBindGroup(image_bind_group, 1);

    uint32_t scissor[4] = {};
    if (!ImGui_ImplGVM_ClampScissorRect(pcmd->ClipRect, ctx.drawData->DisplayPos, ctx.drawData->FramebufferScale, ctx.fbWidth, ctx.fbHeight, scissor))
    {
        return;
    }
    ctx.passEncoder->setScissorRect(scissor[0], scissor[1], scissor[2], scissor[3]);
    ctx.passEncoder->drawIndexed(pcmd->ElemCount, 1, pcmd->IdxOffset + global_idx_offset, pcmd->VtxOffset + global_vtx_offset, 0);
}

/** Evicts cached image bind groups that were not referenced by the latest draw pass. */
static void ImGui_ImplGVM_EvictUnusedImageBindGroups(ImGui_ImplGVM_Data *bd)
{
    auto &image_bind_groups = bd->renderResources.ImageBindGroups;
    for (auto it = image_bind_groups.begin(); it != image_bind_groups.end(); )
    {
        if (it->second.lastUsedGeneration != bd->renderGeneration)
        {
            it = image_bind_groups.erase(it);
        }
        else
        {
            ++it;
        }
    }
}

/** Releases backend GPU texture storage associated with an ImTextureData entry. */
static void ImGui_ImplGVM_DestroyTexture(ImGui_ImplGVM_Data *bd, ImTextureData *tex)
{
    if (auto *backend_tex = static_cast<ImGui_ImplGVM_Texture *>(tex->BackendUserData))
    {
        if (bd != nullptr)
        {
            bd->renderResources.ImageBindGroups.erase(backend_tex->TextureView.get());
        }
        IM_DELETE(backend_tex);
        tex->SetTexID(ImTextureID_Invalid);
        tex->BackendUserData = nullptr;
    }
    tex->SetStatus(ImTextureStatus_Destroyed);
}

/** Allocates GPU texture and view storage for a newly requested ImTextureData object. */
static void ImGui_ImplGVM_CreateTextureObject(ImGui_ImplGVM_Data *bd, ImTextureData *tex)
{
    IM_ASSERT(tex->TexID == ImTextureID_Invalid && tex->BackendUserData == nullptr);
    GVM_REQUIRE(tex->Format == ImTextureFormat_RGBA32,
                "ImGui_ImplGVM only supports ImTextureFormat_RGBA32 textures.");
    ImGui_ImplGVM_Texture *backend_tex = IM_NEW(ImGui_ImplGVM_Texture)();

    GVM::RHI::TextureDescriptor tex_desc = {};
    tex_desc.label = "Dear ImGui Texture";
    tex_desc.dimension = GVM::RHI::TextureDimension::e2D;
    tex_desc.size.width = static_cast<uint32_t>(tex->Width);
    tex_desc.size.height = static_cast<uint32_t>(tex->Height);
    tex_desc.size.depth = 1;
    tex_desc.arrayLayerCount = 1;
    tex_desc.format = GVM::RHI::TextureFormat::RGBA8Unorm;
    tex_desc.mipLevelCount = 1;
    tex_desc.usage = GVM::RHI::TextureUsage::CopyDst | GVM::RHI::TextureUsage::TextureBinding;
    backend_tex->Texture = bd->GVMDevice->createTexture(tex_desc);

    GVM::RHI::TextureViewDescriptor tex_view_desc = {};
    tex_view_desc.format = GVM::RHI::TextureFormat::RGBA8Unorm;
    tex_view_desc.dimension = GVM::RHI::TextureViewDimension::e2D;
    tex_view_desc.baseMipLevel = 0;
    tex_view_desc.mipLevelCount = 1;
    tex_view_desc.baseArrayLayer = 0;
    tex_view_desc.arrayLayerCount = 1;
    tex_view_desc.aspect = GVM::RHI::TextureAspect::All;
    backend_tex->TextureView = backend_tex->Texture->createView(tex_view_desc);

    tex->SetTexID(reinterpret_cast<ImTextureID>(&backend_tex->TextureView));
    tex->BackendUserData = backend_tex;
}

/** Uploads the dirty rectangle (or full image on create) of an ImTextureData object. */
static void ImGui_ImplGVM_UploadTextureRegion(ImGui_ImplGVM_Data *bd, ImTextureData *tex)
{
    GVM_REQUIRE(tex->Format == ImTextureFormat_RGBA32,
                "ImGui_ImplGVM only supports ImTextureFormat_RGBA32 textures.");
    auto *backend_tex = static_cast<ImGui_ImplGVM_Texture *>(tex->BackendUserData);
    if (backend_tex == nullptr)
    {
        return;
    }

    const bool full_upload = tex->Status == ImTextureStatus_WantCreate;
    const int upload_x = full_upload ? 0 : tex->UpdateRect.x;
    const int upload_y = full_upload ? 0 : tex->UpdateRect.y;
    const int upload_w = full_upload ? tex->Width : tex->UpdateRect.w;
    const int upload_h = full_upload ? tex->Height : tex->UpdateRect.h;

    if (upload_w > 0 && upload_h > 0)
    {
        GVM::RHI::ImageCopyTexture dst_view = {};
        dst_view.texture = backend_tex->Texture;
        dst_view.mipLevel = 0;
        dst_view.origin = {static_cast<uint32_t>(upload_x), static_cast<uint32_t>(upload_y), 0};
        dst_view.aspect = GVM::RHI::TextureAspect::All;

        GVM::RHI::TextureDataLayout layout = {};
        layout.offset = 0;
        layout.bytesPerRow = static_cast<uint32_t>(tex->Width * tex->BytesPerPixel);
        layout.rowsPerImage = static_cast<uint32_t>(upload_h);
        GVM::RHI::Extent3D write_size = {static_cast<uint32_t>(upload_w), static_cast<uint32_t>(upload_h), 1};
        const uint64_t upload_bytes = (uint64_t(upload_h - 1) * uint64_t(tex->Width) + uint64_t(upload_w)) * uint64_t(tex->BytesPerPixel);
        bd->defaultQueue->writeTexture(dst_view, tex->GetPixelsAt(upload_x, upload_y), upload_bytes, layout, write_size);
    }
    tex->SetStatus(ImTextureStatus_OK);
}

/** Public texture update entry point for ImGui dynamic textures. */
void ImGui_ImplGVM_UpdateTexture(ImTextureData *tex)
{
    ImGui_ImplGVM_Data *bd = ImGui_ImplGVM_GetBackendData();
    if (bd == nullptr || tex == nullptr || bd->GVMDevice == nullptr)
    {
        return;
    }
    if (tex->Status == ImTextureStatus_WantCreate)
    {
        ImGui_ImplGVM_CreateTextureObject(bd, tex);
    }
    if (tex->Status == ImTextureStatus_WantCreate || tex->Status == ImTextureStatus_WantUpdates)
    {
        ImGui_ImplGVM_UploadTextureRegion(bd, tex);
    }
    const int required_unused_frames = bd->numFramesInFlight > 0u ? static_cast<int>(bd->numFramesInFlight) : 1;
    if (tex->Status == ImTextureStatus_WantDestroy && tex->UnusedFrames >= required_unused_frames)
    {
        ImGui_ImplGVM_DestroyTexture(bd, tex);
    }
}

/** Renders Dear ImGui draw data into an open GVM render pass encoder. */
void ImGui_ImplGVM_RenderDrawData(ImDrawData *draw_data, GVM::RHI::RenderPassEncoder pass_encoder)
{
    ImGui_ImplGVM_Data *bd = ImGui_ImplGVM_GetBackendData();
    if (draw_data == nullptr || pass_encoder == nullptr || bd == nullptr || bd->GVMDevice == nullptr || bd->frameResources.empty())
    {
        return;
    }
    if (draw_data->Textures != nullptr)
    {
        for (ImTextureData *tex : *draw_data->Textures)
        {
            if (tex != nullptr && tex->Status != ImTextureStatus_OK)
            {
                ImGui_ImplGVM_UpdateTexture(tex);
            }
        }
    }

    const int fb_width = static_cast<int>(draw_data->DisplaySize.x * draw_data->FramebufferScale.x);
    const int fb_height = static_cast<int>(draw_data->DisplaySize.y * draw_data->FramebufferScale.y);
    if (fb_width <= 0 || fb_height <= 0 || draw_data->CmdLists.Size == 0 ||
        draw_data->TotalVtxCount <= 0 || draw_data->TotalIdxCount <= 0)
    {
        return;
    }
    if (bd->pipelineState == nullptr && !ImGui_ImplGVM_CreateDeviceObjects())
    {
        return;
    }

    bd->frameIndex = bd->frameIndex + 1;
    bd->renderGeneration = bd->renderGeneration + 1;
    FrameResources *fr = &bd->frameResources[bd->frameIndex % bd->numFramesInFlight];
    if (!ImGui_ImplGVM_EnsureFrameBuffers(bd, fr, draw_data))
    {
        return;
    }
    ImGui_ImplGVM_UploadFrameBuffers(bd, fr, draw_data);
    ImGui_ImplGVM_SetupRenderState(bd, draw_data, pass_encoder, fr);

    ImGuiPlatformIO &platform_io = ImGui::GetPlatformIO();
    ImGui_ImplGVM_RenderState render_state;
    render_state.Device = bd->GVMDevice;
    render_state.RenderPassEncoder = pass_encoder;
    platform_io.Renderer_RenderState = &render_state;

    const ImGuiDrawPassContext draw_ctx = {bd, draw_data, pass_encoder, fr, fb_width, fb_height};
    int global_vtx_offset = 0;
    int global_idx_offset = 0;
    for (const ImDrawList *draw_list : draw_data->CmdLists)
    {
        for (int cmd_i = 0; cmd_i < draw_list->CmdBuffer.Size; cmd_i++)
        {
            ImGui_ImplGVM_DrawCommand(draw_ctx, draw_list, &draw_list->CmdBuffer[cmd_i], global_vtx_offset, global_idx_offset);
        }
        global_idx_offset += draw_list->IdxBuffer.Size;
        global_vtx_offset += draw_list->VtxBuffer.Size;
    }

    ImGui_ImplGVM_EvictUnusedImageBindGroups(bd);
    platform_io.Renderer_RenderState = nullptr;
}

/** Creates bind group layouts for slot 0 (uniform + sampler) and slot 1 (sampled 2D texture). */
static eastl::vector<GVM::RHI::BindGroupLayout> ImGui_ImplGVM_CreateBindGroupLayouts(ImGui_ImplGVM_Data *bd)
{
    eastl::vector<GVM::RHI::BindGroupLayoutEntry> common_bg_layout_entries(2);
    common_bg_layout_entries[0].binding = 0;
    common_bg_layout_entries[0].visibility = GVM::RHI::ShaderStage::Vertex | GVM::RHI::ShaderStage::Fragment;
    common_bg_layout_entries[0].buffer.type = GVM::RHI::BufferBindingType::Uniform;
    common_bg_layout_entries[0].buffer.access = GVM::RHI::StorageBufferAccess::ReadOnly;
    common_bg_layout_entries[1].binding = 1;
    common_bg_layout_entries[1].visibility = GVM::RHI::ShaderStage::Fragment;
    common_bg_layout_entries[1].sampler.type = GVM::RHI::SamplerBindingType::Filtering;

    eastl::vector<GVM::RHI::BindGroupLayoutEntry> image_bg_layout_entries(1);
    image_bg_layout_entries[0].binding = 0;
    image_bg_layout_entries[0].visibility = GVM::RHI::ShaderStage::Fragment;
    image_bg_layout_entries[0].texture.sampleType = GVM::RHI::TextureSampleType::Float;
    image_bg_layout_entries[0].texture.viewDimension = GVM::RHI::TextureViewDimension::e2D;

    GVM::RHI::BindGroupLayoutDescriptor common_bg_layout_desc = {};
    common_bg_layout_desc.entries = common_bg_layout_entries;
    GVM::RHI::BindGroupLayoutDescriptor image_bg_layout_desc = {};
    image_bg_layout_desc.entries = image_bg_layout_entries;

    return {
        bd->GVMDevice->createBindGroupLayout(common_bg_layout_desc),
        bd->GVMDevice->createBindGroupLayout(image_bg_layout_desc),
    };
}

/** Builds the alpha-blended ImGui fragment stage state. */
static GVM::RHI::FragmentState ImGui_ImplGVM_BuildFragmentState(ImGui_ImplGVM_Data *bd, const char *fragment_source)
{
    GVM::RHI::ShaderModule pixel_shader_module = ImGui_ImplGVM_CreateShaderModule(
        bd,
        "ImGuiFragmentShader",
        fragment_source,
        GVM::Plugin::Detail::ImGuiFragmentShaderSpirv,
        GVM::Plugin::Detail::ImGuiFragmentShaderSpirvWordCount);

    GVM::RHI::BlendState blend_state = {};
    blend_state.alpha.operation = GVM::RHI::BlendOperation::Add;
    blend_state.alpha.srcFactor = GVM::RHI::BlendFactor::One;
    blend_state.alpha.dstFactor = GVM::RHI::BlendFactor::OneMinusSrcAlpha;
    blend_state.color.operation = GVM::RHI::BlendOperation::Add;
    blend_state.color.srcFactor = GVM::RHI::BlendFactor::SrcAlpha;
    blend_state.color.dstFactor = GVM::RHI::BlendFactor::OneMinusSrcAlpha;

    GVM::RHI::ColorTargetState color_state = {};
    color_state.format = bd->renderTargetFormat;
    color_state.blend = blend_state;
    color_state.blendEnabled = true;
    color_state.writeMask = GVM::RHI::ColorWriteMask::All;

    GVM::RHI::FragmentState fragment_state = {};
    fragment_state.module = pixel_shader_module;
    fragment_state.entryPoint = "fragmentMain";
    fragment_state.targets = {color_state};
    return fragment_state;
}

/** Creates the Dear ImGui graphics pipeline for Metal or Vulkan. */
static GVM::RHI::RenderPipeline ImGui_ImplGVM_CreateGraphicsPipeline(
    ImGui_ImplGVM_Data *bd,
    const eastl::vector<GVM::RHI::BindGroupLayout> &bg_layouts)
{
    GVM::RHI::RenderPipelineDescriptor desc = {};
    desc.primitive.topology = GVM::RHI::PrimitiveTopology::TriangleList;
    desc.primitive.stripIndexFormat = GVM::RHI::IndexFormat::Undefined;
    desc.primitive.frontFace = GVM::RHI::FrontFace::CW;
    desc.primitive.cullMode = GVM::RHI::CullMode::None;

    GVM::RHI::PipelineLayoutDescriptor layout_desc = {};
    layout_desc.bindGroupLayouts = bg_layouts;
    desc.layout = bd->GVMDevice->createPipelineLayout(layout_desc);

    desc.vertex.module = ImGui_ImplGVM_CreateShaderModule(
        bd,
        "ImGuiVertexShader",
        kVertexShaderSrcMetal,
        GVM::Plugin::Detail::ImGuiVertexShaderSpirv,
        GVM::Plugin::Detail::ImGuiVertexShaderSpirvWordCount);
    desc.vertex.entryPoint = "vertexMain";

    eastl::vector<GVM::RHI::VertexBufferLayout> buffer_layouts(1);
    buffer_layouts[0].arrayStride = sizeof(ImDrawVert);
    buffer_layouts[0].stepMode = GVM::RHI::VertexStepMode::Vertex;
    buffer_layouts[0].attributes = {
        {GVM::RHI::VertexFormat::Float32x2, static_cast<uint64_t>(offsetof(ImDrawVert, pos)), 0},
        {GVM::RHI::VertexFormat::Float32x2, static_cast<uint64_t>(offsetof(ImDrawVert, uv)), 1},
        {GVM::RHI::VertexFormat::Unorm8x4, static_cast<uint64_t>(offsetof(ImDrawVert, col)), 2},
    };
    desc.vertex.buffers = buffer_layouts;
    desc.fragment = ImGui_ImplGVM_BuildFragmentState(bd, kFragmentShaderSrcMetal);

    if (bd->depthStencilFormat != GVM::RHI::TextureFormat::Undefined)
    {
        GVM::RHI::DepthStencilState depth_stencil_state = {};
        depth_stencil_state.format = bd->depthStencilFormat;
        depth_stencil_state.depthTestEnabled = false;
        depth_stencil_state.depthWriteEnabled = false;
        depth_stencil_state.depthCompare = GVM::RHI::CompareFunction::Always;
        desc.depthStencil = depth_stencil_state;
    }
    return bd->GVMDevice->createRenderPipeline(desc);
}

/** Creates GPU pipeline and frame uniform resources for the Dear ImGui backend. */
bool ImGui_ImplGVM_CreateDeviceObjects()
{
    ImGui_ImplGVM_Data *bd = ImGui_ImplGVM_GetBackendData();
    if (bd == nullptr || bd->GVMDevice == nullptr)
    {
        return false;
    }
    if (bd->pipelineState != nullptr)
    {
        ImGui_ImplGVM_InvalidateDeviceObjects();
    }
    eastl::vector<GVM::RHI::BindGroupLayout> bg_layouts = ImGui_ImplGVM_CreateBindGroupLayouts(bd);
    bd->pipelineState = ImGui_ImplGVM_CreateGraphicsPipeline(bd, bg_layouts);

    GVM::RHI::SamplerDescriptor sampler_desc = {};
    sampler_desc.minFilter = GVM::RHI::FilterMode::Linear;
    sampler_desc.magFilter = GVM::RHI::FilterMode::Linear;
    sampler_desc.mipmapFilter = GVM::RHI::MipmapFilterMode::Linear;
    sampler_desc.addressModeU = GVM::RHI::AddressMode::ClampToEdge;
    sampler_desc.addressModeV = GVM::RHI::AddressMode::ClampToEdge;
    sampler_desc.addressModeW = GVM::RHI::AddressMode::ClampToEdge;
    sampler_desc.maxAnisotropy = 1;
    bd->renderResources.Sampler = bd->GVMDevice->createSampler(sampler_desc);
    bd->renderResources.CommonBindGroupLayout = bg_layouts[0];
    bd->renderResources.ImageBindGroupLayout = bg_layouts[1];

    for (FrameResources &fr : bd->frameResources)
    {
        if (!ImGui_ImplGVM_EnsureFrameUniformResources(bd, &fr))
        {
            return false;
        }
    }
    return true;
}

/** Releases all GPU resources owned by the Dear ImGui backend. */
void ImGui_ImplGVM_InvalidateDeviceObjects()
{
    ImGui_ImplGVM_Data *bd = ImGui_ImplGVM_GetBackendData();
    if (bd == nullptr || bd->GVMDevice == nullptr)
    {
        return;
    }
    for (ImTextureData *tex : ImGui::GetPlatformIO().Textures)
    {
        if (tex != nullptr && tex->RefCount == 1)
        {
            ImGui_ImplGVM_DestroyTexture(bd, tex);
        }
    }

    bd->renderResources.ImageBindGroups.clear();
    bd->renderResources.CommonBindGroupLayout.reset();
    bd->renderResources.ImageBindGroupLayout.reset();
    bd->renderResources.Sampler.reset();
    bd->pipelineState.reset();

    for (FrameResources &fr : bd->frameResources)
    {
        fr.reset();
    }
}

/** Initializes the Dear ImGui GVM renderer backend. */
bool ImGui_ImplGVM_Init(ImGui_ImplGVM_InitInfo *init_info)
{
    if (init_info == nullptr || init_info->Device == nullptr || init_info->NumFramesInFlight <= 0)
    {
        return false;
    }
    ImGuiIO &io = ImGui::GetIO();
    IMGUI_CHECKVERSION();
    GVM_REQUIRE(io.BackendRendererUserData == nullptr, "ImGui_ImplGVM_Init: renderer backend already initialized.");

    ImGui_ImplGVM_Data *bd = IM_NEW(ImGui_ImplGVM_Data)();
    io.BackendRendererUserData = static_cast<void *>(bd);
    io.BackendRendererName = "imgui_impl_GVM";
    io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

    bd->initInfo = *init_info;
    bd->GVMDevice = init_info->Device;
    bd->defaultQueue = bd->GVMDevice->getMainQueue();
    bd->renderTargetFormat = init_info->RenderTargetFormat;
    bd->depthStencilFormat = init_info->DepthStencilFormat;
    bd->numFramesInFlight = static_cast<unsigned int>(init_info->NumFramesInFlight);
    bd->frameResources.resize(bd->numFramesInFlight);
    return true;
}

/** Shuts down the Dear ImGui GVM renderer backend and frees all backend state. */
void ImGui_ImplGVM_Shutdown()
{
    ImGui_ImplGVM_Data *bd = ImGui_ImplGVM_GetBackendData();
    GVM_REQUIRE(bd != nullptr, "ImGui_ImplGVM_Shutdown: no renderer backend initialized.");

    ImGuiIO &io = ImGui::GetIO();
    ImGuiPlatformIO &platform_io = ImGui::GetPlatformIO();
    ImGui_ImplGVM_InvalidateDeviceObjects();
    bd->frameResources.clear();
    bd->defaultQueue = nullptr;
    bd->GVMDevice = nullptr;

    io.BackendRendererName = nullptr;
    io.BackendRendererUserData = nullptr;
    io.BackendFlags &= ~(ImGuiBackendFlags_RendererHasVtxOffset | ImGuiBackendFlags_RendererHasTextures);
    platform_io.ClearRendererHandlers();
    IM_DELETE(bd);
}

/** Lazily initializes device objects before a Dear ImGui frame begins. */
void ImGui_ImplGVM_NewFrame()
{
    ImGui_ImplGVM_Data *bd = ImGui_ImplGVM_GetBackendData();
    if (bd != nullptr && bd->pipelineState == nullptr)
    {
        GVM_REQUIRE(ImGui_ImplGVM_CreateDeviceObjects(), "ImGui_ImplGVM_CreateDeviceObjects() failed.");
    }
}

#endif // #ifndef IMGUI_DISABLE
