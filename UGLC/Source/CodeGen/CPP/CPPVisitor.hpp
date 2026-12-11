#pragma once

#include <array>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "CPPFunctionConvertor.hpp"
#include "CPPTypeConvertor.hpp"
#include <CodeGen/BaseASTVisitor.hpp>
#include <CodeGen/ShaderBindGroupInfo.hpp>
#include <CodeGen/ShaderEmitter/PreparedShaderTranslationUnit.hpp>
#include <CodeGen/UGLIR/UGLIRCore.hpp>
#include <CodeGen/UGLC.Constants.hpp>

namespace clang
{
    class ClassTemplateDecl;
}

namespace UGLC::CodeGen::CPP
{
    struct BufferUsageInfo
    {
        std::vector<std::string> usageInfos;
        std::string typeName;
    };
    struct TextureUsageInfo
    {
        std::vector<std::string> usageInfos;
        std::string typeName;
        std::string dimension; // 2D, 3D, Cube
        std::string dimensionCanonicalName;
        bool usesPixelLocalAttachment = false;
        bool usesPersistentTextureAccess = false;
    };
    std::optional<std::string> convertBufferUsage(const std::string &canonicalName);
    std::optional<std::string> convertTextureUsage(const std::string &canonicalName);
    std::optional<std::string> convertTextureDimension(const std::string &canonicalName, std::string &errorOut);
    std::string convertTextureFormat(const std::string &canonicalName);

    class CPPVisitor : public clang::RecursiveASTVisitor<CPPVisitor>, public BaseASTVisitor
    {
        CPPTypeConvertor mTypeConvertor;
        CPPFunctionConvertor mFuncConvertor;
        ShaderSourcePipelineOptions mShaderSourcePipelineOptions;

        /** Resolves a host declaration to the same concrete record identity as the shader frontend. */
        std::string getPreparedRecordSymbolName(const clang::CXXRecordDecl &record) const;
        /** Requires the prepared class-wide resource interface for an emitted shader; returns nullptr on error. */
        const UGLIR::Reflection *requirePreparedClassInterface(const clang::CXXRecordDecl &record) const;
        /** Emits the pipeline Args metadata from the exact physical layout used by MSL. */
        std::string generateArgumentLayout(const clang::CXXRecordDecl &record);
        /** Emits concrete draw and dispatch signatures that capture immutable inputs when called. */
        std::string generateArgumentMethods(const clang::CXXRecordDecl &record);
        /** Identifies shader and value records whose texture fields use constructor Args view handles. */
        bool isArgumentRecord(const clang::CXXRecordDecl &record) const;
        /** Emits Args texture members with the same view handle types as generated invocation signatures. */
        std::string generateRecordFieldDecl(const clang::FieldDecl *decl, CPPTypeConvertor *typeConvertor = nullptr) override;
        /** Applies authoritative shader binding IDs to host resource declarations after compatibility checks. */
        void applyPreparedBindGroupBindings(const clang::CXXRecordDecl &record, std::vector<BaseShaderResourceBinding> &bindings);
        /** Orders host RenderSet components using the prepared shader interface. */
        void applyPreparedRenderSetFields(const clang::CXXRecordDecl &record, std::vector<clang::FieldDecl *> &fields);

    public:
        explicit CPPVisitor(clang::Rewriter *Rewriter, clang::ASTContext *Context, ShaderSourcePipelineOptions shaderSourcePipelineOptions = {});

        /** Scans wrapper and create-call types before rewriting so template variants are known up front. */
        void collectStaticShaderVariants(clang::TranslationUnitDecl *translationUnitDecl);

        /** Rewrites UGL/argument records and skips child traversal when the full class range was replaced. */
        bool TraverseCXXRecordDecl(clang::CXXRecordDecl *decl);
        bool VisitCXXRecordDecl(clang::CXXRecordDecl *decl);
        /** Rewrites UGL class template declarations at the template node so primary traversal cannot emit artifacts. */
        bool TraverseClassTemplateDecl(clang::ClassTemplateDecl *decl);
        /** Rewrites top-level functions and skips body traversal when the full function range was replaced. */
        bool TraverseFunctionDecl(clang::FunctionDecl *decl);
        /** Skips body traversal for out-of-line shader methods and graph subgraph methods replaced as a whole. */
        bool TraverseCXXMethodDecl(clang::CXXMethodDecl *decl);
        bool VisitFunctionDecl(clang::FunctionDecl *decl);
        bool VisitVarDecl(clang::VarDecl *decl);
        bool VisitTypedefNameDecl(clang::TypedefNameDecl *decl);

