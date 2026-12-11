#include "CPPTypeConvertor.hpp"

#include <algorithm>
#include <array>
#include <string_view>

namespace UGLC::CodeGen::CPP
{
    namespace
    {
        struct ExactTypeMapping
        {
            std::string_view uglName;
            std::string_view cppName;
        };

        template <size_t N>
        bool containsName(std::string_view value, const std::array<std::string_view, N> &names)
        {
            return std::find(names.begin(), names.end(), value) != names.end();
        }

        constexpr std::array<std::string_view, 27> kCoreDirectNames = {
            "UGL::TaskGraph", "UGL::TaskRuntime", "UGL::IRenderNode", "UGL::RenderNode",
            "UGL::ReadbackNode", "UGL::ReadbackTextureNode", "UGL::TextureReadbackDescriptor",
            "UGL::Task", "UGL::Execution", "UGL::ExecutionStatus",
            "UGL::ColorAttachment", "UGL::DepthStencilAttachment",
            "UGL::PixelLocalColorAttachment", "UGL::PixelLocalDepthAttachment",
            "UGL::PixelLocalPassTaskDescriptor", "UGL::PixelLocalNextPassDescriptor",
            "UGL::PixelLocalAccess", "UGL::PixelLocalStorage",
            "UGL::PixelLocalLoad", "UGL::PixelLocalStore",
            "UGL::RenderSetView", "UGL::RenderSetUpdate", "UGL::UObject", "UGL::SPTR",
            "UGL::RenderPassTaskDescriptor", "UGL::ComputePassTaskDescriptor", "UGL::BlitPassTaskDescriptor"
        };

        constexpr std::array<std::string_view, 34> kRhiDirectNames = {
            "UGL::DeviceImpl", "UGL::Swapchain", "UGL::SwapchainQueryResult",
            "UGL::SwapchainNextTextureQueryStatus", "UGL::RenderToSwapchainDescriptor",
            "UGL::GpuTimestampFrameProfiler", "UGL::GpuTimestampFrameProfiler::Scope",
            "UGL::GpuPassCounterFrameProfiler", "UGL::GpuPassCounterFrameProfiler::Scope",
            "UGL::PassCounterQuerySupport", "UGL::PassCounterStageUtilizationRawResult",
            "UGL::PassCounterStatisticRawResult", "UGL::PassCounterRangeResult",
            "UGL::LoadOp", "UGL::StoreOp", "UGL::Buffer", "UGL::BufferRange",
            "UGL::Texture", "UGL::TextureView", "UGL::Sampler",
            "UGL::AddressMode", "UGL::FilterMode", "UGL::MipmapFilterMode",
            "UGL::CompareFunction", "UGL::SamplerDescriptor", "UGL::TextureViewDescriptor",
            "UGL::CullMode", "UGL::PrimitiveTopology", "UGL::IndexFormat",
            "UGL::BlendFactor", "UGL::BlendOperation", "UGL::BlendComponent",
            "UGL::BlendState", "UGL::RenderPipelineDescriptor"
        };

        constexpr std::array<ExactTypeMapping, 12> kExactMappings = {{
            {"UGL::Device", "GVM::Core::DeviceProxy"},
            {"UGL::Queue", "GVM::Core::QueueProxy"},
            {"UGL::RenderClass", "eastl::intrusive_ptr"},
            {"UGL::ComputeClass", "eastl::intrusive_ptr"},
            {"UGL::BindGroup", "eastl::intrusive_ptr"},
            {"UGL::RenderSet", "eastl::intrusive_ptr"},
            {"UGL::StructuredBuffer", "GVM::RHI::BufferRange"},
            {"UGL::RWStructuredBuffer", "GVM::RHI::BufferRange"},
            {"UGL::UniformBuffer", "GVM::RHI::BufferRange"},
            {"UGL::BufferComponent", "eastl::intrusive_ptr<GVM::Core::BufferComponent>"},
            {"UGL::TextureComponent", "eastl::intrusive_ptr<GVM::Core::TextureComponent>"},
            {"_Bool", "bool"}
        }};

        constexpr std::array<std::string_view, 6> kShaderTextureNames = {
            "UGL::Texture2D", "UGL::RWTexture2D", "UGL::Texture2DArray",
            "UGL::RWTexture2DArray", "UGL::Texture3D", "UGL::RWTexture3D"
        };

        constexpr std::array<std::string_view, 21> kIgnoreTemplateParamNames = {
            "UGL::StructuredBuffer", "UGL::RWStructuredBuffer", "UGL::UniformBuffer",
            "UGL::Buffer", "UGL::Texture", "UGL::TextureView", "UGL::BufferRange",
            "UGL::Texture2D", "UGL::RWTexture2D", "UGL::Texture2DArray", "UGL::RWTexture2DArray",
            "UGL::Texture3D", "UGL::RWTexture3D",
            "UGL::ColorAttachment", "UGL::DepthStencilAttachment",
            "UGL::PixelLocalColorAttachment", "UGL::PixelLocalDepthAttachment",
            "UGL::BufferComponent", "UGL::TextureComponent", "UGL::Atomic", "UGL::GpuReadback"
        };
    } // namespace

