#include "CPPPixelLocalAnalysis.hpp"

#include <CodeGen/BaseASTVisitor.hpp>
#include <CodeGen/PixelLocalInputPlan.hpp>
#include <CodeGen/UGLC.Constants.hpp>

#include "clang/AST/Decl.h"
#include "clang/AST/ExprCXX.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/AST/TemplateBase.h"

#include <initializer_list>
#include <optional>
#include <vector>

namespace UGLC::CodeGen::CPP
{
    namespace
    {
        constexpr size_t PixelLocalAccessPolicyIndex = 1;
        constexpr size_t PixelLocalStoragePolicyIndex = 2;
        constexpr size_t PixelLocalLoadPolicyIndex = 3;
        constexpr size_t PixelLocalStorePolicyIndex = 4;

        enum class PixelLocalAccessPolicy { ReadOnly, WriteOnly, ReadWrite };
        enum class PixelLocalStoragePolicy { Transient, Persistent };
        enum class PixelLocalLoadPolicy { DontCare, Clear, Load };
        enum class PixelLocalStorePolicy { Discard, Store };

        template <typename Policy>
        struct PixelLocalEnumPolicyCase
        {
            const char *enumeratorName = nullptr;
            Policy policy;
        };

        template <typename Policy>
        std::optional<Policy> resolvePixelLocalEnumPolicy(
            BaseASTVisitor &visitor,
            const clang::FieldDecl *fieldDecl,
            size_t policyIndex,
            const char *policyName,
            const char *expectedEnumName,
            std::initializer_list<PixelLocalEnumPolicyCase<Policy>> cases)
        {
            const std::vector<clang::TemplateArgument> templateArgs = visitor.getTemplateArgumentsFromType(fieldDecl->getType());
            if (templateArgs.size() <= policyIndex)
            {
                visitor.reportError(fieldDecl, "Pixel-local attachment field \"" + fieldDecl->getNameAsString() + "\" is missing its " + std::string(policyName) + " policy.");
                return std::nullopt;
            }
            const clang::TemplateArgument &policyArgument = templateArgs[policyIndex];
            if (policyArgument.getKind() != clang::TemplateArgument::Integral)
            {
                visitor.reportError(fieldDecl, "Pixel-local attachment field \"" + fieldDecl->getNameAsString() + "\" must use a " + std::string(expectedEnumName) + " enum value for its " + std::string(policyName) + " policy.");
                return std::nullopt;
            }
            const clang::QualType policyType = visitor.getUnqualifiedType(policyArgument.getIntegralType());
            const auto *enumType = policyType->getAs<clang::EnumType>();
            const clang::EnumDecl *enumDecl = enumType == nullptr ? nullptr : enumType->getDecl()->getCanonicalDecl();
            const std::string actualEnumName = enumDecl == nullptr ? visitor.generateTypeCanonicalName(policyType) : enumDecl->getQualifiedNameAsString();
            if (enumDecl == nullptr || actualEnumName != expectedEnumName)
            {
                visitor.reportError(fieldDecl, "Pixel-local attachment field \"" + fieldDecl->getNameAsString() + "\" uses " + std::string(policyName) + " policy enum type \"" + actualEnumName + "\", expected \"" + std::string(expectedEnumName) + "\".");
                return std::nullopt;
            }
            const int64_t policyValue = policyArgument.getAsIntegral().getExtValue();
            for (const auto &policyCase : cases)
            {
                for (const clang::EnumConstantDecl *enumerator : enumDecl->enumerators())
                {
                    if (enumerator->getNameAsString() == policyCase.enumeratorName && enumerator->getInitVal().getExtValue() == policyValue)
                    {
                        return policyCase.policy;
                    }
                }
            }
            visitor.reportError(fieldDecl, "Pixel-local attachment field \"" + fieldDecl->getNameAsString() + "\" uses unsupported " + std::string(policyName) + " policy value \"" + std::to_string(policyValue) + "\".");
            return std::nullopt;
        }