        std::optional<std::string> getErasedTemplateSpecializationName(const clang::ClassTemplateSpecializationDecl *decl, const CPPTypeConvertor *typeConvertor = nullptr) const override;

    private:
        clang::Rewriter *Rewriter;
        BufferUsageInfo mLastBufferInfo;
        TextureUsageInfo mLastTextureInfo;
        std::unordered_set<const clang::Decl *> mReplacedWholeDecls;

        enum class RenderComponentType : int
        {
            BufferComponent = 1,
            TextureComponent
        };

        struct RenderComponentCreateInfo
        {
            RenderComponentType type;
            std::string typeName;
            std::string varName;
            const clang::FieldDecl *fieldDecl;
            int numElement = 1;
            std::string typeString;
        };

        struct VertexAttributeLayoutInfo
        {
            const clang::FieldDecl *fieldDecl;
            int shaderLocation = -1;
        };

        struct RenderVaryingLayoutInfo
        {
            const clang::FieldDecl *fieldDecl = nullptr;
            clang::QualType fieldType;
        };

        /** Holds per-translation-unit validation caches and active render-node lowering state for graph entries. */
        struct GraphEntryState
        {
            const clang::FunctionDecl *renderMethod = nullptr;
            std::string renderNodeVarName = "__gvm_node";
            bool renderValidation = false;
            bool exportValidation = false;
            std::unordered_set<const clang::CXXRecordDecl *> validatedRenderValues;
            std::unordered_set<const clang::CXXRecordDecl *> validatedExportValues;
            std::unordered_set<const clang::CXXRecordDecl *> validatedGraphValues;
            std::unordered_set<const clang::FunctionDecl *> validatedRenderFunctions;
            std::unordered_set<const clang::CXXRecordDecl *> validatedValues;
            std::unordered_set<const clang::FunctionDecl *> validatedFunctions;
            std::unordered_set<const clang::FunctionDecl *> validatedBuilders;
        };

        std::unordered_map<std::string, std::vector<RenderComponentCreateInfo>> mRenderSetComponentInfos;
        std::unordered_map<std::string, std::string> mBindGroupVisibilityExprCache;
        std::unordered_set<const clang::ClassTemplateSpecializationDecl *> mMaterializedTemplateSpecializations;
        std::unordered_set<const clang::ClassTemplateSpecializationDecl *> mShaderVariantRootSpecializations;
        std::unordered_map<const clang::FunctionDecl *, bool> mDeletedFunctionCache;
        std::unordered_set<const clang::FunctionDecl *> mDeletedFunctionInProgress;
        GraphEntryState mGraphEntryState;

        const std::string mUGLFrameRingBufferVariableName = "UGL__FrameRingBufferCount";
        const std::string mUGLFrameCounterVariableName = "UGL__FrameCounter";

        /** Emits nested record definitions inside a host class and optionally records them in extraDecls. */
        std::string emitNestedRecords(const clang::CXXRecordDecl *decl, std::vector<clang::Decl *> *extraDecls = nullptr);
        /** Rewrites host field types that contain UGL resource handles while preserving array syntax. */
        void rewriteRewritableHostFields(const clang::CXXRecordDecl *decl);
        /** Emits the shared create() setup for render and compute shader classes up through pipelineLayout creation. */
        std::string emitShaderClassCreatePrologue(
            const std::string &name,
            const clang::FunctionDecl *createFunc,
            const BindGroupInfoMap &bindGroupInfoMap,
            const std::string &argumentLayout,
            const std::vector<std::pair<std::string, std::string>> &shaderModules);
        /** Lowers a C-style or static cast over a vector constructor into the direct vector constructor call. */
        std::optional<std::string> tryTranslateVectorCastConstruct(const clang::CastExpr *expr);

