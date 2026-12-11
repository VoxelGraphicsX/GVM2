#pragma once

#include <CodeGen/UGLIR/UGLIRCore.hpp>
#include <CodeGen/ConstructorArgumentContract.hpp>
#include <CodeGen/MetalShaderCompiler.hpp>

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace clang
{
    class ASTContext;
    class CXXRecordDecl;
    class Sema;
}

namespace UGLC::CodeGen
{
    struct ShaderBindGroupInfo;
    using BindGroupInfoMap = std::map<int, ShaderBindGroupInfo>;

    /** Receives optional backend debug artifacts emitted by the UGLIR shader pipeline. */
    class IShaderDebugOutputSink
    {
    public:
        virtual ~IShaderDebugOutputSink() = default;

        /** Stores one debug artifact at a path relative to the UGLC output directory; returns false on duplicate path. */
        virtual bool storeShaderDebugOutput(const std::string &relativePath, std::string content) = 0;
    };

    namespace ShaderEmitter
    {
        /** Owns one verified, AST-independent shader module. */
        struct PreparedShader
        {
            UGLIR::Module module;
        };

        /** Owns verified shader modules and constructor contracts independently of Clang AST lifetime. */
        struct PreparedShaderTranslationUnit
        {
            std::vector<PreparedShader> shaders;
            std::vector<ConstructorArgumentContract> argumentContracts;
        };

        /** Instantiates concrete shader entries and exports verified, AST-independent modules. */
        PreparedShaderTranslationUnit prepareShaderTranslationUnit(clang::ASTContext &context, clang::Sema &sema,
                                                                  bool argumentContractsOnly = false);

        /** Finds the unique prepared shader matching a concrete shader record and entry name; sets errorOut on failure. */
        const PreparedShader *findPreparedShader(const PreparedShaderTranslationUnit &shaders,
                                                 const clang::CXXRecordDecl &shaderClassDecl,
                                                 const std::string &entryName,
                                                 const std::string &diagnosticPrefix,
                                                 std::string &errorOut);

        /** Writes each prepared module's debug representation once before backend emission; returns false on duplicate path. */
        bool storePreparedShaderDebugOutputs(const PreparedShaderTranslationUnit &shaders, IShaderDebugOutputSink &sink);
    } // namespace ShaderEmitter

    /** Configures UGLIR shader emission options shared across host and shader emitters. */
    struct ShaderSourcePipelineOptions
    {
        IShaderDebugOutputSink *debugOutputSink = nullptr;
        bool optimizeSPIRV = true;
        MetalCompilerOptions metalCompiler;
        const ShaderEmitter::PreparedShaderTranslationUnit *preparedShaders = nullptr;
        uint64_t frontendTimestamp = 0;
    };
} // namespace UGLC::CodeGen
