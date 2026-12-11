// UGLC – Single-TU two-pass Clang driver with dedicated 8 MiB worker stack.

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <clang/AST/ASTConsumer.h>
#include <clang/AST/RecursiveASTVisitor.h>
#include <clang/Basic/Diagnostic.h>
#include <clang/Basic/Version.h>
#include <clang/Frontend/CompilerInstance.h>
#include <clang/Frontend/CompilerInvocation.h>
#include <clang/Frontend/FrontendActions.h>
#include <clang/Lex/PreprocessorOptions.h>
#include <clang/Sema/Scope.h>
#include <clang/Sema/Sema.h>
#include <clang/Sema/SemaConsumer.h>
#include <clang/Tooling/CommonOptionsParser.h>
#include <clang/Tooling/Tooling.h>
#include <llvm/Support/SaveAndRestore.h>
#include <llvm/Support/thread.h>
#include <llvm/TargetParser/Host.h>

#include <CompilerOutputWriter.hpp>
#include <CodeGen/CPP/CPPVisitor.hpp>
#include <CodeGen/Diagnostics.hpp>
#include <CodeGen/GeneratedShaderArtifactSupport.hpp>
#include <CodeGen/MSL/MSLPrelude.hpp>
#include <CodeGen/ShaderEmitter/PreparedShaderTranslationUnit.hpp>
#include <CodeGen/SingleHeaderGenerator.hpp>
#include <CodeGen/TaskProjectionBuilder.hpp>
#include <nlohmann/json.hpp>
#include <spirv-tools/libspirv.h>

namespace
{
    std::string trimAsciiWhitespace(std::string value)
    {
        const auto isNotWhitespace = [](unsigned char ch) {
            return !std::isspace(ch);
        };
        auto beginIt = std::find_if(value.begin(), value.end(), isNotWhitespace);
        if (beginIt == value.end())
        {
            return {};
        }
        auto endIt = std::find_if(value.rbegin(), value.rend(), isNotWhitespace).base();
        return std::string(beginIt, endIt);
    }

    void appendUniquePath(std::vector<std::string> &paths, const std::string &path)
    {
        const std::string normalizedPath = trimAsciiWhitespace(path);
        if (normalizedPath.empty())
        {
            return;
        }
        const auto alreadyPresent = std::find_if(paths.begin(), paths.end(), [&](const std::string &existingPath) {
            return std::filesystem::path(existingPath).lexically_normal() == std::filesystem::path(normalizedPath).lexically_normal();
        });
        if (alreadyPresent == paths.end())
        {
            paths.emplace_back(normalizedPath);
        }
    }

    /** Invalidates owned UGLIR shader outputs on failure and prunes stale owned outputs on success. */
    class ArtifactPublication
    {
    public:
        /** Prepares publication tracking for an explicitly supplied output directory without wiping unchanged outputs upfront. */
        static std::unique_ptr<ArtifactPublication> create(const std::filesystem::path &outputDir, std::string &errorOut)
        {
            if (outputDir.empty())
            {
                errorOut = "The UGLIR pipeline requires an output directory.";
                return nullptr;
            }
            return std::unique_ptr<ArtifactPublication>(new ArtifactPublication(outputDir));
        }

        /** Removes partial or stale outputs on any failed compilation or failed artifact write. */
        ~ArtifactPublication()
        {
            if (!mPublished)
            {
                std::string error;
                if (!invalidate(error))
                {
                    llvm::errs() << error << '\n';
                }
            }
        }

        /** Prunes stale compiler-owned outputs not written in this run, then marks the invocation published. */
        bool publishKeeping(const std::vector<std::filesystem::path> &writtenRelativePaths, std::string &errorOut)
        {
            std::unordered_set<std::string> keep;
            keep.reserve(writtenRelativePaths.size());
            for (const auto &rel : writtenRelativePaths)
            {
                keep.insert(rel.lexically_normal().generic_string());
            }
            for (const char *name : {"dsl_single_header.hpp", "generate_result.hpp", "exports.hpp", "shader-compilation.json", "experimental-compilation.json", "constructor-arguments.json"})
            {
                if (!keep.contains(name))
                {
                    std::error_code ec;
                    std::filesystem::remove_all(UGLC::App::toExtendedFilesystemPath(mOutputDir / name), ec);
                    if (ec)
                    {
                        errorOut = "Failed to prune stale shader artifact \"" + (mOutputDir / name).string() + "\": " + ec.message();
                        return false;
                    }
                }
            }
            for (const char *dirName : {"uglir", "msl", "hlsl", "spv"})
            {
                const std::filesystem::path dirPath = mOutputDir / dirName;
                const std::filesystem::path extendedDir = UGLC::App::toExtendedFilesystemPath(dirPath);
                std::error_code ec;
                if (!std::filesystem::exists(extendedDir, ec) || ec)
                {
                    continue;
                }
                const std::string dirPrefix = std::string(dirName) + "/";
                bool anyKept = false;
                for (const auto &kept : keep)
                {
                    if (kept.starts_with(dirPrefix))
                    {
                        anyKept = true;
                        break;
                    }
                }
                if (!anyKept)
                {
                    std::filesystem::remove_all(extendedDir, ec);
                    if (ec)
                    {
                        errorOut = "Failed to prune stale shader directory \"" + dirPath.string() + "\": " + ec.message();
                        return false;
                    }
                    continue;
                }
                for (std::filesystem::directory_iterator it(extendedDir, ec), end; !ec && it != end; it.increment(ec))
                {
                    const std::string rel = (std::filesystem::path(dirName) / it->path().filename()).lexically_normal().generic_string();
                    if (!keep.contains(rel))
                    {
                        std::error_code rmEc;
                        std::filesystem::remove_all(it->path(), rmEc);
                    }
                }
            }
            mPublished = true;
            return true;
        }

    private:
        explicit ArtifactPublication(const std::filesystem::path &outputDir)
            : mOutputDir(outputDir)
        {
        }

        /** Removes only compiler-owned shader outputs and preserves unrelated output-directory files. */
        bool invalidate(std::string &errorOut)
        {
            for (const char *name : {"dsl_single_header.hpp", "generate_result.hpp", "exports.hpp", "shader-compilation.json", "experimental-compilation.json", "constructor-arguments.json", "uglir", "msl", "hlsl", "spv"})
            {
                const std::filesystem::path artifact = mOutputDir / name;
                std::error_code error;
                std::filesystem::remove_all(UGLC::App::toExtendedFilesystemPath(artifact), error);
                if (error)
                {
                    errorOut = "Failed to invalidate shader artifact \"" + artifact.string() + "\": " + error.message();
                    return false;
                }
            }
            return true;
        }