        bool checkUGLDerivedClass(const clang::CXXRecordDecl *decl) const;
        bool shouldEmitUGLTemplateSpecializationBundle(const clang::CXXRecordDecl *decl) const;
        std::string replaceUGLTemplateSpecializationBundle(const clang::ClassTemplateDecl *templateDecl, const clang::CXXRecordDecl *primaryDecl);
        std::string replacePlainTemplateSpecializationBundle(const clang::ClassTemplateDecl *templateDecl, const clang::CXXRecordDecl *primaryDecl);
        bool shouldMaterializeTemplateSpecialization(const clang::ClassTemplateSpecializationDecl *specializationDecl) const;
        bool isShaderVariantRootSpecialization(const clang::ClassTemplateSpecializationDecl *specializationDecl) const;
        std::string replacePlainTemplateSpecializationRecord(const clang::CXXRecordDecl *primaryDecl);
        std::string replaceShaderResourceBehaviorRecordShell(const clang::CXXRecordDecl *decl);
        std::string generateShaderResourceBehaviorShellMethod(const clang::FunctionDecl *func);
        bool directShaderResourceHandleRequiresHostShell(const clang::QualType &type) const;
        bool functionSignatureUsesDirectShaderResourceHandles(const clang::FunctionDecl *func) const;
        bool recordUsesDirectShaderResourceHandles(const clang::CXXRecordDecl *decl) const;
        std::string generateUGLTemplateForwardDeclaration(const clang::ClassTemplateDecl *templateDecl, const clang::CXXRecordDecl *primaryDecl);
        /** Returns a stable host identifier and artifact label for a concrete record or specialization. */
        std::string getRecordVariantLabel(const clang::CXXRecordDecl *decl);
        std::string replaceUGLClass(const clang::CXXRecordDecl *decl);
        std::string replaceUGLFrameBufferClass(const clang::CXXRecordDecl *decl);
        std::string replaceUGLBindGroupClass(const clang::CXXRecordDecl *decl);
        std::string replaceUGLRenderClass(const clang::CXXRecordDecl *decl);
        std::string replaceUGLComputeClass(const clang::CXXRecordDecl *decl);
        std::string replaceUGLRenderSetClass(const clang::CXXRecordDecl *decl);
        BindGroupInfoMap createBindGroupInfoMap(const clang::CXXRecordDecl *decl, int bindgroupStartIndex);
        int getBindGroupCountFromInfoMap(const BindGroupInfoMap &infoMap, int bindgroupStartIndex);
        std::string generateBindGoupAssign(const BindGroupInfoMap &bmap);

        std::string generateFunctionSignatureParam(const clang::ParmVarDecl *param, CPPTypeConvertor *typeConvertor = nullptr) override;
        std::string generateFunctionDefinition(const clang::FunctionDecl *func) override;
        std::string translateIfStmt(const clang::IfStmt *stmt) override;
        std::string translateCXXOperatorCallExprFuncCall(const clang::CXXOperatorCallExpr *E) override;
        std::string translateCXXOperatorCallExprBinaryOp(const clang::CXXOperatorCallExpr *E) override;
        std::string translateCallExpr(const clang::CallExpr *E) override;
        std::string translateCXXMemberCallExpr(const clang::CXXMemberCallExpr *E) override;
        std::string translateMemberExpr(const clang::MemberExpr *expression) override;
        std::string inferBindGroupVisibilityExpr(const clang::CXXRecordDecl *bindGroupDecl);
        std::string translateCStyleCastExpr(const clang::CStyleCastExpr *expr) override;
        std::string translateCXXStaticCastExpr(const clang::CXXStaticCastExpr *expr) override;
        std::string translateCXXConstructExprFunction(const clang::CXXConstructExpr *E) override;
        int getAttributeNumber(std::string_view input, std::string_view keyword) const;
        std::string translateVarDecl(const clang::VarDecl *VD) override;
        /** Captures resource usage metadata for buffer/texture declarations before lowering their initializer. */
        void setResourceUseInfo(const clang::QualType &qt, clang::SourceLocation location = {});

        // Shader artifact emission (CPPShaderArtifactEmitter.cpp)
        std::string buildEmbeddedShaderArtifactMember(
            const std::string &memberName,
            const clang::CXXRecordDecl *shaderClassDecl,
            const clang::FunctionDecl *entryFunction,
            const BindGroupInfoMap &bindGroupInfoMap,
            const clang::ClassTemplateSpecializationDecl *templateSpecialization = nullptr);

        // Renderer class emission (CPPRendererEmitter.cpp)
        std::string replaceRendererClass(const clang::CXXRecordDecl *decl);
        std::string generateExportVariableEnum(const std::vector<std::pair<std::string, clang::FieldDecl *>> &rendererExportedVariables);
        std::string makeRenderSetExecuteCommand(const std::vector<std::string> &exportedRenderSets);
        std::string makeExportHeader(const std::string &rendererNamespaceName, const std::vector<std::string> &exportedRenderSets, const std::vector<std::string> &exportedRenderSetTypes);

        // Host shader-only guards (CPPHostShaderOnlyGuard.cpp)
        std::optional<std::string> describeShaderOnlyTextureOperation(const std::string &objectTypeName, const std::string &methodName) const;
        bool stmtUsesShaderOnlyOperation(const clang::Stmt *stmt);
        bool functionRequiresDeletedDefinition(const clang::FunctionDecl *func);
        std::string generateDeletedFunctionDeclaration(const clang::FunctionDecl *func, const std::string &funcNameOverride = "");

