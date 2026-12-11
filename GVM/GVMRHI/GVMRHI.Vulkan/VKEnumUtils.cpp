#include "VKEnumUtils.hpp"

#include <EASTL/array.h>
#include <GVMRHI/Private/TextureFormatTable.hpp>

namespace GVM::RHI::Vulkan
{
    namespace
    {
        /** Maps one GVM bitmask flag to a Vulkan flag bit. */
        template <typename DstFlags>
        struct FlagBitMapping
        {
            Flags srcMask;
            DstFlags dstBit;
        };

        /** Maps one GVM enum enumerator to its Vulkan equivalent. */
        template <typename SrcEnum, typename DstEnum>
        struct EnumMapping
        {
            SrcEnum src;
            DstEnum dst;
        };

        /** Translates a GVM bitmask into Vulkan flags using a static mapping table. */
        template <typename DstFlags, size_t N>
        DstFlags mapFlags(Flags src, const FlagBitMapping<DstFlags> (&table)[N]) noexcept
        {
            DstFlags flags{};
            for (const auto &entry : table)
            {
                if ((src & entry.srcMask) != 0u)
                {
                    flags |= entry.dstBit;
                }
            }
            return flags;
        }

        /** Looks up a GVM enum in a static mapping table, throwing errorMessage when absent. */
        template <typename SrcEnum, typename DstEnum, size_t N>
        DstEnum mapEnum(SrcEnum src, const EnumMapping<SrcEnum, DstEnum> (&table)[N], const char *errorMessage)
        {
            for (const auto &entry : table)
            {
                if (entry.src == src)
                {
                    return entry.dst;
                }
            }
            GVM_FATAL(errorMessage);
        }

        /** GVM to Vulkan pixel format table indexed by TextureFormat value; eUndefined marks unsupported formats. */
        constexpr eastl::array<vk::Format, Private::TextureFormatCount> VKTextureFormatTable = {
            vk::Format::eUndefined, vk::Format::eR8Unorm, vk::Format::eR8Snorm, vk::Format::eR8Uint,
            vk::Format::eR8Sint, vk::Format::eR16Uint, vk::Format::eR16Sint, vk::Format::eR16Sfloat,
            vk::Format::eR8G8Unorm, vk::Format::eR8G8Snorm, vk::Format::eR8G8Uint, vk::Format::eR8G8Sint,
            vk::Format::eR32Sfloat, vk::Format::eR32Uint, vk::Format::eR32Sint, vk::Format::eR16G16Uint,
            vk::Format::eR16G16Sint, vk::Format::eR16G16Sfloat, vk::Format::eR8G8B8A8Unorm, vk::Format::eR8G8B8A8Srgb,
            vk::Format::eR8G8B8A8Snorm, vk::Format::eR8G8B8A8Uint, vk::Format::eR8G8B8A8Sint, vk::Format::eB8G8R8A8Unorm,
            vk::Format::eB8G8R8A8Srgb, vk::Format::eA2B10G10R10UintPack32, vk::Format::eA2B10G10R10UnormPack32, vk::Format::eB10G11R11UfloatPack32,
            vk::Format::eE5B9G9R9UfloatPack32, vk::Format::eR32G32Sfloat, vk::Format::eR32G32Uint, vk::Format::eR32G32Sint,
            vk::Format::eR16G16B16A16Uint, vk::Format::eR16G16B16A16Sint, vk::Format::eR16G16B16A16Sfloat, vk::Format::eR32G32B32A32Sfloat,
            vk::Format::eR32G32B32A32Uint, vk::Format::eR32G32B32A32Sint, vk::Format::eUndefined, vk::Format::eD16Unorm,
            vk::Format::eD32Sfloat, vk::Format::eUndefined, vk::Format::eD32Sfloat, vk::Format::eUndefined,
            vk::Format::eBc1RgbaUnormBlock, vk::Format::eBc1RgbaSrgbBlock, vk::Format::eBc2UnormBlock, vk::Format::eBc2SrgbBlock,
            vk::Format::eBc3UnormBlock, vk::Format::eBc3SrgbBlock, vk::Format::eBc4UnormBlock, vk::Format::eBc4SnormBlock,
            vk::Format::eBc5UnormBlock, vk::Format::eBc5SnormBlock, vk::Format::eBc6HUfloatBlock, vk::Format::eBc6HSfloatBlock,
            vk::Format::eBc7UnormBlock, vk::Format::eBc7SrgbBlock, vk::Format::eEtc2R8G8B8UnormBlock, vk::Format::eEtc2R8G8B8SrgbBlock,
            vk::Format::eEtc2R8G8B8A1UnormBlock, vk::Format::eEtc2R8G8B8A1SrgbBlock, vk::Format::eEtc2R8G8B8A8UnormBlock, vk::Format::eEtc2R8G8B8A8SrgbBlock,
            vk::Format::eEacR11UnormBlock, vk::Format::eEacR11SnormBlock, vk::Format::eEacR11G11UnormBlock, vk::Format::eEacR11G11SnormBlock,
            vk::Format::eAstc4x4UnormBlock, vk::Format::eAstc4x4SrgbBlock, vk::Format::eAstc5x4UnormBlock, vk::Format::eAstc5x4SrgbBlock,
            vk::Format::eAstc5x5UnormBlock, vk::Format::eAstc5x5SrgbBlock, vk::Format::eAstc6x5UnormBlock, vk::Format::eAstc6x5SrgbBlock,
            vk::Format::eAstc6x6UnormBlock, vk::Format::eAstc6x6SrgbBlock, vk::Format::eAstc8x5UnormBlock, vk::Format::eAstc8x5SrgbBlock,
            vk::Format::eAstc8x6UnormBlock, vk::Format::eAstc8x6SrgbBlock, vk::Format::eAstc8x8UnormBlock, vk::Format::eAstc8x8SrgbBlock,
            vk::Format::eAstc10x5UnormBlock, vk::Format::eAstc10x5SrgbBlock, vk::Format::eAstc10x6UnormBlock, vk::Format::eAstc10x6SrgbBlock,
            vk::Format::eAstc10x8UnormBlock, vk::Format::eAstc10x8SrgbBlock, vk::Format::eAstc10x10UnormBlock, vk::Format::eAstc10x10SrgbBlock,
            vk::Format::eAstc12x10UnormBlock, vk::Format::eAstc12x10SrgbBlock, vk::Format::eAstc12x12UnormBlock, vk::Format::eAstc12x12SrgbBlock,
        };