        std::filesystem::path mOutputDir;
        bool mPublished = false;
    };

    std::optional<std::string> readEnvironmentPath(const char *name)
    {
        const char *value = std::getenv(name);
        if (value == nullptr)
        {
            return std::nullopt;
        }
        const std::string normalizedValue = trimAsciiWhitespace(value);
        if (normalizedValue.empty())
        {
            return std::nullopt;
        }
        return normalizedValue;
    }

    /** Parses an explicit case-insensitive "on"/"off" CLI switch. */
    std::optional<bool> parseOnOffOption(std::string value)
    {
        value = trimAsciiWhitespace(std::move(value));
        for (char &character : value)
        {
            if (character >= 'A' && character <= 'Z')
            {
                character = static_cast<char>(character - 'A' + 'a');
            }
        }
        if (value == "on")
        {
            return true;
        }
        if (value == "off")
        {
            return false;
        }
        return std::nullopt;
    }

    std::optional<std::string> captureCommandOutput(const char *command)
    {
        std::array<char, 256> buffer = {};
        std::string output;
#if defined(_WIN32)
        FILE *pipe = _popen(command, "r");
#else
        FILE *pipe = popen(command, "r");
#endif
        if (pipe == nullptr)
        {
            return std::nullopt;
        }
        while (fgets(buffer.data(), static_cast<int>(buffer.size()), pipe) != nullptr)
        {
            output += buffer.data();
        }
#if defined(_WIN32)
        const int exitCode = _pclose(pipe);
#else
        const int exitCode = pclose(pipe);
#endif
        if (exitCode != 0)
        {
            return std::nullopt;
        }
        output = trimAsciiWhitespace(output);
        if (output.empty())
        {
            return std::nullopt;
        }
        return output;
    }

    std::optional<std::string> detectAppleSdkRoot()
    {
#if defined(__APPLE__)
        if (auto environmentSdkRoot = readEnvironmentPath("SDKROOT"))
        {
            return environmentSdkRoot;
        }
        return captureCommandOutput("xcrun --show-sdk-path 2>/dev/null");
#else
        return std::nullopt;
#endif
    }

    std::optional<std::string> detectAppleMetalCompiler()
    {
#if defined(__APPLE__)
        return captureCommandOutput("xcrun --sdk macosx --find metal 2>/dev/null");
#else
        return std::nullopt;
#endif
    }

    bool fsExists(const std::filesystem::path &path) noexcept
    {
        std::error_code ec;
        return std::filesystem::exists(path, ec) && !ec;
    }

    bool fsIsDirectory(const std::filesystem::path &path) noexcept
    {
        std::error_code ec;
        return std::filesystem::is_directory(path, ec) && !ec;
    }

    bool fsIsRegularFile(const std::filesystem::path &path) noexcept
    {
        std::error_code ec;
        return std::filesystem::is_regular_file(path, ec) && !ec;
    }

    void *getExecutableAddressAnchor()
    {
        return reinterpret_cast<void *>(&getExecutableAddressAnchor);
    }

    std::optional<std::string> resolveClangResourceDir(const char *argv0, std::string &errorOut)
    {
        if (auto configuredResourceDir = readEnvironmentPath("UGLC_LLVM_RESOURCE_DIR"))
        {
            return *configuredResourceDir;
        }
        const std::string resourceDir = clang::CompilerInvocation::GetResourcesPath(argv0, getExecutableAddressAnchor());
        if (!resourceDir.empty() && fsExists(resourceDir) && fsIsDirectory(resourceDir))
        {
            return resourceDir;
        }
        errorOut = UGLC::CodeGen::formatUnlocatedDiagnostic("Unable to resolve clang resource directory automatically. Pass --resource-dir or set UGLC_LLVM_RESOURCE_DIR explicitly.");
        return std::nullopt;
    }

    void printUsage()
    {
        llvm::outs()
            << "UGLC - Compiler for C++ Rendering System Development\n"
            << "Usage:\n"
            << "  UGLC -s <source> -o <output-dir> [options]\n\n"
            << "Options:\n"
            << "  -s, --source <file>                  Source DSL entry file\n"
            << "  -I, --include <dir>                  Include search directory (repeatable)\n"
            << "      --dsl-dir <dir>                  DSL source root eligible for inlining (repeatable)\n"
            << "  -o, --output <dir>                   Output directory\n"
            << "      --emit-dsl-single-header <on|off> Emit pre-codegen merged DSL header (default: on)\n"
            << "      --resource-dir <dir>             Explicit clang resource directory\n"
            << "      --sdkroot <dir>                  Explicit Apple SDK root\n"
            << "      --target <triple>                Explicit target triple\n"
            << "      --shader-pipeline <uglir>        Shader pipeline (must be uglir)\n"
            << "      --emit-argument-contracts-only   Validate Args and export contracts only\n"
            << "      --emit-metallib <on|off>         Embed precompiled Metal library\n"
            << "      --metal-compiler <path>          Apple Metal compiler executable\n"
            << "      --metal-target <triple>          Metal library target triple\n"
            << "      --no-spirv-optimization          Emit unoptimized direct SPIR-V\n"
            << "      --dump-debug-artifacts           Emit .uglir.txt, .msl, and .spvasm debug files\n"
            << "  -v, --version                        Print version\n"
            << "  -h, --help                           Print help\n";
    }
} // namespace

/** Completes shader semantics inside an isolated Clang frontend. */
class ShaderSemanticConsumer final : public clang::SemaConsumer
{
public:
    /** Writes owned shader modules into the translation-unit result. */
    explicit ShaderSemanticConsumer(UGLC::CodeGen::ShaderEmitter::PreparedShaderTranslationUnit &result,
                                    bool argumentContractsOnly)
        : Result(result), ArgumentContractsOnly(argumentContractsOnly) {}

    void InitializeSema(clang::Sema &sema) override { Sema = &sema; }
    void ForgetSema() override { Sema = nullptr; }

    void HandleTagDeclDefinition(clang::TagDecl *declaration) override
    {
        if (Sema != nullptr)
        {
            UGLC::CodeGen::TaskProjectionBuilder::complete(*Sema, *declaration);
        }
    }

