#include "CPPVisitor.hpp"
#include <CodeGen/UGLIR/UGLIRTypeUtils.hpp>
#include <CodeGen/ShaderEmitter/PreparedShaderTranslationUnit.hpp>
#include <CodeGen/UGLIR/UGLIRNameUtils.hpp>
#include "../UGLC.Constants.hpp"

#include "CPPPixelLocalAnalysis.hpp"
#include "CPPStaticShaderVariantCollector.hpp"
#include "clang/AST/Decl.h"
#include "clang/AST/DeclTemplate.h"
#include "clang/AST/Expr.h"
#include "clang/AST/ExprCXX.h"
#include "clang/AST/Type.h"
#include "clang/Lex/Lexer.h"
#include "clang/Tooling/FixIt.h"
#include <CodeGen/PixelLocalFieldAnalysis.hpp>
#include <CodeGen/ShaderBindGroupInfo.hpp>
#include <algorithm>
#include <cctype>
#include <functional>
#include <optional>
#include <sstream>
#include <unordered_set>
#include <vector>

namespace UGLC::CodeGen::CPP
{
    namespace
    {
        /** Tracks which shader stages reference a bind group while inferring its visibility mask. */
        struct BindGroupStageUsage
        {
            bool usesVertex = false;
            bool usesFragment = false;
            bool usesCompute = false;
        };

        /** Formats a bind-group stage usage bitmask expression. */
        std::string formatBindGroupStageMask(const BindGroupStageUsage &usage)
        {
            std::vector<std::string> stages;
            if (usage.usesVertex)
            {
                stages.emplace_back("GVM::RHI::ShaderStage::Vertex");
            }
            if (usage.usesFragment)
            {
                stages.emplace_back("GVM::RHI::ShaderStage::Fragment");
            }
            if (usage.usesCompute)
            {
                stages.emplace_back("GVM::RHI::ShaderStage::Compute");
            }
            if (stages.empty())
            {
                return "GVM::RHI::ShaderStage::Vertex | GVM::RHI::ShaderStage::Fragment | GVM::RHI::ShaderStage::Compute";
            }
            return stringJoin(stages, " | ");
        }

        /** Maps one UGL usage token name to its GVM::RHI spelling. */
        struct CanonicalNameMapping
        {
            const char *uglName;
            const char *rhiName;
        };

        /** Returns the component count of a DSL vector alias or its generated packed GLM representation. */
        std::optional<int> getUGLVectorComponentCount(const std::string &typeName)
        {
            const size_t packedVector = typeName.find("glm::vec<");
            if (packedVector != std::string::npos && typeName.size() > packedVector + 10 &&
                typeName[packedVector + 10] == ',' && typeName[packedVector + 9] >= '2' && typeName[packedVector + 9] <= '4')
            {
                return typeName[packedVector + 9] - '0';
            }
            const size_t namespacePos = typeName.rfind("::");
            const std::string localName = namespacePos == std::string::npos ? typeName : typeName.substr(namespacePos + 2);
            if (localName.size() < 4)
            {
                return std::nullopt;
            }

            const char componentCountChar = localName.back();
            if (componentCountChar < '2' || componentCountChar > '4')
            {
                return std::nullopt;
            }

            const std::string scalarName = localName.substr(0, localName.size() - 1);
            static constexpr std::array<const char *, 6> vectorScalarNames = {
                "half",
                "float",
                "double",
                "int",
                "uint",
                "bool",
            };

            if (std::find(vectorScalarNames.begin(), vectorScalarNames.end(), scalarName) == vectorScalarNames.end())
            {
                return std::nullopt;
            }

            return componentCountChar - '0';
        }

        bool isSupportedSwizzleCharacter(char c)
        {
            return c == 'x' || c == 'y' || c == 'z' || c == 'w' || c == 'r' || c == 'g' || c == 'b' || c == 'a';
        }

        bool shouldIgnoreShaderClassMethodForEntryValidation(const clang::CXXMethodDecl *method)
        {
            return method == nullptr ||
                   method->isImplicit() ||
                   llvm::isa<clang::CXXConstructorDecl>(method) ||
                   llvm::isa<clang::CXXDestructorDecl>(method) ||
                   method->isCopyAssignmentOperator() ||
                   method->isMoveAssignmentOperator();
        }

        void validateShaderClassEntryMethodList(CPPVisitor &visitor,
                                                const clang::CXXRecordDecl *decl,
                                                const std::string &ownerKind,
                                                const std::vector<std::string_view> &allowedEntryNames,
                                                const std::vector<const clang::CXXMethodDecl *> &selectedEntryMethods,
                                                std::string_view rewriteTarget)
        {
            if (decl == nullptr)
            {
                return;
            }

            std::vector<const clang::CXXMethodDecl *> canonicalSelectedEntryMethods;
            for (const auto *selectedEntryMethod : selectedEntryMethods)
            {
                if (selectedEntryMethod != nullptr)
                {
                    canonicalSelectedEntryMethods.emplace_back(selectedEntryMethod->getCanonicalDecl());
                }
            }

            for (const clang::CXXMethodDecl *method : decl->methods())
            {
                if (shouldIgnoreShaderClassMethodForEntryValidation(method) ||
                    visitor.checkAttibuteByName(method, mUGLCTORName))
                {
                    continue;
                }

                const clang::CXXMethodDecl *canonicalMethod = method->getCanonicalDecl();
                if (std::find(canonicalSelectedEntryMethods.begin(), canonicalSelectedEntryMethods.end(), canonicalMethod) != canonicalSelectedEntryMethods.end())
                {
                    continue;
                }

                const std::string methodName = method->getNameAsString();
                const bool methodLooksLikeShaderEntry = std::find(allowedEntryNames.begin(), allowedEntryNames.end(), methodName) != allowedEntryNames.end();
                const std::string methodRole = methodLooksLikeShaderEntry ? "helper overload" : "helper method";
                visitor.reportError(method,
                                    ownerKind + " \"" + decl->getQualifiedNameAsString()
                                        + "\" cannot declare " + methodRole + " \"" + methodName
                                        + "\". Only the selected constructor and shader entry methods are allowed. Move helper logic outside the shader class or inline it into "
                                    + std::string(rewriteTarget) + "().");
                return;
            }
        }

        bool classUsesRenderEntityBuiltins(CPPVisitor &visitor, const clang::CXXRecordDecl *decl)
        {
            if (decl == nullptr)
            {
                return false;
            }

            for (const auto *method : decl->methods())
            {
                for (const auto *param : method->parameters())
                {
                    if (visitor.checkAttibuteByName(param, mUGLAttributeRenderEntityIDName) ||
                        visitor.checkAttibuteByName(param, mUGLAttributeRenderEntityInstanceIDName))
                    {
                        return true;
                    }
                }
            }

            return false;
        }

        /** Materializes a GLM swizzle once before converting its scalar type. */
        std::optional<std::string> materializeSingleSwizzleConstructorArgument(const std::string &typeName,
                                                                          const std::string &argument,
                                                                          int expectedComponentCount)
        {
            const size_t firstNonSpace = argument.find_first_not_of(" \t\n\r");
            if (firstNonSpace == std::string::npos)
            {
                return std::nullopt;
            }

            const size_t lastNonSpace = argument.find_last_not_of(" \t\n\r");
            const std::string trimmedArgument = argument.substr(firstNonSpace, lastNonSpace - firstNonSpace + 1);
            const size_t memberSeparator = trimmedArgument.rfind('.');
            if (memberSeparator == std::string::npos || memberSeparator == 0)
            {
                return std::nullopt;
            }

            const std::string swizzle = trimmedArgument.substr(memberSeparator + 1);
            if (static_cast<int>(swizzle.size()) != expectedComponentCount)
            {
                return std::nullopt;
            }

            if (!std::all_of(swizzle.begin(), swizzle.end(), isSupportedSwizzleCharacter))
            {
                return std::nullopt;
            }

            return "GVM::Core::Math::convertShaderSwizzle<" + typeName + ">(" + trimmedArgument + ")";
        }

        /** Reports whether a qualified template or record name is a UGL host resource wrapper rewritten in C++ fields. */
        bool isRewritableUGLHostResourceName(const std::string &qualifiedName)
        {
            static constexpr std::array<const char *, 8> kNames = {
                "UGL::Buffer", "UGL::BufferRange", "UGL::Texture", "UGL::TextureView",
                "UGL::RenderSet", "UGL::RenderSetView", "UGL::RenderSetUpdate", "UGL::Sampler"
            };
            return std::find(kNames.begin(), kNames.end(), qualifiedName) != kNames.end();
        }

        bool typeContainsRewritableUGLResourceHandle(const clang::ASTContext &context, clang::QualType type);

        /** Recursively inspects one template argument (type or pack) for UGL host resource handles. */
        bool templateArgContainsRewritableUGLResourceHandle(const clang::ASTContext &context, const clang::TemplateArgument &arg)
        {
            if (arg.getKind() == clang::TemplateArgument::Type)
            {
                return typeContainsRewritableUGLResourceHandle(context, arg.getAsType());
            }
            if (arg.getKind() == clang::TemplateArgument::Pack)
            {
                for (auto it = arg.pack_begin(); it != arg.pack_end(); ++it)
                {
                    if (templateArgContainsRewritableUGLResourceHandle(context, *it))
                    {
                        return true;
                    }
                }
            }
            return false;
        }

        /** Recursively checks whether a concrete or dependent field type mentions a UGL host resource handle. */
        bool typeContainsRewritableUGLResourceHandle(const clang::ASTContext &context, clang::QualType type)
        {
            if (type.isNull())
            {
                return false;
            }
            if (const auto *arrayType = context.getAsArrayType(type))
            {
                return typeContainsRewritableUGLResourceHandle(context, arrayType->getElementType());
            }
            if (const auto *tst = type->getAs<clang::TemplateSpecializationType>())
            {
                if (const auto *templateDecl = tst->getTemplateName().getAsTemplateDecl();
                    templateDecl != nullptr && isRewritableUGLHostResourceName(templateDecl->getQualifiedNameAsString()))
                {
                    return true;
                }
                for (const auto &arg : tst->template_arguments())
                {
                    if (templateArgContainsRewritableUGLResourceHandle(context, arg))
                    {
                        return true;
                    }
                }
            }
            if (const auto *recordDecl = type->getAsCXXRecordDecl())
            {
                if (isRewritableUGLHostResourceName(recordDecl->getQualifiedNameAsString()))
                {
                    return true;
                }
                if (const auto *specDecl = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(recordDecl))
                {
                    for (const auto &arg : specDecl->getTemplateArgs().asArray())
                    {
                        if (templateArgContainsRewritableUGLResourceHandle(context, arg))
                        {
                            return true;
                        }
                    }
                }
            }
            return false;
        }

    } // namespace


    CPPVisitor::CPPVisitor(clang::Rewriter *Rewriter, clang::ASTContext *Context, ShaderSourcePipelineOptions shaderSourcePipelineOptions)
        : BaseASTVisitor(Context, &mTypeConvertor, &mFuncConvertor)
        , mShaderSourcePipelineOptions(shaderSourcePipelineOptions)
        , Rewriter(Rewriter)
    {
    }

    std::optional<std::string> CPPVisitor::getErasedTemplateSpecializationName(const clang::ClassTemplateSpecializationDecl *decl, const CPPTypeConvertor *typeConvertor) const
    {
        (void)typeConvertor;
        if (!shouldMaterializeTemplateSpecialization(decl))
        {
            return std::nullopt;
        }
        return const_cast<CPPVisitor *>(this)->getRecordVariantLabel(decl);
    }

    void CPPVisitor::collectStaticShaderVariants(clang::TranslationUnitDecl *translationUnitDecl)
    {
        CPPStaticShaderVariantCollector collector(*this);
        collector.TraverseDecl(translationUnitDecl);
        mMaterializedTemplateSpecializations = collector.getMaterializedTemplateSpecializations();
        mShaderVariantRootSpecializations = collector.getShaderVariantRootSpecializations();
    }

    std::string CPPVisitor::emitNestedRecords(const clang::CXXRecordDecl *decl, std::vector<clang::Decl *> *extraDecls)
    {
        std::string result;
        for (auto *innerDecl : decl->decls())
        {
            if (auto *nestedRecord = llvm::dyn_cast<clang::CXXRecordDecl>(innerDecl))
            {
                if (shouldEmitNestedRecordDefinition(decl, nestedRecord))
                {
                    result += NewLine();
                    result += generateRecordDefinition(nestedRecord);
                    if (extraDecls != nullptr)
                    {
                        extraDecls->emplace_back(innerDecl);
                    }
                }
            }
        }
        return result;
    }

    void CPPVisitor::rewriteRewritableHostFields(const clang::CXXRecordDecl *decl)
    {
        for (const auto *field : decl->fields())
        {
            if (llvm::isa<clang::TypedefType>(field->getType().getTypePtr()) ||
                field->getTypeSourceInfo() == nullptr ||
                !typeContainsRewritableUGLResourceHandle(*Context, field->getType()))
            {
                continue;
            }
            clang::TypeLoc typeLoc = field->getTypeSourceInfo()->getTypeLoc();
            clang::QualType rewrittenType = field->getType();
            while (const auto arrayLoc = typeLoc.getAs<clang::ArrayTypeLoc>())
            {
                typeLoc = arrayLoc.getElementLoc();
                if (const auto *arrayType = Context->getAsArrayType(rewrittenType))
                {
                    rewrittenType = arrayType->getElementType();
                }
            }
            Rewriter->ReplaceText(
                typeLoc.getUnqualifiedLoc().getSourceRange(),
                generateTypeCanonicalName(rewrittenType, &mTypeConvertor));
        }
    }

    std::string CPPVisitor::emitShaderClassCreatePrologue(
        const std::string &name,
        const clang::FunctionDecl *createFunc,
        const BindGroupInfoMap &bindGroupInfoMap,
        const std::string &argumentLayout,
        const std::vector<std::pair<std::string, std::string>> &shaderModules)
    {
        std::string result;
        if (argumentLayout.empty())
        {
            for (unsigned i = 0; i < createFunc->getNumParams(); ++i)
            {
                const clang::ParmVarDecl *param = createFunc->getParamDecl(i);
                if (checkTypeCanonicalName(param->getType(), mUGLRenderSetName))
                {
                    result += mSpaceManager.getSpace() + "this->mRenderSet = " + param->getNameAsString() + EOS();
                }
                result += mSpaceManager.getSpace() + "this->" + param->getNameAsString() + " = " + param->getNameAsString() + EOS();
            }
        }
        result += generateBindGoupAssign(bindGroupInfoMap);
        for (const auto &[memberName, labelAndArtifact] : shaderModules)
        {
            const auto sep = labelAndArtifact.find('|');
            const std::string label = labelAndArtifact.substr(0, sep);
            const std::string artifact = labelAndArtifact.substr(sep + 1);
            result += mSpaceManager.getSpace() + "this->" + memberName + " = this->mDevice->createShaderModule(UGLC::Generated::MakeShaderModuleDescriptor(\"" + label + "\", " + artifact + "))" + EOS();
        }
        const int bindGroupCount = getBindGroupCountFromInfoMap(bindGroupInfoMap, 0);
        result += mSpaceManager.getSpace() + "eastl::vector<GVM::RHI::BindGroupLayout> bindGroupLayouts" + EOS();
        if (argumentLayout.empty())
        {
            if (bindGroupCount > 0)
            {
                result += mSpaceManager.getSpace() + "bindGroupLayouts.resize(" + std::to_string(bindGroupCount) + ")" + EOS();
            }
            for (const auto &[index, b] : bindGroupInfoMap)
            {
                result += mSpaceManager.getSpace() + "bindGroupLayouts[" + std::to_string(index) + "] = " + b.name + "->mBindGroupLayout" + EOS();
            }
        }
        result += mSpaceManager.getSpace() + "GVM::RHI::PipelineLayout pipelineLayout = this->mDevice->createPipelineLayout({.label = \"" + name + "PipelineLayout\", .bindGroupLayouts = bindGroupLayouts" + argumentLayout + "})" + EOS();
        result += mSpaceManager.getSpace() + "this->pipelineDescriptor.label = \"" + name + "RenderPipeline\"" + EOS();
        result += mSpaceManager.getSpace() + "this->pipelineDescriptor.layout = pipelineLayout" + EOS();
        return result;
    }

    bool CPPVisitor::TraverseCXXRecordDecl(clang::CXXRecordDecl *decl)
    {
        if (hasError())
        {
            return false;
        }
        if (decl == nullptr)
        {
            return true;
        }
        if (!VisitCXXRecordDecl(decl) || hasError())
        {
            return false;
        }
        if (mReplacedWholeDecls.contains(decl))
        {
            return true;
        }
        // Traverse child declarations only when the record was not replaced as a single source range.
        for (clang::Decl *child : decl->decls())
        {
            if (!TraverseDecl(child) || hasError())
            {
                return false;
            }
        }
        return true;
    }

