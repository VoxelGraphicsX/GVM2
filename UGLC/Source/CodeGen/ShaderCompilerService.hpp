#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace UGLC::CodeGen
{
    enum class ShaderStageKind : int
    {
        Vertex = 1,
        Fragment,
        Compute,
    };

    inline const char *getShaderStageDisplayName(ShaderStageKind stage)
    {
        switch (stage)
        {
        case ShaderStageKind::Vertex:
            return "vertex";
        case ShaderStageKind::Fragment:
            return "fragment";
        case ShaderStageKind::Compute:
            return "compute";
        }
        return "unknown";
    }

    /** Emitted MSL shader source text and entry-point metadata. */
    struct EmittedShaderSource
    {
        ShaderStageKind stage = ShaderStageKind::Compute;
        std::string backendName = "MSL";
        std::string stageName = getShaderStageDisplayName(ShaderStageKind::Compute);
        std::string entryPoint;
        std::string debugName;
        std::string sourceName;
        std::string preludeText;
        std::string sourceText;
        bool enableLineDirectives = false;
    };

    /** Emitted SPIR-V binary payload and entry-point metadata. */
    struct CompiledShaderBinary
    {
        ShaderStageKind stage = ShaderStageKind::Compute;
        std::string backendName = "SPIR-V";
        std::string entryPoint;
        std::string sourceName;
        std::vector<uint32_t> spirvWords;
    };
} // namespace UGLC::CodeGen