        std::optional<PixelLocalAccessPolicy> resolvePixelLocalAccessPolicy(BaseASTVisitor &visitor, const clang::FieldDecl *fieldDecl)
        {
            return resolvePixelLocalEnumPolicy<PixelLocalAccessPolicy>(
                visitor, fieldDecl, PixelLocalAccessPolicyIndex, "PixelLocalAccess", "UGL::PixelLocalAccess",
                {{"ReadOnly", PixelLocalAccessPolicy::ReadOnly}, {"WriteOnly", PixelLocalAccessPolicy::WriteOnly}, {"ReadWrite", PixelLocalAccessPolicy::ReadWrite}});
        }

        std::optional<PixelLocalStoragePolicy> resolvePixelLocalStoragePolicy(BaseASTVisitor &visitor, const clang::FieldDecl *fieldDecl)
        {
            return resolvePixelLocalEnumPolicy<PixelLocalStoragePolicy>(
                visitor, fieldDecl, PixelLocalStoragePolicyIndex, "PixelLocalStorage", "UGL::PixelLocalStorage",
                {{"Transient", PixelLocalStoragePolicy::Transient}, {"Persistent", PixelLocalStoragePolicy::Persistent}});
        }

        std::optional<PixelLocalLoadPolicy> resolvePixelLocalLoadPolicy(BaseASTVisitor &visitor, const clang::FieldDecl *fieldDecl)
        {
            return resolvePixelLocalEnumPolicy<PixelLocalLoadPolicy>(
                visitor, fieldDecl, PixelLocalLoadPolicyIndex, "PixelLocalLoad", "UGL::PixelLocalLoad",
                {{"DontCare", PixelLocalLoadPolicy::DontCare}, {"Clear", PixelLocalLoadPolicy::Clear}, {"Load", PixelLocalLoadPolicy::Load}});
        }

        std::optional<PixelLocalStorePolicy> resolvePixelLocalStorePolicy(BaseASTVisitor &visitor, const clang::FieldDecl *fieldDecl)
        {
            return resolvePixelLocalEnumPolicy<PixelLocalStorePolicy>(
                visitor, fieldDecl, PixelLocalStorePolicyIndex, "PixelLocalStore", "UGL::PixelLocalStore",
                {{"Discard", PixelLocalStorePolicy::Discard}, {"Store", PixelLocalStorePolicy::Store}});
        }

        void validatePixelLocalStoragePolicy(BaseASTVisitor &visitor, const clang::FieldDecl *fieldDecl)
        {
            const auto storage = resolvePixelLocalStoragePolicy(visitor, fieldDecl);
            if (!storage.has_value() || *storage != PixelLocalStoragePolicy::Transient)
            {
                return;
            }
            const auto load = resolvePixelLocalLoadPolicy(visitor, fieldDecl);
            const auto store = resolvePixelLocalStorePolicy(visitor, fieldDecl);
            if ((load.has_value() && *load == PixelLocalLoadPolicy::Load) ||
                (store.has_value() && *store == PixelLocalStorePolicy::Store))
            {
                visitor.reportError(fieldDecl, "Pixel-local attachment field \"" + fieldDecl->getNameAsString() + "\" is declared PixelLocalStorage::Transient but requests persistent load/store semantics. Use PixelLocalLoad::Clear or DontCare with PixelLocalStore::Discard, or declare PixelLocalStorage::Persistent and back it with a persistent texture.");
            }
        }

        void validatePixelLocalColorAttachmentIndex(BaseASTVisitor &visitor, const clang::FieldDecl *field, uint32_t colorIndex)
        {
            if (colorIndex >= 64u)
            {
                visitor.reportError(field, "Pixel-local render target uses more than 64 color attachments; the current RHI attachment access mask supports up to 64 color slots.");
            }
        }

        bool isSameFunctionDecl(const clang::FunctionDecl *lhs, const clang::FunctionDecl *rhs)
        {
            return lhs != nullptr && rhs != nullptr && lhs->getCanonicalDecl() == rhs->getCanonicalDecl();
        }

        bool isUGLFunctionCall(const clang::CallExpr *callExpr, const std::string &qualifiedName)
        {
            const clang::FunctionDecl *callee = callExpr != nullptr ? callExpr->getDirectCallee() : nullptr;
            return callee != nullptr && callee->getQualifiedNameAsString() == qualifiedName;
        }
    } // namespace

