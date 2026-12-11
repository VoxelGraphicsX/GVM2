#include "BaseASTVisitor.hpp"

#include <clang/Lex/Lexer.h>
#include <llvm/Support/Casting.h>

#include <cstdint>
#include <utility>
#include <vector>

namespace UGLC::CodeGen
{
    namespace
    {
        bool shouldParenthesizeInfixOperand(const clang::Expr *expr)
        {
            const clang::Expr *normalizedExpr = stripTransparentExprWrappers(expr);
            if (normalizedExpr == nullptr)
            {
                return false;
            }
            if (llvm::isa<clang::BinaryOperator>(normalizedExpr) || llvm::isa<clang::AbstractConditionalOperator>(normalizedExpr))
            {
                return true;
            }
            if (const auto *operatorCallExpr = llvm::dyn_cast<clang::CXXOperatorCallExpr>(normalizedExpr))
            {
                return operatorCallExpr->isInfixBinaryOp();
            }
            return false;
        }

        bool isFullyParenthesizedExpression(const std::string &expression)
        {
            if (expression.size() < 2 || expression.front() != '(' || expression.back() != ')')
            {
                return false;
            }
            int depth = 0;
            for (size_t index = 0; index < expression.size(); ++index)
            {
                if (expression[index] == '(')
                {
                    ++depth;
                }
                else if (expression[index] == ')')
                {
                    --depth;
                    if (depth < 0 || (depth == 0 && index + 1 < expression.size()))
                    {
                        return false;
                    }
                }
            }
            return depth == 0;
        }

        void appendFixedHex(std::string &result, uint32_t value, unsigned width)
        {
            static constexpr char kHexDigits[] = "0123456789ABCDEF";
            for (unsigned index = 0; index < width; ++index)
            {
                result.push_back(kHexDigits[(value >> ((width - index - 1) * 4)) & 0xF]);
            }
        }

        std::string buildSemanticStringLiteral(const clang::StringLiteral *literal)
        {
            std::string result = literal->isWide() ? "L" : literal->isUTF8() ? "u8" : literal->isUTF16() ? "u" : literal->isUTF32() ? "U" : "";
            result.push_back('"');
            for (unsigned index = 0; index < literal->getLength(); ++index)
            {
                const uint32_t codeUnit = literal->getCodeUnit(index);
                switch (codeUnit)
                {
                case '\a': result += "\\a"; break;
                case '\b': result += "\\b"; break;
                case '\f': result += "\\f"; break;
                case '\n': result += "\\n"; break;
                case '\r': result += "\\r"; break;
                case '\t': result += "\\t"; break;
                case '\v': result += "\\v"; break;
                case '\\': result += "\\\\"; break;
                case '"': result += "\\\""; break;
                case '?': result += "\\?"; break;
                case 0: result += "\\000"; break;
                default:
                    if (codeUnit >= 0x20 && codeUnit <= 0x7E)
                    {
                        result.push_back(static_cast<char>(codeUnit));
                    }
                    else if (literal->getCharByteWidth() == 1)
                    {
                        result.push_back('\\');
                        result.push_back(static_cast<char>('0' + ((codeUnit >> 6) & 0x7)));
                        result.push_back(static_cast<char>('0' + ((codeUnit >> 3) & 0x7)));
                        result.push_back(static_cast<char>('0' + (codeUnit & 0x7)));
                    }
                    else if (codeUnit <= 0xFFFF)
                    {
                        result += "\\u";
                        appendFixedHex(result, codeUnit, 4);
                    }
                    else
                    {
                        result += "\\U";
                        appendFixedHex(result, codeUnit, 8);
                    }
                    break;
                }
            }
            result.push_back('"');
            return result;
        }

        std::string translateInitListExpr(BaseASTVisitor &visitor, const clang::InitListExpr *expr)
        {
            if (expr->isExplicit() && expr->getNumInits() == 0)
            {
                return "{}";
            }
            const clang::InitListExpr *syntacticExpr = expr->getSyntacticForm() ? expr->getSyntacticForm() : expr;
            std::vector<std::string> initStrings;
            for (clang::Expr *initExpr : syntacticExpr->inits())
            {
                std::string currentInitStr;
                if (auto *designatedInitExpr = llvm::dyn_cast<clang::DesignatedInitExpr>(initExpr))
                {
                    for (const auto &designator : designatedInitExpr->designators())
                    {
                        if (designator.isFieldDesignator())
                        {
                            currentInitStr += "." + designator.getFieldName()->getName().str();
                        }
                    }
                    currentInitStr += " = " + visitor.TranslateExpr(designatedInitExpr->getInit());
                }
                else
                {
                    currentInitStr = visitor.TranslateExpr(initExpr);
                }
                if (!currentInitStr.empty())
                {
                    initStrings.push_back(std::move(currentInitStr));
                }
            }
            return "{ " + stringJoin(initStrings, ", ") + " }";
        }

