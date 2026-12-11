#include "BaseASTVisitor.hpp"
#include "UGLC.Constants.hpp"
#include <clang/AST/DeclTemplate.h>
#include "clang/Lex/Lexer.h"
#include <algorithm>
#include <cctype>
#include <charconv>
#include <functional>
#include <llvm/Support/raw_ostream.h>
namespace UGLC::CodeGen
{
    const clang::Expr *stripTransparentExprWrappers(const clang::Expr *expr)
    {
        const clang::Expr *current = expr;
        while (current != nullptr)
        {
            current = current->IgnoreParenImpCasts();
            if (const auto *cleanupsExpr = llvm::dyn_cast<clang::ExprWithCleanups>(current))
            {
                current = cleanupsExpr->getSubExpr();
                continue;
            }
            if (const auto *materializeExpr = llvm::dyn_cast<clang::MaterializeTemporaryExpr>(current))
            {
                current = materializeExpr->getSubExpr();
                continue;
            }
            if (const auto *bindTemporaryExpr = llvm::dyn_cast<clang::CXXBindTemporaryExpr>(current))
            {
                current = bindTemporaryExpr->getSubExpr();
                continue;
            }
            if (const auto *constantExpr = llvm::dyn_cast<clang::ConstantExpr>(current))
            {
                current = constantExpr->getSubExpr();
                continue;
            }
            return current;
        }
        return expr;
    }

    std::string sanitizeTemplateSpecializationComponent(const std::string &input)
    {
        std::string result;
        result.reserve(input.size());
        bool lastWasSeparator = false;
        for (const unsigned char c : input)
        {
            if (std::isalnum(c) != 0)
            {
                result.push_back(static_cast<char>(c));
                lastWasSeparator = false;
                continue;
            }

            if (!lastWasSeparator)
            {
                result.push_back('_');
                lastWasSeparator = true;
            }
        }

        while (!result.empty() && result.front() == '_')
        {
            result.erase(result.begin());
        }
        while (!result.empty() && result.back() == '_')
        {
            result.pop_back();
        }
        return result.empty() ? "Value" : result;
    }

    namespace
    {
        /** Evaluates an integral or constant-expression template argument to its decimal string spelling. */
        std::optional<std::string> evaluateTemplateArgumentAsIntString(const clang::TemplateArgument &argument, const clang::ASTContext *context)
        {
            if (argument.getKind() == clang::TemplateArgument::Integral)
            {
                return std::to_string(argument.getAsIntegral().getSExtValue());
            }
            if (argument.getKind() == clang::TemplateArgument::Expression && argument.getAsExpr() != nullptr && context != nullptr)
            {
                clang::Expr::EvalResult result;
                if (argument.getAsExpr()->EvaluateAsInt(result, *context))
                {
                    return std::to_string(result.Val.getInt().getExtValue());
                }
            }
            return std::nullopt;
        }

        /** Returns a type after removing pointer, reference, array, and cv wrappers without consulting visitor substitution. */
        clang::QualType stripTypeWrappersForTemplateSubstitution(clang::ASTContext &context, clang::QualType type)
        {
            clang::QualType result = type;
            if (result->isPointerType())
            {
                result = result->getPointeeType();
            }
            if (result->isReferenceType())
            {
                result = result.getNonReferenceType();
            }
            while (result->isArrayType())
            {
                const clang::ArrayType *arrayType = context.getAsArrayType(result);
                result = arrayType->getElementType();
            }
            result = result.getUnqualifiedType();
            bool strippedSugar = true;
            while (strippedSugar)
            {
                strippedSugar = false;
                if (const auto *elaboratedType = llvm::dyn_cast<clang::ElaboratedType>(result.getTypePtr()))
                {
                    result = elaboratedType->getNamedType().getUnqualifiedType();
                    strippedSugar = true;
                    continue;
                }
                if (const auto *parenType = llvm::dyn_cast<clang::ParenType>(result.getTypePtr()))
                {
                    result = parenType->getInnerType().getUnqualifiedType();
                    strippedSugar = true;
                    continue;
                }
            }
            return result;
        }

        /** Finds a nested type alias on a concrete record by unqualified name. */
        std::optional<clang::QualType> findNestedTypeAlias(const clang::CXXRecordDecl *recordDecl, const std::string &aliasName)
        {
            if (recordDecl == nullptr)
            {
                return std::nullopt;
            }
            if (const auto *definition = recordDecl->getDefinition())
            {
                recordDecl = definition;
            }
            for (const auto *decl : recordDecl->decls())
            {
                if (const auto *typedefDecl = llvm::dyn_cast<clang::TypedefNameDecl>(decl))
                {
                    if (typedefDecl->getNameAsString() == aliasName)
                    {
                        return typedefDecl->getUnderlyingType();
                    }
                }
            }
            return std::nullopt;
        }
    } // namespace


