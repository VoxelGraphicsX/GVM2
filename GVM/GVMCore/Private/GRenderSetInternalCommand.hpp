#pragma once
#include <EASTL/RefCountedObject.h>
#include <EASTL/intrusive_ptr.h>
#include <EASTL/string.h>
#include <EASTL/vector.h>
#include <GVMCore/Public/GRenderSetCommand.hpp>
#include <GVMCore/Public/GVMCore.Defines.hpp>
#include "RenderSetViewData.hpp"

namespace GVM::Core
{
    struct RenderSetTextureComponentTextureCopyCommand
    {
        eastl::string textureName;
        GVM::RHI::Texture targetTexture;
        GVM::RHI::TextureFormat format;
        uint32_t width = 0;
        uint32_t height = 0;
        RHI::Buffer stagingBuffer;
        uint32_t stagingBufferOffset = 0;
        uint32_t copyByteSize = 0;
        eastl::vector<uint64_t> mipmapOffsetBytes;
    };

    struct RenderSetTextureComponentCopyCommand
    {
        RenderComponentHandle textureComponentHandle = 0;
        eastl::vector<RenderSetTextureComponentTextureCopyCommand> textures;
    };

    struct RenderComponentIndexCopyInfo
    {
        uint32_t GPUBufferDstOffset = 0;
        uint32_t CPUDataSrcOffset = 0;
        uint32_t size = 0;
    };
} // namespace GVM::Core