        std::string translateCXXConstructExpr(BaseASTVisitor &visitor, const clang::CXXConstructExpr *expr)
        {
            if (!expr->getParenOrBraceRange().isValid())
            {
                return expr->getNumArgs() >= 1 ? visitor.TranslateExpr(expr->getArg(0)) : "";
            }
            if (expr->isListInitialization())
            {
                if (llvm::isa<clang::CXXTemporaryObjectExpr>(expr))
                {
                    return visitor.generateTypeCanonicalName(expr->getType()) + (expr->getNumArgs() > 0 ? visitor.TranslateExpr(expr->getArg(0)) : "{}");
                }
                return expr->getNumArgs() > 0 ? visitor.TranslateExpr(expr->getArg(0)) : "{}";
            }
            return visitor.translateCXXConstructExprFunction(expr);
        }

        std::string translateCXXOperatorCallExpr(BaseASTVisitor &visitor, const clang::CXXOperatorCallExpr *expr)
        {
            const auto op = expr->getOperator();
            if (expr->isInfixBinaryOp() && expr->getNumArgs() >= 2)
            {
                return visitor.translateCXXOperatorCallExprBinaryOp(expr);
            }
            if (expr->getNumArgs() == 1 && (op == clang::OO_Minus || op == clang::OO_Plus || op == clang::OO_Exclaim || op == clang::OO_Tilde))
            {
                return std::string(clang::getOperatorSpelling(op)) + visitor.TranslateExpr(expr->getArg(0));
            }
            if (op == clang::OO_Arrow && expr->getNumArgs() >= 1)
            {
                return visitor.TranslateExpr(expr->getArg(0));
            }
            if (op == clang::OO_Call && expr->getNumArgs() >= 1)
            {
                return visitor.translateCXXOperatorCallExprFuncCall(expr);
            }
            if (op == clang::OO_Subscript && expr->getNumArgs() >= 2)
            {
                return visitor.TranslateExpr(expr->getArg(0)) + "[" + visitor.TranslateExpr(expr->getArg(1)) + "]";
            }
            return visitor.makeUnsupportedPlaceholder(expr->getExprLoc(), "operator call", std::string(clang::getOperatorSpelling(op)));
        }

        std::string translateStringLiteral(BaseASTVisitor &visitor, const clang::StringLiteral *literal)
        {
            const clang::SourceRange range = literal->getSourceRange();
            if (!range.getBegin().isMacroID() && !range.getEnd().isMacroID())
            {
                const llvm::StringRef sourceText = clang::Lexer::getSourceText(
                    clang::CharSourceRange::getTokenRange(range), visitor.Context->getSourceManager(), visitor.Context->getLangOpts());
                if (!sourceText.empty())
                {
                    return sourceText.str();
                }
            }
            return buildSemanticStringLiteral(literal);
        }

        std::string translateUnaryExprOrTypeTraitExpr(BaseASTVisitor &visitor, const clang::UnaryExprOrTypeTraitExpr *expr)
        {
            const char *traitStr = expr->getKind() == clang::UETT_SizeOf ? "sizeof"
                                 : expr->getKind() == clang::UETT_AlignOf ? "alignof" : nullptr;
            if (traitStr == nullptr)
            {
                return visitor.makeUnsupportedPlaceholder(expr->getExprLoc(), "unary trait expression", "kind");
            }
            return std::string(traitStr) + "(" +
                   (expr->isArgumentType() ? visitor.generateTypeCanonicalName(expr->getArgumentType()) : visitor.TranslateExpr(expr->getArgumentExpr())) + ")";
        }

        std::string translateCXXFunctionalCastExpr(BaseASTVisitor &visitor, const clang::CXXFunctionalCastExpr *expr)
        {
            if (const auto *constructExpr = llvm::dyn_cast<clang::CXXConstructExpr>(expr->getSubExpr()->IgnoreParenCasts()))
            {
                if (const auto *castRecordDecl = expr->getType()->getAsRecordDecl();
                    castRecordDecl != nullptr && castRecordDecl == constructExpr->getConstructor()->getParent())
                {
                    return visitor.TranslateExpr(constructExpr);
                }
            }
            return visitor.generateTypeCanonicalName(expr->getType(), visitor.getDefaultTypeConvertor()) + "(" + visitor.TranslateExpr(expr->getSubExpr()) + ")";
        }

