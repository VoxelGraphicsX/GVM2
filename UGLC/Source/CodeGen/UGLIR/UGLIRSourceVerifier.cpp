#include "UGLIRSourceVerifier.hpp"
#include "UGLIRTypeSpelling.hpp"

#include <CodeGen/BaseASTVisitor.hpp>
#include <CodeGen/Diagnostics.hpp>
#include <CodeGen/UGLC.Constants.hpp>

#include <clang/AST/Attr.h>
#include <clang/AST/DeclCXX.h>
#include <clang/AST/DeclTemplate.h>
#include <clang/AST/ExprCXX.h>
#include <clang/AST/LambdaCapture.h>
#include <clang/AST/OperationKinds.h>
#include <clang/AST/RecursiveASTVisitor.h>
#include <clang/AST/StmtCXX.h>
#include <clang/AST/Type.h>
#include <clang/Basic/OperatorKinds.h>
#include <clang/Basic/SourceManager.h>

#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace UGLC::CodeGen::UGLIR
{
    namespace
    {
        enum class FunctionCycleState { Unvisited, Visiting, Visited };

        const clang::FunctionDecl *canonicalFn(const clang::FunctionDecl *fn)
        {
            return fn == nullptr ? nullptr : fn->getCanonicalDecl();
        }

        const clang::FunctionDecl *analyzableDef(const clang::FunctionDecl *fn)
        {
            const clang::FunctionDecl *def = nullptr;
            return (fn != nullptr && fn->hasBody(def)) ? def : nullptr;
        }

        template <size_t N>
        bool matchesAny(std::string_view value, const std::string_view (&names)[N])
        {
            for (const std::string_view candidate : names)
            {
                if (value == candidate)
                {
                    return true;
                }
            }
            return false;
        }

        bool isKnownUGLValueRecord(const clang::CXXRecordDecl *recordDecl)
        {
            if (recordDecl == nullptr)
            {
                return false;
            }
            static constexpr std::string_view kNames[] = {
                "UGL::half", "UGL::half2", "UGL::half3", "UGL::half4",
                "UGL::float2", "UGL::float3", "UGL::float4",
                "UGL::int2", "UGL::int3", "UGL::int4",
                "UGL::uint2", "UGL::uint3", "UGL::uint4",
                "UGL::bool2", "UGL::bool3", "UGL::bool4",
                "UGL::double2", "UGL::double3", "UGL::double4",
            };
            return matchesAny(TypeSpelling::recordDefinition(recordDecl)->getQualifiedNameAsString(), kNames);
        }

        bool isComplexSTLName(std::string_view name)
        {
            static constexpr std::string_view kNames[] = {
                "std::vector", "std::map", "std::unordered_map", "std::set",
                "std::deque", "std::list", "std::basic_string", "std::string", "std::function",
            };
            return matchesAny(name, kNames);
        }

        bool isCPUThreadName(std::string_view name)
        {
            static constexpr std::string_view kNames[] = {
                "std::thread", "std::jthread", "std::mutex", "std::condition_variable", "std::future", "std::async",
            };
            return matchesAny(name, kNames);
        }

        bool isHostResourceHandleName(std::string_view name)
        {
            static constexpr std::string_view kNames[] = {
                UGLC::CodeGen::mUGLHostBufferName, UGLC::CodeGen::mUGLHostBufferRangeName,
                UGLC::CodeGen::mUGLHostTextureName, UGLC::CodeGen::mUGLHostTextureViewName,
                UGLC::CodeGen::mUGLHostDeviceName, UGLC::CodeGen::mUGLHostQueueName,
            };
            return matchesAny(name, kNames);
        }

        bool isImmutableConstantType(const clang::QualType &type,
                                     std::unordered_set<const clang::CXXRecordDecl *> &activeRecords)
        {
            if (type.isNull() || type.isVolatileQualified())
            {
                return false;
            }
            const clang::QualType canonical = type.getCanonicalType();
            if (canonical.isVolatileQualified() || canonical->isPointerType() ||
                canonical->isReferenceType() || canonical->isMemberPointerType())
            {
                return false;
            }
            if (const auto *arrayType = llvm::dyn_cast<clang::ArrayType>(canonical.getTypePtr()))
            {
                return isImmutableConstantType(arrayType->getElementType(), activeRecords);
            }
            if (canonical->isIntegerType() || canonical->isFloatingType() || canonical->isEnumeralType() || canonical->isBooleanType())
            {
                return true;
            }
            const auto *record = TypeSpelling::recordDefinition(canonical->getAsCXXRecordDecl());
            if (record == nullptr)
            {
                return false;
            }
            if (isKnownUGLValueRecord(record))
            {
                return true;
            }
            if (!record->isCompleteDefinition() || !activeRecords.insert(record).second)
            {
                return false;
            }
            bool immutable = true;
            for (const clang::CXXBaseSpecifier &base : record->bases())
            {
                if (!isImmutableConstantType(base.getType(), activeRecords))
                {
                    immutable = false;
                    break;
                }
            }
            for (const clang::FieldDecl *field : record->fields())
            {
                if (!immutable || field->isMutable() || !isImmutableConstantType(field->getType(), activeRecords))
                {
                    immutable = false;
                    break;
                }
            }
            activeRecords.erase(record);
            return immutable;
        }

        bool isNarrowUGLConstantExpr(const clang::Expr *expr, clang::ASTContext &context)
        {
            if (expr == nullptr)
            {
                return false;
            }
            if (expr->isCXX11ConstantExpr(context))
            {
                return true;
            }
            const clang::Expr *cur = UGLC::CodeGen::stripTransparentExprWrappers(expr);
            while (cur != nullptr)
            {
                if (const auto *c = llvm::dyn_cast<clang::ConstantExpr>(cur)) { cur = UGLC::CodeGen::stripTransparentExprWrappers(c->getSubExpr()); continue; }
                if (const auto *d = llvm::dyn_cast<clang::CXXDefaultArgExpr>(cur)) { cur = UGLC::CodeGen::stripTransparentExprWrappers(d->getExpr()); continue; }
                if (const auto *d = llvm::dyn_cast<clang::CXXDefaultInitExpr>(cur)) { cur = UGLC::CodeGen::stripTransparentExprWrappers(d->getExpr()); continue; }
                break;
            }
            if (cur == nullptr)
            {
                return false;
            }
            if (cur != expr && cur->isCXX11ConstantExpr(context))
            {
                return true;
            }
            if (const auto *imp = llvm::dyn_cast<clang::ImplicitCastExpr>(cur))
            {
                const clang::Expr *sub = imp->getSubExpr();
                return imp->getCastKind() == clang::CK_NoOp && sub != nullptr &&
                       sub->getType().getUnqualifiedType() == cur->getType().getUnqualifiedType() &&
                       isKnownUGLValueRecord(sub->getType()->getAsCXXRecordDecl()) &&
                       isNarrowUGLConstantExpr(sub, context);
            }
            if (const auto *cast = llvm::dyn_cast<clang::CXXFunctionalCastExpr>(cur))
            {
                return cast->getCastKind() == clang::CK_ConstructorConversion &&
                       isKnownUGLValueRecord(cast->getType()->getAsCXXRecordDecl()) &&
                       isNarrowUGLConstantExpr(cast->getSubExpr(), context);
            }
            if (const auto *list = llvm::dyn_cast<clang::InitListExpr>(cur))
            {
                for (const clang::Expr *init : list->inits())
                {
                    if (!isNarrowUGLConstantExpr(init, context)) { return false; }
                }
                return list->getArrayFiller() == nullptr || isNarrowUGLConstantExpr(list->getArrayFiller(), context);
            }
            if (llvm::isa<clang::ImplicitValueInitExpr>(cur))
            {
                std::unordered_set<const clang::CXXRecordDecl *> active;
                return isImmutableConstantType(cur->getType(), active);
            }
            if (const auto *ctor = llvm::dyn_cast<clang::CXXConstructExpr>(cur))
            {
                if (ctor->getConstructor() == nullptr || !isKnownUGLValueRecord(ctor->getConstructor()->getParent()))
                {
                    return false;
                }
                for (const clang::Expr *arg : ctor->arguments())
                {
                    if (!isNarrowUGLConstantExpr(arg, context)) { return false; }
                }
                return true;
            }
            return false;
        }

        bool hasConstStorageQualifier(const clang::QualType &type)
        {
            if (type.isNull()) { return false; }
            if (type.isConstQualified()) { return true; }
            if (const auto *arr = llvm::dyn_cast<clang::ArrayType>(type.getCanonicalType().getTypePtr()))
            {
                return hasConstStorageQualifier(arr->getElementType());
            }
            return false;
        }

        bool isSafeConstantVarDecl(const clang::VarDecl *varDecl, clang::ASTContext &context)
        {
            if (varDecl == nullptr || varDecl->getType().isVolatileQualified() ||
                (!varDecl->isConstexpr() && !hasConstStorageQualifier(varDecl->getType())))
            {
                return false;
            }
            std::unordered_set<const clang::CXXRecordDecl *> active;
            if (!isImmutableConstantType(varDecl->getType(), active))
            {
                return false;
            }
            const clang::Expr *init = varDecl->getAnyInitializer();
            return init != nullptr && isNarrowUGLConstantExpr(init, context);
        }

        class UGLIRSourceVerifier;
        void verifyFunctionBody(UGLIRSourceVerifier &owner, const clang::FunctionDecl *definition);

        /** Validates shader-reachable C++ against UGLIR source restrictions and reports diagnostics directly to Clang. */
        class UGLIRSourceVerifier
        {
        public:
            explicit UGLIRSourceVerifier(clang::ASTContext &context)
                : mContext(context)
                , mSourceManager(context.getSourceManager())
            {
            }

            bool run(llvm::ArrayRef<ShaderClassRoot> roots)
            {
                for (const ShaderClassRoot &root : roots)
                {
                    validateShaderClassRoot(root);
                }
                for (size_t i = 0; i < mReachableQueue.size(); ++i)
                {
                    const clang::FunctionDecl *key = canonicalFn(mReachableQueue[i]);
                    if (key != nullptr && mAnalyzedFunctions.insert(key).second)
                    {
                        analyzeReachableFunction(mReachableQueue[i]);
                    }
                }
                diagnoseRecursion();
                return !mFailed;
            }

            void report(clang::SourceLocation location, const std::string &feature, const std::string &detail)
            {
                mFailed = true;
                std::string msg = "UGLIR verifier: " + feature + " is not supported in shader-reachable code";
                if (!detail.empty())
                {
                    msg += ". " + detail;
                }
                reportClangError(mContext, location, msg);
            }

            void diagnoseReservedIdentifier(const clang::NamedDecl *decl, const char *role)
            {
                if (!isUserAuthoredDecl(decl)) { return; }
                const std::string name = decl->getNameAsString();
                if (name == "vertex")
                {
                    report(decl->getLocation(), "reserved identifier",
                           "UGL DSL reserves variable identifier \"vertex\" for shader stage names. Rename " + std::string(role) + " \"vertex\".");
                }
            }

            void inspectShaderVisibleType(const clang::QualType &type, clang::SourceLocation loc, const std::string &ctx)
            {
                std::unordered_set<const clang::Type *> visited;
                inspectTypeRecursive(type, loc, ctx, true, visited);
            }

            void inspectExpressionType(const clang::QualType &type, clang::SourceLocation loc, const std::string &ctx)
            {
                std::unordered_set<const clang::Type *> visited;
                inspectTypeRecursive(type, loc, ctx, false, visited);
            }

            void inspectShaderVisibleParameterType(const clang::ParmVarDecl *param, const std::string &ctx)
            {
                if (param == nullptr) { return; }
                if (param->getType()->isReferenceType())
                {
                    for (const auto *attr : param->specific_attrs<clang::AnnotateAttr>())
                    {
                        if (attr->getAnnotation() == "OUT" || attr->getAnnotation() == "INOUT")
                        {
                            inspectShaderVisibleType(param->getType()->getPointeeType(), param->getLocation(), ctx);
                            return;
                        }
                    }
                }
                clang::QualType orig = param->getOriginalType();
                if (!orig.isNull())
                {
                    if (const auto *decayed = orig->getAs<clang::DecayedType>()) { orig = decayed->getOriginalType(); }
                    if (const auto *arr = mContext.getAsArrayType(orig.getNonReferenceType());
                        arr != nullptr && llvm::isa<clang::ConstantArrayType>(arr))
                    {
                        inspectShaderVisibleType(orig, param->getLocation(), ctx);
                        return;
                    }
                }
                inspectShaderVisibleType(param->getType(), param->getLocation(), ctx);
            }

            bool isLambdaClosureType(const clang::QualType &type) const
            {
                if (type.isNull()) { return false; }
                const auto *record = TypeSpelling::recordDefinition(type.getNonReferenceType()->getAsCXXRecordDecl());
                return record != nullptr && record->isLambda();
            }

            void recordReachableCall(const clang::FunctionDecl *caller, const clang::FunctionDecl *callee)
            {
                const clang::FunctionDecl *callerKey = canonicalFn(caller);
                const clang::FunctionDecl *calleeDef = analyzableDef(callee);
                if (isUserAuthoredDecl(callee) && calleeDef == nullptr)
                {
                    inspectShaderVisibleType(callee->getReturnType(), callee->getLocation(), "return type of \"" + callee->getNameAsString() + "\"");
                    for (const auto *param : callee->parameters())
                    {
                        inspectShaderVisibleParameterType(param, "parameter \"" + param->getNameAsString() + "\"");
                    }
                }
                if (callerKey == nullptr || calleeDef == nullptr || !isUserAuthoredDecl(calleeDef)) { return; }
                mCallGraph[callerKey].push_back(canonicalFn(calleeDef));
                enqueueReachable(calleeDef);
            }

            void inspectCallTarget(const clang::CallExpr *expr, const clang::FunctionDecl *callee)
            {
                if (expr == nullptr || callee == nullptr) { return; }
                const std::string qname = TypeSpelling::normalizeStdName(callee->getQualifiedNameAsString());
                const clang::OverloadedOperatorKind op = callee->getOverloadedOperator();
                if (op == clang::OO_New || op == clang::OO_Array_New || op == clang::OO_Delete || op == clang::OO_Array_Delete)
                {
                    report(expr->getBeginLoc(), "new/delete", "explicit operator new/delete calls are not supported.");
                }
                if (isCPUThreadName(qname) || qname.starts_with("pthread_") || qname.starts_with("::pthread_"))
                {
                    report(expr->getBeginLoc(), "thread", "CPU thread primitive call \"" + qname + "\" is not supported.");
                }
                if (isComplexSTLName(qname))
                {
                    report(expr->getBeginLoc(), "complex STL container", "call target \"" + qname + "\" belongs to a banned STL facility.");
                }
                if (const auto *method = llvm::dyn_cast<clang::CXXMethodDecl>(callee);
                    method != nullptr && method->isVirtual() && isUserAuthoredDecl(method))
                {
                    report(expr->getBeginLoc(), "virtual dispatch", "virtual method \"" + method->getQualifiedNameAsString() + "\" is shader-reachable.");
                }
            }

            bool isUserAuthoredDecl(const clang::Decl *decl) const
            {
                return TypeSpelling::isUserAuthoredDecl(mSourceManager, decl);
            }

        private:
            bool isPermittedEntryName(ShaderClassKind kind, std::string_view name) const
            {
                if (kind == ShaderClassKind::Compute) { return name == UGLC::CodeGen::mUGLComputeShaderFunctionName; }
                if (kind == ShaderClassKind::Render) { return name == UGLC::CodeGen::mUGLVertexShaderFunctionName || name == UGLC::CodeGen::mUGLFragmentShaderFunctionName; }
                return name == UGLC::CodeGen::mUGLPixelShaderFunctionName;
            }

            void enqueueReachable(const clang::FunctionDecl *fn)
            {
                const clang::FunctionDecl *def = analyzableDef(fn);
                const clang::FunctionDecl *key = canonicalFn(def);
                if (def != nullptr && key != nullptr && mQueuedFunctions.insert(key).second)
                {
                    mReachableQueue.push_back(def);
                }
            }

            void validateShaderClassRoot(const ShaderClassRoot &root)
            {
                const clang::CXXRecordDecl *record = TypeSpelling::recordDefinition(root.recordDecl);
                if (record == nullptr) { return; }
                for (const clang::FieldDecl *field : record->fields())
                {
                    inspectShaderVisibleType(field->getType(), field->getLocation(), "shader class field \"" + field->getNameAsString() + "\"");
                }
                for (const clang::CXXMethodDecl *method : record->methods())
                {
                    if (method == nullptr || method->isImplicit() ||
                        method->getNameAsString() == UGLC::CodeGen::mUGLCTORFunctionName ||
                        llvm::isa<clang::CXXConstructorDecl, clang::CXXDestructorDecl>(method))
                    {
                        continue;
                    }
                    const std::string name = method->getNameAsString();
                    if (isPermittedEntryName(root.kind, name))
                    {
                        enqueueReachable(method);
                    }
                    else if (method->hasBody())
                    {
                        report(method->getLocation(), "stage interface",
                               "shader class \"" + record->getNameAsString() + "\" exposes unsupported method \"" + name + "\".");
                    }
                }
            }

            void analyzeReachableFunction(const clang::FunctionDecl *fn)
            {
                const clang::FunctionDecl *def = analyzableDef(fn);
                if (def == nullptr) { return; }
                inspectShaderVisibleType(def->getReturnType(), def->getLocation(), "return type of \"" + def->getNameAsString() + "\"");
                for (const clang::ParmVarDecl *param : def->parameters())
                {
                    diagnoseReservedIdentifier(param, "parameter");
                    inspectShaderVisibleParameterType(param, "parameter \"" + param->getNameAsString() + "\"");
                }
                if (const auto *method = llvm::dyn_cast<clang::CXXMethodDecl>(def);
                    method != nullptr && method->isVirtual() && isUserAuthoredDecl(method))
                {
                    report(method->getLocation(), "virtual dispatch", "virtual method \"" + method->getQualifiedNameAsString() + "\" is shader-reachable.");
                }
                if (def->getBody() != nullptr)
                {
                    verifyFunctionBody(*this, def);
                }
            }

            void inspectTypeRecursive(const clang::QualType &type, clang::SourceLocation loc, const std::string &ctx,
                                      bool reportPointers, std::unordered_set<const clang::Type *> &visited)
            {
                if (type.isNull()) { return; }
                const clang::QualType canonical = type.getCanonicalType();
                const clang::Type *ptr = canonical.getTypePtrOrNull();
                if (ptr == nullptr || !visited.insert(ptr).second) { return; }
                if (reportPointers)
                {
                    const char *banned = ptr->isReferenceType() ? "reference"
                                       : ptr->isFunctionPointerType() ? "function pointer"
                                       : ptr->isMemberPointerType() ? "member pointer"
                                       : ptr->isBlockPointerType() ? "block pointer"
                                       : ptr->isPointerType() ? "raw pointer" : nullptr;
                    if (banned != nullptr)
                    {
                        const char *suffix = ptr->isReferenceType() ? "\"; only OUT and INOUT parameters may use references." : "\".";
                        report(loc, banned, ctx + " has " + banned + " type \"" + canonical.getAsString() + suffix);
                        return;
                    }
                }
                if (const clang::ArrayType *arr = mContext.getAsArrayType(canonical))
                {
                    inspectTypeRecursive(arr->getElementType(), loc, ctx, reportPointers, visited);
                    return;
                }
                const clang::CXXRecordDecl *record = TypeSpelling::recordDefinition(canonical->getAsCXXRecordDecl());
                if (record == nullptr) { return; }
                const std::string qname = TypeSpelling::normalizeStdName(record->getQualifiedNameAsString());
                if (isComplexSTLName(qname)) { report(loc, "complex STL container", ctx + " uses banned type \"" + qname + "\"."); }
                if (isCPUThreadName(qname)) { report(loc, "thread", ctx + " uses CPU thread primitive \"" + qname + "\"."); }
                if (isHostResourceHandleName(qname)) { report(loc, "host resource handle", ctx + " uses host-only resource handle \"" + qname + "\"."); }
                if (const auto *spec = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(record))
                {
                    for (const clang::TemplateArgument &arg : spec->getTemplateArgs().asArray())
                    {
                        if (arg.getKind() == clang::TemplateArgument::Type) { inspectTypeRecursive(arg.getAsType(), loc, ctx, reportPointers, visited); }
                    }
                }
                if (isUserAuthoredDecl(record))
                {
                    if (record->isUnion()) { report(loc, "union type", ctx + " uses union \"" + qname + "\", which is not supported by shader lowering."); }
                    if (const auto *dtor = record->getDestructor(); dtor != nullptr && !dtor->isTrivial())
                    {
                        report(loc, "non-trivial destructor", ctx + " requires cleanup that is not supported by shader lowering.");
                    }
                    for (const clang::CXXBaseSpecifier &base : record->bases())
                    {
                        const clang::CXXRecordDecl *baseRec = base.getType()->getAsCXXRecordDecl();
                        if (baseRec != nullptr && baseRec->hasDefinition() && !baseRec->isEmpty())
                        {
                            inspectTypeRecursive(base.getType(), loc, ctx + " base \"" + baseRec->getQualifiedNameAsString() + "\"", true, visited);
                        }
                    }
                    for (const clang::FieldDecl *field : record->fields())
                    {
                        diagnoseReservedIdentifier(field, "field");
                        inspectTypeRecursive(field->getType(), field->getLocation().isValid() ? field->getLocation() : loc,
                                             ctx + " field \"" + field->getNameAsString() + "\"", true, visited);
                    }
                }
            }

            void diagnoseRecursion()
            {
                std::unordered_map<const clang::FunctionDecl *, FunctionCycleState> states;
                for (const clang::FunctionDecl *def : mReachableQueue)
                {
                    const clang::FunctionDecl *key = canonicalFn(def);
                    if (key != nullptr && states[key] == FunctionCycleState::Unvisited)
                    {
                        (void)diagnoseRecursionFrom(key, states);
                    }
                }
            }

            bool diagnoseRecursionFrom(const clang::FunctionDecl *fn, std::unordered_map<const clang::FunctionDecl *, FunctionCycleState> &states)
            {
                states[fn] = FunctionCycleState::Visiting;
                bool found = false;
                if (const auto it = mCallGraph.find(fn); it != mCallGraph.end())
                {
                    for (const clang::FunctionDecl *callee : it->second)
                    {
                        if (states[callee] == FunctionCycleState::Visiting)
                        {
                            report(callee->getLocation(), "recursion", "recursive call graph reaches function \"" + callee->getNameAsString() + "\".");
                            found = true;
                            break;
                        }
                        if (states[callee] == FunctionCycleState::Unvisited && diagnoseRecursionFrom(callee, states))
                        {
                            found = true;
                            break;
                        }
                    }
                }
                states[fn] = FunctionCycleState::Visited;
                return found;
            }

            clang::ASTContext &mContext;
            clang::SourceManager &mSourceManager;
            bool mFailed = false;
            std::vector<const clang::FunctionDecl *> mReachableQueue;
            std::unordered_set<const clang::FunctionDecl *> mQueuedFunctions;
            std::unordered_set<const clang::FunctionDecl *> mAnalyzedFunctions;
            std::unordered_map<const clang::FunctionDecl *, std::vector<const clang::FunctionDecl *>> mCallGraph;
        };

        /** Visits one shader-reachable function body and reports forbidden source constructs. */
        class UGLIRFunctionBodyVerifier : public clang::RecursiveASTVisitor<UGLIRFunctionBodyVerifier>
        {
        public:
            UGLIRFunctionBodyVerifier(UGLIRSourceVerifier &owner, const clang::FunctionDecl *fn) : mOwner(owner), mFn(fn) {}

            bool TraverseIfStmt(clang::IfStmt *stmt)
            {
                if (!stmt->isConstexpr())
                {
                    return clang::RecursiveASTVisitor<UGLIRFunctionBodyVerifier>::TraverseIfStmt(stmt);
                }
                const auto selected = stmt->getNondiscardedCase(mFn->getASTContext());
                if (!selected.has_value())
                {
                    mOwner.report(stmt->getBeginLoc(), "dependent if constexpr", "shader semantic preparation did not select a branch.");
                    return true;
                }
                return TraverseStmt(stmt->getInit()) && TraverseStmt(stmt->getConditionVariableDeclStmt()) &&
                       TraverseStmt(stmt->getCond()) && TraverseStmt(*selected);
            }

            bool VisitVarDecl(const clang::VarDecl *decl)
            {
                if (decl == nullptr || decl->isImplicit()) { return true; }
                mOwner.diagnoseReservedIdentifier(decl, "local variable");
                if (decl->isStaticLocal() && !isSafeConstantVarDecl(decl, mFn->getASTContext()))
                {
                    mOwner.report(decl->getLocation(), "static storage", "shader-reachable static locals must have immutable compile-time constant initialization.");
                }
                if (mOwner.isLambdaClosureType(decl->getType()) &&
                    llvm::dyn_cast_or_null<clang::LambdaExpr>(UGLC::CodeGen::stripTransparentExprWrappers(decl->getInit())) == nullptr)
                {
                    mOwner.report(decl->getLocation(), "escaping lambda", "lambda closures may only be stored in their defining local variable.");
                }
                if (const auto *param = llvm::dyn_cast<clang::ParmVarDecl>(decl))
                {
                    mOwner.inspectShaderVisibleParameterType(param, "parameter \"" + decl->getNameAsString() + "\"");
                }
                else
                {
                    mOwner.inspectShaderVisibleType(decl->getType(), decl->getLocation(), "local variable \"" + decl->getNameAsString() + "\"");
                }
                return true;
            }

            bool VisitTypedefNameDecl(const clang::TypedefNameDecl *decl)
            {
                if (decl != nullptr && !decl->isImplicit())
                {
                    mOwner.inspectShaderVisibleType(decl->getUnderlyingType(), decl->getLocation(), "type alias \"" + decl->getNameAsString() + "\"");
                }
                return true;
            }

            bool VisitExplicitCastExpr(const clang::ExplicitCastExpr *expr)
            {
                if (expr != nullptr) { mOwner.inspectShaderVisibleType(expr->getTypeAsWritten(), expr->getBeginLoc(), "cast type"); }
                return true;
            }

            bool VisitDeclRefExpr(const clang::DeclRefExpr *expr)
            {
                if (expr != nullptr) { checkGlobal(llvm::dyn_cast_or_null<clang::VarDecl>(expr->getDecl()), expr->getBeginLoc(), "global variables"); }
                return true;
            }

            bool VisitMemberExpr(const clang::MemberExpr *expr)
            {
                if (expr != nullptr) { checkGlobal(llvm::dyn_cast_or_null<clang::VarDecl>(expr->getMemberDecl()), expr->getBeginLoc(), "static data members"); }
                return true;
            }

            bool VisitLambdaExpr(const clang::LambdaExpr *expr)
            {
                if (expr == nullptr) { return true; }
                if (expr->isGenericLambda()) { mOwner.report(expr->getBeginLoc(), "generic lambda", "generic lambdas are not supported by Phase 7 UGLIR lowering."); }
                for (const clang::LambdaCapture &cap : expr->captures())
                {
                    if (cap.getCaptureKind() == clang::LCK_ByRef) { mOwner.report(cap.getLocation(), "lambda reference capture", "lambda captures must be by value or capture this explicitly."); }
                    if (cap.capturesVLAType()) { mOwner.report(cap.getLocation(), "lambda capture", "variable-length-array captures are not supported."); }
                    if (cap.capturesVariable() && cap.getCapturedVar() != nullptr)
                    {
                        mOwner.inspectShaderVisibleType(cap.getCapturedVar()->getType(), cap.getLocation(), "lambda capture \"" + cap.getCapturedVar()->getNameAsString() + "\"");
                    }
                }
                return true;
            }

            bool VisitReturnStmt(const clang::ReturnStmt *stmt)
            {
                if (stmt != nullptr && stmt->getRetValue() != nullptr && mOwner.isLambdaClosureType(stmt->getRetValue()->getType()))
                {
                    mOwner.report(stmt->getReturnLoc(), "escaping lambda", "returning a lambda closure is not supported.");
                }
                return true;
            }

            bool VisitCXXThrowExpr(const clang::CXXThrowExpr *e) { return reject(e ? e->getThrowLoc() : clang::SourceLocation(), "exception", "throw expressions are not supported."); }
            bool VisitCXXTryStmt(const clang::CXXTryStmt *s) { return rejectStmt(s, "exception", "try/catch statements are not supported."); }
            bool VisitCXXTypeidExpr(const clang::CXXTypeidExpr *e) { return rejectStmt(e, "RTTI", "typeid is not supported."); }
            bool VisitCXXDynamicCastExpr(const clang::CXXDynamicCastExpr *e) { return rejectStmt(e, "RTTI", "dynamic_cast is not supported."); }
            bool VisitCXXNewExpr(const clang::CXXNewExpr *e) { return rejectStmt(e, "new/delete", "dynamic allocation is not supported."); }
            bool VisitCXXDeleteExpr(const clang::CXXDeleteExpr *e) { return rejectStmt(e, "new/delete", "dynamic deallocation is not supported."); }
            bool VisitCoroutineBodyStmt(const clang::CoroutineBodyStmt *s) { return rejectStmt(s, "coroutine", "coroutine bodies are not supported."); }
            bool VisitCoawaitExpr(const clang::CoawaitExpr *e) { return rejectStmt(e, "coroutine", "co_await is not supported."); }
            bool VisitCoyieldExpr(const clang::CoyieldExpr *e) { return rejectStmt(e, "coroutine", "co_yield is not supported."); }
            bool VisitCoreturnStmt(const clang::CoreturnStmt *s) { return rejectStmt(s, "coroutine", "co_return is not supported."); }
            bool VisitCXXNullPtrLiteralExpr(const clang::CXXNullPtrLiteralExpr *e) { return rejectStmt(e, "nullptr", "nullptr pointer flow is not supported."); }

            bool VisitUnaryOperator(const clang::UnaryOperator *expr)
            {
                if (expr != nullptr && expr->getOpcode() == clang::UO_AddrOf)
                {
                    mOwner.report(expr->getOperatorLoc(), "address-of", "taking an address with '&' is not supported.");
                }
                return true;
            }

            bool VisitCXXOperatorCallExpr(const clang::CXXOperatorCallExpr *expr)
            {
                if (expr == nullptr) { return true; }
                const clang::OverloadedOperatorKind op = expr->getOperator();
                if (op == clang::OO_Amp && expr->getNumArgs() == 1) { mOwner.report(expr->getOperatorLoc(), "address-of", "overloaded operator& is not supported."); }
                if (op == clang::OO_New || op == clang::OO_Array_New || op == clang::OO_Delete || op == clang::OO_Array_Delete)
                {
                    mOwner.report(expr->getOperatorLoc(), "new/delete", "explicit allocation operators are not supported.");
                }
                return true;
            }

            bool VisitCallExpr(const clang::CallExpr *expr)
            {
                if (expr == nullptr) { return true; }
                const clang::FunctionDecl *callee = expr->getDirectCallee();
                mOwner.inspectCallTarget(expr, callee);
                mOwner.recordReachableCall(mFn, callee);
                mOwner.inspectExpressionType(expr->getType(), expr->getBeginLoc(), "call expression");
                const auto *method = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(callee);
                if (method == nullptr || method->getParent() == nullptr || !method->getParent()->isLambda())
                {
                    for (const clang::Expr *arg : expr->arguments())
                    {
                        if (arg != nullptr && mOwner.isLambdaClosureType(arg->getType()))
                        {
                            mOwner.report(arg->getBeginLoc(), "escaping lambda", "passing a lambda closure to another function is not supported.");
                        }
                    }
                }
                return true;
            }

            bool VisitCXXConstructExpr(const clang::CXXConstructExpr *expr)
            {
                if (expr != nullptr)
                {
                    mOwner.inspectExpressionType(expr->getType(), expr->getBeginLoc(), "constructed temporary");
                    mOwner.recordReachableCall(mFn, expr->getConstructor());
                }
                return true;
            }

        private:
            bool reject(clang::SourceLocation loc, const char *feature, const char *detail)
            {
                mOwner.report(loc, feature, detail);
                return true;
            }

            bool rejectStmt(const clang::Stmt *stmt, const char *feature, const char *detail)
            {
                return reject(stmt ? stmt->getBeginLoc() : clang::SourceLocation(), feature, detail);
            }

            void checkGlobal(const clang::VarDecl *var, clang::SourceLocation loc, const char *kind)
            {
                if (var == nullptr || !var->hasGlobalStorage() || var->isStaticLocal()) { return; }
                if (!isSafeConstantVarDecl(var, mFn->getASTContext()))
                {
                    mOwner.report(loc, "global/static storage", std::string("shader-reachable ") + kind + " must be immutable compile-time constants.");
                }
                mOwner.diagnoseReservedIdentifier(var, "global variable");
            }

            UGLIRSourceVerifier &mOwner;
            const clang::FunctionDecl *mFn = nullptr;
        };

        void verifyFunctionBody(UGLIRSourceVerifier &owner, const clang::FunctionDecl *definition)
        {
            UGLIRFunctionBodyVerifier visitor(owner, definition);
            if (const auto *ctor = llvm::dyn_cast<clang::CXXConstructorDecl>(definition))
            {
                for (const auto *init : ctor->inits()) { visitor.TraverseStmt(init->getInit()); }
            }
            visitor.TraverseStmt(const_cast<clang::Stmt *>(definition->getBody()));
        }
    } // namespace

    bool isSafeConstantVarDeclForUGLIR(const clang::VarDecl *varDecl, clang::ASTContext &context)
    {
        return isSafeConstantVarDecl(varDecl, context);
    }

    bool verifyTranslationUnitForUGLIR(clang::ASTContext &context, llvm::ArrayRef<ShaderClassRoot> roots)
    {
        return UGLIRSourceVerifier(context).run(roots);
    }
} // namespace UGLC::CodeGen::UGLIR