    void HandleTranslationUnit(clang::ASTContext &context) override
    {
        if (Sema == nullptr || context.getDiagnostics().hasErrorOccurred())
        {
            return;
        }
        // ParseAST has already exited the parser's TU scope. Lazy builtins
        // created by implicit special members still require a live TUScope.
        clang::Scope translationUnitScope(nullptr, clang::Scope::DeclScope, context.getDiagnostics());
        translationUnitScope.setEntity(context.getTranslationUnitDecl());
        llvm::SaveAndRestore<clang::Scope *> scopeBinding(Sema->TUScope, &translationUnitScope);
        Result = UGLC::CodeGen::ShaderEmitter::prepareShaderTranslationUnit(context, *Sema, ArgumentContractsOnly);
    }

private:
    UGLC::CodeGen::ShaderEmitter::PreparedShaderTranslationUnit &Result;
    bool ArgumentContractsOnly;
    clang::Sema *Sema = nullptr;
};

/** Parses original shader input without attaching host code generation. */
class ShaderSemanticFrontendAction final : public clang::ASTFrontendAction
{
public:
    ShaderSemanticFrontendAction(UGLC::CodeGen::ShaderEmitter::PreparedShaderTranslationUnit &result, uint64_t timestamp,
                                 bool argumentContractsOnly)
        : Result(result), Timestamp(timestamp), ArgumentContractsOnly(argumentContractsOnly) {}

    bool BeginInvocation(clang::CompilerInstance &compiler) override
    {
        compiler.getPreprocessorOpts().SourceDateEpoch = Timestamp;
        compiler.getPreprocessorOpts().addMacroDef(UGLC::CodeGen::mUGLShaderArgsReadonlyMacro);
        return true;
    }

    std::unique_ptr<clang::ASTConsumer> CreateASTConsumer(clang::CompilerInstance &, llvm::StringRef) override
    {
        return std::make_unique<ShaderSemanticConsumer>(Result, ArgumentContractsOnly);
    }

private:
    UGLC::CodeGen::ShaderEmitter::PreparedShaderTranslationUnit &Result;
    uint64_t Timestamp;
    bool ArgumentContractsOnly;
};

/** Wraps any action-creating callable in a Clang FrontendActionFactory. */
template <typename FactoryFn>
class LambdaFrontendActionFactory final : public clang::tooling::FrontendActionFactory
{
public:
    explicit LambdaFrontendActionFactory(FactoryFn fn)
        : mCreate(std::move(fn))
    {
    }

    std::unique_ptr<clang::FrontendAction> create() override
    {
        return mCreate();
    }

private:
    FactoryFn mCreate;
};

/** Generates host code after the isolated shader frontend has finished. */
class BaseGeneratorASTConsumer : public clang::SemaConsumer
{
public:
    BaseGeneratorASTConsumer(clang::Rewriter *rewriter, clang::ASTContext *context,
                             UGLC::CodeGen::ShaderSourcePipelineOptions options = {})
        : Visitor(rewriter, context, options)
    {
    }

    void InitializeSema(clang::Sema &sema) override { Sema = &sema; }
    void ForgetSema() override { Sema = nullptr; }

    void HandleTagDeclDefinition(clang::TagDecl *declaration) override
    {
        if (Sema != nullptr)
        {
            UGLC::CodeGen::TaskProjectionBuilder::complete(*Sema, *declaration);
        }
    }

    void HandleTranslationUnit(clang::ASTContext &context) override
    {
        if (context.getDiagnostics().hasErrorOccurred())
        {
            return;
        }
        Visitor.collectStaticShaderVariants(context.getTranslationUnitDecl());
        if (!Visitor.hasError())
        {
            Visitor.TraverseDecl(context.getTranslationUnitDecl());
        }
    }

private:
    clang::Sema *Sema = nullptr;
    UGLC::CodeGen::CPP::CPPVisitor Visitor;
};

/** Binds a Clang Rewriter and flushes rewritten source buffers when the TU succeeds. */
class BaseGeneratorFrontendAction : public clang::ASTFrontendAction
{
public:
    BaseGeneratorFrontendAction(UGLC::App::SharedResults &store, UGLC::CodeGen::ShaderSourcePipelineOptions options = {})
        : Store(store)
        , ShaderSourcePipelineOptions(options)
    {
    }

    bool BeginInvocation(clang::CompilerInstance &compiler) override
    {
        compiler.getPreprocessorOpts().SourceDateEpoch = ShaderSourcePipelineOptions.frontendTimestamp;
        return true;
    }

    std::unique_ptr<clang::ASTConsumer> CreateASTConsumer(clang::CompilerInstance &compiler, llvm::StringRef) override
    {
        TheRewriter.setSourceMgr(compiler.getSourceManager(), compiler.getLangOpts());
        return std::make_unique<BaseGeneratorASTConsumer>(&TheRewriter, &compiler.getASTContext(), ShaderSourcePipelineOptions);
    }

    void EndSourceFileAction() override
    {
        if (getCompilerInstance().getDiagnostics().hasErrorOccurred())
        {
            return;
        }
        auto &SM = TheRewriter.getSourceMgr();
        auto storeBuffer = [&](clang::FileID fileId) {
            const clang::FileEntry *entry = SM.getFileEntryForID(fileId);
            if (entry == nullptr)
            {
                return;
            }
            llvm::StringRef path = entry->tryGetRealPathName();
            if (path.empty())
            {
                return;
            }
            std::string rewritten;
            llvm::raw_string_ostream rewrittenStream(rewritten);
            TheRewriter.getEditBuffer(fileId).write(rewrittenStream);
            rewrittenStream.flush();
            llvm::outs() << "generated file: " << path.str() << '\n';
            Store.store(path.str(), std::move(rewritten));
        };

        const clang::FileID mainFileId = SM.getMainFileID();
        storeBuffer(mainFileId);
        for (auto it = TheRewriter.buffer_begin(); it != TheRewriter.buffer_end(); ++it)
        {
            if (it->first != mainFileId)
            {
                storeBuffer(it->first);
            }
        }
    }

private:
    clang::Rewriter TheRewriter;
    UGLC::App::SharedResults &Store;
    UGLC::CodeGen::ShaderSourcePipelineOptions ShaderSourcePipelineOptions;
};

/** Adapts UGLIR shader debug output writes to the app-level result store. */
class SharedResultsShaderDebugOutputSink final : public UGLC::CodeGen::IShaderDebugOutputSink
{
public:
    explicit SharedResultsShaderDebugOutputSink(UGLC::App::SharedResults &store)
        : Store(store)
    {
    }

