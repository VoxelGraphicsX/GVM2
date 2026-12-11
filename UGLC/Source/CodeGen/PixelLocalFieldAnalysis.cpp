#include "PixelLocalFieldAnalysis.hpp"

#include <clang/AST/DeclCXX.h>
#include <clang/AST/DeclTemplate.h>
#include <clang/AST/ExprCXX.h>
#include <clang/AST/RecursiveASTVisitor.h>
#include <llvm/Support/Casting.h>

#include <string>
#include <unordered_map>
#include <utility>

namespace UGLC::CodeGen::PixelLocalFieldAnalysis
{
    const clang::Expr *stripTransparentExprWrappers(const clang::Expr *expr)
    {
        const clang::Expr *current = expr;
        while (current != nullptr)
        {
            current = current->IgnoreParens();
            if (const auto *castExpr = llvm::dyn_cast<clang::ImplicitCastExpr>(current))
            {
                current = castExpr->getSubExpr();
            }
            else if (const auto *cleanupsExpr = llvm::dyn_cast<clang::ExprWithCleanups>(current))
            {
                current = cleanupsExpr->getSubExpr();
            }
            else if (const auto *bindTemporaryExpr = llvm::dyn_cast<clang::CXXBindTemporaryExpr>(current))
            {
                current = bindTemporaryExpr->getSubExpr();
            }
            else if (const auto *materializeExpr = llvm::dyn_cast<clang::MaterializeTemporaryExpr>(current))
            {
                current = materializeExpr->getSubExpr();
            }
            else
            {
                return current;
            }
        }
        return expr;
    }

    const clang::CXXRecordDecl *getSelfOrPointeeCXXRecordDecl(clang::QualType type)
    {
        clang::QualType currentType = type;
        while (!currentType.isNull())
        {
            currentType = currentType.getCanonicalType().getUnqualifiedType();
            if (const auto *recordDecl = currentType->getAsCXXRecordDecl())
            {
                return recordDecl;
            }
            if (currentType->isPointerType() || currentType->isReferenceType())
            {
                currentType = currentType->getPointeeType();
                continue;
            }
            return nullptr;
        }
        return nullptr;
    }

    namespace
    {
        /** Returns true when a type refers to the target record or one of its concrete derived records. */
        bool isSameOrDerivedRecordType(clang::QualType lhs, const clang::CXXRecordDecl *rhs)
        {
            const clang::CXXRecordDecl *lhsRecord = getSelfOrPointeeCXXRecordDecl(lhs);
            if (lhsRecord == nullptr || rhs == nullptr)
            {
                return false;
            }
            lhsRecord = lhsRecord->getCanonicalDecl();
            rhs = rhs->getCanonicalDecl();
            return lhsRecord == rhs || lhsRecord->isDerivedFrom(rhs) || rhs->isDerivedFrom(lhsRecord);
        }

        bool directRecordHasFieldNamed(const clang::CXXRecordDecl *recordDecl, const std::string &fieldName)
        {
            if (recordDecl == nullptr)
            {
                return false;
            }
            for (const clang::FieldDecl *fieldDecl : recordDecl->fields())
            {
                if (fieldDecl != nullptr && fieldDecl->getNameAsString() == fieldName)
                {
                    return true;
                }
            }
            return false;
        }

        /** Returns true when a concrete record or its template pattern exposes a field with the requested name. */
        bool recordHasFieldNamed(const clang::CXXRecordDecl *recordDecl, const std::string &fieldName)
        {
            if (recordDecl == nullptr || fieldName.empty())
            {
                return false;
            }
            const clang::CXXRecordDecl *definition = recordDecl->getDefinition();
            if (definition != nullptr)
            {
                recordDecl = definition;
            }
            if (directRecordHasFieldNamed(recordDecl, fieldName))
            {
                return true;
            }
            const auto *specializationDecl = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(recordDecl);
            if (specializationDecl == nullptr || specializationDecl->getSpecializedTemplate() == nullptr)
            {
                return false;
            }
            const clang::CXXRecordDecl *patternDecl = specializationDecl->getSpecializedTemplate()->getTemplatedDecl();
            return directRecordHasFieldNamed(patternDecl == nullptr ? nullptr : patternDecl->getDefinition(), fieldName);
        }

