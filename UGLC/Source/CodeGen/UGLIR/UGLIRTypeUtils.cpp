#include "UGLIRTypeUtils.hpp"
#include "UGLIRTextureFormatTable.hpp"
#include <CodeGen/UGLC.Constants.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <unordered_set>

namespace UGLC::CodeGen::UGLIR
{
    namespace
    {
        /** Returns the table entry indexed by an enum value, or "unknown" when out of range. */
        template <typename EnumT, size_t N>
        const char *enumName(EnumT value, const std::array<const char *, N> &names)
        {
            const size_t index = static_cast<size_t>(value);
            return index < N ? names[index] : "unknown";
        }

        /** Removes common qualifiers and the public UGL namespace from a type spelling. */
        std::string cleanTypeName(std::string typeName)
        {
            while (!typeName.empty() && typeName.back() == '&')
            {
                typeName.pop_back();
            }
            for (const char *prefix : {"const ", "volatile ", "UGL::"})
            {
                const size_t prefixLen = std::char_traits<char>::length(prefix);
                if (typeName.rfind(prefix, 0) == 0)
                {
                    typeName = typeName.substr(prefixLen);
                }
            }
            return typeName;
        }

        /** Returns the scalar kind encoded by one exact compact scalar alias. */
        ScalarKind scalarKindFromCompactScalarAlias(const std::string &cleanedName)
        {
            if (cleanedName == "bool")
            {
                return ScalarKind::Bool;
            }
            if (cleanedName == "i32" || cleanedName == "int" || cleanedName == "int32_t")
            {
                return ScalarKind::Int;
            }
            if (cleanedName == "u32" || cleanedName == "uint" || cleanedName == "uint32_t" || cleanedName == "unsigned int")
            {
                return ScalarKind::UInt;
            }
            if (cleanedName == "f32" || cleanedName == "float" || cleanedName == "float_t")
            {
                return ScalarKind::Float;
            }
            if (cleanedName == "f16" || cleanedName == "half" || cleanedName == "half_t")
            {
                return ScalarKind::Half;
            }
            return ScalarKind::None;
        }

        /** Returns the scalar token and vector width encoded by one exact compact vector alias. */
        bool parseCompactVectorAlias(const std::string &cleanedName, std::string &scalarToken, uint32_t &width)
        {
            if (cleanedName.size() < 2 || cleanedName.back() < '2' || cleanedName.back() > '4')
            {
                return false;
            }
            scalarToken = cleanedName.substr(0, cleanedName.size() - 1);
            if (scalarKindFromCompactScalarAlias(scalarToken) == ScalarKind::None)
            {
                return false;
            }
            width = static_cast<uint32_t>(cleanedName.back() - '0');
            return true;
        }

        /** Returns the scalar kind encoded by one compact scalar or vector alias. */
        ScalarKind scalarKindFromAlias(const std::string &typeName)
        {
            const std::string cleanedName = cleanTypeName(typeName);
            if (const ScalarKind kind = scalarKindFromCompactScalarAlias(cleanedName); kind != ScalarKind::None)
            {
                return kind;
            }
            std::string scalarToken;
            uint32_t width = 1;
            return parseCompactVectorAlias(cleanedName, scalarToken, width) ? scalarKindFromCompactScalarAlias(scalarToken) : ScalarKind::None;
        }

        /** Returns the vector width encoded by a compact vector alias. */
        uint32_t vectorWidthFromAlias(const std::string &typeName)
        {
            const std::string cleanedName = cleanTypeName(typeName);
            std::string scalarToken;
            uint32_t width = 1;
            return parseCompactVectorAlias(cleanedName, scalarToken, width) ? width : 1;
        }

        /** Parses an indexed builtin semantic token such as Attribute3. */
        bool parseIndexedSemanticToken(const std::string &token, const std::string &prefix, uint32_t &index)
        {
            if (token.rfind(prefix, 0) != 0 || token.size() == prefix.size())
            {
                return false;
            }
            uint32_t value = 0;
            for (size_t i = prefix.size(); i < token.size(); ++i)
            {
                if (token[i] < '0' || token[i] > '9')
                {
                    return false;
                }
                value = value * 10u + static_cast<uint32_t>(token[i] - '0');
            }
            index = value;
            return true;
        }