    bool CPPVisitor::VisitCXXRecordDecl(clang::CXXRecordDecl *decl)
    {
        if (hasError())
        {
            return false;
        }
        if (isFromExcludedFile(decl->getLocation()) || isTopLevel(decl) == false)
        {
            return true;
        }
        const bool isPartialSpec = llvm::isa<clang::ClassTemplatePartialSpecializationDecl>(decl);
        const auto *fullSpec = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(decl);
        if (fullSpec != nullptr && !isPartialSpec && !fullSpec->isExplicitSpecialization())
        {
            return true;
        }
        if (isPartialSpec || decl->getDescribedClassTemplate() != nullptr)
        {
            if (decl->isThisDeclarationADefinition() && !checkUGLDerivedClass(decl))
            {
                rewriteRewritableHostFields(decl);
                if (hasError()) { return false; }
                if (const auto resources = emitGraphTemplateResourceVisitor(*decl); !resources.empty())
                {
                    Rewriter->InsertText(decl->getBraceRange().getEnd(), resources, false);
                }
            }
            return !hasError();
        }
        if (checkUGLDerivedClass(decl) || recordUsesDirectShaderResourceHandles(decl) ||
            (decl->isThisDeclarationADefinition() && isArgumentRecord(*decl)))
        {
            auto result = NewLine() + replaceUGLClass(decl);
            if (hasError()) { return false; }
            if (const auto resources = emitGraphResourceVisitor(*decl); !resources.empty())
            {
                const size_t closeBrace = result.rfind('}');
                if (closeBrace != std::string::npos)
                {
                    result.insert(closeBrace, resources);
                }
            }
            if (hasError()) { return false; }
            Rewriter->ReplaceText(decl->getSourceRange(), result);
            mReplacedWholeDecls.insert(decl);
        }
        else if (decl->isThisDeclarationADefinition())
        {
            rewriteRewritableHostFields(decl);
            if (hasError()) { return false; }
            for (const auto *method : decl->methods())
            {
                if (method->isUserProvided() && method->hasBody() && !method->isOutOfLine() &&
                    isGraphSubgraphMethod(*method))
                {
                    auto rewritten = generateFunctionDefinition(method);
                    if (hasError()) { return false; }
                    Rewriter->ReplaceText(method->getSourceRange(), rewritten);
                    mReplacedWholeDecls.insert(method);
                }
            }
            if (const auto resources = emitGraphResourceVisitor(*decl); !resources.empty())
            {
                Rewriter->InsertText(decl->getBraceRange().getEnd(), resources, false);
            }
        }
        return !hasError();
    }
    bool CPPVisitor::TraverseClassTemplateDecl(clang::ClassTemplateDecl *decl)
    {
        if (hasError())
        {
            return false;
        }
        if (decl == nullptr || isFromExcludedFile(decl->getLocation()) || isTopLevel(decl) == false)
        {
            return clang::RecursiveASTVisitor<CPPVisitor>::TraverseClassTemplateDecl(decl);
        }

        clang::CXXRecordDecl *templatedDecl = decl->getTemplatedDecl();
        if (shouldEmitUGLTemplateSpecializationBundle(templatedDecl))
        {
            auto result = NewLine() + replaceUGLTemplateSpecializationBundle(decl, templatedDecl);
            if (hasError()) { return false; }
            Rewriter->ReplaceText(decl->getSourceRange(), result);
            return true;
        }
        for (const auto *specializationDecl : decl->specializations())
        {
            if (shouldMaterializeTemplateSpecialization(specializationDecl))
            {
                auto result = NewLine() + replacePlainTemplateSpecializationBundle(decl, templatedDecl);
                if (hasError()) { return false; }
                Rewriter->ReplaceText(decl->getSourceRange(), result);
                return true;
            }
        }

        return clang::RecursiveASTVisitor<CPPVisitor>::TraverseClassTemplateDecl(decl);
    }
    bool CPPVisitor::TraverseFunctionDecl(clang::FunctionDecl *decl)
    {
        if (hasError())
        {
            return false;
        }
        if (decl == nullptr || mReplacedWholeDecls.contains(decl))
        {
            return true;
        }
        if (!VisitFunctionDecl(decl) || hasError())
        {
            return false;
        }
        if (mReplacedWholeDecls.contains(decl))
        {
            return true;
        }
        return clang::RecursiveASTVisitor<CPPVisitor>::TraverseFunctionDecl(decl);
    }

    bool CPPVisitor::TraverseCXXMethodDecl(clang::CXXMethodDecl *decl)
    {
        if (hasError())
        {
            return false;
        }
        if (decl == nullptr || mReplacedWholeDecls.contains(decl))
        {
            return true;
        }
        if (!VisitFunctionDecl(decl) || hasError())
        {
            return false;
        }
        if (mReplacedWholeDecls.contains(decl))
        {
            return true;
        }
        return clang::RecursiveASTVisitor<CPPVisitor>::TraverseCXXMethodDecl(decl);
    }

    bool CPPVisitor::VisitFunctionDecl(clang::FunctionDecl *decl)
    {
        if (hasError())
        {
            return false;
        }
        if (mReplacedWholeDecls.contains(decl))
        {
            return true;
        }
        if (auto *method = llvm::dyn_cast<clang::CXXMethodDecl>(decl);
            method != nullptr && method->isOutOfLine() && method->hasBody() && !isFromExcludedFile(method->getLocation()) &&
            (checkDerivedClassByName(method->getParent(), mUGLComputeClassBaseName) || checkDerivedClassByName(method->getParent(), mUGLRenderClassBaseName)) &&
            (method->getNameAsString() == mUGLComputeShaderFunctionName || method->getNameAsString() == mUGLVertexShaderFunctionName ||
             method->getNameAsString() == mUGLFragmentShaderFunctionName))
        {
            auto range = method->getSourceRange();
            if (method->getNumTemplateParameterLists() != 0)
            {
                range.setBegin(method->getTemplateParameterList(0)->getTemplateLoc());
            }
            Rewriter->ReplaceText(range, "");
            mReplacedWholeDecls.insert(decl);
            return true;
        }
        if (isFromExcludedFile(decl->getLocation()) || isTopLevel(decl) == false)
        {
            return true;
        }

        if (llvm::isa<clang::CXXMethodDecl>(decl) || llvm::isa<clang::CXXConstructorDecl>(decl) || llvm::isa<clang::CXXDestructorDecl>(decl))
        {
            return true;
        }
        auto result = generateFunctionDefinition(decl);
        if (hasError()) { return false; }
        result += emitGraphEntry(*decl);
        if (hasError()) { return false; }
        clang::SourceRange bodyRange = decl->getSourceRange();
        Rewriter->ReplaceText(bodyRange, result);
        mReplacedWholeDecls.insert(decl);

        return true;
    }

    bool CPPVisitor::VisitVarDecl(clang::VarDecl *decl)
    {
        if (hasError())
        {
            return false;
        }
        if (isFromExcludedFile(decl->getLocation()))
        {
            return true;
        }
        CPPPixelLocalAnalysis(*this).validateAttachmentValueObjectVar(decl);
        if (hasError()) { return false; }
        if (decl->isFileVarDecl() || decl->isStaticDataMember())
        {
            auto result = translateVarDecl(decl);
            if (hasError()) { return false; }
            clang::SourceRange bodyRange = decl->getSourceRange();
            Rewriter->ReplaceText(bodyRange, result);
        }
        return !hasError();
    }
    bool CPPVisitor::VisitTypedefNameDecl(clang::TypedefNameDecl *decl)
    {
        if (hasError())
        {
            return false;
        }
        if (isFromExcludedFile(decl->getLocation()))
        {
            return true;
        }
        auto rewritten = BaseASTVisitor::VisitTypedefNameDecl(decl);
        if (hasError()) { return false; }
        Rewriter->ReplaceText(decl->getSourceRange(), rewritten);
        return true;
    }

