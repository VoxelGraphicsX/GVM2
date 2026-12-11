#include "CPPVisitor.hpp"

#include <CodeGen/UGLC.Constants.hpp>
#include <llvm/Support/Casting.h>

#include <cctype>
#include <unordered_set>

namespace UGLC::CodeGen::CPP
{
    namespace
    {
        std::string makeExportArrayVariableName(const std::string &name)
        {
            return name + "__UGL__ARRAY";
        }
    } // namespace

    std::string CPPVisitor::replaceRendererClass(const clang::CXXRecordDecl *decl)
    {
        std::string result;
        const std::string keyword = decl->isClass() ? "class" : "struct";
        const std::string name = decl->getNameAsString();
        const std::string ImplName = name + "Impl";
        std::vector<std::pair<std::string, clang::FieldDecl *>> rendererExportedVariables;
        std::vector<std::string> exportedRenderSets;
        std::vector<std::string> exportedRenderSetTypes;
        std::unordered_set<std::string> seenExportedRenderSetTypes;
        std::string rendererNamespaceName = decl->getQualifiedNameAsString();
        if (requireRendererRenderMethod(decl) == nullptr || hasError())
        {
            return {};
        }

        if (auto *templateDecl = decl->getDescribedClassTemplate())
        {
            result += NewLine();
            result += generateTemplateParameters(templateDecl->getTemplateParameters());
        }

        if (rendererNamespaceName == name)
        {
            rendererNamespaceName.clear();
        }
        else
        {
            rendererNamespaceName = rendererNamespaceName.substr(0, rendererNamespaceName.size() - 2 - name.size());
        }

        const auto sp = [&]() { return mSpaceManager.getSpace(); };
        result += sp() + keyword + " " + ImplName + " : public GVM::Core::AbstractRendererImpl " + NewLine();
        result += enterScope();
        result += emitNestedRecords(decl);

        for (auto *f : getAllFieldFromRecord(decl))
        {
            if (!checkAttibuteByName(f, mUGLAttributeExportName))
            {
                continue;
            }
            if (auto *recordDecl = getUnqualifiedType(f->getType())->getAsCXXRecordDecl();
                recordDecl != nullptr && getClassCanonicalName(recordDecl) == mUGLRenderSetName)
            {
                exportedRenderSets.emplace_back(f->getNameAsString());
                const auto templateArgs = getTemplateArgumentsFromType(f->getType());
                if (!templateArgs.empty() && templateArgs.front().getKind() == clang::TemplateArgument::Type)
                {
                    if (auto *renderSetTypeDecl = templateArgs.front().getAsType()->getAsCXXRecordDecl())
                    {
                        const std::string renderSetTypeName = getClassCanonicalName(renderSetTypeDecl);
                        if (seenExportedRenderSetTypes.emplace(renderSetTypeName).second)
                        {
                            exportedRenderSetTypes.emplace_back(renderSetTypeName);
                        }
                    }
                }
            }
            else
            {
                rendererExportedVariables.emplace_back(f->getNameAsString(), f);
                result += sp() + "eastl::array<" + generateTypeCanonicalName(f->getType(), &mTypeConvertor) + ",3> " + makeExportArrayVariableName(f->getNameAsString()) + EOS();
            }
        }

        result += generateExportVariableEnum(rendererExportedVariables);
        result += generateRecordDataMembers(decl, &mTypeConvertor);
        result += makeRenderSetExecuteCommand(exportedRenderSets);
        result += sp() + "private: eastl::vector<ExportVariables> mUpdatedVariables" + EOS();
        const std::string frameCounterVar(mUGLFrameCounterVariableName);
        const std::string frameRingVar(mUGLFrameRingBufferVariableName);
        result += sp() + "private: uint64_t " + frameCounterVar + " = 0" + EOS();
        result += sp() + "private: uint64_t " + frameRingVar + " = 1" + EOS();

        for (auto *method : decl->methods())
        {
            if (method->isCopyAssignmentOperator() || method->isMoveAssignmentOperator() ||
                llvm::isa<clang::CXXConstructorDecl>(method) || llvm::isa<clang::CXXDestructorDecl>(method))
            {
                continue;
            }
            if (method->getNameAsString() == "render")
            {
                if (functionRequiresDeletedDefinition(method))
                {
                    result += generateDeletedFunctionDeclaration(method, "renderImpl");
                }
                else
                {
                    result += generateFunctionSignature(method, "renderImpl");
                    result += generateFunctionBody(method);
                }
            }
            else
            {
                result += generateFunctionDefinition(method);
            }
        }

        result += sp() + "private: uint64_t getNextFrameCounter() const" + NewLine() + enterScope();
        result += sp() + "return " + frameCounterVar + EOS() + quitScope();
        result += sp() + "private: uint64_t getCurrentFrameCounter() const" + NewLine() + enterScope();
        result += sp() + "return " + frameCounterVar + EOS() + quitScope();

        result += sp() + "private: void assignExportVariables()" + NewLine() + enterScope();
        result += sp() + "for(const auto& var : mUpdatedVariables)" + NewLine() + enterScope();
        result += sp() + "switch (var)" + NewLine() + enterScope();
        for (const auto &[varName, evar] : rendererExportedVariables)
        {
            (void)evar;
            result += sp() + "case ExportVariables::" + varName + ": " + varName + " = " + makeExportArrayVariableName(varName) + "[getCurrentFrameCounter()]; break" + EOS();
        }
        result += quitScope() + quitScope() + quitScope();

        result += sp() + "public:" + NewLine();
        result += sp() + "void render()" + NewLine() + enterScope();
        result += sp() + "if(" + frameRingVar + " != 1)" + NewLine() + enterScope();
        result += sp() + "assignExportVariables()" + EOS() + quitScope();
        result += sp() + "renderImpl()" + EOS();
        result += sp() + frameCounterVar + " = (" + frameCounterVar + " + 1) % this->" + frameRingVar + EOS();
        result += sp() + "mUpdatedVariables.clear()" + EOS() + quitScope();

        result += sp() + "void setFrameRingBufferCountOne()" + NewLine() + enterScope();
        result += sp() + frameRingVar + " = 1" + EOS() + quitScope();
        result += sp() + "void setFrameRingBufferCountThree()" + NewLine() + enterScope();
        result += sp() + frameRingVar + " = 3" + EOS() + quitScope();

        for (const auto &[varName, varDecl] : rendererExportedVariables)
        {
            const std::string varTypeName = generateTypeCanonicalName(varDecl->getType(), &mTypeConvertor);
            std::string varFunctionName = varName;
            if (!varFunctionName.empty())
            {
                varFunctionName[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(varFunctionName[0])));
            }

            result += sp() + "const " + varTypeName + "& get" + varFunctionName + "()" + NewLine() + enterScope();
            result += sp() + "return " + varName + EOS() + quitScope();
            result += sp() + "void set" + varFunctionName + "(const " + varTypeName + "& var)" + NewLine() + enterScope();
            result += sp() + "if(" + frameRingVar + " == 1)" + NewLine() + enterScope();
            result += sp() + "this->" + varName + " = var" + EOS() + quitScope();
            result += sp() + "else" + NewLine() + enterScope();
            result += sp() + "mUpdatedVariables.emplace_back(ExportVariables::" + varName + ")" + EOS();
            result += sp() + "this->" + makeExportArrayVariableName(varName) + "[getNextFrameCounter()] = var" + EOS();
            result += quitScope() + quitScope();
        }
        result += endClass();
        result += sp() + NewLine() + "using " + name + " = eastl::intrusive_ptr<" + ImplName + ">" + EOS();
        result += sp() + "inline " + name + " make" + name + "(){return new " + ImplName + ";}" + NewLine();
        result += makeExportHeader(rendererNamespaceName, exportedRenderSets, exportedRenderSetTypes);
        return result;
    }

    std::string CPPVisitor::generateExportVariableEnum(const std::vector<std::pair<std::string, clang::FieldDecl *>> &rendererExportedVariables)
    {
        std::string result = mSpaceManager.getSpace() + "private: enum class ExportVariables : uint64_t\n" + enterScope();
        for (const auto &pair : rendererExportedVariables)
        {
            result += mSpaceManager.getSpace() + pair.first + "," + NewLine();
        }
        if (!rendererExportedVariables.empty())
        {
            result.erase(result.size() - 2, 2);
            result += NewLine();
        }
        result += endClass();
        return result;
    }

    std::string CPPVisitor::makeRenderSetExecuteCommand(const std::vector<std::string> &exportedRenderSets)
    {
        const auto emitDispatch = [&](const std::string &signature, const std::string &caseBodySuffix, const std::string &fallbackReturn) -> std::string {
            const auto sp = [&]() { return mSpaceManager.getSpace(); };
            std::string out = sp() + "public: virtual " + signature + " override" + NewLine() + enterScope();
            out += sp() + "switch (renderSetHandle)" + NewLine() + enterScope();
            for (const auto &renderSet : exportedRenderSets)
            {
                out += sp() + "case ExportedRenderSet::" + renderSet + ":" + NewLine();
                out += sp() + (fallbackReturn.empty() ? "this->" : "return this->") + renderSet + caseBodySuffix + NewLine();
                if (fallbackReturn.empty())
                {
                    out += sp() + "break" + EOS();
                }
            }
            out += sp() + "default: GVM_FATAL(\"can not find RenderSet\")" + EOS();
            out += quitScope();
            if (!fallbackReturn.empty())
            {
                out += sp() + "return " + fallbackReturn + EOS();
            }
            out += quitScope();
            return out;
        };

        return emitDispatch(
                   "void executeRenderSetCommand(GVM::Core::RenderSetHandle renderSetHandle, const GVM::Core::AbstractRenderSetCommandEncoder &command)",
                   "->executeCommand(command);",
                   "") +
               emitDispatch(
                   "GVM::Core::AbstractRenderSetCommandEncoder createRenderSetCommandEncoder(GVM::Core::RenderSetHandle renderSetHandle)",
                   "->createEncoder();",
                   "nullptr") +
               emitDispatch(
                   "bool checkRenderSetComponentResourceName(GVM::Core::RenderSetHandle renderSetHandle, GVM::Core::RenderComponentHandle renderComponentHandle, const eastl::string &name)",
                   "->checkComponentResourceName(renderComponentHandle, name);",
                   "false");
    }

    std::string CPPVisitor::makeExportHeader(const std::string &rendererNamespaceName, const std::vector<std::string> &exportedRenderSets, const std::vector<std::string> &exportedRenderSetTypes)
    {
        std::string result;
        result += "#if defined(" + std::string(mUGLExportFileMacro) + ")\n#include <inttypes.h>\n#include <GVMCore/GVMCore.Public.hpp>\n";
        if (!rendererNamespaceName.empty())
        {
            result += "namespace " + rendererNamespaceName + "\n" + enterScope();
        }

        result += mSpaceManager.getSpace() + "namespace ExportedRenderSet\n" + enterScope();
        for (size_t i = 0; i < exportedRenderSets.size(); ++i)
        {
            result += mSpaceManager.getSpace() + "static constexpr uint64_t " + exportedRenderSets[i] + " = " + std::to_string(i + 1) + EOS();
        }
        result += endClass() + "\n";

        if (!rendererNamespaceName.empty())
        {
            result += quitScope();
        }

        for (const auto &name : exportedRenderSetTypes)
        {
            auto componentInfoIt = mRenderSetComponentInfos.find(name);
            if (componentInfoIt == mRenderSetComponentInfos.end())
            {
                continue;
            }
            result += mSpaceManager.getSpace() + "namespace " + name + "Components\n" + enterScope();
            for (size_t i = 0; i < componentInfoIt->second.size(); ++i)
            {
                result += mSpaceManager.getSpace() + "static constexpr GVM::Core::RenderComponentHandle " + componentInfoIt->second[i].varName + " = " + std::to_string(i + 1) + EOS();
            }
            result += quitScope();
        }

        result += "#endif //" + std::string(mUGLExportFileMacro) + "\n";
        return result;
    }
} // namespace UGLC::CodeGen::CPP
