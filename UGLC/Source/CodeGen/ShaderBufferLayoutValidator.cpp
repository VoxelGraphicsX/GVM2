#include "ShaderBufferLayoutValidator.hpp"
#include <clang/AST/Attr.h>

#include "BaseASTVisitor.hpp"
#include "clang/AST/RecordLayout.h"

#include <algorithm>
#include <optional>
#include <sstream>
#include <string_view>
#include <vector>

namespace UGLC::CodeGen
{
    namespace
    {
        std::string normalizeUGLScalarVectorCanonicalName(const std::string &canonicalName)
        {
            if (canonicalName == "unsigned int")
            {
                return "UGL::uint";
            }
            static constexpr std::string_view kScalars[] = {"float", "int", "uint", "half", "bool"};
            for (const std::string_view base : kScalars)
            {
                const std::string baseStr(base);
                if (canonicalName == baseStr || canonicalName == baseStr + "1" || canonicalName == "UGL::" + baseStr + "1")
                {
                    return "UGL::" + baseStr;
                }
                if (canonicalName == baseStr + "2" || canonicalName == baseStr + "3" || canonicalName == baseStr + "4")
                {
                    return "UGL::" + canonicalName;
                }
            }
            return canonicalName;
        }

        std::string buildShaderTypePath(const std::vector<std::string> &segments)
        {
            if (segments.empty())
            {
                return "<whole element>";
            }

            std::string result;
            for (const auto &segment : segments)
            {
                if (segment == "[]")
                {
                    result += "[]";
                    continue;
                }
                if (!result.empty())
                {
                    result += ".";
                }
                result += segment;
            }
            return result;
        }

        std::vector<std::string> pathForRecordSizeMismatch(const clang::CXXRecordDecl *recordDecl, const std::vector<std::string> &path)
        {
            std::vector<std::string> result = path;
            if (recordDecl == nullptr)
            {
                return result;
            }

            const clang::FieldDecl *lastField = nullptr;
            for (const auto *field : recordDecl->fields())
            {
                if (field != nullptr)
                {
                    lastField = field;
                }
            }

            if (lastField != nullptr)
            {
                result.emplace_back(lastField->getNameAsString() + " (implicit tail padding after this member)");
                return result;
            }

            const std::string recordName = recordDecl->getQualifiedNameAsString();
            if (!recordName.empty())
            {
                result.emplace_back(recordName);
            }
            return result;
        }

        struct ScalarVectorLayoutInfo
        {
            std::string scalarName;
            uint64_t componentSize = 4;
            uint64_t componentCount = 1;
        };

        struct ShaderBackendTypeLayout
        {
            uint64_t size = 0;
            uint64_t align = 1;
            std::optional<uint64_t> arrayStride;
        };

        struct ShaderBackendFieldLayout
        {
            const clang::FieldDecl *field = nullptr;
            uint64_t offset = 0;
            ShaderBackendTypeLayout typeLayout;
        };

        uint64_t alignUpTo(uint64_t value, uint64_t alignment)
        {
            if (alignment <= 1)
            {
                return value;
            }
            return ((value + alignment - 1) / alignment) * alignment;
        }

        std::string stripTypeNamePrefix(std::string name)
        {
            static constexpr std::string_view kPrefixes[] = {"const ", "volatile ", "struct ", "class ", "::"};
            for (const std::string_view prefix : kPrefixes)
            {
                while (name.starts_with(prefix))
                {
                    name.erase(0, prefix.size());
                }
            }
            if (const size_t separator = name.rfind("::"); separator != std::string::npos)
            {
                name = name.substr(separator + 2);
            }
            return name;
        }

        /** Scalar-type layout rule entry for table-driven scalar/vector parsing. */
        struct ScalarTypeRule
        {
            std::string_view canonical;
            std::string_view alias1;
            std::string_view alias2;
            uint64_t componentSize;
        };