    BaseASTVisitor::BaseASTVisitor(clang::ASTContext *Context, CPP::CPPTypeConvertor *defaultTypeConvertor, CPP::CPPFunctionConvertor *defaultFunctionConvertor)
        : mDefaultTypeConvertor(defaultTypeConvertor)
        , mDefaultFunctionConvertor(defaultFunctionConvertor)
        , Context(Context)
    {
    }

    bool BaseASTVisitor::hasError() const
    {
        return mHasError || (Context != nullptr && Context->getDiagnostics().hasErrorOccurred());
    }

    void BaseASTVisitor::reportError(clang::SourceLocation location, std::string_view message) const
    {
        mHasError = true;
        if (Context != nullptr)
        {
            reportClangError(*Context, location, message);
            return;
        }
        llvm::errs() << formatUnlocatedDiagnostic(message) << '\n';
    }

    void BaseASTVisitor::reportError(const clang::Decl *decl, std::string_view message) const
    {
        reportError(decl == nullptr ? clang::SourceLocation() : decl->getLocation(), message);
    }

    void BaseASTVisitor::reportError(const clang::Stmt *stmt, std::string_view message) const
    {
        reportError(stmt == nullptr ? clang::SourceLocation() : stmt->getBeginLoc(), message);
    }

    void BaseASTVisitor::reportError(const std::vector<DiagnosticRecord> &records) const
    {
        mHasError = true;
        if (Context != nullptr)
        {
            reportDiagnosticRecords(*Context, records);
            return;
        }
        for (const auto &record : records)
        {
            llvm::errs() << formatUnlocatedDiagnostic(record.message) << '\n';
        }
    }

    const clang::CXXThisExpr *BaseASTVisitor::tryGetCXXThisExpr(const clang::Expr *expr) const
    {
        if (expr == nullptr)
        {
            return nullptr;
        }
        return llvm::dyn_cast<clang::CXXThisExpr>(expr->IgnoreParenImpCasts());
    }

    bool BaseASTVisitor::isUserWrittenThisExpr(const clang::CXXThisExpr *expr) const
    {
        if (expr == nullptr || Context == nullptr)
        {
            return false;
        }

        const clang::SourceManager &sourceManager = Context->getSourceManager();
        clang::SourceLocation location = normalizeDiagnosticLocation(sourceManager, expr->getExprLoc());
        if (location.isInvalid())
        {
            return false;
        }

        const auto sourceText = clang::Lexer::getSourceText(clang::CharSourceRange::getTokenRange(expr->getSourceRange()),
                                                            sourceManager,
                                                            Context->getLangOpts());
        return sourceText.trim() == "this";
    }

    std::string stringJoin(const std::vector<std::string> &sources, const std::string &splitStr)
    {
        std::string result;
        for (size_t i = 0; i < sources.size(); ++i)
        {
            result += sources[i];
            if (i + 1 < sources.size())
            {
                result += splitStr;
            }
        }
        return result;
    }
    std::string BaseASTVisitor::makeUnsupportedPlaceholder(clang::SourceLocation location, const std::string &category, const std::string &kindName) const
    {
        reportError(location, "UGLC does not support " + category + " \"" + kindName + "\" yet. Please rewrite this DSL construct or extend the compiler lowering for it.");
        return {};
    }
    bool BaseASTVisitor::isFromExcludedFile(clang::SourceLocation loc) const
    {
        clang::SourceManager &SM = Context->getSourceManager();
        const clang::FileEntry *FE = SM.getFileEntryForID(SM.getFileID(loc));
        if (FE == nullptr || SM.isInSystemHeader(loc))
        {
            return true;
        }

        llvm::StringRef fileName = llvm::sys::path::filename(FE->tryGetRealPathName());
        return fileName.ends_with(".hpp") == false;
    }
    bool BaseASTVisitor::isImplicitNode(const clang::Expr *E) const
    {
        if (E == nullptr || E->getBeginLoc().isInvalid())
        {
            return true;
        }
        if (isa<clang::ImplicitValueInitExpr>(E) || isa<clang::NoInitExpr>(E))
        {
            return true;
        }
        if (const auto *CCE = dyn_cast<clang::CXXConstructExpr>(E))
        {
            if (CCE->getNumArgs() == 0 && CCE->getParenOrBraceRange().isInvalid())
            {
                return true;
            }
        }
        return false;
    }
    std::string BaseASTVisitor::generateFunctionSignature(const clang::FunctionDecl *func, const std::string &funcName, const std::string &constSpecifierValue, CPP::CPPTypeConvertor *typeConvertor)
    {
        std::string accessSpecifier = translateCXXMemberAccessSpecifier(func->getAccess());
        if (!accessSpecifier.empty())
        {
            accessSpecifier += ": ";
        }
        const std::string returnType = generateTypeCanonicalName(func->getReturnType(), mDefaultTypeConvertor);
        std::string constSpecifier;
        if (auto *cxxMethod = llvm::dyn_cast<clang::CXXMethodDecl>(func); cxxMethod != nullptr && cxxMethod->isConst())
        {
            constSpecifier = " " + constSpecifierValue;
        }
        if (typeConvertor == nullptr)
        {
            typeConvertor = mDefaultTypeConvertor;
        }
        std::vector<std::string> paramStrs;
        paramStrs.reserve(func->getNumParams());
        for (unsigned i = 0; i < func->getNumParams(); ++i)
        {
            paramStrs.push_back(generateFunctionSignatureParam(func->getParamDecl(i), typeConvertor));
        }
        return NewLine() + mSpaceManager.getSpace() + accessSpecifier + returnType + " " + funcName + "(" + stringJoin(paramStrs, ", ") + ")" + constSpecifier + NewLine();
    }
    std::string BaseASTVisitor::generateFunctionBody(const clang::FunctionDecl *func)
    {
        std::string result;
        if (clang::Stmt *body = func->getBody())
        {
            result += TranslateStmt(body);
        }
        else
        {
            result += EOS();
        }
        return result;
    }
    std::string BaseASTVisitor::generateUGLCTORFunctionBody(const clang::FunctionDecl *func)
    {
        std::string result;
        result += enterScope();

        for (unsigned i = 0; i < func->getNumParams(); ++i)
        {
            const clang::ParmVarDecl *param = func->getParamDecl(i);

            result += mSpaceManager.getSpace() + "this->" + param->getNameAsString() + " = " + param->getNameAsString() + EOS();
        }
        result += generateFunctionBody(func);
        result += quitScope();
        return result;
    }
    std::string BaseASTVisitor::generateTemplateParameters(const clang::TemplateParameterList *params)
    {
        if (!params)
        {
            return "";
        }
        std::string result = "template<";
        for (unsigned i = 0; i < params->size(); ++i)
        {
            const clang::NamedDecl *param = params->getParam(i);
            if (const auto *typeParam = llvm::dyn_cast<clang::TemplateTypeParmDecl>(param))
            {
                result += typeParam->wasDeclaredWithTypename() ? "typename" : "class";

                result += " " + param->getNameAsString();
            }
            else if (const auto *nonTypeParam = llvm::dyn_cast<clang::NonTypeTemplateParmDecl>(param))
            {
                result += nonTypeParam->getType().getAsString();

                result += " " + param->getNameAsString();
            }
            if (i < params->size() - 1)
            {
                result += ", ";
            }
        }
        result += ">" + NewLine();
        return result;
    }


