#include "BaseASTVisitor.hpp"
#include "UGLC.Constants.hpp"

#include <clang/AST/DeclTemplate.h>
#include <llvm/Support/Casting.h>

namespace UGLC::CodeGen
{
    namespace
    {
        bool isAnyShaderResourceHandleType(const BaseASTVisitor &visitor, const clang::QualType &type)
        {
            return visitor.isBindGroupHandleType(type) || visitor.isRenderSetHandleType(type) || visitor.isShaderResourceHandleType(type);
        }

        bool isHostResourceHandleType(const BaseASTVisitor &visitor, const clang::QualType &type)
        {
            static constexpr std::string_view kHostNames[] = {
                mUGLHostBufferName, mUGLHostBufferRangeName, mUGLHostTextureName,
                mUGLHostTextureViewName, mUGLHostDeviceName, mUGLHostQueueName,
            };
            for (const std::string_view name : kHostNames)
            {
                if (visitor.checkTypeCanonicalName(type, name))
                {
                    return true;
                }
            }
            return false;
        }

        bool functionSignatureUsesShaderResourceHandles(const BaseASTVisitor &visitor, const clang::FunctionDecl *func)
        {
            if (func == nullptr)
            {
                return false;
            }
            if (isAnyShaderResourceHandleType(visitor, func->getReturnType()))
            {
                return true;
            }
            for (const auto *param : func->parameters())
            {
                if (param != nullptr && isAnyShaderResourceHandleType(visitor, param->getType()))
                {
                    return true;
                }
            }
            return false;
        }
    } // namespace

    bool BaseASTVisitor::isTopLevel(const clang::Decl *decl) const
    {
        const clang::DeclContext *context = decl->getLexicalDeclContext();
        return context->isTranslationUnit() || context->isNamespace();
    }

    bool BaseASTVisitor::checkDerivedClassByName(const clang::CXXRecordDecl *decl, std::string_view name) const
    {
        const clang::CXXRecordDecl *definition = decl == nullptr ? nullptr : decl->getDefinition();
        if (definition == nullptr)
        {
            return false;
        }
        for (auto baseClass : definition->bases())
        {
            const auto *baseRecordDecl = getUnqualifiedType(baseClass.getType())->getAsCXXRecordDecl();
            if (baseRecordDecl != nullptr && getClassCanonicalName(baseRecordDecl) == name)
            {
                return true;
            }
        }
        return false;
    }

    bool BaseASTVisitor::checkTypeCanonicalName(const clang::QualType &type, std::string_view name) const
    {
        const clang::QualType unqualifiedType = getUnqualifiedType(type);
        if (const auto *templateSpecType = unqualifiedType->getAs<clang::TemplateSpecializationType>())
        {
            if (const auto *recordTemplateDecl = llvm::dyn_cast_or_null<clang::ClassTemplateDecl>(templateSpecType->getTemplateName().getAsTemplateDecl()))
            {
                return getClassCanonicalName(recordTemplateDecl->getTemplatedDecl()) == name;
            }
        }
        const auto *recordDecl = unqualifiedType->getAsCXXRecordDecl();
        return recordDecl != nullptr && getClassCanonicalName(recordDecl) == name;
    }

    bool BaseASTVisitor::isBindGroupHandleType(const clang::QualType &type) const
    {
        return checkTypeCanonicalName(type, mUGLBindGroupName);
    }

    bool BaseASTVisitor::isRenderSetHandleType(const clang::QualType &type) const
    {
        return checkTypeCanonicalName(type, mUGLRenderSetName);
    }

    bool BaseASTVisitor::isShaderResourceHandleType(const clang::QualType &type) const
    {
        static constexpr std::string_view kResourceNames[] = {
            mUGLShaderUniformBufferName, mUGLShaderStructuredBufferName, mUGLShaderRWStructuredBufferName,
            mUGLShaderTexture2DName, mUGLShaderRWTexture2DName,
            mUGLShaderTexture2DArrayName, mUGLShaderRWTexture2DArrayName, mUGLShaderTexture3DName,
            mUGLShaderRWTexture3DName, mUGLShaderSamplerName,
        };
        for (const std::string_view name : kResourceNames)
        {
            if (checkTypeCanonicalName(type, name))
            {
                return true;
            }
        }
        return false;
    }

    bool BaseASTVisitor::isShaderResourceOrBindingType(const clang::QualType &type) const
    {
        return isAnyShaderResourceHandleType(*this, type) || isHostResourceHandleType(*this, type);
    }