        std::optional<ScalarVectorLayoutInfo> parseScalarVectorTypeName(std::string name)
        {
            name = stripTypeNamePrefix(std::move(name));
            static constexpr ScalarTypeRule kRules[] = {
                {"float", "", "", 4},
                {"double", "", "", 4},
                {"half", "", "", 2},
                {"int", "int32_t", "", 4},
                {"uint", "uint32_t", "unsigned int", 4},
                {"bool", "_Bool", "", 4},
            };
            for (const ScalarTypeRule &rule : kRules)
            {
                if (name == rule.canonical || name == std::string(rule.canonical) + "1" ||
                    (!rule.alias1.empty() && name == rule.alias1) ||
                    (!rule.alias2.empty() && name == rule.alias2))
                {
                    return ScalarVectorLayoutInfo{.scalarName = std::string(rule.canonical), .componentSize = rule.componentSize, .componentCount = 1};
                }
                if (std::string_view(name).starts_with(rule.canonical) && name.size() == rule.canonical.size() + 1 &&
                    name.back() >= '2' && name.back() <= '4')
                {
                    return ScalarVectorLayoutInfo{
                        .scalarName = std::string(rule.canonical),
                        .componentSize = rule.componentSize,
                        .componentCount = static_cast<uint64_t>(name.back() - '0'),
                    };
                }
            }
            return std::nullopt;
        }

        class ShaderBufferLayoutValidator
        {
        public:
            ShaderBufferLayoutValidator(const BaseASTVisitor &visitor, std::string_view backendName, std::string_view layoutName)
                : mVisitor(visitor)
                , mBackendName(backendName)
                , mLayoutName(layoutName)
            {
            }

            void validateBindGroupInfoMap(const BindGroupInfoMap &bindGroupInfoMap) const
            {
                for (const auto &[slotIndex, bindGroupInfo] : bindGroupInfoMap)
                {
                    (void)slotIndex;
                    if (bindGroupInfo.isRenderSet)
                    {
                        continue;
                    }

                    for (const auto &resourceBinding : bindGroupInfo.resourceBindings)
                    {
                        if (!shouldValidateResourceBinding(resourceBinding))
                        {
                            continue;
                        }

                        std::vector<std::string> path;
                        validateType(resourceBinding.elementType, resourceBinding, bindGroupInfo.typeDecl, path);
                    }
                }
            }

            /** Recursively validates Args buffer elements using the same layout rules as existing BindGroup buffers. */
            void validateArgumentType(clang::QualType type, const clang::CXXRecordDecl &owner,
                                      const clang::FieldDecl *field = nullptr) const
            {
                type = type.getUnqualifiedType();
                if (const auto *array = context().getAsArrayType(type))
                {
                    validateArgumentType(array->getElementType(), owner, field);
                    return;
                }
                const auto *record = type->getAsCXXRecordDecl();
                if (record == nullptr) return;
                const auto name = record->getQualifiedNameAsString();
                const auto *specialization = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(record);
                if (specialization != nullptr && (name == "UGL::StructuredBuffer" || name == "UGL::RWStructuredBuffer" || name == "UGL::UniformBuffer" || name == "UGL::BufferComponent"))
                {
                    BaseShaderResourceBinding binding;
                    binding.fieldDecl = field;
                    binding.kind = name == "UGL::UniformBuffer" ? BaseShaderResourceKind::UniformBuffer : BaseShaderResourceKind::StorageBuffer;
                    binding.access = name == "UGL::RWStructuredBuffer" ? BaseShaderResourceAccess::ReadWrite : BaseShaderResourceAccess::ReadOnly;
                    binding.elementType = specialization->getTemplateArgs()[0].getAsType();
                    std::vector<std::string> path;
                    validateType(binding.elementType, binding, &owner, path);
                    return;
                }
                if (specialization != nullptr && (name == "UGL::BindGroup" || name == "UGL::RenderSet" || name == "UGL::RenderSetView"))
                {
                    const auto *targetRecord = specialization->getTemplateArgs()[0].getAsType()->getAsCXXRecordDecl();
                    validateArgumentType(specialization->getTemplateArgs()[0].getAsType(), targetRecord != nullptr ? *targetRecord : owner, field);
                    return;
                }
                if (specialization != nullptr &&
                    (name == "eastl::array" || name == "std::array" || (name.starts_with("std::") && name.ends_with("::array"))) &&
                    specialization->getTemplateArgs().size() >= 1u &&
                    specialization->getTemplateArgs()[0].getKind() == clang::TemplateArgument::Type)
                {
                    validateArgumentType(specialization->getTemplateArgs()[0].getAsType(), owner, field);
                    return;
                }
                if (name.starts_with("UGL::") || name.starts_with("std::") || name.starts_with("eastl::")) return;
                for (const auto *member : record->fields()) validateArgumentType(member->getType(), owner, member);
            }

        private:
            const BaseASTVisitor &mVisitor;
            std::string mBackendName;
            std::string mLayoutName;

