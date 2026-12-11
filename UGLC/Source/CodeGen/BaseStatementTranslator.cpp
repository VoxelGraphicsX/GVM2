#include "BaseASTVisitor.hpp"

#include <llvm/Support/Casting.h>

namespace UGLC::CodeGen
{
    namespace
    {
        std::string translateCompoundStmt(BaseASTVisitor &visitor, const clang::CompoundStmt *stmt)
        {
            std::string body = visitor.enterScope();
            for (auto *subStmt : stmt->body())
            {
                body += visitor.NewLine() + visitor.mSpaceManager.getSpace() + visitor.TranslateStmt(subStmt) + visitor.EOS();
            }
            body += visitor.quitScope();
            return body;
        }

        std::string translateDeclStmt(BaseASTVisitor &visitor, const clang::DeclStmt *stmt)
        {
            std::string result;
            for (auto *decl : stmt->decls())
            {
                if (auto *varDecl = llvm::dyn_cast<clang::VarDecl>(decl))
                {
                    result += visitor.translateVarDecl(varDecl);
                    if (!stmt->isSingleDecl())
                    {
                        result += ";";
                    }
                }
                else
                {
                    result += visitor.makeUnsupportedPlaceholder(decl->getLocation(), "decl", decl->getDeclKindName());
                }
            }
            return result;
        }

        std::string translateForStmt(BaseASTVisitor &visitor, const clang::ForStmt *stmt)
        {
            std::string result = "for (";
            if (stmt->getInit())
            {
                result += visitor.TranslateStmt(stmt->getInit());
            }
            result += "; ";
            if (stmt->getCond())
            {
                result += visitor.TranslateExpr(stmt->getCond());
            }
            result += "; ";
            if (stmt->getInc())
            {
                result += visitor.TranslateExpr(stmt->getInc());
            }
            result += ") " + visitor.NewLine();
            if (stmt->getBody())
            {
                result += visitor.TranslateStmt(stmt->getBody());
            }
            return result;
        }

        std::string translateCXXForRangeStmt(BaseASTVisitor &visitor, const clang::CXXForRangeStmt *stmt)
        {
            std::string result = "for (";
            if (stmt->getInit() != nullptr)
            {
                result += visitor.TranslateStmt(stmt->getInit()) + "; ";
            }
            const clang::VarDecl *loopVar = stmt->getLoopVariable();
            const clang::QualType loopType = loopVar->getType();
            const clang::QualType nonRefType = loopType.getNonReferenceType();
            std::string typeName = visitor.generateTypeCanonicalName(nonRefType);
            if (nonRefType.isLocalConstQualified() && !typeName.starts_with("const "))
            {
                typeName = "const " + typeName;
            }
            const std::string refSuffix = loopType->isRValueReferenceType() ? " &&" : (loopType->isLValueReferenceType() ? " &" : " ");
            result += typeName + refSuffix + loopVar->getNameAsString() +
                      visitor.generateDeclArraySpecifier(nonRefType) + " : " +
                      visitor.TranslateExpr(stmt->getRangeInit()) + ")" + visitor.NewLine();
            if (stmt->getBody() == nullptr)
            {
                return result + visitor.enterScope() + visitor.quitScope();
            }
            if (llvm::isa<clang::CompoundStmt>(stmt->getBody()))
            {
                return result + visitor.TranslateStmt(stmt->getBody());
            }
            return result + visitor.enterScope() + visitor.mSpaceManager.getSpace() + visitor.TranslateStmt(stmt->getBody()) + visitor.EOS() + visitor.quitScope();
        }

        std::string translateWhileStmt(BaseASTVisitor &visitor, const clang::WhileStmt *stmt)
        {
            std::string result = "while (" + (stmt->getCond() ? visitor.TranslateExpr(stmt->getCond()) : std::string()) + ") " + visitor.NewLine();
            if (stmt->getBody())
            {
                result += visitor.TranslateStmt(stmt->getBody());
            }
            return result;
        }

        std::string translateDoStmt(BaseASTVisitor &visitor, const clang::DoStmt *stmt)
        {
            std::string result = "do" + visitor.NewLine();
            result += stmt->getBody() ? visitor.TranslateStmt(stmt->getBody()) : (visitor.enterScope() + visitor.quitScope());
            return result + visitor.mSpaceManager.getSpace() + "while (" + (stmt->getCond() ? visitor.TranslateExpr(stmt->getCond()) : std::string()) + ")";
        }

        std::string translateSwitchStmt(BaseASTVisitor &visitor, const clang::SwitchStmt *stmt)
        {
            std::string result = stmt->getInit() ? (visitor.TranslateStmt(stmt->getInit()) + ";\n") : std::string();
            return result + "switch (" + (stmt->getCond() ? visitor.TranslateExpr(stmt->getCond()) : std::string()) + ")\n" + visitor.TranslateStmt(stmt->getBody());
        }