        /** Translates a GVM vertex attribute format to its Vulkan VkFormat equivalent. */
        vk::Format translateVertexFormat(VertexFormat format)
        {
            static constexpr EnumMapping<VertexFormat, vk::Format> table[] = {
                {VertexFormat::Uint8x2, vk::Format::eR8G8Uint}, {VertexFormat::Uint8x4, vk::Format::eR8G8B8A8Uint},
                {VertexFormat::Sint8x2, vk::Format::eR8G8Sint}, {VertexFormat::Sint8x4, vk::Format::eR8G8B8A8Sint},
                {VertexFormat::Unorm8x2, vk::Format::eR8G8Unorm}, {VertexFormat::Unorm8x4, vk::Format::eR8G8B8A8Unorm},
                {VertexFormat::Snorm8x2, vk::Format::eR8G8Snorm}, {VertexFormat::Snorm8x4, vk::Format::eR8G8B8A8Snorm},
                {VertexFormat::Uint16x2, vk::Format::eR16G16Uint}, {VertexFormat::Uint16x4, vk::Format::eR16G16B16A16Uint},
                {VertexFormat::Sint16x2, vk::Format::eR16G16Sint}, {VertexFormat::Sint16x4, vk::Format::eR16G16B16A16Sint},
                {VertexFormat::Unorm16x2, vk::Format::eR16G16Unorm}, {VertexFormat::Unorm16x4, vk::Format::eR16G16B16A16Unorm},
                {VertexFormat::Snorm16x2, vk::Format::eR16G16Snorm}, {VertexFormat::Snorm16x4, vk::Format::eR16G16B16A16Snorm},
                {VertexFormat::Float16x2, vk::Format::eR16G16Sfloat}, {VertexFormat::Float16x4, vk::Format::eR16G16B16A16Sfloat},
                {VertexFormat::Float32, vk::Format::eR32Sfloat}, {VertexFormat::Float32x2, vk::Format::eR32G32Sfloat},
                {VertexFormat::Float32x3, vk::Format::eR32G32B32Sfloat}, {VertexFormat::Float32x4, vk::Format::eR32G32B32A32Sfloat},
                {VertexFormat::Uint32, vk::Format::eR32Uint}, {VertexFormat::Uint32x2, vk::Format::eR32G32Uint},
                {VertexFormat::Uint32x3, vk::Format::eR32G32B32Uint}, {VertexFormat::Uint32x4, vk::Format::eR32G32B32A32Uint},
                {VertexFormat::Sint32, vk::Format::eR32Sint}, {VertexFormat::Sint32x2, vk::Format::eR32G32Sint},
                {VertexFormat::Sint32x3, vk::Format::eR32G32B32Sint}, {VertexFormat::Sint32x4, vk::Format::eR32G32B32A32Sint},
            };
            return mapEnum(format, table, "VKEnumUtils: unsupported vertex format.");
        }
    } // namespace