        /** Rounds a byte size upward to the requested positive alignment boundary. */
        uint32_t alignUpStorageBytes(uint32_t value, uint32_t align)
        {
            return align <= 1u ? value : ((value + align - 1u) / align) * align;
        }

        /** Computes std430 storage layout for a scalar, vector, or matrix value type. */
        StorageLayoutInfo computeValueStorageLayout(const ValueTypeDescription &valueType)
        {
            const uint32_t laneSize = valueType.scalarKind == ScalarKind::Half ? 2u : 4u;
            StorageLayoutInfo layout;
            if (valueType.matrixColumns != 0u && valueType.matrixRows != 0u)
            {
                const uint32_t columnStride = (valueType.matrixColumns == 2u ? 2u : 4u) * laneSize;
                layout.alignment = columnStride;
                layout.byteSize = valueType.matrixRows * columnStride;
            }
            else
            {
                const uint32_t width = std::max<uint32_t>(1u, valueType.vectorWidth);
                layout.alignment = (width >= 3u ? 4u : width) * laneSize;
                layout.byteSize = width * laneSize;
            }
            layout.arrayStride = alignUpStorageBytes(layout.byteSize, layout.alignment);
            return layout;
        }

        StorageLayoutInfo computeStorageLayoutImpl(const Module &module,
                                                   const std::string &typeName,
                                                   std::unordered_map<std::string, StorageLayoutInfo> *cache,
                                                   std::unordered_set<std::string> &inProgress);

        /** Computes std430 storage layout for one registered UGLIR Type record. */
        StorageLayoutInfo computeTypeRecordStorageLayout(const Module &module,
                                                         const Type &type,
                                                         std::unordered_map<std::string, StorageLayoutInfo> *cache,
                                                         std::unordered_set<std::string> &inProgress)
        {
            if (type.kind == TypeKind::Workgroup)
            {
                return computeStorageLayoutImpl(module, type.elementType, cache, inProgress);
            }
            if (type.kind == TypeKind::Array)
            {
                const StorageLayoutInfo elem = computeStorageLayoutImpl(module, type.elementType, cache, inProgress);
                const uint32_t align = std::max<uint32_t>(1u, elem.alignment);
                const uint32_t size = type.arrayCount * elem.arrayStride;
                return {.alignment = align, .byteSize = size, .arrayStride = alignUpStorageBytes(size, align)};
            }
            if (type.kind == TypeKind::Vector)
            {
                const StorageLayoutInfo elem = computeStorageLayoutImpl(module, type.elementType, cache, inProgress);
                const uint32_t width = std::max<uint32_t>(1u, type.vectorWidth);
                const uint32_t align = (width >= 3u ? 4u : width) * elem.alignment;
                const uint32_t size = width * elem.byteSize;
                return {.alignment = align, .byteSize = size, .arrayStride = alignUpStorageBytes(size, align)};
            }
            if (type.kind == TypeKind::Matrix)
            {
                const StorageLayoutInfo elem = computeStorageLayoutImpl(module, type.elementType, cache, inProgress);
                const uint32_t colFactor = type.matrixColumns == 2u ? 2u : 4u;
                const uint32_t align = colFactor * elem.alignment;
                const uint32_t size = type.matrixRows * colFactor * elem.byteSize;
                return {.alignment = align, .byteSize = size, .arrayStride = alignUpStorageBytes(size, align)};
            }
            if (type.kind == TypeKind::Struct)
            {
                uint32_t maxAlign = 1u;
                uint32_t structSize = 0u;
                for (const TypeField &field : type.fields)
                {
                    const StorageLayoutInfo fieldLayout = computeStorageLayoutImpl(module, field.type, cache, inProgress);
                    maxAlign = std::max<uint32_t>(maxAlign, fieldLayout.alignment);
                    structSize = std::max<uint32_t>(structSize, field.offset + fieldLayout.byteSize);
                }
                const uint32_t alignedSize = alignUpStorageBytes(structSize, maxAlign);
                return {.alignment = maxAlign, .byteSize = alignedSize, .arrayStride = alignedSize};
            }
            if (type.kind == TypeKind::Half)
            {
                return {.alignment = 2u, .byteSize = 2u, .arrayStride = 2u};
            }
            return {.alignment = 4u, .byteSize = 4u, .arrayStride = 4u};
        }

