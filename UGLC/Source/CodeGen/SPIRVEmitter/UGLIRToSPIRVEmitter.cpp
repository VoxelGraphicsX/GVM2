#include "UGLIRToSPIRVEmitter.hpp"

#include "SPIRVModuleBuilder.hpp"
#include "SPIRVValidation.hpp"

#include <CodeGen/Diagnostics.hpp>
#include <CodeGen/UGLIR/UGLIRTypeUtils.hpp>
#include <CodeGen/UGLC.Constants.hpp>

#include <sstream>
#include <utility>

namespace UGLC::CodeGen::SPIRVEmitter
{
    namespace
    {
        /** Finds the entry function in a lowered single-entry UGLIR module. */
        const UGLIR::Function *findEntryFunction(const UGLIR::Module &module)
        {
            for (const UGLIR::Function &function : module.functions)
            {
                if (function.isEntryPoint)
                {
                    return &function;
                }
            }
            return nullptr;
        }
    } // namespace

    UGLIRToSPIRVEmissionResult emitModuleAsSPIRV(const UGLIR::Module &module,
                                                 bool optimize,
                                                 bool emitDebugArtifacts)
    {
        UGLIRToSPIRVEmissionResult result;
        SPIRVModuleBuildResult buildResult = buildSPIRVModuleFromUGLIR(module);
        for (const SPIRVModuleBuildDiagnostic &diagnostic : buildResult.diagnostics)
        {
            result.diagnostics.push_back({
                .kind = UGLIRToSPIRVDiagnosticKind::Emitter,
                .sourceLocation = diagnostic.sourceLocation,
                .message = diagnostic.message,
            });
        }
        if (!result.diagnostics.empty())
        {
            return result;
        }

        std::vector<uint32_t> finalWords;
        if (optimize)
        {
            if (emitDebugArtifacts)
            {
                result.rawWordDump = dumpSPIRVWordsAsHexText(buildResult.words);
                result.rawDisassembly = disassembleSPIRVWords(buildResult.words).disassembly;
            }
            SPIRVOptimizationResult optimizationResult = optimizeSPIRVWordsForRuntime(buildResult.words);
            if (!optimizationResult.optimized)
            {
                result.diagnostics.push_back({
                    .kind = UGLIRToSPIRVDiagnosticKind::Validator,
                    .sourceLocation = module.sourceLocation,
                    .message = optimizationResult.diagnostics.empty() ? std::string("SPIRV-Tools failed to validate or optimize the generated direct SPIR-V module.") : optimizationResult.diagnostics,
                });
                return result;
            }
            finalWords = std::move(optimizationResult.words);
        }
        else
        {
            finalWords = std::move(buildResult.words);
        }

        SPIRVValidationResult finalValidation = validateAndDisassembleSPIRVWords(finalWords, emitDebugArtifacts);
        if (emitDebugArtifacts)
        {
            result.wordDump = dumpSPIRVWordsAsHexText(finalWords);
            result.disassembly = finalValidation.disassembly;
            if (!optimize)
            {
                result.rawWordDump = result.wordDump;
                result.rawDisassembly = result.disassembly;
            }
        }
        if (!finalValidation.valid)
        {
            result.diagnostics.push_back({
                .kind = UGLIRToSPIRVDiagnosticKind::Validator,
                .sourceLocation = module.sourceLocation,
                .message = finalValidation.diagnostics.empty() ? std::string("SPIRV-Tools rejected the generated module.") : finalValidation.diagnostics,
            });
            return result;
        }

        UGLC::CodeGen::CompiledShaderBinary binary;
        const UGLIR::Function *entryFunction = findEntryFunction(module);
        binary.stage = UGLIR::toShaderStageKind(entryFunction == nullptr ? module.reflection.stage : entryFunction->stage);
        binary.backendName = "UGLIR/SPIR-V";
        binary.entryPoint = UGLIR::entryPointNameForEntryKind(entryFunction == nullptr ? module.reflection.entryKind : entryFunction->entryKind);
        binary.sourceName = module.sourceLocation.file;
        binary.spirvWords = std::move(finalWords);
        result.binary = std::move(binary);
        return result;
    }

    /** Converts the emission diagnostics into structured records for DiagnosticsEngine reporting. */
    std::vector<UGLC::CodeGen::DiagnosticRecord> collectUGLIRToSPIRVEmissionDiagnosticRecords(const UGLIRToSPIRVEmissionResult &result)
    {
        std::vector<UGLC::CodeGen::DiagnosticRecord> records;
        for (const UGLIRToSPIRVEmissionDiagnostic &diagnostic : result.diagnostics)
        {
            UGLC::CodeGen::DiagnosticRecord record = {};
            record.message = (diagnostic.kind == UGLIRToSPIRVDiagnosticKind::Validator ? "UGLIR SPIR-V validator: " : "UGLIR SPIR-V emitter: ") + diagnostic.message;
            record.level = clang::DiagnosticsEngine::Error;
            record.file = diagnostic.sourceLocation.file;
            record.line = diagnostic.sourceLocation.line;
            record.column = diagnostic.sourceLocation.column;
            records.push_back(std::move(record));
        }
        return records;
    }
} // namespace UGLC::CodeGen::SPIRVEmitter