        bool isDeclRefToParameter(const clang::Expr *expr, const clang::ParmVarDecl *param)
        {
            const auto *declRef = expr != nullptr && param != nullptr
                ? llvm::dyn_cast_or_null<clang::DeclRefExpr>(stripTransparentExprWrappers(expr))
                : nullptr;
            return declRef != nullptr && declRef->getDecl() == param;
        }

        /** Returns the body statement that should be analyzed for concrete declarations and template instantiations. */
        clang::Stmt *getFunctionBodyForAnalysis(const clang::FunctionDecl *shaderFunc)
        {
            if (shaderFunc == nullptr)
            {
                return nullptr;
            }
            if (clang::Stmt *body = shaderFunc->getBody())
            {
                return body;
            }
            if (const clang::FunctionDecl *definition = shaderFunc->getDefinition(); definition != nullptr && definition->getBody() != nullptr)
            {
                return definition->getBody();
            }
            if (const clang::FunctionDecl *pattern = shaderFunc->getTemplateInstantiationPattern())
            {
                return pattern->getBody();
            }
            return nullptr;
        }

        bool resolveDirectPixelLocalInputFieldRead(const clang::CXXMemberCallExpr *expr, const clang::ParmVarDecl *pixelLocalInputParam, std::string *fieldName)
        {
            const clang::CXXMethodDecl *method = expr == nullptr ? nullptr : expr->getMethodDecl();
            if (method == nullptr || method->getNameAsString() != "read")
            {
                return false;
            }
            const auto *memberExpr = llvm::dyn_cast_or_null<clang::MemberExpr>(stripTransparentExprWrappers(expr->getImplicitObjectArgument()));
            if (memberExpr == nullptr || !isDeclRefToParameter(memberExpr->getBase(), pixelLocalInputParam) || memberExpr->getMemberDecl() == nullptr)
            {
                return false;
            }
            if (fieldName != nullptr)
            {
                *fieldName = memberExpr->getMemberDecl()->getNameAsString();
            }
            return true;
        }

        class PixelLocalReadFieldCollector final : public clang::RecursiveASTVisitor<PixelLocalReadFieldCollector>
        {
        public:
            explicit PixelLocalReadFieldCollector(const clang::ParmVarDecl *pixelLocalInputParam)
                : mPixelLocalInputParam(pixelLocalInputParam)
            {
            }

            bool VisitCXXMemberCallExpr(clang::CXXMemberCallExpr *expr)
            {
                std::string fieldName;
                if (resolveDirectPixelLocalInputFieldRead(expr, mPixelLocalInputParam, &fieldName))
                {
                    mReadFields.insert(std::move(fieldName));
                }
                return true;
            }

            const std::unordered_set<std::string> &getReadFields() const
            {
                return mReadFields;
            }

        private:
            const clang::ParmVarDecl *mPixelLocalInputParam = nullptr;
            std::unordered_set<std::string> mReadFields;
        };

        class RenderTargetWriteFieldCollector final : public clang::RecursiveASTVisitor<RenderTargetWriteFieldCollector>
        {
        public:
            explicit RenderTargetWriteFieldCollector(const clang::CXXRecordDecl *renderTargetRecord)
                : mRenderTargetRecord(renderTargetRecord == nullptr ? nullptr : renderTargetRecord->getCanonicalDecl())
            {
            }