    bool storeShaderDebugOutput(const std::string &relativePath, std::string content) override
    {
        if (!Store.storeUnique(relativePath, std::move(content)))
        {
            llvm::errs() << UGLC::CodeGen::formatUnlocatedDiagnostic("UGLIR debug output: duplicate artifact path \"" + relativePath + "\".") << '\n';
            return false;
        }
        return true;
    }

private:
    UGLC::App::SharedResults &Store;
};

static void addCommonAdjusters(clang::tooling::ClangTool &tool, const std::vector<std::string> &commonArgs, const std::vector<std::filesystem::path> &includePaths)
{
    using clang::tooling::ArgumentInsertPosition;
    tool.appendArgumentsAdjuster(clang::tooling::getInsertArgumentAdjuster("-std=c++20", ArgumentInsertPosition::BEGIN));
    std::vector<std::string> includeArgs;
    includeArgs.reserve(includePaths.size());
    for (const auto &includePath : includePaths)
    {
        includeArgs.push_back("-I" + includePath.string());
    }
    tool.appendArgumentsAdjuster(clang::tooling::getInsertArgumentAdjuster(includeArgs, ArgumentInsertPosition::END));
    tool.appendArgumentsAdjuster(clang::tooling::getInsertArgumentAdjuster(commonArgs, ArgumentInsertPosition::END));
}

/** Runs a bool-returning compiler task on a dedicated thread with an 8 MiB stack. */
template <typename Task>
static bool runWithLargeStack(Task &&fn)
{
    bool succeeded = false;
    llvm::thread worker(std::optional<unsigned>(8u * 1024u * 1024u), [&]() {
        succeeded = fn();
    });
    worker.join();
    return succeeded;
}

static std::string MakeHostShaderOnlyStubs()
{
    return R"UGL(
#ifndef __UGLC_HOST_SHADER_ONLY_STUBS_HPP
#define __UGLC_HOST_SHADER_ONLY_STUBS_HPP
namespace UGL
{
struct UGLC_HostWaveMask
{
    unsigned int x = 0;
    unsigned int y = 0;
    unsigned int z = 0;
    unsigned int w = 0;
};
template <class T> T WaveReadLaneAt(T value, unsigned int laneIndex) = delete;
template <class T> T WaveReadLaneFirst(T value) = delete;
template <class T> T WavePrefixSum(T value) = delete;
inline unsigned int WaveActiveCountBits(bool predicate) = delete;
inline unsigned int WavePrefixCountBits(bool predicate) = delete;
inline UGLC_HostWaveMask WaveActiveBallot(bool predicate) = delete;
template <class T> UGLC_HostWaveMask WaveMatch(T value) = delete;
template <class T> T QuadReadLaneAt(T value, unsigned int laneIndex) = delete;
template <class T> T QuadReadAcrossX(T value) = delete;
template <class T> T QuadReadAcrossY(T value) = delete;
template <class T> T QuadReadAcrossDiagonal(T value) = delete;
template <class T> T WaveReadAcrossX(T value) = delete;
template <class T> T WaveReadAcrossY(T value) = delete;
template <class T> T WaveReadAcrossDiagonal(T value) = delete;
inline unsigned int WaveGetLaneCount() = delete;
inline unsigned int WaveGetLaneIndex() = delete;
} // namespace UGL
#endif
)UGL";
}

/// Holds the parsed and normalized command-line values shared by every compile phase.
struct CompilerCommandLine
{
    std::string sourcePath;
    std::vector<std::string> includePathsStr;
    std::vector<std::string> dslSourceRootsStr;
    std::vector<std::filesystem::path> includePaths;
    std::vector<std::filesystem::path> dslSourceRoots;
    std::string outputDir;
    bool emitDslSingleHeader = true;
    bool argumentContractsOnly = false;
    bool optimizeSPIRV = true;
    bool dumpDebugArtifacts = false;
    std::string emitMetallib;
    std::string metalCompilerExecutable;
    std::string metalCompilerTarget;
    std::optional<std::string> resourceDirOverride;
    std::optional<std::string> sdkRootOverride;
    std::optional<std::string> targetTripleOverride;
    std::unique_ptr<ArtifactPublication> publication;
};

/// Holds the translation-unit discovery result used by the Clang parser and the final merge.
struct TranslationUnitDiscovery
{
    std::string dslSingleHeader;
    std::string canonicalSourcePath;
};

/// Holds the resolved compiler arguments that every translation-unit invocation shares.
struct CompilerEnvironment
{
    std::string clangResourceDir;
    std::optional<std::string> appleSdkRoot;
    std::string targetTriple;
    std::vector<std::string> commonArgs;
};

/// Holds the result stores that survive from the compile phase to the merge phase.
struct CompilerOutputs
{
    UGLC::App::SharedResults globalStore;
    UGLC::App::SharedResults uglirShaderDebugStore;
};

static std::vector<std::filesystem::path> normalizePathList(std::vector<std::string> &pathsStr)
{
    std::vector<std::string> normalized;
    normalized.reserve(pathsStr.size());
    for (const auto &path : pathsStr)
    {
        appendUniquePath(normalized, path);
    }
    pathsStr = std::move(normalized);
    std::vector<std::filesystem::path> paths;
    paths.reserve(pathsStr.size());
    for (const auto &path : pathsStr)
    {
        paths.emplace_back(path);
    }
    return paths;
}