        StorageLayoutInfo computeStorageLayoutImpl(const Module &module,
                                                   const std::string &typeName,
                                                   std::unordered_map<std::string, StorageLayoutInfo> *cache,
                                                   std::unordered_set<std::string> &inProgress)
        {
            if (typeName == "void")
            {
                return {.alignment = 1u, .byteSize = 0u, .arrayStride = 0u};
            }
            if (cache != nullptr)
            {
                if (const auto cached = cache->find(typeName); cached != cache->end())
                {
                    return cached->second;
                }
            }
            if (!inProgress.insert(typeName).second)
            {
                return {.alignment = 1u, .byteSize = 0u, .arrayStride = 0u};
            }
            StorageLayoutInfo layout{.alignment = 4u, .byteSize = 4u, .arrayStride = 4u};
            if (const std::optional<ValueTypeDescription> valueType = describeValueType(module, typeName); valueType.has_value())
            {
                layout = computeValueStorageLayout(*valueType);
            }
            else if (const Type *type = findTypeByName(module, typeName); type != nullptr)
            {
                layout = computeTypeRecordStorageLayout(module, *type, cache, inProgress);
            }
            inProgress.erase(typeName);
            if (cache != nullptr)
            {
                (*cache)[typeName] = layout;
            }
            return layout;
        }
    } // namespace

    const char *toString(ScalarKind kind)
    {
        static constexpr std::array<const char *, 6> kNames = {"none", "bool", "int", "uint", "float", "half"};
        return enumName(kind, kNames);
    }

    UGLC::CodeGen::ShaderStageKind toShaderStageKind(ShaderStage stage) noexcept
    {
        switch (stage)
        {
        case ShaderStage::Vertex: return UGLC::CodeGen::ShaderStageKind::Vertex;
        case ShaderStage::Fragment: return UGLC::CodeGen::ShaderStageKind::Fragment;
        case ShaderStage::Compute:
        default: return UGLC::CodeGen::ShaderStageKind::Compute;
        }
    }

    const char *entryPointNameForEntryKind(ShaderEntryKind entryKind) noexcept
    {
        switch (entryKind)
        {
        case ShaderEntryKind::Vertex: return UGLC::CodeGen::VertexShaderEntryName.data();
        case ShaderEntryKind::Fragment:
        case ShaderEntryKind::PixelLocal: return UGLC::CodeGen::FragmentShaderEntryName.data();
        case ShaderEntryKind::Compute:
        default: return UGLC::CodeGen::ComputeShaderEntryName.data();
        }
    }

    const char *toString(BuiltinSemanticKind kind)
    {
        static constexpr std::array<const char *, 24> kNames = {
            "", "DispatchThreadID", "GroupThreadID", "GroupID", "GroupIndex",
            "VertexID", "InstanceID", "PrimitiveID", "PixelCoord", "SampleIndex",
            "Barycentrics", "StageInput", "VertexInput", "PixelLocalInput", "Position",
            "ClipDistance", "Attribute", "Color", "PixelLocalColor", "Depth",
            "PixelLocalDepth", "Field", "DrawEntityID", "DrawEntityInstanceID",
        };
        static_assert(static_cast<size_t>(BuiltinSemanticKind::DrawEntityInstanceID) + 1u == kNames.size());
        return enumName(kind, kNames);
    }

    const char *toString(ParameterPassingMode mode)
    {
        static constexpr std::array<const char *, 4> kNames = {"value", "in", "out", "inout"};
        return enumName(mode, kNames);
    }

