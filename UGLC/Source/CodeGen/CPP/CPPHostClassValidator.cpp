#include "CPPVisitor.hpp"

#include <CodeGen/UGLC.Constants.hpp>

#include <algorithm>
#include <clang/AST/ASTContext.h>
#include <clang/AST/DeclTemplate.h>

namespace UGLC::CodeGen::CPP
{
    namespace
    {
        /** Portable clip-array ceiling from Vulkan's minimum maxClipDistances limit. */
        constexpr uint32_t MaximumPortableClipDistanceCount = 8u;

        bool isPortableClipDistanceField(const clang::FieldDecl &field)
        {
            const clang::ConstantArrayType *arrayType =
                field.getASTContext().getAsConstantArrayType(field.getType());
            return arrayType != nullptr &&
                arrayType->getElementType()->isSpecificBuiltinType(clang::BuiltinType::Float) &&
                arrayType->getSize().getZExtValue() > 0u &&
                arrayType->getSize().getZExtValue() <= MaximumPortableClipDistanceCount;
        }
    } // namespace

    int CPPVisitor::parseValidatedFieldAttributeLocation(
        const clang::FieldDecl *fieldDecl,
        const std::string &renderClassName,
        const std::string &missingPrefix,
        const std::string &recordRole,
        const std::string &recordTypeName)
    {
        std::vector<std::string> matchedAttributes;
        for (const auto *attr : getAllAttributes(fieldDecl))
        {
            const std::string rawAttribute = generateRawAttribute(attr);
            if (isExactIndexedAttribute(rawAttribute, mUGLAttributeAttributeName))
            {
                matchedAttributes.emplace_back(rawAttribute);
            }
        }
        if (matchedAttributes.empty())
        {
            reportError(fieldDecl, "RenderClass \"" + renderClassName + "\" requires " + missingPrefix + " of " + recordRole + " \"" + recordTypeName + "\" to declare an explicit [[AttributeN]]. Field \"" + fieldDecl->getNameAsString() + "\" is missing one.");
            return -1;
        }
        if (matchedAttributes.size() > 1)
        {
            reportError(fieldDecl, "RenderClass \"" + renderClassName + "\" field \"" + fieldDecl->getNameAsString() + "\" in " + recordRole + " \"" + recordTypeName + "\" declares multiple [[AttributeN]] annotations.");
            return -1;
        }
        const int location = getAttributeNumber(matchedAttributes.front(), mUGLAttributeAttributeName);
        if (location < 0)
        {
            reportError(fieldDecl, "RenderClass \"" + renderClassName + "\" field \"" + fieldDecl->getNameAsString() + "\" in " + recordRole + " \"" + recordTypeName + "\" has an invalid attribute annotation. Expected [[Attribute0]], [[Attribute1]], etc.");
            return -1;
        }
        return location;
    }

    void CPPVisitor::validateAttachmentRecordFields(
        const clang::CXXRecordDecl *decl,
        const std::string &ownerKind,
        const std::string &ownerName,
        const std::string &fieldPrefix,
        const std::string &mustBeClause,
        const std::string &duplicateDepthMsg,
        const std::string &depthNotLastMsg)
    {
        if (decl == nullptr || hasError())
        {
            return;
        }

        bool sawDepthAttachment = false;
        const auto fields = getAllFieldFromRecord(decl);
        for (size_t i = 0; i < fields.size(); ++i)
        {
            const auto *field = fields[i];
            const bool isColorLike = checkTypeCanonicalName(field->getType(), mUGLColorAttachmentName) ||
                checkTypeCanonicalName(field->getType(), mUGLPixelLocalColorAttachmentName);
            const bool isDepthLike = checkTypeCanonicalName(field->getType(), mUGLDepthAttachmentName) ||
                checkTypeCanonicalName(field->getType(), mUGLPixelLocalDepthAttachmentName);
            if (!isColorLike && !isDepthLike)
            {
                reportError(field, fieldPrefix + " field \"" + field->getNameAsString() + "\" " + mustBeClause + ", but found \"" + generateTypeCanonicalName(field->getType()) + "\".");
                return;
            }
            (void)requireAttachmentTemplateType(field, ownerKind, ownerName);
            if (hasError())
            {
                return;
            }
            if (isDepthLike)
            {
                if (sawDepthAttachment)
                {
                    reportError(field, duplicateDepthMsg);
                    return;
                }
                if (i + 1 != fields.size())
                {
                    reportError(field, depthNotLastMsg);
                    return;
                }
                sawDepthAttachment = true;
            }
        }
    }