        std::string translateOffsetOfExpr(BaseASTVisitor &visitor, const clang::OffsetOfExpr *expr)
        {
            std::string memberStr;
            for (unsigned i = 0; i < expr->getNumComponents(); ++i)
            {
                const clang::OffsetOfNode &node = expr->getComponent(i);
                if (node.getKind() == clang::OffsetOfNode::Field)
                {
                    memberStr += (i > 0 ? "." : "") + node.getFieldName()->getName().str();
                }
                else if (node.getKind() == clang::OffsetOfNode::Array)
                {
                    memberStr += "[" + visitor.TranslateExpr(expr->getIndexExpr(node.getArrayExprIndex())) + "]";
                }
            }
            return "offsetof(" + visitor.generateTypeCanonicalName(expr->getTypeSourceInfo()->getType(), visitor.getDefaultTypeConvertor()) + ", " + memberStr + ")";
        }
    } // namespace

    std::string BaseASTVisitor::translateExpressionImpl(const clang::Expr *expr)
    {
        if (!expr)
        {
            return "";
        }
        const std::string exprKindName = expr->getStmtClassName();
        if (llvm::isa<clang::RecoveryExpr>(expr))
        {
            return makeUnsupportedPlaceholder(expr->getExprLoc(), "expression", exprKindName);
        }
        if (auto *e = llvm::dyn_cast<clang::ExprWithCleanups>(expr)) { return TranslateExpr(e->getSubExpr()); }
        if (auto *e = llvm::dyn_cast<clang::CXXBindTemporaryExpr>(expr)) { return TranslateExpr(e->getSubExpr()); }
        if (auto *e = llvm::dyn_cast<clang::MaterializeTemporaryExpr>(expr)) { return TranslateExpr(e->getSubExpr()); }
        if (auto *e = llvm::dyn_cast<clang::ImplicitCastExpr>(expr)) { return TranslateExpr(e->getSubExpr()); }
        if (llvm::isa<clang::CXXDefaultArgExpr>(expr) || llvm::isa<clang::ImplicitValueInitExpr>(expr)) { return ""; }
        if (auto *e = llvm::dyn_cast<clang::ConstantExpr>(expr)) { return TranslateExpr(e->getSubExpr()); }
        if (auto *e = llvm::dyn_cast<clang::ParenExpr>(expr)) { return "(" + TranslateExpr(e->getSubExpr()) + ")"; }

        expr = expr->IgnoreParenImpCasts();

        if (const auto *thisExpr = llvm::dyn_cast<clang::CXXThisExpr>(expr))
        {
            return (thisExpr->isImplicit() || !isUserWrittenThisExpr(thisExpr)) ? "" : "this";
        }
        if (auto *e = llvm::dyn_cast<clang::CStyleCastExpr>(expr)) { return translateCStyleCastExpr(e); }
        if (auto *e = llvm::dyn_cast<clang::CXXStaticCastExpr>(expr)) { return translateCXXStaticCastExpr(e); }
        if (auto *e = llvm::dyn_cast<clang::OffsetOfExpr>(expr)) { return translateOffsetOfExpr(*this, e); }
        if (auto *e = llvm::dyn_cast<clang::ArraySubscriptExpr>(expr)) { return TranslateExpr(e->getBase()) + "[" + TranslateExpr(e->getIdx()) + "]"; }
        if (auto *e = llvm::dyn_cast<clang::ConditionalOperator>(expr)) { return "(" + TranslateExpr(e->getCond()) + ") ? (" + TranslateExpr(e->getTrueExpr()) + ") : (" + TranslateExpr(e->getFalseExpr()) + ")"; }
        if (auto *e = llvm::dyn_cast<clang::CXXFunctionalCastExpr>(expr)) { return translateCXXFunctionalCastExpr(*this, e); }
        if (auto *e = llvm::dyn_cast<clang::UnaryExprOrTypeTraitExpr>(expr)) { return translateUnaryExprOrTypeTraitExpr(*this, e); }
        if (auto *e = llvm::dyn_cast<clang::StringLiteral>(expr)) { return translateStringLiteral(*this, e); }
        if (auto *e = llvm::dyn_cast<clang::CXXOperatorCallExpr>(expr)) { return translateCXXOperatorCallExpr(*this, e); }
        if (auto *e = llvm::dyn_cast<clang::CXXMemberCallExpr>(expr)) { return translateCXXMemberCallExpr(e); }
        if (auto *e = llvm::dyn_cast<clang::CallExpr>(expr)) { return translateCallExpr(e); }
        if (auto *e = llvm::dyn_cast<clang::BinaryOperator>(expr)) { return translateExprAsGroupedInfixOperand(e->getLHS()) + " " + e->getOpcodeStr().str() + " " + translateExprAsGroupedInfixOperand(e->getRHS()); }
        if (auto *e = llvm::dyn_cast<clang::UnaryOperator>(expr))
        {
            const std::string sub = TranslateExpr(e->getSubExpr());
            const std::string op = clang::UnaryOperator::getOpcodeStr(e->getOpcode()).str();
            return e->isPostfix() ? (sub + op) : (op + sub);
        }
        if (auto *e = llvm::dyn_cast<clang::MemberExpr>(expr)) { return translateMemberExpr(e); }
        if (auto *e = llvm::dyn_cast<clang::CXXDependentScopeMemberExpr>(expr)) { return translateCXXDependentScopeMemberExpr(e); }
        if (auto *e = llvm::dyn_cast<clang::CXXConstructExpr>(expr)) { return translateCXXConstructExpr(*this, e); }
        if (auto *e = llvm::dyn_cast<clang::CXXThrowExpr>(expr))
        {
            const std::string thrown = e->getSubExpr() ? TranslateExpr(e->getSubExpr()) : std::string();
            return thrown.empty() ? "throw" : "throw " + thrown;
        }
        if (auto *e = llvm::dyn_cast<clang::UnresolvedLookupExpr>(expr)) { return translateUnresolvedLookupExpr(e); }
        if (auto *e = llvm::dyn_cast<clang::DeclRefExpr>(expr)) { return translateDeclRefExpr(e); }
        if (auto *e = llvm::dyn_cast<clang::DependentScopeDeclRefExpr>(expr)) { return translateDependentScopeDeclRefExpr(e); }
        if (auto *e = llvm::dyn_cast<clang::CXXBoolLiteralExpr>(expr)) { return e->getValue() ? "true" : "false"; }
        if (auto *e = llvm::dyn_cast<clang::FloatingLiteral>(expr)) { return translateFloatingLiteral(e); }
        if (auto *e = llvm::dyn_cast<clang::IntegerLiteral>(expr)) { return translateIntegerLiteral(e); }
        if (auto *e = llvm::dyn_cast<clang::InitListExpr>(expr)) { return translateInitListExpr(*this, e); }
        if (auto *e = llvm::dyn_cast<clang::CXXStdInitializerListExpr>(expr)) { return TranslateExpr(e->getSubExpr()); }

        return makeUnsupportedPlaceholder(expr->getExprLoc(), "expression", exprKindName);
    }

