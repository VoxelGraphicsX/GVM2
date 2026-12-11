#include "UGLIRResourceUsage.hpp"
#include "UGLIRTypeUtils.hpp"

#include <unordered_set>

namespace UGLC::CodeGen::UGLIR
{
    namespace
    {
        /** Returns true when a local variable or function parameter in an active scope shadows name. */
        bool isShadowedByLocalOrParameter(const std::vector<std::unordered_set<std::string>> &shadowedScopes, const std::string &name)
        {
            for (auto it = shadowedScopes.rbegin(); it != shadowedScopes.rend(); ++it)
            {
                if (it->contains(name))
                {
                    return true;
                }
            }
            return false;
        }

        /** Joins resource member names using the reflection spelling. */
        std::string joinResourcePath(const std::vector<std::string> &path)
        {
            std::string result;
            for (const std::string &segment : path)
            {
                if (segment.empty())
                {
                    continue;
                }
                if (!result.empty())
                {
                    result += ".";
                }
                result += segment;
            }
            return result;
        }

        /** Resolves member paths rooted in shader this or a reflected resource group. */
        bool collectResourceMemberPath(const Module &module, const Expression &expression, std::vector<std::string> &memberPath,
                                       const std::vector<std::unordered_set<std::string>> *shadowedScopes = nullptr)
        {
            if (expression.kind == ExpressionKind::ThisRef)
            {
                return !module.reflection.arguments.enabled || expression.type == module.reflection.shaderClassName;
            }
            if (expression.kind == ExpressionKind::DeclRef)
            {
                const bool shadowed = shadowedScopes != nullptr && isShadowedByLocalOrParameter(*shadowedScopes, expression.name);
                const std::string prefix = expression.name + ".";
                for (const ResourceBinding &resource : module.reflection.resources)
                {
                    if (resource.name.rfind(prefix, 0) == 0 &&
                        (!shadowed || resource.kind == ResourceKind::InputAttachment))
                    {
                        memberPath.push_back(expression.name);
                        return true;
                    }
                }
                return false;
            }
            if (expression.kind == ExpressionKind::Cast ||
                expression.kind == ExpressionKind::Construct)
            {
                return !expression.operands.empty() && collectResourceMemberPath(module, expression.operands.front(), memberPath, shadowedScopes);
            }
            if (expression.kind != ExpressionKind::MemberRef || expression.operands.empty())
            {
                return false;
            }
            if (!collectResourceMemberPath(module, expression.operands.front(), memberPath, shadowedScopes))
            {
                return false;
            }
            if (!expression.name.empty())
            {
                memberPath.push_back(expression.name);
            }
            return true;
        }

        /** Resolves reflected resources while ignoring references shadowed by locals or parameters. */
        const ResourceBinding *findUnshadowedReflectedResource(
            const Module &module,
            const Expression &expression,
            const std::vector<std::unordered_set<std::string>> &shadowedScopes)
        {
            if (expression.kind == ExpressionKind::DeclRef)
            {
                if (isShadowedByLocalOrParameter(shadowedScopes, expression.name))
                {
                    return nullptr;
                }
                for (const ResourceBinding &resource : module.reflection.resources)
                {
                    if (resource.name == expression.name)
                    {
                        return &resource;
                    }
                }
            }
            std::vector<std::string> path;
            if (!collectResourceMemberPath(module, expression, path, &shadowedScopes))
            {
                return nullptr;
            }
            const std::string name = joinResourcePath(path);
            for (const ResourceBinding &resource : module.reflection.resources)
            {
                if (resource.name == name)
                {
                    return &resource;
                }
            }
            return nullptr;
        }

        /** Records resource references and resolved helper calls without counting erased resource-alias arguments. */
        void collectFunctionExpressionResources(const Module &module,
                                                const std::unordered_map<std::string, const Function *> &functionsByName,
                                                const std::vector<std::unordered_set<std::string>> &shadowedScopes,
                                                const Expression &expression,
                                                FunctionResourceUsage &usage)
        {
            if (const ResourceBinding *resource = findUnshadowedReflectedResource(module, expression, shadowedScopes))
            {
                const size_t index = static_cast<size_t>(resource - module.reflection.resources.data());
                if (index < usage.requiredResources.size())
                {
                    usage.requiredResources[index] = 1u;
                }
            }
            const auto callee = functionsByName.find(expression.name);
            const bool internalCall = expression.kind == ExpressionKind::Call &&
                                      expression.intrinsicCallKind == IntrinsicCallKind::None &&
                                      callee != functionsByName.end() && !callee->second->isEntryPoint;
            if (internalCall)
            {
                usage.callees.push_back(callee->second);
            }
            for (const Expression &operand : expression.operands)
            {
                const Type *operandType = findTypeByName(module, operand.type);
                if (!internalCall || operandType == nullptr || operandType->kind != TypeKind::Resource)
                {
                    collectFunctionExpressionResources(module, functionsByName, shadowedScopes, operand, usage);
                }
            }
        }

