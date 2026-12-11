#include "PreparedShaderTranslationUnit.hpp"

#include <CodeGen/Diagnostics.hpp>
#include <CodeGen/BaseASTVisitor.hpp>
#include <CodeGen/UGLIR/UGLIRLowering.hpp>
#include <CodeGen/UGLIR/UGLIRSourceVerifier.hpp>
#include <CodeGen/UGLIR/UGLIRDump.hpp>
#include <CodeGen/UGLIR/UGLIRNameUtils.hpp>
#include <CodeGen/UGLIR/UGLIRTypeUtils.hpp>
#include <CodeGen/UGLC.Constants.hpp>

#include <clang/AST/ASTContext.h>
#include <clang/AST/Attr.h>
#include <clang/AST/DeclCXX.h>
#include <clang/AST/DeclTemplate.h>
#include <clang/Basic/DiagnosticSema.h>
#include <clang/Basic/SourceManager.h>
#include <clang/Sema/Sema.h>
#include <llvm/ADT/SmallPtrSet.h>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace UGLC::CodeGen::ShaderEmitter
{
    namespace
    {
        /** Completes record and array interface types without instantiating unrelated methods. */
        void requireCompleteInterfaceType(clang::Sema &sema, clang::QualType type,
                                          clang::SourceLocation location,
                                          llvm::SmallPtrSetImpl<const clang::Type *> &visited)
        {
            type = type.getNonReferenceType();
            if (type.isNull() || type->isVoidType() || type->isDependentType() ||
                !visited.insert(type.getCanonicalType().getTypePtr()).second)
            {
                return;
            }
            if (!type->isRecordType() && !type->isArrayType())
            {
                return;
            }
            if (sema.RequireCompleteType(location, type, clang::diag::err_incomplete_type))
            {
                return;
            }
            if (const auto *array = sema.Context.getAsArrayType(type))
            {
                requireCompleteInterfaceType(sema, array->getElementType(), location, visited);
            }
            else if (const auto *record = type->getAsCXXRecordDecl())
            {
                if (const auto *spec = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(record))
                {
                    const auto &args = spec->getTemplateArgs();
                    for (unsigned i = 0; i < args.size(); ++i)
                    {
                        if (args.get(i).getKind() == clang::TemplateArgument::Type)
                        {
                            requireCompleteInterfaceType(sema, args.get(i).getAsType(), location, visited);
                        }
                    }
                }
                for (const auto *field : record->fields())
                {
                    requireCompleteInterfaceType(sema, field->getType(), field->getLocation(), visited);
                }
            }
            if (const auto *tst = type->getAs<clang::TemplateSpecializationType>())
            {
                for (const clang::TemplateArgument &arg : tst->template_arguments())
                {
                    if (arg.getKind() == clang::TemplateArgument::Type)
                    {
                        requireCompleteInterfaceType(sema, arg.getAsType(), location, visited);
                    }
                }
            }
        }

        /** Tracks the conservative monotonic set of Args resource paths an expression or local handle may alias. */
        struct ArgsAliasSet
        {
            bool unknown = false;
            std::vector<std::vector<std::string>> paths;
        };

        /** Unions incoming alias targets into target without overwriting existing paths; returns true when target grows. */
        bool mergeArgsAliasSet(ArgsAliasSet &target, const ArgsAliasSet &incoming)
        {
            static constexpr size_t MaxTrackedAliasPaths = 16u;
            if (target.unknown)
            {
                return false;
            }
            if (incoming.unknown)
            {
                target.unknown = true;
                target.paths.clear();
                return true;
            }
            bool changed = false;
            for (const auto &path : incoming.paths)
            {
                if (std::find(target.paths.begin(), target.paths.end(), path) != target.paths.end())
                {
                    continue;
                }
                if (target.paths.size() >= MaxTrackedAliasPaths)
                {
                    target.unknown = true;
                    target.paths.clear();
                    return true;
                }
                target.paths.push_back(path);
                changed = true;
            }
            return changed;
        }

        /** Splits a dotted or indexed Args resource path into member and "[index]" segments. */
        std::vector<std::string> splitArgsResourcePath(const std::string &path)
        {
            std::vector<std::string> segments;
            size_t begin = 0;
            while (begin < path.size())
            {
                const size_t end = path.find_first_of(".[", begin);
                if (end == std::string::npos)
                {
                    segments.push_back(path.substr(begin));
                    break;
                }
                if (end > begin)
                {
                    segments.push_back(path.substr(begin, end - begin));
                }
                if (path[end] == '.')
                {
                    begin = end + 1;
                    continue;
                }
                const size_t close = path.find(']', end);
                if (close == std::string::npos)
                {
                    segments.push_back(path.substr(end));
                    break;
                }
                segments.push_back(path.substr(end, close - end + 1));
                begin = close + 1;
            }
            return segments;
        }

        /** Returns whether one lowered type name refers to a shader resource handle. */
        bool isArgsResourceHandleType(const UGLIR::Module &module, const std::string &typeName)
        {
            const auto *type = UGLIR::findTypeByName(module, typeName);
            if (type == nullptr)
            {
                return false;
            }
            return type->kind == UGLIR::TypeKind::Buffer || type->kind == UGLIR::TypeKind::Resource ||
                type->kind == UGLIR::TypeKind::Texture || type->kind == UGLIR::TypeKind::Sampler;
        }

        /** Recursive worker for argsTypeContainsHandles with a cycle guard for reference aliases. */
        bool argsTypeContainsHandlesImpl(const UGLIR::Module &module, const std::string &typeName,
            std::unordered_set<std::string> &visiting)
        {
            if (isArgsResourceHandleType(module, typeName) || !visiting.insert(typeName).second)
            {
                return true;
            }
            const auto *type = UGLIR::findTypeByName(module, typeName);
            bool contains = true;
            if (type != nullptr)
            {
                switch (type->kind)
                {
                case UGLIR::TypeKind::Workgroup:
                    break;
                case UGLIR::TypeKind::Array:
                case UGLIR::TypeKind::ReferenceAlias:
                    contains = !type->elementType.empty() &&
                        argsTypeContainsHandlesImpl(module, type->elementType, visiting);
                    break;
                case UGLIR::TypeKind::Struct:
                    contains = false;
                    for (const auto &field : type->fields)
                    {
                        if (argsTypeContainsHandlesImpl(module, field.type, visiting))
                        {
                            contains = true;
                            break;
                        }
                    }
                    break;
                default:
                    contains = false;
                    break;
                }
            }
            visiting.erase(typeName);
            return contains;
        }

        /** Returns whether one lowered type is or transitively can hold an Args resource handle; unknown types assume yes. */
        bool argsTypeContainsHandles(const UGLIR::Module &module, const std::string &typeName)
        {
            std::unordered_set<std::string> visiting;
            return argsTypeContainsHandlesImpl(module, typeName, visiting);
        }

        /** Returns the root local variable name when an lvalue chain starts at a DeclRef. */
        std::string rootDeclRefName(const UGLIR::Expression &expression)
        {
            const UGLIR::Expression *current = &expression;
            while ((current->kind == UGLIR::ExpressionKind::MemberRef ||
                    current->kind == UGLIR::ExpressionKind::Subscript) &&
                   !current->operands.empty())
            {
                current = &current->operands.front();
            }
            return current->kind == UGLIR::ExpressionKind::DeclRef ? current->name : std::string();
        }

        /** One lexical scope of local variable handle aliases inside a function scan. */
        struct ArgsAliasScope
        {
            std::unordered_map<std::string, ArgsAliasSet> bindings;
        };

        /** Looks up the innermost lexical binding for name across active scopes. */
        const ArgsAliasSet *findArgsAliasBinding(const std::vector<ArgsAliasScope> &scopes, const std::string &name)
        {
            for (auto iter = scopes.rbegin(); iter != scopes.rend(); ++iter)
            {
                if (const auto found = iter->bindings.find(name); found != iter->bindings.end())
                {
                    return &found->second;
                }
            }
            return nullptr;
        }

        /** Looks up the innermost mutable lexical binding for name and outputs its scope depth. */
        ArgsAliasSet *findMutableArgsAliasBinding(std::vector<ArgsAliasScope> &scopes, const std::string &name, size_t &scopeDepth)
        {
            for (size_t index = scopes.size(); index > 0u; --index)
            {
                auto &bindings = scopes[index - 1u].bindings;
                if (const auto found = bindings.find(name); found != bindings.end())
                {
                    scopeDepth = index - 1u;
                    return &found->second;
                }
            }
            return nullptr;
        }

        /** Resolves all Args lvalue chains one expression may designate, following lexical local handle aliases. */
        ArgsAliasSet resolveArgsLvalue(const UGLIR::Module &module, const UGLIR::Expression &expression,
            const std::unordered_set<std::string> &argumentRoots,
            const std::vector<ArgsAliasScope> &scopes)
        {
            switch (expression.kind)
            {
            case UGLIR::ExpressionKind::DeclRef:
            {
                if (const ArgsAliasSet *alias = findArgsAliasBinding(scopes, expression.name))
                {
                    return *alias;
                }
                auto segments = splitArgsResourcePath(expression.name);
                if (!segments.empty() && argumentRoots.count(segments.front()) != 0)
                {
                    return ArgsAliasSet{.unknown = false, .paths = {std::move(segments)}};
                }
                // Unbound handle-capable globals may still alias Args resources.
                return argsTypeContainsHandles(module, expression.type)
                    ? ArgsAliasSet{.unknown = true} : ArgsAliasSet{};
            }
            case UGLIR::ExpressionKind::MemberRef:
            case UGLIR::ExpressionKind::Subscript:
            {
                if (expression.operands.empty())
                {
                    return ArgsAliasSet{.unknown = true};
                }
                ArgsAliasSet base = resolveArgsLvalue(module, expression.operands.front(), argumentRoots, scopes);
                if (base.unknown)
                {
                    return base;
                }
                if (!base.paths.empty())
                {
                    const std::string segment = expression.kind == UGLIR::ExpressionKind::MemberRef
                        ? expression.name
                        : ((expression.operands.size() > 1 ? expression.operands[1] : expression.operands.front()).kind == UGLIR::ExpressionKind::Literal
                            ? "[" + (expression.operands.size() > 1 ? expression.operands[1] : expression.operands.front()).value + "]"
                            : std::string("[*]"));
                    for (auto &path : base.paths)
                    {
                        path.push_back(segment);
                    }
                    return base;
                }
                // A declared local that resolved to no Args path stays unmarked; any other
                // unresolvable handle-capable base may still alias Args resource storage.
                if (expression.operands.front().kind != UGLIR::ExpressionKind::DeclRef &&
                    argsTypeContainsHandles(module, expression.operands.front().type))
                {
                    return ArgsAliasSet{.unknown = true};
                }
                return {};
            }
            case UGLIR::ExpressionKind::ThisRef:
                return ArgsAliasSet{.unknown = true};
            case UGLIR::ExpressionKind::Conditional:
            {
                ArgsAliasSet result{};
                if (expression.operands.size() >= 3u)
                {
                    mergeArgsAliasSet(result, resolveArgsLvalue(module, expression.operands[1], argumentRoots, scopes));
                    mergeArgsAliasSet(result, resolveArgsLvalue(module, expression.operands[2], argumentRoots, scopes));
                }
                return result;
            }
            default:
            {
                // A resource-capable call result is unclassifiable and conservatively aliases all resources.
                if (expression.kind == UGLIR::ExpressionKind::Call && argsTypeContainsHandles(module, expression.type))
                {
                    return ArgsAliasSet{.unknown = true};
                }
                // A scalar result such as half4(texture->read(...)) cannot alias a handle, so its
                // operands' resource paths must not leak into alias tracking for the result.
                if (!argsTypeContainsHandles(module, expression.type))
                {
                    return {};
                }
                ArgsAliasSet result{};
                for (const auto &operand : expression.operands)
                {
                    mergeArgsAliasSet(result, resolveArgsLvalue(module, operand, argumentRoots, scopes));
                }
                return result;
            }
            }
        }

        /** Returns true when the two Args paths share a prefix; a write through either reaches the resource. */
        bool argsResourcePathsOverlap(const std::vector<std::string> &writePath, const std::vector<std::string> &resourcePath)
        {
            const size_t count = std::min(writePath.size(), resourcePath.size());
            for (size_t index = 0; index < count; ++index)
            {
                if (writePath[index] != "[*]" && writePath[index] != resourcePath[index])
                {
                    return false;
                }
            }
            return true;
        }

        /** Returns whether a structured intrinsic writes through its resource operand. */
        bool isArgsWriteIntrinsic(UGLIR::IntrinsicCallKind kind)
        {
            switch (kind)
            {
            case UGLIR::IntrinsicCallKind::AtomicAdd:
            case UGLIR::IntrinsicCallKind::AtomicAnd:
            case UGLIR::IntrinsicCallKind::AtomicOr:
            case UGLIR::IntrinsicCallKind::AtomicMin:
            case UGLIR::IntrinsicCallKind::AtomicMax:
            case UGLIR::IntrinsicCallKind::AtomicLoad:
            case UGLIR::IntrinsicCallKind::AtomicStore:
            case UGLIR::IntrinsicCallKind::AtomicCompareExchange:
            case UGLIR::IntrinsicCallKind::TextureWrite:
                return true;
            default:
                return false;
            }
        }

        /** Tracks resolved Args resources and the candidates proven written by the scanned module. */
        struct ArgsWriteScan
        {
            const UGLIR::Module &module;
            std::unordered_set<std::string> argumentRoots;
            std::vector<std::vector<std::string>> resourcePaths;
            std::vector<ArgsAliasScope> scopes;
            std::unordered_set<size_t> written;
            bool allWritten = false;
        };

        /** Marks every writable Args resource any alias in target can reach. */
        void markArgsWriteTarget(ArgsWriteScan &scan, const ArgsAliasSet &target)
        {
            if (target.unknown)
            {
                scan.allWritten = true;
                return;
            }
            for (const auto &writePath : target.paths)
            {
                for (size_t index = 0; index < scan.resourcePaths.size(); ++index)
                {
                    if (argsResourcePathsOverlap(writePath, scan.resourcePaths[index]))
                    {
                        scan.written.insert(index);
                    }
                }
            }
        }

        /** Merges branch alias scopes back into target scopes and records the shallowest modified scope depth. */
        void mergeArgsAliasScopes(std::vector<ArgsAliasScope> &target, const std::vector<ArgsAliasScope> &incoming,
            size_t &minChangedScope)
        {
            const size_t count = std::min(target.size(), incoming.size());
            for (size_t depth = 0u; depth < count; ++depth)
            {
                for (const auto &[name, aliasSet] : incoming[depth].bindings)
                {
                    if (const auto found = target[depth].bindings.find(name); found != target[depth].bindings.end())
                    {
                        if (mergeArgsAliasSet(found->second, aliasSet))
                        {
                            minChangedScope = std::min(minChangedScope, depth);
                        }
                    }
                }
            }
        }

        /** Scans one expression tree for writes and unclassifiable uses that reach Args resources. */
        void scanArgsWriteExpression(ArgsWriteScan &scan, const UGLIR::Expression &expression, size_t &minChangedScope)
        {
            switch (expression.kind)
            {
            case UGLIR::ExpressionKind::Store:
                if (expression.operands.size() >= 2 && expression.operands.front().kind == UGLIR::ExpressionKind::DeclRef &&
                    argsTypeContainsHandles(scan.module, expression.operands.front().type))
                {
                    // Monotonically union handle rebindings into the lexically bound variable.
                    ArgsAliasSet aliased = resolveArgsLvalue(scan.module, expression.operands[1], scan.argumentRoots, scan.scopes);
                    if (!aliased.unknown && aliased.paths.empty())
                    {
                        aliased.unknown = true;
                    }
                    size_t targetDepth = scan.scopes.size();
                    if (ArgsAliasSet *slot = findMutableArgsAliasBinding(scan.scopes, expression.operands.front().name, targetDepth))
                    {
                        if (mergeArgsAliasSet(*slot, aliased))
                        {
                            minChangedScope = std::min(minChangedScope, targetDepth);
                        }
                    }
                    else
                    {
                        markArgsWriteTarget(scan, resolveArgsLvalue(scan.module, expression.operands.front(), scan.argumentRoots, scan.scopes));
                    }
                }
                else if (expression.operands.size() >= 2 && argsTypeContainsHandles(scan.module, expression.operands.front().type))
                {
                    const std::string localRoot = rootDeclRefName(expression.operands.front());
                    size_t targetDepth = scan.scopes.size();
                    if (ArgsAliasSet *slot = localRoot.empty() ? nullptr : findMutableArgsAliasBinding(scan.scopes, localRoot, targetDepth))
                    {
                        if (mergeArgsAliasSet(*slot, ArgsAliasSet{.unknown = true}))
                        {
                            minChangedScope = std::min(minChangedScope, targetDepth);
                        }
                    }
                    markArgsWriteTarget(scan, resolveArgsLvalue(scan.module, expression.operands.front(), scan.argumentRoots, scan.scopes));
                }
                else if (!expression.operands.empty())
                {
                    markArgsWriteTarget(scan, resolveArgsLvalue(scan.module, expression.operands.front(), scan.argumentRoots, scan.scopes));
                }
                break;
            case UGLIR::ExpressionKind::Unary:
                if ((expression.operatorName == "++" || expression.operatorName == "--") && !expression.operands.empty())
                {
                    markArgsWriteTarget(scan, resolveArgsLvalue(scan.module, expression.operands.front(), scan.argumentRoots, scan.scopes));
                }
                break;
            case UGLIR::ExpressionKind::Call:
                if (expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::None || isArgsWriteIntrinsic(expression.intrinsicCallKind))
                {
                    for (const auto &operand : expression.operands)
                    {
                        markArgsWriteTarget(scan, resolveArgsLvalue(scan.module, operand, scan.argumentRoots, scan.scopes));
                    }
                }
                else if (expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::MathModf ||
                    expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::MathSincos)
                {
                    // modf and sincos write through their trailing out-parameter operands.
                    for (size_t index = 1; index < expression.operands.size(); ++index)
                    {
                        markArgsWriteTarget(scan, resolveArgsLvalue(scan.module, expression.operands[index], scan.argumentRoots, scan.scopes));
                    }
                }
                break;
            default:
                break;
            }
            for (const auto &operand : expression.operands)
            {
                scanArgsWriteExpression(scan, operand, minChangedScope);
            }
        }

        /** Scans one statement tree with lexical scoping and loop-local monotonic fixed-point convergence. */
        void scanArgsWriteStatement(ArgsWriteScan &scan, const UGLIR::Statement &statement, size_t &minChangedScope)
        {
            if (scan.allWritten)
            {
                return;
            }
            if (statement.kind == UGLIR::StatementKind::For)
            {
                const UGLIR::DecodedForStatement decoded = UGLIR::decodeForStatement(statement);
                scan.scopes.emplace_back();
                for (size_t index = 0u; index < decoded.initCount; ++index)
                {
                    scanArgsWriteStatement(scan, statement.children[index], minChangedScope);
                }
                const size_t bodyDepth = scan.scopes.size();
                while (!scan.allWritten)
                {
                    size_t iterChangedScope = std::numeric_limits<size_t>::max();
                    if (decoded.condition != nullptr)
                    {
                        scanArgsWriteExpression(scan, *decoded.condition, iterChangedScope);
                    }
                    scan.scopes.emplace_back();
                    for (size_t index = decoded.initCount; index < statement.children.size(); ++index)
                    {
                        scanArgsWriteStatement(scan, statement.children[index], iterChangedScope);
                    }
                    scan.scopes.pop_back();
                    if (decoded.increment != nullptr)
                    {
                        scanArgsWriteExpression(scan, *decoded.increment, iterChangedScope);
                    }
                    if (iterChangedScope < bodyDepth - 1u)
                    {
                        minChangedScope = std::min(minChangedScope, iterChangedScope);
                    }
                    if (iterChangedScope >= bodyDepth)
                    {
                        break;
                    }
                }
                scan.scopes.pop_back();
                return;
            }
            if (statement.kind == UGLIR::StatementKind::While || statement.kind == UGLIR::StatementKind::Do)
            {
                const size_t bodyDepth = scan.scopes.size();
                while (!scan.allWritten)
                {
                    size_t iterChangedScope = std::numeric_limits<size_t>::max();
                    if (statement.kind == UGLIR::StatementKind::While)
                    {
                        for (const auto &expression : statement.expressions)
                        {
                            scanArgsWriteExpression(scan, expression, iterChangedScope);
                        }
                    }
                    scan.scopes.emplace_back();
                    for (const auto &child : statement.children)
                    {
                        scanArgsWriteStatement(scan, child, iterChangedScope);
                    }
                    scan.scopes.pop_back();
                    if (statement.kind == UGLIR::StatementKind::Do)
                    {
                        for (const auto &expression : statement.expressions)
                        {
                            scanArgsWriteExpression(scan, expression, iterChangedScope);
                        }
                    }
                    if (iterChangedScope < bodyDepth)
                    {
                        minChangedScope = std::min(minChangedScope, iterChangedScope);
                    }
                    else
                    {
                        break;
                    }
                }
                return;
            }
            if (statement.kind == UGLIR::StatementKind::If)
            {
                for (const auto &expression : statement.expressions)
                {
                    scanArgsWriteExpression(scan, expression, minChangedScope);
                }
                const std::vector<ArgsAliasScope> beforeBranches = scan.scopes;
                scan.scopes.emplace_back();
                for (const auto &child : statement.children)
                {
                    scanArgsWriteStatement(scan, child, minChangedScope);
                }
                scan.scopes.pop_back();
                std::vector<ArgsAliasScope> afterThen = std::move(scan.scopes);
                scan.scopes = beforeBranches;
                scan.scopes.emplace_back();
                for (const auto &child : statement.elseChildren)
                {
                    scanArgsWriteStatement(scan, child, minChangedScope);
                }
                scan.scopes.pop_back();
                mergeArgsAliasScopes(scan.scopes, afterThen, minChangedScope);
                return;
            }
            if (statement.kind == UGLIR::StatementKind::Block)
            {
                scan.scopes.emplace_back();
                for (const auto &child : statement.children)
                {
                    scanArgsWriteStatement(scan, child, minChangedScope);
                }
                scan.scopes.pop_back();
                return;
            }
            if (statement.kind == UGLIR::StatementKind::Switch)
            {
                for (const auto &expression : statement.expressions)
                {
                    scanArgsWriteExpression(scan, expression, minChangedScope);
                }
                scan.scopes.emplace_back();
                for (const auto &arm : statement.switchCases)
                {
                    for (const auto &label : arm.labels)
                    {
                        scanArgsWriteExpression(scan, label, minChangedScope);
                    }
                    for (const auto &child : arm.body)
                    {
                        scanArgsWriteStatement(scan, child, minChangedScope);
                    }
                }
                scan.scopes.pop_back();
                return;
            }

            // Evaluate initializer expressions before introducing a VariableDeclaration into the current scope.
            for (const auto &expression : statement.expressions)
            {
                scanArgsWriteExpression(scan, expression, minChangedScope);
            }
            if (statement.kind == UGLIR::StatementKind::VariableDeclaration && !statement.name.empty())
            {
                ArgsAliasSet initialAlias{};
                if (!statement.expressions.empty())
                {
                    initialAlias = resolveArgsLvalue(scan.module, statement.expressions.front(), scan.argumentRoots, scan.scopes);
                    if (!initialAlias.unknown && initialAlias.paths.empty() && argsTypeContainsHandles(scan.module, statement.type))
                    {
                        initialAlias.unknown = true;
                    }
                }
                else if (argsTypeContainsHandles(scan.module, statement.type))
                {
                    initialAlias.unknown = true;
                }
                scan.scopes.back().bindings[statement.name] = std::move(initialAlias);
            }
            for (const auto &child : statement.children)
            {
                scanArgsWriteStatement(scan, child, minChangedScope);
            }
            for (const auto &child : statement.elseChildren)
            {
                scanArgsWriteStatement(scan, child, minChangedScope);
            }
        }

        /** Pairs one shader class's Args resources and writable candidates with the names proven written. */
        struct ArgsAccessVerdicts
        {
            std::unordered_set<std::string> argumentRoots;
            std::unordered_set<std::string> candidates;
            std::unordered_set<std::string> written;
        };

        /** Scans one module's functions with lexical scopes and loop fixed points for writes to writable Args resources. */
        void scanArgumentResourceWrites(const UGLIR::Module &module, ArgsAccessVerdicts &verdicts)
        {
            ArgsWriteScan scan{module, {}, {}, {}, {}, false};
            scan.argumentRoots = verdicts.argumentRoots;
            std::vector<std::string> candidateNames;
            for (const auto &name : verdicts.candidates)
            {
                candidateNames.push_back(name);
                scan.resourcePaths.push_back(splitArgsResourcePath(name));
            }
            if (scan.resourcePaths.empty())
            {
                return;
            }
            for (const auto &function : module.functions)
            {
                if (scan.allWritten)
                {
                    break;
                }
                scan.scopes.clear();
                scan.scopes.emplace_back();
                for (const auto &parameter : function.parameters)
                {
                    if (parameter.name.empty())
                    {
                        continue;
                    }
                    ArgsAliasSet paramAlias{};
                    if (argsTypeContainsHandles(module, parameter.type))
                    {
                        paramAlias.unknown = true;
                    }
                    scan.scopes.back().bindings[parameter.name] = std::move(paramAlias);
                }
                size_t minChangedScope = std::numeric_limits<size_t>::max();
                for (const auto &statement : function.body)
                {
                    scanArgsWriteStatement(scan, statement, minChangedScope);
                }
            }
            for (size_t index = 0; index < scan.resourcePaths.size(); ++index)
            {
                if (scan.allWritten || scan.written.count(index) != 0)
                {
                    verdicts.written.insert(candidateNames[index]);
                }
            }
        }

        /** Marks each Args resource a shader class never writes so host layouts and SPIR-V narrow it. */
        void applyNarrowedArgumentResources(UGLIR::Module &module, const ArgsAccessVerdicts &verdicts)
        {
            for (auto &resource : module.reflection.resources)
            {
                if (resource.accessMode == UGLIR::AccessMode::ReadWrite && resource.kind != UGLIR::ResourceKind::InputAttachment &&
                    verdicts.candidates.count(resource.name) != 0 && verdicts.written.count(resource.name) == 0)
                {
                    resource.provenReadOnly = true;
                }
            }
        }

    } // namespace

    /** Completes shader interfaces and prepares verified IR, argument contracts, and native resource mappings. */
    PreparedShaderTranslationUnit prepareShaderTranslationUnit(clang::ASTContext &context, clang::Sema &sema,
                                                              bool argumentContractsOnly)
    {
        const auto roots = UGLIR::discoverShaderRoots(context);
        if (context.getDiagnostics().hasErrorOccurred())
        {
            return {};
        }
        llvm::SmallPtrSet<const clang::Type *, 32> completedTypes;
        for (const auto &root : roots)
        {
            for (auto *entry : root.recordDecl->methods())
            {
                const auto name = entry->getNameAsString();
                if (name == mUGLCTORFunctionName)
                {
                    for (const auto *parameter : entry->parameters())
                    {
                        requireCompleteInterfaceType(sema, parameter->getType(), parameter->getLocation(), completedTypes);
                    }
                }
                const bool isEntry =
                    (root.kind == UGLIR::ShaderClassKind::Compute && name == mUGLComputeShaderFunctionName) ||
                    (root.kind == UGLIR::ShaderClassKind::Render &&
                        (name == mUGLVertexShaderFunctionName || name == mUGLFragmentShaderFunctionName)) ||
                    (root.kind == UGLIR::ShaderClassKind::PixelLocal && name == mUGLPixelShaderFunctionName);
                if (!isEntry)
                {
                    continue;
                }
                if (entry->isDependentContext())
                {
                    reportClangError(context, entry->getLocation(), "UGLIR Sema: shader entry is not concrete.");
                    return {};
                }
                if (!entry->hasBody() && entry->getTemplateInstantiationPattern() != nullptr)
                {
                    sema.InstantiateFunctionDefinition(entry->getLocation(), entry, true, true);
                }
                if (context.getDiagnostics().hasErrorOccurred())
                {
                    reportClangError(context, entry->getLocation(), "UGLIR Sema: shader entry instantiation failed.");
                    return {};
                }
                if (entry->isInvalidDecl() || !entry->hasBody())
                {
                    reportClangError(context, entry->getLocation(), "UGLIR Sema: shader entry has no valid concrete definition.");
                    return {};
                }
                requireCompleteInterfaceType(sema, entry->getReturnType(), entry->getLocation(), completedTypes);
                for (const auto *parameter : entry->parameters())
                {
                    requireCompleteInterfaceType(sema, parameter->getType(), parameter->getLocation(), completedTypes);
                }
            }
        }
        if (context.getDiagnostics().hasErrorOccurred())
        {
            reportClangError(context, {}, "UGLIR Sema: shader interface completion failed.");
            return {};
        }

        PreparedShaderTranslationUnit result;
        result.argumentContracts = prepareConstructorArgumentContracts(context, sema, roots, argumentContractsOnly);
        if (context.getDiagnostics().hasErrorOccurred())
        {
            reportClangError(context, {}, "UGLIR Sema: shader argument contract validation failed.");
            return {};
        }

        if (!UGLIR::verifyTranslationUnitForUGLIR(context, roots))
        {
            return {};
        }
        if (argumentContractsOnly)
        {
            return result;
        }
        auto lowering = UGLIR::lowerTranslationUnitToUGLIR(context, roots);
        if (!lowering.diagnostics.empty())
        {
            reportDiagnosticRecords(context, UGLIR::collectUGLIRLoweringDiagnosticRecords(lowering));
            return {};
        }
        if (lowering.modules.empty() && !roots.empty())
        {
            reportClangError(context, {}, "UGLIR lowering: no shader modules were produced by the UGLIR shader pipeline.");
            return {};
        }

        // A write in any entry of a shader class keeps its Args resource writable, so write
        // verdicts are collected across all modules of the class before any access is narrowed.
        // Candidate roots are collected first because stage-specific modules only tag the Args
        // resources their stage uses while writes can live in any sibling module.
        std::unordered_map<std::string, ArgsAccessVerdicts> argumentAccessVerdicts;
        for (const auto &module : lowering.modules)
        {
            if (!module.reflection.arguments.enabled)
            {
                continue;
            }
            auto &verdicts = argumentAccessVerdicts[module.reflection.shaderClassName];
            for (const auto &resource : module.reflection.resources)
            {
                if (resource.argumentType.empty())
                {
                    continue;
                }
                const auto segments = splitArgsResourcePath(resource.name);
                if (!segments.empty())
                {
                    verdicts.argumentRoots.insert(segments.front());
                }
                if (resource.accessMode == UGLIR::AccessMode::ReadWrite && resource.kind != UGLIR::ResourceKind::InputAttachment)
                {
                    verdicts.candidates.insert(resource.name);
                }
            }
        }
        for (const auto &module : lowering.modules)
        {
            if (module.reflection.arguments.enabled)
            {
                scanArgumentResourceWrites(module, argumentAccessVerdicts[module.reflection.shaderClassName]);
            }
        }

        BaseASTVisitor queries(&context, nullptr, nullptr);
        for (auto &module : lowering.modules)
        {
            PreparedShader shader;
            if (module.reflection.arguments.enabled)
            {
                std::string contractClassName;
                for (const auto &root : roots)
                {
                    if (UGLIR::makeUGLIRRecordSymbolName(*root.recordDecl) == module.reflection.shaderClassName)
                    {
                        contractClassName = queries.generateTypeCanonicalName(context.getRecordType(root.recordDecl));
                        break;
                    }
                }
                for (const auto &contract : result.argumentContracts)
                {
                    if (contract.className != contractClassName)
                    {
                        continue;
                    }
                    for (auto &resource : module.reflection.resources)
                    {
                        if (!UGLIR::isArgumentBackedResource(resource))
                        {
                            continue;
                        }
                        resource.visibleStages.clear();
                        for (uint32_t index = 0; index < contract.parameters.size(); ++index)
                        {
                            const auto &parameterName = contract.parameters[index].name;
                            if (resource.name != parameterName && !resource.name.starts_with(parameterName + ".") &&
                                !resource.name.starts_with(parameterName + "["))
                            {
                                continue;
                            }
                            for (const auto &entry : contract.entries)
                            {
                                if (std::find(entry.argumentIndices.begin(), entry.argumentIndices.end(), index) != entry.argumentIndices.end())
                                {
                                    resource.visibleStages.push_back(entry.entryKind == UGLIR::ShaderEntryKind::Compute ? UGLIR::ShaderStage::Compute :
                                        entry.entryKind == UGLIR::ShaderEntryKind::Vertex ? UGLIR::ShaderStage::Vertex : UGLIR::ShaderStage::Fragment);
                                }
                            }
                            break;
                        }
                    }
                    break;
                }
                applyNarrowedArgumentResources(module, argumentAccessVerdicts[module.reflection.shaderClassName]);
            }
            shader.module = std::move(module);
            result.shaders.push_back(std::move(shader));
        }
        return result;
    }

    const PreparedShader *findPreparedShader(const PreparedShaderTranslationUnit &shaders,
                                             const clang::CXXRecordDecl &shaderClassDecl,
                                             const std::string &entryName,
                                             const std::string &diagnosticPrefix,
                                             std::string &errorOut)
    {
        const std::string recordName = UGLIR::makeUGLIRRecordSymbolName(shaderClassDecl);
        const std::string qualifiedName = entryName == UGLC::CodeGen::mUGLComputeShaderFunctionName ? recordName : recordName + "." + entryName;
        const PreparedShader *match = nullptr;
        for (const auto &shader : shaders.shaders)
        {
            if (shader.module.name == qualifiedName)
            {
                if (match != nullptr)
                {
                    errorOut = diagnosticPrefix + "ambiguous prepared shader identity: " + qualifiedName;
                    return nullptr;
                }
                match = &shader;
            }
        }
        if (match == nullptr)
        {
            errorOut = diagnosticPrefix + "no lowered UGLIR module matched shader class \"" + qualifiedName + "\" entry \"" + entryName + "\".";
        }
        return match;
    }

    /** Writes the prepared IR text to the selected diagnostic sink. */
    bool storePreparedShaderDebugOutputs(const PreparedShaderTranslationUnit &shaders, IShaderDebugOutputSink &sink)
    {
        for (const auto &shader : shaders.shaders)
        {
            const auto &module = shader.module;
            const auto stem = UGLIR::makeUGLIRDebugArtifactStem(module.name);
            if (!sink.storeShaderDebugOutput("uglir/" + stem + ".uglir.txt", UGLIR::dumpModuleAsText(module)))
            {
                return false;
            }
        }
        return true;
    }
}
