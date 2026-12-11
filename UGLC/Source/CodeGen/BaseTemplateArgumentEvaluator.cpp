#include "BaseASTVisitor.hpp"
#include "Diagnostics.hpp"

#include <clang/AST/DeclTemplate.h>
#include <clang/AST/Expr.h>
#include <clang/Lex/Lexer.h>
#include <llvm/Support/Casting.h>

#include <charconv>
#include <string>

namespace UGLC::CodeGen
{
    namespace
    {
        /** Appends a template argument, expanding nested packs into ordinary arguments. */
        void collectFlattenedTemplateArguments(const BaseASTVisitor &visitor,
                                               const clang::TemplateArgument &arg,
                                               std::vector<clang::TemplateArgument> &outArgs)
        {
            if (arg.getKind() == clang::TemplateArgument::Pack)
            {
                for (auto it = arg.pack_begin(); it != arg.pack_end(); ++it)
                {
                    collectFlattenedTemplateArguments(visitor, *it, outArgs);
                }
                return;
            }
            if (arg.getKind() == clang::TemplateArgument::Type)
            {
                if (const auto resolvedType = visitor.tryResolveTemplateSubstitutionType(arg.getAsType()); resolvedType.has_value())
                {
                    outArgs.emplace_back(*resolvedType);
                    return;
                }
            }
            outArgs.push_back(arg);
        }
    } // namespace

    std::vector<clang::TemplateArgument> BaseASTVisitor::getTemplateArgumentsFromType(const clang::QualType &qt) const
    {
        const clang::QualType realQt = getUnqualifiedType(qt);
        std::vector<clang::TemplateArgument> args;

        if (const auto *recordType = realQt->getAs<clang::RecordType>())
        {
            if (const auto *specDecl = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(recordType->getDecl()))
            {
                const auto &templateArgs = specDecl->getTemplateArgs();
                for (unsigned i = 0; i < templateArgs.size(); ++i)
                {
                    collectFlattenedTemplateArguments(*this, templateArgs.get(i), args);
                }
                return args;
            }
        }
        if (const auto *templateSpecType = realQt->getAs<clang::TemplateSpecializationType>())
        {
            for (const clang::TemplateArgument &arg : templateSpecType->template_arguments())
            {
                collectFlattenedTemplateArguments(*this, arg, args);
            }
        }
        return args;
    }

    std::optional<int64_t> BaseASTVisitor::getIntValueFromTemplateArgument(const clang::TemplateArgument &arg, clang::SourceLocation fallbackLocation) const
    {
        if (arg.getKind() == clang::TemplateArgument::Integral)
        {
            return arg.getAsIntegral().getExtValue();
        }
        if (arg.getKind() != clang::TemplateArgument::Expression)
        {
            reportError(fallbackLocation,
                        "Template integer argument must be an integral constant or integral expression, but found unsupported template argument kind "
                        + std::to_string(static_cast<int>(arg.getKind())) + ".");
            return std::nullopt;
        }

        const clang::Expr *initExpr = arg.getAsExpr();
        if (initExpr == nullptr)
        {
            reportError(fallbackLocation, "Expected a compile-time integer template argument expression, but Clang provided a null expression node.");
            return std::nullopt;
        }

        clang::Expr::EvalResult intResult;
        if (initExpr->EvaluateAsInt(intResult, *Context))
        {
            return intResult.Val.getInt().getExtValue();
        }
        if (const auto *declRefExpr = llvm::dyn_cast<clang::DeclRefExpr>(initExpr->IgnoreParenImpCasts()))
        {
            if (const auto resolvedValue = tryResolveTemplateSubstitutionValue(declRefExpr->getDecl()); resolvedValue.has_value())
            {
                int64_t parsedValue = 0;
                const char *begin = resolvedValue->data();
                const char *end = begin + resolvedValue->size();
                if (const auto [ptr, ec] = std::from_chars(begin, end, parsedValue); ec == std::errc() && ptr == end)
                {
                    return parsedValue;
                }
            }
        }

        std::string expressionText = initExpr->getStmtClassName();
        if (Context != nullptr)
        {
            const clang::SourceManager &sourceManager = Context->getSourceManager();
            const clang::SourceLocation beginLoc = normalizeDiagnosticLocation(sourceManager, initExpr->getBeginLoc());
            const clang::SourceLocation endLoc = normalizeDiagnosticLocation(sourceManager, initExpr->getEndLoc());
            if (beginLoc.isValid() && endLoc.isValid())
            {
                const llvm::StringRef sourceText = clang::Lexer::getSourceText(clang::CharSourceRange::getTokenRange(beginLoc, endLoc),
                                                                               sourceManager,
                                                                               Context->getLangOpts());
                if (!sourceText.empty())
                {
                    expressionText = sourceText.str();
                }
            }
        }

        reportError(initExpr,
                    "Template integer argument must be a compile-time integer constant, but expression \""
                        + expressionText + "\" could not be evaluated as an integer.");
        return std::nullopt;
    }
} // namespace UGLC::CodeGen
