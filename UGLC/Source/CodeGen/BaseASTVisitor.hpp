#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "Diagnostics.hpp"
#include "BaseShaderBinding.hpp"
#include "ShaderBindGroupInfo.hpp"
#include "CPP/CPPFunctionConvertor.hpp"
#include "CPP/CPPTypeConvertor.hpp"
#include "SpaceManager.hpp"
#include "clang/Rewrite/Core/Rewriter.h"
#include <clang/AST/ASTConsumer.h>
#include <clang/AST/RecursiveASTVisitor.h>
#include <clang/AST/TemplateBase.h>
#include <clang/Frontend/CompilerInstance.h>

namespace clang
{
    class ClassTemplateSpecializationDecl;
    class DeclRefExpr;
    class ValueDecl;
} // namespace clang

namespace UGLC::CodeGen
{
    /** Describes how DSL entry-point and factory methods are selected from C++ overload sets. */
    struct MethodLookupOptions
    {
        std::optional<unsigned> parameterCount;
        std::optional<bool> constQualified;
        bool requireBody = false;
        std::vector<std::string> requiredMethodAttributes;
        std::vector<std::string> requiredParameterAttributes;
        std::vector<std::string> preferredParameterAttributes;
        std::optional<std::string> preferredFirstParamTypeName;
    };

    std::string stringJoin(const std::vector<std::string> &sources, const std::string &splitStr);
    /** Unwraps transparent Clang expression wrappers such as casts, cleanups, temporaries, and ConstantExpr. */
    const clang::Expr *stripTransparentExprWrappers(const clang::Expr *expr);
    /** Converts a concrete template spelling into a stable identifier-safe specialization suffix. */
    std::string sanitizeTemplateSpecializationComponent(const std::string &input);

    class BaseASTVisitor
    {
        /** Stores the active concrete template specialization used while erasing a DSL template body. */
        struct TemplateSubstitutionContext
        {
            const clang::ClassTemplateSpecializationDecl *specializationDecl = nullptr;
        };
        CPP::CPPTypeConvertor *mDefaultTypeConvertor = nullptr;
        CPP::CPPFunctionConvertor *mDefaultFunctionConvertor = nullptr;
        mutable bool mHasError = false;
        std::vector<TemplateSubstitutionContext> mTemplateSubstitutionStack;

        /** Internal statement dispatch called by TranslateStmt. */
        std::string translateStatementImpl(const clang::Stmt *stmt);
        /** Internal expression dispatch called by TranslateExpr. */
        std::string translateExpressionImpl(const clang::Expr *expr);
        /** Translates a nested name qualifier such as `Namespace::Type::`. */
        std::string translateNestedNameSpecifier(const clang::NestedNameSpecifier *specifier,
                                                 const CPP::CPPTypeConvertor *typeConvertor = nullptr);
        /** Finds a template parameter binding in the active substitution stack by declaration or source name. */
        std::optional<clang::TemplateArgument> findTemplateSubstitutionArgumentByName(const std::string &parameterName, bool nonTypeOnly = false) const;

    public:
        explicit BaseASTVisitor(clang::ASTContext *Context, CPP::CPPTypeConvertor *defaultTypeConvertor, CPP::CPPFunctionConvertor *defaultFunctionConvertor);

        std::string TranslateStmt(const clang::Stmt *S);
        std::string TranslateExpr(const clang::Expr *E);
        const CPP::CPPTypeConvertor *getDefaultTypeConvertor() const { return mDefaultTypeConvertor; }

        clang::ASTContext *Context;
        SpaceManager mSpaceManager;

        std::string enterScope();
        std::string quitScope();
        std::string endClass();

        std::string EOS() const;
        std::string NewLine(int count = 1) const;
        /** Returns true once any codegen or Clang diagnostic error has been reported. */
        bool hasError() const;
        /** Reports a single error directly to Clang's DiagnosticsEngine without throwing. */
        void reportError(clang::SourceLocation location, std::string_view message) const;
        /** Reports a single error at a declaration location directly to Clang's DiagnosticsEngine. */
        void reportError(const clang::Decl *decl, std::string_view message) const;
        /** Reports a single error at a statement location directly to Clang's DiagnosticsEngine. */
        void reportError(const clang::Stmt *stmt, std::string_view message) const;
        /** Reports a batch of structured diagnostics directly to Clang's DiagnosticsEngine. */
        void reportError(const std::vector<DiagnosticRecord> &records) const;
        const clang::CXXThisExpr *tryGetCXXThisExpr(const clang::Expr *expr) const;
        bool isUserWrittenThisExpr(const clang::CXXThisExpr *expr) const;

        bool isFromExcludedFile(clang::SourceLocation loc) const;
        bool isImplicitNode(const clang::Expr *E) const;
        bool isTopLevel(const clang::Decl *D) const;
        bool checkAttibuteByName(const clang::Decl *D, std::string_view name) const;

