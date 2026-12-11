#include "BaseASTVisitor.hpp"

#include <clang/AST/Decl.h>
#include <clang/AST/DeclTemplate.h>
#include <clang/AST/ExprCXX.h>
#include <llvm/Support/Casting.h>

namespace UGLC::CodeGen
{
    std::string BaseASTVisitor::generateTypeCanonicalName(const clang::QualType &qt, const CPP::CPPTypeConvertor *typeConvertor)
    {
        if (const auto resolvedType = tryResolveTemplateSubstitutionType(qt); resolvedType.has_value())
        {
            return generateTypeCanonicalName(*resolvedType, typeConvertor);
        }

        clang::QualType realQt = getUnqualifiedType(qt);
        if (auto record = realQt->getAsCXXRecordDecl())
        {
            if (const auto *specializationDecl = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(record))
            {
                if (const auto erasedName = getErasedTemplateSpecializationName(specializationDecl, typeConvertor); erasedName.has_value())
                {
                    return *erasedName;
                }
            }

            std::vector<std::string> templateArgStrs;
            for (const auto &arg : getTemplateArgumentsFromType(realQt))
            {
                templateArgStrs.push_back(translateTemplateArgument(arg, typeConvertor));
            }

            const std::string className = getClassCanonicalName(record);
            std::string result = typeConvertor == nullptr ? className : typeConvertor->convertType(className, templateArgStrs);
            if (typeConvertor != nullptr && typeConvertor->checkShouldIgnoreTemplateParams(className))
            {
                return result;
            }
            if (!templateArgStrs.empty())
            {
                result += "<" + stringJoin(templateArgStrs, ", ") + ">";
            }
            return result;
        }
        if (const auto *tst = realQt->getAs<clang::TemplateSpecializationType>();
            tst != nullptr && tst->getTemplateName().getAsTemplateDecl() != nullptr)
        {
            const std::string className = tst->getTemplateName().getAsTemplateDecl()->getQualifiedNameAsString();
            std::vector<std::string> templateArgStrs;
            templateArgStrs.reserve(tst->template_arguments().size());
            for (const auto &arg : tst->template_arguments())
            {
                templateArgStrs.push_back(translateTemplateArgument(arg, typeConvertor));
            }
            std::string result = typeConvertor == nullptr ? className : typeConvertor->convertType(className, templateArgStrs);
            if (typeConvertor != nullptr && typeConvertor->checkShouldIgnoreTemplateParams(className))
            {
                return result;
            }
            if (!templateArgStrs.empty())
            {
                result += "<" + stringJoin(templateArgStrs, ", ") + ">";
            }
            return result;
        }
        return typeConvertor == nullptr ? realQt.getAsString() : typeConvertor->convertType(realQt.getAsString(), {});
    }

    std::string BaseASTVisitor::translateTemplateArgument(const clang::TemplateArgument &arg, const CPP::CPPTypeConvertor *typeConvertor)
    {
        switch (arg.getKind())
        {
        case clang::TemplateArgument::Type:
            return generateTypeCanonicalName(arg.getAsType(), typeConvertor);
        case clang::TemplateArgument::Integral:
            return std::to_string(arg.getAsIntegral().getSExtValue());
        case clang::TemplateArgument::Expression:
            if (auto *expr = arg.getAsExpr())
            {
                clang::Expr::EvalResult intResult;
                if (expr->EvaluateAsInt(intResult, *Context))
                {
                    return std::to_string(intResult.Val.getInt().getExtValue());
                }
                return TranslateExpr(expr);
            }
            break;
        case clang::TemplateArgument::Pack: {
            std::vector<std::string> argStrs;
            for (auto it = arg.pack_begin(); it != arg.pack_end(); ++it)
            {
                argStrs.push_back(translateTemplateArgument(*it, typeConvertor));
            }
            return stringJoin(argStrs, ", ");
        }
        case clang::TemplateArgument::Declaration:
            if (auto *namedDecl = llvm::dyn_cast_or_null<clang::NamedDecl>(arg.getAsDecl()))
            {
                return namedDecl->getQualifiedNameAsString();
            }
            break;
        case clang::TemplateArgument::Template:
            if (auto *templateDecl = arg.getAsTemplate().getAsTemplateDecl())
            {
                return templateDecl->getQualifiedNameAsString();
            }
            break;
        case clang::TemplateArgument::Null:
            return "";
        case clang::TemplateArgument::NullPtr:
            return "nullptr";
        default:
            return makeUnsupportedPlaceholder(clang::SourceLocation(), "template argument", "kind " + std::to_string(static_cast<int>(arg.getKind())));
        }
        return makeUnsupportedPlaceholder(clang::SourceLocation(), "template argument", "invalid");
    }

