#pragma once

#include <CodeGen/UGLIR/UGLIRCore.hpp>

#include <string_view>

namespace UGLC::CodeGen::UGLIR
{
    /** Single-source descriptor row for one UGLIR TextureFormat value across UGLIR, SPIR-V, and MSL. */
    struct TextureFormatDescriptor
    {
        TextureFormat format;
        const char *token;
        const char *aliasToken;
        const char *valueType;
        const char *framebufferType;
        const char *mslFramebufferType;
        const char *mslSampledScalarType;
        const char *mslStorageScalarType;
        bool supportsStorageTexture;
    };

    /** Complete single-source table covering every UGLIR TextureFormat value. */
    inline constexpr TextureFormatDescriptor kTextureFormatTable[] = {
        {TextureFormat::R8Unorm, "R8Unorm", nullptr, "float", "half", "half", "half", "half", true},
        {TextureFormat::R8Snorm, "R8Snorm", nullptr, "float", "half", "half", "half", "half", true},
        {TextureFormat::R8Uint, "R8Uint", nullptr, "uint", "uint", "ushort", "uint", "uint", true},
        {TextureFormat::R8Sint, "R8Sint", nullptr, "int", "int", "short", "int", "int", true},
        {TextureFormat::R16Unorm, "R16Unorm", nullptr, "float", "half", "half", "half", "half", true},
        {TextureFormat::R16Snorm, "R16Snorm", nullptr, "float", "half", "half", "half", "half", true},
        {TextureFormat::R16Uint, "R16Uint", nullptr, "uint", "uint", "ushort", "uint", "uint", true},
        {TextureFormat::R16Sint, "R16Sint", nullptr, "int", "int", "short", "int", "int", true},
        {TextureFormat::R16Float, "R16Float", nullptr, "float", "half", "half", "half", "half", true},
        {TextureFormat::R32Float, "R32Float", nullptr, "float", "float", "float", "float", "float", true},
        {TextureFormat::R32Uint, "R32Uint", nullptr, "uint", "uint", "uint", "uint", "uint", true},
        {TextureFormat::R32Sint, "R32Sint", nullptr, "int", "int", "int", "int", "int", true},
        {TextureFormat::RG8Unorm, "RG8Unorm", nullptr, "float2", "half2", "half2", "half", "half", true},
        {TextureFormat::RG8Snorm, "RG8Snorm", nullptr, "float2", "half2", "half2", "half", "half", true},
        {TextureFormat::RG8Uint, "RG8Uint", nullptr, "uint2", "uint2", "ushort2", "uint", "uint", true},
        {TextureFormat::RG8Sint, "RG8Sint", nullptr, "int2", "int2", "short2", "int", "int", true},
        {TextureFormat::RG16Unorm, "RG16Unorm", nullptr, "float2", "half2", "half2", "half", "half", true},
        {TextureFormat::RG16Snorm, "RG16Snorm", nullptr, "float2", "half2", "half2", "half", "half", true},
        {TextureFormat::RG16Uint, "RG16Uint", nullptr, "uint2", "uint2", "ushort2", "uint", "uint", true},
        {TextureFormat::RG16Sint, "RG16Sint", nullptr, "int2", "int2", "short2", "int", "int", true},
        {TextureFormat::RG16Float, "RG16Float", nullptr, "float2", "half2", "half2", "half", "half", true},
        {TextureFormat::RG32Float, "RG32Float", nullptr, "float2", "float2", "float2", "float", "float", true},
        {TextureFormat::RG32Uint, "RG32Uint", nullptr, "uint2", "uint2", "uint2", "uint", "uint", true},
        {TextureFormat::RG32Sint, "RG32Sint", nullptr, "int2", "int2", "int2", "int", "int", true},
        {TextureFormat::RG11B10Ufloat, "RG11B10Ufloat", nullptr, "float3", "half3", "half3", "half", "half", true},
        {TextureFormat::RGB9E5Ufloat, "RGB9E5Ufloat", nullptr, "float4", "half4", "half4", "half", nullptr, false},
        {TextureFormat::RGB10A2Uint, "RGB10A2Uint", nullptr, "uint4", "uint4", "uint4", "uint", "uint", true},
        {TextureFormat::RGB10A2Unorm, "RGB10A2Unorm", nullptr, "float4", "half4", "half4", "half", "half", true},
        {TextureFormat::RGBA8Unorm, "RGBA8Unorm", nullptr, "float4", "half4", "half4", "half", "half", true},
        {TextureFormat::RGBA8UnormSrgb, "RGBA8UnormSrgb", "RGBA8Unorm_sRGB", "float4", "half4", "half4", "half", "half", false},
        {TextureFormat::RGBA8Snorm, "RGBA8Snorm", nullptr, "float4", "half4", "half4", "half", "half", true},
        {TextureFormat::RGBA8Uint, "RGBA8Uint", nullptr, "uint4", "uint4", "ushort4", "uint", "uint", true},
        {TextureFormat::RGBA8Sint, "RGBA8Sint", nullptr, "int4", "int4", "short4", "int", "int", true},
        {TextureFormat::BGRA8Unorm, "BGRA8Unorm", nullptr, "float4", "half4", "half4", "half", "half", false},
        {TextureFormat::BGRA8UnormSrgb, "BGRA8UnormSrgb", "BGRA8Unorm_sRGB", "float4", "half4", "half4", "half", "half", false},
        {TextureFormat::RGBA16Uint, "RGBA16Uint", nullptr, "uint4", "uint4", "ushort4", "uint", "uint", true},
        {TextureFormat::RGBA16Sint, "RGBA16Sint", nullptr, "int4", "int4", "short4", "int", "int", true},
        {TextureFormat::RGBA16Float, "RGBA16Float", nullptr, "float4", "half4", "half4", "half", "half", true},
        {TextureFormat::RGBA32Float, "RGBA32Float", nullptr, "float4", "float4", "float4", "float", "float", true},
        {TextureFormat::RGBA32Uint, "RGBA32Uint", nullptr, "uint4", "uint4", "uint4", "uint", "uint", true},
        {TextureFormat::RGBA32Sint, "RGBA32Sint", nullptr, "int4", "int4", "int4", "int", "int", true},
        {TextureFormat::ASTC4x4Unorm, "ASTC4x4Unorm", nullptr, "float4", "half4", nullptr, "half", nullptr, false},
        {TextureFormat::Depth16Unorm, "Depth16Unorm", nullptr, "float", "half", "half", "half", "half", false},
        {TextureFormat::Depth32Float, "Depth32Float", nullptr, "float", "float", "float", "float", "float", false},
        {TextureFormat::PreferredSwapchain, "PreferredSwapchain", nullptr, "float4", "half4", "half4", "half", "half", false},
    };