            bool shouldValidateResourceBinding(const BaseShaderResourceBinding &resourceBinding) const
            {
                return resourceBinding.kind == BaseShaderResourceKind::UniformBuffer ||
                       resourceBinding.kind == BaseShaderResourceKind::StorageBuffer;
            }

            clang::ASTContext &context() const
            {
                return *mVisitor.Context;
            }

            std::string typeName(const clang::QualType &type) const
            {
                if (type.isNull())
                {
                    return "<null>";
                }
                return const_cast<BaseASTVisitor &>(mVisitor).generateTypeCanonicalName(type);
            }

            clang::QualType stripPointerReferenceAndQualifiers(clang::QualType type) const
            {
                if (type.isNull())
                {
                    return type;
                }
                if (type->isReferenceType())
                {
                    type = type.getNonReferenceType();
                }
                if (!type.isNull() && type->isPointerType())
                {
                    type = type->getPointeeType();
                }
                return type.getUnqualifiedType();
            }

            std::optional<ScalarVectorLayoutInfo> classifyScalarVectorType(const clang::QualType &type) const
            {
                const clang::QualType resolvedType = stripPointerReferenceAndQualifiers(type);
                if (resolvedType.isNull())
                {
                    return std::nullopt;
                }

                const std::string generatedName = normalizeUGLScalarVectorCanonicalName(typeName(resolvedType));
                if (auto info = parseScalarVectorTypeName(generatedName))
                {
                    return info;
                }
                if (auto info = parseScalarVectorTypeName(resolvedType.getAsString()))
                {
                    return info;
                }

                const auto *recordType = resolvedType->getAs<clang::RecordType>();
                if (recordType == nullptr)
                {
                    return std::nullopt;
                }

                const auto *specializationDecl = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(recordType->getDecl());
                if (specializationDecl == nullptr || specializationDecl->getSpecializedTemplate() == nullptr)
                {
                    return std::nullopt;
                }

                const std::string templateName = specializationDecl->getSpecializedTemplate()->getQualifiedNameAsString();
                if (templateName != "glm::vec" && !templateName.ends_with("::vec"))
                {
                    return std::nullopt;
                }

                const clang::TemplateArgumentList &templateArgs = specializationDecl->getTemplateArgs();
                if (templateArgs.size() < 2 || templateArgs.get(0).getKind() != clang::TemplateArgument::Integral || templateArgs.get(1).getKind() != clang::TemplateArgument::Type)
                {
                    return std::nullopt;
                }

                auto scalarInfo = parseScalarVectorTypeName(templateArgs.get(1).getAsType().getAsString());
                if (!scalarInfo)
                {
                    scalarInfo = parseScalarVectorTypeName(typeName(templateArgs.get(1).getAsType()));
                }
                if (!scalarInfo)
                {
                    return std::nullopt;
                }

                const uint64_t componentCount = static_cast<uint64_t>(templateArgs.get(0).getAsIntegral().getZExtValue());
                if (componentCount < 1 || componentCount > 4)
                {
                    return std::nullopt;
                }

                scalarInfo->componentCount = componentCount;
                return scalarInfo;
            }

            bool isBackendOpaqueRecord(const clang::CXXRecordDecl *recordDecl) const
            {
                if (recordDecl == nullptr)
                {
                    return false;
                }
                const std::string qualifiedName = recordDecl->getQualifiedNameAsString();
                return qualifiedName.starts_with("glm::") ||
                       qualifiedName.starts_with("std::") ||
                       qualifiedName.starts_with("UGL::");
            }

            /** Computes UGL matrix storage from its vector dimensions; buffer policies must not reuse the Host size. */
            std::optional<ShaderBackendTypeLayout> computeMatrixLayout(const clang::QualType &type, bool useDslLayout) const
            {
                const auto *recordDecl = stripPointerReferenceAndQualifiers(type)->getAsCXXRecordDecl();
                const auto *specialization = llvm::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>(recordDecl);
                if (specialization == nullptr || specialization->getSpecializedTemplate() == nullptr ||
                    specialization->getSpecializedTemplate()->getQualifiedNameAsString() != "UGL::Matrix")
                {
                    return std::nullopt;
                }
                const clang::TemplateArgumentList &arguments = specialization->getTemplateArgs();
                if (arguments.size() != 3 || arguments[0].getKind() != clang::TemplateArgument::Type ||
                    arguments[1].getKind() != clang::TemplateArgument::Integral || arguments[2].getKind() != clang::TemplateArgument::Integral)
                {
                    return std::nullopt;
                }
                auto scalar = classifyScalarVectorType(arguments[0].getAsType());
                if (!scalar) { return std::nullopt; }
                const uint64_t vectorCount = arguments[1].getAsIntegral().getZExtValue();
                scalar->componentCount = arguments[2].getAsIntegral().getZExtValue();
                uint64_t stride = scalar->componentSize * scalar->componentCount;
                uint64_t alignment = scalar->componentSize;
                if (!useDslLayout)
                {
                    const ShaderBackendTypeLayout vectorLayout = makeScalarVectorLayout(*scalar);
                    stride = vectorLayout.size;
                    alignment = vectorLayout.align;
                }
                return ShaderBackendTypeLayout{.size = vectorCount * stride, .align = alignment, .arrayStride = std::nullopt};
            }

