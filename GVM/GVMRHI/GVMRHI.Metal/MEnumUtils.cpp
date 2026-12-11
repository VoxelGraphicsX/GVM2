#include "MEnumUtils.hpp"

#include <EASTL/array.h>
#include <GVMRHI/Private/TextureFormatTable.hpp>

namespace GVM::RHI::Metal
{
    namespace
    {
        /** GVM to Metal pixel format table indexed by TextureFormat value; PixelFormatInvalid marks unsupported formats. */
        constexpr eastl::array<MTL::PixelFormat, Private::TextureFormatCount> kPixelFormats = {
            MTL::PixelFormatInvalid,
            MTL::PixelFormatR8Unorm, MTL::PixelFormatR8Snorm, MTL::PixelFormatR8Uint, MTL::PixelFormatR8Sint,
            MTL::PixelFormatR16Uint, MTL::PixelFormatR16Sint, MTL::PixelFormatR16Float,
            MTL::PixelFormatRG8Unorm, MTL::PixelFormatRG8Snorm, MTL::PixelFormatRG8Uint, MTL::PixelFormatRG8Sint,
            MTL::PixelFormatR32Float, MTL::PixelFormatR32Uint, MTL::PixelFormatR32Sint,
            MTL::PixelFormatRG16Uint, MTL::PixelFormatRG16Sint, MTL::PixelFormatRG16Float,
            MTL::PixelFormatRGBA8Unorm, MTL::PixelFormatRGBA8Unorm_sRGB, MTL::PixelFormatRGBA8Snorm, MTL::PixelFormatRGBA8Uint, MTL::PixelFormatRGBA8Sint,
            MTL::PixelFormatBGRA8Unorm, MTL::PixelFormatBGRA8Unorm_sRGB,
            MTL::PixelFormatRGB10A2Uint, MTL::PixelFormatRGB10A2Unorm, MTL::PixelFormatRG11B10Float, MTL::PixelFormatRGB9E5Float,
            MTL::PixelFormatRG32Float, MTL::PixelFormatRG32Uint, MTL::PixelFormatRG32Sint,
            MTL::PixelFormatRGBA16Uint, MTL::PixelFormatRGBA16Sint, MTL::PixelFormatRGBA16Float,
            MTL::PixelFormatRGBA32Float, MTL::PixelFormatRGBA32Uint, MTL::PixelFormatRGBA32Sint,
            MTL::PixelFormatInvalid, MTL::PixelFormatDepth16Unorm,
            MTL::PixelFormatDepth32Float, MTL::PixelFormatInvalid,
            MTL::PixelFormatDepth32Float, MTL::PixelFormatInvalid,
            MTL::PixelFormatBC1_RGBA, MTL::PixelFormatBC1_RGBA_sRGB, MTL::PixelFormatBC2_RGBA, MTL::PixelFormatBC2_RGBA_sRGB,
            MTL::PixelFormatBC3_RGBA, MTL::PixelFormatBC3_RGBA_sRGB, MTL::PixelFormatBC4_RUnorm, MTL::PixelFormatBC4_RSnorm,
            MTL::PixelFormatBC5_RGUnorm, MTL::PixelFormatBC5_RGSnorm, MTL::PixelFormatBC6H_RGBUfloat, MTL::PixelFormatBC6H_RGBFloat,
            MTL::PixelFormatBC7_RGBAUnorm, MTL::PixelFormatBC7_RGBAUnorm_sRGB,
            MTL::PixelFormatETC2_RGB8, MTL::PixelFormatETC2_RGB8_sRGB, MTL::PixelFormatETC2_RGB8A1, MTL::PixelFormatETC2_RGB8A1_sRGB,
            MTL::PixelFormatEAC_RGBA8, MTL::PixelFormatEAC_RGBA8_sRGB,
            MTL::PixelFormatEAC_R11Unorm, MTL::PixelFormatEAC_R11Snorm, MTL::PixelFormatEAC_RG11Unorm, MTL::PixelFormatEAC_RG11Snorm,
            MTL::PixelFormatASTC_4x4_LDR, MTL::PixelFormatASTC_4x4_sRGB, MTL::PixelFormatASTC_5x4_LDR, MTL::PixelFormatASTC_5x4_sRGB,
            MTL::PixelFormatASTC_5x5_LDR, MTL::PixelFormatASTC_5x5_sRGB, MTL::PixelFormatASTC_6x5_LDR, MTL::PixelFormatASTC_6x5_sRGB,
            MTL::PixelFormatASTC_6x6_LDR, MTL::PixelFormatASTC_6x6_sRGB, MTL::PixelFormatASTC_8x5_LDR, MTL::PixelFormatASTC_8x5_sRGB,
            MTL::PixelFormatASTC_8x6_LDR, MTL::PixelFormatASTC_8x6_sRGB, MTL::PixelFormatASTC_8x8_LDR, MTL::PixelFormatASTC_8x8_sRGB,
            MTL::PixelFormatASTC_10x5_LDR, MTL::PixelFormatASTC_10x5_sRGB, MTL::PixelFormatASTC_10x6_LDR, MTL::PixelFormatASTC_10x6_sRGB,
            MTL::PixelFormatASTC_10x8_LDR, MTL::PixelFormatASTC_10x8_sRGB, MTL::PixelFormatASTC_10x10_LDR, MTL::PixelFormatASTC_10x10_sRGB,
            MTL::PixelFormatASTC_12x10_LDR, MTL::PixelFormatASTC_12x10_sRGB, MTL::PixelFormatASTC_12x12_LDR, MTL::PixelFormatASTC_12x12_sRGB,
        };