    const char *toString(ResourceRole role)
    {
        static constexpr std::array<const char *, 9> kNames = {
            "none", "access_bounds", "buffer_index_table", "texture_index_table",
            "buffer_value", "texture_value", "draw_info", "command_params", "pixel_local_input",
        };
        return enumName(role, kNames);
    }

    const char *toString(TextureDimension dimension)
    {
        static constexpr std::array<const char *, 5> kNames = {"none", "2d", "2d_array", "3d", "subpass"};
        return enumName(dimension, kNames);
    }

    const char *toString(TextureFormat format)
    {
        const TextureFormatDescriptor *entry = findTextureFormatDescriptor(format);
        return entry != nullptr ? entry->token : "unknown";
    }

    TextureFormat textureFormatFromToken(const std::string &token)
    {
        const TextureFormatDescriptor *entry = findTextureFormatDescriptorByToken(token);
        return entry != nullptr ? entry->format : TextureFormat::Unknown;
    }

    std::string textureFormatToken(TextureFormat format)
    {
        const TextureFormatDescriptor *entry = findTextureFormatDescriptor(format);
        return entry != nullptr ? entry->token : std::string{};
    }

    std::string textureFormatValueTypeName(TextureFormat format)
    {
        const TextureFormatDescriptor *entry = findTextureFormatDescriptor(format);
        return entry != nullptr ? entry->valueType : "float4";
    }

    std::string framebufferTextureFormatValueTypeName(TextureFormat format)
    {
        const TextureFormatDescriptor *entry = findTextureFormatDescriptor(format);
        return entry != nullptr ? entry->framebufferType : "half4";
    }

    bool isDepthTextureFormat(TextureFormat format)
    {
        return format == TextureFormat::Depth16Unorm || format == TextureFormat::Depth32Float;
    }

    std::string semanticDisplayName(BuiltinSemanticKind kind, uint32_t index)
    {
        if (kind == BuiltinSemanticKind::None)
        {
            return {};
        }
        if (kind == BuiltinSemanticKind::VertexInput || kind == BuiltinSemanticKind::Attribute)
        {
            return std::string(toString(kind)) + std::to_string(index);
        }
        return toString(kind);
    }

    BuiltinSemantic builtinSemanticFromToken(const std::string &token)
    {
        BuiltinSemantic result;
        if (token.empty())
        {
            return result;
        }
        if (parseIndexedSemanticToken(token, "VertexInput", result.index))
        {
            result.kind = BuiltinSemanticKind::VertexInput;
            return result;
        }
        if (parseIndexedSemanticToken(token, "Attribute", result.index))
        {
            result.kind = BuiltinSemanticKind::Attribute;
            return result;
        }
        constexpr size_t semanticCount = static_cast<size_t>(BuiltinSemanticKind::DrawEntityInstanceID) + 1u;
        for (size_t i = 1u; i < semanticCount; ++i)
        {
            const auto candidate = static_cast<BuiltinSemanticKind>(i);
            if (candidate != BuiltinSemanticKind::VertexInput &&
                candidate != BuiltinSemanticKind::Attribute &&
                token == toString(candidate))
            {
                result.kind = candidate;
                return result;
            }
        }
        return result;
    }

    ParameterPassingMode parameterPassingModeFromToken(const std::string &token)
    {
        if (token == "IN")
        {
            return ParameterPassingMode::In;
        }
        if (token == "OUT")
        {
            return ParameterPassingMode::Out;
        }
        if (token == "INOUT")
        {
            return ParameterPassingMode::InOut;
        }
        return ParameterPassingMode::Value;
    }

    const Type *findTypeByName(const Module &module, const std::string &typeName)
    {
        const auto iter = std::find_if(module.types.begin(), module.types.end(), [&typeName](const Type &type) {
            return type.name == typeName;
        });
        return iter == module.types.end() ? nullptr : &*iter;
    }

    ScalarKind scalarKindFromTypeName(const std::string &typeName)
    {
        return scalarKindFromAlias(typeName);
    }