    void CPPVisitor::validateShaderClassBindGroupSlots(const clang::CXXRecordDecl *decl, const clang::FunctionDecl *createFunc, const std::string &ownerKind)
    {
        if (decl == nullptr || createFunc == nullptr || hasError())
        {
            return;
        }
        for (const auto *parameter : createFunc->parameters())
        {
            for (const auto *attribute : parameter->specific_attrs<clang::AnnotateAttr>())
            {
                if (attribute->getAnnotation().starts_with("Args"))
                {
                    return;
                }
            }
        }

        const std::string slotRangeMessage =
            "The Metal backend only supports [[Slot0]] through [[Slot" + std::to_string(MaxBindGroupCount - 1) +
            "]] for shader bind-group parameters. Attributes beyond this range, such as [[Slot" +
            std::to_string(MaxBindGroupCount) + "]], are rejected before code generation.";
        std::unordered_map<int, const clang::ParmVarDecl *> usedSlotParams;
        for (unsigned paramIndex = 0; paramIndex < createFunc->getNumParams(); ++paramIndex)
        {
            const clang::ParmVarDecl *param = createFunc->getParamDecl(paramIndex);
            if (!checkTypeCanonicalName(param->getType(), mUGLBindGroupName) && !checkTypeCanonicalName(param->getType(), mUGLRenderSetName))
            {
                continue;
            }
            std::vector<std::string> matchedSlotAttributes;
            for (const auto *attr : getAllAttributes(param))
            {
                const std::string rawAttribute = generateRawAttribute(attr);
                if (isExactIndexedAttribute(rawAttribute, mUGLAttributeSlotName))
                {
                    matchedSlotAttributes.emplace_back(rawAttribute);
                }
            }
            if (matchedSlotAttributes.size() > 1)
            {
                reportError(param, ownerKind + " \"" + decl->getQualifiedNameAsString() + "\" parameter \"" + param->getNameAsString() + "\" declares multiple [[SlotN]] attributes.");
                return;
            }
            if (matchedSlotAttributes.empty())
            {
                reportError(param, ownerKind + " \"" + decl->getQualifiedNameAsString() + "\" parameter \"" + param->getNameAsString() + "\" of type \"" + generateTypeCanonicalName(param->getType()) + "\" must declare a supported [[SlotN]] attribute. " + slotRangeMessage + " Add one supported slot annotation or reduce the total number of bind groups.");
                return;
            }
            const int bindGroupIndex = getAttributeNumber(matchedSlotAttributes.front(), mUGLAttributeSlotName);
            if (bindGroupIndex < 0)
            {
                reportError(param, ownerKind + " \"" + decl->getQualifiedNameAsString() + "\" parameter \"" + param->getNameAsString() + "\" has an invalid slot annotation. Expected [[Slot0]], [[Slot1]], etc.");
                return;
            }
            if (bindGroupIndex >= MaxBindGroupCount)
            {
                reportError(param, ownerKind + " \"" + decl->getQualifiedNameAsString() + "\" uses bind group \"" + param->getNameAsString() + "\" on [[" + std::string(mUGLAttributeSlotName) + std::to_string(bindGroupIndex) + "]], but the Metal backend only supports " + std::to_string(MaxBindGroupCount) + " bind-group parameters per shader entry (buffer(0) through buffer(" + std::to_string(MaxBindGroupCount - 1) + ")). This slot would map to [[buffer(" + std::to_string(bindGroupIndex) + ")]]. Reduce the highest [[SlotN]] or the total number of bind groups.");
                return;
            }
            if (auto iter = usedSlotParams.find(bindGroupIndex); iter != usedSlotParams.end())
            {
                reportError(param, ownerKind + " \"" + decl->getQualifiedNameAsString() + "\" reuses [[Slot" + std::to_string(bindGroupIndex) + "]] on both parameter \"" + iter->second->getNameAsString() + "\" and parameter \"" + param->getNameAsString() + "\".");
                return;
            }
            usedSlotParams.emplace(bindGroupIndex, param);
        }
    }