/// Parses command-line options without exceptions; sets printedHelp on -h/--help/-v/--version or errorOut on failure.
static std::optional<CompilerCommandLine> parseCommandLine(int argc, const char **argv, bool &printedHelp, std::string &errorOut)
{
    CompilerCommandLine cmd;
    cmd.metalCompilerExecutable = UGLC_DEFAULT_METAL_COMPILER;
    bool emitMetallibSpecified = false;
    cmd.emitMetallib = cmd.metalCompilerExecutable.empty() ? "off" : "on";
    cmd.metalCompilerTarget = "air64-apple-macosx15.0.0";
    std::string emitDslSingleHeaderValue = "on";
    std::string selectedPipeline = "uglir";
    int shaderPipelineCount = 0;

    auto consumeValue = [&](int &index, std::string_view flag, std::optional<std::string_view> inlineValue, std::string &out) -> bool {
        if (inlineValue.has_value())
        {
            out = std::string(*inlineValue);
            return true;
        }
        if (index + 1 >= argc)
        {
            errorOut = UGLC::CodeGen::formatUnlocatedDiagnostic("Option " + std::string(flag) + " requires a value.");
            return false;
        }
        out = argv[++index];
        return true;
    };

    for (int i = 1; i < argc; ++i)
    {
        const std::string_view arg = argv[i];
        if (arg == "-h" || arg == "--help")
        {
            printUsage();
            printedHelp = true;
            return std::nullopt;
        }
        if (arg == "-v" || arg == "--version")
        {
#ifndef UGLC_VERSION_STRING
#define UGLC_VERSION_STRING "1.0.0"
#endif
#ifndef UGLC_ABI_VERSION
#define UGLC_ABI_VERSION 1
#endif
            llvm::outs() << "UGLC " << UGLC_VERSION_STRING << " (ABI " << UGLC_ABI_VERSION << ", " << clang::getClangFullVersion() << ")\n";
            printedHelp = true;
            return std::nullopt;
        }
        if (arg == "--emit-argument-contracts-only")
        {
            cmd.argumentContractsOnly = true;
            continue;
        }
        if (arg == "--no-spirv-optimization")
        {
            cmd.optimizeSPIRV = false;
            continue;
        }
        if (arg == "--dump-debug-artifacts")
        {
            cmd.dumpDebugArtifacts = true;
            continue;
        }
        if (arg.starts_with("-I") && arg.size() > 2u)
        {
            cmd.includePathsStr.emplace_back(arg.substr(2u));
            continue;
        }

        std::string_view key = arg;
        std::optional<std::string_view> inlineVal;
        if (const size_t eq = arg.find('='); eq != std::string_view::npos && arg.starts_with("--"))
        {
            key = arg.substr(0, eq);
            inlineVal = arg.substr(eq + 1u);
        }

        std::string value;
        if (key == "-s" || key == "--source")
        {
            if (!consumeValue(i, key, inlineVal, cmd.sourcePath)) { return std::nullopt; }
        }
        else if (key == "-I" || key == "--include")
        {
            if (!consumeValue(i, key, inlineVal, value)) { return std::nullopt; }
            cmd.includePathsStr.push_back(std::move(value));
        }
        else if (key == "--dsl-dir")
        {
            if (!consumeValue(i, key, inlineVal, value)) { return std::nullopt; }
            cmd.dslSourceRootsStr.push_back(std::move(value));
        }
        else if (key == "-o" || key == "--output")
        {
            if (!consumeValue(i, key, inlineVal, cmd.outputDir)) { return std::nullopt; }
        }
        else if (key == "--emit-dsl-single-header")
        {
            if (!consumeValue(i, key, inlineVal, emitDslSingleHeaderValue)) { return std::nullopt; }
        }
        else if (key == "--resource-dir")
        {
            if (!consumeValue(i, key, inlineVal, value)) { return std::nullopt; }
            cmd.resourceDirOverride = std::move(value);
        }
        else if (key == "--sdkroot")
        {
            if (!consumeValue(i, key, inlineVal, value)) { return std::nullopt; }
            cmd.sdkRootOverride = std::move(value);
        }
        else if (key == "--target")
        {
            if (!consumeValue(i, key, inlineVal, value)) { return std::nullopt; }
            cmd.targetTripleOverride = std::move(value);
        }
        else if (key == "--shader-pipeline")
        {
            if (!consumeValue(i, key, inlineVal, selectedPipeline)) { return std::nullopt; }
            ++shaderPipelineCount;
        }
        else if (key == "--emit-metallib")
        {
            if (!consumeValue(i, key, inlineVal, cmd.emitMetallib)) { return std::nullopt; }
            emitMetallibSpecified = true;
        }
        else if (key == "--metal-compiler")
        {
            if (!consumeValue(i, key, inlineVal, cmd.metalCompilerExecutable)) { return std::nullopt; }
        }
        else if (key == "--metal-target")
        {
            if (!consumeValue(i, key, inlineVal, cmd.metalCompilerTarget)) { return std::nullopt; }
        }
        else
        {
            errorOut = UGLC::CodeGen::formatUnlocatedDiagnostic("Option '" + std::string(arg) + "' does not exist");
            return std::nullopt;
        }
    }

    if (shaderPipelineCount > 1)
    {
        errorOut = UGLC::CodeGen::formatUnlocatedDiagnostic("Specify --shader-pipeline only once.");
        return std::nullopt;
    }
    if (selectedPipeline != "uglir")
    {
        errorOut = UGLC::CodeGen::formatUnlocatedDiagnostic("Legacy shader pipeline has been removed; --shader-pipeline must be uglir.");
        return std::nullopt;
    }
    llvm::outs() << "UGLC shader pipeline: UGLIR\n";

    const auto emitSingleHeader = parseOnOffOption(emitDslSingleHeaderValue);
    if (!emitSingleHeader.has_value())
    {
        errorOut = UGLC::CodeGen::formatUnlocatedDiagnostic("Invalid value for --emit-dsl-single-header: \"" + emitDslSingleHeaderValue + "\". Expected on/off.");
        return std::nullopt;
    }
    cmd.emitDslSingleHeader = *emitSingleHeader;

    if (cmd.sourcePath.empty())
    {
        errorOut = UGLC::CodeGen::formatUnlocatedDiagnostic("Missing required option --source/-s.");
        return std::nullopt;
    }
    if (cmd.outputDir.empty())
    {
        errorOut = UGLC::CodeGen::formatUnlocatedDiagnostic("Missing required option --output/-o.");
        return std::nullopt;
    }

    cmd.includePaths = normalizePathList(cmd.includePathsStr);
    cmd.dslSourceRoots = normalizePathList(cmd.dslSourceRootsStr);
    if (!emitMetallibSpecified)
    {
        if (!cmd.metalCompilerExecutable.empty())
        {
            cmd.emitMetallib = "on";
        }
        else if (auto detectedMetal = detectAppleMetalCompiler())
        {
            cmd.metalCompilerExecutable = std::move(*detectedMetal);
            cmd.emitMetallib = "on";
        }
    }
    return cmd;
}

static bool validateDirectoryList(const std::vector<std::filesystem::path> &paths, const char *label, std::string &errorOut)
{
    for (const auto &path : paths)
    {
        if (!fsExists(path))
        {
            errorOut = UGLC::CodeGen::formatUnlocatedDiagnostic(std::string(label) + " does not exist: " + path.string());
            return false;
        }
        if (!fsIsDirectory(path))
        {
            errorOut = UGLC::CodeGen::formatUnlocatedDiagnostic(std::string(label) + " must be a directory: " + path.string());
            return false;
        }
    }
    return true;
}