    std::string scalarTypeName(ScalarKind kind)
    {
        return kind == ScalarKind::None ? std::string{} : std::string(toString(kind));
    }

    std::string makeVectorTypeName(ScalarKind kind, uint32_t width)
    {
        const std::string scalarName = scalarTypeName(kind);
        if (scalarName.empty() || width <= 1u)
        {
            return scalarName;
        }
        return scalarName + std::to_string(width);
    }

    std::optional<ValueTypeDescription> describeRegisteredValueType(const Module &module, const std::string &typeName)
    {
        const Type *type = findTypeByName(module, typeName);
        if (type == nullptr)
        {
            return std::nullopt;
        }
        if (type->kind == TypeKind::Bool || type->kind == TypeKind::Int ||
            type->kind == TypeKind::UInt || type->kind == TypeKind::Float ||
            type->kind == TypeKind::Half)
        {
            return ValueTypeDescription{.scalarKind = type->scalarKind, .bitWidth = type->bitWidth, .vectorWidth = 1u};
        }
        if (type->kind != TypeKind::Vector && type->kind != TypeKind::Matrix)
        {
            return std::nullopt;
        }
        ScalarKind resolvedScalar = type->scalarKind;
        uint32_t resolvedBits = type->bitWidth;
        if (resolvedScalar == ScalarKind::None && !type->elementType.empty())
        {
            if (const auto elem = describeRegisteredValueType(module, type->elementType); elem.has_value())
            {
                resolvedScalar = elem->scalarKind;
                resolvedBits = resolvedBits == 0u ? elem->bitWidth : resolvedBits;
            }
        }
        if (resolvedScalar == ScalarKind::None)
        {
            return std::nullopt;
        }
        if (type->kind == TypeKind::Vector)
        {
            return type->vectorWidth == 0u
                       ? std::nullopt
                       : std::optional<ValueTypeDescription>(ValueTypeDescription{
                             .scalarKind = resolvedScalar,
                             .bitWidth = resolvedBits,
                             .vectorWidth = type->vectorWidth,
                         });
        }
        return (type->matrixColumns == 0u || type->matrixRows == 0u)
                   ? std::nullopt
                   : std::optional<ValueTypeDescription>(ValueTypeDescription{
                         .scalarKind = resolvedScalar,
                         .bitWidth = resolvedBits,
                         .vectorWidth = type->matrixColumns,
                         .matrixColumns = type->matrixColumns,
                         .matrixRows = type->matrixRows,
                     });
    }

    std::optional<ValueTypeDescription> describeValueType(const Module &module, const std::string &typeName)
    {
        if (const auto registeredType = describeRegisteredValueType(module, typeName))
        {
            return registeredType;
        }
        const ScalarKind kind = scalarKindFromTypeName(typeName);
        if (kind == ScalarKind::None)
        {
            return std::nullopt;
        }
        return ValueTypeDescription{
            .scalarKind = kind,
            .bitWidth = kind == ScalarKind::Half ? 16u : kind == ScalarKind::Bool ? 1u : 32u,
            .vectorWidth = vectorWidthFromAlias(typeName),
        };
    }

    StorageLayoutInfo computeStorageLayout(const Module &module,
                                           const std::string &typeName,
                                           std::unordered_map<std::string, StorageLayoutInfo> *cache)
    {
        std::unordered_set<std::string> inProgress;
        return computeStorageLayoutImpl(module, typeName, cache, inProgress);
    }

    DecodedForStatement decodeForStatement(const Statement &statement) noexcept
    {
        DecodedForStatement decoded;
        decoded.initCount = std::min<size_t>(statement.forInitCount, statement.children.size());
        size_t exprCursor = 0u;
        if (statement.forHasCondition && exprCursor < statement.expressions.size())
        {
            decoded.condition = &statement.expressions[exprCursor++];
        }
        if (statement.forHasIncrement && exprCursor < statement.expressions.size())
        {
            decoded.increment = &statement.expressions[exprCursor++];
        }
        return decoded;
    }
} // namespace UGLC::CodeGen::UGLIR
