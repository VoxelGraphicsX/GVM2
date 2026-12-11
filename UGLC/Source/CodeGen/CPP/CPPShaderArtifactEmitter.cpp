#include "CPPVisitor.hpp"

#include <CodeGen/GeneratedShaderArtifactSupport.hpp>
#include <CodeGen/MSL/MSLPrelude.hpp>
#include <CodeGen/MSLEmitter/UGLIRToMSLEmitter.hpp>
#include <CodeGen/MetalShaderCompiler.hpp>
#include <CodeGen/SPIRVEmitter/UGLIRToSPIRVEmitter.hpp>
#include <CodeGen/ShaderBufferLayoutValidator.hpp>
#include <CodeGen/UGLIR/UGLIRNameUtils.hpp>

#include <clang/AST/DeclCXX.h>
#include <clang/AST/DeclTemplate.h>

#include <iomanip>
#include <sstream>

namespace UGLC::CodeGen::CPP
{
    namespace
    {
        constexpr const char *kMSLPreludeVariableName = "__UGL__Global__MSLHeader";

        /** Formats a 32-bit SPIR-V word as an uppercase 0xXXXXXXXX literal. */
        std::string formatSpirvWordLiteral(uint32_t word)
        {
            std::ostringstream stream;
            stream << "0x" << std::hex << std::uppercase << std::setw(8) << std::setfill('0') << word;
            return stream.str();
        }

        /** Stores SPIR-V debug dumps when a debug artifact sink is active; returns false on duplicate path. */
        bool storeSPIRVDebugArtifacts(
            IShaderDebugOutputSink *sink,
            const UGLIR::Module &module,
            const SPIRVEmitter::UGLIRToSPIRVEmissionResult &emission)
        {
            if (sink == nullptr)
            {
                return true;
            }
            const std::string dumpStem = UGLIR::makeUGLIRDebugArtifactStem(module.name);
            if (!emission.rawWordDump.empty() &&
                !sink->storeShaderDebugOutput("spv/" + dumpStem + ".raw.spv.txt", emission.rawWordDump))
            {
                return false;
            }
            if (!emission.rawDisassembly.empty() &&
                !sink->storeShaderDebugOutput("spv/" + dumpStem + ".raw.spvasm", emission.rawDisassembly))
            {
                return false;
            }
            return sink->storeShaderDebugOutput("spv/" + dumpStem + ".spv.txt", emission.wordDump) &&
                   sink->storeShaderDebugOutput("spv/" + dumpStem + ".spvasm", emission.disassembly);
        }
    } // namespace