    std::vector<CPPVisitor::VertexAttributeLayoutInfo> CPPVisitor::getValidatedVertexAttributeLayout(const clang::ParmVarDecl *vertexInputParam, const std::string &renderClassName)
    {
        const auto *vertexInputRecord = getUnqualifiedType(vertexInputParam->getType())->getAsCXXRecordDecl();
        if (vertexInputRecord == nullptr)
        {
            reportError(vertexInputParam, "RenderClass \"" + renderClassName + "\" uses [[VertexInput0]] parameter \"" + vertexInputParam->getNameAsString() + "\" with non-record type \"" + generateTypeCanonicalName(vertexInputParam->getType()) + "\".");
            return {};
        }

        std::string vertexInputTypeName = vertexInputRecord->getQualifiedNameAsString();
        bool pushedTemplateContext = false;
        if (const auto *specializationDecl = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(vertexInputRecord);
            specializationDecl != nullptr && specializationDecl->getSpecializedTemplate() != nullptr)
        {
            pushTemplateSubstitutionContext(specializationDecl);
            vertexInputRecord = specializationDecl->getSpecializedTemplate()->getTemplatedDecl();
            vertexInputTypeName = generateTypeCanonicalName(vertexInputParam->getType());
            pushedTemplateContext = true;
        }

        std::vector<VertexAttributeLayoutInfo> layoutInfos;
        std::unordered_map<int, const clang::FieldDecl *> locationToFieldMap;
        for (const auto *fieldDecl : getAllFieldFromRecord(vertexInputRecord))
        {
            const int location = parseValidatedFieldAttributeLocation(fieldDecl, renderClassName, "every field", "vertex input", vertexInputTypeName);
            if (location < 0 || hasError())
            {
                layoutInfos.clear();
                break;
            }
            if (auto iter = locationToFieldMap.find(location); iter != locationToFieldMap.end())
            {
                reportError(fieldDecl, "RenderClass \"" + renderClassName + "\" vertex input \"" + vertexInputTypeName + "\" reuses [[Attribute" + std::to_string(location) + "]] on both field \"" + iter->second->getNameAsString() + "\" and field \"" + fieldDecl->getNameAsString() + "\".");
                layoutInfos.clear();
                break;
            }
            locationToFieldMap.emplace(location, fieldDecl);
            layoutInfos.push_back({.fieldDecl = fieldDecl, .shaderLocation = location});
        }
        std::sort(layoutInfos.begin(), layoutInfos.end(), [](const VertexAttributeLayoutInfo &lhs, const VertexAttributeLayoutInfo &rhs) {
            return lhs.shaderLocation < rhs.shaderLocation;
        });

        if (pushedTemplateContext)
        {
            popTemplateSubstitutionContext();
        }
        return layoutInfos;
    }

    std::unordered_map<int, CPPVisitor::RenderVaryingLayoutInfo> CPPVisitor::collectValidatedRenderVaryingLayout(const clang::CXXRecordDecl *recordDecl, const std::string &renderClassName, const std::string &recordRole, bool requirePosition)
    {
        std::unordered_map<int, RenderVaryingLayoutInfo> locationToFieldMap;
        if (recordDecl == nullptr || hasError())
        {
            return locationToFieldMap;
        }

        const std::string recordTypeName = recordDecl->getQualifiedNameAsString().empty() ? recordDecl->getNameAsString() : recordDecl->getQualifiedNameAsString();
        const clang::FieldDecl *positionField = nullptr;
        const clang::FieldDecl *primitiveIDField = nullptr;
        const clang::FieldDecl *barycentricsField = nullptr;
        const auto recordUniqueSemantic = [&](const clang::FieldDecl *fieldDecl, std::string_view attrName, const clang::FieldDecl *&slot) -> bool {
            if (!checkAttibuteByName(fieldDecl, attrName))
            {
                return false;
            }
            if (slot != nullptr)
            {
                reportError(fieldDecl, "RenderClass \"" + renderClassName + "\" " + recordRole + " \"" + recordTypeName + "\" declares duplicate [[" + std::string(attrName) + "]] fields \"" + slot->getNameAsString() + "\" and \"" + fieldDecl->getNameAsString() + "\".");
                return true;
            }
            slot = fieldDecl;
            return true;
        };

        for (const auto *fieldDecl : recordDecl->fields())
        {
            if (checkAttibuteByName(fieldDecl, mUGLAttributeClipDistanceName))
            {
                if (!isPortableClipDistanceField(*fieldDecl))
                {
                    reportError(fieldDecl, "RenderClass \"" + renderClassName + "\" [[ClipDistance]] must be a float array containing one to eight planes.");
                    return {};
                }
                continue;
            }
            if (recordUniqueSemantic(fieldDecl, mUGLAttributePositionName, positionField) ||
                recordUniqueSemantic(fieldDecl, mUGLAttributePrimitiveIDName, primitiveIDField) ||
                recordUniqueSemantic(fieldDecl, mUGLAttributeBarycentricsName, barycentricsField))
            {
                if (hasError()) { return {}; }
                continue;
            }

            const int location = parseValidatedFieldAttributeLocation(fieldDecl, renderClassName, "every non-system field", recordRole, recordTypeName);
            if (location < 0 || hasError())
            {
                return {};
            }
            if (auto iter = locationToFieldMap.find(location); iter != locationToFieldMap.end())
            {
                reportError(fieldDecl, "RenderClass \"" + renderClassName + "\" " + recordRole + " \"" + recordTypeName + "\" reuses [[Attribute" + std::to_string(location) + "]] on both field \"" + iter->second.fieldDecl->getNameAsString() + "\" and field \"" + fieldDecl->getNameAsString() + "\".");
                return {};
            }
            locationToFieldMap.emplace(location, RenderVaryingLayoutInfo{
                .fieldDecl = fieldDecl,
                .fieldType = getUnqualifiedType(fieldDecl->getType()),
            });
        }

        if (requirePosition && positionField == nullptr)
        {
            reportError(recordDecl, "RenderClass \"" + renderClassName + "\" requires " + recordRole + " \"" + recordTypeName + "\" to declare exactly one [[" + std::string(mUGLAttributePositionName) + "]] field.");
            return {};
        }
        return locationToFieldMap;
    }