        // Host DSL class contract validation (CPPHostClassValidator.cpp)
        void validateShaderClassBindGroupSlots(const clang::CXXRecordDecl *decl, const clang::FunctionDecl *createFunc, const std::string &ownerKind);
        std::vector<VertexAttributeLayoutInfo> getValidatedVertexAttributeLayout(const clang::ParmVarDecl *vertexInputParam, const std::string &renderClassName);
        void validateVertexFragmentVaryingContract(const clang::CXXRecordDecl *vertexOutputRecord, const clang::CXXRecordDecl *fragmentInputRecord, const std::string &renderClassName);
        const clang::FunctionDecl *requireCreateMethod(const clang::CXXRecordDecl *decl, const std::string &ownerKind) const;
        const clang::FunctionDecl *requireRendererRenderMethod(const clang::CXXRecordDecl *decl) const;
        void validateFrameBufferFields(const clang::CXXRecordDecl *decl, const std::string &framebufferName);
        clang::QualType requireAttachmentTemplateType(const clang::FieldDecl *fieldDecl, const std::string &ownerKind, const std::string &ownerName) const;
        void validateRenderTargetRecord(const clang::CXXRecordDecl *recordDecl, const std::string &renderClassName);
        void validateRenderSetComponentFieldAttributes(const clang::FieldDecl *fieldDecl, const std::string &renderSetName);
        void validateRenderSetTextureResourceCount(const clang::FieldDecl *fieldDecl, const std::string &renderSetName, int maxResourceCount) const;
        int parseValidatedFieldAttributeLocation(const clang::FieldDecl *fieldDecl, const std::string &renderClassName, const std::string &missingPrefix, const std::string &recordRole, const std::string &recordTypeName);
        void validateAttachmentRecordFields(const clang::CXXRecordDecl *decl, const std::string &ownerKind, const std::string &ownerName, const std::string &fieldPrefix, const std::string &mustBeClause, const std::string &duplicateDepthMsg, const std::string &depthNotLastMsg);
        std::unordered_map<int, RenderVaryingLayoutInfo> collectValidatedRenderVaryingLayout(const clang::CXXRecordDecl *recordDecl, const std::string &renderClassName, const std::string &recordRole, bool requirePosition = false);

        // Task graph entry validation and lowering (CPPGraphEntryEmitter.cpp)
        std::optional<std::string> translateGraphCall(const clang::CXXMemberCallExpr &call);
        std::optional<std::string> translateGraphProjection(const clang::MemberExpr &member);
        std::optional<std::string> emitGraphRenderMethod(const clang::FunctionDecl &function);
        std::string emitGraphEntry(const clang::FunctionDecl &function);
        bool isGraphRenderRecord(const clang::CXXRecordDecl &record) const;
        bool isGraphRenderMethod(const clang::FunctionDecl &function) const;
        bool isGraphSubgraphMethod(const clang::CXXMethodDecl &method) const;
        std::string emitGraphResourceVisitor(const clang::CXXRecordDecl &record);
        std::string emitGraphTemplateResourceVisitor(const clang::CXXRecordDecl &record);
        void validateGraphResult(const clang::FunctionDecl &function);
        void validateGraphTarget(const clang::FunctionDecl &function);
        std::optional<std::string> translateGraphRenderCall(const clang::CXXMemberCallExpr &call);
        void validateGraphValue(clang::QualType type, clang::SourceLocation location, bool graphConstruction = false);
        void validateGraphContainerElementOperations(clang::QualType containerOrElementType, bool graphConstruction);
        /** Recursive helper that avoids infinite recursion on self-referential container value types. */
        void validateGraphContainerElementOperations(
            clang::QualType containerOrElementType,
            bool graphConstruction,
            std::unordered_set<const clang::CXXRecordDecl *> &visited);
        void validateGraphFunction(const clang::FunctionDecl &function, bool graphConstruction);
        void validateGraphStatement(const clang::Stmt &statement, bool graphConstruction);
        void validateGraphGlobal(const clang::VarDecl &variable, clang::SourceLocation location);
        bool graphHasMutableSubobject(clang::QualType type) const;
        /** Recursive helper that avoids infinite recursion on self-referential container value types. */
        bool graphHasMutableSubobject(
            clang::QualType type,
            std::unordered_set<const clang::CXXRecordDecl *> &visited) const;
        const clang::FunctionDecl *resolveGraphCallable(const clang::Expr &expression);
        std::string graphCallableExpression(const clang::Expr &expression, const clang::FunctionDecl &function);
        bool graphContainsResources(clang::QualType type, std::unordered_set<const clang::CXXRecordDecl *> &visited) const;
        bool shouldSkipGraphResourceVisitor(const clang::CXXRecordDecl &record) const;
    };

} // namespace UGLC::CodeGen::CPP
