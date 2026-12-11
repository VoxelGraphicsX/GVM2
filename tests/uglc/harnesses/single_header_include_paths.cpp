#include <CodeGen/SingleHeaderGenerator.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;

/** Creates a reparse-point include alias, falling back to an unprivileged NTFS directory junction on Windows. */
static std::string createReparseIncludeAlias(const fs::path &entry,
                                             const fs::path &shared,
                                             const fs::path &canonicalDependency)
{
    const auto symlink = entry / "alias.hpp";
    std::error_code removeError;
    fs::remove(symlink, removeError);
    std::error_code symlinkError;
    fs::create_symlink(canonicalDependency, symlink, symlinkError);
    if (!symlinkError)
    {
        return "alias.hpp";
    }
#if defined(_WIN32)
    const auto junctionDir = entry / "linked_shared";
    fs::remove_all(junctionDir, removeError);
    const std::string mklinkCommand =
        "\"mklink /J \"" + junctionDir.string() + "\" \"" + shared.string() + "\" >nul 2>&1\"";
    if (std::system(mklinkCommand.c_str()) == 0 && fs::exists(junctionDir / "dep.hpp"))
    {
        return "linked_shared/dep.hpp";
    }
#endif
    throw std::runtime_error("Failed to create symbolic link alias: " + symlinkError.message());
}

/** Writes one include-resolution fixture, reporting any filesystem failure. */
static void writeSource(const fs::path &path, const std::string &content)
{
    std::ofstream stream(path);
    stream.exceptions(std::ios::failbit | std::ios::badbit);
    stream << content;
}

/** Verifies that a declared DSL dependency is expanded exactly once. */
static void verifyExpandedInclude(const fs::path &source,
                                  const std::string &includes,
                                  const std::vector<fs::path> &dslRoots,
                                  const std::string &marker)
{
    writeSource(source, includes);
    UGLC::CodeGen::SingleHeaderGenerator generator;
    std::string error;
    if (!generator.init(source, {}, dslRoots, error) || !generator.create({}, error))
    {
        throw std::runtime_error("Failed to expand include " + includes + ": " + error);
    }
    const auto &result = generator.getResult();
    const auto position = result.find(marker);
    if (position == std::string::npos || result.find(marker, position + marker.size()) != std::string::npos)
    {
        throw std::runtime_error("Expected exactly one dependency definition for: " + includes);
    }
}

/** Checks canonical include identity using fixtures beside this test executable. */
int main(int argc, char **argv)
{
    if (argc != 1)
        throw std::runtime_error("This harness takes no arguments.");

    const auto root = fs::absolute(argv[0]).parent_path() / "single-header-path-fixtures";
    const auto entry = root / "entry";
    const auto shared = root / "shared";
    const auto other = root / "other";
    fs::create_directories(entry);
    fs::create_directories(shared);
    fs::create_directories(other);
    const auto source = entry / "main.hpp";
    writeSource(entry / "dep.hpp", "struct LocalDependency {};\n");
    writeSource(shared / "dep.hpp", "struct SharedDependency {};\n");

    verifyExpandedInclude(source, "#include \"dep.hpp\"\n", {}, "struct LocalDependency");
    std::cout << "plain_include_ok\n";
    verifyExpandedInclude(source, "#include \"./dep.hpp\"\n", {}, "struct LocalDependency");
    std::cout << "dot_include_ok\n";
    verifyExpandedInclude(source, "#include \"../shared/dep.hpp\"\n", {shared}, "struct SharedDependency");
    std::cout << "parent_dsl_include_ok\n";

    const std::string externalInclude = "#include \"../shared/dep.hpp\"";
    writeSource(source, externalInclude + "\n");
    UGLC::CodeGen::SingleHeaderGenerator externalGenerator;
    std::string error;
    if (!externalGenerator.init(source, {}, {}, error) || !externalGenerator.create({}, error))
    {
        throw std::runtime_error("Failed external include run: " + error);
    }
    const auto &externalResult = externalGenerator.getResult();
    if (externalResult.find(externalInclude) == std::string::npos ||
        externalResult.find("struct SharedDependency") != std::string::npos)
    {
        throw std::runtime_error("An include outside the declared DSL roots must remain external.");
    }
    std::cout << "external_include_preserved_ok\n";

    const auto canonicalDependency = fs::weakly_canonical(shared / "dep.hpp");
    verifyExpandedInclude(source, "#include \"" + canonicalDependency.generic_string() + "\"\n",
                          {shared}, "struct SharedDependency");
    std::cout << "canonical_absolute_include_ok\n";
    const auto absoluteAlias = entry / ".." / "shared" / "dep.hpp";
    verifyExpandedInclude(source, "#include \"" + absoluteAlias.generic_string() + "\"\n",
                          {shared}, "struct SharedDependency");
    std::cout << "absolute_alias_include_ok\n";

    const std::string aliasInclude = createReparseIncludeAlias(entry, shared, canonicalDependency);
    verifyExpandedInclude(source, "#include \"" + aliasInclude + "\"\n", {shared}, "struct SharedDependency");
    std::cout << "symlink_include_ok\n";
    verifyExpandedInclude(source,
                          "#include \"../shared/dep.hpp\"\n#include \"" + aliasInclude + "\"\n",
                          {shared}, "struct SharedDependency");
    std::cout << "duplicate_alias_expanded_once_ok\n";

    writeSource(shared / "collision.hpp", "struct FirstCandidate {};\n");
    writeSource(other / "collision.hpp", "struct SecondCandidate {};\n");
    writeSource(source, "#include \"collision.hpp\"\n");
    UGLC::CodeGen::SingleHeaderGenerator ambiguousGenerator;
    if (!ambiguousGenerator.init(source, {shared, other}, {shared, other}, error))
    {
        throw std::runtime_error("Failed to initialize ambiguous generator: " + error);
    }
    error.clear();
    const bool created = ambiguousGenerator.create({}, error);
    if (created || error.find("Multiple include paths found for: collision.hpp") == std::string::npos)
    {
        throw std::runtime_error("Distinct files with the same include name must remain ambiguous. Got: " + error);
    }
    std::cout << "distinct_files_rejected_ok\n";
    return 0;
}