    std::string CPPVisitor::replaceUGLFrameBufferClass(const clang::CXXRecordDecl *decl)
    {
        const std::string keyword = decl->isClass() ? "class" : "struct";
        const std::string name = getRecordVariantLabel(decl);
        validateFrameBufferFields(decl, name);
        if (hasError())
        {
            return {};
        }

        std::string result;
        result += mSpaceManager.getSpace() + keyword + " " + name + NewLine();
        result += enterScope();
        result += emitNestedRecords(decl);
        result += generateRecordDataMembers(decl);

        {
            auto fields = getAllFieldFromRecord(decl);
            std::vector<clang::FieldDecl *> colorAttachmentFields;
            clang::FieldDecl *depthAttachmentField = nullptr;
            for (auto *f : fields)
            {
                if (checkTypeCanonicalName(f->getType(), mUGLColorAttachmentName) ||
                    checkTypeCanonicalName(f->getType(), mUGLPixelLocalColorAttachmentName))
                {
                    colorAttachmentFields.emplace_back(f);
                }
                else if (checkTypeCanonicalName(f->getType(), mUGLDepthAttachmentName) ||
                         checkTypeCanonicalName(f->getType(), mUGLPixelLocalDepthAttachmentName))
                {
                    if (depthAttachmentField != nullptr)
                    {
                        reportError(f, "FrameBuffer \"" + name + "\" can not contain more than one depth attachment.");
                        return {};
                    }
                    depthAttachmentField = f;
                }
            }
            result += mSpaceManager.getSpace() + "GVM::RHI::RenderPassDescriptor getRenderPassDescriptor() const" + NewLine();
            result += enterScope();
            result += mSpaceManager.getSpace() + "GVM::RHI::RenderPassDescriptor descriptor" + EOS();
            std::vector<std::string> colorExprs;
            colorExprs.reserve(colorAttachmentFields.size());
            for (auto *colorField : colorAttachmentFields)
            {
                colorExprs.emplace_back("(GVM::RHI::RenderPassColorAttachment)this->" + colorField->getNameAsString());
            }
            result += mSpaceManager.getSpace() + "descriptor.colorAttachments = {" + stringJoin(colorExprs, ", ") + "}" + EOS();
            for (size_t i = 0; i < colorAttachmentFields.size(); ++i)
            {
                auto *colorField = colorAttachmentFields[i];
                if (checkTypeCanonicalName(colorField->getType(), mUGLPixelLocalColorAttachmentName))
                {
                    result += mSpaceManager.getSpace() + "descriptor.colorAttachments[" + std::to_string(i) + "].loadOp = " + CPPPixelLocalAnalysis(*this).resolveLoadOp(colorField) + EOS();
                    result += mSpaceManager.getSpace() + "descriptor.colorAttachments[" + std::to_string(i) + "].storeOp = " + CPPPixelLocalAnalysis(*this).resolveStoreOp(colorField) + EOS();
                }
            }
            if (depthAttachmentField != nullptr)
            {
                result += mSpaceManager.getSpace() + "descriptor.depthStencilAttachment = (GVM::RHI::RenderPassDepthStencilAttachment)this->" + depthAttachmentField->getNameAsString() + EOS();
                if (checkTypeCanonicalName(depthAttachmentField->getType(), mUGLPixelLocalDepthAttachmentName))
                {
                    result += mSpaceManager.getSpace() + "descriptor.depthStencilAttachment.depthLoadOp = " + CPPPixelLocalAnalysis(*this).resolveLoadOp(depthAttachmentField) + EOS();
                    result += mSpaceManager.getSpace() + "descriptor.depthStencilAttachment.depthStoreOp = " + CPPPixelLocalAnalysis(*this).resolveStoreOp(depthAttachmentField) + EOS();
                }
            }
            result += mSpaceManager.getSpace() + "return descriptor" + EOS();
            result += quitScope();
        }


        // 我们还需要处理成员函数
        for (auto *method : decl->methods())
        {
            if (!method->isCopyAssignmentOperator() && !method->isMoveAssignmentOperator() && !llvm::isa<clang::CXXConstructorDecl>(method) && !llvm::isa<clang::CXXDestructorDecl>(method) && method->hasBody())
            {
                result += generateFunctionDefinition(method);
            }
        }
        result += endClass();
        return result;
    }
    std::string CPPVisitor::replaceUGLBindGroupClass(const clang::CXXRecordDecl *decl)
    {
        CPPTypeConvertor hbgTypeConvertor(true);
        const std::string keyword = decl->isClass() ? "class" : "struct";
        const std::string name = getRecordVariantLabel(decl);

        std::string result;
        result += mSpaceManager.getSpace() + keyword + " " + name + ": public GVM::RHI::RefCountedObject" + NewLine();
        result += enterScope();
        result += emitNestedRecords(decl);
        result += generateRecordDataMembers(decl, &hbgTypeConvertor);
        result += mSpaceManager.getSpace() + "GVM::RHI::Device mDevice" + EOS();
        result += mSpaceManager.getSpace() + "GVM::RHI::BindGroupLayout mBindGroupLayout" + EOS();
        result += mSpaceManager.getSpace() + "GVM::RHI::BindGroup mBindGroup" + EOS();
        {
            auto createFunc = requireCreateMethod(decl, "BindGroup");
            if (createFunc == nullptr || hasError()) { return {}; }
            auto baseBindings = resolveBaseShaderResourceBindings(decl, createFunc);
            if (hasError()) { return {}; }
            applyPreparedBindGroupBindings(*decl, baseBindings);
            if (hasError()) { return {}; }
            const auto textureSampleTypeExpr = [](BaseShaderTextureSampleType sampleType) -> const char * {
                static constexpr std::array<const char *, 5> kNames = {
                    "", "GVM::RHI::TextureSampleType::Float", "GVM::RHI::TextureSampleType::Sint",
                    "GVM::RHI::TextureSampleType::Uint", "GVM::RHI::TextureSampleType::Depth"
                };
                const size_t idx = static_cast<size_t>(sampleType);
                return idx < kNames.size() ? kNames[idx] : "";
            };
            const auto textureViewDimensionExpr = [](BaseShaderTextureDimension dimension) -> const char * {
                static constexpr std::array<const char *, 4> kNames = {
                    "", "GVM::RHI::TextureViewDimension::e2D", "GVM::RHI::TextureViewDimension::e2DArray",
                    "GVM::RHI::TextureViewDimension::e3D"
                };
                const size_t idx = static_cast<size_t>(dimension);
                return idx < kNames.size() ? kNames[idx] : "";
            };
            for (const auto &baseBinding : baseBindings)
            {
                if (baseBinding.kind != BaseShaderResourceKind::UniformBuffer &&
                    baseBinding.kind != BaseShaderResourceKind::StorageBuffer &&
                    baseBinding.kind != BaseShaderResourceKind::SampledTexture &&
                    baseBinding.kind != BaseShaderResourceKind::StorageTexture &&
                    baseBinding.kind != BaseShaderResourceKind::Sampler)
                {
                    reportError(baseBinding.fieldDecl, "BindGroup \"" + name + "\" contains unsupported field type \"" + baseBinding.resourceTypeName + "\" on field \"" + baseBinding.fieldDecl->getNameAsString() + "\".");
                    return {};
                }
            }

            if (functionRequiresDeletedDefinition(createFunc))
            {
                result += generateDeletedFunctionDeclaration(createFunc, "create");
            }
            else
            {
                result += generateFunctionSignature(createFunc, "create", "const", &hbgTypeConvertor);
                result += enterScope();
                const auto sp = [&]() { return mSpaceManager.getSpace(); };
                for (unsigned i = 0; i < createFunc->getNumParams(); ++i)
                {
                    const std::string paramName = createFunc->getParamDecl(i)->getNameAsString();
                    result += sp() + "this->" + paramName + " = " + paramName + EOS();
                }
                result += generateFunctionBody(createFunc);

                const std::string visibilityExpr = inferBindGroupVisibilityExpr(decl);
                result += sp() + "GVM::RHI::BindGroupLayoutDescriptor bindGroupLayoutDescriptor" + EOS();
                result += sp() + "bindGroupLayoutDescriptor.label = \"" + name + "BindGroupLayout\"" + EOS();
                result += sp() + "eastl::vector<GVM::RHI::BindGroupLayoutEntry> layoutEntry(" + std::to_string(baseBindings.size()) + ")" + EOS();
                for (size_t i = 0; i < baseBindings.size(); ++i)
                {
                    const auto &b = baseBindings[i];
                    const std::string prefix = sp() + "layoutEntry[" + std::to_string(i) + "].";
                    result += prefix + "binding = " + std::to_string(b.bindingIndex) + EOS();
                    result += prefix + "visibility = " + visibilityExpr + EOS();
                    if (b.kind == BaseShaderResourceKind::UniformBuffer || b.kind == BaseShaderResourceKind::StorageBuffer)
                    {
                        const bool isUniform = b.kind == BaseShaderResourceKind::UniformBuffer;
                        result += prefix + "buffer.type = " + (isUniform ? "GVM::RHI::BufferBindingType::Uniform" : "GVM::RHI::BufferBindingType::Storage") + EOS();
                        result += prefix + "buffer.access = " + ((isUniform || b.access == BaseShaderResourceAccess::ReadOnly) ? "GVM::RHI::StorageBufferAccess::ReadOnly" : "GVM::RHI::StorageBufferAccess::ReadWrite") + EOS();
                    }
                    else if (b.kind == BaseShaderResourceKind::SampledTexture)
                    {
                        result += prefix + "texture.sampleType = " + textureSampleTypeExpr(b.sampleType) + EOS();
                        result += prefix + "texture.viewDimension = " + textureViewDimensionExpr(b.dimension) + EOS();
                    }
                    else if (b.kind == BaseShaderResourceKind::StorageTexture)
                    {
                        result += prefix + "storageTexture.access = GVM::RHI::StorageTextureAccess::ReadWrite" + EOS();
                        result += prefix + "storageTexture.viewDimension = " + textureViewDimensionExpr(b.dimension) + EOS();
                        result += prefix + "storageTexture.format = " + generateTypeCanonicalName(b.elementType, &hbgTypeConvertor) + EOS();
                    }
                    else
                    {
                        result += prefix + "sampler.type = GVM::RHI::SamplerBindingType::Filtering" + EOS();
                    }
                }
                result += sp() + "bindGroupLayoutDescriptor.entries = layoutEntry" + EOS();
                result += sp() + "this->mBindGroupLayout = this->mDevice->createBindGroupLayout(bindGroupLayoutDescriptor)" + EOS();
                result += sp() + "GVM::RHI::BindGroupDescriptor bindGroupDescriptor" + EOS();
                result += sp() + "bindGroupDescriptor.label = \"" + name + "BindGroup\"" + EOS();
                result += sp() + "bindGroupDescriptor.layout = this->mBindGroupLayout" + EOS();
                result += sp() + "eastl::vector<GVM::RHI::BindGroupEntry> bindgroupEntry(" + std::to_string(baseBindings.size()) + ")" + EOS();
                for (size_t i = 0; i < baseBindings.size(); ++i)
                {
                    const auto &b = baseBindings[i];
                    const char *target = (b.kind == BaseShaderResourceKind::UniformBuffer || b.kind == BaseShaderResourceKind::StorageBuffer)
                        ? "buffer" : (b.kind == BaseShaderResourceKind::Sampler ? "sampler" : "textureView");
                    result += sp() + "bindgroupEntry[" + std::to_string(i) + "].binding = " + std::to_string(b.bindingIndex) + EOS();
                    result += sp() + "bindgroupEntry[" + std::to_string(i) + "]." + target + " = " + b.fieldDecl->getNameAsString() + EOS();
                }
                result += sp() + "bindGroupDescriptor.entries = bindgroupEntry" + EOS();
                result += sp() + "this->mBindGroup = this->mDevice->createBindGroup(bindGroupDescriptor)" + EOS();
                result += quitScope();
            }
        }


        for (auto *method : decl->methods())
        {
            if (checkAttibuteByName(method, mUGLCTORName) == false && method->hasBody())
            {
                result += generateFunctionDefinition(method);
            }
        }
        result += endClass();
        return result;
    }
    std::string CPPVisitor::replaceUGLRenderClass(const clang::CXXRecordDecl *decl)
    {
        CPPTypeConvertor hTypeConvertor(isArgumentRecord(*decl));
        const std::string keyword = decl->isClass() ? "class" : "struct";
        const std::string name = getRecordVariantLabel(decl);
        const bool isPixelLocalRenderClass = checkDerivedClassByName(decl, mUGLPixelLocalRenderClassBaseName);
        std::string result;
        result += mSpaceManager.getSpace() + keyword + " " + name + " : public " + std::string(isPixelLocalRenderClass ? "GVM::Core::IPixelLocalRenderClass" : "GVM::Core::IRenderClass") + ", public GVM::RHI::RefCountedObject" + NewLine();
        result += enterScope();

        std::vector<clang::Decl *> extraDecls;
        result += emitNestedRecords(decl, &extraDecls);
        result += generateRecordDataMembers(decl, &hTypeConvertor);
        BindGroupInfoMap bindGroupInfoMap;
        auto shaderVertexFunc = getMethodFromClass(decl, mUGLVertexShaderFunctionName, makeVertexShaderMethodLookupOptions());
        if (hasError()) { return {}; }
        auto pixelMethod = getMethodFromClass(decl, mUGLPixelShaderFunctionName, makeFragmentShaderMethodLookupOptions(std::nullopt));
        if (hasError()) { return {}; }
        auto rasterFragmentMethod = getMethodFromClass(decl, mUGLFragmentShaderFunctionName, makeFragmentShaderMethodLookupOptions(shaderVertexFunc != nullptr ? std::optional<clang::QualType>(shaderVertexFunc->getReturnType()) : std::nullopt));
        if (hasError()) { return {}; }
        auto createFunc = requireCreateMethod(decl, "RenderClass");
        if (createFunc == nullptr || hasError()) { return {}; }
        validateShaderClassEntryMethodList(*this,
                                           decl,
                                           isPixelLocalRenderClass ? "PixelLocalRenderClass" : "RenderClass",
                                           isPixelLocalRenderClass ? std::vector<std::string_view>{mUGLPixelShaderFunctionName}
                                                                   : std::vector<std::string_view>{mUGLVertexShaderFunctionName,
                                                                                              mUGLFragmentShaderFunctionName},
                                           isPixelLocalRenderClass ? std::vector<const clang::CXXMethodDecl *>{pixelMethod}
                                                                   : std::vector<const clang::CXXMethodDecl *>{shaderVertexFunc,
                                                                                                               rasterFragmentMethod},
                                           isPixelLocalRenderClass ? mUGLPixelShaderFunctionName : mUGLFragmentShaderFunctionName);
        if (hasError()) { return {}; }

        {
            if (isPixelLocalRenderClass)
            {
                if (shaderVertexFunc != nullptr || rasterFragmentMethod != nullptr)
                {
                    reportError(decl, "PixelLocalRenderClass \"" + name + "\" is pixel-only. Use IRenderClass for raster vertex()/fragment() producers in pixelLocalPass(...).");
                    return {};
                }
                if (pixelMethod == nullptr)
                {
                    reportError(decl, "PixelLocalRenderClass \"" + name + "\" must declare pixel(...).");
                    return {};
                }
            }
            else
            {
                if (shaderVertexFunc == nullptr)
                {
                    reportError(decl, "RenderClass \"" + name + "\" is missing required shader entry method \"" + std::string(mUGLVertexShaderFunctionName) + "(...)\".");
                    return {};
                }
                if (pixelMethod != nullptr)
                {
                    reportError(pixelMethod, "RenderClass \"" + name + "\" declares pixel-local entry \"pixel(...)\" but does not derive from UGL::IPixelLocalRenderClass.");
                    return {};
                }
            }
            CPPPixelLocalAnalysis(*this).validateInputAndReadUsage(decl, isPixelLocalRenderClass ? pixelMethod : nullptr);
            if (hasError()) { return {}; }
            validateShaderClassBindGroupSlots(decl, createFunc, "RenderClass");
            if (hasError()) { return {}; }
            bindGroupInfoMap = createBindGroupInfoMap(decl, 0);
            if (hasError()) { return {}; }
        }
        if (shaderVertexFunc != nullptr)
        {
            result += buildEmbeddedShaderArtifactMember("vertexShaderArtifact", decl, shaderVertexFunc, bindGroupInfoMap, getCurrentTemplateSubstitutionContext());
            if (hasError()) { return {}; }
        }
        auto fragmentMethod = rasterFragmentMethod != nullptr ? rasterFragmentMethod : pixelMethod;
        const bool isPixelOnlyOperation = isPixelLocalRenderClass && pixelMethod != nullptr && fragmentMethod == pixelMethod;
        if (fragmentMethod != nullptr)
        {
            result += buildEmbeddedShaderArtifactMember("fragmentShaderArtifact", decl, fragmentMethod, bindGroupInfoMap, getCurrentTemplateSubstitutionContext());
            if (hasError()) { return {}; }
        }

        {
            if (functionRequiresDeletedDefinition(createFunc))
            {
                result += NewLine() + generateDeletedFunctionDeclaration(createFunc, "create");
            }
            else
            {
                const std::string userCreateBody = generateFunctionBody(createFunc);
                const std::string argumentLayout = generateArgumentLayout(*decl);
                result += NewLine() + generateFunctionSignature(createFunc, "create", "", &hTypeConvertor);
                result += enterScope();
                std::vector<std::pair<std::string, std::string>> shaderModules;
                if (shaderVertexFunc != nullptr)
                {
                    shaderModules.emplace_back("vertexShader", name + "VertexShader|vertexShaderArtifact");
                }
                if (fragmentMethod != nullptr)
                {
                    shaderModules.emplace_back("fragmentShader", name + "FragmentShader|fragmentShaderArtifact");
                }
                result += emitShaderClassCreatePrologue(name, createFunc, bindGroupInfoMap, argumentLayout, shaderModules);
                result += mSpaceManager.getSpace() + "this->pipelineDescriptor.fragment = {}" + EOS();
                result += mSpaceManager.getSpace() + "this->pipelineDescriptor.depthStencil = {}" + EOS();
                result += mSpaceManager.getSpace() + "this->pipelineDescriptor.primitive.topology = GVM::RHI::PrimitiveTopology::TriangleList" + EOS();
                result += mSpaceManager.getSpace() + "this->pipelineDescriptor.primitive.stripIndexFormat = GVM::RHI::IndexFormat::Undefined" + EOS();
                result += mSpaceManager.getSpace() + "this->pipelineDescriptor.primitive.frontFace = GVM::RHI::FrontFace::CW" + EOS();
                result += mSpaceManager.getSpace() + "this->pipelineDescriptor.primitive.cullMode = GVM::RHI::CullMode::None" + EOS();
                if (shaderVertexFunc != nullptr)
                {
                    result += mSpaceManager.getSpace() + "GVM::RHI::VertexState vertexState = {.module = this->vertexShader, .entryPoint = \"vertexMain\"}" + EOS();
                    if (auto param = getParamFromFunctionWithAttribute(shaderVertexFunc, getUGLAttributeVertexInputNameByIndex(0)))
                    {
                        bool pushedVertexInputContext = false;
                        if (const auto *vertexInputRecord = getUnqualifiedType(param->getType())->getAsCXXRecordDecl())
                        {
                            if (const auto *specializationDecl = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(vertexInputRecord);
                                specializationDecl != nullptr && specializationDecl->getSpecializedTemplate() != nullptr)
                            {
                                pushTemplateSubstitutionContext(specializationDecl);
                                pushedVertexInputContext = true;
                            }
                        }
                        auto vertexLayoutInfos = getValidatedVertexAttributeLayout(param, name);
                        if (hasError())
                        {
                            if (pushedVertexInputContext) { popTemplateSubstitutionContext(); }
                            return {};
                        }
                        const std::string hostVertexTypeName = generateTypeCanonicalName(param->getType(), &hTypeConvertor);
                        result += mSpaceManager.getSpace() + "vertexState.buffers.resize(1)" + EOS();
                        result += mSpaceManager.getSpace() + "vertexState.buffers[0].arrayStride = sizeof(" + hostVertexTypeName + ")" + EOS();
                        result += mSpaceManager.getSpace() + "vertexState.buffers[0].attributes.resize(" + std::to_string(vertexLayoutInfos.size()) + ")" + EOS();

                        for (size_t i = 0; i < vertexLayoutInfos.size(); ++i)
                        {
                            const auto &vertexLayoutInfo = vertexLayoutInfos[i];
                            auto vertexField = vertexLayoutInfo.fieldDecl;
                            std::string formatError;
                            const auto formatExpr = resolveHostVertexFormatExpr(generateTypeCanonicalName(vertexField->getType()), formatError);
                            if (!formatExpr.has_value())
                            {
                                reportError(vertexField, formatError);
                                if (pushedVertexInputContext) { popTemplateSubstitutionContext(); }
                                return {};
                            }
                            result += mSpaceManager.getSpace() + "vertexState.buffers[0].attributes[" + std::to_string(i) + "].format = " + *formatExpr + EOS();
                            result += mSpaceManager.getSpace() + "vertexState.buffers[0].attributes[" + std::to_string(i) + "].offset = offsetof(" + hostVertexTypeName + ", " + vertexField->getNameAsString() + ")" + EOS();
                            result += mSpaceManager.getSpace() + "vertexState.buffers[0].attributes[" + std::to_string(i) + "].shaderLocation = " + std::to_string(vertexLayoutInfo.shaderLocation) + EOS();
                        }
                        if (pushedVertexInputContext)
                        {
                            popTemplateSubstitutionContext();
                        }
                    }
                    result += mSpaceManager.getSpace() + "this->pipelineDescriptor.vertex = vertexState" + EOS();
                }

                if (fragmentMethod != nullptr)
                {
                    const auto *vertexFunction = shaderVertexFunc;
                    const auto *vertexOutputRecord = vertexFunction == nullptr ? nullptr : getUnqualifiedType(vertexFunction->getReturnType())->getAsCXXRecordDecl();
                    if (vertexOutputRecord != nullptr)
                    {
                        for (unsigned paramIndex = 0; paramIndex < fragmentMethod->getNumParams(); ++paramIndex)
                        {
                            const auto *fragmentParam = fragmentMethod->getParamDecl(paramIndex);
                            if (!getAllAttributes(fragmentParam).empty())
                            {
                                continue;
                            }

                            const auto *fragmentInputRecord = getUnqualifiedType(fragmentParam->getType())->getAsCXXRecordDecl();
                            if (fragmentInputRecord == nullptr || checkDerivedClassByName(fragmentInputRecord, mUGLFrameBufferBaseName))
                            {
                                continue;
                            }

                            validateVertexFragmentVaryingContract(vertexOutputRecord, fragmentInputRecord, name);
                        }
                    }

                    std::vector<clang::FieldDecl *> allFields;
                    const auto *rtRecord = getUnqualifiedType(fragmentMethod->getReturnType())->getAsCXXRecordDecl();
                    const clang::CXXRecordDecl *rtLayoutRecord = rtRecord;
                    bool pushedRenderTargetContext = false;
                    if (rtRecord != nullptr)
                    {
                        if (const auto *specializationDecl = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(rtRecord);
                            specializationDecl != nullptr && specializationDecl->getSpecializedTemplate() != nullptr)
                        {
                            pushTemplateSubstitutionContext(specializationDecl);
                            rtLayoutRecord = specializationDecl->getSpecializedTemplate()->getTemplatedDecl();
                            pushedRenderTargetContext = true;
                        }
                        validateRenderTargetRecord(rtLayoutRecord, name);
                        if (hasError())
                        {
                            if (pushedRenderTargetContext) { popTemplateSubstitutionContext(); }
                            return {};
                        }
                        allFields = getAllFieldFromRecord(rtLayoutRecord);
                    }
                    else
                    {
                        reportError(fragmentMethod, "RenderClass \"" + name + "\"'s RT is not described in a structure.");
                        return {};
                    }
                    CPPPixelLocalAnalysis pixelLocalAnalysis(*this);
                    const bool renderTargetUsesPixelLocalAttachments = pixelLocalAnalysis.renderTargetHasPixelLocalAttachment(rtLayoutRecord);
                    const bool shouldAnalyzePixelLocalWrites = isPixelLocalRenderClass || renderTargetUsesPixelLocalAttachments;
                    const PixelLocalFieldAnalysis::RenderTargetWriteFieldAnalysis renderTargetWriteAnalysis =
                        shouldAnalyzePixelLocalWrites ? PixelLocalFieldAnalysis::collectRenderTargetWriteFieldAnalysis(fragmentMethod, rtLayoutRecord) : PixelLocalFieldAnalysis::RenderTargetWriteFieldAnalysis{};
                    const bool shouldConstrainPixelLocalColorWrites =
                        shouldAnalyzePixelLocalWrites && !renderTargetWriteAnalysis.conservativeAllWrites;
                    PixelLocalAttachmentAccessMask pixelLocalAttachmentAccess = {};
                    if (isPixelLocalRenderClass)
                    {
                        pixelLocalAnalysis.accumulateReadAccess(fragmentMethod, pixelLocalAttachmentAccess);
                        pixelLocalAnalysis.accumulateWriteAccess(rtLayoutRecord, renderTargetWriteAnalysis, isPixelOnlyOperation, pixelLocalAttachmentAccess);
                        pixelLocalAnalysis.validateEntryAccess(fragmentMethod, pixelLocalAttachmentAccess, renderTargetWriteAnalysis);
                    }
                    else if (renderTargetUsesPixelLocalAttachments)
                    {
                        pixelLocalAnalysis.accumulateWriteAccess(rtLayoutRecord, renderTargetWriteAnalysis, false, pixelLocalAttachmentAccess);
                    }
                    if (hasError())
                    {
                        if (pushedRenderTargetContext) { popTemplateSubstitutionContext(); }
                        return {};
                    }
                    result += mSpaceManager.getSpace() + "GVM::RHI::FragmentState fragmentState" + EOS();
                    result += mSpaceManager.getSpace() + "fragmentState.module = this->fragmentShader" + EOS();
                    result += mSpaceManager.getSpace() + "fragmentState.entryPoint = \"fragmentMain\"" + EOS();


                    const clang::FieldDecl *depthAttachmentField = nullptr;
                    std::vector<clang::FieldDecl *> colorAttachmentFields;
                    for (auto *field : allFields)
                    {
                        if (checkTypeCanonicalName(field->getType(), mUGLDepthAttachmentName) || checkTypeCanonicalName(field->getType(), mUGLPixelLocalDepthAttachmentName))
                        {
                            depthAttachmentField = field;
                        }
                        else
                        {
                            colorAttachmentFields.push_back(field);
                        }
                    }

                    result += mSpaceManager.getSpace() + "fragmentState.targets.resize(" + std::to_string(colorAttachmentFields.size()) + ")" + EOS();
                    for (size_t colorTargetIndex = 0; colorTargetIndex < colorAttachmentFields.size(); ++colorTargetIndex)
                    {
                        auto *field = colorAttachmentFields[colorTargetIndex];
                        const std::string targetPrefix = mSpaceManager.getSpace() + "fragmentState.targets[" + std::to_string(colorTargetIndex) + "].";
                        const clang::QualType colorFormatType = requireAttachmentTemplateType(field, "RenderClass \"" + name + "\" render target", rtLayoutRecord->getQualifiedNameAsString());
                        if (colorFormatType.isNull() || hasError())
                        {
                            return {};
                        }
                        result += targetPrefix + "format = " + generateTypeCanonicalName(colorFormatType, &hTypeConvertor) + EOS();
                        if (checkTypeCanonicalName(field->getType(), mUGLPixelLocalColorAttachmentName))
                        {
                            result += targetPrefix + "pixelLocal = true" + EOS();
                        }
                        if (shouldConstrainPixelLocalColorWrites && !renderTargetWriteAnalysis.fields.contains(field->getNameAsString()))
                        {
                            result += targetPrefix + "writeMask = GVM::RHI::ColorWriteMask::None" + EOS();
                        }
                    }
                    result += mSpaceManager.getSpace() + "GVM::RHI::DepthStencilState depthStencilState = {}" + EOS();
                    if (depthAttachmentField != nullptr)
                    {
                        const bool isPixelLocalDepthAttachment = checkTypeCanonicalName(depthAttachmentField->getType(), mUGLPixelLocalDepthAttachmentName);
                        const clang::QualType depthFormatType = requireAttachmentTemplateType(depthAttachmentField, "RenderClass \"" + name + "\" render target", rtLayoutRecord->getQualifiedNameAsString());
                        if (depthFormatType.isNull() || hasError())
                        {
                            return {};
                        }
                        const std::string depthFormat = generateTypeCanonicalName(depthFormatType, &hTypeConvertor);
                        if (isPixelOnlyOperation)
                        {
                            result += mSpaceManager.getSpace() + "depthStencilState = {.format = " + depthFormat + "}" + EOS();
                        }
                        else
                        {
                            result += mSpaceManager.getSpace() + "depthStencilState = {.format = " + depthFormat + ", .depthTestEnabled = true, .depthWriteEnabled = true}" + EOS();
                        }
                        if (isPixelLocalDepthAttachment)
                        {
                            result += mSpaceManager.getSpace() + "depthStencilState.pixelLocal = true" + EOS();
                        }
                    }
                    result += mSpaceManager.getSpace() + "this->pipelineDescriptor.fragment = fragmentState" + EOS();
                    result += mSpaceManager.getSpace() + "this->pipelineDescriptor.depthStencil = depthStencilState" + EOS();
                    if (isPixelLocalRenderClass)
                    {
                        result += mSpaceManager.getSpace() + "this->pipelineDescriptor.pixelLocalAttachmentAccess.colorReadMask = " + std::to_string(pixelLocalAttachmentAccess.colorReadMask) + "ull" + EOS();
                        result += mSpaceManager.getSpace() + "this->pipelineDescriptor.pixelLocalAttachmentAccess.colorWriteMask = " + std::to_string(pixelLocalAttachmentAccess.colorWriteMask) + "ull" + EOS();
                        result += mSpaceManager.getSpace() + "this->pipelineDescriptor.pixelLocalAttachmentAccess.depthWrite = " + std::string(pixelLocalAttachmentAccess.depthWrite ? "true" : "false") + EOS();
                    }
                    if (pushedRenderTargetContext)
                    {
                        popTemplateSubstitutionContext();
                    }
                }
                result += userCreateBody;
                if (shaderVertexFunc != nullptr || isPixelLocalRenderClass)
                {
                    result += mSpaceManager.getSpace() + "this->pipeline = this->mDevice->createRenderPipeline(this->pipelineDescriptor)" + EOS();
                }
                result += quitScope();
            }
        }


        // 我们还需要处理成员函数
        for (auto *method : decl->methods())
        {
            if (checkAttibuteByName(method, mUGLCTORName) == false && method->hasBody() && checkFunctionName(method, mUGLFragmentShaderFunctionName) == false && checkFunctionName(method, mUGLPixelShaderFunctionName) == false && checkFunctionName(method, mUGLVertexShaderFunctionName) == false)
            {
                result += generateFunctionDefinition(method);
            }
        }
        result += generateArgumentMethods(*decl);
        result += endClass();
        return result;
    }
    std::string CPPVisitor::replaceUGLComputeClass(const clang::CXXRecordDecl *decl)
    {
        const UGLIR::Reflection *classInterface = requirePreparedClassInterface(*decl);
        if (classInterface == nullptr || hasError())
        {
            return {};
        }
        const auto workGroupSize = classInterface->workgroupSize;
        CPPTypeConvertor hTypeConvertor(isArgumentRecord(*decl));
        const std::string keyword = decl->isClass() ? "class" : "struct";
        const std::string name = getRecordVariantLabel(decl);
        std::string result;
        result += mSpaceManager.getSpace() + keyword + " " + name + " : public GVM::Core::IComputeClass, public GVM::RHI::RefCountedObject" + NewLine();
        result += enterScope();
        result += emitNestedRecords(decl);
        result += generateRecordDataMembers(decl, &hTypeConvertor);
        auto createFunc = requireCreateMethod(decl, "ComputeClass");
        if (createFunc == nullptr || hasError()) { return {}; }
        auto compFunc = getMethodFromClass(decl, mUGLComputeShaderFunctionName, makeComputeShaderMethodLookupOptions());
        if (hasError()) { return {}; }
        validateShaderClassEntryMethodList(*this, decl, "ComputeClass",
                                           std::vector<std::string_view>{mUGLComputeShaderFunctionName},
                                           std::vector<const clang::CXXMethodDecl *>{compFunc},
                                           mUGLComputeShaderFunctionName);
        if (hasError()) { return {}; }
        if (compFunc == nullptr)
        {
            reportError(decl, "ComputeClass \"" + name + "\" is missing required shader entry method \"" + std::string(mUGLComputeShaderFunctionName) + "(...)\".");
            return {};
        }
        validateShaderClassBindGroupSlots(decl, createFunc, "ComputeClass");
        if (hasError()) { return {}; }
        const BindGroupInfoMap bindGroupInfoMap = createBindGroupInfoMap(decl, 0);
        if (hasError()) { return {}; }

        result += buildEmbeddedShaderArtifactMember("computeShaderArtifact", decl, compFunc, bindGroupInfoMap, getCurrentTemplateSubstitutionContext());
        if (hasError()) { return {}; }

        if (functionRequiresDeletedDefinition(createFunc))
        {
            result += NewLine() + generateDeletedFunctionDeclaration(createFunc, "create");
        }
        else
        {
            const std::string userCreateBody = generateFunctionBody(createFunc);
            const std::string argumentLayout = generateArgumentLayout(*decl);
            result += NewLine() + generateFunctionSignature(createFunc, "create", "", &hTypeConvertor);
            result += enterScope();
            result += emitShaderClassCreatePrologue(name, createFunc, bindGroupInfoMap, argumentLayout,
                                                    {{"computeShader", name + "ComputeShader|computeShaderArtifact"}});
            result += mSpaceManager.getSpace() + "GVM::RHI::ComputeStageDescriptor computeDesp{}" + EOS();
            result += mSpaceManager.getSpace() + "computeDesp.module = this->computeShader" + EOS();
            result += mSpaceManager.getSpace() + "computeDesp.entryPoint = \"" + std::string(ComputeShaderEntryName) + "\"" + EOS();
            result += mSpaceManager.getSpace() + "computeDesp.workgroupX = " + std::to_string(workGroupSize[0]) + EOS();
            result += mSpaceManager.getSpace() + "computeDesp.workgroupY = " + std::to_string(workGroupSize[1]) + EOS();
            result += mSpaceManager.getSpace() + "computeDesp.workgroupZ = " + std::to_string(workGroupSize[2]) + EOS();
            result += mSpaceManager.getSpace() + "this->pipelineDescriptor.compute = computeDesp" + EOS();
            result += mSpaceManager.getSpace() + "this->workGroupX = " + std::to_string(workGroupSize[0]) + EOS();
            result += mSpaceManager.getSpace() + "this->workGroupY = " + std::to_string(workGroupSize[1]) + EOS();
            result += mSpaceManager.getSpace() + "this->workGroupZ = " + std::to_string(workGroupSize[2]) + EOS();
            result += userCreateBody;
            result += mSpaceManager.getSpace() + "this->pipeline = this->mDevice->createComputePipeline(this->pipelineDescriptor)" + EOS();
            result += quitScope();
        }

        for (auto *method : decl->methods())
        {
            if (checkAttibuteByName(method, mUGLCTORName) == false && method->hasBody() && checkFunctionName(method, mUGLComputeShaderFunctionName) == false)
            {
                result += generateFunctionDefinition(method);
            }
        }
        result += generateArgumentMethods(*decl);
        result += endClass();
        return result;
    }
    std::string CPPVisitor::replaceUGLRenderSetClass(const clang::CXXRecordDecl *decl)
    {
        std::string result;
        const std::string keyword = decl->isClass() ? "class" : "struct";
        const std::string name = getRecordVariantLabel(decl);

        if (auto *templateDecl = decl->getDescribedClassTemplate())
        {
            result += NewLine();
            result += generateTemplateParameters(templateDecl->getTemplateParameters());
        }

        result += mSpaceManager.getSpace() + keyword + " " + name + ": public GVM::Core::RenderSet" + NewLine();
        result += enterScope();
        result += emitNestedRecords(decl);
        result += generateRecordDataMembers(decl);

        auto fields = getAllFieldFromRecord(decl);
        applyPreparedRenderSetFields(*decl, fields);

        auto formatFieldList = [&](const std::vector<clang::FieldDecl *> &fieldDecls) -> std::string {
            std::vector<std::string> quoted;
            quoted.reserve(fieldDecls.size());
            for (const auto *field : fieldDecls)
            {
                quoted.emplace_back("\"" + field->getNameAsString() + "\"");
            }
            return stringJoin(quoted, ", ");
        };

        auto collectFieldsWithAttribute = [&](std::string_view attributeName) -> std::vector<clang::FieldDecl *> {
            std::vector<clang::FieldDecl *> matches;
            for (auto *field : fields)
            {
                if (checkAttibuteByName(field, attributeName))
                {
                    matches.emplace_back(field);
                }
            }
            return matches;
        };

        auto requireSingleRenderSetBufferField = [&](std::string_view attributeName, const std::string &friendlyName) -> clang::FieldDecl * {
            auto matches = collectFieldsWithAttribute(attributeName);
            if (matches.empty())
            {
                reportError(decl, "RenderSet \"" + name + "\" requires exactly one [[" + std::string(attributeName) + "]] field for its " + friendlyName + ".");
                return nullptr;
            }
            if (matches.size() > 1)
            {
                reportError(matches.front(), "RenderSet \"" + name + "\" requires exactly one [[" + std::string(attributeName) + "]] field for its " + friendlyName + ", but found " + std::to_string(matches.size()) + " candidates: " + formatFieldList(matches) + ".");
                return nullptr;
            }

            clang::FieldDecl *fieldDecl = matches.front();
            if (!checkTypeCanonicalName(fieldDecl->getType(), mUGLRenderSetBufferComponentClassName))
            {
                reportError(fieldDecl, "RenderSet \"" + name + "\" field \"" + fieldDecl->getNameAsString() + "\" annotated with [[" + std::string(attributeName) + "]] must use UGL::BufferComponent<...>, but found \"" + generateTypeCanonicalName(fieldDecl->getType()) + "\".");
                return nullptr;
            }

            return fieldDecl;
        };

        auto vertexBufferDecl = requireSingleRenderSetBufferField(mUGLRenderSetVertexBuffer, "vertex buffer");
        if (vertexBufferDecl == nullptr || hasError()) { return {}; }
        auto indexBufferDecl = requireSingleRenderSetBufferField(mUGLRenderSetIndexBuffer, "index buffer");
        if (indexBufferDecl == nullptr || hasError()) { return {}; }
        if (vertexBufferDecl == indexBufferDecl)
        {
            reportError(vertexBufferDecl, "RenderSet \"" + name + "\" field \"" + vertexBufferDecl->getNameAsString() + "\" cannot declare both [[" + std::string(mUGLRenderSetVertexBuffer) + "]] and [[" + std::string(mUGLRenderSetIndexBuffer) + "]].");
            return {};
        }


        result += mSpaceManager.getSpace() + "public: static constexpr bool UGLHasVertexBuffer = " + (vertexBufferDecl != nullptr ? "true" : "false") + EOS();
        result += mSpaceManager.getSpace() + "public: static constexpr bool UGLHasIndexBuffer = " + (indexBufferDecl != nullptr ? "true" : "false") + EOS();
        result += mSpaceManager.getSpace() + "public: GVM::RHI::BindGroupLayout mBindGroupLayout" + EOS();
        result += mSpaceManager.getSpace() + "void create(GVM::RHI::Device device)" + NewLine();
        result += enterScope();

        result += mSpaceManager.getSpace() + "GVM::Core::RenderSetCreateInfo createInfo = {}" + EOS();
        result += enterScope();

        result += mSpaceManager.getSpace() + "createInfo.renderSetName = \"" + name + "\"" + EOS();
        result += mSpaceManager.getSpace() + "createInfo.vertexComponentName = \"" + vertexBufferDecl->getNameAsString() + "\"" + EOS();
        result += mSpaceManager.getSpace() + "createInfo.indexComponentName = \"" + indexBufferDecl->getNameAsString() + "\"" + EOS();

        std::vector<RenderComponentCreateInfo> renderComponentCreateInfos;
        renderComponentCreateInfos.reserve(fields.size());

        for (const auto *field : fields)
        {
            validateRenderSetComponentFieldAttributes(field, name);
            if (hasError()) { return {}; }
            RenderComponentCreateInfo info;
            if (checkTypeCanonicalName(field->getType(), mUGLRenderSetBufferComponentClassName))
            {
                auto templateArgs = getTemplateArgumentsFromType(field->getType());
                if (templateArgs.empty() || templateArgs.front().getAsType().isNull())
                {
                    reportError(field, "RenderSet \"" + name + "\" buffer component field \"" + field->getNameAsString() + "\" requires UGL::BufferComponent<ElementType>.");
                    return {};
                }
                if (field == indexBufferDecl)
                {
                    const clang::QualType indexElementQt = templateArgs.front().getAsType().getCanonicalType().getUnqualifiedType();
                    const uint64_t indexBitWidth = Context->getTypeSize(indexElementQt);
                    if (!indexElementQt->isUnsignedIntegerType() ||
                        indexElementQt->isBooleanType() ||
                        indexElementQt->isCharType() ||
                        (indexBitWidth != 16u && indexBitWidth != 32u))
                    {
                        reportError(field, "RenderSet \"" + name + "\" field \"" + field->getNameAsString() + "\" annotated with [[" + std::string(mUGLRenderSetIndexBuffer) + "]] must use a 16-bit or 32-bit unsigned integer element type (Uint16 / Uint32), but found element type \"" + generateTypeCanonicalName(templateArgs.front().getAsType()) + "\".");
                        return {};
                    }
                }
                info.type = RenderComponentType::BufferComponent;
                info.typeName = translateTemplateArgument(templateArgs.front(), &mTypeConvertor);
                info.typeString = mUGLRenderSetBufferComponentName;
            }
            else if (checkTypeCanonicalName(field->getType(), mUGLRenderSetTextureComponentClassName))
            {
                info.type = RenderComponentType::TextureComponent;
                auto templateArgs = getTemplateArgumentsFromType(field->getType());
                if (templateArgs.size() < 2 || templateArgs.front().getAsType().isNull())
                {
                    reportError(field, "RenderSet \"" + name + "\" texture component field \"" + field->getNameAsString() + "\" requires UGL::TextureComponent<ElementType, MaxResourceCount>.");
                    return {};
                }
                const auto maxCount = getIntValueFromTemplateArgument(templateArgs[1], field->getLocation());
                if (!maxCount.has_value() || hasError())
                {
                    return {};
                }
                info.numElement = static_cast<int>(*maxCount);
                validateRenderSetTextureResourceCount(field, name, info.numElement);
                if (hasError()) { return {}; }
                info.typeName = "float4";
                info.typeString = mUGLRenderSetTextureComponentName;
            }
            else
            {
                reportError(field, "RenderSet \"" + name + "\" contains unsupported component field \"" + field->getNameAsString() + "\" with type \"" + generateTypeCanonicalName(field->getType()) + "\". Supported component types are UGL::BufferComponent<T> and UGL::TextureComponent<T, MaxResourceCount>.");
                return {};
            }
            info.fieldDecl = field;
            info.varName = field->getNameAsString();
            renderComponentCreateInfos.emplace_back(info);
        }

        for (size_t i = 0; i < renderComponentCreateInfos.size(); ++i)
        {
            const auto &renderComponentCreateInfo = renderComponentCreateInfos[i];
            result += mSpaceManager.getSpace() + "createInfo.componentInfos.emplace(" + std::to_string(i) + ", GVM::Core::RenderComponentCreateInfo{.type = GVM::Core::RenderComponentType::" + renderComponentCreateInfo.typeString + ", .dataElementStorageSize = sizeof(" + renderComponentCreateInfo.typeName + "), .maxResourceCount = " + std::to_string(renderComponentCreateInfo.numElement) + ", .componentName = \"" + renderComponentCreateInfo.varName + "\"})" + EOS();
            result += mSpaceManager.getSpace() + "createInfo.componentNameList.push_back(\"" + renderComponentCreateInfo.varName + "\")" + EOS();
        }

        result += quitScope();

        result += mSpaceManager.getSpace() + "GVM::Core::RenderSet::create(device, createInfo)" + EOS();

        result += enterScope();
        for (const auto &renderComponentCreateInfo : renderComponentCreateInfos)
        {
            if (renderComponentCreateInfo.type == RenderComponentType::BufferComponent)
            {
                result += mSpaceManager.getSpace() + "this->" + renderComponentCreateInfo.varName + " = getBufferComponentByName(\"" + renderComponentCreateInfo.varName + "\")" + EOS();
            }
            else if (renderComponentCreateInfo.type == RenderComponentType::TextureComponent)
            {
                result += mSpaceManager.getSpace() + "this->" + renderComponentCreateInfo.varName + " = getTextureComponentByName(\"" + renderComponentCreateInfo.varName + "\")" + EOS();
            }
            else
            {
                reportError(renderComponentCreateInfo.fieldDecl, "RenderSet \"" + name + "\" failed to resolve generated component handle for field \"" + renderComponentCreateInfo.varName + "\".");
                return {};
            }
        }
        result += mSpaceManager.getSpace() + "this->mBindGroupLayout = this->getBindGroupLayout()" + EOS();
        result += quitScope();
        result += quitScope();
        result += mSpaceManager.getSpace() + "/// Returns an immutable generation-frozen RenderSetView of this RenderSet." + NewLine();
        result += mSpaceManager.getSpace() + "GVM::Core::RenderSetView<" + name + "> createView() const" + NewLine();
        result += enterScope();
        result += mSpaceManager.getSpace() + "return GVM::Core::RenderSetView<" + name + ">(this->createViewData())" + EOS();
        result += quitScope();
        result += mSpaceManager.getSpace() + "/// Drains pending updates into compute/blit tasks alongside the new RenderSetView." + NewLine();
        result += mSpaceManager.getSpace() + "GVM::Core::RenderSetUpdate<" + name + "> prepareUpdate()" + NewLine();
        result += enterScope();
        result += mSpaceManager.getSpace() + "return this->prepareUpdateTyped<" + name + ">()" + EOS();
        result += quitScope();

        mRenderSetComponentInfos.emplace(generateTypeCanonicalName(Context->getRecordType(decl), &mTypeConvertor), renderComponentCreateInfos);

        for (auto *method : decl->methods())
        {
            if (checkAttibuteByName(method, mUGLCTORName) == false && !method->isCopyAssignmentOperator() && !method->isMoveAssignmentOperator() && !llvm::isa<clang::CXXConstructorDecl>(method) && !llvm::isa<clang::CXXDestructorDecl>(method) && method->hasBody())
            {
                result += generateFunctionDefinition(method);
            }
        }
        result += endClass();
        return result;
    }