            const clang::CXXRecordDecl *getUserRecordDecl(const clang::QualType &type) const
            {
                const clang::QualType resolvedType = stripPointerReferenceAndQualifiers(type);
                if (resolvedType.isNull() || classifyScalarVectorType(resolvedType).has_value())
                {
                    return nullptr;
                }

                const auto *recordDecl = resolvedType->getAsCXXRecordDecl();
                if (recordDecl == nullptr)
                {
                    return nullptr;
                }
                if (const auto *definition = recordDecl->getDefinition())
                {
                    recordDecl = definition;
                }
                if (isBackendOpaqueRecord(recordDecl) || !recordDecl->isCompleteDefinition())
                {
                    return nullptr;
                }
                return recordDecl;
            }

            ShaderBackendTypeLayout makeScalarVectorLayout(const ScalarVectorLayoutInfo &info) const
            {
                uint64_t size = info.componentSize * info.componentCount;
                uint64_t align = info.componentSize;
                if (info.componentCount == 2)
                {
                    align = info.componentSize * 2;
                }
                else if (info.componentCount >= 3)
                {
                    align = info.componentSize * 4;
                    size = info.componentSize * 4;
                }

                return ShaderBackendTypeLayout{
                    .size = size,
                    .align = std::max<uint64_t>(align, 1),
                    .arrayStride = std::nullopt,
                };
            }

            ShaderBackendTypeLayout makeHostEquivalentLayout(const clang::QualType &type) const
            {
                return ShaderBackendTypeLayout{
                    .size = static_cast<uint64_t>(context().getTypeSizeInChars(type).getQuantity()),
                    .align = std::max<uint64_t>(static_cast<uint64_t>(context().getTypeAlignInChars(type).getQuantity()), 1),
                    .arrayStride = std::nullopt,
                };
            }

            /** Computes backend (useDslLayout=false) or DSL/C++ (useDslLayout=true) type layout. */
            ShaderBackendTypeLayout computeTypeLayout(const clang::QualType &type, bool useDslLayout) const
            {
                const clang::QualType resolvedType = stripPointerReferenceAndQualifiers(type);
                if (resolvedType.isNull())
                {
                    return {};
                }

                if (const auto *arrayType = context().getAsConstantArrayType(resolvedType))
                {
                    const ShaderBackendTypeLayout elementLayout = computeTypeLayout(arrayType->getElementType(), useDslLayout);
                    const uint64_t elementCount = static_cast<uint64_t>(arrayType->getSize().getZExtValue());
                    const uint64_t stride = useDslLayout
                        ? std::max<uint64_t>(elementLayout.size, 1)
                        : alignUpTo(elementLayout.size, std::max<uint64_t>(elementLayout.align, 1));
                    return ShaderBackendTypeLayout{
                        .size = stride * elementCount,
                        .align = std::max<uint64_t>(elementLayout.align, 1),
                        .arrayStride = stride,
                    };
                }

                if (context().getAsArrayType(resolvedType) != nullptr)
                {
                    return makeHostEquivalentLayout(resolvedType);
                }

                if (auto scalarVectorInfo = classifyScalarVectorType(resolvedType))
                {
                    if (useDslLayout)
                    {
                        return ShaderBackendTypeLayout{
                            .size = scalarVectorInfo->componentSize * scalarVectorInfo->componentCount,
                            .align = scalarVectorInfo->componentSize,
                            .arrayStride = std::nullopt,
                        };
                    }
                    return makeScalarVectorLayout(*scalarVectorInfo);
                }

                if (auto matrixLayout = computeMatrixLayout(resolvedType, useDslLayout))
                {
                    return *matrixLayout;
                }

                if (const auto *recordDecl = getUserRecordDecl(resolvedType))
                {
                    return computeRecordLayout(recordDecl, useDslLayout).first;
                }

                return makeHostEquivalentLayout(resolvedType);
            }