    std::string CPPTypeConvertor::convertType(const std::string &canonicalName, const std::vector<std::string> &templateArgs) const
    {
        if (containsName(canonicalName, kCoreDirectNames))
        {
            return "GVM::Core::" + canonicalName.substr(5);
        }
        if (containsName(canonicalName, kRhiDirectNames) || canonicalName.starts_with("UGL::TextureFormat::"))
        {
            return "GVM::RHI::" + canonicalName.substr(5);
        }
        for (const auto &entry : kExactMappings)
        {
            if (canonicalName == entry.uglName)
            {
                return std::string(entry.cppName);
            }
        }
        if (containsName(canonicalName, kShaderTextureNames))
        {
            return mViewHandles ? "GVM::RHI::TextureView" : "GVM::RHI::Texture";
        }
        if (canonicalName.starts_with("UGL::Matrix") && templateArgs.size() == 3)
        {
            if (templateArgs[0] == "GVM::Core::Math::ShaderHalf")
            {
                return "glm::mat<" + templateArgs[1] + ", " + templateArgs[2] + ", GVM::Core::Math::ShaderHalf, glm::packed_highp>";
            }
            return templateArgs[0] + templateArgs[1] + "x" + templateArgs[2];
        }
        if (canonicalName == "UGL::GpuReadback")
        {
            return "GVM::Core::GpuReadback<" + (templateArgs.empty() ? std::string("uint8_t") : templateArgs.front()) + ">";
        }
        if (canonicalName == "UGL::Atomic")
        {
            return templateArgs.empty() ? canonicalName : templateArgs.front();
        }
        if (canonicalName.starts_with("UGL::half"))
        {
            const std::string dimensions = canonicalName.substr(9);
            if (dimensions.empty() || dimensions == "1" || dimensions == "_t")
            {
                return "GVM::Core::Math::ShaderHalf";
            }
            if (dimensions.size() == 1 && dimensions[0] >= '2' && dimensions[0] <= '4')
            {
                return "glm::vec<" + dimensions + ", GVM::Core::Math::ShaderHalf, glm::packed_highp>";
            }
            if (dimensions.size() == 3 && dimensions[1] == 'x')
            {
                return "glm::mat<" + dimensions.substr(0, 1) + ", " + dimensions.substr(2, 1) + ", GVM::Core::Math::ShaderHalf, glm::packed_highp>";
            }
            return canonicalName;
        }
        if (canonicalName.starts_with("UGL::float") || canonicalName.starts_with("UGL::double") ||
            canonicalName.starts_with("UGL::uint") || canonicalName.starts_with("UGL::int"))
        {
            return canonicalName.substr(5);
        }

        return canonicalName;
    }

    bool CPPTypeConvertor::checkShouldIgnoreTemplateParams(const std::string &canonicalName) const
    {
        return canonicalName.starts_with("UGL::Matrix") || containsName(canonicalName, kIgnoreTemplateParamNames);
    }

    bool CPPTypeConvertor::checkShouldIgnoreUsingDecl(const std::string &canonicalName) const
    {
        return canonicalName.starts_with("UGL::TextureFormat::");
    }

    std::optional<std::string> resolveHostVertexFormatExpr(const std::string &canonicalName, std::string &errorOut)
    {
        std::string normalized = canonicalName;
        if (normalized == "unsigned int")
        {
            normalized = "UGL::uint";
        }
        else if (!normalized.starts_with("UGL::"))
        {
            normalized = "UGL::" + normalized;
        }
        if (normalized.size() > 5u && normalized.back() == '1')
        {
            normalized.pop_back();
        }
        static constexpr std::array<ExactTypeMapping, 14> kVertexFormats = {{
            {"UGL::half2", "GVM::RHI::VertexFormat::Float16x2"},
            {"UGL::half4", "GVM::RHI::VertexFormat::Float16x4"},
            {"UGL::float", "GVM::RHI::VertexFormat::Float32"},
            {"UGL::float2", "GVM::RHI::VertexFormat::Float32x2"},
            {"UGL::float3", "GVM::RHI::VertexFormat::Float32x3"},
            {"UGL::float4", "GVM::RHI::VertexFormat::Float32x4"},
            {"UGL::int", "GVM::RHI::VertexFormat::Sint32"},
            {"UGL::int2", "GVM::RHI::VertexFormat::Sint32x2"},
            {"UGL::int3", "GVM::RHI::VertexFormat::Sint32x3"},
            {"UGL::int4", "GVM::RHI::VertexFormat::Sint32x4"},
            {"UGL::uint", "GVM::RHI::VertexFormat::Uint32"},
            {"UGL::uint2", "GVM::RHI::VertexFormat::Uint32x2"},
            {"UGL::uint3", "GVM::RHI::VertexFormat::Uint32x3"},
            {"UGL::uint4", "GVM::RHI::VertexFormat::Uint32x4"},
        }};
        for (const auto &entry : kVertexFormats)
        {
            if (normalized == entry.uglName)
            {
                return std::string(entry.cppName);
            }
        }
        if (normalized == "UGL::half" || normalized == "UGL::half3")
        {
            errorOut = "Unsupported vertex format type: " + canonicalName + " (GVM::RHI::VertexFormat does not provide a 16-bit scalar/x3 vertex format)";
        }
        else
        {
            errorOut = "Unsupported vertex format type: " + canonicalName;
        }
        return std::nullopt;
    }
} // namespace UGLC::CodeGen::CPP