    std::string BaseASTVisitor::translateExprAsGroupedInfixOperand(const clang::Expr *expr)
    {
        const std::string translatedExpr = TranslateExpr(expr);
        if (translatedExpr.empty() || !shouldParenthesizeInfixOperand(expr) || isFullyParenthesizedExpression(translatedExpr))
        {
            return translatedExpr;
        }
        return "(" + translatedExpr + ")";
    }

    std::string BaseASTVisitor::translateMemberExpr(const clang::MemberExpr *expr)
    {
        const std::string memberName = expr->getMemberNameInfo().getName().getAsString();
        if (expr->isImplicitAccess())
        {
            return memberName;
        }
        if (const auto *thisExpr = tryGetCXXThisExpr(expr->getBase()))
        {
            if (thisExpr->isImplicit() || !isUserWrittenThisExpr(thisExpr))
            {
                return memberName;
            }
        }
        const std::string baseStr = TranslateExpr(expr->getBase());
        if (!baseStr.empty() && (baseStr.back() == '.' || (baseStr.length() > 1 && baseStr.substr(baseStr.length() - 2) == "->")))
        {
            return baseStr + memberName;
        }
        return baseStr + (expr->isArrow() ? "->" : ".") + memberName;
    }

    std::string BaseASTVisitor::translateCallExpr(const clang::CallExpr *expr)
    {
        std::string callee = TranslateExpr(expr->getCallee());
        const std::string templateArgs = generateTemplateCallArguments(expr->getCallee());
        bool ignoreParams = false;
        if (auto *funcDecl = llvm::dyn_cast_or_null<clang::FunctionDecl>(expr->getCalleeDecl()); funcDecl != nullptr && mDefaultFunctionConvertor)
        {
            if (const auto calleeRes = mDefaultFunctionConvertor->convertFunc(funcDecl->getQualifiedNameAsString(), generateTemplateCallArgumentsStr(expr->getCallee())); !calleeRes.empty())
            {
                callee = calleeRes;
            }
            ignoreParams = mDefaultFunctionConvertor->checkShouldIgnoreParams(funcDecl->getQualifiedNameAsString());
        }
        std::string result = callee + templateArgs;
        if (!ignoreParams)
        {
            std::vector<std::string> argStrings;
            for (unsigned i = 0; i < expr->getNumArgs(); ++i)
            {
                if (std::string argument = TranslateExpr(expr->getArg(i)); !argument.empty())
                {
                    argStrings.push_back(std::move(argument));
                }
            }
            result += "(" + stringJoin(argStrings, ", ") + ")";
        }
        return result;
    }