    std::string BaseASTVisitor::TranslateStmt(const clang::Stmt *S)
    {
        if (hasError())
        {
            return {};
        }
        return translateStatementImpl(S);
    }
    std::string BaseASTVisitor::TranslateExpr(const clang::Expr *E)
    {
        if (hasError())
        {
            return {};
        }
        return translateExpressionImpl(E);
    }
    std::string BaseASTVisitor::translateVarDecl(const clang::VarDecl *VD)
    {
        if (hasError() || VD == nullptr)
        {
            return {};
        }
        std::string staticSpecifier = VD->getStorageClass() == clang::SC_Static ? "static " : "";
        std::string constSpecifier = VD->getType().isConstQualified() ? "const " : "";
        std::string constexprSpecifier = VD->isConstexpr() ? "constexpr " : "";
        std::string result = staticSpecifier + constexprSpecifier + constSpecifier + generateTypeCanonicalName(VD->getType(), mDefaultTypeConvertor) + " " + VD->getNameAsString() + generateDeclArraySpecifier(VD->getType());

        if (VD->hasInit() && (isImplicitNode(VD->getInit()) == false))
        {
            result += " = " + TranslateExpr(VD->getInit());
        }
        return result;
    }
    std::string BaseASTVisitor::generateRecordDefinition(const clang::CXXRecordDecl *decl)
    {
        if (hasError() || decl == nullptr || decl->isImplicit())
        {
            return {};
        }
        std::string result;
        std::string keyword = decl->isClass() ? "class" : "struct";
        std::string name = decl->getNameAsString();

        if (auto *templateDecl = decl->getDescribedClassTemplate())
        {
            result += NewLine();
            result += generateTemplateParameters(templateDecl->getTemplateParameters());
        }

        const std::string alignasString = GetAlignasSourceString(decl);
        result += mSpaceManager.getSpace() + keyword + " " + alignasString + " " + name + generateBaseClassInRecordDefinition(decl) + NewLine();
        result += enterScope();

        for (auto *innerDecl : decl->decls())
        {
            if (auto *nestedRecord = llvm::dyn_cast<clang::CXXRecordDecl>(innerDecl))
            {
                if (shouldEmitNestedRecordDefinition(decl, nestedRecord))
                {
                    result += NewLine();
                    result += generateRecordDefinition(nestedRecord);
                }
            }
        }

        result += generateRecordDataMembers(decl);
        for (auto *method : decl->methods())
        {
            if (!method->isCopyAssignmentOperator() && !method->isMoveAssignmentOperator() && !llvm::isa<clang::CXXConstructorDecl>(method) && !llvm::isa<clang::CXXDestructorDecl>(method) && method->hasBody())
            {
                result += generateFunctionDefinition(method);
            }
        }
        result += endClass();

        return result;
    }
    void BaseASTVisitor::pushTemplateSubstitutionContext(const clang::ClassTemplateSpecializationDecl *specializationDecl)
    {
        if (specializationDecl != nullptr)
        {
            mTemplateSubstitutionStack.push_back({.specializationDecl = specializationDecl});
        }
    }
    void BaseASTVisitor::popTemplateSubstitutionContext()
    {
        if (!mTemplateSubstitutionStack.empty())
        {
            mTemplateSubstitutionStack.pop_back();
        }
    }
    const clang::ClassTemplateSpecializationDecl *BaseASTVisitor::getCurrentTemplateSubstitutionContext() const
    {
        if (mTemplateSubstitutionStack.empty())
        {
            return nullptr;
        }
        return mTemplateSubstitutionStack.back().specializationDecl;
    }
    std::optional<clang::TemplateArgument> BaseASTVisitor::findTemplateSubstitutionArgument(const clang::NamedDecl *parameterDecl) const
    {
        if (parameterDecl == nullptr)
        {
            return std::nullopt;
        }

        for (auto contextIt = mTemplateSubstitutionStack.rbegin(); contextIt != mTemplateSubstitutionStack.rend(); ++contextIt)
        {
            const clang::ClassTemplateSpecializationDecl *specializationDecl = contextIt->specializationDecl;
            if (specializationDecl == nullptr || specializationDecl->getSpecializedTemplate() == nullptr)
            {
                continue;
            }

            const clang::TemplateParameterList *parameterList = specializationDecl->getSpecializedTemplate()->getTemplateParameters();
            const clang::TemplateArgumentList &argumentList = specializationDecl->getTemplateArgs();
            const unsigned count = std::min(parameterList->size(), argumentList.size());
            for (unsigned index = 0; index < count; ++index)
            {
                const clang::NamedDecl *candidateDecl = llvm::dyn_cast_or_null<clang::NamedDecl>(parameterList->getParam(index));
                if (candidateDecl == nullptr)
                {
                    continue;
                }
                if (candidateDecl->getCanonicalDecl() == parameterDecl->getCanonicalDecl() ||
                    (!candidateDecl->getName().empty() && candidateDecl->getName() == parameterDecl->getName()))
                {
                    return argumentList.get(index);
                }
            }
        }

        return std::nullopt;
    }
    std::optional<clang::TemplateArgument> BaseASTVisitor::findTemplateSubstitutionArgumentByName(const std::string &parameterName, bool nonTypeOnly) const
    {
        for (auto contextIt = mTemplateSubstitutionStack.rbegin(); contextIt != mTemplateSubstitutionStack.rend(); ++contextIt)
        {
            const clang::ClassTemplateSpecializationDecl *specializationDecl = contextIt->specializationDecl;
            if (specializationDecl == nullptr || specializationDecl->getSpecializedTemplate() == nullptr)
            {
                continue;
            }
            const clang::TemplateParameterList *parameterList = specializationDecl->getSpecializedTemplate()->getTemplateParameters();
            const clang::TemplateArgumentList &argumentList = specializationDecl->getTemplateArgs();
            const unsigned count = std::min(parameterList->size(), argumentList.size());
            for (unsigned index = 0; index < count; ++index)
            {
                const clang::NamedDecl *candidateDecl = llvm::dyn_cast_or_null<clang::NamedDecl>(parameterList->getParam(index));
                if (candidateDecl == nullptr || candidateDecl->getNameAsString() != parameterName)
                {
                    continue;
                }
                if (nonTypeOnly && !llvm::isa<clang::NonTypeTemplateParmDecl>(candidateDecl))
                {
                    continue;
                }
                return argumentList.get(index);
            }
        }
        return std::nullopt;
    }
    std::optional<clang::QualType> BaseASTVisitor::tryResolveTemplateSubstitutionType(const clang::QualType &type) const
    {
        if (Context == nullptr || mTemplateSubstitutionStack.empty() || type.isNull())
        {
            return std::nullopt;
        }
        const clang::QualType strippedType = stripTypeWrappersForTemplateSubstitution(*Context, type);
        const clang::Type *typePtr = strippedType.getTypePtrOrNull();
        if (typePtr == nullptr)
        {
            return std::nullopt;
        }
        if (const auto *templateType = llvm::dyn_cast<clang::TemplateTypeParmType>(typePtr))
        {
            if (const auto argument = findTemplateSubstitutionArgument(templateType->getDecl());
                argument.has_value() && argument->getKind() == clang::TemplateArgument::Type)
            {
                return argument->getAsType();
            }
        }
        if (const auto *substType = llvm::dyn_cast<clang::SubstTemplateTypeParmType>(typePtr))
        {
            return substType->getReplacementType();
        }
        if (const auto *dependentNameType = llvm::dyn_cast<clang::DependentNameType>(typePtr))
        {
            const clang::NestedNameSpecifier *qualifier = dependentNameType->getQualifier();
            clang::QualType qualifierType;
            if (qualifier != nullptr)
            {
                if (qualifier->getKind() == clang::NestedNameSpecifier::TypeSpec ||
                    qualifier->getKind() == clang::NestedNameSpecifier::TypeSpecWithTemplate)
                {
                    qualifierType = clang::QualType(qualifier->getAsType(), 0);
                }
                else if (qualifier->getKind() == clang::NestedNameSpecifier::Identifier && qualifier->getPrefix() == nullptr)
                {
                    if (const auto argument = findTemplateSubstitutionArgumentByName(qualifier->getAsIdentifier()->getName().str());
                        argument.has_value() && argument->getKind() == clang::TemplateArgument::Type)
                    {
                        qualifierType = argument->getAsType();
                    }
                }
            }
            if (!qualifierType.isNull())
            {
                if (const auto resolvedQualifier = tryResolveTemplateSubstitutionType(qualifierType); resolvedQualifier.has_value())
                {
                    qualifierType = *resolvedQualifier;
                }
                const auto *recordDecl = stripTypeWrappersForTemplateSubstitution(*Context, qualifierType)->getAsCXXRecordDecl();
                if (const auto aliasType = findNestedTypeAlias(recordDecl, dependentNameType->getIdentifier()->getName().str()))
                {
                    return *aliasType;
                }
            }
        }
        return std::nullopt;
    }
    std::optional<std::string> BaseASTVisitor::tryResolveTemplateSubstitutionValue(const clang::ValueDecl *decl) const
    {
        const auto *nonTypeParam = llvm::dyn_cast_or_null<clang::NonTypeTemplateParmDecl>(decl);
        if (nonTypeParam == nullptr)
        {
            return std::nullopt;
        }
        const auto argument = findTemplateSubstitutionArgument(nonTypeParam);
        return argument.has_value() ? evaluateTemplateArgumentAsIntString(*argument, Context) : std::nullopt;
    }
    std::optional<std::string> BaseASTVisitor::tryTranslateTemplateSubstitutedDeclRefExpr(const clang::DeclRefExpr *expr) const
    {
        return expr == nullptr ? std::nullopt : tryResolveTemplateSubstitutionValue(expr->getDecl());
    }
    std::optional<std::string> BaseASTVisitor::tryResolveTemplateSubstitutionValueByName(const std::string &parameterName) const
    {
        const auto argument = findTemplateSubstitutionArgumentByName(parameterName, true);
        return argument.has_value() ? evaluateTemplateArgumentAsIntString(*argument, Context) : std::nullopt;
    }
    std::optional<bool> BaseASTVisitor::tryEvaluateTemplateSubstitutionBooleanCondition(const clang::Expr *expr) const
    {
        std::function<std::optional<int64_t>(const clang::Expr *)> evalInt = [&](const clang::Expr *current) -> std::optional<int64_t> {
            current = stripTransparentExprWrappers(current);
            if (current == nullptr)
            {
                return std::nullopt;
            }
            if (const auto *integerLiteral = llvm::dyn_cast<clang::IntegerLiteral>(current))
            {
                return integerLiteral->getValue().getSExtValue();
            }
            if (const auto *boolLiteral = llvm::dyn_cast<clang::CXXBoolLiteralExpr>(current))
            {
                return boolLiteral->getValue() ? 1 : 0;
            }
            if (const auto *declRefExpr = llvm::dyn_cast<clang::DeclRefExpr>(current))
            {
                if (const auto value = tryResolveTemplateSubstitutionValue(declRefExpr->getDecl()))
                {
                    int64_t parsedValue = 0;
                    const char *begin = value->data();
                    const char *end = begin + value->size();
                    if (const auto [ptr, ec] = std::from_chars(begin, end, parsedValue); ec == std::errc() && ptr == end)
                    {
                        return parsedValue;
                    }
                }
            }
            if (const auto *unaryOperator = llvm::dyn_cast<clang::UnaryOperator>(current))
            {
                const auto value = evalInt(unaryOperator->getSubExpr());
                if (!value.has_value())
                {
                    return std::nullopt;
                }
                switch (unaryOperator->getOpcode())
                {
                case clang::UO_Plus:
                    return *value;
                case clang::UO_Minus:
                    return -*value;
                case clang::UO_LNot:
                    return *value == 0 ? 1 : 0;
                default:
                    return std::nullopt;
                }
            }
            if (const auto *binaryOperator = llvm::dyn_cast<clang::BinaryOperator>(current))
            {
                const auto left = evalInt(binaryOperator->getLHS());
                const auto right = evalInt(binaryOperator->getRHS());
                if (!left.has_value() || !right.has_value())
                {
                    return std::nullopt;
                }
                switch (binaryOperator->getOpcode())
                {
                case clang::BO_Add:
                    return *left + *right;
                case clang::BO_Sub:
                    return *left - *right;
                case clang::BO_Mul:
                    return *left * *right;
                case clang::BO_Div:
                    return *right == 0 ? std::nullopt : std::optional<int64_t>(*left / *right);
                case clang::BO_EQ:
                    return *left == *right ? 1 : 0;
                case clang::BO_NE:
                    return *left != *right ? 1 : 0;
                case clang::BO_LT:
                    return *left < *right ? 1 : 0;
                case clang::BO_LE:
                    return *left <= *right ? 1 : 0;
                case clang::BO_GT:
                    return *left > *right ? 1 : 0;
                case clang::BO_GE:
                    return *left >= *right ? 1 : 0;
                case clang::BO_LAnd:
                    return (*left != 0 && *right != 0) ? 1 : 0;
                case clang::BO_LOr:
                    return (*left != 0 || *right != 0) ? 1 : 0;
                default:
                    return std::nullopt;
                }
            }
            return std::nullopt;
        };

        if (const auto value = evalInt(expr))
        {
            return *value != 0;
        }
        return std::nullopt;
    }
    std::optional<std::string> BaseASTVisitor::getErasedTemplateSpecializationName(const clang::ClassTemplateSpecializationDecl *decl, const CPP::CPPTypeConvertor *typeConvertor) const
    {
        if (decl == nullptr || decl->getSpecializedTemplate() == nullptr ||
            isFromExcludedFile(decl->getSpecializedTemplate()->getTemplatedDecl()->getLocation()))
        {
            return std::nullopt;
        }
        std::string result = decl->getSpecializedTemplate()->getTemplatedDecl()->getQualifiedNameAsString();
        if (typeConvertor != nullptr)
        {
            result = typeConvertor->convertType(result, {});
        }
        const clang::TemplateArgumentList &templateArgs = decl->getTemplateArgs();
        for (unsigned i = 0; i < templateArgs.size(); ++i)
        {
            result += "__" + sanitizeTemplateSpecializationComponent(const_cast<BaseASTVisitor *>(this)->translateTemplateArgument(templateArgs.get(i), typeConvertor));
        }
        return result;
    }
    std::string BaseASTVisitor::translateFloatingLiteral(const clang::FloatingLiteral *L)
    {
        const llvm::StringRef sourceText = clang::Lexer::getSourceText(
            clang::CharSourceRange::getTokenRange(L->getSourceRange()), Context->getSourceManager(), Context->getLangOpts());
        if (!sourceText.empty())
        {
            return sourceText.str();
        }
        llvm::SmallString<32> formatted;
        L->getValue().toString(formatted);
        std::string result(formatted.begin(), formatted.end());
        if (result.find('.') == std::string::npos && result.find('e') == std::string::npos && result.find('E') == std::string::npos)
        {
            result += ".0";
        }
        if (L->getType()->isSpecificBuiltinType(clang::BuiltinType::Float))
        {
            result += "f";
        }
        return result;
    }
    std::string BaseASTVisitor::translateIntegerLiteral(const clang::IntegerLiteral *L)
    {
        const llvm::StringRef sourceText = clang::Lexer::getSourceText(clang::CharSourceRange::getTokenRange(L->getSourceRange()), Context->getSourceManager(), Context->getLangOpts());
        if (sourceText.empty())
        {
            return std::to_string(llvm::APSInt(L->getValue()).getExtValue());
        }
        return sourceText.str();
    }
    std::string BaseASTVisitor::enterScope()
    {
        const std::string result = mSpaceManager.getSpace();
        mSpaceManager.enter();
        return result + "{" + NewLine();
    }
    std::string BaseASTVisitor::quitScope()
    {
        mSpaceManager.quit();
        return mSpaceManager.getSpace() + "}" + NewLine();
    }
    std::string BaseASTVisitor::endClass()
    {
        mSpaceManager.quit();
        return mSpaceManager.getSpace() + "};";
    }
    std::string BaseASTVisitor::getClassCanonicalName(const clang::CXXRecordDecl *decl, const CPP::CPPTypeConvertor *typeConvertor) const
    {
        if (decl == nullptr)
        {
            return "";
        }
        std::string result = decl->getQualifiedNameAsString();
        return typeConvertor ? typeConvertor->convertType(result, {}) : result;
    }
    std::string BaseASTVisitor::EOS() const
    {
        return ";\n";
    }
    std::string BaseASTVisitor::NewLine(int count) const
    {
        return std::string(static_cast<size_t>(std::max(1, count)), '\n');
    }
    std::string BaseASTVisitor::generateBaseClassInRecordDefinition(const clang::CXXRecordDecl *decl)
    {
        if (decl->getNumBases() == 0)
        {
            return {};
        }
        std::vector<std::string> bases;
        for (const auto &baseSpec : decl->bases())
        {
            bases.push_back((baseSpec.getAccessSpecifier() == clang::AS_public ? "public " : "") + generateTypeCanonicalName(baseSpec.getType(), mDefaultTypeConvertor));
        }
        return ": " + stringJoin(bases, ", ");
    }

