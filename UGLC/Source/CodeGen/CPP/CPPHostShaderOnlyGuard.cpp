#include "CPPVisitor.hpp"

#include <CodeGen/RenderSetMemberCallUtils.hpp>
#include <CodeGen/UGLC.Constants.hpp>
#include <clang/AST/ExprCXX.h>
#include <llvm/Support/Casting.h>

#include <algorithm>
#include <array>
#include <string_view>

namespace UGLC::CodeGen::CPP
{
    namespace
    {
        /** Describes one shader texture or access-packer prefix recognized by host-only guards. */
        struct TexturePrefixRule
        {
            std::string_view prefix;
            std::string_view label;
            std::string_view dimensionsReturnType;
            bool returnsElementDirect = false;
        };

        const TexturePrefixRule *matchTexturePrefix(std::string_view objectTypeName)
        {
            static const std::array<TexturePrefixRule, 14> kRules = {{
                {"UGL::Texture2D<", "UGL::Texture2D", "uint2", false},
                {mUGLShaderTexture2DAccessPacker, "UGL::Texture2D", "uint2", false},
                {mUGLShaderBaseTexture2DAccessPacker, "UGL::Texture2D", "uint2", false},
                {"UGL::Texture2DArray<", "UGL::Texture2DArray", "uint3", false},
                {mUGLShaderTexture2DArrayAccessPacker, "UGL::Texture2DArray", "uint3", false},
                {mUGLShaderBaseTexture2DArrayAccessPacker, "UGL::Texture2DArray", "uint3", false},
                {"UGL::Texture3D<", "UGL::Texture3D", "uint3", false},
                {mUGLShaderTexture3DAccessPacker, "UGL::Texture3D", "uint3", false},
                {"UGL::RWTexture2D<", "UGL::RWTexture2D", "uint2", true},
                {mUGLShaderRWTexture2DAccessPacker, "UGL::RWTexture2D", "uint2", false},
                {"UGL::RWTexture2DArray<", "UGL::RWTexture2DArray", "uint3", true},
                {mUGLShaderRWTexture2DArrayAccessPacker, "UGL::RWTexture2DArray", "uint3", false},
                {"UGL::RWTexture3D<", "UGL::RWTexture3D", "uint3", false},
                {mUGLShaderRWTexture3DAccessPacker, "UGL::RWTexture3D", "uint3", false},
            }};
            for (const auto &rule : kRules)
            {
                if (objectTypeName.starts_with(rule.prefix))
                {
                    return &rule;
                }
            }
            return nullptr;
        }

        constexpr std::array<std::string_view, 12> kTextureShaderOnlyMethods = {
            "sample", "sampleLevel", "sampleGrad", "gather", "gatherRed", "gatherGreen",
            "gatherBlue", "gatherAlpha", "gatherCmp", "read", "write", "getDimensions"
        };

        std::optional<std::string> describeStructuredBufferSubscriptOperation(CPPVisitor &visitor, const clang::CXXOperatorCallExpr *operatorCall)
        {
            if (operatorCall == nullptr || operatorCall->getOperator() != clang::OO_Subscript || operatorCall->getNumArgs() == 0)
            {
                return std::nullopt;
            }

            const std::string objectTypeName = visitor.generateTypeCanonicalName(visitor.getUnqualifiedType(operatorCall->getArg(0)->getType()));
            if (objectTypeName.starts_with("UGL::StructuredBuffer<"))
            {
                return "UGL::StructuredBuffer::operator[]";
            }
            if (objectTypeName.starts_with("UGL::RWStructuredBuffer<"))
            {
                return "UGL::RWStructuredBuffer::operator[]";
            }
            return std::nullopt;
        }

        /** Returns a host shader-only label for RenderSet data-pack calls. */
        std::optional<std::string> describeRenderSetDataPackOperation(CPPVisitor &visitor, const clang::CXXMemberCallExpr *memberCall)
        {
            if (memberCall == nullptr || memberCall->getMethodDecl() == nullptr)
            {
                return std::nullopt;
            }

            const clang::CXXMethodDecl *methodDecl = memberCall->getMethodDecl();
            const std::string methodName = methodDecl->getNameAsString();
            const std::string ownerTypeName = visitor.getClassCanonicalName(methodDecl->getParent(), nullptr);
            if ((ownerTypeName.starts_with(mUGLRenderSetBufferComponentClassName) || ownerTypeName.starts_with("UGL::BufferComponentDataPack")) &&
                classifyRenderSetBufferComponentCall(methodName) != RenderSetBufferComponentCallKind::Unknown)
            {
                return "UGL::BufferComponentDataPack::" + methodName;
            }
            if ((ownerTypeName.starts_with(mUGLRenderSetTextureComponentClassName) || ownerTypeName.starts_with("UGL::TextureComponentDataPack")) &&
                classifyRenderSetTextureComponentCall(methodName) != RenderSetTextureComponentCallKind::Unknown)
            {
                return "UGL::TextureComponentDataPack::" + methodName;
            }
            if ((ownerTypeName.starts_with("UGL::RenderSetDataPack") || ownerTypeName.starts_with("UGL::RenderSetViewDataPack")) &&
                classifyRenderSetDataPackCall(methodName) != RenderSetDataPackCallKind::Unknown)
            {
                return "UGL::RenderSetDataPack::" + methodName;
            }
            return std::nullopt;
        }