        /** Collects resources from a statement list while tracking lexical local-variable shadowing. */
        void collectFunctionStatementResources(const Module &module,
                                               const std::unordered_map<std::string, const Function *> &functionsByName,
                                               const std::vector<Statement> &statements,
                                               std::vector<std::unordered_set<std::string>> &shadowedScopes,
                                               FunctionResourceUsage &usage)
        {
            for (const Statement &statement : statements)
            {
                if (statement.kind == StatementKind::For)
                {
                    shadowedScopes.emplace_back();
                    const DecodedForStatement decoded = decodeForStatement(statement);
                    for (size_t index = 0u; index < decoded.initCount; ++index)
                    {
                        collectFunctionStatementResources(module, functionsByName, {statement.children[index]}, shadowedScopes, usage);
                    }
                    if (decoded.condition != nullptr)
                    {
                        collectFunctionExpressionResources(module, functionsByName, shadowedScopes, *decoded.condition, usage);
                    }
                    if (decoded.increment != nullptr)
                    {
                        collectFunctionExpressionResources(module, functionsByName, shadowedScopes, *decoded.increment, usage);
                    }
                    shadowedScopes.emplace_back();
                    for (size_t index = decoded.initCount; index < statement.children.size(); ++index)
                    {
                        collectFunctionStatementResources(module, functionsByName, {statement.children[index]}, shadowedScopes, usage);
                    }
                    shadowedScopes.pop_back();
                    shadowedScopes.pop_back();
                    continue;
                }

                for (const Expression &expression : statement.expressions)
                {
                    collectFunctionExpressionResources(module, functionsByName, shadowedScopes, expression, usage);
                }

                if (statement.kind == StatementKind::VariableDeclaration && !statement.name.empty())
                {
                    shadowedScopes.back().insert(statement.name);
                }

                if (!statement.children.empty())
                {
                    shadowedScopes.emplace_back();
                    collectFunctionStatementResources(module, functionsByName, statement.children, shadowedScopes, usage);
                    shadowedScopes.pop_back();
                }
                if (!statement.elseChildren.empty())
                {
                    shadowedScopes.emplace_back();
                    collectFunctionStatementResources(module, functionsByName, statement.elseChildren, shadowedScopes, usage);
                    shadowedScopes.pop_back();
                }
                if (!statement.switchCases.empty())
                {
                    shadowedScopes.emplace_back();
                    for (const SwitchCase &switchCase : statement.switchCases)
                    {
                        for (const Expression &label : switchCase.labels)
                        {
                            collectFunctionExpressionResources(module, functionsByName, shadowedScopes, label, usage);
                        }
                        collectFunctionStatementResources(module, functionsByName, switchCase.body, shadowedScopes, usage);
                    }
                    shadowedScopes.pop_back();
                }
            }
        }

    } // namespace

    /** Resolves resource identity independently of a target backend. */
    const ResourceBinding *findReflectedResource(const Module &module, const Expression &expression)
    {
        if (expression.kind == ExpressionKind::DeclRef)
        {
            for (const ResourceBinding &resource : module.reflection.resources)
            {
                if (resource.name == expression.name)
                {
                    return &resource;
                }
            }
        }
        std::vector<std::string> path;
        if (!collectResourceMemberPath(module, expression, path))
        {
            return nullptr;
        }
        const std::string name = joinResourcePath(path);
        for (const ResourceBinding &resource : module.reflection.resources)
        {
            if (resource.name == name)
            {
                return &resource;
            }
        }
        return nullptr;
    }

    /** Computes transitive function resource requirements while leaving reflected bindings unchanged. */
    FunctionResourceUsageMap collectFunctionResourceRequirements(const Module &module)
    {
        FunctionResourceUsageMap usageByFunction;
        std::unordered_map<std::string, const Function *> functionsByName;
        for (const Function &function : module.functions)
        {
            functionsByName.emplace(function.name, &function);
        }
        for (const Function &function : module.functions)
        {
            FunctionResourceUsage &usage = usageByFunction[&function];
            usage.requiredResources.resize(module.reflection.resources.size(), 0u);
            std::vector<std::unordered_set<std::string>> shadowedScopes(1u);
            for (const FunctionParameter &parameter : function.parameters)
            {
                if (!parameter.name.empty())
                {
                    shadowedScopes.front().insert(parameter.name);
                }
            }
            collectFunctionStatementResources(module, functionsByName, function.body, shadowedScopes, usage);
        }
        bool changed = true;
        while (changed)
        {
            changed = false;
            for (auto &entry : usageByFunction)
            {
                FunctionResourceUsage &usage = entry.second;
                for (const Function *callee : usage.callees)
                {
                    const auto calleeIter = usageByFunction.find(callee);
                    if (calleeIter == usageByFunction.end())
                    {
                        continue;
                    }
                    const auto &calleeResources = calleeIter->second.requiredResources;
                    for (size_t index = 0; index < usage.requiredResources.size(); ++index)
                    {
                        if (calleeResources[index] && !usage.requiredResources[index])
                        {
                            usage.requiredResources[index] = 1u;
                            changed = true;
                        }
                    }
                }
            }
        }
        return usageByFunction;
    }

} // namespace UGLC::CodeGen::UGLIR