            /** Computes record layout and per-field offsets under either backend or DSL layout rules. */
            std::pair<ShaderBackendTypeLayout, std::vector<ShaderBackendFieldLayout>> computeRecordLayout(const clang::CXXRecordDecl *recordDecl, bool useDslLayout) const
            {
                uint64_t offset = 0;
                uint64_t maxAlign = std::max<uint64_t>(1u, static_cast<uint64_t>(recordDecl->getMaxAlignment()) / 8u);
                std::vector<ShaderBackendFieldLayout> fields;

                for (const auto &base : recordDecl->bases())
                {
                    const auto *baseRecord = getUserRecordDecl(base.getType());
                    if (baseRecord == nullptr || baseRecord->isEmpty())
                    {
                        continue;
                    }
                    const auto [baseLayout, baseFields] = computeRecordLayout(baseRecord, useDslLayout);
                    const uint64_t baseAlign = std::max<uint64_t>(baseLayout.align, 1u);
                    offset = alignUpTo(offset, baseAlign);
                    maxAlign = std::max(maxAlign, baseAlign);
                    for (auto baseField : baseFields)
                    {
                        baseField.offset += offset;
                        fields.push_back(std::move(baseField));
                    }
                    offset += baseLayout.size;
                }

                for (const auto *field : recordDecl->fields())
                {
                    if (field == nullptr)
                    {
                        continue;
                    }

                    const ShaderBackendTypeLayout fieldLayout = computeTypeLayout(field->getType(), useDslLayout);
                    const uint64_t explicitAlign = static_cast<uint64_t>(field->getMaxAlignment()) / 8u;
                    const uint64_t fieldAlign = std::max<uint64_t>({fieldLayout.align, explicitAlign, 1u});
                    offset = alignUpTo(offset, fieldAlign);
                    maxAlign = std::max(maxAlign, fieldAlign);
                    fields.push_back(ShaderBackendFieldLayout{
                        .field = field,
                        .offset = offset,
                        .typeLayout = fieldLayout,
                    });
                    offset += fieldLayout.size;
                }

                const ShaderBackendTypeLayout recordLayout{
                    .size = alignUpTo(offset, maxAlign),
                    .align = maxAlign,
                    .arrayStride = std::nullopt,
                };
                return {recordLayout, fields};
            }

            std::string wrapperTypeName(const BaseShaderResourceBinding &resourceBinding) const
            {
                if (resourceBinding.kind == BaseShaderResourceKind::UniformBuffer)
                {
                    return "UniformBuffer";
                }
                if (resourceBinding.access == BaseShaderResourceAccess::ReadWrite)
                {
                    return "RWStructuredBuffer";
                }
                return "StructuredBuffer";
            }

            std::string suggestionForPolicy() const
            {
                return "Metal buffer structs use natural Metal alignment: float3/int3/uint3 occupy a four-component slot in arrays and structs. Use float4, split the value into scalar fields, or add explicit backend-neutral padding so the C++ and shader offsets are identical.";
            }

            void reportMismatch(const BaseShaderResourceBinding &resourceBinding,
                                const clang::CXXRecordDecl *bindGroupDecl,
                                const std::vector<std::string> &path,
                                const std::string &what,
                                uint64_t hostValue,
                                uint64_t backendValue) const
            {
                const std::string bindGroupName = bindGroupDecl == nullptr ? "<unknown>" : bindGroupDecl->getQualifiedNameAsString();
                const std::string fieldName = resourceBinding.fieldDecl == nullptr ? "<unknown>" : resourceBinding.fieldDecl->getNameAsString();

                std::ostringstream message;
                message << mBackendName << " " << wrapperTypeName(resourceBinding)
                        << " buffer layout mismatch for BindGroup \"" << bindGroupName
                        << "\" field \"" << fieldName
                        << "\" element type \"" << (resourceBinding.elementTypeName.empty() ? typeName(resourceBinding.elementType) : resourceBinding.elementTypeName)
                        << "\" at member path \"" << buildShaderTypePath(path)
                        << "\": DSL/C++ " << what << " = " << hostValue
                        << " bytes, but " << mLayoutName << " " << what << " = " << backendValue
                        << " bytes. " << suggestionForPolicy();
                mVisitor.reportError(resourceBinding.fieldDecl != nullptr ? static_cast<const clang::Decl *>(resourceBinding.fieldDecl) : static_cast<const clang::Decl *>(bindGroupDecl), message.str());
            }