    std::string BaseASTVisitor::translateNestedNameSpecifier(const clang::NestedNameSpecifier *specifier,
                                                             const CPP::CPPTypeConvertor *typeConvertor)
    {
        if (specifier == nullptr)
        {
            return "";
        }
        const std::string prefix = translateNestedNameSpecifier(specifier->getPrefix(), typeConvertor);
        switch (specifier->getKind())
        {
        case clang::NestedNameSpecifier::Identifier:
            return prefix + specifier->getAsIdentifier()->getName().str() + "::";
        case clang::NestedNameSpecifier::Namespace: {
            const std::string namespaceName = specifier->getAsNamespace()->getNameAsString();
            return namespaceName.empty() ? prefix : prefix + namespaceName + "::";
        }
        case clang::NestedNameSpecifier::NamespaceAlias: {
            const std::string namespaceAlias = specifier->getAsNamespaceAlias()->getNameAsString();
            return namespaceAlias.empty() ? prefix : prefix + namespaceAlias + "::";
        }
        case clang::NestedNameSpecifier::TypeSpec:
        case clang::NestedNameSpecifier::TypeSpecWithTemplate: {
            const clang::Type *type = specifier->getAsType();
            if (type->getAs<clang::RecordType>() != nullptr)
            {
                return generateTypeCanonicalName(clang::QualType(type, 0), typeConvertor) + "::";
            }
            if (const auto *enumType = type->getAs<clang::EnumType>())
            {
                const std::string enumName = enumType->getDecl()->getQualifiedNameAsString();
                return (typeConvertor != nullptr ? typeConvertor->convertType(enumName, {}) : enumName) + "::";
            }
            return prefix + generateTypeCanonicalName(clang::QualType(type, 0), typeConvertor) + "::";
        }
        case clang::NestedNameSpecifier::Global:
            return "::";
        default:
            return prefix;
        }
    }

    std::string BaseASTVisitor::generateTemplateCallArguments(const clang::Expr *calleeExpr)
    {
        const auto args = generateTemplateCallArgumentsStr(calleeExpr, mDefaultTypeConvertor);
        return args.empty() ? "" : "<" + stringJoin(args, ", ") + ">";
    }

    std::vector<std::string> BaseASTVisitor::generateTemplateCallArgumentsStr(const clang::Expr *calleeExpr,
                                                                              const CPP::CPPTypeConvertor *typeConvertor)
    {
        const auto *callee = calleeExpr->IgnoreParenCasts();
        auto extractArgs = [this, typeConvertor](auto *nodeWithArgs) -> std::vector<std::string> {
            if (nodeWithArgs == nullptr || !nodeWithArgs->hasExplicitTemplateArgs())
            {
                return {};
            }
            std::vector<std::string> args;
            const clang::TemplateArgumentLoc *templateArgs = nodeWithArgs->getTemplateArgs();
            for (unsigned i = 0; i < nodeWithArgs->getNumTemplateArgs(); ++i)
            {
                args.emplace_back(translateTemplateArgument(templateArgs[i].getArgument(), typeConvertor));
            }
            return args;
        };

        if (const auto *declRefExpr = llvm::dyn_cast<clang::DeclRefExpr>(callee))
        {
            return extractArgs(declRefExpr);
        }
        if (const auto *memberExpr = llvm::dyn_cast<clang::MemberExpr>(callee))
        {
            return extractArgs(memberExpr);
        }
        return {};
    }
} // namespace UGLC::CodeGen
