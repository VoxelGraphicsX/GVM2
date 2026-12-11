#pragma once

#include <CodeGen/UGLIR/UGLIRTextureFormatTable.hpp>

#include <algorithm>
#include <cctype>
#include <optional>
#include <string>

namespace UGLC::CodeGen::MSL
{
    /** Infers a fallback Metal scalar name from an unrecognized format spelling when possible. */
    inline std::optional<std::string> inferFallbackScalarType(const std::string &format)
    {
        std::string lower = format;
        std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        for (const char *token : {"uint", "int", "float", "half"})
        {
            if (lower.find(token) != std::string::npos)
            {
                return std::string(token);
            }
        }
        return std::nullopt;
    }

    /** Selects the existing bindless texture wrapper for its element type and write access. */
    inline std::string getBindlessTextureWrapperFromTemplateType(bool writable, const std::string &templateTypeName)
    {
        const std::string prefix = writable ? "UGLRW" : "UGLSample";
        if (templateTypeName.find("float") != std::string::npos) { return prefix + "FloatTextureArrayWraper"; }
        if (templateTypeName.find("half") != std::string::npos) { return prefix + "HalfTextureArrayWraper"; }
        if (templateTypeName.find("uint") != std::string::npos) { return prefix + "UIntTextureArrayWraper"; }
        if (templateTypeName.find("int") != std::string::npos) { return prefix + "IntTextureArrayWraper"; }
        return {};
    }

    /** Returns the attachment value type, or std::nullopt when the format is unsupported as an attachment. */
    inline std::optional<std::string> MakeFormatToVectorTypeForFrameBuffer(const std::string &format)
    {
        const auto *info = UGLIR::findTextureFormatDescriptorByToken(format);
        if (info == nullptr || info->mslFramebufferType == nullptr || info->mslFramebufferType[0] == '\0')
        {
            return std::nullopt;
        }
        return std::string(info->mslFramebufferType);
    }

    /** Returns the sampled texture element type, or std::nullopt when the format cannot be sampled. */
    inline std::optional<std::string> MakeFormatToVectorTypeForTexture(const std::string &format)
    {
        if (const auto *info = UGLIR::findTextureFormatDescriptorByToken(format))
        {
            if (info->mslSampledScalarType == nullptr || info->mslSampledScalarType[0] == '\0')
            {
                return std::nullopt;
            }
            return std::string(info->mslSampledScalarType);
        }
        return inferFallbackScalarType(format).value_or(format);
    }

    /** Returns the writable texture element type, or std::nullopt when unsupported as a storage format. */
    inline std::optional<std::string> MakeFormatToVectorTypeForStorageTexture(const std::string &format)
    {
        if (const auto *info = UGLIR::findTextureFormatDescriptorByToken(format))
        {
            if (info->mslStorageScalarType == nullptr || info->mslStorageScalarType[0] == '\0')
            {
                return std::nullopt;
            }
            return std::string(info->mslStorageScalarType);
        }
        return inferFallbackScalarType(format);
    }
} // namespace UGLC::CodeGen::MSL
