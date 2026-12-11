#pragma once

#include <clang/AST/ASTContext.h>
#include <clang/AST/DeclBase.h>
#include <clang/AST/Stmt.h>
#include <clang/Basic/Diagnostic.h>
#include <clang/Basic/FileManager.h>
#include <clang/Basic/SourceLocation.h>
#include <clang/Basic/SourceManager.h>

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace UGLC::CodeGen
{
    /** One structured shader diagnostic carrying either a Clang SourceLocation or a DSL file/line/column coordinate. */
    struct DiagnosticRecord
    {
        clang::SourceLocation location;
        std::string file;
        unsigned line = 0;
        unsigned column = 0;
        clang::DiagnosticsEngine::Level level = clang::DiagnosticsEngine::Error;
        std::string message;
    };

    inline std::string formatUnlocatedDiagnostic(std::string_view message, std::string_view severity = "error")
    {
        return "UGLC: " + std::string(severity) + ": " + std::string(message);
    }

    inline clang::SourceLocation normalizeDiagnosticLocation(const clang::SourceManager &sourceManager, clang::SourceLocation location)
    {
        if (location.isInvalid())
        {
            return location;
        }
        return sourceManager.getExpansionLoc(location);
    }

    inline std::string formatClangStyleDiagnostic(std::string_view filePath,
                                                  unsigned line,
                                                  unsigned column,
                                                  std::string_view message,
                                                  std::string_view severity = "error")
    {
        return std::string(filePath)
               + ":" + std::to_string(line)
               + ":" + std::to_string(column)
               + ": " + std::string(severity)
               + ": " + std::string(message);
    }

    inline std::string formatClangStyleDiagnostic(const clang::SourceManager &sourceManager,
                                                  clang::SourceLocation location,
                                                  std::string_view message,
                                                  std::string_view severity = "error")
    {
        location = normalizeDiagnosticLocation(sourceManager, location);
        if (location.isInvalid())
        {
            return formatUnlocatedDiagnostic(message, severity);
        }

        const clang::PresumedLoc presumedLoc = sourceManager.getPresumedLoc(location);
        if (presumedLoc.isInvalid())
        {
            return formatUnlocatedDiagnostic(message, severity);
        }

        return formatClangStyleDiagnostic(presumedLoc.getFilename(),
                                          presumedLoc.getLine(),
                                          presumedLoc.getColumn(),
                                          message,
                                          severity);
    }

    inline std::string formatClangStyleDiagnostic(const clang::ASTContext &context,
                                                  const clang::Stmt *stmt,
                                                  std::string_view message,
                                                  std::string_view severity = "error")
    {
        if (stmt == nullptr)
        {
            return formatUnlocatedDiagnostic(message, severity);
        }
        return formatClangStyleDiagnostic(context.getSourceManager(), stmt->getBeginLoc(), message, severity);
    }

    inline std::string formatClangStyleDiagnostic(const clang::Decl *decl,
                                                  std::string_view message,
                                                  std::string_view severity = "error")
    {
        if (decl == nullptr)
        {
            return formatUnlocatedDiagnostic(message, severity);
        }
        return formatClangStyleDiagnostic(decl->getASTContext().getSourceManager(), decl->getLocation(), message, severity);
    }

    /** Builds one DiagnosticRecord from a source location with presumed file/line/column when resolvable. */
    inline DiagnosticRecord makeDiagnosticRecord(
        const clang::SourceManager &sourceManager,
        clang::SourceLocation location,
        clang::DiagnosticsEngine::Level level,
        std::string message)
    {
        DiagnosticRecord record = {};
        const clang::SourceLocation expansion = sourceManager.getExpansionLoc(location);
        const clang::PresumedLoc presumedLoc = sourceManager.getPresumedLoc(expansion);
        const auto fileEntry = sourceManager.getFileEntryRefForID(sourceManager.getFileID(expansion));
        if (presumedLoc.isValid() && fileEntry)
        {
            record.file = fileEntry->getName().str();
            record.line = presumedLoc.getLine();
            record.column = presumedLoc.getColumn();
        }
        record.level = level;
        record.message = std::move(message);
        return record;
    }

    /** Reports one diagnostic directly through Clang's DiagnosticsEngine without throwing. */
    inline void reportClangDiagnostic(
        clang::ASTContext &context,
        clang::SourceLocation location,
        clang::DiagnosticsEngine::Level level,
        std::string_view message)
    {
        auto &diags = context.getDiagnostics();
        location = normalizeDiagnosticLocation(context.getSourceManager(), location);
        diags.Report(location, diags.getCustomDiagID(level, "%0")) << message;
    }

    /** Reports a single error directly through Clang's DiagnosticsEngine without throwing. */
    inline void reportClangError(
        clang::ASTContext &context,
        clang::SourceLocation location,
        std::string_view message)
    {
        reportClangDiagnostic(context, location, clang::DiagnosticsEngine::Error, message);
    }

    /** Reports every structured diagnostic record through Clang's DiagnosticsEngine. */
    inline void reportDiagnosticRecords(clang::ASTContext &context, const std::vector<DiagnosticRecord> &records)
    {
        auto &diags = context.getDiagnostics();
        auto &sourceManager = context.getSourceManager();
        for (const DiagnosticRecord &record : records)
        {
            clang::SourceLocation location = record.location;
            if (location.isInvalid() && !record.file.empty() && record.line != 0u)
            {
                auto fileEntry = sourceManager.getFileManager().getOptionalFileRef(record.file);
                if (fileEntry)
                {
                    location = sourceManager.translateFileLineCol(*fileEntry, record.line, record.column == 0u ? 1u : record.column);
                }
            }
            std::string message = record.message;
            if (location.isInvalid() && !record.file.empty())
            {
                message = record.file + ':' + std::to_string(record.line) + ':' + std::to_string(record.column) + ": " + record.message;
            }
            diags.Report(location, diags.getCustomDiagID(record.level, "%0")) << message;
        }
    }
} // namespace UGLC::CodeGen