        std::string translateCaseStmt(BaseASTVisitor &visitor, const clang::CaseStmt *stmt)
        {
            std::string result = "case " + visitor.TranslateExpr(stmt->getLHS());
            if (stmt->getRHS())
            {
                result += " ... " + visitor.TranslateExpr(stmt->getRHS());
            }
            result += ":\n";
            if (stmt->getSubStmt())
            {
                result += visitor.TranslateStmt(stmt->getSubStmt());
            }
            return result;
        }
    } // namespace

    std::string BaseASTVisitor::translateStatementImpl(const clang::Stmt *stmt)
    {
        if (stmt == nullptr)
        {
            return "";
        }
        if (auto *compoundStmt = llvm::dyn_cast<clang::CompoundStmt>(stmt))
        {
            return translateCompoundStmt(*this, compoundStmt);
        }
        if (auto *declStmt = llvm::dyn_cast<clang::DeclStmt>(stmt))
        {
            return translateDeclStmt(*this, declStmt);
        }
        if (auto *returnStmt = llvm::dyn_cast<clang::ReturnStmt>(stmt))
        {
            return "return " + (returnStmt->getRetValue() ? TranslateExpr(returnStmt->getRetValue()) : "");
        }
        if (auto *ifStmt = llvm::dyn_cast<clang::IfStmt>(stmt))
        {
            return translateIfStmt(ifStmt);
        }
        if (auto *forStmt = llvm::dyn_cast<clang::ForStmt>(stmt))
        {
            return translateForStmt(*this, forStmt);
        }
        if (auto *forRangeStmt = llvm::dyn_cast<clang::CXXForRangeStmt>(stmt))
        {
            return translateCXXForRangeStmt(*this, forRangeStmt);
        }
        if (llvm::isa<clang::BreakStmt>(stmt))
        {
            return "break";
        }
        if (llvm::isa<clang::ContinueStmt>(stmt))
        {
            return "continue";
        }
        if (auto *whileStmt = llvm::dyn_cast<clang::WhileStmt>(stmt))
        {
            return translateWhileStmt(*this, whileStmt);
        }
        if (auto *doStmt = llvm::dyn_cast<clang::DoStmt>(stmt))
        {
            return translateDoStmt(*this, doStmt);
        }
        if (auto *expr = llvm::dyn_cast<clang::Expr>(stmt))
        {
            return TranslateExpr(expr);
        }
        if (auto *switchStmt = llvm::dyn_cast<clang::SwitchStmt>(stmt))
        {
            return translateSwitchStmt(*this, switchStmt);
        }
        if (auto *caseStmt = llvm::dyn_cast<clang::CaseStmt>(stmt))
        {
            return translateCaseStmt(*this, caseStmt);
        }
        if (auto *defaultStmt = llvm::dyn_cast<clang::DefaultStmt>(stmt))
        {
            return "default:\n" + (defaultStmt->getSubStmt() ? TranslateStmt(defaultStmt->getSubStmt()) : std::string());
        }
        return makeUnsupportedPlaceholder(stmt->getBeginLoc(), "statement", stmt->getStmtClassName());
    }

    std::string BaseASTVisitor::translateIfStmt(const clang::IfStmt *stmt)
    {
        if (stmt->isConstexpr())
        {
            if (stmt->getInit() != nullptr)
            {
                reportError(stmt, "UGLC if constexpr does not support C++17 if initializers in shader code.");
                return {};
            }
            bool conditionValue = false;
            if (!stmt->getCond()->EvaluateAsBooleanCondition(conditionValue, *Context))
            {
                if (const auto substitutedCondition = tryEvaluateTemplateSubstitutionBooleanCondition(stmt->getCond()); substitutedCondition.has_value())
                {
                    conditionValue = *substitutedCondition;
                }
                else
                {
                    reportError(stmt->getCond(), "UGLC if constexpr condition must be a compile-time boolean expression.");
                    return {};
                }
            }
            const clang::Stmt *selectedBranch = conditionValue ? stmt->getThen() : stmt->getElse();
            return selectedBranch == nullptr ? "" : TranslateStmt(selectedBranch);
        }

        auto wrapBranch = [&](const clang::Stmt *branch) -> std::string
        {
            if (llvm::isa<clang::CompoundStmt>(branch))
            {
                return TranslateStmt(branch);
            }
            return "{" + NewLine() + TranslateStmt(branch) + EOS() + "}" + NewLine();
        };

        std::string result = "if (" + TranslateExpr(stmt->getCond()) + ")" + NewLine() + wrapBranch(stmt->getThen());
        if (stmt->getElse())
        {
            result += mSpaceManager.getSpace() + "else " + wrapBranch(stmt->getElse());
        }
        return result;
    }
} // namespace UGLC::CodeGen
