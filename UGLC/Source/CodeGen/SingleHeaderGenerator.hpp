#pragma once

#include "Diagnostics.hpp"
#include "UGLC.Constants.hpp"
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <regex>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace UGLC::CodeGen
{
    /** Combines multiple DSL source files into a single header by recursively inlining configured local includes. */
    class SingleHeaderGenerator
    {
    private:
        /** Pushes and pops the active include path on scope exit for include-chain diagnostics. */
        struct IncludeStackScope
        {
            std::vector<std::filesystem::path> &stack;

            IncludeStackScope(std::vector<std::filesystem::path> &includeStack, const std::filesystem::path &currentPath)
                : stack(includeStack)
            {
                stack.push_back(currentPath);
            }

            ~IncludeStackScope()
            {
                stack.pop_back();
            }
        };

        std::filesystem::path mSourceFolderPath;
        std::filesystem::path mSourceFilePath;
        std::string mResult;
        std::vector<std::string> mExternalIncludeStmts;
        std::vector<std::filesystem::path> mIncludePaths;
        std::vector<std::filesystem::path> mDslSourceRoots;
        std::unordered_map<std::string, std::string> mCacheddFiles;
        std::unordered_set<std::string> mLoadedFiles;
        bool mIsInExportFile = false;
        std::string mExportFileContent;
        std::vector<std::filesystem::path> mIncludeStack;

        /** Per-file lexical scanning state so unclosed literals/comments never leak across included files. */
        struct FileScanState
        {
            bool isInRawString = false;
            std::string rawStringClosingMarker;
            bool isInBlockComment = false;
        };

        static bool isIdentifierChar(char ch) noexcept
        {
            const unsigned char uch = static_cast<unsigned char>(ch);
            return std::isalnum(uch) != 0 || ch == '_';
        }

        static std::filesystem::path getPerfectPath(const std::filesystem::path &path)
        {
            std::error_code ec;
            auto canonical = std::filesystem::weakly_canonical(path, ec);
            return ec ? path.lexically_normal() : canonical;
        }

        static std::string getPerfectPathKey(const std::filesystem::path &path)
        {
            return getPerfectPath(path).string();
        }

        static bool isPathInsideRoot(const std::filesystem::path &candidatePath, const std::filesystem::path &rootPath)
        {
            const auto canonicalCandidate = getPerfectPath(candidatePath).lexically_normal();
            const auto canonicalRoot = getPerfectPath(rootPath).lexically_normal();
            auto [candidateIt, rootIt] = std::mismatch(
                canonicalCandidate.begin(), canonicalCandidate.end(),
                canonicalRoot.begin(), canonicalRoot.end());
            return rootIt == canonicalRoot.end();
        }

        [[nodiscard]] bool shouldInlineResolvedInclude(const std::filesystem::path &resolvedPath) const
        {
            return std::any_of(mDslSourceRoots.begin(), mDslSourceRoots.end(),
                               [&](const std::filesystem::path &rootPath) { return isPathInsideRoot(resolvedPath, rootPath); });
        }

        void appendPreservedInclude(std::stringstream &fileContentStream, const std::string &includeLine)
        {
            if (std::find(mExternalIncludeStmts.begin(), mExternalIncludeStmts.end(), includeLine) == mExternalIncludeStmts.end())
            {
                mExternalIncludeStmts.push_back(includeLine);
                fileContentStream << includeLine << "\n";
            }
            else
            {
                fileContentStream << "\n";
            }
        }

        [[nodiscard]] std::string buildIncludeChainMessage(const std::filesystem::path &includingFile,
                                                           const std::filesystem::path &requestedInclude,
                                                           unsigned lineNumber) const
        {
            std::vector<std::string> chain;
            chain.reserve(mIncludeStack.size() + 2);
            for (const auto &entry : mIncludeStack)
            {
                chain.emplace_back(getPerfectPath(entry).string());
            }
            const std::string includingFilePath = getPerfectPath(includingFile).string();
            if (chain.empty() || chain.back() != includingFilePath)
            {
                chain.emplace_back(includingFilePath);
            }
            chain.emplace_back(requestedInclude.string());

            std::stringstream chainStream;
            for (size_t i = 0; i < chain.size(); ++i)
            {
                if (i > 0)
                {
                    chainStream << " -> ";
                }
                chainStream << chain[i];
            }
            return "\n" + formatClangStyleDiagnostic(includingFilePath, lineNumber, 1, "Include chain: " + chainStream.str(), "note");
        }

        /** Scans a source line left-to-right, tracking raw strings, string/char literals, and C/C++ comments. */
        static std::string scanLineOutsideRawStringsAndComments(const std::string &line, FileScanState &state)
        {
            std::string sanitizedLine;
            sanitizedLine.reserve(line.size());
            size_t index = 0;
            while (index < line.size())
            {
                if (state.isInRawString)
                {
                    const size_t closePos = line.find(state.rawStringClosingMarker, index);
                    if (closePos == std::string::npos)
                    {
                        break;
                    }
                    index = closePos + state.rawStringClosingMarker.size();
                    state.isInRawString = false;
                    state.rawStringClosingMarker.clear();
                    continue;
                }
                const char currentChar = line[index];
                const char nextChar = index + 1 < line.size() ? line[index + 1] : '\0';
                if (state.isInBlockComment)
                {
                    if (currentChar == '*' && nextChar == '/')
                    {
                        state.isInBlockComment = false;
                        index += 2;
                        continue;
                    }
                    ++index;
                    continue;
                }
                if (currentChar == '/' && nextChar == '/')
                {
                    break;
                }
                if (currentChar == '/' && nextChar == '*')
                {
                    state.isInBlockComment = true;
                    index += 2;
                    continue;
                }
                if (currentChar == 'R' && nextChar == '"')
                {
                    const bool precededByIdent = index > 0 && isIdentifierChar(line[index - 1]);
                    const bool singleCharPrefix = index >= 1 &&
                        (line[index - 1] == 'u' || line[index - 1] == 'U' || line[index - 1] == 'L') &&
                        (index == 1 || !isIdentifierChar(line[index - 2]));
                    const bool utf8Prefix = index >= 2 && line[index - 2] == 'u' && line[index - 1] == '8' &&
                        (index == 2 || !isIdentifierChar(line[index - 3]));
                    if (!precededByIdent || singleCharPrefix || utf8Prefix)
                    {
                        const size_t delimStart = index + 2;
                        const size_t openParen = line.find('(', delimStart);
                        if (openParen != std::string::npos && (openParen - delimStart) <= 16u)
                        {
                            bool validDelim = true;
                            for (size_t d = delimStart; d < openParen; ++d)
                            {
                                const unsigned char ch = static_cast<unsigned char>(line[d]);
                                if (ch == '\\' || ch == '(' || ch == ')' || std::isspace(ch) != 0)
                                {
                                    validDelim = false;
                                    break;
                                }
                            }
                            if (validDelim)
                            {
                                state.isInRawString = true;
                                state.rawStringClosingMarker = ")" + line.substr(delimStart, openParen - delimStart) + "\"";
                                index = openParen + 1;
                                continue;
                            }
                        }
                    }
                }
                if ((currentChar == '"' || currentChar == '\'') && sanitizedLine.find("#include") == std::string::npos)
                {
                    const char quote = currentChar;
                    ++index;
                    while (index < line.size())
                    {
                        if (line[index] == '\\' && index + 1 < line.size())
                        {
                            index += 2;
                            continue;
                        }
                        if (line[index] == quote)
                        {
                            ++index;
                            break;
                        }
                        ++index;
                    }
                    continue;
                }
                sanitizedLine.push_back(currentChar);
                ++index;
            }
            return sanitizedLine;
        }

        bool checkIncludeFileExists(const std::filesystem::path &path,
                                    const std::filesystem::path &thisFilePath,
                                    std::filesystem::path &perfectIncludeFilePath,
                                    std::string &errorOut)
        {
            bool exists = false;
            std::filesystem::path existingPath;
            auto tempIncludePaths = mIncludePaths;
            tempIncludePaths.push_back(thisFilePath.parent_path());

            for (const auto &includePath : tempIncludePaths)
            {
                const auto tempPath = includePath / path;
                std::error_code existsError;
                if (std::filesystem::exists(tempPath, existsError) && !existsError)
                {
                    const auto resolvedPath = getPerfectPath(tempPath);
                    if (exists && existingPath != resolvedPath)
                    {
                        errorOut = formatUnlocatedDiagnostic("Multiple include paths found for: " + path.string());
                        return false;
                    }
                    exists = true;
                    perfectIncludeFilePath = resolvedPath;
                    existingPath = perfectIncludeFilePath;
                }
            }
            return exists;
        }

        bool readFileByLines(const std::filesystem::path &path, std::stringstream &sourceStream, std::string &errorOut)
        {
            if (const auto it = mCacheddFiles.find(getPerfectPathKey(path)); it != mCacheddFiles.end() && !it->second.empty())
            {
                sourceStream.str(it->second);
                return true;
            }
            std::ifstream fileStream(path);
            if (!fileStream.is_open())
            {
                errorOut = formatUnlocatedDiagnostic("Unable to read file: " + path.string());
                return false;
            }
            sourceStream << fileStream.rdbuf();
            return true;
        }

        bool processFileByLines(const std::filesystem::path &path, std::string &output, std::string &errorOut)
        {
            IncludeStackScope includeStackScope(mIncludeStack, path);
            const std::string pathKey = getPerfectPathKey(path);
            if (!mLoadedFiles.emplace(pathKey).second)
            {
                output.clear();
                return true;
            }

            std::stringstream fileStream;
            if (!readFileByLines(path, fileStream, errorOut))
            {
                return false;
            }
            std::stringstream fileContentStream;
            std::string line;
            static const std::regex includePattern(R"(#include\s*(["<])([^"">]+)[">])");
            size_t lineNumber = 0;
            FileScanState scanState;

            while (std::getline(fileStream, line))
            {
                ++lineNumber;
                const std::string directiveScanLine = scanLineOutsideRawStringsAndComments(line, scanState);
                const size_t directiveFirst = directiveScanLine.find_first_not_of(" \t");
                const std::string_view trimmedDirective = directiveFirst == std::string::npos
                    ? std::string_view{} : std::string_view(directiveScanLine).substr(directiveFirst);
                if (!mIsInExportFile && trimmedDirective.starts_with("#if") &&
                    trimmedDirective.find(mUGLExportFileMacro) != std::string_view::npos)
                {
                    mIsInExportFile = true;
                }
                else if (mIsInExportFile && trimmedDirective.starts_with("#endif") &&
                         line.find(mUGLExportFileMacro) != std::string::npos)
                {
                    mIsInExportFile = false;
                }
                else if (mIsInExportFile)
                {
                    mExportFileContent += line + "\n";
                }

                std::smatch match;
                if (!directiveScanLine.empty() && std::regex_search(directiveScanLine, match, includePattern))
                {
                    const bool isQuotedInclude = match[1].str() == "\"";
                    const std::filesystem::path includeFilePath = match[2].str();
                    if (!isQuotedInclude)
                    {
                        appendPreservedInclude(fileContentStream, line);
                        continue;
                    }
                    std::filesystem::path perfectIncludePath;
                    if (!checkIncludeFileExists(includeFilePath, path, perfectIncludePath, errorOut))
                    {
                        if (errorOut.empty())
                        {
                            errorOut = formatClangStyleDiagnostic(path.string(),
                                                                  static_cast<unsigned>(lineNumber),
                                                                  1,
                                                                  "Unable to resolve local include \"" + includeFilePath.string()
                                                                      + "\". Add the containing directory to -I or fix the include path.")
                                     + buildIncludeChainMessage(path, includeFilePath, static_cast<unsigned>(lineNumber));
                        }
                        return false;
                    }
                    if (!shouldInlineResolvedInclude(perfectIncludePath))
                    {
                        appendPreservedInclude(fileContentStream, line);
                        continue;
                    }
                    std::string includeContent;
                    if (!mLoadedFiles.contains(getPerfectPathKey(perfectIncludePath)))
                    {
                        if (!processFileByLines(perfectIncludePath, includeContent, errorOut))
                        {
                            return false;
                        }
                    }
                    fileContentStream << includeContent << "\n";
                }
                else
                {
                    fileContentStream << line << "\n";
                }
            }
            output = fileContentStream.str();
            return true;
        }

    public:
        /** Initializes the generator with the source file, include directories, and inlinable DSL roots. */
        bool init(const std::filesystem::path &sourcePath,
                  const std::vector<std::filesystem::path> &includePaths,
                  const std::vector<std::filesystem::path> &dslSourceRoots,
                  std::string &errorOut)
        {
            mSourceFilePath = getPerfectPath(sourcePath);
            if (!mSourceFilePath.has_parent_path())
            {
                errorOut = formatUnlocatedDiagnostic("The source path must be a file in a directory.");
                return false;
            }
            mSourceFolderPath = mSourceFilePath.parent_path();

            mIncludePaths.clear();
            for (const auto &p : includePaths)
            {
                mIncludePaths.push_back(getPerfectPath(p));
            }
            mIncludePaths.push_back(mSourceFolderPath);

            mDslSourceRoots.clear();
            mDslSourceRoots.push_back(mSourceFolderPath);
            for (const auto &rootPath : dslSourceRoots)
            {
                mDslSourceRoots.push_back(getPerfectPath(rootPath));
            }
            std::sort(mDslSourceRoots.begin(), mDslSourceRoots.end());
            mDslSourceRoots.erase(std::unique(mDslSourceRoots.begin(), mDslSourceRoots.end()), mDslSourceRoots.end());
            return true;
        }

        /** Flattens the translation unit using any rewritten buffers in loadedFiles. */
        bool create(const std::unordered_map<std::string, std::string> &loadedFiles, std::string &errorOut)
        {
            mResult.clear();
            mExternalIncludeStmts.clear();
            mCacheddFiles.clear();
            mLoadedFiles.clear();
            mIsInExportFile = false;
            mExportFileContent.clear();
            mIncludeStack.clear();
            for (const auto &[filepath, content] : loadedFiles)
            {
                mCacheddFiles.emplace(getPerfectPathKey(filepath), content);
            }
            return processFileByLines(mSourceFilePath, mResult, errorOut);
        }

        [[nodiscard]] std::string getResult() const
        {
            return mResult;
        }

        [[nodiscard]] std::string getExportResult() const
        {
            return mExportFileContent;
        }
    };
} // namespace UGLC::CodeGen
