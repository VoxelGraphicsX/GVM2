#pragma once

#include <CodeGen/ShaderCompilerService.hpp>
#include <CodeGen/UGLIR/UGLIRCore.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>

namespace UGLC::CodeGen::UGLIR
{
    /** Describes one scalar, vector, or matrix value type in a spelling-independent form. */
    struct ValueTypeDescription
    {
        ScalarKind scalarKind = ScalarKind::None;
        uint32_t bitWidth = 0;
        uint32_t vectorWidth = 1;
        uint32_t matrixColumns = 0;
        uint32_t matrixRows = 0;
    };

    /** Returns the stable dump spelling for one scalar lane category. */
    const char *toString(ScalarKind kind);

    /** Maps a UGLIR shader stage to the public shader artifact stage enum. */
    UGLC::CodeGen::ShaderStageKind toShaderStageKind(ShaderStage stage) noexcept;

    /** Returns the runtime entry-point name for a UGLIR entry kind. */
    const char *entryPointNameForEntryKind(ShaderEntryKind entryKind) noexcept;

    /** Returns the stable dump spelling for one builtin shader ABI semantic category. */
    const char *toString(BuiltinSemanticKind kind);

    /** Returns the stable dump spelling for one helper parameter passing mode. */
    const char *toString(ParameterPassingMode mode);

    /** Returns the stable dump spelling for one reflected resource role. */
    const char *toString(ResourceRole role);

    /** Returns the stable dump spelling for one texture dimensionality value. */
    const char *toString(TextureDimension dimension);

    /** Returns the stable dump spelling for one texture format value. */
    const char *toString(TextureFormat format);

    /** Parses a public UGL texture format token into a backend-neutral enum. */
    TextureFormat textureFormatFromToken(const std::string &token);

    /** Returns the public UGL texture format token represented by a backend-neutral enum. */
    std::string textureFormatToken(TextureFormat format);

    /** Returns the shader-visible value type used when a sampled or storage texture format is read or written. */
    std::string textureFormatValueTypeName(TextureFormat format);

    /** Returns the shader-visible framebuffer payload type for one attachment format. */
    std::string framebufferTextureFormatValueTypeName(TextureFormat format);

    /** Returns true when one texture format represents a depth value rather than color data. */
    bool isDepthTextureFormat(TextureFormat format);

    /** Returns a human-readable semantic spelling from a structured builtin semantic. */
    std::string semanticDisplayName(BuiltinSemanticKind kind, uint32_t index);

    /** Parses a public shader ABI semantic spelling into a structured builtin semantic. */
    BuiltinSemantic builtinSemanticFromToken(const std::string &token);

    /** Parses a public helper parameter passing annotation into a structured mode. */
    ParameterPassingMode parameterPassingModeFromToken(const std::string &token);

    /** Returns the reflected type record with the requested name when it exists. */
    const Type *findTypeByName(const Module &module, const std::string &typeName);

    /** Returns a scalar category from a canonical scalar type name. */
    ScalarKind scalarKindFromTypeName(const std::string &typeName);

    /** Returns the canonical scalar type spelling for one scalar category. */
    std::string scalarTypeName(ScalarKind kind);

    /** Returns a compact vector type spelling for one scalar kind and lane count. */
    std::string makeVectorTypeName(ScalarKind kind, uint32_t width);

    /** Describes a scalar, vector, or matrix type by consulting UGLIR type metadata first. */
    std::optional<ValueTypeDescription> describeValueType(const Module &module, const std::string &typeName);

    /** Describes a registered scalar, vector, or matrix type without parsing source spelling aliases. */
    std::optional<ValueTypeDescription> describeRegisteredValueType(const Module &module, const std::string &typeName);

    /** Stores std430-compatible storage buffer layout metrics for one UGLIR type. */
    struct StorageLayoutInfo
    {
        uint32_t alignment = 1u;
        uint32_t byteSize = 0u;
        uint32_t arrayStride = 0u;
    };

    /** Stores decoded header components of one UGLIR For statement. */
    struct DecodedForStatement
    {
        size_t initCount = 0u;
        const Expression *condition = nullptr;
        const Expression *increment = nullptr;
    };

    /** Computes storage-buffer alignment, byte size, and array stride with optional memoization. */
    StorageLayoutInfo computeStorageLayout(const Module &module,
                                           const std::string &typeName,
                                           std::unordered_map<std::string, StorageLayoutInfo> *cache = nullptr);

    /** Decodes explicit init/condition/increment slots from a lowered For statement. */
    DecodedForStatement decodeForStatement(const Statement &statement) noexcept;

    /** Visits an expression and all descendant operands in pre-order. */
    template <typename Visitor>
    void forEachExpression(const Expression &expression, Visitor &&visitor)
    {
        visitor(expression);
        for (const Expression &operand : expression.operands)
        {
            forEachExpression(operand, visitor);
        }
    }

    /** Visits every statement in a statement list and all nested control-flow subtrees in pre-order. */
    template <typename Visitor>
    void forEachStatement(const std::vector<Statement> &statements, Visitor &&visitor)
    {
        for (const Statement &statement : statements)
        {
            visitor(statement);
            forEachStatement(statement.children, visitor);
            forEachStatement(statement.elseChildren, visitor);
            for (const SwitchCase &switchCase : statement.switchCases)
            {
                forEachStatement(switchCase.body, visitor);
            }
        }
    }

    /** Visits every expression contained in a statement list and its nested subtrees in pre-order. */
    template <typename Visitor>
    void forEachStatementExpression(const std::vector<Statement> &statements, Visitor &&visitor, bool includeSwitchLabels = false)
    {
        forEachStatement(statements, [&](const Statement &statement) {
            for (const Expression &expression : statement.expressions)
            {
                forEachExpression(expression, visitor);
            }
            if (includeSwitchLabels)
            {
                for (const SwitchCase &switchCase : statement.switchCases)
                {
                    for (const Expression &label : switchCase.labels)
                    {
                        forEachExpression(label, visitor);
                    }
                }
            }
        });
    }
} // namespace UGLC::CodeGen::UGLIR