        bool isKnownShaderOnlyFunction(const clang::FunctionDecl *func)
        {
            if (func == nullptr)
            {
                return false;
            }

            const std::string qualifiedName = func->getQualifiedNameAsString();
            static const std::array<std::string_view, 24> kKnownFunctions = {
                mUGLFunctionGroupMemoryBarrierName, mUGLFunctionGroupMemoryBarrierWithGroupSyncName,
                mUGLFunctionDeviceMemoryBarrierName, mUGLFunctionDeviceMemoryBarrierWithGroupSyncName,
                mUGLFunctionAllMemoryBarrierWithGroupSyncName,
                mUGLFunctionDiscardFragmentName, mUGLFunctionClipName, "UGL::sincos",
                mUGLFunctionWaveGetLaneIndexName, mUGLFunctionWaveGetLaneCountName,
                mUGLFunctionWaveReadLaneAtName, mUGLFunctionWaveReadLaneFirstName,
                mUGLFunctionWaveActiveBallotName, mUGLFunctionWaveActiveCountBitsName,
                mUGLFunctionWavePrefixCountBitsName, mUGLFunctionWavePrefixSumName,
                mUGLFunctionWaveMatchName, mUGLFunctionWaveReadAcrossXName,
                mUGLFunctionWaveReadAcrossYName, mUGLFunctionWaveReadAcrossDiagonalName,
                mUGLFunctionQuadReadLaneAtName, mUGLFunctionQuadReadAcrossXName,
                mUGLFunctionQuadReadAcrossYName, mUGLFunctionQuadReadAcrossDiagonalName,
            };
            return std::find(kKnownFunctions.begin(), kKnownFunctions.end(), qualifiedName) != kKnownFunctions.end();
        }
    } // namespace

    std::optional<std::string> CPPVisitor::describeShaderOnlyTextureOperation(const std::string &objectTypeName, const std::string &methodName) const
    {
        if (std::find(kTextureShaderOnlyMethods.begin(), kTextureShaderOnlyMethods.end(), methodName) == kTextureShaderOnlyMethods.end())
        {
            return std::nullopt;
        }
        const TexturePrefixRule *rule = matchTexturePrefix(objectTypeName);
        if (rule == nullptr)
        {
            return std::nullopt;
        }
        return std::string(rule->label) + "::" + methodName;
    }

    bool CPPVisitor::stmtUsesShaderOnlyOperation(const clang::Stmt *stmt)
    {
        if (stmt == nullptr)
        {
            return false;
        }

        if (const auto *memberCall = llvm::dyn_cast<clang::CXXMemberCallExpr>(stmt))
        {
            clang::Expr *baseObjectExpr = memberCall->getImplicitObjectArgument();
            const std::string methodName = memberCall->getMethodDecl() != nullptr ? memberCall->getMethodDecl()->getNameAsString() : "";
            const std::string implicitObjectTypeName = baseObjectExpr != nullptr ? generateTypeCanonicalName(baseObjectExpr->getType()) : "";
            if (describeShaderOnlyTextureOperation(implicitObjectTypeName, methodName).has_value() ||
                describeRenderSetDataPackOperation(*this, memberCall).has_value())
            {
                return true;
            }
            if (const auto *methodDecl = memberCall->getMethodDecl(); methodDecl != nullptr && methodDecl->hasBody() && functionRequiresDeletedDefinition(methodDecl))
            {
                return true;
            }
        }
        else if (const auto *callExpr = llvm::dyn_cast<clang::CallExpr>(stmt))
        {
            if (const auto *operatorCall = llvm::dyn_cast<clang::CXXOperatorCallExpr>(callExpr); describeStructuredBufferSubscriptOperation(*this, operatorCall).has_value())
            {
                return true;
            }
            if (const auto *calleeDecl = llvm::dyn_cast_or_null<clang::FunctionDecl>(callExpr->getCalleeDecl()))
            {
                if (isKnownShaderOnlyFunction(calleeDecl) || (calleeDecl->hasBody() && functionRequiresDeletedDefinition(calleeDecl)))
                {
                    return true;
                }
            }
        }

        for (const clang::Stmt *child : stmt->children())
        {
            if (stmtUsesShaderOnlyOperation(child))
            {
                return true;
            }
        }
        return false;
    }

    bool CPPVisitor::functionRequiresDeletedDefinition(const clang::FunctionDecl *func)
    {
        if (func == nullptr || !func->hasBody())
        {
            return false;
        }

        const clang::FunctionDecl *analysisTarget = func->getDefinition() != nullptr ? func->getDefinition() : func;
        if (auto cacheIter = mDeletedFunctionCache.find(analysisTarget); cacheIter != mDeletedFunctionCache.end())
        {
            return cacheIter->second;
        }
        if (mDeletedFunctionInProgress.contains(analysisTarget))
        {
            return false;
        }

        mDeletedFunctionInProgress.emplace(analysisTarget);
        const bool requiresDelete = stmtUsesShaderOnlyOperation(analysisTarget->getBody());
        mDeletedFunctionInProgress.erase(analysisTarget);
        mDeletedFunctionCache.emplace(analysisTarget, requiresDelete);
        return requiresDelete;
    }

    std::string CPPVisitor::generateDeletedFunctionDeclaration(const clang::FunctionDecl *func, const std::string &funcNameOverride)
    {
        const std::string funcName = funcNameOverride.empty() ? func->getNameAsString() : funcNameOverride;
        std::string signature = generateFunctionSignature(func, funcName);
        while (!signature.empty() && (signature.back() == '\n' || signature.back() == '\r'))
        {
            signature.pop_back();
        }

        std::string result;
        result += mSpaceManager.getSpace() + "// Host declaration is deleted because the original DSL body depends on shader-only operations." + NewLine();
        result += signature + " = delete" + EOS();
        return result;
    }
} // namespace UGLC::CodeGen::CPP
