#pragma once

#include <optional>
#include <string>
#include <vector>

namespace UGLC::CodeGen::CPP
{
    /** Maps UGL DSL type spellings to host C++ / GVM RHI type spellings. */
    class CPPTypeConvertor final
    {
    public:
        /** Selects texture-view handles when emitting BindGroup or constructor Args fields rather than host texture allocations. */
        explicit CPPTypeConvertor(bool viewHandles = false) : mViewHandles(viewHandles) {}

        std::string convertType(const std::string &canonicalName, const std::vector<std::string> &templateArgs) const;
        bool checkShouldIgnoreTemplateParams(const std::string &canonicalName) const;
        bool checkShouldIgnoreUsingDecl(const std::string &canonicalName) const;

    private:
        bool mViewHandles = false;
    };

    /** Maps a vertex input attribute canonical type spelling to a GVM::RHI::VertexFormat enumerator, or sets errorOut on failure. */
    std::optional<std::string> resolveHostVertexFormatExpr(const std::string &canonicalName, std::string &errorOut);
} // namespace UGLC::CodeGen::CPP