    vk::BufferUsageFlags translateBufferUsage(BufferUsageFlags usage)
    {
        static constexpr FlagBitMapping<vk::BufferUsageFlags> table[] = {
            {BufferUsage::CopySrc | BufferUsage::MapWrite, vk::BufferUsageFlagBits::eTransferSrc},
            {BufferUsage::CopyDst | BufferUsage::MapRead | BufferUsage::QueryResolve, vk::BufferUsageFlagBits::eTransferDst},
            {BufferUsage::Vertex, vk::BufferUsageFlagBits::eVertexBuffer},
            {BufferUsage::Index, vk::BufferUsageFlagBits::eIndexBuffer},
            {BufferUsage::Uniform, vk::BufferUsageFlagBits::eUniformBuffer},
            {BufferUsage::Storage, vk::BufferUsageFlagBits::eStorageBuffer},
            {BufferUsage::Indirect, vk::BufferUsageFlagBits::eIndirectBuffer},
        };
        return mapFlags(usage, table);
    }

    vk::ImageUsageFlags translateTextureUsage(TextureUsageFlags usage, TextureFormat format)
    {
        static constexpr FlagBitMapping<vk::ImageUsageFlags> table[] = {
            {TextureUsage::CopySrc, vk::ImageUsageFlagBits::eTransferSrc},
            {TextureUsage::CopyDst, vk::ImageUsageFlagBits::eTransferDst},
            {TextureUsage::TextureBinding, vk::ImageUsageFlagBits::eSampled},
            {TextureUsage::StorageBinding, vk::ImageUsageFlagBits::eStorage},
            {TextureUsage::PixelLocalAttachment, vk::ImageUsageFlagBits::eInputAttachment},
        };
        vk::ImageUsageFlags flags = mapFlags(usage, table);
        if ((usage & TextureUsage::RenderAttachment) != 0u)
        {
            flags |= isDepthStencilFormat(format) ? vk::ImageUsageFlagBits::eDepthStencilAttachment : vk::ImageUsageFlagBits::eColorAttachment;
        }
        return flags;
    }

    vk::Format translateTextureFormat(TextureFormat format)
    {
        const uint32_t index = static_cast<uint32_t>(format);
        GVM_REQUIRE(index < Private::TextureFormatCount && VKTextureFormatTable[index] != vk::Format::eUndefined,
            "VKEnumUtils: unsupported texture format for Vulkan.");
        return VKTextureFormatTable[index];
    }

    vk::ImageType translateTextureDimension(TextureDimension dimension)
    {
        static constexpr EnumMapping<TextureDimension, vk::ImageType> table[] = {
            {TextureDimension::e1D, vk::ImageType::e1D}, {TextureDimension::e2D, vk::ImageType::e2D}, {TextureDimension::e3D, vk::ImageType::e3D},
        };
        return mapEnum(dimension, table, "VKEnumUtils: unsupported texture dimension.");
    }

    vk::ImageViewType translateTextureViewDimension(TextureViewDimension dimension)
    {
        static constexpr EnumMapping<TextureViewDimension, vk::ImageViewType> table[] = {
            {TextureViewDimension::e1D, vk::ImageViewType::e1D}, {TextureViewDimension::e2D, vk::ImageViewType::e2D},
            {TextureViewDimension::e2DArray, vk::ImageViewType::e2DArray}, {TextureViewDimension::Cube, vk::ImageViewType::eCube},
            {TextureViewDimension::CubeArray, vk::ImageViewType::eCubeArray}, {TextureViewDimension::e3D, vk::ImageViewType::e3D},
        };
        return mapEnum(dimension, table, "VKEnumUtils: unsupported texture view dimension.");
    }