            bool VisitDeclStmt(clang::DeclStmt *stmt)
            {
                for (const clang::Decl *decl : stmt->decls())
                {
                    if (const auto *varDecl = llvm::dyn_cast_or_null<clang::VarDecl>(decl);
                        varDecl != nullptr && isSameOrDerivedRecordType(varDecl->getType(), mRenderTargetRecord))
                    {
                        trackRenderTargetVariable(varDecl);
                    }
                }
                return true;
            }

            bool VisitBinaryOperator(clang::BinaryOperator *expr)
            {
                if (expr != nullptr && expr->isAssignmentOp())
                {
                    recordAssignment(expr->getLHS());
                }
                return true;
            }

            bool VisitCXXOperatorCallExpr(clang::CXXOperatorCallExpr *expr)
            {
                if (expr != nullptr && expr->getNumArgs() > 0u && expr->isAssignmentOp())
                {
                    recordAssignment(expr->getArg(0));
                }
                return true;
            }

            bool VisitReturnStmt(clang::ReturnStmt *stmt)
            {
                const clang::Expr *returnValue = stmt == nullptr ? nullptr : stmt->getRetValue();
                if (const clang::VarDecl *returnedVar = resolveRenderTargetVariable(returnValue))
                {
                    mReturnedRenderTargetVariables.insert(returnedVar);
                }
                else if (returnValue != nullptr && isSameOrDerivedRecordType(returnValue->getType(), mRenderTargetRecord))
                {
                    mSawUnknownRenderTargetReturn = true;
                }
                return true;
            }

            RenderTargetWriteFieldAnalysis getAnalysis() const
            {
                RenderTargetWriteFieldAnalysis analysis;
                analysis.conservativeAllWrites = mSawUnknownRenderTargetReturn;
                analysis.renderTargetVariableCount = mRenderTargetVariables.size();
                analysis.writtenVariableCount = mWrittenFieldsByVariable.size();
                analysis.sawUnknownRenderTargetReturn = mSawUnknownRenderTargetReturn;

                std::unordered_set<const clang::VarDecl *> returnedVars = mReturnedRenderTargetVariables;
                if (returnedVars.empty() && mRenderTargetVariables.size() == 1u)
                {
                    const clang::VarDecl *onlyVar = *mRenderTargetVariables.begin();
                    if (mWrittenFieldsByVariable.contains(onlyVar))
                    {
                        returnedVars.insert(onlyVar);
                        analysis.conservativeAllWrites = false;
                    }
                }
                analysis.returnedVariableCount = returnedVars.size();
                if (returnedVars.empty() && !mSawUnknownRenderTargetReturn)
                {
                    analysis.conservativeAllWrites = true;
                }
                for (const clang::VarDecl *returnedVar : returnedVars)
                {
                    if (mConservativeRenderTargetVariables.contains(returnedVar))
                    {
                        analysis.conservativeAllWrites = true;
                    }
                    if (const auto fieldIt = mWrittenFieldsByVariable.find(returnedVar); fieldIt != mWrittenFieldsByVariable.end())
                    {
                        analysis.fields.insert(fieldIt->second.begin(), fieldIt->second.end());
                    }
                }
                if (analysis.conservativeAllWrites)
                {
                    analysis.fields.clear();
                }
                return analysis;
            }

        private:
            const clang::VarDecl *trackRenderTargetVariable(const clang::VarDecl *varDecl)
            {
                const clang::VarDecl *canonicalVar = varDecl->getCanonicalDecl();
                mRenderTargetVariables.insert(canonicalVar);
                if (!isPreciseDefaultInitialization(varDecl))
                {
                    mConservativeRenderTargetVariables.insert(canonicalVar);
                }
                return canonicalVar;
            }

            static bool isPreciseDefaultInitialization(const clang::VarDecl *varDecl)
            {
                return varDecl == nullptr || !varDecl->hasInit() ||
                    isPreciseDefaultInitializerExpr(stripTransparentExprWrappers(varDecl->getInit()));
            }