        constexpr MTL::VertexFormat kVertexFormats[] = {
            MTL::VertexFormatInvalid,
            MTL::VertexFormatUChar2, MTL::VertexFormatUChar4, MTL::VertexFormatChar2, MTL::VertexFormatChar4,
            MTL::VertexFormatUChar2Normalized, MTL::VertexFormatUChar4Normalized, MTL::VertexFormatChar2Normalized, MTL::VertexFormatChar4Normalized,
            MTL::VertexFormatUShort2, MTL::VertexFormatUShort4, MTL::VertexFormatShort2, MTL::VertexFormatShort4,
            MTL::VertexFormatUShort2Normalized, MTL::VertexFormatUShort4Normalized, MTL::VertexFormatShort2Normalized, MTL::VertexFormatShort4Normalized,
            MTL::VertexFormatHalf2, MTL::VertexFormatHalf4,
            MTL::VertexFormatFloat, MTL::VertexFormatFloat2, MTL::VertexFormatFloat3, MTL::VertexFormatFloat4,
            MTL::VertexFormatUInt, MTL::VertexFormatUInt2, MTL::VertexFormatUInt3, MTL::VertexFormatUInt4,
            MTL::VertexFormatInt, MTL::VertexFormatInt2, MTL::VertexFormatInt3, MTL::VertexFormatInt4,
        };

        constexpr MTL::BlendFactor kBlendFactors[] = {
            MTL::BlendFactorZero, MTL::BlendFactorOne, MTL::BlendFactorSourceColor, MTL::BlendFactorOneMinusSourceColor,
            MTL::BlendFactorSourceAlpha, MTL::BlendFactorOneMinusSourceAlpha, MTL::BlendFactorDestinationColor, MTL::BlendFactorOneMinusDestinationColor,
            MTL::BlendFactorDestinationAlpha, MTL::BlendFactorOneMinusDestinationAlpha, MTL::BlendFactorSourceAlphaSaturated,
            MTL::BlendFactorBlendColor, MTL::BlendFactorOneMinusBlendColor,
        };

        constexpr MTL::BlendOperation kBlendOps[] = {
            MTL::BlendOperationAdd, MTL::BlendOperationSubtract, MTL::BlendOperationReverseSubtract, MTL::BlendOperationMin, MTL::BlendOperationMax,
        };

        constexpr MTL::CompareFunction kCompareFuncs[] = {
            MTL::CompareFunctionNever, MTL::CompareFunctionLess, MTL::CompareFunctionLessEqual, MTL::CompareFunctionGreater,
            MTL::CompareFunctionGreaterEqual, MTL::CompareFunctionEqual, MTL::CompareFunctionNotEqual, MTL::CompareFunctionAlways,
        };

        constexpr MTL::TextureType kViewDimensions[] = {
            MTL::TextureType1D, MTL::TextureType2D, MTL::TextureType2DArray, MTL::TextureTypeCube, MTL::TextureTypeCubeArray, MTL::TextureType3D,
        };

        constexpr MTL::PrimitiveType kPrimitiveTypes[] = {
            MTL::PrimitiveTypePoint, MTL::PrimitiveTypeLine, MTL::PrimitiveTypeLineStrip, MTL::PrimitiveTypeTriangle, MTL::PrimitiveTypeTriangleStrip,
        };

