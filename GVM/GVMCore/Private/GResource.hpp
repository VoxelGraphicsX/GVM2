#pragma once
#include <GVMRHI/GVMRHI.hpp>
namespace GVM::Core
{

struct GVM_CORE_API ColorAttachment : public GVM::RHI::RenderPassColorAttachment
{
    ColorAttachment() = default;
    ColorAttachment(const GVM::RHI::TextureView &textureView);
    ColorAttachment &operator=(const GVM::RHI::TextureView &textureView);
};

struct GVM_CORE_API DepthStencilAttachment : public GVM::RHI::RenderPassDepthStencilAttachment
{
    DepthStencilAttachment() = default;
    DepthStencilAttachment(const GVM::RHI::TextureView &textureView);
    DepthStencilAttachment &operator=(const GVM::RHI::TextureView &textureView);
};

enum class PixelLocalAccess
{
    ReadOnly = 0x00000000,
    WriteOnly = 0x00000001,
    ReadWrite = 0x00000002,
    Force32 = 0x7FFFFFFF
};

enum class PixelLocalStorage
{
    Transient = 0x00000000,
    Persistent = 0x00000001,
    Force32 = 0x7FFFFFFF
};

enum class PixelLocalLoad
{
    DontCare = 0x00000000,
    Clear = 0x00000001,
    Load = 0x00000002,
    Force32 = 0x7FFFFFFF
};

enum class PixelLocalStore
{
    Discard = 0x00000000,
    Store = 0x00000001,
    Force32 = 0x7FFFFFFF
};

struct GVM_CORE_API PixelLocalColorAttachment : public ColorAttachment
{
    PixelLocalColorAttachment()
    {
        pixelLocal = true;
    }
    PixelLocalColorAttachment(const GVM::RHI::TextureView &textureView);
    PixelLocalColorAttachment &operator=(const GVM::RHI::TextureView &textureView);
};

struct GVM_CORE_API PixelLocalDepthAttachment : public DepthStencilAttachment
{
    PixelLocalDepthAttachment()
    {
        pixelLocal = true;
    }
    PixelLocalDepthAttachment(const GVM::RHI::TextureView &textureView);
    PixelLocalDepthAttachment &operator=(const GVM::RHI::TextureView &textureView);
};

} // namespace GVM::Core
