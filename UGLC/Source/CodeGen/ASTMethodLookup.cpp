#include "BaseASTVisitor.hpp"
#include "UGLC.Constants.hpp"

namespace UGLC::CodeGen
{
    namespace
    {
        bool methodHasParameterAttribute(const BaseASTVisitor &visitor, const clang::CXXMethodDecl *method, const std::string &attributeName)
        {
            if (method == nullptr)
            {
                return false;
            }
            for (const auto *param : method->parameters())
            {
                if (visitor.checkAttibuteByName(param, attributeName))
                {
                    return true;
                }
            }
            return false;
        }

        bool methodMatchesLookupOptions(const BaseASTVisitor &visitor, const clang::CXXMethodDecl *method, const MethodLookupOptions &options)
        {
            if (method == nullptr ||
                (options.requireBody && !method->hasBody()) ||
                (options.parameterCount.has_value() && method->getNumParams() != options.parameterCount.value()) ||
                (options.constQualified.has_value() && method->isConst() != options.constQualified.value()))
            {
                return false;
            }
            for (const auto &attributeName : options.requiredMethodAttributes)
            {
                if (!visitor.checkAttibuteByName(method, attributeName))
                {
                    return false;
                }
            }
            for (const auto &attributeName : options.requiredParameterAttributes)
            {
                if (!methodHasParameterAttribute(visitor, method, attributeName))
                {
                    return false;
                }
            }
            return true;
        }

        int scoreMethodLookupCandidate(const BaseASTVisitor &visitor, const clang::CXXMethodDecl *method, const MethodLookupOptions &options)
        {
            if (method == nullptr)
            {
                return -1;
            }
            int score = 0;
            if (options.preferredFirstParamTypeName.has_value() && method->getNumParams() > 0)
            {
                const auto paramType = visitor.getUnqualifiedType(method->getParamDecl(0)->getType());
                if (const_cast<BaseASTVisitor &>(visitor).generateTypeCanonicalName(paramType) == options.preferredFirstParamTypeName.value())
                {
                    score += 100;
                }
            }
            for (const auto &attributeName : options.preferredParameterAttributes)
            {
                if (methodHasParameterAttribute(visitor, method, attributeName))
                {
                    score += 10;
                }
            }
            return score;
        }

        std::string describeMethodOverload(const BaseASTVisitor &visitor, const clang::CXXMethodDecl *method)
        {
            std::vector<std::string> paramTypes;
            for (const auto *param : method->parameters())
            {
                paramTypes.emplace_back(const_cast<BaseASTVisitor &>(visitor).generateTypeCanonicalName(param->getType()));
            }
            std::string signature = method->getQualifiedNameAsString() + "(" + stringJoin(paramTypes, ", ") + ")";
            if (method->isConst())
            {
                signature += " const";
            }
            return signature;
        }
    } // namespace

    clang::CXXMethodDecl *BaseASTVisitor::getMethodFromClass(const clang::CXXRecordDecl *decl, std::string_view name) const
    {
        return getMethodFromClass(decl, name, {});
    }

    clang::CXXMethodDecl *BaseASTVisitor::getMethodFromClass(const clang::CXXRecordDecl *decl, std::string_view name, const MethodLookupOptions &options) const
    {
        if (decl == nullptr)
        {
            return nullptr;
        }
        std::vector<clang::CXXMethodDecl *> filteredMethods;
        for (auto *method : decl->methods())
        {
            if (method->getNameAsString() == name && methodMatchesLookupOptions(*this, method, options))
            {
                filteredMethods.emplace_back(method);
            }
        }
        if (filteredMethods.empty())
        {
            return nullptr;
        }
        if (filteredMethods.size() == 1)
        {
            return filteredMethods.front();
        }

        clang::CXXMethodDecl *bestCandidate = nullptr;
        int bestScore = -1;
        bool uniqueBest = false;
        for (auto *method : filteredMethods)
        {
            const int score = scoreMethodLookupCandidate(*this, method, options);
            if (score > bestScore)
            {
                bestScore = score;
                bestCandidate = method;
                uniqueBest = true;
            }
            else if (score == bestScore)
            {
                uniqueBest = false;
            }
        }
        if (bestCandidate != nullptr && uniqueBest && bestScore > 0)
        {
            return bestCandidate;
        }

        std::vector<std::string> overloadDescriptions;
        for (auto *method : filteredMethods)
        {
            overloadDescriptions.emplace_back(describeMethodOverload(*this, method));
        }
        reportError(
            decl,
            "Found multiple overloaded functions named \"" + std::string(name) + "\" in class \"" + decl->getQualifiedNameAsString()
            + "\" and could not disambiguate them for DSL code generation. Matching overloads: " + stringJoin(overloadDescriptions, "; "));
        return nullptr;
    }

    MethodLookupOptions BaseASTVisitor::makeCreateMethodLookupOptions() const
    {
        MethodLookupOptions options;
        options.requiredMethodAttributes = {std::string(mUGLCTORName)};
        options.requireBody = true;
        return options;
    }

    MethodLookupOptions BaseASTVisitor::makeVertexShaderMethodLookupOptions() const
    {
        MethodLookupOptions options;
        options.requireBody = true;
        options.preferredParameterAttributes = {
            std::string(mUGLAttributeVertexInputName) + "0", std::string(mUGLAttributeVertexIDName), std::string(mUGLAttributeInstanceIDName),
            std::string(mUGLAttributeRenderEntityIDName), std::string(mUGLAttributeRenderEntityInstanceIDName),
        };
        return options;
    }

    MethodLookupOptions BaseASTVisitor::makeFragmentShaderMethodLookupOptions(const std::optional<clang::QualType> &preferredFirstParamType) const
    {
        MethodLookupOptions options;
        options.requireBody = true;
        options.preferredParameterAttributes = {std::string(mUGLAttributeBarycentricsName), std::string(mUGLAttributePrimitiveIDName)};
        if (preferredFirstParamType.has_value())
        {
            options.preferredFirstParamTypeName = const_cast<BaseASTVisitor *>(this)->generateTypeCanonicalName(getUnqualifiedType(*preferredFirstParamType));
        }
        return options;
    }

    MethodLookupOptions BaseASTVisitor::makeComputeShaderMethodLookupOptions() const
    {
        MethodLookupOptions options;
        options.requireBody = true;
        options.preferredParameterAttributes = {
            std::string(mUGLAttributeDispatchThreadIDName), std::string(mUGLAttributeGroupThreadIDName), std::string(mUGLAttributeGroupIDName), std::string(mUGLAttributeGroupIndexName),
        };
        return options;
    }
} // namespace UGLC::CodeGen