    class PixelLocalReadCallValidator final : public clang::RecursiveASTVisitor<PixelLocalReadCallValidator>
    {
    public:
        PixelLocalReadCallValidator(const CPPPixelLocalAnalysis &analysis, BaseASTVisitor &visitor, const clang::FunctionDecl *currentFunction, const clang::FunctionDecl *allowedPixelFunction)
            : mAnalysis(analysis), mVisitor(visitor), mCurrentFunction(currentFunction), mAllowedPixelFunction(allowedPixelFunction)
        {
        }

        bool VisitVarDecl(clang::VarDecl *decl)
        {
            mAnalysis.validateAttachmentValueObjectVar(decl);
            return !mVisitor.hasError();
        }

        bool VisitCXXMemberCallExpr(clang::CXXMemberCallExpr *expr)
        {
            const clang::CXXMethodDecl *method = expr == nullptr ? nullptr : expr->getMethodDecl();
            if (method == nullptr || method->getNameAsString() != "read" ||
                mVisitor.getClassCanonicalName(method->getParent(), nullptr) != mUGLPixelLocalColorAttachmentName)
            {
                return true;
            }
            if (isSameFunctionDecl(mCurrentFunction, mAllowedPixelFunction) &&
                PixelLocalInputPlan::isDirectPixelLocalInputFieldRead(mVisitor, mCurrentFunction, expr))
            {
                return true;
            }
            mVisitor.reportError(
                expr,
                "PixelLocalColorAttachment::read() must be called directly on a PixelLocalColorAttachment field of a [[PixelLocalInput]] framebuffer parameter in IPixelLocalRenderClass::pixel(...).");
            return false;
        }

    private:
        const CPPPixelLocalAnalysis &mAnalysis;
        BaseASTVisitor &mVisitor;
        const clang::FunctionDecl *mCurrentFunction = nullptr;
        const clang::FunctionDecl *mAllowedPixelFunction = nullptr;
    };

    CPPPixelLocalAnalysis::CPPPixelLocalAnalysis(BaseASTVisitor &visitor)
        : mVisitor(visitor)
    {
    }

    bool CPPPixelLocalAnalysis::renderTargetHasPixelLocalAttachment(const clang::CXXRecordDecl *recordDecl) const
    {
        if (recordDecl == nullptr)
        {
            return false;
        }
        for (const clang::FieldDecl *field : recordDecl->fields())
        {
            if (isPixelLocalAttachmentType(field->getType()))
            {
                return true;
            }
        }
        return false;
    }

    bool CPPPixelLocalAnalysis::isPixelLocalAttachmentType(const clang::QualType &type) const
    {
        const clang::CXXRecordDecl *recordDecl = mVisitor.getUnqualifiedType(type)->getAsCXXRecordDecl();
        const std::string typeName = mVisitor.getClassCanonicalName(recordDecl, nullptr);
        return typeName == mUGLPixelLocalColorAttachmentName || typeName == mUGLPixelLocalDepthAttachmentName;
    }

    void CPPPixelLocalAnalysis::validateAttachmentValueObjectVar(const clang::VarDecl *decl) const
    {
        if (decl == nullptr || !decl->isLocalVarDecl() || !decl->hasInit() || !isPixelLocalAttachmentType(decl->getType()))
        {
            return;
        }
        mVisitor.reportError(
            decl,
            "Pixel-local attachment local variable \"" + decl->getNameAsString() + "\" has type \"" + mVisitor.generateTypeCanonicalName(decl->getType()) + "\". PixelLocalColorAttachment/PixelLocalDepthAttachment value copy or move construction is treated as deleted; call read() directly on the [[PixelLocalInput]] framebuffer field instead.");
    }

    void CPPPixelLocalAnalysis::validateInputAndReadUsage(const clang::CXXRecordDecl *decl, const clang::FunctionDecl *allowedPixelFunction) const
    {
        for (const clang::CXXMethodDecl *method : decl->methods())
        {
            if (mVisitor.hasError())
            {
                return;
            }
            if (PixelLocalInputPlan::functionHasPixelLocalInputParameter(mVisitor, method) && !isSameFunctionDecl(method, allowedPixelFunction))
            {
                mVisitor.reportError(method, "[[PixelLocalInput]] parameters are only valid on IPixelLocalRenderClass::pixel(...).");
                return;
            }
            if (method->hasBody())
            {
                PixelLocalReadCallValidator readValidator(*this, mVisitor, method, allowedPixelFunction);
                readValidator.TraverseStmt(method->getBody());
            }
        }
    }