        /** Bounds-checked enum-to-table lookup terminating on invalid index. */
        template <typename OutT, size_t N, typename InT>
        OutT lookupOrFatal(const OutT (&table)[N], InT value, uint32_t offset, const char *errMsg)
        {
            const uint32_t raw = static_cast<uint32_t>(value);
            GVM_REQUIRE(raw >= offset && raw - offset < N, errMsg);
            return table[raw - offset];
        }
    } // namespace

    MTL::ClearColor translateClearColorToMTL(const Color &c) { return MTL::ClearColor(c.r, c.g, c.b, c.a); }
    MTL::StoreAction translateStoreActionToMTL(StoreOp op) { return op == StoreOp::Store ? MTL::StoreActionStore : MTL::StoreActionDontCare; }
    NS::String *translateStringToNSString(const eastl::string &str) { return NS::String::string(str.c_str(), NS::UTF8StringEncoding); }

    MTL::LoadAction translateLoadActionToMTL(LoadOp op)
    {
        constexpr MTL::LoadAction kMap[] = {MTL::LoadActionDontCare, MTL::LoadActionClear, MTL::LoadActionLoad};
        return lookupOrFatal(kMap, op, 0u, "Unsupported load action.");
    }

    MTL::PixelFormat translateTextureFormatToMTL(TextureFormat format)
    {
        const uint32_t idx = static_cast<uint32_t>(format);
        GVM_REQUIRE(idx < Private::TextureFormatCount && kPixelFormats[idx] != MTL::PixelFormatInvalid,
            "Unsupported texture format.");
        return kPixelFormats[idx];
    }

    TextureFormat translateMTLTextureFormatToGVM(MTL::PixelFormat format)
    {
        GVM_REQUIRE(format != MTL::PixelFormatInvalid, "Unsupported Metal pixel format.");
        constexpr uint32_t lastIdx = static_cast<uint32_t>(TextureFormat::Depth32FloatStencil8);
        for (uint32_t i = 1u; i <= lastIdx; ++i)
        {
            const auto candidate = static_cast<TextureFormat>(i);
            if (candidate != TextureFormat::Depth24Plus && kPixelFormats[i] == format)
            {
                return candidate;
            }
        }
        GVM_FATAL("Unsupported Metal pixel format.");
    }

    MTL::TextureType translateTextureViewDimensionToMTL(TextureViewDimension d) { return lookupOrFatal(kViewDimensions, d, 1u, "Unsupported texture view dimension."); }

    MTL::TextureType translateTextureDimensionToMTL(TextureDimension dimension, uint32_t arrayLayers)
    {
        if (dimension == TextureDimension::e1D)
        {
            return MTL::TextureType1D;
        }
        if (dimension == TextureDimension::e2D)
        {
            return arrayLayers > 1u ? MTL::TextureType2DArray : MTL::TextureType2D;
        }
        if (dimension == TextureDimension::e3D)
        {
            return MTL::TextureType3D;
        }
        GVM_FATAL("Unsupported texture dimension.");
    }

    MTL::TextureUsage translateTextureUsageToMTL(TextureUsageFlags usage)
    {
        MTL::TextureUsage mtlUsage = MTL::TextureUsageUnknown;
        if ((usage & TextureUsage::TextureBinding) != 0u)
        {
            mtlUsage |= MTL::TextureUsageShaderRead;
        }
        if ((usage & TextureUsage::StorageBinding) != 0u)
        {
            mtlUsage |= MTL::TextureUsageShaderWrite | MTL::TextureUsageShaderRead;
        }
        if ((usage & TextureUsage::RenderAttachment) != 0u)
        {
            mtlUsage |= MTL::TextureUsageRenderTarget;
        }
        return mtlUsage;
    }

    MTL::BlendFactor translateBlendFactorToMTL(BlendFactor f) { return lookupOrFatal(kBlendFactors, f, 0u, "Unsupported blend factor."); }
    MTL::BlendOperation translateBlendOperationToMTL(BlendOperation op) { return lookupOrFatal(kBlendOps, op, 0u, "Unsupported blend operation."); }

    MTL::ColorWriteMask translateColorWriteMaskToMTL(ColorWriteMaskFlags mask)
    {
        MTL::ColorWriteMask result = MTL::ColorWriteMaskNone;
        if ((mask & ColorWriteMask::Red) != 0u)
        {
            result |= MTL::ColorWriteMaskRed;
        }
        if ((mask & ColorWriteMask::Green) != 0u)
        {
            result |= MTL::ColorWriteMaskGreen;
        }
        if ((mask & ColorWriteMask::Blue) != 0u)
        {
            result |= MTL::ColorWriteMaskBlue;
        }
        if ((mask & ColorWriteMask::Alpha) != 0u)
        {
            result |= MTL::ColorWriteMaskAlpha;
        }
        return result;
    }