static bool validateInputPaths(const CompilerCommandLine &cmd, std::string &errorOut)
{
    if (!fsExists(cmd.sourcePath))
    {
        errorOut = UGLC::CodeGen::formatUnlocatedDiagnostic("Source file does not exist: " + cmd.sourcePath);
        return false;
    }
    if (!fsIsRegularFile(cmd.sourcePath))
    {
        errorOut = UGLC::CodeGen::formatUnlocatedDiagnostic("Source path must be a file: " + cmd.sourcePath);
        return false;
    }
    if (!validateDirectoryList(cmd.includePaths, "Include path", errorOut) ||
        !validateDirectoryList(cmd.dslSourceRoots, "DSL source root", errorOut))
    {
        return false;
    }
    for (const auto &includePath : cmd.includePaths)
    {
        llvm::outs() << "UGLC: found include path: " << includePath.string() << '\n';
    }
    for (const auto &rootPath : cmd.dslSourceRoots)
    {
        llvm::outs() << "UGLC: found DSL source root: " << rootPath.string() << '\n';
    }
    llvm::outs() << "UGLC: MSL PixelLocal implementation: framebuffer_fetch\n";
    llvm::outs() << "UGLC: found output path: " << cmd.outputDir << '\n';
    return UGLC::App::ensureOutputDirectory(cmd.outputDir);
}

static std::optional<TranslationUnitDiscovery> runDiscoveryPass(const CompilerCommandLine &cmd, std::string &errorOut)
{
    UGLC::CodeGen::SingleHeaderGenerator discoverPass;
    if (!discoverPass.init(cmd.sourcePath, cmd.includePaths, cmd.dslSourceRoots, errorOut) ||
        !discoverPass.create({}, errorOut))
    {
        return std::nullopt;
    }
    std::error_code canonicalEc;
    const std::filesystem::path canonicalSourcePath = std::filesystem::weakly_canonical(cmd.sourcePath, canonicalEc);
    const std::string resolvedSource = canonicalEc ? std::filesystem::path(cmd.sourcePath).lexically_normal().string() : canonicalSourcePath.string();
    llvm::outs() << "found translation unit: " << resolvedSource << '\n';
    return TranslationUnitDiscovery{discoverPass.getResult(), resolvedSource};
}

static std::optional<CompilerEnvironment> resolveCompilerArguments(const CompilerCommandLine &cmd, const char *argv0, std::string &errorOut)
{
    CompilerEnvironment env;
    if (cmd.resourceDirOverride.has_value())
    {
        env.clangResourceDir = *cmd.resourceDirOverride;
    }
    else
    {
        auto resolved = resolveClangResourceDir(argv0, errorOut);
        if (!resolved.has_value())
        {
            return std::nullopt;
        }
        env.clangResourceDir = std::move(*resolved);
    }
    if (!fsExists(env.clangResourceDir) || !fsIsDirectory(env.clangResourceDir))
    {
        errorOut = UGLC::CodeGen::formatUnlocatedDiagnostic("Clang resource directory does not exist or is not a directory: " + env.clangResourceDir);
        return std::nullopt;
    }

    env.appleSdkRoot = cmd.sdkRootOverride.has_value() ? cmd.sdkRootOverride : detectAppleSdkRoot();
    if (env.appleSdkRoot.has_value() && (!fsExists(*env.appleSdkRoot) || !fsIsDirectory(*env.appleSdkRoot)))
    {
        errorOut = UGLC::CodeGen::formatUnlocatedDiagnostic("SDK root does not exist or is not a directory: " + *env.appleSdkRoot);
        return std::nullopt;
    }

    env.targetTriple = cmd.targetTripleOverride.has_value() ? *cmd.targetTripleOverride : llvm::sys::getDefaultTargetTriple();
    if (env.targetTriple.empty())
    {
        errorOut = UGLC::CodeGen::formatUnlocatedDiagnostic("Unable to determine a target triple automatically. Pass --target explicitly.");
        return std::nullopt;
    }

    env.commonArgs = {
        "-std=c++20",
        "-Werror=unknown-attributes",
        "-D__STDC_CONSTANT_MACROS",
        "-D__STDC_FORMAT_MACROS",
        "-D__STDC_LIMIT_MACROS",
        ("-resource-dir=" + env.clangResourceDir),
        "-target",
        env.targetTriple,
    };
#if defined(__APPLE__)
    if (env.appleSdkRoot.has_value())
    {
        env.commonArgs.emplace_back("-isysroot");
        env.commonArgs.emplace_back(*env.appleSdkRoot);
    }
    env.commonArgs.emplace_back("-stdlib=libc++");
#elif defined(_WIN32)
    // UGLC embeds a pinned Clang frontend (LLVM 20.x) that parses -std=c++20 DSL headers
    // against whichever Visual Studio / MSVC STL toolset is installed on the host.
    env.commonArgs.emplace_back("-D_ALLOW_COMPILER_AND_STL_VERSION_MISMATCH");
#endif
    return env;
}

static std::optional<UGLC::CodeGen::ShaderSourcePipelineOptions> makeShaderSourcePipelineOptions(const CompilerCommandLine &cmd, std::string &errorOut)
{
    UGLC::CodeGen::ShaderSourcePipelineOptions options;
    if (cmd.emitMetallib != "on" && cmd.emitMetallib != "off")
    {
        errorOut = UGLC::CodeGen::formatUnlocatedDiagnostic("--emit-metallib must be on or off.");
        return std::nullopt;
    }
    options.metalCompiler.enabled = cmd.emitMetallib == "on" && !cmd.argumentContractsOnly;
    options.metalCompiler.executable = cmd.metalCompilerExecutable;
    if (options.metalCompiler.enabled && options.metalCompiler.executable.empty())
    {
        if (auto detectedMetal = detectAppleMetalCompiler())
        {
            options.metalCompiler.executable = std::move(*detectedMetal);
        }
    }
    options.metalCompiler.target = cmd.metalCompilerTarget;
    std::string metalError;
    if (!UGLC::CodeGen::validateMetalCompilerOptions(options.metalCompiler, metalError))
    {
        errorOut = UGLC::CodeGen::formatUnlocatedDiagnostic(metalError);
        return std::nullopt;
    }
    options.optimizeSPIRV = cmd.optimizeSPIRV;
    options.frontendTimestamp = static_cast<uint64_t>(std::chrono::system_clock::to_time_t(std::chrono::system_clock::now()));
    return options;
}