    void CPPPixelLocalAnalysis::accumulateReadAccess(const clang::FunctionDecl *shaderFunc, PixelLocalAttachmentAccessMask &access) const
    {
        if (shaderFunc == nullptr || mVisitor.hasError())
        {
            return;
        }
        for (const auto &parameterPlan : PixelLocalInputPlan::collectFunctionPlan(mVisitor, shaderFunc).parameters)
        {
            if (mVisitor.hasError()) { return; }
            for (const auto &attachment : parameterPlan.attachments)
            {
                validatePixelLocalColorAttachmentIndex(mVisitor, attachment.fieldDecl, attachment.colorAttachmentIndex);
                if (mVisitor.hasError()) { return; }
                const auto accessPolicy = resolvePixelLocalAccessPolicy(mVisitor, attachment.fieldDecl);
                if (!accessPolicy.has_value()) { return; }
                if (*accessPolicy == PixelLocalAccessPolicy::WriteOnly)
                {
                    mVisitor.reportError(attachment.fieldDecl, "Pixel-local attachment field \"" + attachment.fieldDecl->getNameAsString() + "\" is declared PixelLocalAccess::WriteOnly but is read by a pixel-local entry.");
                    return;
                }
                access.colorReadMask |= (uint64_t{1u} << attachment.colorAttachmentIndex);
            }
        }
    }

    void CPPPixelLocalAnalysis::accumulateWriteAccess(
        const clang::CXXRecordDecl *renderTargetRecord,
        const PixelLocalFieldAnalysis::RenderTargetWriteFieldAnalysis &writeAnalysis,
        bool isPixelOnlyOperation,
        PixelLocalAttachmentAccessMask &access) const
    {
        if (renderTargetRecord == nullptr || mVisitor.hasError())
        {
            return;
        }
        const auto checkWritePolicy = [&](const clang::FieldDecl *field) {
            const auto accessPolicy = resolvePixelLocalAccessPolicy(mVisitor, field);
            if (accessPolicy.has_value() && *accessPolicy == PixelLocalAccessPolicy::ReadOnly)
            {
                mVisitor.reportError(field, "Pixel-local attachment field \"" + field->getNameAsString() + "\" is declared PixelLocalAccess::ReadOnly but is written by a pixel-local entry.");
            }
        };

        uint32_t colorIndex = 0u;
        for (const clang::FieldDecl *field : renderTargetRecord->fields())
        {
            if (mVisitor.hasError()) { return; }
            const std::string fieldTypeName = mVisitor.getClassCanonicalName(field->getType()->getAsCXXRecordDecl(), nullptr);
            const bool writesField = writeAnalysis.conservativeAllWrites || writeAnalysis.fields.contains(field->getNameAsString());
            if (fieldTypeName == mUGLColorAttachmentName || fieldTypeName == mUGLPixelLocalColorAttachmentName)
            {
                validatePixelLocalColorAttachmentIndex(mVisitor, field, colorIndex);
                if (mVisitor.hasError()) { return; }
                if (fieldTypeName == mUGLPixelLocalColorAttachmentName && writesField)
                {
                    checkWritePolicy(field);
                    if (mVisitor.hasError()) { return; }
                }
                if (writesField)
                {
                    access.colorWriteMask |= (uint64_t{1u} << colorIndex);
                }
                ++colorIndex;
            }
            else if (fieldTypeName == mUGLDepthAttachmentName || fieldTypeName == mUGLPixelLocalDepthAttachmentName)
            {
                if (isPixelOnlyOperation)
                {
                    if (writesField)
                    {
                        mVisitor.reportError(
                            field,
                            "IPixelLocalRenderClass::pixel() cannot write " + std::string(fieldTypeName == mUGLPixelLocalDepthAttachmentName ? "PixelLocalDepthAttachment" : "depth attachment") + " field \"" + field->getNameAsString() + "\". Write native depth from IRenderClass::fragment(), or store depth needed by later pixel-local passes in a PixelLocalColorAttachment field.");
                        return;
                    }
                    access.depthWrite = false;
                }
                else
                {
                    if (writesField && fieldTypeName == mUGLPixelLocalDepthAttachmentName)
                    {
                        checkWritePolicy(field);
                    }
                    access.depthWrite = writesField;
                }
            }
        }
    }