    std::string BaseASTVisitor::generateFunctionDefinition(const clang::FunctionDecl *func)
    {
        std::string result;
        if (hasError() || func == nullptr || func->isImplicit())
        {
            return result;
        }
        if (const auto *method = llvm::dyn_cast<clang::CXXMethodDecl>(func);
            method != nullptr && !method->isUserProvided() && !checkAttibuteByName(func, mUGLCTORName))
        {
            return result;
        }

        result += NewLine() + mSpaceManager.getSpace() + NewLine();
        std::string funcName = func->getNameAsString();

        result += generateFunctionSignature(func, funcName);
        if (checkAttibuteByName(func, mUGLCTORName))
        {
            result += generateUGLCTORFunctionBody(func);
        }
        else
        {
            result += generateFunctionBody(func);
        }
        return result;
    }

    std::string BaseASTVisitor::generateRecordDataMembers(const clang::CXXRecordDecl *decl, CPP::CPPTypeConvertor *typeConvertor)
    {
        std::string result;
        if (typeConvertor == nullptr)
        {
            typeConvertor = mDefaultTypeConvertor;
        }
        for (auto *field : decl->fields())
        {
            result += generateRecordFieldDecl(field, typeConvertor);
        }
        return result;
    }
    std::string BaseASTVisitor::generateRecordFieldDecl(const clang::FieldDecl *decl, CPP::CPPTypeConvertor *typeConvertor)
    {
        const std::string constSpecifier = decl->getType().isConstQualified() ? "const " : "";
        std::string result = NewLine() + mSpaceManager.getSpace() + constSpecifier +
                             generateTypeCanonicalName(decl->getType(), typeConvertor) + " " +
                             decl->getNameAsString() + generateDeclArraySpecifier(decl->getType());
        if (decl->hasInClassInitializer() && !isImplicitNode(decl->getInClassInitializer()))
        {
            result += " = " + TranslateExpr(decl->getInClassInitializer());
        }
        return result + EOS();
    }
    std::string BaseASTVisitor::translateDeclRefExpr(const clang::DeclRefExpr *E)
    {
        if (const auto value = tryTranslateTemplateSubstitutedDeclRefExpr(E))
        {
            return *value;
        }
        const std::string qualifierStr = translateNestedNameSpecifier(E->getQualifier(), mDefaultTypeConvertor);
        const std::string name = E->getNameInfo().getName().getAsString();
        if (qualifierStr.empty())
        {
            if (name == "__stderrp")
            {
                return "stderr";
            }
            if (name == "__stdoutp")
            {
                return "stdout";
            }
            if (name == "__stdinp")
            {
                return "stdin";
            }
        }
        return qualifierStr + name;
    }
    std::string BaseASTVisitor::translateUnresolvedLookupExpr(const clang::UnresolvedLookupExpr *E)
    {
        return translateNestedNameSpecifier(E->getQualifier(), mDefaultTypeConvertor) + E->getNameInfo().getName().getAsString();
    }
    std::string BaseASTVisitor::translateCXXDependentScopeMemberExpr(const clang::CXXDependentScopeMemberExpr *E)
    {
        const std::string memberName = E->getMemberNameInfo().getName().getAsString();
        if (E->isImplicitAccess())
        {
            return memberName;
        }
        const std::string baseText = TranslateExpr(E->getBase());
        if (!baseText.empty() && (baseText.back() == '.' || (baseText.length() > 1 && baseText.substr(baseText.length() - 2) == "->")))
        {
            return baseText + memberName;
        }
        return baseText + (E->isArrow() ? "->" : ".") + memberName;
    }
    std::string BaseASTVisitor::translateDependentScopeDeclRefExpr(const clang::DependentScopeDeclRefExpr *E)
    {
        return translateNestedNameSpecifier(E->getQualifier(), mDefaultTypeConvertor) + E->getNameInfo().getName().getAsString();
    }
    std::string BaseASTVisitor::translateCXXMemberAccessSpecifier(const clang::AccessSpecifier &as)
    {
        switch (as)
        {
        case clang::AS_public:
            return "public";
        case clang::AS_protected:
            return "protected";
        case clang::AS_private:
            return "private";
        default:
            return "";
        }
    }
    std::string BaseASTVisitor::generateDeclArraySpecifier(const clang::QualType &qt)
    {
        std::string arraySpecifiers;
        clang::QualType tempqt = qt;

        // 循环处理，以支持多维数组 (例如 T a[1][2])
        while (tempqt->isArrayType())
        {
            // 我们从最外层的数组维度开始剥离
            const clang::ArrayType *arrayType = Context->getAsArrayType(tempqt);
            if (const auto *constArrayType = llvm::dyn_cast<clang::ConstantArrayType>(arrayType))
            {
                // Preserve outer-to-inner array dimensions (e.g. T a[2][3] emits [2][3]).
                arraySpecifiers += "[" + std::to_string(constArrayType->getSize().getZExtValue()) + "]";
            }
            else if (const auto *dependentArrayType = llvm::dyn_cast<clang::DependentSizedArrayType>(arrayType))
            {
                // 场景2: 数组大小依赖于模板参数 (例如 T arr[N])
                clang::Expr *sizeExpr = dependentArrayType->getSizeExpr();
                if (sizeExpr)
                {
                    std::string sizeStr = TranslateExpr(sizeExpr);
                    if (const auto *declRefExpr = llvm::dyn_cast<clang::DeclRefExpr>(sizeExpr->IgnoreParenImpCasts()))
                    {
                        if (const auto resolvedValue = tryResolveTemplateSubstitutionValue(declRefExpr->getDecl()))
                        {
                            sizeStr = *resolvedValue;
                        }
                    }
                    if (const auto resolvedValue = tryResolveTemplateSubstitutionValueByName(sizeStr))
                    {
                        sizeStr = *resolvedValue;
                    }
                    if (sizeStr.empty())
                    {
                        // 我们获取代表大小的表达式，并将其打印为字符串
                        llvm::raw_string_ostream os(sizeStr);
                        // 使用 printPretty 可以将表达式（例如这里的 'N'）转换为字符串
                        sizeExpr->printPretty(os, nullptr, Context->getPrintingPolicy());
                    }

                    arraySpecifiers += "[" + sizeStr + "]";
                }
                else
                {
                    // 理论上，依赖大小数组应该总是有sizeExpr，但以防万一
                    arraySpecifiers += "[]";
                }
            }
            else
            {
                // 处理不完整数组类型 T[]
                arraySpecifiers += "[]";
            }
            // 更新 qt 为其内部的元素类型，以进行下一次循环
            tempqt = arrayType->getElementType();
        }
        return arraySpecifiers;
    }
    std::string BaseASTVisitor::generateFunctionSignatureParam(const clang::ParmVarDecl *param, CPP::CPPTypeConvertor *typeConvertor)
    {
        std::string attrs = generateAttributes(param);
        std::string defaultArg;
        std::string arraySpecifiers = generateDeclArraySpecifier(param->getOriginalType());
        // 【新增】检查参数是否有默认值
        if (param->hasDefaultArg())
        {
            // 获取默认参数的表达式
            const clang::Expr *defaultArgExpr = param->getDefaultArg();

            // 翻译该表达式
            std::string defaultArgStr = TranslateExpr(defaultArgExpr);

            // 拼接 " = " 和翻译好的默认值
            if (!defaultArgStr.empty())
            {
                defaultArg = " = " + defaultArgStr;
            }
        }
        return generateTypeCanonicalName(param->getType(), typeConvertor) + " " + param->getNameAsString() + arraySpecifiers + defaultArg + attrs;
    }