    std::string CPPVisitor::getPreparedRecordSymbolName(const clang::CXXRecordDecl &record) const
    {
        const auto *concrete = &record;
        if (const auto *specialization = getCurrentTemplateSubstitutionContext(); specialization != nullptr && specialization->getSpecializedTemplate() != nullptr && specialization->getSpecializedTemplate()->getTemplatedDecl()->getCanonicalDecl() == record.getCanonicalDecl())
        {
            concrete = specialization;
        }
        return UGLIR::makeUGLIRRecordSymbolName(*concrete);
    }

    const UGLIR::Reflection *CPPVisitor::requirePreparedClassInterface(const clang::CXXRecordDecl &record) const
    {
        const auto *prepared = mShaderSourcePipelineOptions.preparedShaders;
        const auto name = getPreparedRecordSymbolName(record);
        if (prepared != nullptr)
        {
            for (const auto &shader : prepared->shaders)
            {
                if (shader.module.reflection.shaderClassName == name)
                {
                    return &shader.module.reflection;
                }
            }
        }
        reportError(&record, "UGLIR host interface has no prepared shader class \"" + name + "\".");
        return nullptr;
    }

    void CPPVisitor::applyPreparedBindGroupBindings(const clang::CXXRecordDecl &record, std::vector<BaseShaderResourceBinding> &bindings)
    {
        const auto *prepared = mShaderSourcePipelineOptions.preparedShaders;
        if (prepared == nullptr || hasError())
        {
            return;
        }
        const auto typeName = getPreparedRecordSymbolName(record);
        for (const auto &shader : prepared->shaders)
        {
            for (const auto &group : shader.module.reflection.bindGroups)
            {
                if (group.typeName != typeName || group.isRenderSet)
                {
                    continue;
                }
                size_t matched = 0;
                size_t reflectedCount = 0;
                for (const auto &resource : shader.module.reflection.resources)
                {
                    if (resource.bindGroupIndex != group.bindGroupIndex)
                    {
                        continue;
                    }
                    ++reflectedCount;
                    for (auto &binding : bindings)
                    {
                        if (resource.name != group.name + "." + binding.fieldDecl->getNameAsString())
                        {
                            continue;
                        }
                        UGLIR::ResourceKind expectedKind = UGLIR::ResourceKind::Unknown;
                        switch (binding.kind)
                        {
                        case BaseShaderResourceKind::UniformBuffer: expectedKind = UGLIR::ResourceKind::UniformBuffer; break;
                        case BaseShaderResourceKind::StorageBuffer: expectedKind = UGLIR::ResourceKind::StorageBuffer; break;
                        case BaseShaderResourceKind::SampledTexture: expectedKind = UGLIR::ResourceKind::Texture; break;
                        case BaseShaderResourceKind::StorageTexture: expectedKind = UGLIR::ResourceKind::StorageTexture; break;
                        case BaseShaderResourceKind::Sampler: expectedKind = UGLIR::ResourceKind::Sampler; break;
                        default: break;
                        }
                        if (expectedKind != resource.kind || static_cast<uint32_t>(binding.bindingIndex) != resource.bindingIndex)
                        {
                            reportError(binding.fieldDecl, "UGLIR host resource interface differs for \"" + resource.name + "\".");
                            return;
                        }
                        if ((binding.access == BaseShaderResourceAccess::ReadOnly && resource.effectiveAccessMode() != UGLIR::AccessMode::Read) || (binding.access == BaseShaderResourceAccess::ReadWrite && resource.effectiveAccessMode() != UGLIR::AccessMode::ReadWrite))
                        {
                            reportError(binding.fieldDecl, "UGLIR host resource access differs for \"" + resource.name + "\".");
                            return;
                        }
                        if ((binding.dimension == BaseShaderTextureDimension::Texture2D && resource.textureDimension != UGLIR::TextureDimension::Texture2D) || (binding.dimension == BaseShaderTextureDimension::Texture2DArray && resource.textureDimension != UGLIR::TextureDimension::Texture2DArray) || (binding.dimension == BaseShaderTextureDimension::Texture3D && resource.textureDimension != UGLIR::TextureDimension::Texture3D))
                        {
                            reportError(binding.fieldDecl, "UGLIR host texture dimension differs for \"" + resource.name + "\".");
                            return;
                        }
                        binding.bindingIndex = static_cast<int>(resource.bindingIndex);
                        ++matched;
                        break;
                    }
                }
                if (matched != bindings.size() || reflectedCount != bindings.size())
                {
                    reportError(&record, "UGLIR host resource count differs for \"" + typeName + "\".");
                }
                return;
            }
        }
        // Unreferenced host bind-group types do not participate in a shader ABI.
    }