static bool compileTranslationUnits(
    const CompilerCommandLine &cmd,
    clang::tooling::CommonOptionsParser &optionsParser,
    const CompilerEnvironment &env,
    const UGLC::CodeGen::ShaderSourcePipelineOptions &pipelineOptions,
    CompilerOutputs &outputs,
    std::string &errorOut)
{
    SharedResultsShaderDebugOutputSink uglirShaderDebugSink(outputs.uglirShaderDebugStore);
    UGLC::CodeGen::ShaderSourcePipelineOptions baseOptions = pipelineOptions;
    baseOptions.debugOutputSink = cmd.dumpDebugArtifacts ? &uglirShaderDebugSink : nullptr;

    const std::vector<std::string> &tuList = optionsParser.getSourcePathList();
    return runWithLargeStack([&]() -> bool {
        for (const std::string &tu : tuList)
        {
            auto tuOptions = baseOptions;
            UGLC::CodeGen::ShaderEmitter::PreparedShaderTranslationUnit preparedShaders;
            {
                clang::tooling::ClangTool shaderTool(optionsParser.getCompilations(), {tu});
                addCommonAdjusters(shaderTool, env.commonArgs, cmd.includePaths);
                LambdaFrontendActionFactory shaderFactory([&]() {
                    return std::make_unique<ShaderSemanticFrontendAction>(preparedShaders, tuOptions.frontendTimestamp, cmd.argumentContractsOnly);
                });
                if (shaderTool.run(&shaderFactory) != 0)
                {
                    errorOut = UGLC::CodeGen::formatUnlocatedDiagnostic("Failed to prepare shader translation unit \"" + tu + "\".");
                    return false;
                }
            }
            if (cmd.argumentContractsOnly)
            {
                outputs.globalStore.store("constructor-arguments.json", UGLC::CodeGen::dumpConstructorArgumentContracts(preparedShaders.argumentContracts));
                continue;
            }
            tuOptions.preparedShaders = &preparedShaders;
            if (tuOptions.debugOutputSink != nullptr &&
                !UGLC::CodeGen::ShaderEmitter::storePreparedShaderDebugOutputs(preparedShaders, *tuOptions.debugOutputSink))
            {
                return false;
            }
            clang::tooling::ClangTool tool(optionsParser.getCompilations(), {tu});
            addCommonAdjusters(tool, env.commonArgs, cmd.includePaths);
            LambdaFrontendActionFactory factory([&]() {
                return std::make_unique<BaseGeneratorFrontendAction>(outputs.globalStore, tuOptions);
            });
            if (tool.run(&factory) != 0)
            {
                errorOut = UGLC::CodeGen::formatUnlocatedDiagnostic("Failed to process translation unit \"" + tu + "\".");
                return false;
            }
        }
        return true;
    });
}

static bool writeArgumentContracts(const CompilerCommandLine &cmd, CompilerOutputs &outputs, std::string &errorOut)
{
    const auto it = outputs.globalStore.Map.find("constructor-arguments.json");
    if (it == outputs.globalStore.Map.end() ||
        !UGLC::App::writeResult(cmd.outputDir + "/constructor-arguments.json", it->second))
    {
        errorOut = UGLC::CodeGen::formatUnlocatedDiagnostic("Failed to write constructor argument contracts.");
        return false;
    }
    if (!cmd.publication->publishKeeping({"constructor-arguments.json"}, errorOut))
    {
        errorOut = UGLC::CodeGen::formatUnlocatedDiagnostic(errorOut);
        return false;
    }
    llvm::outs() << "UGLC: constructor argument contracts validated and exported.\n";
    return true;
}

static bool writeShaderCompilationArtifacts(
    const CompilerCommandLine &cmd,
    const CompilerEnvironment &env,
    CompilerOutputs &outputs,
    const UGLC::CodeGen::ShaderSourcePipelineOptions &pipelineOptions,
    nlohmann::json &artifacts,
    std::vector<std::filesystem::path> &writtenPaths,
    bool previousWritesSucceeded,
    int argc, const char **argv,
    std::string &errorOut)
{
    bool writeSucceeded = previousWritesSucceeded;
    std::vector<std::string> sortedDebugKeys;
    sortedDebugKeys.reserve(outputs.uglirShaderDebugStore.Map.size());
    for (const auto &[relativePath, _] : outputs.uglirShaderDebugStore.Map)
    {
        sortedDebugKeys.push_back(relativePath);
    }
    std::sort(sortedDebugKeys.begin(), sortedDebugKeys.end());
    for (const std::string &relativePath : sortedDebugKeys)
    {
        const auto debugIt = outputs.uglirShaderDebugStore.Map.find(relativePath);
        if (debugIt == outputs.uglirShaderDebugStore.Map.end())
        {
            writeSucceeded = false;
            continue;
        }
        writeSucceeded = UGLC::App::writeResult(
            std::filesystem::path(cmd.outputDir) / relativePath,
            debugIt->second) && writeSucceeded;
        artifacts.push_back(relativePath);
        writtenPaths.emplace_back(relativePath);
    }
    const nlohmann::json compilation = {
        {"schemaVersion", 1}, {"pipeline", "UGLIR"},
        {"defaultPipeline", "UGLIR"}, {"fallbackUsed", false},
        {"source", cmd.sourcePath},
        {"clangVersion", clang::getClangFullVersion()}, {"spirvToolsVersion", spvSoftwareVersionDetailsString()},
        {"targetTriple", env.targetTriple}, {"spirvTargetEnvironment", "vulkan1.2"},
        {"spirvOptimization", pipelineOptions.optimizeSPIRV ? "runtime" : "disabled"},
        {"embeddedMetallib", pipelineOptions.metalCompiler.enabled},
        {"metalCompiler", pipelineOptions.metalCompiler.executable},
        {"metalTarget", pipelineOptions.metalCompiler.target},
        {"arguments", std::vector<std::string>(argv + 1, argv + argc)},
        {"artifacts", artifacts},
    };
    writeSucceeded = UGLC::App::writeResult(std::filesystem::path(cmd.outputDir) / "shader-compilation.json", compilation.dump(2) + "\n") && writeSucceeded;
    writtenPaths.emplace_back("shader-compilation.json");
    if (writeSucceeded)
    {
        if (!cmd.publication->publishKeeping(writtenPaths, errorOut))
        {
            errorOut = UGLC::CodeGen::formatUnlocatedDiagnostic(errorOut);
            return false;
        }
    }
    return writeSucceeded;
}