    bool BaseASTVisitor::recordUsesShaderResourceHandles(const clang::CXXRecordDecl *decl) const
    {
        if (decl == nullptr)
        {
            return false;
        }
        if (const auto *specializationDecl = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(decl);
            specializationDecl != nullptr && specializationDecl->getSpecializedTemplate() != nullptr)
        {
            decl = specializationDecl->getSpecializedTemplate()->getTemplatedDecl();
        }
        const clang::CXXRecordDecl *definition = decl->getDefinition() != nullptr ? decl->getDefinition() : decl;
        for (const auto *field : definition->fields())
        {
            if (field != nullptr && isAnyShaderResourceHandleType(*this, field->getType()))
            {
                return true;
            }
        }
        for (const auto *method : definition->methods())
        {
            if (functionSignatureUsesShaderResourceHandles(*this, method))
            {
                return true;
            }
        }
        return false;
    }

    bool BaseASTVisitor::checkFunctionName(const clang::FunctionDecl *decl, std::string_view name) const
    {
        return decl->getNameAsString() == name;
    }

    bool BaseASTVisitor::shouldEmitNestedRecordDefinition(const clang::CXXRecordDecl *parentDecl, const clang::CXXRecordDecl *nestedDecl) const
    {
        return parentDecl != nullptr && nestedDecl != nullptr &&
               nestedDecl->isThisDeclarationADefinition() && !nestedDecl->isImplicit() &&
               nestedDecl->getCanonicalDecl() != parentDecl->getCanonicalDecl();
    }

    std::vector<clang::FieldDecl *> BaseASTVisitor::getAllFieldFromRecord(const clang::CXXRecordDecl *decl) const
    {
        std::vector<clang::FieldDecl *> fields;
        if (decl == nullptr)
        {
            return fields;
        }
        for (auto *field : decl->fields())
        {
            fields.emplace_back(field);
        }
        return fields;
    }

    const clang::ParmVarDecl *BaseASTVisitor::getParamFromFunctionWithAttribute(const clang::FunctionDecl *decl, std::string_view name) const
    {
        if (decl == nullptr)
        {
            return nullptr;
        }
        for (unsigned i = 0; i < decl->getNumParams(); ++i)
        {
            if (const clang::ParmVarDecl *param = decl->getParamDecl(i); checkAttibuteByName(param, name))
            {
                return param;
            }
        }
        return nullptr;
    }

    const clang::ParmVarDecl *BaseASTVisitor::getParamFromFunctionByName(const clang::FunctionDecl *decl, std::string_view name) const
    {
        if (decl == nullptr)
        {
            return nullptr;
        }
        for (unsigned i = 0; i < decl->getNumParams(); ++i)
        {
            const clang::ParmVarDecl *param = decl->getParamDecl(i);
            if (param != nullptr && param->getNameAsString() == name)
            {
                return param;
            }
        }
        return nullptr;
    }

    std::optional<clang::QualType> BaseASTVisitor::resolveRecordNestedTrueType(const clang::QualType &type) const
    {
        const auto *recordDecl = getUnqualifiedType(type)->getAsCXXRecordDecl();
        if (recordDecl == nullptr)
        {
            return std::nullopt;
        }
        for (const auto *innerDecl : recordDecl->decls())
        {
            if (const auto *typedefDecl = llvm::dyn_cast<clang::TypedefNameDecl>(innerDecl);
                typedefDecl != nullptr && typedefDecl->getNameAsString() == "TrueType")
            {
                return getUnqualifiedType(typedefDecl->getUnderlyingType());
            }
        }
        return std::nullopt;
    }

    clang::QualType BaseASTVisitor::getUnqualifiedType(const clang::QualType &type) const
    {
        clang::QualType realType = type;
        if (type->isPointerType())
        {
            realType = type->getPointeeType();
        }
        if (type->isReferenceType())
        {
            realType = type.getNonReferenceType();
        }
        while (realType->isArrayType())
        {
            realType = Context->getAsArrayType(realType)->getElementType();
        }
        realType = realType.getUnqualifiedType();
        if (const auto resolvedType = tryResolveTemplateSubstitutionType(realType); resolvedType.has_value())
        {
            return getUnqualifiedType(*resolvedType);
        }
        return realType;
    }
} // namespace UGLC::CodeGen