            void validateType(const clang::QualType &type,
                              const BaseShaderResourceBinding &resourceBinding,
                              const clang::CXXRecordDecl *bindGroupDecl,
                              std::vector<std::string> &path) const
            {
                if (mVisitor.hasError())
                {
                    return;
                }
                const clang::QualType resolvedType = stripPointerReferenceAndQualifiers(type);
                if (resolvedType.isNull())
                {
                    return;
                }

                const ShaderBackendTypeLayout dslLayout = computeTypeLayout(resolvedType, true);
                const ShaderBackendTypeLayout backendLayout = computeTypeLayout(resolvedType, false);

                if (const auto *arrayType = context().getAsConstantArrayType(resolvedType))
                {
                    if (!backendLayout.arrayStride || !dslLayout.arrayStride)
                    {
                        return;
                    }
                    if (*dslLayout.arrayStride != *backendLayout.arrayStride)
                    {
                        reportMismatch(resourceBinding, bindGroupDecl, path, "array stride", *dslLayout.arrayStride, *backendLayout.arrayStride);
                        return;
                    }

                    path.emplace_back("[]");
                    validateType(arrayType->getElementType(), resourceBinding, bindGroupDecl, path);
                    path.pop_back();
                    if (mVisitor.hasError())
                    {
                        return;
                    }

                    if (dslLayout.size != backendLayout.size)
                    {
                        reportMismatch(resourceBinding, bindGroupDecl, path, "size", dslLayout.size, backendLayout.size);
                    }
                    return;
                }

                const auto *recordDecl = getUserRecordDecl(resolvedType);
                if (recordDecl != nullptr)
                {
                    const auto [dslRecordLayout, dslFields] = computeRecordLayout(recordDecl, true);
                    const auto [recordLayout, backendFields] = computeRecordLayout(recordDecl, false);

                    for (size_t index = 0; index < dslFields.size() && index < backendFields.size(); ++index)
                    {
                        const clang::FieldDecl *field = dslFields[index].field;
                        path.emplace_back(field->getNameAsString());
                        if (dslFields[index].offset != backendFields[index].offset)
                        {
                            reportMismatch(resourceBinding, bindGroupDecl, path, "offset", dslFields[index].offset, backendFields[index].offset);
                            path.pop_back();
                            return;
                        }
                        validateType(field->getType(), resourceBinding, bindGroupDecl, path);
                        path.pop_back();
                        if (mVisitor.hasError())
                        {
                            return;
                        }
                    }

                    if (dslRecordLayout.size != recordLayout.size)
                    {
                        const std::vector<std::string> sizeMismatchPath = pathForRecordSizeMismatch(recordDecl, path);
                        reportMismatch(resourceBinding, bindGroupDecl, sizeMismatchPath, "size", dslRecordLayout.size, recordLayout.size);
                    }
                    return;
                }

                if (dslLayout.size != backendLayout.size)
                {
                    reportMismatch(resourceBinding, bindGroupDecl, path, "size", dslLayout.size, backendLayout.size);
                }
            }
        };
    } // namespace

    void validateMSLShaderBufferLayouts(const BaseASTVisitor &visitor, const BindGroupInfoMap &bindGroupInfoMap)
    {
        if (visitor.Context == nullptr)
        {
            return;
        }
        ShaderBufferLayoutValidator validator(visitor,
                                              "MSL/Metal",
                                              "Metal buffer-struct");
        validator.validateBindGroupInfoMap(bindGroupInfoMap);
    }
    void validateMSLConstructorArgumentBufferLayouts(const BaseASTVisitor &visitor, const clang::CXXRecordDecl &record)
    {
        ShaderBufferLayoutValidator validator(visitor, "MSL/Metal", "Metal buffer-struct");
        for (const auto *field : record.fields())
        {
            for (const auto *attribute : field->specific_attrs<clang::AnnotateAttr>())
            {
                if (attribute->getAnnotation().starts_with("Args"))
                {
                    validator.validateArgumentType(field->getType(), record, field);
                }
            }
        }
    }
} // namespace UGLC::CodeGen