            static bool isPreciseDefaultInitializerExpr(const clang::Expr *expr)
            {
                const clang::Expr *init = stripTransparentExprWrappers(expr);
                if (init == nullptr ||
                    llvm::isa<clang::ImplicitValueInitExpr, clang::CXXScalarValueInitExpr,
                              clang::IntegerLiteral, clang::FloatingLiteral,
                              clang::CXXBoolLiteralExpr, clang::CharacterLiteral, clang::StringLiteral>(init))
                {
                    return true;
                }
                if (const auto *constantExpr = llvm::dyn_cast<clang::ConstantExpr>(init))
                {
                    return isPreciseDefaultInitializerExpr(constantExpr->getSubExpr());
                }
                if (const auto *defaultArgExpr = llvm::dyn_cast<clang::CXXDefaultArgExpr>(init))
                {
                    return defaultArgExpr->getExpr() == nullptr || isPreciseDefaultInitializerExpr(defaultArgExpr->getExpr());
                }
                if (const auto *defaultInitExpr = llvm::dyn_cast<clang::CXXDefaultInitExpr>(init))
                {
                    return defaultInitExpr->getExpr() == nullptr || isPreciseDefaultInitializerExpr(defaultInitExpr->getExpr());
                }
                if (const auto *constructExpr = llvm::dyn_cast<clang::CXXConstructExpr>(init))
                {
                    for (const clang::Expr *arg : constructExpr->arguments())
                    {
                        if (!isPreciseDefaultInitializerExpr(arg))
                        {
                            return false;
                        }
                    }
                    return true;
                }
                if (const auto *initListExpr = llvm::dyn_cast<clang::InitListExpr>(init))
                {
                    for (const clang::Expr *childInit : initListExpr->inits())
                    {
                        if (!isPreciseDefaultInitializerExpr(childInit))
                        {
                            return false;
                        }
                    }
                    return true;
                }
                if (const auto *unaryOp = llvm::dyn_cast<clang::UnaryOperator>(init))
                {
                    return isPreciseDefaultInitializerExpr(unaryOp->getSubExpr());
                }
                if (const auto *binaryOp = llvm::dyn_cast<clang::BinaryOperator>(init))
                {
                    return isPreciseDefaultInitializerExpr(binaryOp->getLHS()) && isPreciseDefaultInitializerExpr(binaryOp->getRHS());
                }
                if (const auto *declRef = llvm::dyn_cast<clang::DeclRefExpr>(init))
                {
                    return llvm::isa<clang::EnumConstantDecl>(declRef->getDecl());
                }
                return false;
            }

            const clang::VarDecl *resolveRenderTargetVariable(const clang::Expr *expr)
            {
                const clang::Expr *stripped = stripTransparentExprWrappers(expr);
                if (const auto *constructExpr = llvm::dyn_cast_or_null<clang::CXXConstructExpr>(stripped);
                    constructExpr != nullptr && constructExpr->getNumArgs() == 1u && isSameOrDerivedRecordType(constructExpr->getType(), mRenderTargetRecord))
                {
                    return resolveRenderTargetVariable(constructExpr->getArg(0));
                }
                const auto *declRef = llvm::dyn_cast_or_null<clang::DeclRefExpr>(stripped);
                const auto *varDecl = declRef == nullptr ? nullptr : llvm::dyn_cast_or_null<clang::VarDecl>(declRef->getDecl());
                if (varDecl == nullptr)
                {
                    return nullptr;
                }
                const clang::VarDecl *canonicalVar = varDecl->getCanonicalDecl();
                if (mRenderTargetVariables.contains(canonicalVar))
                {
                    return canonicalVar;
                }
                return isSameOrDerivedRecordType(varDecl->getType(), mRenderTargetRecord) ? trackRenderTargetVariable(varDecl) : nullptr;
            }