    void CPPVisitor::applyPreparedRenderSetFields(const clang::CXXRecordDecl &record, std::vector<clang::FieldDecl *> &fields)
    {
        const auto *prepared = mShaderSourcePipelineOptions.preparedShaders;
        if (prepared == nullptr || hasError())
        {
            return;
        }
        const auto typeName = getPreparedRecordSymbolName(record);
        for (const auto &shader : prepared->shaders)
        {
            for (const auto &group : shader.module.reflection.bindGroups)
            {
                if (group.typeName != typeName || !group.isRenderSet)
                {
                    continue;
                }
                std::vector<clang::FieldDecl *> ordered;
                for (const auto &resource : shader.module.reflection.resources)
                {
                    if (resource.bindGroupIndex != group.bindGroupIndex || (resource.resourceRole != UGLIR::ResourceRole::BufferValue && resource.resourceRole != UGLIR::ResourceRole::TextureValue))
                    {
                        continue;
                    }
                    for (auto *field : fields)
                    {
                        if (resource.name == group.name + "." + field->getNameAsString())
                        {
                            if (resource.resourceIndex != ordered.size() + 1u)
                            {
                                reportError(field, "UGLIR host RenderSet component order differs for \"" + typeName + "\".");
                                return;
                            }
                            ordered.push_back(field);
                            break;
                        }
                    }
                }
                if (ordered.size() != fields.size())
                {
                    reportError(&record, "UGLIR host RenderSet component count differs for \"" + typeName + "\".");
                    return;
                }
                fields = std::move(ordered);
                return;
            }
        }
    }

    BindGroupInfoMap CPPVisitor::createBindGroupInfoMap(const clang::CXXRecordDecl *decl, int bindgroupStartIndex)
    {
        BindGroupInfoMap bindGroupInfoMap;

        auto fields = getAllFieldFromRecord(decl);
        const clang::FieldDecl *renderSetField = nullptr;
        const bool usesRenderEntityBuiltins = classUsesRenderEntityBuiltins(*this, decl);
        std::unordered_map<int, const clang::FieldDecl *> usedSlotFields;
        for (size_t fieldIndex = 0; fieldIndex < fields.size(); ++fieldIndex)
        {
            auto field = fields[fieldIndex];

            int bindGroupIndex = -1;
            std::vector<std::string> matchedSlotAttributes;
            for (const auto *attr : getAllAttributes(field))
            {
                std::string rawAttribute = generateRawAttribute(attr);
                if (isExactIndexedAttribute(rawAttribute, mUGLAttributeSlotName))
                {
                    matchedSlotAttributes.emplace_back(rawAttribute);
                }
            }

            if (matchedSlotAttributes.size() > 1)
            {
                reportError(field, "BindGroup field \"" + field->getQualifiedNameAsString() + "\" declares multiple [[SlotN]] attributes.");
                return {};
            }

            if (!matchedSlotAttributes.empty())
            {
                bindGroupIndex = getAttributeNumber(matchedSlotAttributes.front(), mUGLAttributeSlotName);
            }

            if (bindGroupIndex >= 0)
            {
                const bool isBindGroupSlot = checkTypeCanonicalName(field->getType(), mUGLBindGroupName);
                const bool isRenderSetSlot = checkTypeCanonicalName(field->getType(), mUGLRenderSetName);
                if (!isBindGroupSlot && !isRenderSetSlot)
                {
                    reportError(field, "Shader class \"" + decl->getQualifiedNameAsString() + "\" field \"" + field->getNameAsString() + "\" uses [[Slot" + std::to_string(bindGroupIndex) + "]], but only UGL::BindGroup<T> and UGL::RenderSet<T> fields may declare [[SlotN]]. Found \"" + generateTypeCanonicalName(field->getType()) + "\".");
                    return {};
                }

                if (auto iter = usedSlotFields.find(bindGroupIndex); iter != usedSlotFields.end())
                {
                    reportError(field, "Shader class \"" + decl->getQualifiedNameAsString() + "\" reuses [[Slot" + std::to_string(bindGroupIndex) + "]] on both parameter \"" + iter->second->getNameAsString() + "\" and parameter \"" + field->getNameAsString() + "\".");
                    return {};
                }

                const auto templateArgs = getTemplateArgumentsFromType(field->getType());
                if (templateArgs.empty() || templateArgs.front().getKind() != clang::TemplateArgument::Type || templateArgs.front().getAsType().isNull())
                {
                    reportError(field, "Shader class \"" + decl->getQualifiedNameAsString() + "\" field \"" + field->getNameAsString() + "\" requires a concrete type argument in \"" + generateTypeCanonicalName(field->getType()) + "\".");
                    return {};
                }

                const auto boundType = getUnqualifiedType(templateArgs.front().getAsType());
                auto *boundTypeDecl = boundType->getAsCXXRecordDecl();
                if (boundTypeDecl == nullptr)
                {
                    reportError(field, "Shader class \"" + decl->getQualifiedNameAsString() + "\" field \"" + field->getNameAsString() + "\" requires a record type argument, but resolved \"" + generateTypeCanonicalName(boundType) + "\".");
                    return {};
                }

                ShaderBindGroupInfo bindGroupInfo;
                bindGroupInfo.bindingIndex = bindGroupIndex + bindgroupStartIndex;
                bindGroupInfo.name = field->getNameAsString();
                bindGroupInfo.type = translateTemplateArgument(templateArgs.front(), &mTypeConvertor);
                bindGroupInfo.typeDecl = boundTypeDecl;

                if (isRenderSetSlot)
                {
                    bindGroupInfo.isRenderSet = true;
                    if (renderSetField != nullptr)
                    {
                        if (usesRenderEntityBuiltins)
                        {
                            reportError(field, "Shader class \"" + decl->getQualifiedNameAsString() + "\" binds multiple UGL::RenderSet<T> fields with [[SlotN]] (\"" + renderSetField->getNameAsString() + "\" and \"" + field->getNameAsString() + "\"), but RenderEntity builtins require exactly one UGL::RenderSet<T> binding because InstanceID must be decoded through that RenderSet's RenderEntityCMDParams.");
                            return {};
                        }
                        reportError(field, "Shader class \"" + decl->getQualifiedNameAsString() + "\" cannot declare more than one RenderSet field with [[SlotN]]. Found both \"" + renderSetField->getNameAsString() + "\" and \"" + field->getNameAsString() + "\".");
                        return {};
                    }
                    renderSetField = field;
                }
                else if (bindGroupInfo.typeDecl != nullptr)
                {
                    bindGroupInfo.resourceBindings = resolveBaseShaderResourceBindings(bindGroupInfo.typeDecl);
                    if (hasError()) { return {}; }
                    applyPreparedBindGroupBindings(*bindGroupInfo.typeDecl, bindGroupInfo.resourceBindings);
                    if (hasError()) { return {}; }
                }

                if (mShaderSourcePipelineOptions.preparedShaders != nullptr)
                {
                    const auto *interface = requirePreparedClassInterface(*decl);
                    if (interface == nullptr || hasError()) { return {}; }
                    bool matched = false;
                    for (const auto &group : interface->bindGroups)
                    {
                        if (group.name != bindGroupInfo.name)
                        {
                            continue;
                        }
                        if (group.typeName != getPreparedRecordSymbolName(*boundTypeDecl) || group.isRenderSet != bindGroupInfo.isRenderSet || group.bindGroupIndex != static_cast<uint32_t>(bindGroupIndex))
                        {
                            reportError(field, "UGLIR host interface differs for bind group \"" + bindGroupInfo.name + "\".");
                            return {};
                        }
                        bindGroupInfo.bindingIndex = static_cast<int>(group.bindGroupIndex) + bindgroupStartIndex;
                        matched = true;
                        break;
                    }
                    if (!matched)
                    {
                        reportError(field, "UGLIR host interface has no prepared bind group \"" + bindGroupInfo.name + "\".");
                        return {};
                    }
                }
                bindGroupInfoMap.emplace(bindGroupInfo.bindingIndex, bindGroupInfo);
                usedSlotFields.emplace(bindGroupIndex, field);
            }
        }

        return bindGroupInfoMap;
    }

    int CPPVisitor::getBindGroupCountFromInfoMap(const BindGroupInfoMap &infoMap, int bindgroupStartIndex)
    {
        (void)bindgroupStartIndex;
        int count = 0;
        for (const auto &[index, bg] : infoMap)
        {
            count = std::max(count, index + 1);
        }
        return count;
    }

    std::string CPPVisitor::generateFunctionSignatureParam(const clang::ParmVarDecl *param, CPPTypeConvertor *typeConvertor)
    {
        bool isRef = param->getType()->isReferenceType();
        std::string constSpecificer;
        std::string refSpecificer = isRef ? "&" : "";

        std::string arraySpecifiers = generateDeclArraySpecifier(param->getOriginalType());
        std::string pointerSpecifier;

        std::string attrs = generateAttributes(param);
        for (const auto *attribute : param->specific_attrs<clang::AnnotateAttr>())
        {
            if (attribute->getAnnotation().starts_with("Args"))
            {
                attrs.clear();
            }
        }
        if (checkAttibuteByName(param, mUGLAttributeINName))
        {
            // constSpecificer = "const ";
            attrs = "";
        }
        if (/* checkAttibuteByName(param, mUGLAttributeINName) ||  */ checkAttibuteByName(param, mUGLAttributeOUTName) || checkAttibuteByName(param, mUGLAttributeINOUTName))
        {
            refSpecificer = "&";
            attrs = "";
            if (arraySpecifiers.empty() == false)
            {
                arraySpecifiers.clear();
                pointerSpecifier = "* ";
                refSpecificer.clear();
            }
        }


        std::string defaultArg;
        // 【新增】检查参数是否有默认值
        if (param->hasDefaultArg())
        {
            // 获取默认参数的表达式
            const clang::Expr *defaultArgExpr = param->getDefaultArg();

            // 翻译该表达式
            std::string defaultArgStr = TranslateExpr(defaultArgExpr);

            // 拼接 " = " 和翻译好的默认值
            if (!defaultArgStr.empty())
            {
                defaultArg = " = " + defaultArgStr;
            }
        }

        return constSpecificer + generateTypeCanonicalName(param->getType(), typeConvertor) + refSpecificer + pointerSpecifier + " " + param->getNameAsString() + arraySpecifiers + defaultArg + attrs;
    }

    std::string CPPVisitor::generateFunctionDefinition(const clang::FunctionDecl *func)
    {
        if (const auto renderMethod = emitGraphRenderMethod(*func))
        {
            return *renderMethod;
        }
        if (functionRequiresDeletedDefinition(func))
        {
            return generateDeletedFunctionDeclaration(func);
        }
        return BaseASTVisitor::generateFunctionDefinition(func);
    }

    std::string CPPVisitor::translateIfStmt(const clang::IfStmt *stmt)
    {
        if (stmt != nullptr && stmt->isConstexpr() && stmt->getCond() != nullptr && stmt->getCond()->isInstantiationDependent() &&
            getCurrentTemplateSubstitutionContext() == nullptr)
        {
            const clang::SourceManager &sourceManager = Context->getSourceManager();
            std::string condition = clang::Lexer::getSourceText(clang::CharSourceRange::getTokenRange(stmt->getCond()->getSourceRange()),
                                                                sourceManager,
                                                                Context->getLangOpts())
                                         .str();
            if (condition.empty())
            {
                condition = TranslateExpr(stmt->getCond());
            }

            std::string result = "if constexpr (";
            if (const clang::Stmt *init = stmt->getInit())
            {
                result += TranslateStmt(init) + "; ";
            }
            if (const clang::DeclStmt *conditionVariable = stmt->getConditionVariableDeclStmt())
            {
                result += TranslateStmt(conditionVariable);
            }
            else
            {
                result += condition;
            }
            result += ")" + NewLine();
            if (!llvm::isa<clang::CompoundStmt>(stmt->getThen()))
            {
                result += "{" + NewLine();
            }
            result += TranslateStmt(stmt->getThen());
            if (!llvm::isa<clang::CompoundStmt>(stmt->getThen()))
            {
                result += EOS() + "}" + NewLine();
            }
            if (stmt->getElse() != nullptr)
            {
                result += mSpaceManager.getSpace() + "else ";
                if (!llvm::isa<clang::CompoundStmt>(stmt->getElse()))
                {
                    result += "{" + NewLine();
                }
                result += TranslateStmt(stmt->getElse());
                if (!llvm::isa<clang::CompoundStmt>(stmt->getElse()))
                {
                    result += EOS() + "}" + NewLine();
                }
            }
            return result;
        }

        return BaseASTVisitor::translateIfStmt(stmt);
    }

    std::string CPPVisitor::replaceUGLClass(const clang::CXXRecordDecl *decl)
    {
        if (checkDerivedClassByName(decl, mUGLFrameBufferBaseName))
        {
            return replaceUGLFrameBufferClass(decl);
        }
        else if (checkDerivedClassByName(decl, mUGLBindGroupBaseName))
        {
            return replaceUGLBindGroupClass(decl);
        }
        else if (checkDerivedClassByName(decl, mUGLPixelLocalRenderClassBaseName))
        {
            return replaceUGLRenderClass(decl);
        }
        else if (checkDerivedClassByName(decl, mUGLRenderClassBaseName))
        {
            return replaceUGLRenderClass(decl);
        }
        else if (checkDerivedClassByName(decl, mUGLComputeClassBaseName))
        {
            return replaceUGLComputeClass(decl);
        }
        else if (checkDerivedClassByName(decl, mUGLAbstractRendererClassName))
        {
            return replaceRendererClass(decl);
        }
        else if (checkDerivedClassByName(decl, mUGLRenderSetBaseName))
        {
            return replaceUGLRenderSetClass(decl);
        }
        else if (recordUsesDirectShaderResourceHandles(decl))
        {
            return replaceShaderResourceBehaviorRecordShell(decl);
        }
        return generateRecordDefinition(decl);
    }