    vk::Filter translateFilter(FilterMode filter)
    {
        static constexpr EnumMapping<FilterMode, vk::Filter> table[] = {
            {FilterMode::Nearest, vk::Filter::eNearest}, {FilterMode::Linear, vk::Filter::eLinear},
        };
        return mapEnum(filter, table, "VKEnumUtils: unsupported filter mode.");
    }

    vk::SamplerMipmapMode translateMipmapFilter(MipmapFilterMode filter)
    {
        static constexpr EnumMapping<MipmapFilterMode, vk::SamplerMipmapMode> table[] = {
            {MipmapFilterMode::Nearest, vk::SamplerMipmapMode::eNearest}, {MipmapFilterMode::Linear, vk::SamplerMipmapMode::eLinear},
        };
        return mapEnum(filter, table, "VKEnumUtils: unsupported mipmap filter mode.");
    }

    vk::SamplerAddressMode translateAddressMode(AddressMode mode)
    {
        static constexpr EnumMapping<AddressMode, vk::SamplerAddressMode> table[] = {
            {AddressMode::Repeat, vk::SamplerAddressMode::eRepeat},
            {AddressMode::MirrorRepeat, vk::SamplerAddressMode::eMirroredRepeat},
            {AddressMode::ClampToEdge, vk::SamplerAddressMode::eClampToEdge},
        };
        return mapEnum(mode, table, "VKEnumUtils: unsupported address mode.");
    }

    vk::CompareOp translateCompareFunction(CompareFunction function)
    {
        static constexpr EnumMapping<CompareFunction, vk::CompareOp> table[] = {
            {CompareFunction::Undefined, vk::CompareOp::eAlways}, {CompareFunction::Never, vk::CompareOp::eNever},
            {CompareFunction::Less, vk::CompareOp::eLess}, {CompareFunction::LessEqual, vk::CompareOp::eLessOrEqual},
            {CompareFunction::Greater, vk::CompareOp::eGreater}, {CompareFunction::GreaterEqual, vk::CompareOp::eGreaterOrEqual},
            {CompareFunction::Equal, vk::CompareOp::eEqual}, {CompareFunction::NotEqual, vk::CompareOp::eNotEqual},
            {CompareFunction::Always, vk::CompareOp::eAlways},
        };
        return mapEnum(function, table, "VKEnumUtils: unsupported compare function.");
    }

    vk::VertexInputRate translateVertexStepMode(VertexStepMode mode)
    {
        static constexpr EnumMapping<VertexStepMode, vk::VertexInputRate> table[] = {
            {VertexStepMode::Vertex, vk::VertexInputRate::eVertex},
            {VertexStepMode::VertexBufferNotUsed, vk::VertexInputRate::eVertex},
            {VertexStepMode::Instance, vk::VertexInputRate::eInstance},
        };
        return mapEnum(mode, table, "VKEnumUtils: unsupported vertex step mode.");
    }

    vk::VertexInputAttributeDescription translateVertexAttribute(const VertexAttribute &attribute, uint32_t binding)
    {
        return vk::VertexInputAttributeDescription{
            attribute.shaderLocation, binding, translateVertexFormat(attribute.format), static_cast<uint32_t>(attribute.offset)};
    }

    vk::PrimitiveTopology translatePrimitiveTopology(PrimitiveTopology topology)
    {
        static constexpr EnumMapping<PrimitiveTopology, vk::PrimitiveTopology> table[] = {
            {PrimitiveTopology::PointList, vk::PrimitiveTopology::ePointList}, {PrimitiveTopology::LineList, vk::PrimitiveTopology::eLineList},
            {PrimitiveTopology::LineStrip, vk::PrimitiveTopology::eLineStrip}, {PrimitiveTopology::TriangleList, vk::PrimitiveTopology::eTriangleList},
            {PrimitiveTopology::TriangleStrip, vk::PrimitiveTopology::eTriangleStrip}, {PrimitiveTopology::PatchList, vk::PrimitiveTopology::ePatchList},
        };
        return mapEnum(topology, table, "VKEnumUtils: unsupported primitive topology.");
    }

