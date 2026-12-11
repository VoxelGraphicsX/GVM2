#pragma once

#include <string>
#include <vector>

namespace UGLC::CodeGen::CPP
{
    /** Maps UGL DSL function spellings to host C++ / GVM Core function spellings. */
    class CPPFunctionConvertor final
    {
    public:
        std::string convertFunc(const std::string &canonicalName, const std::vector<std::string> &templateArgs) const;
        bool checkShouldIgnoreParams(const std::string &canonicalName) const;
    };
} // namespace UGLC::CodeGen::CPP
