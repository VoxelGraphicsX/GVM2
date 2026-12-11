#include "BaseASTVisitor.hpp"

#include "UGLC.Constants.hpp"

#include <llvm/Support/Casting.h>

namespace UGLC::CodeGen
{
    bool BaseASTVisitor::checkAttibuteByName(const clang::Decl *decl, std::string_view name) const
    {
        for (const auto *annotateAttr : getAllAttributes(decl))
        {
            if (name == annotateAttr->getAnnotation().str())
            {
                return true;
            }
        }
        return false;
    }

    std::string BaseASTVisitor::getUGLAttributeVertexInputNameByIndex(int index) const
    {
        return std::string(mUGLAttributeVertexInputName) + std::to_string(index);
    }

    bool BaseASTVisitor::isExactIndexedAttribute(std::string_view rawAttribute, std::string_view attributeName) const
    {
        if (!rawAttribute.starts_with(attributeName) || rawAttribute.size() == attributeName.size())
        {
            return false;
        }
        for (size_t i = attributeName.size(); i < rawAttribute.size(); ++i)
        {
            if (rawAttribute[i] < '0' || rawAttribute[i] > '9')
            {
                return false;
            }
        }
        return true;
    }

    int BaseASTVisitor::getIndexedAttributeNumber(std::string_view rawAttribute, std::string_view attributeName) const
    {
        if (!isExactIndexedAttribute(rawAttribute, attributeName))
        {
            return -1;
        }
        int result = 0;
        for (size_t i = attributeName.size(); i < rawAttribute.size(); ++i)
        {
            result = result * 10 + static_cast<int>(rawAttribute[i] - '0');
        }
        return result;
    }

    std::string BaseASTVisitor::generateAttributes(const clang::Decl *decl)
    {
        std::string result;
        for (const auto *annotateAttr : getAllAttributes(decl))
        {
            const std::string rawAnnotation = annotateAttr->getAnnotation().str();
            if (!rawAnnotation.empty())
            {
                result += " [[" + rawAnnotation + "]]";
            }
        }
        return result;
    }

    std::vector<const clang::AnnotateAttr *> BaseASTVisitor::getAllAttributes(const clang::Decl *decl) const
    {
        std::vector<const clang::AnnotateAttr *> results;
        if (decl == nullptr || !decl->hasAttrs())
        {
            return results;
        }
        for (const auto *attr : decl->getAttrs())
        {
            if (const auto *annotateAttr = llvm::dyn_cast<clang::AnnotateAttr>(attr))
            {
                results.emplace_back(annotateAttr);
            }
        }
        return results;
    }

    std::string BaseASTVisitor::generateRawAttribute(const clang::AnnotateAttr *attribute)
    {
        return attribute->getAnnotation().str();
    }
} // namespace UGLC::CodeGen