    void CPPPixelLocalAnalysis::validateEntryAccess(
        const clang::FunctionDecl *shaderFunc,
        const PixelLocalAttachmentAccessMask &access,
        const PixelLocalFieldAnalysis::RenderTargetWriteFieldAnalysis &writeAnalysis) const
    {
        if (mVisitor.hasError() || (access.colorReadMask & access.colorWriteMask) == 0u)
        {
            return;
        }
        mVisitor.reportError(
            shaderFunc,
            writeAnalysis.conservativeAllWrites
                ? "Pixel-local entry reads color attachments and returns a framebuffer write pattern UGLC cannot analyze precisely. Assign the returned framebuffer fields directly, or split the dependency with nextPixelLocalPass()."
                : "Pixel-local entry reads and writes the same color attachment in one phase. Use nextPixelLocalPass() to read values produced by an earlier pixel-local task.");
    }

    std::optional<PixelLocalAttachmentAccessMask> CPPPixelLocalAnalysis::resolveRenderClassAccess(const clang::CXXRecordDecl *renderClassDecl) const
    {
        if (renderClassDecl == nullptr || mVisitor.hasError())
        {
            return std::nullopt;
        }
        const bool isPixelLocalRenderClass = mVisitor.checkDerivedClassByName(renderClassDecl, mUGLPixelLocalRenderClassBaseName);
        if (!isPixelLocalRenderClass && !mVisitor.checkDerivedClassByName(renderClassDecl, mUGLRenderClassBaseName))
        {
            return std::nullopt;
        }

        const auto *vertexMethod = mVisitor.getMethodFromClass(renderClassDecl, mUGLVertexShaderFunctionName, mVisitor.makeVertexShaderMethodLookupOptions());
        const auto *pixelMethod = mVisitor.getMethodFromClass(renderClassDecl, mUGLPixelShaderFunctionName, mVisitor.makeFragmentShaderMethodLookupOptions(std::nullopt));
        const clang::FunctionDecl *entryMethod = isPixelLocalRenderClass
            ? pixelMethod
            : mVisitor.getMethodFromClass(renderClassDecl, mUGLFragmentShaderFunctionName,
                mVisitor.makeFragmentShaderMethodLookupOptions(vertexMethod != nullptr ? std::optional<clang::QualType>(vertexMethod->getReturnType()) : std::nullopt));
        if (entryMethod == nullptr || mVisitor.hasError())
        {
            return std::nullopt;
        }
        const auto *renderTargetRecord = PixelLocalFieldAnalysis::getSelfOrPointeeCXXRecordDecl(entryMethod->getReturnType());
        if (renderTargetRecord == nullptr)
        {
            return std::nullopt;
        }

        PixelLocalAttachmentAccessMask access = {};
        const auto writeAnalysis = PixelLocalFieldAnalysis::collectRenderTargetWriteFieldAnalysis(entryMethod, renderTargetRecord);
        if (isPixelLocalRenderClass)
        {
            accumulateReadAccess(entryMethod, access);
        }
        accumulateWriteAccess(renderTargetRecord, writeAnalysis, isPixelLocalRenderClass && pixelMethod != nullptr && entryMethod == pixelMethod, access);
        return access;
    }