static bool writeGeneratedOutputs(
    const CompilerCommandLine &cmd,
    const TranslationUnitDiscovery &discovery,
    const CompilerEnvironment &env,
    CompilerOutputs &outputs,
    const UGLC::CodeGen::ShaderSourcePipelineOptions &pipelineOptions,
    int argc, const char **argv,
    std::string &errorOut)
{
    UGLC::CodeGen::SingleHeaderGenerator generator;
    if (!generator.init(cmd.sourcePath, cmd.includePaths, cmd.dslSourceRoots, errorOut) ||
        !generator.create(outputs.globalStore.Map, errorOut))
    {
        return false;
    }
    bool writeSucceeded = true;
    nlohmann::json artifacts = nlohmann::json::array();
    std::vector<std::filesystem::path> writtenPaths;

    if (cmd.emitDslSingleHeader)
    {
        writeSucceeded = UGLC::App::writeResult(cmd.outputDir + "/dsl_single_header.hpp", discovery.dslSingleHeader) && writeSucceeded;
        writtenPaths.emplace_back("dsl_single_header.hpp");
    }
    {
        std::string finalHeader;
        finalHeader += "#pragma once\n";
        finalHeader += "// clang-format off\n";
        finalHeader += "#include <cstdint>\n";
        finalHeader += "#include <GVMRHI/GVMRHI.hpp>\n";
        finalHeader += "#include <GVMRHI/GVMVersion.hpp>\n";
#ifndef UGLC_ABI_VERSION
#define UGLC_ABI_VERSION 1
#endif
        finalHeader += "static_assert(GVM_UGLC_ABI_VERSION == " + std::to_string(UGLC_ABI_VERSION) +
            ", \"Generated UGL headers do not match the installed GVM runtime ABI version.\");\n";
        finalHeader += "#include <EASTL/array.h>\n";
        finalHeader += "#include <GVMCore/Private/GVMCore.Private.hpp>\n";
        finalHeader += "#include <GVMCore/GVMCore.Public.hpp>\n";
        finalHeader += "#include \"exports.hpp\"\n";
        finalHeader += "using namespace GVM::Core::Math;\n";
        finalHeader += UGLC::CodeGen::MakeGeneratedShaderArtifactSupport();
        finalHeader += MakeHostShaderOnlyStubs();
        finalHeader += "inline const eastl::string __UGL__Global__MSLHeader = " + UGLC::CodeGen::FormatShaderTextExpression(UGLC::CodeGen::MSL::MakeMSLPreludeSource()) + ";\n";
        finalHeader += generator.getResult();
        writeSucceeded = UGLC::App::writeResult(cmd.outputDir + "/generate_result.hpp", finalHeader) && writeSucceeded;
        artifacts.push_back("generate_result.hpp");
        writtenPaths.emplace_back("generate_result.hpp");
    }
    {
        std::string finalHeader;
        finalHeader += "#ifndef UGL_EXPORT_HPP\n";
        finalHeader += "#define UGL_EXPORT_HPP\n";
        finalHeader += generator.getExportResult();
        finalHeader += "\n#endif\n";
        writeSucceeded = UGLC::App::writeResult(cmd.outputDir + "/exports.hpp", finalHeader) && writeSucceeded;
        artifacts.push_back("exports.hpp");
        writtenPaths.emplace_back("exports.hpp");
    }
    return writeShaderCompilationArtifacts(cmd, env, outputs, pipelineOptions, artifacts, writtenPaths, writeSucceeded, argc, argv, errorOut);
}

int main(int argc, const char **argv)
{
    std::string error;
    bool printedHelp = false;
    std::optional<CompilerCommandLine> parsedCommandLine = parseCommandLine(argc, argv, printedHelp, error);
    if (printedHelp)
    {
        return 0;
    }
    if (!parsedCommandLine.has_value())
    {
        if (!error.empty())
        {
            llvm::errs() << error << '\n';
        }
        return 1;
    }

    llvm::outs() << "====================UGLC executes started=====================================\n";

    CompilerCommandLine &cmd = *parsedCommandLine;
    if (!validateInputPaths(cmd, error))
    {
        if (!error.empty())
        {
            llvm::errs() << error << '\n';
        }
        return 1;
    }

    const auto env = resolveCompilerArguments(cmd, argv[0], error);
    if (!env.has_value())
    {
        llvm::errs() << error << '\n';
        return 1;
    }
    const auto pipelineOptions = makeShaderSourcePipelineOptions(cmd, error);
    if (!pipelineOptions.has_value())
    {
        llvm::errs() << error << '\n';
        return 1;
    }

    cmd.publication = ArtifactPublication::create(cmd.outputDir, error);
    if (!cmd.publication)
    {
        llvm::errs() << UGLC::CodeGen::formatUnlocatedDiagnostic(error) << '\n';
        return 1;
    }

    const auto discovery = runDiscoveryPass(cmd, error);
    if (!discovery.has_value())
    {
        if (!error.empty())
        {
            llvm::errs() << error << '\n';
        }
        return 1;
    }

    std::vector<std::string> inputFiles = {discovery->canonicalSourcePath};
    std::vector<const char *> newArgv = {"", inputFiles.front().c_str(), "--"};
    int newArgc = static_cast<int>(newArgv.size());
    llvm::cl::OptionCategory category("UGLC options");
    auto expectedParser = clang::tooling::CommonOptionsParser::create(newArgc, newArgv.data(), category);
    if (!expectedParser)
    {
        llvm::errs() << expectedParser.takeError();
        return 1;
    }
    clang::tooling::CommonOptionsParser &optionsParser = expectedParser.get();

    CompilerOutputs outputs;
    if (!compileTranslationUnits(cmd, optionsParser, *env, *pipelineOptions, outputs, error))
    {
        if (!error.empty())
        {
            llvm::errs() << error << '\n';
        }
        return 1;
    }
    if (cmd.argumentContractsOnly)
    {
        if (!writeArgumentContracts(cmd, outputs, error))
        {
            llvm::errs() << error << '\n';
            return 1;
        }
        return 0;
    }

    const bool writeSucceeded = writeGeneratedOutputs(cmd, *discovery, *env, outputs, *pipelineOptions, argc, argv, error);
    if (!writeSucceeded && !error.empty())
    {
        llvm::errs() << error << '\n';
    }
    llvm::outs() << "====================UGLC executes ended=====================================\n";
    return writeSucceeded ? 0 : 1;
}