    /** Finds the descriptor row for a TextureFormat enum value, or nullptr for Unknown. */
    inline const TextureFormatDescriptor *findTextureFormatDescriptor(TextureFormat format) noexcept
    {
        for (const TextureFormatDescriptor &entry : kTextureFormatTable)
        {
            if (entry.format == format)
            {
                return &entry;
            }
        }
        return nullptr;
    }

    /** Finds the descriptor row for an unqualified or qualified UGL::TextureFormat token, or nullptr if unknown. */
    inline const TextureFormatDescriptor *findTextureFormatDescriptorByToken(std::string_view token) noexcept
    {
        if (const size_t sep = token.rfind("::"); sep != std::string_view::npos)
        {
            token.remove_prefix(sep + 2u);
        }
        for (const TextureFormatDescriptor &entry : kTextureFormatTable)
        {
            if (token == entry.token || (entry.aliasToken != nullptr && token == entry.aliasToken))
            {
                return &entry;
            }
        }
        return nullptr;
    }

    /** Returns true when a TextureFormat enum value has both SPIR-V image-format and MSL storage lowering. */
    inline bool isSupportedStorageTextureFormat(TextureFormat format) noexcept
    {
        const TextureFormatDescriptor *descriptor = findTextureFormatDescriptor(format);
        return descriptor != nullptr && descriptor->supportsStorageTexture && descriptor->mslStorageScalarType != nullptr;
    }

    /** Returns true when a qualified or unqualified UGL::TextureFormat token supports read-write storage textures. */
    inline bool isSupportedStorageTextureFormatToken(std::string_view token) noexcept
    {
        const TextureFormatDescriptor *descriptor = findTextureFormatDescriptorByToken(token);
        return descriptor != nullptr && descriptor->supportsStorageTexture && descriptor->mslStorageScalarType != nullptr;
    }
} // namespace UGLC::CodeGen::UGLIR