    void CPPPixelLocalAnalysis::validatePassExpression(const clang::Expr *expr) const
    {
        if (mVisitor.hasError())
        {
            return;
        }
        const auto *callExpr = llvm::dyn_cast_or_null<clang::CallExpr>(PixelLocalFieldAnalysis::stripTransparentExprWrappers(expr));
        if (!isUGLFunctionCall(callExpr, "UGL::pixelLocalPass"))
        {
            return;
        }

        PixelLocalAttachmentAccessMask phaseAccess = {};
        bool phaseHasTask = false;
        for (const clang::Expr *arg : callExpr->arguments())
        {
            const auto *stripped = PixelLocalFieldAnalysis::stripTransparentExprWrappers(arg);
            if (isUGLFunctionCall(llvm::dyn_cast_or_null<clang::CallExpr>(stripped), "UGL::nextPixelLocalPass"))
            {
                if (phaseHasTask)
                {
                    phaseAccess = {};
                    phaseHasTask = false;
                }
                continue;
            }
            const clang::Expr *renderClassObject = nullptr;
            if (const auto *operatorCall = llvm::dyn_cast_or_null<clang::CXXOperatorCallExpr>(stripped);
                operatorCall != nullptr && operatorCall->getOperator() == clang::OO_Call && operatorCall->getNumArgs() > 0)
            {
                renderClassObject = PixelLocalFieldAnalysis::stripTransparentExprWrappers(operatorCall->getArg(0));
            }
            else if (const auto *memberCall = llvm::dyn_cast_or_null<clang::CXXMemberCallExpr>(stripped);
                     memberCall != nullptr && memberCall->getMethodDecl() != nullptr &&
                     memberCall->getMethodDecl()->getNameAsString() == "draw")
            {
                renderClassObject = PixelLocalFieldAnalysis::stripTransparentExprWrappers(memberCall->getImplicitObjectArgument());
            }
            if (renderClassObject == nullptr)
            {
                continue;
            }
            const auto templateArgs = mVisitor.getTemplateArgumentsFromType(renderClassObject->getType());
            if (templateArgs.empty() || templateArgs.front().getKind() != clang::TemplateArgument::Type)
            {
                continue;
            }
            const auto taskAccess = resolveRenderClassAccess(templateArgs.front().getAsType()->getAsCXXRecordDecl());
            if (mVisitor.hasError())
            {
                return;
            }
            if (!taskAccess.has_value())
            {
                continue;
            }
            phaseAccess.colorReadMask |= taskAccess->colorReadMask;
            phaseAccess.colorWriteMask |= taskAccess->colorWriteMask;
            phaseAccess.depthWrite = phaseAccess.depthWrite || taskAccess->depthWrite;
            phaseHasTask = true;
            if ((taskAccess->colorReadMask & taskAccess->colorWriteMask) != 0u ||
                (phaseAccess.colorReadMask & phaseAccess.colorWriteMask) != 0u)
            {
                mVisitor.reportError(
                    arg,
                    "Pixel-local renderPass phase reads and writes the same color attachment across tasks. Insert nextPixelLocalPass() between the writer task and the reader task.");
                return;
            }
        }
    }

    std::string CPPPixelLocalAnalysis::resolveLoadOp(const clang::FieldDecl *fieldDecl) const
    {
        validatePixelLocalStoragePolicy(mVisitor, fieldDecl);
        const auto policy = resolvePixelLocalLoadPolicy(mVisitor, fieldDecl);
        if (!policy.has_value())
        {
            return "GVM::RHI::LoadOp::Undefined";
        }
        switch (*policy)
        {
        case PixelLocalLoadPolicy::Clear: return "GVM::RHI::LoadOp::Clear";
        case PixelLocalLoadPolicy::Load: return "GVM::RHI::LoadOp::Load";
        case PixelLocalLoadPolicy::DontCare: return "GVM::RHI::LoadOp::Undefined";
        }
        return "GVM::RHI::LoadOp::Undefined";
    }

    std::string CPPPixelLocalAnalysis::resolveStoreOp(const clang::FieldDecl *fieldDecl) const
    {
        validatePixelLocalStoragePolicy(mVisitor, fieldDecl);
        const auto policy = resolvePixelLocalStorePolicy(mVisitor, fieldDecl);
        if (!policy.has_value())
        {
            return "GVM::RHI::StoreOp::Discard";
        }
        switch (*policy)
        {
        case PixelLocalStorePolicy::Store: return "GVM::RHI::StoreOp::Store";
        case PixelLocalStorePolicy::Discard: return "GVM::RHI::StoreOp::Discard";
        }
        return "GVM::RHI::StoreOp::Discard";
    }
} // namespace UGLC::CodeGen::CPP