    std::string CPPVisitor::translateCXXOperatorCallExprFuncCall(const clang::CXXOperatorCallExpr *E)
    {
        std::string callee = TranslateExpr(E->getArg(0));
        const auto templateArgs = getTemplateArgumentsFromType(E->getArg(0)->getType());
        if (!templateArgs.empty() && templateArgs.front().getKind() == clang::TemplateArgument::Type)
        {
            if (auto *runClassDecl = templateArgs.front().getAsType()->getAsCXXRecordDecl();
                runClassDecl != nullptr &&
                (checkDerivedClassByName(runClassDecl, mUGLRenderClassBaseName) ||
                 checkDerivedClassByName(runClassDecl, mUGLPixelLocalRenderClassBaseName) ||
                 checkDerivedClassByName(runClassDecl, mUGLComputeClassBaseName)))
            {
                callee += "->run";
            }
        }
        std::vector<std::string> args;
        for (unsigned i = 1; i < E->getNumArgs(); ++i)
        {
            args.emplace_back(TranslateExpr(E->getArg(i)));
        }
        return callee + "(" + stringJoin(args, ", ") + ")";
    }

    std::optional<std::string> convertBufferUsage(const std::string &canonicalName)
    {
        static constexpr std::array<CanonicalNameMapping, 10> kBufferUsages = {{
            {"UGL::Vertex", "GVM::RHI::BufferUsage::Vertex"},
            {"UGL::Index", "GVM::RHI::BufferUsage::Index"},
            {"UGL::Uniform", "GVM::RHI::BufferUsage::Uniform"},
            {"UGL::Storage", "GVM::RHI::BufferUsage::Storage"},
            {"UGL::Indirect", "GVM::RHI::BufferUsage::Indirect"},
            {"UGL::CopyDst", "GVM::RHI::BufferUsage::CopyDst"},
            {"UGL::MapWrite", "GVM::RHI::BufferUsage::MapWrite"},
            {"UGL::MapRead", "GVM::RHI::BufferUsage::MapRead"},
            {"UGL::CopySrc", "GVM::RHI::BufferUsage::CopySrc"},
            {"UGL::QueryResolve", "GVM::RHI::BufferUsage::QueryResolve"},
        }};
        for (const auto &entry : kBufferUsages)
        {
            if (canonicalName == entry.uglName)
            {
                return std::string(entry.rhiName);
            }
        }
        return std::nullopt;
    }

    std::optional<std::string> convertTextureUsage(const std::string &canonicalName)
    {
        static constexpr std::array<CanonicalNameMapping, 6> kTextureUsages = {{
            {"UGL::CopySrc", "GVM::RHI::TextureUsage::CopySrc"},
            {"UGL::CopyDst", "GVM::RHI::TextureUsage::CopyDst"},
            {"UGL::TextureBinding", "GVM::RHI::TextureUsage::TextureBinding"},
            {"UGL::StorageBinding", "GVM::RHI::TextureUsage::StorageBinding"},
            {"UGL::RenderAttachment", "GVM::RHI::TextureUsage::RenderAttachment"},
            {"UGL::PixelLocalAttachment", "GVM::RHI::TextureUsage::PixelLocalAttachment"},
        }};
        for (const auto &entry : kTextureUsages)
        {
            if (canonicalName == entry.uglName)
            {
                return std::string(entry.rhiName);
            }
        }
        return std::nullopt;
    }

    std::optional<std::string> convertTextureDimension(const std::string &canonicalName, std::string &errorOut)
    {
        if (canonicalName == "UGL::TextureDimension::e1D")
        {
            errorOut =
                "UGLC C++ codegen portable texture contract does not support UGL::TextureDimension::e1D. "
                "GVM shader/resource binding currently only legalizes portable 2D/2DArray/3D shapes, so an e1D texture here indicates an unexpected type deduction or upstream descriptor bug.";
            return std::nullopt;
        }
        if (canonicalName == "UGL::TextureDimension::e2D")
        {
            return std::string("GVM::RHI::TextureDimension::e2D");
        }
        if (canonicalName == "UGL::TextureDimension::e3D")
        {
            return std::string("GVM::RHI::TextureDimension::e3D");
        }
        errorOut = "Unknown texture dimension: " + canonicalName;
        return std::nullopt;
    }

    std::string convertTextureFormat(const std::string &canonicalName)
    {
        if (canonicalName.starts_with("UGL::"))
        {
            return "GVM::RHI" + canonicalName.substr(3);
        }
        return canonicalName;
    }

    std::string CPPVisitor::translateCXXOperatorCallExprBinaryOp(const clang::CXXOperatorCallExpr *E)
    {
        const BufferUsageInfo savedBufferInfo = mLastBufferInfo;
        const TextureUsageInfo savedTextureInfo = mLastTextureInfo;
        const auto op = E->getOperator();
        setResourceUseInfo(E->getArg(0)->getType(), E->getExprLoc());
        std::string result = translateExprAsGroupedInfixOperand(E->getArg(0)) + " "
                             + clang::getOperatorSpelling(op) + " "
                             + translateExprAsGroupedInfixOperand(E->getArg(1));
        mLastBufferInfo = savedBufferInfo;
        mLastTextureInfo = savedTextureInfo;
        return result;
    }
    std::string CPPVisitor::translateCallExpr(const clang::CallExpr *E)
    {
        CPPPixelLocalAnalysis(*this).validatePassExpression(E);
        if (hasError())
        {
            return {};
        }
        const auto *callee = E->getDirectCallee();
        const auto resultType = generateTypeCanonicalName(E->getType(), &mTypeConvertor);
        // GLM's scalar math callbacks require native floating-point types. Preserve
        // binary16 storage and round the intrinsic result at the DSL return boundary.
        bool hasHalfOperand = resultType.find("GVM::Core::Math::ShaderHalf") != std::string::npos;
        for (const auto *argument : E->arguments())
        {
            hasHalfOperand = hasHalfOperand ||
                generateTypeCanonicalName(argument->getType(), &mTypeConvertor).find("GVM::Core::Math::ShaderHalf") != std::string::npos;
        }
        if (callee != nullptr && hasHalfOperand)
        {
            const std::string name = callee->getQualifiedNameAsString();
            static constexpr std::array mathNames = {
                "UGL::abs", "UGL::acos", "UGL::asin", "UGL::atan", "UGL::ceil", "UGL::cos",
                "UGL::cosh", "UGL::exp", "UGL::exp2", "UGL::floor", "UGL::frac", "UGL::log",
                "UGL::log2", "UGL::log10", "UGL::round", "UGL::rsqrt", "UGL::saturate",
                "UGL::sign", "UGL::sin", "UGL::sinh", "UGL::sqrt", "UGL::tan", "UGL::tanh",
                "UGL::normalize", "UGL::radians", "UGL::atan2", "UGL::fmod", "UGL::min",
                "UGL::max", "UGL::step", "UGL::reflect", "UGL::dot", "UGL::lerp", "UGL::pow"
            };
            if (std::find(mathNames.begin(), mathNames.end(), name) != mathNames.end())
            {
                std::string result = resultType + "(" + mFuncConvertor.convertFunc(name, {}) + "(";
                for (unsigned index = 0; index < E->getNumArgs(); ++index)
                {
                    if (index != 0) { result += ", "; }
                    const auto *argument = E->getArg(index);
                    const auto hostType = generateTypeCanonicalName(argument->IgnoreParenImpCasts()->getType(), &mTypeConvertor);
                    std::string value = TranslateExpr(argument);
                    if (hostType.find("GVM::Core::Math::ShaderHalf") != std::string::npos)
                    {
                        auto width = getUGLVectorComponentCount(hostType);
                        if (!width)
                        {
                            const auto *vector = llvm::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>(
                                argument->getType()->getAsCXXRecordDecl());
                            if (vector != nullptr && vector->getQualifiedNameAsString() == "UGL::Vector" &&
                                vector->getTemplateArgs().size() == 2u &&
                                vector->getTemplateArgs()[1].getKind() == clang::TemplateArgument::Integral)
                            {
                                width = static_cast<int>(vector->getTemplateArgs()[1].getAsIntegral().getZExtValue());
                            }
                        }
                        value = (width ? "float" + std::to_string(*width) : "float") + "(" + value + ")";
                    }
                    result += value;
                }
                return result + "))";
            }
        }
        return BaseASTVisitor::translateCallExpr(E);
    }
    std::string CPPVisitor::translateMemberExpr(const clang::MemberExpr *expression)
    {
        if (const auto projection = translateGraphProjection(*expression))
        {
            return *projection;
        }
        return BaseASTVisitor::translateMemberExpr(expression);
    }

    std::string CPPVisitor::translateCXXMemberCallExpr(const clang::CXXMemberCallExpr *E)
    {
        if (const auto graphCall = translateGraphCall(*E))
        {
            return *graphCall;
        }
        if (llvm::isa_and_nonnull<clang::CXXConversionDecl>(E->getMethodDecl()))
        {
            // 如果是，说明这是一个由编译器为实现类型转换而插入的隐式调用。
            // 我们不应该翻译 .operator Type()，而是直接翻译调用它的对象本身，
            // 以还原源码的样貌。
            return TranslateExpr(E->getImplicitObjectArgument());
        }

        // 直接翻译“被调用者”的完整表达式
        const BufferUsageInfo savedBufferInfo = mLastBufferInfo;
        const TextureUsageInfo savedTextureInfo = mLastTextureInfo;
        std::string Callee = TranslateExpr(E->getCallee());
        clang::Expr *baseObjectExpr = E->getImplicitObjectArgument();
        const std::string methodName = E->getMethodDecl() != nullptr ? E->getMethodDecl()->getNameAsString() : "";
        const std::string implicitObjectTypeName = baseObjectExpr != nullptr ? generateTypeCanonicalName(baseObjectExpr->getType()) : "";
        if (methodName == "createBuffer")
        {
            if (implicitObjectTypeName == mUGLDeviceImplName)
            {
                if (savedBufferInfo.typeName.empty())
                {
                    reportError(E, "cannot find bufferUsageInfo");
                    return {};
                }
                const std::string labelExpr = TranslateExpr(E->getArg(0));
                const std::string countExpr = TranslateExpr(E->getArg(1));
                mLastBufferInfo = {};
                return Callee + "({.label=" + labelExpr + ", .usage = " + stringJoin(savedBufferInfo.usageInfos, "|") + ", .size = uint64_t(" + countExpr + ") * sizeof(" + savedBufferInfo.typeName + ")})";
            }
        }
        else if (methodName == "createTexture")
        {
            if (E->getNumArgs() < 3)
            {
                reportError(E, "createTexture requires at least 3 arguments");
                return {};
            }
            if (implicitObjectTypeName == mUGLDeviceImplName)
            {
                if (savedTextureInfo.typeName.empty())
                {
                    reportError(E, "cannot find LastTextureInfo");
                    return {};
                }
                const std::string debugLabel = TranslateExpr(E->getArg(0));
                const std::string widthExpr = TranslateExpr(E->getArg(1));
                const std::string heightExpr = TranslateExpr(E->getArg(2));
                std::string dimensionError;
                const auto dimension = convertTextureDimension(savedTextureInfo.dimensionCanonicalName, dimensionError);
                if (!dimension.has_value())
                {
                    reportError(E, dimensionError);
                    return {};
                }
                std::string depthExpr = "1u";
                if (E->getNumArgs() > 3 && llvm::dyn_cast<clang::CXXDefaultArgExpr>(E->getArg(3)) == nullptr)
                {
                    depthExpr = TranslateExpr(E->getArg(3));
                }

                auto formatCastOperand = [](const std::string &expr) -> std::string {
                    const bool simpleToken = !expr.empty() && std::all_of(expr.begin(), expr.end(), [](unsigned char ch) {
                        return std::isalnum(ch) != 0 || ch == '_';
                    });
                    return simpleToken ? expr : "(" + expr + ")";
                };

                std::string result = Callee + "({.label=" + debugLabel + ", .usage = " + stringJoin(savedTextureInfo.usageInfos, "|") + ", .dimension = " + *dimension + ", .size = {.width = (uint32_t)" + formatCastOperand(widthExpr) + ", .height = (uint32_t)" + formatCastOperand(heightExpr) + ", .depth = (uint32_t)" + formatCastOperand(depthExpr) + "}, .format = " + savedTextureInfo.typeName;
                if (E->getNumArgs() > 4 && llvm::dyn_cast<clang::CXXDefaultArgExpr>(E->getArg(4)) == nullptr)
                {
                    result += ", .mipLevelCount = " + TranslateExpr(E->getArg(4));
                }
                if (E->getNumArgs() > 5)
                {
                    if (auto argStr = TranslateExpr(E->getArg(5)); argStr.empty() == false)
                    {
                        result += ", .arrayLayerCount = " + argStr;
                    }
                }
                if (savedTextureInfo.usesPixelLocalAttachment && !savedTextureInfo.usesPersistentTextureAccess)
                {
                    result += ", .storageMode = GVM::RHI::TextureStorageMode::TransientAttachment";
                }
                result += "})";
                mLastTextureInfo = {};
                return result;
            }
        }
        if (auto shaderOnlyOperation = describeShaderOnlyTextureOperation(implicitObjectTypeName, methodName))
        {
            reportError(E, "Shader-only operation \"" + *shaderOnlyOperation + "\" cannot be lowered into host C++ code.");
            return {};
        }
        return generateCXXMemberCallExpr(E, Callee);
    }
    bool CPPVisitor::checkUGLDerivedClass(const clang::CXXRecordDecl *decl) const
    {
        if (decl->hasDefinition() == false)
        {
            return false;
        }

        for (auto baseClass : decl->bases())
        {
            auto cxxDecl = getUnqualifiedType(baseClass.getType())->getAsCXXRecordDecl();
            if (cxxDecl == nullptr)
            {
                continue;
            }
            auto baseClassName = getClassCanonicalName(cxxDecl);
            if (baseClassName == mUGLBindGroupBaseName || baseClassName == mUGLFrameBufferBaseName || baseClassName == mUGLRenderClassBaseName || baseClassName == mUGLComputeClassBaseName || baseClassName == mUGLAbstractRendererClassName || baseClassName.starts_with("UGL::"))
            {
                return true;
            }
        }
        for (const auto &f : getAllFieldFromRecord(decl))
        {
            if (auto recordDecl = getUnqualifiedType(f->getType())->getAsCXXRecordDecl(); recordDecl != nullptr && getClassCanonicalName(recordDecl).starts_with("UGL::"))
            {
                return true;
            }
        }
        return false;
    }

    bool CPPVisitor::shouldEmitUGLTemplateSpecializationBundle(const clang::CXXRecordDecl *decl) const
    {
        return decl != nullptr && decl->getDescribedClassTemplate() != nullptr && checkUGLDerivedClass(decl);
    }

    std::string CPPVisitor::generateUGLTemplateForwardDeclaration(const clang::ClassTemplateDecl *templateDecl, const clang::CXXRecordDecl *primaryDecl)
    {
        std::string result;
        result += generateTemplateParameters(templateDecl->getTemplateParameters());
        result += mSpaceManager.getSpace() + std::string(primaryDecl->isClass() ? "class" : "struct") + " " + primaryDecl->getNameAsString() + EOS();
        return result;
    }

    std::string CPPVisitor::replaceUGLTemplateSpecializationBundle(const clang::ClassTemplateDecl *templateDecl, const clang::CXXRecordDecl *primaryDecl)
    {
        std::string result = generateUGLTemplateForwardDeclaration(templateDecl, primaryDecl);
        std::unordered_set<std::string> emittedVariantLabels;

        for (auto *specialization : templateDecl->specializations())
        {
            if (specialization == nullptr || !shouldMaterializeTemplateSpecialization(specialization))
            {
                continue;
            }
            if ((checkDerivedClassByName(primaryDecl, mUGLRenderClassBaseName) ||
                 checkDerivedClassByName(primaryDecl, mUGLPixelLocalRenderClassBaseName) ||
                 checkDerivedClassByName(primaryDecl, mUGLComputeClassBaseName)) &&
                !isShaderVariantRootSpecialization(specialization))
            {
                continue;
            }
            const std::string variantLabel = getRecordVariantLabel(specialization);
            if (!emittedVariantLabels.emplace(variantLabel).second)
            {
                reportError(specialization, "UGL template \"" + primaryDecl->getQualifiedNameAsString() + "\" has multiple specializations that map to generated label \"" + variantLabel + "\".");
                return {};
            }

            result += NewLine();
            result += NewLine();
            pushTemplateSubstitutionContext(specialization);
            result += replaceUGLClass(primaryDecl);
            popTemplateSubstitutionContext();
            if (hasError()) { return {}; }
        }

        return result;
    }

    std::string CPPVisitor::replacePlainTemplateSpecializationBundle(const clang::ClassTemplateDecl *templateDecl, const clang::CXXRecordDecl *primaryDecl)
    {
        const clang::SourceManager &sourceManager = Context->getSourceManager();
        const llvm::StringRef originalSource = clang::Lexer::getSourceText(clang::CharSourceRange::getTokenRange(templateDecl->getSourceRange()),
                                                                           sourceManager,
                                                                           Context->getLangOpts());
        std::string result = originalSource.str();
        if (const auto templateResources = emitGraphTemplateResourceVisitor(*primaryDecl); !templateResources.empty())
        {
            const auto closeBrace = result.rfind('}');
            if (closeBrace != std::string::npos)
            {
                result.insert(closeBrace, templateResources);
            }
        }
        std::unordered_set<std::string> emittedVariantLabels;

        for (auto *specialization : templateDecl->specializations())
        {
            if (specialization == nullptr || !shouldMaterializeTemplateSpecialization(specialization))
            {
                continue;
            }

            const std::string variantLabel = getRecordVariantLabel(specialization);
            if (!emittedVariantLabels.emplace(variantLabel).second)
            {
                reportError(specialization, "Template \"" + primaryDecl->getQualifiedNameAsString() + "\" has multiple specializations that map to generated label \"" + variantLabel + "\".");
                return {};
            }

            result += NewLine();
            result += NewLine();
            pushTemplateSubstitutionContext(specialization);
            std::string specializedRecord = replacePlainTemplateSpecializationRecord(primaryDecl);
            if (const auto specResources = emitGraphResourceVisitor(*specialization); !specResources.empty())
            {
                const auto closeBrace = specializedRecord.rfind('}');
                if (closeBrace != std::string::npos)
                {
                    specializedRecord.insert(closeBrace, specResources);
                }
            }
            result += specializedRecord;
            popTemplateSubstitutionContext();
        }

        return result;
    }