        bool checkDerivedClassByName(const clang::CXXRecordDecl *decl, std::string_view name) const;
        bool checkTypeCanonicalName(const clang::QualType &qt, std::string_view name) const;
        /** Pushes a concrete class template specialization used to erase dependent template names during codegen. */
        void pushTemplateSubstitutionContext(const clang::ClassTemplateSpecializationDecl *specializationDecl);
        /** Pops the most recent concrete template specialization context. */
        void popTemplateSubstitutionContext();
        /** Returns the current concrete template specialization context, or null when no template is being erased. */
        const clang::ClassTemplateSpecializationDecl *getCurrentTemplateSubstitutionContext() const;
        /** Resolves a template type parameter or dependent nested type through the active substitution context. */
        std::optional<clang::QualType> tryResolveTemplateSubstitutionType(const clang::QualType &type) const;
        /** Finds the concrete template argument bound to a template parameter in the active substitution context. */
        std::optional<clang::TemplateArgument> findTemplateSubstitutionArgument(const clang::NamedDecl *parameterDecl) const;
        /** Resolves a non-type template parameter reference through the active substitution context. */
        std::optional<std::string> tryResolveTemplateSubstitutionValue(const clang::ValueDecl *decl) const;
        /** Translates a DeclRefExpr that names a substituted non-type template parameter in the active shader specialization. */
        std::optional<std::string> tryTranslateTemplateSubstitutedDeclRefExpr(const clang::DeclRefExpr *expr) const;
        /** Resolves a non-type template parameter by source name through the active substitution context. */
        std::optional<std::string> tryResolveTemplateSubstitutionValueByName(const std::string &parameterName) const;
        /** Evaluates a boolean expression after replacing supported non-type template parameters. */
        std::optional<bool> tryEvaluateTemplateSubstitutionBooleanCondition(const clang::Expr *expr) const;
        bool checkFunctionName(const clang::FunctionDecl *decl, std::string_view name) const;
        bool shouldEmitNestedRecordDefinition(const clang::CXXRecordDecl *parentDecl, const clang::CXXRecordDecl *nestedDecl) const;
        /** Returns true when the type is `UGL::BindGroup<T>` and can be used as a shader handle. */
        bool isBindGroupHandleType(const clang::QualType &qt) const;
        /** Returns true when the type is `UGL::RenderSet<T>` and can be used as a shader handle. */
        bool isRenderSetHandleType(const clang::QualType &qt) const;
        /** Returns true when the type is a direct shader resource handle such as a buffer, texture, or sampler. */
        bool isShaderResourceHandleType(const clang::QualType &qt) const;
        /** Returns true when a record should be treated as shader-only resource-handle behavior. */
        bool recordUsesShaderResourceHandles(const clang::CXXRecordDecl *decl) const;
        bool isShaderResourceOrBindingType(const clang::QualType &qt) const;

        std::vector<clang::TemplateArgument> getTemplateArgumentsFromType(const clang::QualType &qt) const;
        std::optional<int64_t> getIntValueFromTemplateArgument(const clang::TemplateArgument &arg, clang::SourceLocation fallbackLocation = {}) const;

        std::vector<clang::FieldDecl *> getAllFieldFromRecord(const clang::CXXRecordDecl *decl) const;
        const clang::ParmVarDecl *getParamFromFunctionWithAttribute(const clang::FunctionDecl *decl, std::string_view name) const;
        const clang::ParmVarDecl *getParamFromFunctionByName(const clang::FunctionDecl *decl, std::string_view name) const;
        std::string getUGLAttributeVertexInputNameByIndex(int index) const;
        bool isExactIndexedAttribute(std::string_view rawAttribute, std::string_view attributeName) const;
        int getIndexedAttributeNumber(std::string_view rawAttribute, std::string_view attributeName) const;
        std::optional<clang::QualType> resolveRecordNestedTrueType(const clang::QualType &qt) const;
        std::vector<BaseShaderResourceBinding> resolveBaseShaderResourceBindings(const clang::CXXRecordDecl *bindGroupDecl, const clang::FunctionDecl *createFunc = nullptr);

        std::string getClassCanonicalName(const clang::CXXRecordDecl *decl, const CPP::CPPTypeConvertor *typeConvertor = nullptr) const;
        clang::QualType getUnqualifiedType(const clang::QualType &qt) const;
        clang::CXXMethodDecl *getMethodFromClass(const clang::CXXRecordDecl *decl, std::string_view name) const;
        clang::CXXMethodDecl *getMethodFromClass(const clang::CXXRecordDecl *decl, std::string_view name, const MethodLookupOptions &options) const;
        MethodLookupOptions makeCreateMethodLookupOptions() const;
        MethodLookupOptions makeVertexShaderMethodLookupOptions() const;
        MethodLookupOptions makeFragmentShaderMethodLookupOptions(const std::optional<clang::QualType> &preferredFirstParamType = std::nullopt) const;
        MethodLookupOptions makeComputeShaderMethodLookupOptions() const;

