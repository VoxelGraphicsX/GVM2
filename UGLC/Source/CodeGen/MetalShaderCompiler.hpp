#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace UGLC::CodeGen
{
    /** Configures offline Metal compilation independently of the host or runtime backend. */
    struct MetalCompilerOptions
    {
        bool enabled = false;
        std::string executable;
        std::string target;
    };

    /** Rejects unavailable tools or missing target information when binary emission is requested. */
    bool validateMetalCompilerOptions(const MetalCompilerOptions &options, std::string &errorOut);

    /** Compiles complete MSL into a metallib, removing intermediate files on success or failure. */
    std::optional<std::vector<uint8_t>> compileMetalLibrary(
        const std::string &source,
        const MetalCompilerOptions &options,
        std::string &errorOut);
}