    bool CPPVisitor::shouldMaterializeTemplateSpecialization(const clang::ClassTemplateSpecializationDecl *specializationDecl) const
    {
        if (specializationDecl == nullptr)
        {
            return false;
        }
        const auto *canonicalSpecialization = llvm::cast<clang::ClassTemplateSpecializationDecl>(specializationDecl->getCanonicalDecl());
        return mMaterializedTemplateSpecializations.contains(canonicalSpecialization);
    }

    bool CPPVisitor::isShaderVariantRootSpecialization(const clang::ClassTemplateSpecializationDecl *specializationDecl) const
    {
        if (specializationDecl == nullptr)
        {
            return false;
        }
        const auto *canonicalSpecialization = llvm::cast<clang::ClassTemplateSpecializationDecl>(specializationDecl->getCanonicalDecl());
        return mShaderVariantRootSpecializations.contains(canonicalSpecialization);
    }

    std::string CPPVisitor::replacePlainTemplateSpecializationRecord(const clang::CXXRecordDecl *primaryDecl)
    {
        if (recordUsesShaderResourceHandles(primaryDecl))
        {
            return replaceShaderResourceBehaviorRecordShell(primaryDecl);
        }

        std::string result;
        const std::string keyword = primaryDecl->isClass() ? "class" : "struct";
        result += mSpaceManager.getSpace() + keyword + " " + getRecordVariantLabel(primaryDecl) + generateBaseClassInRecordDefinition(primaryDecl) + NewLine();
        result += enterScope();
        result += emitNestedRecords(primaryDecl);
        result += generateRecordDataMembers(primaryDecl);
        for (auto *method : primaryDecl->methods())
        {
            if (!method->isCopyAssignmentOperator() && !method->isMoveAssignmentOperator() && !llvm::isa<clang::CXXConstructorDecl>(method) && !llvm::isa<clang::CXXDestructorDecl>(method) && method->hasBody())
            {
                result += generateFunctionDefinition(method);
            }
        }
        result += endClass();
        return result;
    }

    std::string CPPVisitor::replaceShaderResourceBehaviorRecordShell(const clang::CXXRecordDecl *decl)
    {
        std::string result;
        const std::string keyword = decl->isClass() ? "class" : "struct";
        result += mSpaceManager.getSpace() + keyword + " " + getRecordVariantLabel(decl) + generateBaseClassInRecordDefinition(decl) + NewLine();
        result += enterScope();
        result += emitNestedRecords(decl);

        const bool argumentValueRecord = isArgumentRecord(*decl);
        if (argumentValueRecord)
        {
            CPPTypeConvertor argumentTypes(true);
            result += generateRecordDataMembers(decl, &argumentTypes);
        }

        for (auto *method : decl->methods())
        {
            if (!method->isCopyAssignmentOperator() && !method->isMoveAssignmentOperator() && !llvm::isa<clang::CXXConstructorDecl>(method) && !llvm::isa<clang::CXXDestructorDecl>(method) && method->hasBody())
            {
                result += argumentValueRecord ? generateFunctionDefinition(method) : generateShaderResourceBehaviorShellMethod(method);
            }
        }
        result += endClass();
        return result;
    }

    std::string CPPVisitor::generateShaderResourceBehaviorShellMethod(const clang::FunctionDecl *func)
    {
        std::string result;
        result += generateFunctionSignature(func, func->getNameAsString(), "const", &mTypeConvertor);
        result += enterScope();
        if (!func->getReturnType()->isVoidType())
        {
            result += mSpaceManager.getSpace() + "return {}" + EOS();
        }
        result += quitScope();
        return result;
    }

    bool CPPVisitor::directShaderResourceHandleRequiresHostShell(const clang::QualType &type) const
    {
        if (!isShaderResourceHandleType(type))
        {
            return false;
        }

        // UGL::Sampler is a shared handle spelling in the DSL: shader code lowers
        // it to a sampler resource, while generated host code stores it as
        // GVM::RHI::Sampler. Do not shell ordinary host orchestration records just
        // because they cache a sampler created by Device::createSampler().
        return !checkTypeCanonicalName(type, mUGLShaderSamplerName);
    }

    bool CPPVisitor::functionSignatureUsesDirectShaderResourceHandles(const clang::FunctionDecl *func) const
    {
        if (func == nullptr)
        {
            return false;
        }

        if (directShaderResourceHandleRequiresHostShell(func->getReturnType()))
        {
            return true;
        }

        for (const clang::ParmVarDecl *param : func->parameters())
        {
            if (param != nullptr && directShaderResourceHandleRequiresHostShell(param->getType()))
            {
                return true;
            }
        }

        return false;
    }

    bool CPPVisitor::recordUsesDirectShaderResourceHandles(const clang::CXXRecordDecl *decl) const
    {
        if (decl == nullptr)
        {
            return false;
        }

        const clang::CXXRecordDecl *definition = decl->getDefinition();
        if (definition == nullptr)
        {
            definition = decl;
        }

        for (const clang::FieldDecl *field : definition->fields())
        {
            if (field != nullptr && directShaderResourceHandleRequiresHostShell(field->getType()))
            {
                return true;
            }
        }

        for (const clang::CXXMethodDecl *method : definition->methods())
        {
            if (functionSignatureUsesDirectShaderResourceHandles(method))
            {
                return true;
            }
        }

        return false;
    }

    std::string CPPVisitor::getRecordVariantLabel(const clang::CXXRecordDecl *decl)
    {
        if (const auto *specializationDecl = llvm::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>(decl))
        {
            std::string result = specializationDecl->getSpecializedTemplate()->getNameAsString();
            const clang::TemplateArgumentList &templateArgs = specializationDecl->getTemplateArgs();
            for (unsigned i = 0; i < templateArgs.size(); ++i)
            {
                result += "__";
                result += sanitizeTemplateSpecializationComponent(translateTemplateArgument(templateArgs.get(i), &mTypeConvertor));
            }
            return result;
        }
        if (const auto *currentSpecialization = getCurrentTemplateSubstitutionContext();
            currentSpecialization != nullptr && currentSpecialization->getSpecializedTemplate() != nullptr &&
            currentSpecialization->getSpecializedTemplate()->getTemplatedDecl()->getCanonicalDecl() == decl->getCanonicalDecl())
        {
            return getRecordVariantLabel(currentSpecialization);
        }
        return decl == nullptr ? "" : decl->getNameAsString();
    }

    std::string CPPVisitor::inferBindGroupVisibilityExpr(const clang::CXXRecordDecl *bindGroupDecl)
    {
        if (const auto *prepared = mShaderSourcePipelineOptions.preparedShaders)
        {
            const auto typeName = getPreparedRecordSymbolName(*bindGroupDecl);
            if (const auto cached = mBindGroupVisibilityExprCache.find(typeName); cached != mBindGroupVisibilityExprCache.end())
            {
                return cached->second;
            }
            BindGroupStageUsage usage{};
            for (const auto &shader : prepared->shaders)
            {
                for (const auto &group : shader.module.reflection.bindGroups)
                {
                    if (group.typeName == typeName)
                    {
                        usage.usesVertex |= shader.module.reflection.stage == UGLIR::ShaderStage::Vertex;
                        usage.usesFragment |= shader.module.reflection.stage == UGLIR::ShaderStage::Fragment;
                        usage.usesCompute |= shader.module.reflection.stage == UGLIR::ShaderStage::Compute;
                    }
                }
            }
            const auto visibility = formatBindGroupStageMask(usage);
            mBindGroupVisibilityExprCache.emplace(typeName, visibility);
            return visibility;
        }
        return "GVM::RHI::ShaderStage::Vertex | GVM::RHI::ShaderStage::Fragment | GVM::RHI::ShaderStage::Compute";
    }
    std::string CPPVisitor::generateBindGoupAssign(const BindGroupInfoMap &bmap)
    {
        std::string result;
        for (const auto &[index, b] : bmap)
        {
            if (b.isRenderSet)
            {
                result += mSpaceManager.getSpace() + "this->mRenderSetBindGroupIndex = " + std::to_string(index) + EOS();
            }
            else
            {
                result += mSpaceManager.getSpace() + "this->mSlotState->bindGroups.emplace(" + std::to_string(index) + ", " + b.name + "->mBindGroup)" + EOS();
            }
        }
        return result;
    }

    std::optional<std::string> CPPVisitor::tryTranslateVectorCastConstruct(const clang::CastExpr *expr)
    {
        if (const auto *constructor = llvm::dyn_cast<clang::CXXConstructExpr>(expr->getSubExpr()->IgnoreParenCasts());
            constructor != nullptr && Context->hasSameType(constructor->getType(), expr->getType()) &&
            getUGLVectorComponentCount(generateTypeCanonicalName(expr->getType(), &mTypeConvertor)).has_value())
        {
            return translateCXXConstructExprFunction(constructor);
        }
        return std::nullopt;
    }

    std::string CPPVisitor::translateCStyleCastExpr(const clang::CStyleCastExpr *expr)
    {
        if (const auto translated = tryTranslateVectorCastConstruct(expr))
        {
            return *translated;
        }
        return BaseASTVisitor::translateCStyleCastExpr(expr);
    }

    std::string CPPVisitor::translateCXXStaticCastExpr(const clang::CXXStaticCastExpr *expr)
    {
        if (const auto translated = tryTranslateVectorCastConstruct(expr))
        {
            return *translated;
        }
        return BaseASTVisitor::translateCXXStaticCastExpr(expr);
    }

    std::string CPPVisitor::translateCXXConstructExprFunction(const clang::CXXConstructExpr *E)
    {
        const std::string typeName = generateTypeCanonicalName(E->getType(), &mTypeConvertor);
        std::vector<std::string> argStrs;
        for (unsigned i = 0; i < E->getNumArgs(); ++i)
        {
            if (std::string argStr = TranslateExpr(E->getArg(i)); !argStr.empty())
            {
                argStrs.push_back(std::move(argStr));
            }
        }
        if (argStrs.size() == 1)
        {
            if (const std::optional<int> componentCount = getUGLVectorComponentCount(typeName);
                componentCount.has_value() && llvm::isa<clang::MemberExpr>(E->getArg(0)->IgnoreParenImpCasts()))
            {
                if (auto expanded = materializeSingleSwizzleConstructorArgument(typeName, argStrs.front(), *componentCount))
                {
                    return *expanded;
                }
            }
        }
        return typeName + "(" + stringJoin(argStrs, ", ") + ")";
    }

    int CPPVisitor::getAttributeNumber(std::string_view input, std::string_view keyword) const
    {
        const size_t pos = input.find(keyword);
        if (pos == std::string_view::npos)
        {
            return -1;
        }
        const size_t numStartIdx = pos + keyword.length();
        if (numStartIdx >= input.length() || !std::isdigit(static_cast<unsigned char>(input[numStartIdx])))
        {
            return -1;
        }
        int result = 0;
        for (size_t i = numStartIdx; i < input.length() && std::isdigit(static_cast<unsigned char>(input[i])); ++i)
        {
            result = result * 10 + static_cast<int>(input[i] - '0');
        }
        return result;
    }

    std::string CPPVisitor::translateVarDecl(const clang::VarDecl *VD)
    {
        CPPPixelLocalAnalysis(*this).validateAttachmentValueObjectVar(VD);
        if (hasError()) { return {}; }
        setResourceUseInfo(VD->getType(), VD->getLocation());
        if (hasError()) { return {}; }
        std::string result = BaseASTVisitor::translateVarDecl(VD);
        mLastTextureInfo = {};
        mLastBufferInfo = {};
        return result;
    }

    void CPPVisitor::setResourceUseInfo(const clang::QualType &qt, clang::SourceLocation location)
    {
        mLastBufferInfo = {};
        mLastTextureInfo = {};
        const std::string typeName = generateTypeCanonicalName(qt);
        if (typeName.starts_with("UGL::Buffer<"))
        {
            const auto templates = getTemplateArgumentsFromType(qt);
            if (templates.size() > 1 && templates[1].getKind() == clang::TemplateArgument::Type && !templates[1].getAsType().isNull())
            {
                for (const auto &t : getTemplateArgumentsFromType(templates[1].getAsType()))
                {
                    const std::string usageName = translateTemplateArgument(t, &mTypeConvertor);
                    const auto converted = convertBufferUsage(usageName);
                    if (!converted.has_value())
                    {
                        reportError(location, "Unknown buffer usage: " + usageName);
                        return;
                    }
                    mLastBufferInfo.usageInfos.emplace_back(*converted);
                }
                mLastBufferInfo.typeName = translateTemplateArgument(templates.front(), &mTypeConvertor);
            }
        }
        else if (typeName.starts_with("UGL::Texture<"))
        {
            const auto templates = getTemplateArgumentsFromType(qt);
            if (templates.size() > 2 && templates[1].getKind() == clang::TemplateArgument::Type && !templates[1].getAsType().isNull())
            {
                for (const auto &t : getTemplateArgumentsFromType(templates[1].getAsType()))
                {
                    const std::string usageName = translateTemplateArgument(t, &mTypeConvertor);
                    if (usageName == "UGL::PixelLocalAttachment")
                    {
                        mLastTextureInfo.usesPixelLocalAttachment = true;
                    }
                    else if (usageName == "UGL::TextureBinding" || usageName == "UGL::StorageBinding" ||
                             usageName == "UGL::CopySrc" || usageName == "UGL::CopyDst")
                    {
                        mLastTextureInfo.usesPersistentTextureAccess = true;
                    }
                    const auto converted = convertTextureUsage(usageName);
                    if (!converted.has_value())
                    {
                        reportError(location, "Unknown texture usage: " + usageName);
                        return;
                    }
                    mLastTextureInfo.usageInfos.emplace_back(*converted);
                }
                mLastTextureInfo.typeName = translateTemplateArgument(templates.front(), &mTypeConvertor);
                mLastTextureInfo.dimensionCanonicalName = translateTemplateArgument(templates[2], &mTypeConvertor);
            }
        }
    }

    bool CPPVisitor::isArgumentRecord(const clang::CXXRecordDecl &record) const
    {
        if (mShaderSourcePipelineOptions.preparedShaders == nullptr)
        {
            return false;
        }
        const auto symbol = getPreparedRecordSymbolName(record);
        for (const auto &shader : mShaderSourcePipelineOptions.preparedShaders->shaders)
        {
            if (!shader.module.reflection.arguments.enabled)
            {
                continue;
            }
            if (shader.module.reflection.shaderClassName == symbol)
            {
                return true;
            }
            for (const auto &type : shader.module.types)
            {
                if (type.name == symbol)
                {
                    return true;
                }
            }
        }
        return false;
    }

    std::string CPPVisitor::generateRecordFieldDecl(const clang::FieldDecl *decl, CPPTypeConvertor *typeConvertor)
    {
        CPPTypeConvertor argumentTypes(true);
        const auto *record = llvm::dyn_cast<clang::CXXRecordDecl>(decl->getParent());
        auto result = BaseASTVisitor::generateRecordFieldDecl(decl,
            record != nullptr && isArgumentRecord(*record) ? &argumentTypes : typeConvertor);
        if (record != nullptr && isGraphRenderRecord(*record))
        {
            const auto access = decl->getAccess();
            result = std::string(access == clang::AS_public ? "public: " : access == clang::AS_protected ? "protected: " : "private: ") + result;
        }
        return result;
    }

    std::string CPPVisitor::generateArgumentLayout(const clang::CXXRecordDecl &record)
    {
        if (mShaderSourcePipelineOptions.preparedShaders == nullptr)
        {
            return {};
        }
        const auto *reflectionPtr = requirePreparedClassInterface(record);
        if (reflectionPtr == nullptr || hasError())
        {
            return {};
        }
        const auto &reflection = *reflectionPtr;
        const auto &layout = reflection.arguments;
        if (!layout.enabled)
        {
            return {};
        }
        std::string buffers;
        std::string resources;
        for (const auto &resource : reflection.resources)
        {
            if (!UGLIR::isArgumentBackedResource(resource))
            {
                continue;
            }
            std::string visibility = "0";
            for (const auto stage : resource.visibleStages)
            {
                visibility += stage == UGLIR::ShaderStage::Compute ? " | GVM::RHI::ShaderStage::Compute" :
                    stage == UGLIR::ShaderStage::Vertex ? " | GVM::RHI::ShaderStage::Vertex" : " | GVM::RHI::ShaderStage::Fragment";
            }
            if (resource.kind == UGLIR::ResourceKind::UniformBuffer ||
                resource.kind == UGLIR::ResourceKind::StorageBuffer ||
                UGLIR::isBindlessTextureHandleBufferResource(resource))
            {
                const auto bindingType = resource.kind == UGLIR::ResourceKind::UniformBuffer ? "Uniform" :
                    (resource.kind == UGLIR::ResourceKind::StorageBuffer && resource.effectiveAccessMode() == UGLIR::AccessMode::ReadWrite) ? "Storage" : "ReadOnlyStorage";
                buffers += "{.addressOffset = " + std::to_string(resource.argumentAddressOffset) + ", .lengthOffset = " +
                    std::to_string(resource.argumentLengthOffset) + ", .type = GVM::RHI::BufferBindingType::" + bindingType + ", .visibility = " + visibility + "},";
                continue;
            }
            resources += "{.offset = " + std::to_string(resource.argumentAddressOffset) + ", .entry = {.binding = " +
                std::to_string(resource.argumentTableBinding) + ", .visibility = " + visibility;
            if (resource.kind == UGLIR::ResourceKind::Sampler)
            {
                resources += ", .sampler = {.type = GVM::RHI::SamplerBindingType::Filtering}";
            }
            else
            {
                const std::string dimension = resource.textureDimension == UGLIR::TextureDimension::Texture3D ? "e3D" :
                    resource.textureDimension == UGLIR::TextureDimension::Texture2DArray ? "e2DArray" : "e2D";
                if (resource.kind == UGLIR::ResourceKind::StorageTexture)
                {
                    const std::string access = resource.effectiveAccessMode() == UGLIR::AccessMode::Read ? "ReadOnly" : "ReadWrite";
                    resources += ", .storageTexture = {.access = GVM::RHI::StorageTextureAccess::" + access + ", .format = GVM::RHI::TextureFormat::" +
                        UGLIR::textureFormatToken(resource.textureFormat) + ", .viewDimension = GVM::RHI::TextureViewDimension::" + dimension + "}";
                }
                else
                {
                    const std::string sampleType = UGLIR::textureFormatToken(resource.textureFormat).rfind("Depth", 0) == 0 ? "Depth" :
                        resource.elementType.rfind("i", 0) == 0 ? "Sint" : resource.elementType.rfind("u", 0) == 0 ? "Uint" : "Float";
                    resources += ", .texture = {.sampleType = GVM::RHI::TextureSampleType::" + sampleType +
                        ", .viewDimension = GVM::RHI::TextureViewDimension::" + dimension + "}";
                }
            }
            resources += "}},";
        }
        return ", .arguments = {.byteSize = " + std::to_string(layout.byteSize) + ", .buffers = {" + buffers + "}, .resources = {" + resources + "}" +
            (layout.usesBindlessResourceTable ? ", .usesBindlessResourceTable = true" : "") + "}";
    }