        std::string generateBaseClassInRecordDefinition(const clang::CXXRecordDecl *decl);
        virtual std::string generateFunctionDefinition(const clang::FunctionDecl *func);
        std::string generateFunctionSignature(const clang::FunctionDecl *func, const std::string &funcName, const std::string &constSpecifier = "const", CPP::CPPTypeConvertor *typeConvertor = nullptr);
        virtual std::string generateFunctionSignatureParam(const clang::ParmVarDecl *param, CPP::CPPTypeConvertor *typeConvertor = nullptr);

        std::string generateFunctionBody(const clang::FunctionDecl *func);
        std::string generateUGLCTORFunctionBody(const clang::FunctionDecl *func);
        std::string generateTemplateParameters(const clang::TemplateParameterList *params);
        std::string generateRecordDefinition(const clang::CXXRecordDecl *decl);
        std::string generateRecordDataMembers(const clang::CXXRecordDecl *decl, CPP::CPPTypeConvertor *typeConvertor = nullptr);
        virtual std::string generateRecordFieldDecl(const clang::FieldDecl *decl, CPP::CPPTypeConvertor *typeConvertor = nullptr);
        std::string generateDeclArraySpecifier(const clang::QualType &qt);

        std::string translateTemplateArgument(const clang::TemplateArgument &arg, const CPP::CPPTypeConvertor *typeConvertor = nullptr);
        std::string generateTypeCanonicalName(const clang::QualType &qt, const CPP::CPPTypeConvertor *typeConvertor = nullptr);
        /** Returns an erased ordinary type name for a concrete template specialization when a backend owns that mapping. */
        virtual std::optional<std::string> getErasedTemplateSpecializationName(const clang::ClassTemplateSpecializationDecl *decl, const CPP::CPPTypeConvertor *typeConvertor = nullptr) const;
        std::string generateAttributes(const clang::Decl *D);
        std::vector<const clang::AnnotateAttr *> getAllAttributes(const clang::Decl *D) const;
        std::string generateRawAttribute(const clang::AnnotateAttr *A);

        std::string generateTemplateCallArguments(const clang::Expr *CalleeExpr);
        std::vector<std::string> generateTemplateCallArgumentsStr(const clang::Expr *CalleeExpr, const CPP::CPPTypeConvertor *typeConv = nullptr);

        std::string translateExprAsGroupedInfixOperand(const clang::Expr *E);
        virtual std::string translateMemberExpr(const clang::MemberExpr *E);
        virtual std::string translateCallExpr(const clang::CallExpr *E);
        virtual std::string translateIfStmt(const clang::IfStmt *S);
        virtual std::string translateCXXConstructExprFunction(const clang::CXXConstructExpr *E);
        virtual std::string translateCXXOperatorCallExprBinaryOp(const clang::CXXOperatorCallExpr *E);
        virtual std::string translateCXXOperatorCallExprFuncCall(const clang::CXXOperatorCallExpr *E);
        virtual std::string translateCXXMemberCallExpr(const clang::CXXMemberCallExpr *E);
        std::string generateCXXMemberCallExpr(const clang::CXXMemberCallExpr *E, const std::string &callee);
        std::string translateFloatingLiteral(const clang::FloatingLiteral *L);
        std::string translateIntegerLiteral(const clang::IntegerLiteral *L);
        std::string translateDeclRefExpr(const clang::DeclRefExpr *E);
        std::string translateUnresolvedLookupExpr(const clang::UnresolvedLookupExpr *E);
        /** Emits a dependent member expression using the same surface syntax as the template pattern. */
        std::string translateCXXDependentScopeMemberExpr(const clang::CXXDependentScopeMemberExpr *E);
        /** Emits a dependent qualified declaration reference after applying supported template substitutions. */
        std::string translateDependentScopeDeclRefExpr(const clang::DependentScopeDeclRefExpr *E);
        virtual std::string translateVarDecl(const clang::VarDecl *VD);
        std::string translateCXXMemberAccessSpecifier(const clang::AccessSpecifier &as);
        virtual std::string translateCStyleCastExpr(const clang::CStyleCastExpr *E);
        virtual std::string translateCXXStaticCastExpr(const clang::CXXStaticCastExpr *E);
        std::string VisitTypedefNameDecl(const clang::TypedefNameDecl *decl);

        std::string GetAlignasSourceString(const clang::Decl *D);
        std::string makeUnsupportedPlaceholder(clang::SourceLocation location, const std::string &category, const std::string &kindName) const;
    };
} // namespace UGLC::CodeGen
