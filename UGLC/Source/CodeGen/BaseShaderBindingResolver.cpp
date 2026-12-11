#include "BaseASTVisitor.hpp"
#include "MSL/MSLTextureTypes.hpp"
#include "UGLC.Constants.hpp"
#include "UGLIR/UGLIRTextureFormatTable.hpp"

#include <algorithm>
#include <functional>
#include <unordered_set>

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

        bool matchesUGLScalarOrVector(const std::string &canonicalName, const std::string_view base)
        {
            const std::string prefix = "UGL::" + std::string(base);
            if (canonicalName == prefix)
            {
                return true;
            }
            return canonicalName.size() == prefix.size() + 1 &&
                   canonicalName.starts_with(prefix) &&
                   canonicalName.back() >= '2' && canonicalName.back() <= '4';
        }

        std::string buildShaderTypePath(const std::vector<std::string> &segments)
        {
            if (segments.empty())
            {
                return "<element>";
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

        bool isKnownLeafShaderValueType(const std::string &canonicalName)
        {
            if (canonicalName.empty())
            {
                return false;
            }
            if (canonicalName.starts_with("UGL::"))
            {
                return true;
            }
            static constexpr std::string_view kLeafNames[] = {
                "_Bool", "bool", "std::nullptr_t", "float", "double", "half",
                "int", "unsigned int", "short", "unsigned short", "char", "unsigned char",
                "long", "unsigned long", "long long", "unsigned long long",
            };
            for (const std::string_view candidate : kLeafNames)
            {
                if (canonicalName == candidate)
                {
                    return true;
                }
            }
            return false;
        }

        std::string bindGroupFieldPrefix(const clang::CXXRecordDecl *bindGroupDecl, const clang::FieldDecl *fieldDecl)
        {
            return "BindGroup \"" + bindGroupDecl->getQualifiedNameAsString() + "\" field \"" + fieldDecl->getNameAsString() + "\"";
        }

        BaseShaderTextureSampleType resolveTextureSampleType(BaseASTVisitor &visitor,
                                                             const clang::QualType &sampleType,
                                                             const clang::FieldDecl *fieldDecl,
                                                             const clang::CXXRecordDecl *bindGroupDecl,
                                                             int unwrapDepth = 0)
        {
            if (unwrapDepth > 8)
            {
                visitor.reportError(fieldDecl, bindGroupFieldPrefix(bindGroupDecl, fieldDecl)
                                               + " exceeded sampled texture type resolution depth while inspecting \""
                                               + visitor.generateTypeCanonicalName(sampleType) + "\".");
                return BaseShaderTextureSampleType::Float;
            }
            const clang::QualType resolvedType = visitor.getUnqualifiedType(sampleType);
            const std::string canonicalName = normalizeUGLScalarVectorCanonicalName(visitor.generateTypeCanonicalName(resolvedType));
            std::string diagnosticTypeName = visitor.generateTypeCanonicalName(resolvedType);
            if (diagnosticTypeName == "_Bool")
            {
                diagnosticTypeName = "bool";
            }

            auto reportUnsupportedSampledType = [&]() {
                visitor.reportError(fieldDecl, bindGroupFieldPrefix(bindGroupDecl, fieldDecl)
                                               + " uses unsupported sampled texture type \"" + diagnosticTypeName
                                               + "\". Supported sampled texture element types must resolve to float/half, signed integer, unsigned integer, or UGL::TextureFormat::Depth*.");
            };

            if (resolvedType->isBooleanType() || matchesUGLScalarOrVector(canonicalName, "bool"))
            {
                reportUnsupportedSampledType();
                return BaseShaderTextureSampleType::Float;
            }
            if (canonicalName.starts_with("UGL::TextureFormat::Depth"))
            {
                return BaseShaderTextureSampleType::Depth;
            }
            if (resolvedType->isRealFloatingType() || matchesUGLScalarOrVector(canonicalName, "half") || matchesUGLScalarOrVector(canonicalName, "float"))
            {
                return BaseShaderTextureSampleType::Float;
            }
            if (resolvedType->isUnsignedIntegerType() || matchesUGLScalarOrVector(canonicalName, "uint"))
            {
                return BaseShaderTextureSampleType::Uint;
            }
            if (resolvedType->isSignedIntegerType() || matchesUGLScalarOrVector(canonicalName, "int"))
            {
                return BaseShaderTextureSampleType::Sint;
            }
            if (auto trueType = visitor.resolveRecordNestedTrueType(resolvedType))
            {
                return resolveTextureSampleType(visitor, *trueType, fieldDecl, bindGroupDecl, unwrapDepth + 1);
            }
            reportUnsupportedSampledType();
            return BaseShaderTextureSampleType::Float;
        }

        clang::QualType requireConcreteTypeTemplateArgument(BaseASTVisitor &visitor,
                                                            const clang::QualType &resourceType,
                                                            size_t index,
                                                            const clang::FieldDecl *fieldDecl,
                                                            const clang::CXXRecordDecl *bindGroupDecl)
        {
            const auto templateArgs = visitor.getTemplateArgumentsFromType(resourceType);
            if (templateArgs.size() != index + 1)
            {
                visitor.reportError(fieldDecl, bindGroupFieldPrefix(bindGroupDecl, fieldDecl)
                                               + " is declared as \"" + visitor.generateTypeCanonicalName(resourceType)
                                               + "\", but it requires exactly " + std::to_string(index + 1)
                                               + " template argument" + (index == 0 ? "" : "s") + ".");
                return {};
            }
            if (templateArgs[index].getKind() != clang::TemplateArgument::Type || templateArgs[index].getAsType().isNull())
            {
                visitor.reportError(fieldDecl, bindGroupFieldPrefix(bindGroupDecl, fieldDecl)
                                               + " is declared as \"" + visitor.generateTypeCanonicalName(resourceType)
                                               + "\", but template argument " + std::to_string(index) + " must be a concrete type.");
                return {};
            }
            return visitor.getUnqualifiedType(templateArgs[index].getAsType());
        }

        void validateShaderBufferElementType(BaseASTVisitor &visitor,
                                             const clang::QualType &elementType,
                                             const clang::FieldDecl *fieldDecl,
                                             const clang::CXXRecordDecl *bindGroupDecl,
                                             const std::string &wrapperTypeName)
        {
            if (elementType.isNull() || visitor.hasError())
            {
                return;
            }
            std::unordered_set<const clang::CXXRecordDecl *> visitedRecords;
            std::function<void(const clang::QualType &, std::vector<std::string> &)> validateType = [&](const clang::QualType &qt, std::vector<std::string> &path) {
                if (visitor.hasError() || qt.isNull())
                {
                    return;
                }
                const clang::QualType rawCanonical = visitor.Context == nullptr ? qt : visitor.Context->getCanonicalType(qt);
                const std::string rawTypeName = qt.getAsString();

                auto reportIllegalMember = [&](const std::string &offendingType, const std::string &reason) {
                    visitor.reportError(fieldDecl, bindGroupFieldPrefix(bindGroupDecl, fieldDecl)
                                                   + " uses " + wrapperTypeName + " element type \"" + visitor.generateTypeCanonicalName(elementType)
                                                   + "\", but member path \"" + buildShaderTypePath(path)
                                                   + "\" resolves to illegal shader data type \"" + offendingType + "\". " + reason);
                };

                // Check references, pointers, functions, and arrays BEFORE getUnqualifiedType strips them.
                if (rawCanonical->isReferenceType())
                {
                    reportIllegalMember(rawTypeName, wrapperTypeName + " element types cannot contain references.");
                    return;
                }
                if (rawCanonical->isPointerType() || rawCanonical->isMemberPointerType() || rawCanonical->isFunctionPointerType())
                {
                    reportIllegalMember(rawTypeName, wrapperTypeName + " element types cannot contain pointers.");
                    return;
                }
                if (rawCanonical->isFunctionType())
                {
                    reportIllegalMember(rawTypeName, wrapperTypeName + " element types cannot contain functions.");
                    return;
                }
                if (const auto *arrayType = llvm::dyn_cast<clang::ArrayType>(rawCanonical.getTypePtrOrNull()))
                {
                    path.emplace_back("[]");
                    validateType(arrayType->getElementType(), path);
                    path.pop_back();
                    return;
                }

                const clang::QualType resolvedType = visitor.getUnqualifiedType(qt);
                const clang::QualType semanticType = visitor.Context == nullptr ? resolvedType : visitor.Context->getCanonicalType(resolvedType);
                const std::string typeName = visitor.generateTypeCanonicalName(resolvedType);

                if (visitor.isShaderResourceOrBindingType(resolvedType) || visitor.isShaderResourceOrBindingType(semanticType))
                {
                    reportIllegalMember(typeName, wrapperTypeName + " element types may only contain plain shader data. Nested textures, samplers, bind groups, render sets, and host resource handles are not allowed.");
                    return;
                }
                if (semanticType->isBuiltinType() || semanticType->isEnumeralType() || isKnownLeafShaderValueType(typeName))
                {
                    return;
                }
                const auto *recordDecl = semanticType->getAsCXXRecordDecl();
                if (recordDecl == nullptr || !visitedRecords.emplace(recordDecl->getCanonicalDecl()).second)
                {
                    return;
                }
                const auto *definition = recordDecl->getDefinition();
                if (definition == nullptr)
                {
                    return;
                }
                for (const auto &base : definition->bases())
                {
                    validateType(base.getType(), path);
                    if (visitor.hasError()) { return; }
                }
                for (const auto *nestedField : definition->fields())
                {
                    path.emplace_back(nestedField->getNameAsString());
                    validateType(nestedField->getType(), path);
                    path.pop_back();
                    if (visitor.hasError()) { return; }
                }
            };
            std::vector<std::string> path;
            validateType(elementType, path);
        }

        void validateStorageTextureElementType(BaseASTVisitor &visitor,
                                               const clang::QualType &elementType,
                                               const clang::FieldDecl *fieldDecl,
                                               const clang::CXXRecordDecl *bindGroupDecl,
                                               const std::string &resourceTypeName)
        {
            if (elementType.isNull() || visitor.hasError())
            {
                return;
            }
            const std::string canonicalName = visitor.generateTypeCanonicalName(visitor.getUnqualifiedType(elementType));
            if (!canonicalName.starts_with("UGL::TextureFormat::"))
            {
                visitor.reportError(fieldDecl, bindGroupFieldPrefix(bindGroupDecl, fieldDecl)
                                               + " is declared as \"" + resourceTypeName
                                               + "\", but read-write storage textures require a UGL::TextureFormat::* template argument. Found \""
                                               + canonicalName + "\".");
                return;
            }
            if (canonicalName.starts_with("UGL::TextureFormat::Depth"))
            {
                visitor.reportError(fieldDecl, bindGroupFieldPrefix(bindGroupDecl, fieldDecl)
                                               + " uses storage texture format \"" + canonicalName
                                               + "\", but depth formats are read-only sampled textures and cannot be used with " + resourceTypeName + ".");
                return;
            }
            if (!UGLIR::isSupportedStorageTextureFormatToken(canonicalName))
            {
                visitor.reportError(fieldDecl, bindGroupFieldPrefix(bindGroupDecl, fieldDecl)
                                               + " uses unsupported storage texture format \"" + canonicalName
                                               + "\". UGLC currently only accepts storage texture formats with a valid MSL lowering and an explicit Vulkan image format lowering.");
            }
        }

        std::vector<BindGroupFieldBindingInfo> resolveFieldBindings(BaseASTVisitor &visitor,
                                                                    const clang::CXXRecordDecl *bindGroupDecl,
                                                                    const clang::FunctionDecl *createFunc)
        {
            std::vector<BindGroupFieldBindingInfo> result;
            if (bindGroupDecl == nullptr)
            {
                return result;
            }
            if (createFunc == nullptr)
            {
                createFunc = visitor.getMethodFromClass(bindGroupDecl, mUGLCTORFunctionName, visitor.makeCreateMethodLookupOptions());
                if (visitor.hasError())
                {
                    return {};
                }
            }

            const auto fields = visitor.getAllFieldFromRecord(bindGroupDecl);
            result.reserve(fields.size());

            std::vector<std::pair<int, const clang::FieldDecl *>> usedBindings;
            for (const auto *fieldDecl : fields)
            {
                const clang::Decl *bindingSourceDecl = fieldDecl;
                if (const auto *paramDecl = visitor.getParamFromFunctionByName(createFunc, fieldDecl->getNameAsString()))
                {
                    bindingSourceDecl = paramDecl;
                }
                if (fieldDecl != nullptr && fieldDecl->isInvalidDecl())
                {
                    visitor.reportError(fieldDecl, bindGroupFieldPrefix(bindGroupDecl, fieldDecl)
                                                   + " has an invalid declared type. Fix the underlying C++ type error before running UGLC code generation.");
                    return {};
                }
                if (bindingSourceDecl != nullptr && bindingSourceDecl->isInvalidDecl())
                {
                    visitor.reportError(bindingSourceDecl, bindGroupFieldPrefix(bindGroupDecl, fieldDecl)
                                                           + " maps to an invalid create(...) parameter declaration. Fix the underlying C++ type error before running UGLC code generation.");
                    return {};
                }

                std::vector<std::string> bindingAttributes;
                std::vector<std::string> legacySlotAttributes;
                for (const auto *attr : visitor.getAllAttributes(bindingSourceDecl))
                {
                    const std::string rawAttribute = visitor.generateRawAttribute(attr);
                    if (visitor.isExactIndexedAttribute(rawAttribute, mUGLAttributeBindingName))
                    {
                        bindingAttributes.emplace_back(rawAttribute);
                    }
                    else if (visitor.isExactIndexedAttribute(rawAttribute, mUGLAttributeSlotName))
                    {
                        legacySlotAttributes.emplace_back(rawAttribute);
                    }
                }
                if (!legacySlotAttributes.empty())
                {
                    visitor.reportError(bindingSourceDecl, bindGroupFieldPrefix(bindGroupDecl, fieldDecl)
                                                           + " uses legacy [[SlotN]] syntax. Bind-group resources must declare explicit [[BindingN]] attributes, while [[SlotN]] is reserved for shader-class BindGroup<...>/RenderSet<...> parameters.");
                    return {};
                }
                if (bindingAttributes.empty())
                {
                    visitor.reportError(bindingSourceDecl, bindGroupFieldPrefix(bindGroupDecl, fieldDecl)
                                                           + " requires an explicit [[BindingN]] attribute. Bind-group resources no longer default to declaration order.");
                    return {};
                }
                if (bindingAttributes.size() > 1)
                {
                    visitor.reportError(bindingSourceDecl, bindGroupFieldPrefix(bindGroupDecl, fieldDecl) + " declares multiple [[BindingN]] attributes.");
                    return {};
                }

                const int bindingIndex = visitor.getIndexedAttributeNumber(bindingAttributes.front(), mUGLAttributeBindingName);
                if (bindingIndex < 0)
                {
                    visitor.reportError(bindingSourceDecl, bindGroupFieldPrefix(bindGroupDecl, fieldDecl)
                                                           + " has an invalid binding annotation. Expected [[Binding0]], [[Binding1]], etc.");
                    return {};
                }
                if (bindingIndex >= MaxBindGroupResourceBindingCount)
                {
                    visitor.reportError(bindingSourceDecl, bindGroupFieldPrefix(bindGroupDecl, fieldDecl)
                                                           + " uses [[Binding" + std::to_string(bindingIndex)
                                                           + "]], but UGLC currently only supports [[Binding0]] through [[Binding"
                                                           + std::to_string(MaxBindGroupResourceBindingCount - 1) + "]] for bind-group resources.");
                    return {};
                }

                const auto dup = std::find_if(usedBindings.begin(), usedBindings.end(),
                                              [bindingIndex](const auto &entry) { return entry.first == bindingIndex; });
                if (dup != usedBindings.end())
                {
                    visitor.reportError(fieldDecl, "BindGroup \"" + bindGroupDecl->getQualifiedNameAsString()
                                                   + "\" reuses [[Binding" + std::to_string(bindingIndex)
                                                   + "]] on both field \"" + dup->second->getNameAsString()
                                                   + "\" and field \"" + fieldDecl->getNameAsString() + "\".");
                    return {};
                }
                usedBindings.emplace_back(bindingIndex, fieldDecl);
                result.push_back({fieldDecl, bindingIndex});
            }
            return result;
        }
    } // namespace

    std::vector<BaseShaderResourceBinding> BaseASTVisitor::resolveBaseShaderResourceBindings(const clang::CXXRecordDecl *bindGroupDecl, const clang::FunctionDecl *createFunc)
    {
        std::vector<BaseShaderResourceBinding> result;
        if (bindGroupDecl == nullptr || hasError())
        {
            return result;
        }
        const auto resolvedFieldBindings = resolveFieldBindings(*this, bindGroupDecl, createFunc);
        if (hasError())
        {
            return {};
        }
        result.reserve(resolvedFieldBindings.size());

        for (const auto &fieldBinding : resolvedFieldBindings)
        {
            BaseShaderResourceBinding baseBinding{};
            baseBinding.fieldDecl = fieldBinding.fieldDecl;
            baseBinding.bindingIndex = fieldBinding.bindingIndex;
            baseBinding.resourceType = getUnqualifiedType(fieldBinding.fieldDecl->getType());
            baseBinding.resourceTypeName = generateTypeCanonicalName(baseBinding.resourceType);

            auto populateBufferBinding = [&](BaseShaderResourceKind kind, BaseShaderResourceAccess access, const char *wrapperName) {
                baseBinding.kind = kind;
                baseBinding.access = access;
                baseBinding.elementType = requireConcreteTypeTemplateArgument(*this, baseBinding.resourceType, 0, fieldBinding.fieldDecl, bindGroupDecl);
                if (hasError() || baseBinding.elementType.isNull()) { return; }
                baseBinding.elementTypeName = generateTypeCanonicalName(baseBinding.elementType);
                validateShaderBufferElementType(*this, baseBinding.elementType, fieldBinding.fieldDecl, bindGroupDecl, wrapperName);
            };
            auto matchTextureDimension = [&](std::string_view name2D, std::string_view name2DArray, std::string_view name3D,
                                             BaseShaderTextureDimension &outDimension) -> bool {
                if (checkTypeCanonicalName(baseBinding.resourceType, name2D))
                {
                    outDimension = BaseShaderTextureDimension::Texture2D;
                    return true;
                }
                if (checkTypeCanonicalName(baseBinding.resourceType, name2DArray))
                {
                    outDimension = BaseShaderTextureDimension::Texture2DArray;
                    return true;
                }
                if (checkTypeCanonicalName(baseBinding.resourceType, name3D))
                {
                    outDimension = BaseShaderTextureDimension::Texture3D;
                    return true;
                }
                return false;
            };

            if (checkTypeCanonicalName(baseBinding.resourceType, mUGLShaderUniformBufferName))
            {
                populateBufferBinding(BaseShaderResourceKind::UniformBuffer, BaseShaderResourceAccess::ReadOnly, "UniformBuffer");
            }
            else if (checkTypeCanonicalName(baseBinding.resourceType, mUGLShaderStructuredBufferName))
            {
                populateBufferBinding(BaseShaderResourceKind::StorageBuffer, BaseShaderResourceAccess::ReadOnly, "StructuredBuffer");
            }
            else if (checkTypeCanonicalName(baseBinding.resourceType, mUGLShaderRWStructuredBufferName))
            {
                populateBufferBinding(BaseShaderResourceKind::StorageBuffer, BaseShaderResourceAccess::ReadWrite, "RWStructuredBuffer");
            }
            else if (matchTextureDimension(mUGLShaderTexture2DName, mUGLShaderTexture2DArrayName, mUGLShaderTexture3DName, baseBinding.dimension))
            {
                baseBinding.kind = BaseShaderResourceKind::SampledTexture;
                baseBinding.access = BaseShaderResourceAccess::ReadOnly;
                baseBinding.elementType = requireConcreteTypeTemplateArgument(*this, baseBinding.resourceType, 0, fieldBinding.fieldDecl, bindGroupDecl);
                if (!hasError() && !baseBinding.elementType.isNull())
                {
                    baseBinding.elementTypeName = generateTypeCanonicalName(baseBinding.elementType);
                    baseBinding.sampleType = resolveTextureSampleType(*this, baseBinding.elementType, fieldBinding.fieldDecl, bindGroupDecl);
                }
            }
            else if (matchTextureDimension(mUGLShaderRWTexture2DName, mUGLShaderRWTexture2DArrayName, mUGLShaderRWTexture3DName, baseBinding.dimension))
            {
                baseBinding.kind = BaseShaderResourceKind::StorageTexture;
                baseBinding.access = BaseShaderResourceAccess::ReadWrite;
                baseBinding.elementType = requireConcreteTypeTemplateArgument(*this, baseBinding.resourceType, 0, fieldBinding.fieldDecl, bindGroupDecl);
                if (!hasError() && !baseBinding.elementType.isNull())
                {
                    baseBinding.elementTypeName = generateTypeCanonicalName(baseBinding.elementType);
                    validateStorageTextureElementType(*this, baseBinding.elementType, fieldBinding.fieldDecl, bindGroupDecl, baseBinding.resourceTypeName);
                }
            }
            else if (checkTypeCanonicalName(baseBinding.resourceType, mUGLShaderSamplerName))
            {
                baseBinding.kind = BaseShaderResourceKind::Sampler;
            }
            else
            {
                reportError(fieldBinding.fieldDecl, "BindGroup \"" + bindGroupDecl->getQualifiedNameAsString()
                                                    + "\" contains unsupported field type \"" + baseBinding.resourceTypeName
                                                    + "\" on field \"" + fieldBinding.fieldDecl->getNameAsString() + "\".");
                return {};
            }
            if (hasError())
            {
                return {};
            }
            result.push_back(baseBinding);
        }
        return result;
    }
} // namespace UGLC::CodeGen