    std::string CPPVisitor::generateArgumentMethods(const clang::CXXRecordDecl &record)
    {
        if (mShaderSourcePipelineOptions.preparedShaders == nullptr)
        {
            return {};
        }
        const auto *reflectionPtr = requirePreparedClassInterface(record);
        if (reflectionPtr == nullptr || hasError())
        {
            return {};
        }
        const auto &reflection = *reflectionPtr;
        const auto &layout = reflection.arguments;
        const auto *create = requireCreateMethod(&record, "Args shader class");
        if (create == nullptr || hasError())
        {
            return {};
        }
        if (!layout.enabled && create->getNumParams() != 0)
        {
            return {};
        }
        CPPTypeConvertor argumentTypes(true);
        const bool compute = checkDerivedClassByName(&record, mUGLComputeClassBaseName);
        const bool pixelLocal = checkDerivedClassByName(&record, mUGLPixelLocalRenderClassBaseName);
        std::vector<std::string> paramDecls;
        std::vector<std::string> ctorInits;
        std::vector<std::string> callArgList;
        for (const auto *parameter : create->parameters())
        {
            const std::string paramName = parameter->getNameAsString();
            paramDecls.emplace_back(generateTypeCanonicalName(parameter->getType().getUnqualifiedType(), &argumentTypes) + " " + paramName);
            ctorInits.emplace_back(paramName + "(" + paramName + ")");
            callArgList.emplace_back(paramName);
        }
        const std::string creationParameters = stringJoin(paramDecls, ", ");
        const std::string callArguments = stringJoin(callArgList, ", ");
        std::string parameters = creationParameters;
        if (!parameters.empty() && !pixelLocal)
        {
            parameters += ", ";
        }
        parameters += pixelLocal ? "" : compute ? "uint32_t __ugl_x, uint32_t __ugl_y, uint32_t __ugl_z" :
            "uint32_t __ugl_vertexCount, uint32_t __ugl_instanceCount, uint32_t __ugl_firstVertex, uint32_t __ugl_firstInstance";
        const std::string method = compute ? "dispatchThreads" : "draw";
        const std::string taskType = compute ? "GVM::Core::ComputePassTaskDescriptor" : "GVM::Core::RenderPassTaskDescriptor";
        std::vector<std::string> renderSetViewPaths;
        for (const auto &resource : reflection.resources)
        {
            if (UGLIR::isArgumentBackedResource(resource) &&
                !resource.ownerParamPath.empty() &&
                std::find(renderSetViewPaths.begin(), renderSetViewPaths.end(), resource.ownerParamPath) == renderSetViewPaths.end())
            {
                renderSetViewPaths.push_back(resource.ownerParamPath);
            }
        }
        const auto isRenderSetViewSubResource = [](const UGLIR::ResourceBinding &resource) -> bool
        {
            return UGLIR::isArgumentBackedResource(resource) && !resource.ownerParamPath.empty();
        };
        const auto emitArgumentBufferExpr = [&](const UGLIR::ResourceBinding &resource) -> std::string
        {
            if (!isRenderSetViewSubResource(resource))
            {
                return resource.name;
            }
            const std::string &owner = resource.ownerParamPath;
            switch (resource.resourceRole)
            {
            case UGLIR::ResourceRole::AccessBounds: return owner + ".accessBoundsBufferRange()";
            case UGLIR::ResourceRole::BufferIndexTable:
            case UGLIR::ResourceRole::TextureIndexTable: return owner + ".componentIndexBufferRange(" + std::to_string(resource.resourceIndex - 1u) + "u)";
            case UGLIR::ResourceRole::BufferValue: return owner + ".componentDataBufferRange(" + std::to_string(resource.resourceIndex - 1u) + "u)";
            case UGLIR::ResourceRole::TextureValue: return owner + ".componentBindlessHandleBufferRange(" + std::to_string(resource.resourceIndex - 1u) + "u)";
            case UGLIR::ResourceRole::DrawInfo: return owner + ".entityInfoBufferRange()";
            case UGLIR::ResourceRole::CommandParams: return owner + ".commandParamsBufferRange()";
            default: return resource.name;
            }
        };
        const bool emitDeviceConstructor = layout.enabled || create->getNumParams() == 0u;
        const std::string recordName = getRecordVariantLabel(&record);
        std::string constructor = "\npublic:\n    static constexpr size_t UGLConstructorArgumentCount = " + std::to_string(create->getNumParams()) + "u;\n";
        if (emitDeviceConstructor)
        {
            if (!layout.enabled)
            {
                constructor += "    " + recordName + "() = default;\n";
            }
            constructor += "    /// Initializes creation inputs and builds the native pipeline once; invocation arguments remain explicit.\n    " +
                recordName + "(GVM::RHI::Device __ugl_device" + (creationParameters.empty() ? "" : ", " + creationParameters) + ")";
            if (!ctorInits.empty())
            {
                constructor += "\n        : " + stringJoin(ctorInits, ", ");
            }
            constructor += "\n    {\n        this->mDevice = __ugl_device;\n        this->create(" + callArguments + ");\n    }\n";
        }
        std::vector<std::string> bufferExprs;
        std::vector<std::string> resourceExprs;
        for (const auto &resource : reflection.resources)
        {
            if (!UGLIR::isArgumentBackedResource(resource))
            {
                continue;
            }
            if (resource.kind == UGLIR::ResourceKind::UniformBuffer ||
                resource.kind == UGLIR::ResourceKind::StorageBuffer ||
                UGLIR::isBindlessTextureHandleBufferResource(resource))
            {
                bufferExprs.emplace_back(emitArgumentBufferExpr(resource));
            }
            else if (resource.kind == UGLIR::ResourceKind::Texture ||
                     resource.kind == UGLIR::ResourceKind::StorageTexture ||
                     resource.kind == UGLIR::ResourceKind::Sampler)
            {
                const std::string alternative = resource.kind == UGLIR::ResourceKind::Sampler ? "GVM::RHI::Sampler" : "GVM::RHI::TextureView";
                resourceExprs.emplace_back("GVM::RHI::ArgumentResource(eastl::in_place_type<" + alternative + ">, " + resource.name + ")");
            }
        }
        const uint32_t valueBytes = std::max<uint32_t>(layout.byteSize, 8u);
        std::string capture = layout.byteSize <= 4096u
            ? "        uint8_t __ugl_values[" + std::to_string(valueBytes) + "] = {};\n"
            : "        eastl::vector<uint8_t> __ugl_values(" + std::to_string(valueBytes) + ", 0);\n";
        const UGLIR::Module *module = nullptr;
        for (const auto &shader : mShaderSourcePipelineOptions.preparedShaders->shaders)
        {
            if (shader.module.reflection.shaderClassName == reflection.shaderClassName)
            {
                module = &shader.module;
                break;
            }
        }
        for (const auto &field : layout.values)
        {
            const auto type = UGLIR::describeValueType(*module, field.type);
            for (uint32_t index = 0; index < field.scalarCount; ++index)
            {
                std::string source = field.path;
                if (type && type->matrixRows != 0)
                {
                    source += "[" + std::to_string(index / type->matrixColumns) + "][" + std::to_string(index % type->matrixColumns) + "]";
                }
                else if (field.scalarCount > 1)
                {
                    source += "[" + std::to_string(index) + "]";
                }
                capture += "        UGLC::Generated::WriteArgumentScalar(__ugl_values, " + std::to_string(field.offset + index * 4) + ", " + source + ");\n";
            }
        }
        if (!bufferExprs.empty())
        {
            capture += "        const GVM::RHI::BufferRange __ugl_buffers[] = {" + stringJoin(bufferExprs, ", ") + "};\n";
        }
        if (!resourceExprs.empty())
        {
            capture += "        const GVM::RHI::ArgumentResource __ugl_resources[] = {" + stringJoin(resourceExprs, ", ") + "};\n";
        }
        capture += "        GVM::RHI::ArgumentsDescriptor __ugl_descriptor;\n        __ugl_descriptor.layout = this->pipelineDescriptor.layout;\n        __ugl_descriptor.values = __ugl_values;\n";
        if (!bufferExprs.empty())
        {
            capture += "        __ugl_descriptor.buffers = __ugl_buffers;\n";
        }
        if (!resourceExprs.empty())
        {
            capture += "        __ugl_descriptor.resources = __ugl_resources;\n";
        }
        if (!renderSetViewPaths.empty())
        {
            for (const auto &ownerPath : renderSetViewPaths)
            {
                capture += "        GVM_REQUIRE(" + ownerPath + ".isValid(), \"Shader invocation requires a valid RenderSetView.\");\n";
                capture += "        GVM_REQUIRE(" + ownerPath + ".device() != nullptr && " + ownerPath + ".device() == this->mDevice, \"RenderSet requires the same RHI device as the executing shader.\");\n";
            }
        }
        std::string result = constructor;
        const std::vector<std::string> operations = compute ? std::vector<std::string>{"dispatchThreads", "dispatchWorkgroupsIndirect"} : pixelLocal ? std::vector<std::string>{"draw"} :
            std::vector<std::string>{"draw", "drawIndexed", "drawIndirect", "drawIndexedIndirect", "drawIndirectCount", "drawIndexedIndirectCount"};
        for (const auto &operation : operations)
        {
            const bool counted = operation == "drawIndirectCount" || operation == "drawIndexedIndirectCount";
            const bool indexed = operation == "drawIndexed" || operation == "drawIndexedIndirect" || operation == "drawIndexedIndirectCount";
            const bool indirect = counted || operation == "dispatchWorkgroupsIndirect" || operation == "drawIndirect" || operation == "drawIndexedIndirect";
            std::string controls;
            if (indexed)
            {
                controls = "GVM::RHI::BufferRange __ugl_indexBuffer, GVM::RHI::IndexFormat __ugl_indexFormat, ";
            }
            if (indirect)
            {
                controls += "GVM::RHI::BufferRange __ugl_indirectBuffer";
                if (!compute)
                {
                    controls += counted ? ", GVM::RHI::BufferRange __ugl_indirectCountBuffer, uint32_t __ugl_maxDrawCount, uint32_t __ugl_stride = 0" :
                        ", uint32_t __ugl_indirectCommandCount, uint32_t __ugl_stride = 0";
                }
            }
            else if (!pixelLocal)
            {
                controls += indexed ? "uint32_t __ugl_indexCount, uint32_t __ugl_instanceCount, uint32_t __ugl_firstIndex, int32_t __ugl_baseVertex, uint32_t __ugl_firstInstance" :
                    compute ? "uint32_t __ugl_x, uint32_t __ugl_y, uint32_t __ugl_z" :
                    "uint32_t __ugl_vertexCount, uint32_t __ugl_instanceCount, uint32_t __ugl_firstVertex, uint32_t __ugl_firstInstance";
            }
            const std::string signature = creationParameters + (creationParameters.empty() || controls.empty() ? "" : ", ") + controls;
            const bool snapshotRequired = layout.enabled;
            result += "    /// Args are captured when the task is created; index, indirect, and count buffers are validated and retained when the task is recorded into a pass.\n    " + taskType + " " + operation + "(" + signature + ")\n    {\n";
            if (snapshotRequired)
            {
                result += capture;
                result += "        auto __ugl_arguments = this->mDevice->createArguments(__ugl_descriptor);\n";
            }
            result += "        auto __ugl_pipeline = this->pipeline;\n";
            if (compute && !indirect)
            {
                result += "        const uint32_t __ugl_gx = __ugl_x / workGroupX + (__ugl_x % workGroupX != 0);\n        const uint32_t __ugl_gy = __ugl_y / workGroupY + (__ugl_y % workGroupY != 0);\n        const uint32_t __ugl_gz = __ugl_z / workGroupZ + (__ugl_z % workGroupZ != 0);\n";
            }
            result += "        " + taskType + " __ugl_task;\n";
            if (layout.enabled || reflection.resources.empty())
            {
                result += "        __ugl_task.resources.complete = true;\n";
                for (const auto &ownerPath : renderSetViewPaths)
                {
                    result += "        " + ownerPath + ".appendPassReadAccesses(__ugl_task.resources);\n";
                }
                for (const auto &resource : reflection.resources)
                {
                    if (!UGLIR::isArgumentBackedResource(resource) || isRenderSetViewSubResource(resource))
                    {
                        continue;
                    }
                    const bool buffer = resource.kind == UGLIR::ResourceKind::UniformBuffer || resource.kind == UGLIR::ResourceKind::StorageBuffer;
                    const bool texture = resource.kind == UGLIR::ResourceKind::Texture || resource.kind == UGLIR::ResourceKind::StorageTexture;
                    if (buffer || texture)
                    {
                        const bool writes = resource.effectiveAccessMode() != UGLIR::AccessMode::Read;
                        result += "        __ugl_task.resources.accesses.push_back(GVM::Core::Private::PassResourceAccess::" +
                            std::string(buffer ? "buffer(" : "texture(") + resource.name + ", " + (writes ? "true" : "false") + "));\n";
                    }
                }
                if (indexed)
                {
                    result += "        __ugl_task.resources.accesses.push_back(GVM::Core::Private::PassResourceAccess::buffer(__ugl_indexBuffer, false));\n";
                }
                if (indirect)
                {
                    result += "        __ugl_task.resources.accesses.push_back(GVM::Core::Private::PassResourceAccess::buffer(__ugl_indirectBuffer, false));\n";
                }
                if (counted)
                {
                    result += "        __ugl_task.resources.accesses.push_back(GVM::Core::Private::PassResourceAccess::buffer(__ugl_indirectCountBuffer, false));\n";
                }
            }
            if (pixelLocal)
            {
                result += "        __ugl_task.phaseRequirement = GVM::Core::RenderPassPhaseRequirement::PixelLocalOnly;\n";
            }
            std::string lambdaCapture = "=";
            for (size_t ownerIndex = 0u; ownerIndex < renderSetViewPaths.size(); ++ownerIndex)
            {
                lambdaCapture += ", __ugl_view_" + std::to_string(ownerIndex) + " = " + renderSetViewPaths[ownerIndex];
            }
            result += std::string("        __ugl_task.") + (compute ? "dispatchFn" : "drawFn") +
                " = [" + lambdaCapture + "](" + (compute ? "GVM::RHI::ComputePassEncoder" : "GVM::RHI::RenderPassEncoder") +
                " __ugl_pass)\n        {\n";
            for (size_t ownerIndex = 0u; ownerIndex < renderSetViewPaths.size(); ++ownerIndex)
            {
                result += "            (void)__ugl_view_" + std::to_string(ownerIndex) + ";\n";
            }
            result += "            __ugl_pass->setPipeline(__ugl_pipeline);\n";
            if (snapshotRequired)
            {
                result += "            __ugl_pass->setArguments(__ugl_arguments);\n";
            }
            if (pixelLocal)
            {
                result += "            __ugl_pass->drawPixels();\n";
            }
            else if (indexed)
            {
                result += "            __ugl_pass->setIndexBuffer(__ugl_indexBuffer, __ugl_indexFormat);\n";
                if (indirect)
                {
                    result += counted ?
                        "            __ugl_pass->drawIndexedIndirectCount(__ugl_indirectBuffer, __ugl_indirectCountBuffer, __ugl_maxDrawCount, __ugl_stride);\n" :
                        "            __ugl_pass->drawIndexedIndirect(__ugl_indirectBuffer, __ugl_indirectCommandCount, __ugl_stride);\n";
                }
                else
                {
                    result += "            __ugl_pass->drawIndexed(__ugl_indexCount, __ugl_instanceCount, __ugl_firstIndex, __ugl_baseVertex, __ugl_firstInstance);\n";
                }
            }
            else if (indirect)
            {
                if (compute)
                {
                    result += "            __ugl_pass->dispatchWorkgroupsIndirect(__ugl_indirectBuffer);\n";
                }
                else
                {
                    result += counted ?
                        "            __ugl_pass->drawIndirectCount(__ugl_indirectBuffer, __ugl_indirectCountBuffer, __ugl_maxDrawCount, __ugl_stride);\n" :
                        "            __ugl_pass->drawIndirect(__ugl_indirectBuffer, __ugl_indirectCommandCount, __ugl_stride);\n";
                }
            }
            else
            {
                result += compute ? "            __ugl_pass->dispatchWorkgroups(__ugl_gx, __ugl_gy, __ugl_gz);\n" :
                    "            __ugl_pass->draw(__ugl_vertexCount, __ugl_instanceCount, __ugl_firstVertex, __ugl_firstInstance);\n";
            }
            result += "        };\n        return __ugl_task;\n    }\n";
        }
        if (!layout.enabled)
        {
            return result;
        }
        result += "    /// Preserves the existing callable pipeline spelling with the same complete argument prefix.\n    " + taskType + " run(" + parameters + ")\n    {\n        return " + method + "(";
        result += callArguments;
        if (!callArguments.empty() && !pixelLocal)
        {
            result += ", ";
        }
        result += pixelLocal ? ");\n    }\n" : compute ? "__ugl_x, __ugl_y, __ugl_z);\n    }\n" : "__ugl_vertexCount, __ugl_instanceCount, __ugl_firstVertex, __ugl_firstInstance);\n    }\n";
        return result;
    }

} // namespace UGLC::CodeGen::CPP