    void CPPVisitor::validateVertexFragmentVaryingContract(const clang::CXXRecordDecl *vertexOutputRecord, const clang::CXXRecordDecl *fragmentInputRecord, const std::string &renderClassName)
    {
        if (vertexOutputRecord == nullptr || fragmentInputRecord == nullptr || hasError())
        {
            return;
        }

        const auto vertexLayout = collectValidatedRenderVaryingLayout(vertexOutputRecord, renderClassName, "vertex output", true);
        if (hasError()) { return; }
        const auto fragmentLayout = collectValidatedRenderVaryingLayout(fragmentInputRecord, renderClassName, "fragment input");
        if (hasError()) { return; }
        const std::string vertexOutputName = vertexOutputRecord->getQualifiedNameAsString().empty() ? vertexOutputRecord->getNameAsString() : vertexOutputRecord->getQualifiedNameAsString();
        const std::string fragmentInputName = fragmentInputRecord->getQualifiedNameAsString().empty() ? fragmentInputRecord->getNameAsString() : fragmentInputRecord->getQualifiedNameAsString();

        for (const auto &[location, fragmentInfo] : fragmentLayout)
        {
            auto vertexIter = vertexLayout.find(location);
            if (vertexIter == vertexLayout.end())
            {
                reportError(fragmentInfo.fieldDecl, "RenderClass \"" + renderClassName + "\" fragment input \"" + fragmentInputName + "\" field \"" + fragmentInfo.fieldDecl->getNameAsString() + "\" declares [[Attribute" + std::to_string(location) + "]], but vertex output \"" + vertexOutputName + "\" does not provide it.");
                return;
            }
            if (!Context->hasSameType(fragmentInfo.fieldType, vertexIter->second.fieldType))
            {
                reportError(fragmentInfo.fieldDecl, "RenderClass \"" + renderClassName + "\" fragment input \"" + fragmentInputName + "\" field \"" + fragmentInfo.fieldDecl->getNameAsString() + "\" declares [[Attribute" + std::to_string(location) + "]] with type \"" + generateTypeCanonicalName(fragmentInfo.fieldType) + "\", but vertex output \"" + vertexOutputName + "\" field \"" + vertexIter->second.fieldDecl->getNameAsString() + "\" uses type \"" + generateTypeCanonicalName(vertexIter->second.fieldType) + "\".");
                return;
            }
        }
    }

    const clang::FunctionDecl *CPPVisitor::requireCreateMethod(const clang::CXXRecordDecl *decl, const std::string &ownerKind) const
    {
        if (const auto *createFunc = getMethodFromClass(decl, "create", makeCreateMethodLookupOptions()))
        {
            return createFunc;
        }
        if (!hasError())
        {
            reportError(decl, ownerKind + " \"" + decl->getQualifiedNameAsString() + "\" is missing required constructor method \"create(...)\".");
        }
        return nullptr;
    }