    MTL::CompareFunction translateCompareFunctionToMTL(CompareFunction fn) { return lookupOrFatal(kCompareFuncs, fn, 1u, "Unsupported compare function."); }

    MTL::VertexStepFunction translateVertexStepModeToMTL(VertexStepMode mode)
    {
        constexpr MTL::VertexStepFunction kMap[] = {MTL::VertexStepFunctionPerVertex, MTL::VertexStepFunctionPerInstance};
        return lookupOrFatal(kMap, mode, 0u, "Unsupported vertex step mode.");
    }

    MTL::VertexFormat translateVertexFormatToMTL(VertexFormat format)
    {
        const MTL::VertexFormat result = lookupOrFatal(kVertexFormats, format, 0u, "Unsupported vertex format.");
        GVM_REQUIRE(result != MTL::VertexFormatInvalid, "Unsupported vertex format.");
        return result;
    }

    MTL::IndexType translateIndexFormatToMTL(IndexFormat format)
    {
        constexpr MTL::IndexType kMap[] = {MTL::IndexTypeUInt16, MTL::IndexTypeUInt32};
        return lookupOrFatal(kMap, format, 1u, "Unsupported index format.");
    }

    MTL::SamplerMinMagFilter translateSamplerFilterToMTL(FilterMode filter)
    {
        constexpr MTL::SamplerMinMagFilter kMap[] = {MTL::SamplerMinMagFilterNearest, MTL::SamplerMinMagFilterLinear};
        return lookupOrFatal(kMap, filter, 0u, "Unsupported filter mode.");
    }

    MTL::SamplerMipFilter translateSamplerMipFilterToMTL(MipmapFilterMode filter)
    {
        constexpr MTL::SamplerMipFilter kMap[] = {MTL::SamplerMipFilterNearest, MTL::SamplerMipFilterLinear};
        return lookupOrFatal(kMap, filter, 0u, "Unsupported mipmap filter mode.");
    }

    MTL::SamplerAddressMode translateAddressModeToMTL(AddressMode mode)
    {
        constexpr MTL::SamplerAddressMode kMap[] = {MTL::SamplerAddressModeRepeat, MTL::SamplerAddressModeMirrorRepeat, MTL::SamplerAddressModeClampToEdge};
        return lookupOrFatal(kMap, mode, 0u, "Unsupported address mode.");
    }

    MTL::ResourceUsage translateStorageTextureAccessToMTL(StorageTextureAccess access)
    {
        constexpr MTL::ResourceUsage kMap[] = {MTL::ResourceUsageWrite, MTL::ResourceUsageRead, MTL::ResourceUsageRead | MTL::ResourceUsageWrite};
        return lookupOrFatal(kMap, access, 1u, "Unsupported storage texture access.");
    }

    MTL::ResourceUsage translateStorageBufferAccessToMTL(StorageBufferAccess access)
    {
        constexpr MTL::ResourceUsage kMap[] = {MTL::ResourceUsageWrite, MTL::ResourceUsageRead, MTL::ResourceUsageRead | MTL::ResourceUsageWrite};
        return lookupOrFatal(kMap, access, 1u, "Unsupported storage buffer access.");
    }

    MTL::CullMode translateCullMode(CullMode cullMode)
    {
        return cullMode == CullMode::Front ? MTL::CullModeFront : (cullMode == CullMode::Back ? MTL::CullModeBack : MTL::CullModeNone);
    }

    MTL::PrimitiveType translatePrimitiveTopologyToMTL(PrimitiveTopology topology)
    {
        GVM_REQUIRE(topology != PrimitiveTopology::PatchList,
            "Metal backend does not yet support PrimitiveTopology::PatchList in render draw paths.");
        return lookupOrFatal(kPrimitiveTypes, topology, 0u, "Unsupported primitive topology.");
    }

    MTL::Winding translateFrontFaceToMTL(FrontFace frontFace)
    {
        constexpr MTL::Winding kMap[] = {MTL::WindingCounterClockwise, MTL::WindingClockwise};
        return lookupOrFatal(kMap, frontFace, 0u, "Unsupported front face.");
    }
} // namespace GVM::RHI::Metal