    vk::FrontFace translateFrontFace(FrontFace frontFace)
    {
        static constexpr EnumMapping<FrontFace, vk::FrontFace> table[] = {
            {FrontFace::CCW, vk::FrontFace::eCounterClockwise}, {FrontFace::CW, vk::FrontFace::eClockwise},
        };
        return mapEnum(frontFace, table, "VKEnumUtils: unsupported front face.");
    }

    vk::CullModeFlags translateCullMode(CullMode cullMode)
    {
        static constexpr EnumMapping<CullMode, vk::CullModeFlags> table[] = {
            {CullMode::None, vk::CullModeFlagBits::eNone}, {CullMode::Front, vk::CullModeFlagBits::eFront}, {CullMode::Back, vk::CullModeFlagBits::eBack},
        };
        return mapEnum(cullMode, table, "VKEnumUtils: unsupported cull mode.");
    }

    vk::DescriptorType translateDescriptorType(const BindGroupLayoutEntry &entry)
    {
        if (entry.sampler.type != SamplerBindingType::Undefined)
        {
            return vk::DescriptorType::eSampler;
        }
        if (entry.texture.sampleType != TextureSampleType::Undefined)
        {
            return vk::DescriptorType::eSampledImage;
        }
        if (entry.storageTexture.access != StorageTextureAccess::Undefined)
        {
            return vk::DescriptorType::eStorageImage;
        }
        static constexpr EnumMapping<BufferBindingType, vk::DescriptorType> table[] = {
            {BufferBindingType::Uniform, vk::DescriptorType::eUniformBuffer},
            {BufferBindingType::Storage, vk::DescriptorType::eStorageBuffer},
            {BufferBindingType::ReadOnlyStorage, vk::DescriptorType::eStorageBuffer},
        };
        return mapEnum(entry.buffer.type, table, "VKEnumUtils: unsupported bind group layout entry.");
    }

    vk::ShaderStageFlags translateShaderStages(ShaderStageFlags stages)
    {
        static constexpr FlagBitMapping<vk::ShaderStageFlags> table[] = {
            {ShaderStage::Vertex, vk::ShaderStageFlagBits::eVertex}, {ShaderStage::Fragment, vk::ShaderStageFlagBits::eFragment},
            {ShaderStage::Compute, vk::ShaderStageFlagBits::eCompute}, {ShaderStage::Hull, vk::ShaderStageFlagBits::eTessellationControl},
            {ShaderStage::Domain, vk::ShaderStageFlagBits::eTessellationEvaluation},
        };
        return mapFlags(stages, table);
    }

    vk::PipelineStageFlags2 translateShaderStagesToPipelineStages(ShaderStageFlags stages)
    {
        static constexpr FlagBitMapping<vk::PipelineStageFlags2> table[] = {
            {ShaderStage::Vertex, vk::PipelineStageFlagBits2::eVertexShader}, {ShaderStage::Fragment, vk::PipelineStageFlagBits2::eFragmentShader},
            {ShaderStage::Compute, vk::PipelineStageFlagBits2::eComputeShader}, {ShaderStage::Hull, vk::PipelineStageFlagBits2::eTessellationControlShader},
            {ShaderStage::Domain, vk::PipelineStageFlagBits2::eTessellationEvaluationShader},
        };
        const vk::PipelineStageFlags2 flags = mapFlags(stages, table);
        return flags == vk::PipelineStageFlags2{} ? vk::PipelineStageFlagBits2::eAllGraphics : flags;
    }