    const clang::FunctionDecl *CPPVisitor::requireRendererRenderMethod(const clang::CXXRecordDecl *decl) const
    {
        MethodLookupOptions options;
        options.requireBody = true;
        if (const auto *renderFunc = getMethodFromClass(decl, "render", options))
        {
            return renderFunc;
        }
        if (!hasError())
        {
            reportError(decl, "Renderer \"" + decl->getQualifiedNameAsString() + "\" is missing required method \"render(...)\".");
        }
        return nullptr;
    }

    void CPPVisitor::validateFrameBufferFields(const clang::CXXRecordDecl *decl, const std::string &framebufferName)
    {
        validateAttachmentRecordFields(
            decl,
            "FrameBuffer",
            framebufferName,
            "FrameBuffer \"" + framebufferName + "\"",
            "must be declared as UGL::ColorAttachment<Format>, UGL::DepthStencilAttachment<Format>, UGL::PixelLocalColorAttachment<Format, ...>, or UGL::PixelLocalDepthAttachment<Format, ...>",
            "FrameBuffer \"" + framebufferName + "\" can not contain more than one depth attachment.",
            "FrameBuffer \"" + framebufferName + "\" requires depth attachment to be the last field.");
    }

    clang::QualType CPPVisitor::requireAttachmentTemplateType(const clang::FieldDecl *fieldDecl, const std::string &ownerKind, const std::string &ownerName) const
    {
        const auto templateArgs = getTemplateArgumentsFromType(fieldDecl->getType());
        if (templateArgs.empty() || templateArgs.front().getKind() != clang::TemplateArgument::Type || templateArgs.front().getAsType().isNull())
        {
            reportError(fieldDecl, ownerKind + " \"" + ownerName + "\" field \"" + fieldDecl->getNameAsString() + "\" requires exactly one concrete attachment format template argument.");
            return {};
        }
        return getUnqualifiedType(templateArgs.front().getAsType());
    }

    void CPPVisitor::validateRenderTargetRecord(const clang::CXXRecordDecl *recordDecl, const std::string &renderClassName)
    {
        if (recordDecl == nullptr || hasError())
        {
            return;
        }
        const std::string recordName = recordDecl->getQualifiedNameAsString().empty() ? recordDecl->getNameAsString() : recordDecl->getQualifiedNameAsString();
        validateAttachmentRecordFields(
            recordDecl,
            "RenderClass \"" + renderClassName + "\" render target",
            recordName,
            "RenderClass \"" + renderClassName + "\" render target \"" + recordName + "\"",
            "must be UGL::ColorAttachment<Format>, UGL::DepthStencilAttachment<Format>, UGL::PixelLocalColorAttachment<Format, ...>, or UGL::PixelLocalDepthAttachment<Format, ...>",
            "RenderClass \"" + renderClassName + "\" has more than one depth attachment in render target \"" + recordName + "\".",
            "RenderClass \"" + renderClassName + "\" requires depth attachment to be the last field in render target \"" + recordName + "\".");
    }

    void CPPVisitor::validateRenderSetComponentFieldAttributes(const clang::FieldDecl *fieldDecl, const std::string &renderSetName)
    {
        if (fieldDecl == nullptr || hasError())
        {
            return;
        }
        std::vector<std::string> illegalAttributes;
        for (const auto *attr : getAllAttributes(fieldDecl))
        {
            const std::string rawAttribute = generateRawAttribute(attr);
            if (isExactIndexedAttribute(rawAttribute, mUGLAttributeBindingName) || isExactIndexedAttribute(rawAttribute, mUGLAttributeSlotName))
            {
                illegalAttributes.emplace_back(rawAttribute);
            }
        }
        if (!illegalAttributes.empty())
        {
            reportError(fieldDecl, "RenderSet \"" + renderSetName + "\" field \"" + fieldDecl->getNameAsString() + "\" uses unsupported binding-style annotation(s) " + stringJoin(illegalAttributes, ", ") + ". RenderSet components must use [[RenderSetVertexBuffer]] / [[RenderSetIndexBuffer]] only where applicable.");
        }
    }

    void CPPVisitor::validateRenderSetTextureResourceCount(const clang::FieldDecl *fieldDecl, const std::string &renderSetName, int maxResourceCount) const
    {
        if (maxResourceCount <= 0)
        {
            reportError(fieldDecl, "RenderSet \"" + renderSetName + "\" texture component field \"" + fieldDecl->getNameAsString() + "\" requires MaxResourceCount to be greater than 0.");
        }
    }
} // namespace UGLC::CodeGen::CPP