    std::string BaseASTVisitor::VisitTypedefNameDecl(const clang::TypedefNameDecl *decl)
    {
        if (hasError() || decl == nullptr)
        {
            return {};
        }
        std::string result;
        clang::QualType underlyingType = decl->getUnderlyingType();
        if (mDefaultTypeConvertor && mDefaultTypeConvertor->checkShouldIgnoreUsingDecl(generateTypeCanonicalName(underlyingType)))
        {
            result += "//";
        }
        std::string typeStr = generateTypeCanonicalName(underlyingType, mDefaultTypeConvertor);
        if (llvm::dyn_cast<clang::TypeAliasDecl>(decl))
        {
            result += "using " + decl->getNameAsString() + " = " + typeStr + ";\n\n";
        }
        else
        {
            result += "typedef " + typeStr + " " + decl->getNameAsString() + ";\n\n";
        }
        return result;
    }

    std::string BaseASTVisitor::GetAlignasSourceString(const clang::Decl *D)
    {
        if (!D)
        {
            return "";
        }

        const clang::SourceManager &SM = Context->getSourceManager();
        const clang::LangOptions &LangOpts = Context->getLangOpts();

        for (const auto *Attr : D->attrs())
        {
            const auto *Aligned = clang::dyn_cast<clang::AlignedAttr>(Attr);
            if (!Aligned || !Aligned->isAlignas())
            {
                continue;
            }

            clang::SourceLocation StartLoc = Aligned->getLocation();
            bool Invalid = false;
            if (StartLoc.isInvalid() || (SM.getCharacterData(StartLoc, &Invalid), Invalid))
            {
                continue;
            }

            clang::SourceLocation EndLoc = StartLoc;
            clang::SourceLocation CurrentLoc = StartLoc;
            int ParenCount = 0;
            bool FoundFirstParen = false;
            clang::Token Tok;
            while (!clang::Lexer::getRawToken(CurrentLoc, Tok, SM, LangOpts, true))
            {
                if (Tok.is(clang::tok::l_paren))
                {
                    ++ParenCount;
                    FoundFirstParen = true;
                }
                else if (Tok.is(clang::tok::r_paren))
                {
                    --ParenCount;
                }

                EndLoc = Tok.getEndLoc();
                if ((FoundFirstParen && ParenCount == 0) ||
                    Tok.is(clang::tok::semi) || Tok.is(clang::tok::l_brace) || Tok.is(clang::tok::eof))
                {
                    break;
                }
                CurrentLoc = Tok.getEndLoc();
            }

            return clang::Lexer::getSourceText(clang::CharSourceRange::getCharRange(clang::SourceRange(StartLoc, EndLoc)), SM, LangOpts).str();
        }

        return "";
    }
} // namespace UGLC::CodeGen