    vk::BlendFactor translateBlendFactor(BlendFactor factor)
    {
        static constexpr EnumMapping<BlendFactor, vk::BlendFactor> table[] = {
            {BlendFactor::Zero, vk::BlendFactor::eZero}, {BlendFactor::One, vk::BlendFactor::eOne},
            {BlendFactor::Src, vk::BlendFactor::eSrcColor}, {BlendFactor::OneMinusSrc, vk::BlendFactor::eOneMinusSrcColor},
            {BlendFactor::SrcAlpha, vk::BlendFactor::eSrcAlpha}, {BlendFactor::OneMinusSrcAlpha, vk::BlendFactor::eOneMinusSrcAlpha},
            {BlendFactor::Dst, vk::BlendFactor::eDstColor}, {BlendFactor::OneMinusDst, vk::BlendFactor::eOneMinusDstColor},
            {BlendFactor::DstAlpha, vk::BlendFactor::eDstAlpha}, {BlendFactor::OneMinusDstAlpha, vk::BlendFactor::eOneMinusDstAlpha},
            {BlendFactor::SrcAlphaSaturated, vk::BlendFactor::eSrcAlphaSaturate},
            {BlendFactor::Constant, vk::BlendFactor::eConstantColor}, {BlendFactor::OneMinusConstant, vk::BlendFactor::eOneMinusConstantColor},
        };
        return mapEnum(factor, table, "VKEnumUtils: unsupported blend factor.");
    }

    vk::BlendOp translateBlendOperation(BlendOperation operation)
    {
        static constexpr EnumMapping<BlendOperation, vk::BlendOp> table[] = {
            {BlendOperation::Add, vk::BlendOp::eAdd}, {BlendOperation::Subtract, vk::BlendOp::eSubtract},
            {BlendOperation::ReverseSubtract, vk::BlendOp::eReverseSubtract},
            {BlendOperation::Min, vk::BlendOp::eMin}, {BlendOperation::Max, vk::BlendOp::eMax},
        };
        return mapEnum(operation, table, "VKEnumUtils: unsupported blend operation.");
    }

    vk::ColorComponentFlags translateColorWriteMask(ColorWriteMaskFlags writeMask)
    {
        static constexpr FlagBitMapping<vk::ColorComponentFlags> table[] = {
            {ColorWriteMask::Red, vk::ColorComponentFlagBits::eR}, {ColorWriteMask::Green, vk::ColorComponentFlagBits::eG},
            {ColorWriteMask::Blue, vk::ColorComponentFlagBits::eB}, {ColorWriteMask::Alpha, vk::ColorComponentFlagBits::eA},
        };
        return mapFlags(writeMask, table);
    }

    vk::AttachmentLoadOp translateLoadOp(LoadOp loadOp)
    {
        static constexpr EnumMapping<LoadOp, vk::AttachmentLoadOp> table[] = {
            {LoadOp::Clear, vk::AttachmentLoadOp::eClear}, {LoadOp::Load, vk::AttachmentLoadOp::eLoad}, {LoadOp::Undefined, vk::AttachmentLoadOp::eDontCare},
        };
        return mapEnum(loadOp, table, "VKEnumUtils: unsupported load op.");
    }

    vk::AttachmentStoreOp translateStoreOp(StoreOp storeOp)
    {
        static constexpr EnumMapping<StoreOp, vk::AttachmentStoreOp> table[] = {
            {StoreOp::Store, vk::AttachmentStoreOp::eStore}, {StoreOp::Discard, vk::AttachmentStoreOp::eDontCare}, {StoreOp::Undefined, vk::AttachmentStoreOp::eDontCare},
        };
        return mapEnum(storeOp, table, "VKEnumUtils: unsupported store op.");
    }

    vk::IndexType translateIndexFormat(IndexFormat format)
    {
        static constexpr EnumMapping<IndexFormat, vk::IndexType> table[] = {
            {IndexFormat::Uint16, vk::IndexType::eUint16}, {IndexFormat::Uint32, vk::IndexType::eUint32},
        };
        return mapEnum(format, table, "VKEnumUtils: unsupported index format.");
    }

    bool hasStencilAspect(TextureFormat format) { return Private::hasStencilAspect(format); }
    bool isDepthStencilFormat(TextureFormat format) { return Private::isDepthStencilFormat(format); }

    vk::ImageAspectFlags resolveTextureAspect(TextureFormat format, TextureAspectFlags aspectMask)
    {
        GVM_REQUIRE(!hasStencilAspect(format) && aspectMask != TextureAspect::StencilOnly,
            "Stencil texture formats and aspects are not supported yet.");
        if (aspectMask == TextureAspect::DepthOnly || Private::isDepthFormat(format))
        {
            return vk::ImageAspectFlagBits::eDepth;
        }
        return vk::ImageAspectFlagBits::eColor;
    }
} // namespace GVM::RHI::Vulkan