    std::string CPPVisitor::buildEmbeddedShaderArtifactMember(
        const std::string &memberName,
        const clang::CXXRecordDecl *shaderClassDecl,
        const clang::FunctionDecl *entryFunction,
        const BindGroupInfoMap &bindGroupInfoMap,
        const clang::ClassTemplateSpecializationDecl *templateSpecialization)
    {
        for (const auto &[slotIndex, bindGroupInfo] : bindGroupInfoMap)
        {
            (void)slotIndex;
            if (bindGroupInfo.name != "vertex")
            {
                continue;
            }
            const clang::FieldDecl *fieldDecl = nullptr;
            if (shaderClassDecl != nullptr)
            {
                for (const clang::FieldDecl *candidate : getAllFieldFromRecord(shaderClassDecl))
                {
                    if (candidate != nullptr && candidate->getNameAsString() == bindGroupInfo.name)
                    {
                        fieldDecl = candidate;
                        break;
                    }
                }
            }
            const std::string ctx = shaderClassDecl != nullptr ? " in shader class \"" + shaderClassDecl->getQualifiedNameAsString() + "\"" : "";
            reportError(fieldDecl != nullptr ? static_cast<const clang::Decl *>(fieldDecl) : static_cast<const clang::Decl *>(shaderClassDecl),
                "UGL DSL reserves variable identifier \"vertex\" for shader stage names. Rename shader binding variable \"vertex\"" + ctx + ".");
            return {};
        }

        validateMSLShaderBufferLayouts(*this, bindGroupInfoMap);
        if (hasError())
        {
            return {};
        }
        if (shaderClassDecl == nullptr || entryFunction == nullptr || mShaderSourcePipelineOptions.preparedShaders == nullptr)
        {
            reportError(shaderClassDecl, "UGLIR emitter: missing prepared shader or concrete entry function.");
            return {};
        }
        const UGLIR::Reflection *classReflection = requirePreparedClassInterface(*shaderClassDecl);
        if (classReflection == nullptr)
        {
            return {};
        }
        if (classReflection->arguments.enabled)
        {
            validateMSLConstructorArgumentBufferLayouts(*this, *shaderClassDecl);
            if (hasError())
            {
                return {};
            }
        }

        const clang::CXXRecordDecl *moduleRecordDecl = templateSpecialization != nullptr
            ? static_cast<const clang::CXXRecordDecl *>(templateSpecialization)
            : shaderClassDecl;
        std::string lookupError;
        const ShaderEmitter::PreparedShader *prepared = ShaderEmitter::findPreparedShader(
            *mShaderSourcePipelineOptions.preparedShaders,
            *moduleRecordDecl,
            entryFunction->getNameAsString(),
            "UGLIR emitter: ",
            lookupError);
        if (prepared == nullptr)
        {
            reportError(shaderClassDecl, lookupError);
            return {};
        }

        const MSLEmitter::UGLIRToMSLEmissionResult mslEmission = MSLEmitter::emitModuleAsMSL(prepared->module);
        if (!mslEmission.diagnostics.empty() || !mslEmission.source.has_value())
        {
            reportError(MSLEmitter::collectUGLIRToMSLEmissionDiagnosticRecords(mslEmission));
            return {};
        }
        if (mShaderSourcePipelineOptions.debugOutputSink != nullptr)
        {
            const std::string dumpStem = UGLIR::makeUGLIRDebugArtifactStem(prepared->module.name);
            std::string debugSource = MSL::MakeMSLPreludeSource();
            if (!debugSource.empty() && debugSource.back() != '\n')
            {
                debugSource += '\n';
            }
            debugSource += mslEmission.source->sourceText;
            if (!mShaderSourcePipelineOptions.debugOutputSink->storeShaderDebugOutput("msl/" + dumpStem + ".msl", std::move(debugSource)))
            {
                reportError(shaderClassDecl, "UGLIR debug output: duplicate artifact path \"msl/" + dumpStem + ".msl\".");
                return {};
            }
        }

        const SPIRVEmitter::UGLIRToSPIRVEmissionResult spirvEmission = SPIRVEmitter::emitModuleAsSPIRV(
            prepared->module,
            mShaderSourcePipelineOptions.optimizeSPIRV,
            mShaderSourcePipelineOptions.debugOutputSink != nullptr);
        if (!spirvEmission.diagnostics.empty() || !spirvEmission.binary.has_value() || spirvEmission.binary->spirvWords.empty())
        {
            if (!spirvEmission.diagnostics.empty())
            {
                reportError(SPIRVEmitter::collectUGLIRToSPIRVEmissionDiagnosticRecords(spirvEmission));
                return {};
            }
            reportError(shaderClassDecl, "UGLIR SPIR-V emitter: direct SPIR-V writer produced an empty SPIR-V module.");
            return {};
        }
        if (!storeSPIRVDebugArtifacts(mShaderSourcePipelineOptions.debugOutputSink, prepared->module, spirvEmission))
        {
            reportError(shaderClassDecl, "UGLIR debug output: duplicate SPIR-V artifact path for \"" + prepared->module.name + "\".");
            return {};
        }

        const std::string space = mSpaceManager.getSpace();
        std::string out;
        std::string metallibArrayName;
        if (mShaderSourcePipelineOptions.metalCompiler.enabled)
        {
            std::string metalError;
            const auto bytes = compileMetalLibrary(MSL::MakeMSLPreludeSource() + mslEmission.source->sourceText,
                                                   mShaderSourcePipelineOptions.metalCompiler,
                                                   metalError);
            if (!bytes.has_value())
            {
                reportError(shaderClassDecl, metalError);
                return {};
            }
            metallibArrayName = memberName + "_MetallibBytes";
            out += space + "static constexpr uint8_t " + metallibArrayName + "[] = {\n";
            for (size_t offset = 0; offset < bytes->size(); offset += 24)
            {
                out += space + "    ";
                for (size_t i = offset; i < bytes->size() && i < offset + 24; ++i)
                {
                    out += std::to_string((*bytes)[i]) + ",";
                }
                out += '\n';
            }
            out += space + "};\n";
        }

        const auto &spirvWords = spirvEmission.binary->spirvWords;
        const std::string spirvArrayName = memberName + "_SpirvWords";
        out += space + "static constexpr uint32_t " + spirvArrayName + "[] = {\n";
        for (size_t i = 0; i < spirvWords.size(); ++i)
        {
            if ((i % 8u) == 0u)
            {
                out += space + "    ";
            }
            out += formatSpirvWordLiteral(spirvWords[i]);
            if (i + 1 < spirvWords.size())
            {
                out += ", ";
            }
            if (((i + 1) % 8u) == 0u || i + 1 == spirvWords.size())
            {
                out += '\n';
            }
        }
        out += space + "};\n";

        out += space + "inline static const UGLC::Generated::ShaderArtifact " + memberName + " = UGLC::Generated::MakeShaderArtifact(\n";
        out += space + "    " + std::string(kMSLPreludeVariableName) + " + " + FormatShaderTextExpression("\n" + mslEmission.source->sourceText) + ",\n";
        out += space + "    " + spirvArrayName + ",\n";
        out += space + "    " + std::to_string(spirvWords.size());
        if (!metallibArrayName.empty())
        {
            out += "\n, eastl::vector<uint8_t>(" + metallibArrayName + ", " + metallibArrayName + " + sizeof(" + metallibArrayName + "))\n";
        }
        else
        {
            out += '\n';
        }
        out += space + ");\n";
        return out;
    }
} // namespace UGLC::CodeGen::CPP
