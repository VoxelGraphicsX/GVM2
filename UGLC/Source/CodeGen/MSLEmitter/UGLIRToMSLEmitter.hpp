#pragma once

#include <CodeGen/UGLIR/UGLIRCore.hpp>
#include <CodeGen/Diagnostics.hpp>
#include <CodeGen/ShaderCompilerService.hpp>

#include <optional>
#include <string>
#include <vector>

namespace UGLC::CodeGen::MSLEmitter
{
    /** Describes one source-bound failure produced while converting UGLIR into Metal Shading Language. */
    struct UGLIRToMSLEmissionDiagnostic
    {
        UGLIR::SourceLocation sourceLocation;
        std::string message;
    };

    /** Stores the generated MSL source or the diagnostics that explain why emission failed. */
    struct UGLIRToMSLEmissionResult
    {
        std::optional<UGLC::CodeGen::EmittedShaderSource> source;
        std::vector<UGLIRToMSLEmissionDiagnostic> diagnostics;
    };

    /** Emits UGLIR as a Metal shader source payload directly from module reflection. */
    UGLIRToMSLEmissionResult emitModuleAsMSL(const UGLIR::Module &module);

    /** Converts the emission diagnostics into structured records for DiagnosticsEngine reporting. */
    std::vector<UGLC::CodeGen::DiagnosticRecord> collectUGLIRToMSLEmissionDiagnosticRecords(const UGLIRToMSLEmissionResult &result);
} // namespace UGLC::CodeGen::MSLEmitter
