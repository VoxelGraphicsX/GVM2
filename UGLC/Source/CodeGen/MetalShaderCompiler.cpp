#include "MetalShaderCompiler.hpp"

#include <llvm/Support/FileSystem.h>
#include <llvm/Support/Program.h>

#include <filesystem>
#include <fstream>
#include <optional>

namespace UGLC::CodeGen
{
    namespace
    {
        /** Owns one compiler invocation's temporary directory; removes all intermediates on scope exit. */
        class MetalCompilationDirectory
        {
        public:
            /** Creates a unique temporary directory or reports an error string. */
            bool init(std::string &errorOut)
            {
                llvm::SmallString<256> directory;
                if (const auto error = llvm::sys::fs::createUniqueDirectory("uglc-metal", directory))
                {
                    errorOut = "Cannot create Metal compilation directory: " + error.message();
                    return false;
                }
                path = directory.str().str();
                return true;
            }

            /** Removes all intermediate source, AIR and diagnostic files. */
            ~MetalCompilationDirectory()
            {
                if (!path.empty())
                {
                    std::error_code ignored;
                    std::filesystem::remove_all(path, ignored);
                }
            }

            std::filesystem::path path;
        };

        /** Executes the Apple compiler without a shell, with a timeout and bounded reported diagnostics. */
        bool executeMetalCompiler(const MetalCompilerOptions &options,
                                  const std::vector<std::string> &arguments,
                                  const std::filesystem::path &diagnostics,
                                  std::string &errorOut)
        {
            std::vector<llvm::StringRef> command;
            command.emplace_back(options.executable);
            for (const auto &argument : arguments)
            {
                command.emplace_back(argument);
            }
            auto readBoundedLog = [](const std::filesystem::path &logPath) -> std::string
            {
                std::ifstream stream(logPath, std::ios::binary);
                if (!stream)
                {
                    return {};
                }
                std::string text(32 * 1024, '\0');
                stream.read(text.data(), static_cast<std::streamsize>(text.size()));
                text.resize(static_cast<size_t>(stream.gcount()));
                return text;
            };
            const std::filesystem::path stdoutFile = std::filesystem::path(diagnostics.string() + ".stdout");
            const std::filesystem::path stderrFile = std::filesystem::path(diagnostics.string() + ".stderr");
            const std::string stdoutPath = stdoutFile.string();
            const std::string stderrPath = stderrFile.string();
            const std::optional<llvm::StringRef> redirects[] = {llvm::StringRef(""), llvm::StringRef(stdoutPath), llvm::StringRef(stderrPath)};
            std::string error;
            const int status = llvm::sys::ExecuteAndWait(options.executable, command, std::nullopt, redirects, 120, 0, &error);
            if (status != 0)
            {
                std::string message = readBoundedLog(stderrFile);
                const std::string stdoutMessage = readBoundedLog(stdoutFile);
                if (!stdoutMessage.empty())
                {
                    if (!message.empty())
                    {
                        message += "\n";
                    }
                    message += stdoutMessage;
                }
                errorOut = "Metal compilation failed (" + std::to_string(status) + ", target " + options.target + "): " + error + "\n" + message;
                return false;
            }
            return true;
        }
    }

    bool validateMetalCompilerOptions(const MetalCompilerOptions &options, std::string &errorOut)
    {
        if (!options.enabled)
        {
            return true;
        }
        if (options.executable.empty() || !llvm::sys::fs::can_execute(options.executable))
        {
            errorOut = "Embedded metallib requires Apple's Metal compiler. Set --metal-compiler to its executable or explicitly use --emit-metallib off for source-only tooling.";
            return false;
        }
        if (options.target.empty())
        {
            errorOut = "Embedded metallib requires an explicit --metal-target.";
            return false;
        }
        return true;
    }

    std::optional<std::vector<uint8_t>> compileMetalLibrary(
        const std::string &source,
        const MetalCompilerOptions &options,
        std::string &errorOut)
    {
        if (!validateMetalCompilerOptions(options, errorOut))
        {
            return std::nullopt;
        }
        MetalCompilationDirectory directory;
        if (!directory.init(errorOut))
        {
            return std::nullopt;
        }
        const auto input = directory.path / "shader.metal";
        const auto air = directory.path / "shader.air";
        const auto library = directory.path / "shader.metallib";
        {
            std::ofstream stream(input, std::ios::binary);
            stream.write(source.data(), static_cast<std::streamsize>(source.size()));
            stream.close();
            if (!stream)
            {
                errorOut = "Cannot write MSL compiler input.";
                return std::nullopt;
            }
        }
        if (!executeMetalCompiler(options, {"-target", options.target, "-std=metal3.2", "-ffast-math", "-c", input.string(), "-o", air.string()}, directory.path / "compile.log", errorOut))
        {
            return std::nullopt;
        }
        if (!executeMetalCompiler(options, {"-target", options.target, air.string(), "-o", library.string()}, directory.path / "link.log", errorOut))
        {
            return std::nullopt;
        }
        std::ifstream stream(library, std::ios::binary | std::ios::ate);
        const auto size = stream.tellg();
        if (size < 4 || size > 64 * 1024 * 1024)
        {
            errorOut = "Metal compiler produced an empty or oversized library.";
            return std::nullopt;
        }
        std::vector<uint8_t> bytes(static_cast<size_t>(size));
        stream.seekg(0);
        stream.read(reinterpret_cast<char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        if (!stream || bytes[0] != 'M' || bytes[1] != 'T' || bytes[2] != 'L' || bytes[3] != 'B')
        {
            errorOut = "Metal compiler did not produce a valid metallib container.";
            return std::nullopt;
        }
        return bytes;
    }
}