            /** Extracts base expression and assigned field name for concrete or dependent member targets. */
            std::pair<const clang::Expr *, std::string> parseFieldAssignmentTarget(const clang::Expr *stripped) const
            {
                if (const auto *memberExpr = llvm::dyn_cast_or_null<clang::MemberExpr>(stripped))
                {
                    const std::string name = memberExpr->getMemberDecl() != nullptr ? memberExpr->getMemberDecl()->getNameAsString() : std::string();
                    return {memberExpr->getBase(), recordHasFieldNamed(mRenderTargetRecord, name) ? name : std::string()};
                }
                if (const auto *depMember = llvm::dyn_cast_or_null<clang::CXXDependentScopeMemberExpr>(stripped))
                {
                    const std::string name = depMember->getMemberNameInfo().getAsString();
                    return {depMember->getBase(), recordHasFieldNamed(mRenderTargetRecord, name) ? name : std::string()};
                }
                return {nullptr, {}};
            }

            void recordAssignment(const clang::Expr *lhs)
            {
                const clang::Expr *strippedLHS = stripTransparentExprWrappers(lhs);
                const auto [baseExpr, fieldName] = parseFieldAssignmentTarget(strippedLHS);
                if (!fieldName.empty())
                {
                    const clang::VarDecl *baseVar = resolveRenderTargetVariable(baseExpr);
                    if (baseVar == nullptr)
                    {
                        const auto *declRef = llvm::dyn_cast_or_null<clang::DeclRefExpr>(stripTransparentExprWrappers(baseExpr));
                        if (const auto *varDecl = declRef == nullptr ? nullptr : llvm::dyn_cast_or_null<clang::VarDecl>(declRef->getDecl()))
                        {
                            baseVar = trackRenderTargetVariable(varDecl);
                        }
                    }
                    if (baseVar != nullptr)
                    {
                        mWrittenFieldsByVariable[baseVar].insert(fieldName);
                    }
                    return;
                }
                if (const clang::VarDecl *wholeTargetVar = resolveRenderTargetVariable(strippedLHS))
                {
                    mConservativeRenderTargetVariables.insert(wholeTargetVar);
                }
            }

            const clang::CXXRecordDecl *mRenderTargetRecord = nullptr;
            std::unordered_set<const clang::VarDecl *> mRenderTargetVariables;
            std::unordered_map<const clang::VarDecl *, std::unordered_set<std::string>> mWrittenFieldsByVariable;
            std::unordered_set<const clang::VarDecl *> mReturnedRenderTargetVariables;
            std::unordered_set<const clang::VarDecl *> mConservativeRenderTargetVariables;
            bool mSawUnknownRenderTargetReturn = false;
        };
    } // namespace

    std::unordered_set<std::string> collectPixelLocalReadFields(const clang::FunctionDecl *shaderFunc, const clang::ParmVarDecl *pixelLocalInputParam)
    {
        PixelLocalReadFieldCollector collector(pixelLocalInputParam);
        if (clang::Stmt *body = getFunctionBodyForAnalysis(shaderFunc))
        {
            collector.TraverseStmt(body);
        }
        return collector.getReadFields();
    }

    bool isDirectPixelLocalInputFieldRead(const clang::CXXMemberCallExpr *expr, const clang::ParmVarDecl *pixelLocalInputParam, std::string *fieldName)
    {
        return resolveDirectPixelLocalInputFieldRead(expr, pixelLocalInputParam, fieldName);
    }

    RenderTargetWriteFieldAnalysis collectRenderTargetWriteFieldAnalysis(const clang::FunctionDecl *shaderFunc, const clang::CXXRecordDecl *renderTargetRecord)
    {
        RenderTargetWriteFieldCollector collector(renderTargetRecord);
        if (clang::Stmt *body = getFunctionBodyForAnalysis(shaderFunc))
        {
            collector.TraverseStmt(body);
        }
        return collector.getAnalysis();
    }
} // namespace UGLC::CodeGen::PixelLocalFieldAnalysis