    std::string BaseASTVisitor::translateCXXConstructExprFunction(const clang::CXXConstructExpr *expr)
    {
        std::vector<std::string> argStrings;
        for (unsigned i = 0; i < expr->getNumArgs(); ++i)
        {
            if (std::string argString = TranslateExpr(expr->getArg(i)); !argString.empty())
            {
                argStrings.push_back(std::move(argString));
            }
        }
        return generateTypeCanonicalName(expr->getType(), mDefaultTypeConvertor) + "(" + stringJoin(argStrings, ", ") + ")";
    }

    std::string BaseASTVisitor::translateCXXOperatorCallExprBinaryOp(const clang::CXXOperatorCallExpr *expr)
    {
        return translateExprAsGroupedInfixOperand(expr->getArg(0)) + " " +
               clang::getOperatorSpelling(expr->getOperator()) + " " +
               translateExprAsGroupedInfixOperand(expr->getArg(1));
    }

    std::string BaseASTVisitor::translateCXXOperatorCallExprFuncCall(const clang::CXXOperatorCallExpr *expr)
    {
        std::vector<std::string> args;
        for (unsigned i = 1; i < expr->getNumArgs(); ++i)
        {
            args.push_back(TranslateExpr(expr->getArg(i)));
        }
        return TranslateExpr(expr->getArg(0)) + "(" + stringJoin(args, ", ") + ")";
    }

    std::string BaseASTVisitor::translateCXXMemberCallExpr(const clang::CXXMemberCallExpr *expr)
    {
        if (llvm::isa_and_nonnull<clang::CXXConversionDecl>(expr->getMethodDecl()))
        {
            return TranslateExpr(expr->getImplicitObjectArgument());
        }
        return generateCXXMemberCallExpr(expr, TranslateExpr(expr->getCallee()));
    }

    std::string BaseASTVisitor::generateCXXMemberCallExpr(const clang::CXXMemberCallExpr *expr, const std::string &callee)
    {
        std::vector<std::string> argStrings;
        for (unsigned i = 0; i < expr->getNumArgs(); ++i)
        {
            if (std::string argString = TranslateExpr(expr->getArg(i)); !argString.empty())
            {
                argStrings.push_back(std::move(argString));
            }
        }
        return callee + generateTemplateCallArguments(expr->getCallee()) + "(" + stringJoin(argStrings, ", ") + ")";
    }

    std::string BaseASTVisitor::translateCStyleCastExpr(const clang::CStyleCastExpr *expr)
    {
        const clang::QualType targetType = expr->getType();
        const std::string targetTypeStr = generateTypeCanonicalName(targetType, mDefaultTypeConvertor);
        const clang::Expr *subExpr = expr->getSubExpr();
        if (const auto *constructExpr = llvm::dyn_cast<clang::CXXConstructExpr>(subExpr->IgnoreParenCasts());
            constructExpr != nullptr && constructExpr->getNumArgs() == 1 &&
            Context->getCanonicalType(constructExpr->getType()) == Context->getCanonicalType(targetType))
        {
            return "(" + targetTypeStr + ")(" + TranslateExpr(constructExpr->getArg(0)) + ")";
        }
        return "(" + targetTypeStr + ")(" + TranslateExpr(subExpr) + ")";
    }

    std::string BaseASTVisitor::translateCXXStaticCastExpr(const clang::CXXStaticCastExpr *expr)
    {
        if (expr == nullptr || expr->getSubExpr() == nullptr)
        {
            return "";
        }
        switch (expr->getCastKind())
        {
        case clang::CK_NoOp:
        case clang::CK_LValueToRValue:
        case clang::CK_DerivedToBase:
        case clang::CK_UncheckedDerivedToBase:
        case clang::CK_DerivedToBaseMemberPointer:
            return TranslateExpr(expr->getSubExpr());
        default:
            break;
        }
        const clang::QualType targetType = expr->getTypeAsWritten().isNull() ? expr->getType() : expr->getTypeAsWritten();
        return "static_cast<" + generateTypeCanonicalName(targetType, mDefaultTypeConvertor) + ">(" + TranslateExpr(expr->getSubExpr()) + ")";
    }
} // namespace UGLC::CodeGen
