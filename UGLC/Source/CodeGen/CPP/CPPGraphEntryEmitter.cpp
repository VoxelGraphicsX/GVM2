#include "CPPVisitor.hpp"

#include <clang/AST/DeclTemplate.h>
#include <clang/AST/StmtCXX.h>
#include <clang/Lex/Lexer.h>

#include <algorithm>
#include <array>
#include <string_view>

namespace UGLC::CodeGen::CPP
{
    namespace
    {
        /** Restores a variable to its prior value on scope exit, including exception unwind. */
        template <typename T>
        struct ScopedValue final
        {
            T &target;
            T saved;

            ScopedValue(T &value, T replacement)
                : target(value)
                , saved(std::move(value))
            {
                target = std::move(replacement);
            }

            ~ScopedValue()
            {
                target = std::move(saved);
            }
        };

        /** Returns true when a possibly pointer/reference-qualified type refers to a specific qualified record. */
        bool isQualifiedRecordType(clang::QualType type, std::string_view qualifiedName)
        {
            clang::QualType base = type;
            while (base->isPointerType() || base->isReferenceType())
            {
                base = base->isPointerType() ? base->getPointeeType() : base.getNonReferenceType();
            }
            const auto *record = base.getCanonicalType().getUnqualifiedType()->getAsCXXRecordDecl();
            return record != nullptr && record->getQualifiedNameAsString() == qualifiedName;
        }

        template <size_t N>
        bool matchesAnyName(std::string_view value, const std::array<std::string_view, N> &names)
        {
            return std::find(names.begin(), names.end(), value) != names.end();
        }

        constexpr std::array<std::string_view, 3> kRenderSetCarrierNames = {
            "UGL::RenderSetView", "UGL::RenderSet", "UGL::RenderSetUpdate"
        };

        constexpr std::array<std::string_view, 9> kResourceHandleNames = {
            "UGL::Buffer", "UGL::BufferRange", "UGL::Texture", "UGL::TextureView",
            "UGL::RenderSet", "UGL::RenderSetView", "UGL::RenderSetUpdate",
            "UGL::Sampler", "UGL::TextureReadbackDescriptor"
        };

        constexpr std::array<std::string_view, 8> kTemplateResourceFieldNames = {
            "UGL::Buffer", "UGL::BufferRange", "UGL::Texture", "UGL::TextureView",
            "UGL::RenderSet", "UGL::RenderSetView", "UGL::RenderSetUpdate", "UGL::Sampler"
        };

        constexpr std::array<std::string_view, 14> kRenderValueTypeNames = {
            "UGL::ComputePassTaskDescriptor", "UGL::BlitPassTaskDescriptor", "UGL::RenderPassTaskDescriptor",
            "UGL::PixelLocalPassTaskDescriptor", "UGL::PixelLocalNextPassDescriptor",
            "UGL::TextureView", "UGL::TextureViewDescriptor", "UGL::TextureReadbackDescriptor",
            "UGL::IFrameBuffer", "UGL::ColorAttachment", "UGL::DepthStencilAttachment",
            "UGL::PixelLocalColorAttachment", "UGL::PixelLocalDepthAttachment", "UGL::Color"
        };

        constexpr std::array<std::string_view, 18> kRenderMemberIntrinsicParents = {
            "UGL::IRenderNode", "UGL::RenderNode", "UGL::Buffer", "UGL::BufferRange",
            "UGL::Texture", "UGL::TextureView", "UGL::RenderSet", "UGL::RenderSetView",
            "UGL::RenderSetUpdate", "UGL::ColorAttachment", "UGL::DepthStencilAttachment",
            "UGL::PixelLocalColorAttachment", "UGL::PixelLocalDepthAttachment",
            "UGL::PixelLocalPassTaskDescriptor", "UGL::PixelLocalNextPassDescriptor",
            "UGL::SwapchainQueryResult", "UGL::RenderToSwapchainDescriptor",
            "UGL::TextureReadbackDescriptor"
        };

        constexpr std::array<std::string_view, 7> kGraphCtorIntrinsicParents = {
            "UGL::TaskGraph", "UGL::BufferRange", "UGL::RenderSet", "UGL::RenderSetView",
            "UGL::Sampler", "UGL::TextureReadbackDescriptor", "UGL::SwapchainQueryResult"
        };

        constexpr std::array<std::string_view, 13> kRenderCtorIntrinsicParents = {
            "UGL::BufferRange", "UGL::RenderSet", "UGL::RenderSetView", "UGL::RenderSetUpdate",
            "UGL::Sampler", "UGL::TextureViewDescriptor", "UGL::TextureReadbackDescriptor",
            "UGL::RenderToSwapchainDescriptor", "UGL::PixelLocalPassTaskDescriptor",
            "UGL::PixelLocalNextPassDescriptor", "UGL::PixelLocalColorAttachment",
            "UGL::PixelLocalDepthAttachment", "UGL::SwapchainQueryResult"
        };

        constexpr std::array<std::string_view, 8> kTemplateDispatchDrawMethods = {
            "dispatchThreads", "dispatchWorkgroupsIndirect", "draw", "drawIndexed",
            "drawIndirect", "drawIndexedIndirect", "drawIndirectCount", "drawIndexedIndirectCount"
        };

        constexpr std::array<std::string_view, 5> kTextureReadOnlyQueryMethods = {
            "getWidth", "getHeight", "getDepth", "getMipLevelCount", "getArrayLayerCount"
        };

        constexpr std::array<std::string_view, 5> kRenderSetReadOrPrepareMethods = {
            "prepareUpdate", "createView", "getCMDParamsCount", "getMaxEntityCount", "checkValid"
        };

        /** Validates one explicit mutable graph handle parameter (RenderNode & or TaskGraph &). */
        std::optional<std::string> validateExplicitGraphHandleParam(
            const CPPVisitor &visitor,
            const clang::FunctionDecl &function,
            std::string_view qualifiedName,
            bool allowExplicit,
            bool requireFirstParam,
            const char *disallowedMsg,
            const char *refTypeMsg,
            const char *firstParamMsg,
            const char *duplicateMsg,
            const char *unnamedMsg)
        {
            std::optional<std::string> explicitParamName;
            for (unsigned index = 0; index < function.getNumParams(); ++index)
            {
                const auto *parameter = function.getParamDecl(index);
                const auto paramType = parameter->getType();
                if (!isQualifiedRecordType(paramType, qualifiedName))
                {
                    continue;
                }
                if (!allowExplicit)
                {
                    visitor.reportError(parameter, disallowedMsg);
                    return std::nullopt;
                }
                if (!paramType->isLValueReferenceType() ||
                    paramType.getNonReferenceType().isConstQualified() ||
                    paramType.getNonReferenceType().isVolatileQualified())
                {
                    visitor.reportError(parameter, refTypeMsg);
                    return std::nullopt;
                }
                if (requireFirstParam && index != 0)
                {
                    visitor.reportError(parameter, firstParamMsg);
                    return std::nullopt;
                }
                if (explicitParamName.has_value())
                {
                    visitor.reportError(parameter, duplicateMsg);
                    return std::nullopt;
                }
                if (parameter->getNameAsString().empty())
                {
                    visitor.reportError(parameter, unnamedMsg);
                    return std::nullopt;
                }
                explicitParamName = parameter->getNameAsString();
            }
            return explicitParamName;
        }

        bool isTask(clang::QualType type)
        {
            const auto *record = type.getNonReferenceType()->getAsCXXRecordDecl();
            return record != nullptr && record->getQualifiedNameAsString() == "UGL::Task";
        }

        bool isTaskVector(clang::QualType type)
        {
            const auto *record = type.getNonReferenceType()->getAsCXXRecordDecl();
            const auto *specialization = llvm::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>(record);
            return specialization != nullptr && specialization->getQualifiedNameAsString() == "eastl::vector" &&
                specialization->getTemplateArgs().size() != 0 &&
                specialization->getTemplateArgs()[0].getKind() == clang::TemplateArgument::Type &&
                isTask(specialization->getTemplateArgs()[0].getAsType());
        }

        bool isOwningContainer(const clang::CXXRecordDecl &record)
        {
            const auto name = record.getQualifiedNameAsString();
            return name == "eastl::vector" || name == "eastl::array" || name == "eastl::basic_string";
        }

        bool isMathValue(const clang::CXXRecordDecl &record)
        {
            const auto name = record.getQualifiedNameAsString();
            for (const char *scalar : {"bool", "int", "uint", "half", "float", "double"})
            {
                const auto prefix = std::string("UGL::") + scalar;
                if (name.size() == prefix.size() + 1 && name.starts_with(prefix) && name.back() >= '2' && name.back() <= '4')
                {
                    return true;
                }
            }
            return false;
        }

        std::optional<std::string> validateExplicitRenderNodeParam(
            const CPPVisitor &visitor,
            const clang::FunctionDecl &function,
            bool allowExplicitRenderNode)
        {
            return validateExplicitGraphHandleParam(
                visitor,
                function,
                "UGL::RenderNode",
                allowExplicitRenderNode,
                function.getNameAsString() == "build",
                "UGL::RenderNode can only be passed by mutable reference to RenderNode methods.",
                "Explicit RenderNode parameter must have non-const reference type RenderNode &.",
                "RenderNode build explicit RenderNode & parameter must be the first parameter.",
                "RenderNode methods can accept at most one explicit RenderNode & parameter.",
                "Explicit RenderNode & parameter must be named.");
        }

        std::optional<std::string> validateExplicitTaskGraphParam(
            const CPPVisitor &visitor,
            const clang::FunctionDecl &function,
            bool allowExplicitTaskGraph)
        {
            return validateExplicitGraphHandleParam(
                visitor,
                function,
                "UGL::TaskGraph",
                allowExplicitTaskGraph,
                true,
                "UGL::TaskGraph can only be passed by mutable reference as the first parameter of a subgraph builder.",
                "Explicit TaskGraph parameter must have non-const reference type TaskGraph &.",
                "Subgraph builder explicit TaskGraph & parameter must be the first parameter.",
                "Subgraph builders can accept at most one explicit TaskGraph & parameter.",
                "Explicit TaskGraph & parameter must be named.");
        }
    } // namespace

    bool CPPVisitor::isGraphRenderRecord(const clang::CXXRecordDecl &record) const
    {
        if (record.getQualifiedNameAsString() == "UGL::IRenderNode")
        {
            return true;
        }
        if (const auto *definition = record.getDefinition())
        {
            for (const auto &base : definition->bases())
            {
                if (const auto *parent = base.getType()->getAsCXXRecordDecl(); parent != nullptr && isGraphRenderRecord(*parent))
                {
                    return true;
                }
            }
        }
        return false;
    }

    bool CPPVisitor::isGraphRenderMethod(const clang::FunctionDecl &function) const
    {
        const auto *method = llvm::dyn_cast<clang::CXXMethodDecl>(&function);
        return method != nullptr && !method->isStatic() && !method->isImplicit() &&
            !llvm::isa<clang::CXXConstructorDecl, clang::CXXDestructorDecl>(method) && isGraphRenderRecord(*method->getParent());
    }

    bool CPPVisitor::isGraphSubgraphMethod(const clang::CXXMethodDecl &method) const
    {
        return !isGraphRenderMethod(method) && isTask(method.getReturnType());
    }

    void CPPVisitor::validateGraphTarget(const clang::FunctionDecl &function)
    {
        if (const auto *method = llvm::dyn_cast<clang::CXXMethodDecl>(&function);
            method != nullptr &&
            (method->getParent()->getQualifiedNameAsString() == "UGL::ReadbackNode" ||
             method->getParent()->getQualifiedNameAsString() == "UGL::ReadbackTextureNode"))
        {
            validateGraphValue(function.getReturnType(), function.getLocation());
            return;
        }
        if (!isGraphRenderMethod(function) && isTask(function.getReturnType()))
        {
            ScopedValue<bool> renderScope(mGraphEntryState.renderValidation, false);
            validateGraphResult(function);
            validateGraphFunction(function, true);
            return;
        }
        ScopedValue<bool> renderScope(mGraphEntryState.renderValidation, isGraphRenderMethod(function));
        if (mGraphEntryState.renderValidation && !llvm::cast<clang::CXXMethodDecl>(function).isConst())
        {
            reportError(&function, "RenderNode build must use const configuration and invocation-local effects.");
            return;
        }
        validateGraphFunction(function, false);
    }

    std::optional<std::string> CPPVisitor::emitGraphRenderMethod(const clang::FunctionDecl &function)
    {
        if (!isGraphRenderMethod(function) || isFromExcludedFile(function.getLocation()))
        {
            return std::nullopt;
        }
        validateGraphTarget(function);
        if (hasError()) { return std::string{}; }
        const auto explicitNodeParam = validateExplicitRenderNodeParam(*this, function, true);
        if (hasError()) { return std::string{}; }
        ScopedValue<const clang::FunctionDecl *> methodScope(mGraphEntryState.renderMethod, &function);
        ScopedValue<std::string> nodeVarScope(mGraphEntryState.renderNodeVarName, explicitNodeParam.value_or("__gvm_node"));
        auto signature = generateFunctionSignature(&function, function.getNameAsString());
        if (!explicitNodeParam.has_value())
        {
            const auto position = signature.find(function.getNameAsString() + "(");
            if (position == std::string::npos)
            {
                reportError(&function, "Cannot lower the RenderNode method signature.");
                return std::string{};
            }
            signature.insert(position + function.getNameAsString().size() + 1,
                "GVM::Core::RenderNode &__gvm_node" + std::string(function.getNumParams() == 0 ? "" : ", "));
        }
        return signature + generateFunctionBody(&function);
    }

    std::optional<std::string> CPPVisitor::translateGraphRenderCall(const clang::CXXMemberCallExpr &call)
    {
        const auto *method = call.getMethodDecl();
        if (method == nullptr)
        {
            return std::nullopt;
        }
        const auto parentName = method->getParent()->getQualifiedNameAsString();
        const bool isExplicitNode = parentName == "UGL::RenderNode";
        if (!isExplicitNode && !isGraphRenderRecord(*method->getParent()))
        {
            return std::nullopt;
        }
        if (mGraphEntryState.renderMethod == nullptr)
        {
            reportError(&call, "RenderNode methods can only execute inside graph.add invocations.");
            return std::string{};
        }
        const bool intrinsic = isExplicitNode || parentName == "UGL::IRenderNode";
        const auto *object = call.getImplicitObjectArgument()->IgnoreParenImpCasts();
        const std::string receiver = isExplicitNode ? TranslateExpr(object) : mGraphEntryState.renderNodeVarName;
        const auto name = method->getNameAsString();
        const auto *templates = method->getTemplateSpecializationArgs();
        if (intrinsic && name == "createBuffer")
        {
            const clang::ClassTemplateSpecializationDecl *buffer = nullptr;
            if (templates != nullptr && templates->size() != 0 &&
                (*templates)[0].getKind() == clang::TemplateArgument::Type &&
                !(*templates)[0].getAsType().isNull())
            {
                buffer = llvm::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>((*templates)[0].getAsType()->getAsCXXRecordDecl());
            }
            if (buffer == nullptr || buffer->getQualifiedNameAsString() != "UGL::Buffer" ||
                buffer->getTemplateArgs().size() < 2 ||
                buffer->getTemplateArgs()[0].getKind() != clang::TemplateArgument::Type ||
                buffer->getTemplateArgs()[0].getAsType().isNull() ||
                buffer->getTemplateArgs()[1].getKind() != clang::TemplateArgument::Type ||
                buffer->getTemplateArgs()[1].getAsType().isNull())
            {
                reportError(&call, "RenderNode createBuffer requires an existing Buffer<T, BufferUsage<...>> type.");
                return std::string{};
            }
            const auto element = buffer->getTemplateArgs()[0].getAsType();
            validateGraphValue(element, call.getExprLoc());
            if (hasError()) { return std::string{}; }
            const auto *usage = llvm::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>(buffer->getTemplateArgs()[1].getAsType()->getAsCXXRecordDecl());
            if (usage == nullptr || usage->getQualifiedNameAsString() != "UGL::BufferUsage" ||
                usage->getTemplateArgs().size() == 0 ||
                usage->getTemplateArgs()[0].getKind() != clang::TemplateArgument::Pack)
            {
                reportError(&call, "RenderNode createBuffer requires BufferUsage<...> usage declarations.");
                return std::string{};
            }
            std::string flags;
            for (const auto &argument : usage->getTemplateArgs()[0].pack_elements())
            {
                if (argument.getKind() != clang::TemplateArgument::Type || argument.getAsType().isNull())
                {
                    reportError(&call, "RenderNode createBuffer requires concrete BufferUsage<...> tag types.");
                    return std::string{};
                }
                const auto *usageDecl = argument.getAsType()->getAsCXXRecordDecl();
                if (usageDecl == nullptr)
                {
                    reportError(&call, "RenderNode createBuffer requires concrete BufferUsage<...> tag types.");
                    return std::string{};
                }
                if (!flags.empty())
                {
                    flags += " | ";
                }
                const std::string usageName = usageDecl->getQualifiedNameAsString();
                const auto converted = convertBufferUsage(usageName);
                if (!converted.has_value())
                {
                    reportError(&call, "Unknown buffer usage: " + usageName);
                    return std::string{};
                }
                flags += *converted;
            }
            return receiver + ".createBuffer({.label = " + TranslateExpr(call.getArg(0)) +
                ", .usage = " + (flags.empty() ? "0" : flags) + ", .size = uint64_t(" +
                TranslateExpr(call.getArg(1)) + ") * sizeof(" + generateTypeCanonicalName(element) + ")})";
        }
        if (intrinsic && name == "createTexture")
        {
            const clang::ClassTemplateSpecializationDecl *texture = nullptr;
            if (templates != nullptr && templates->size() != 0 &&
                (*templates)[0].getKind() == clang::TemplateArgument::Type &&
                !(*templates)[0].getAsType().isNull())
            {
                texture = llvm::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>((*templates)[0].getAsType()->getAsCXXRecordDecl());
            }
            if (texture == nullptr || texture->getQualifiedNameAsString() != "UGL::Texture" ||
                texture->getTemplateArgs().size() < 3 ||
                texture->getTemplateArgs()[0].getKind() != clang::TemplateArgument::Type ||
                texture->getTemplateArgs()[0].getAsType().isNull() ||
                texture->getTemplateArgs()[1].getKind() != clang::TemplateArgument::Type ||
                texture->getTemplateArgs()[1].getAsType().isNull() ||
                texture->getTemplateArgs()[2].getKind() != clang::TemplateArgument::Type ||
                texture->getTemplateArgs()[2].getAsType().isNull())
            {
                reportError(&call, "RenderNode createTexture requires an existing Texture<Format, TextureUsage<...>, Dimension> type.");
                return std::string{};
            }
            const auto &arguments = texture->getTemplateArgs();
            const auto *formatDecl = arguments[0].getAsType()->getAsCXXRecordDecl();
            const auto *usage = llvm::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>(arguments[1].getAsType()->getAsCXXRecordDecl());
            const auto *dimensionDecl = arguments[2].getAsType()->getAsCXXRecordDecl();
            const std::string dimensionName = dimensionDecl != nullptr ? dimensionDecl->getQualifiedNameAsString() : "";
            if (formatDecl == nullptr || usage == nullptr || usage->getQualifiedNameAsString() != "UGL::TextureUsage" ||
                usage->getTemplateArgs().size() == 0 ||
                usage->getTemplateArgs()[0].getKind() != clang::TemplateArgument::Pack)
            {
                reportError(&call, "RenderNode createTexture requires TextureUsage<...> and a 1D, 2D, or 3D texture dimension.");
                return std::string{};
            }
            std::string flags;
            bool usesPixelLocalAttachment = false;
            bool usesPersistentTextureAccess = false;
            for (const auto &argument : usage->getTemplateArgs()[0].pack_elements())
            {
                if (argument.getKind() != clang::TemplateArgument::Type || argument.getAsType().isNull())
                {
                    reportError(&call, "RenderNode createTexture requires concrete TextureUsage<...> tag types.");
                    return std::string{};
                }
                const auto *usageDecl = argument.getAsType()->getAsCXXRecordDecl();
                if (usageDecl == nullptr)
                {
                    reportError(&call, "RenderNode createTexture requires concrete TextureUsage<...> tag types.");
                    return std::string{};
                }
                const std::string usageName = usageDecl->getQualifiedNameAsString();
                if (usageName == "UGL::PixelLocalAttachment")
                {
                    usesPixelLocalAttachment = true;
                }
                else if (usageName == "UGL::TextureBinding" || usageName == "UGL::StorageBinding" ||
                         usageName == "UGL::CopySrc" || usageName == "UGL::CopyDst")
                {
                    usesPersistentTextureAccess = true;
                }
                if (!flags.empty())
                {
                    flags += " | ";
                }
                const auto converted = convertTextureUsage(usageName);
                if (!converted.has_value())
                {
                    reportError(&call, "Unknown texture usage: " + usageName);
                    return std::string{};
                }
                flags += *converted;
            }
            const auto extent = "(" + TranslateExpr(call.getArg(1)) + ")";
            std::string dimensionExpr;
            std::string sizeExpr;
            if (dimensionName == "UGL::TextureDimension::e1D")
            {
                dimensionExpr = "GVM::RHI::TextureDimension::e1D";
                sizeExpr = "{uint32_t(" + extent + "), 1u, 1u}";
            }
            else if (dimensionName == "UGL::TextureDimension::e2D")
            {
                dimensionExpr = "GVM::RHI::TextureDimension::e2D";
                sizeExpr = "GVM::Core::Private::makeTextureExtent2D" + extent;
            }
            else if (dimensionName == "UGL::TextureDimension::e3D")
            {
                dimensionExpr = "GVM::RHI::TextureDimension::e3D";
                sizeExpr = "GVM::Core::Private::makeTextureExtent3D" + extent;
            }
            else
            {
                reportError(&call, "RenderNode createTexture requires TextureUsage<...> and a 1D, 2D, or 3D texture dimension.");
                return std::string{};
            }
            std::string mipLevelCountField;
            if (call.getNumArgs() > 2 && !llvm::isa<clang::CXXDefaultArgExpr>(call.getArg(2)))
            {
                mipLevelCountField = ", .mipLevelCount = uint32_t(" + TranslateExpr(call.getArg(2)) + ")";
            }
            std::string arrayLayerCountField;
            if (call.getNumArgs() > 3 && !llvm::isa<clang::CXXDefaultArgExpr>(call.getArg(3)))
            {
                arrayLayerCountField = ", .arrayLayerCount = uint32_t(" + TranslateExpr(call.getArg(3)) + ")";
            }
            std::string storageModeField;
            if (usesPixelLocalAttachment && !usesPersistentTextureAccess)
            {
                storageModeField = ", .storageMode = GVM::RHI::TextureStorageMode::TransientAttachment";
            }
            return receiver + ".createTexture({.label = " + TranslateExpr(call.getArg(0)) +
                ", .usage = " + (flags.empty() ? "0" : flags) + ", .dimension = " + dimensionExpr +
                ", .size = " + sizeExpr + ", .format = " + convertTextureFormat(formatDecl->getQualifiedNameAsString()) +
                mipLevelCountField + arrayLayerCountField + storageModeField + "})";
        }
        std::string result = intrinsic ? receiver + "." + name :
            llvm::isa<clang::CXXThisExpr>(object) ? "this->" + name : TranslateExpr(object) + "." + name;
        if (intrinsic && matchesAnyName(name, kTemplateDispatchDrawMethods))
        {
            if (templates == nullptr || templates->size() == 0u || (*templates)[0].getKind() != clang::TemplateArgument::Type)
            {
                reportError(&call, "Graph dispatch/draw intrinsic \"" + name + "\" requires a concrete template type argument.");
                return std::string{};
            }
            result += "<" + generateTypeCanonicalName((*templates)[0].getAsType()) + ">";
        }
        result += "(";
        const bool prependNodeArg = !intrinsic && !validateExplicitRenderNodeParam(*this, *method, true).has_value();
        bool hasArgument = false;
        if (prependNodeArg)
        {
            result += mGraphEntryState.renderNodeVarName;
            hasArgument = true;
        }
        for (unsigned index = 0; index < call.getNumArgs(); ++index)
        {
            if (llvm::isa<clang::CXXDefaultArgExpr>(call.getArg(index)))
            {
                continue;
            }
            if (hasArgument)
            {
                result += ", ";
            }
            result += TranslateExpr(call.getArg(index));
            hasArgument = true;
        }
        return result + ")";
    }

    std::optional<std::string> CPPVisitor::translateGraphProjection(const clang::MemberExpr &member)
    {
        const auto *base = member.getBase()->IgnoreParenImpCasts();
        if (!isTask(base->getType()) || !llvm::isa<clang::FieldDecl>(member.getMemberDecl()))
        {
            return std::nullopt;
        }
        return "GVM::Core::Private::projectTask(" + TranslateExpr(base) +
            ", [](const auto &value)\n{\n    return value." + member.getMemberNameInfo().getAsString() + ";\n})";
    }

    void CPPVisitor::validateGraphValue(clang::QualType type, clang::SourceLocation location, bool graphConstruction)
    {
        if (hasError())
        {
            return;
        }
        if (type->isPointerType() || type->isReferenceType() || type->isMemberPointerType() || type->isBlockPointerType() || type.isVolatileQualified())
        {
            reportError(location, "Task graph values cannot contain pointers, references, or volatile storage.");
            return;
        }
        type = type.getCanonicalType().getUnqualifiedType();
        if (type->isBuiltinType() || type->isEnumeralType())
        {
            return;
        }
        if (const auto *array = Context->getAsConstantArrayType(type))
        {
            validateGraphValue(array->getElementType(), location, graphConstruction);
            return;
        }
        const auto *record = type->getAsCXXRecordDecl();
        if (record == nullptr)
        {
            reportError(location, "Task graph value requires a complete owned scalar, record, or approved container.");
            return;
        }
        const auto name = record->getQualifiedNameAsString();
        if (mGraphEntryState.exportValidation && matchesAnyName(name, kRenderSetCarrierNames))
        {
            reportError(location, "GPU graph results cannot export RenderSetView handles; consume RenderSetView inside GPU render nodes instead.");
            return;
        }
        if (mGraphEntryState.exportValidation && (name == "UGL::TextureView" || name == "UGL::IFrameBuffer"))
        {
            reportError(location, "GPU results must export the parent Texture allocation, not a view or framebuffer alone.");
            return;
        }
        if (isMathValue(*record))
        {
            return;
        }
        if (mGraphEntryState.exportValidation && name.starts_with("UGL::") && name != "UGL::Buffer" &&
            name != "UGL::BufferRange" && name != "UGL::Texture" && name != "UGL::Vector" && name != "UGL::Matrix")
        {
            reportError(location, "Graph results require CPU values or Buffer/Texture allocation handles; pass descriptors and graph builders cannot be exported.");
            return;
        }
        if ((graphConstruction || mGraphEntryState.renderValidation) && !mGraphEntryState.exportValidation && matchesAnyName(name, kRenderSetCarrierNames))
        {
            return;
        }
        if ((graphConstruction || mGraphEntryState.renderValidation) && name == "UGL::IRenderNode")
        {
            return;
        }
        if (graphConstruction && (name == "UGL::ReadbackNode" || name == "UGL::ReadbackTextureNode"))
        {
            return;
        }
        if ((mGraphEntryState.renderValidation || graphConstruction) && (name == "UGL::Buffer" || name == "UGL::BufferRange"))
        {
            const auto *specialization = llvm::cast<clang::ClassTemplateSpecializationDecl>(record);
            const auto element = specialization->getTemplateArgs()[0].getAsType();
            ScopedValue<bool> renderScope(mGraphEntryState.renderValidation, false);
            ScopedValue<bool> exportScope(mGraphEntryState.exportValidation, false);
            validateGraphValue(element, location);
            if (hasError()) { return; }
            if (!element.isTriviallyCopyableType(*Context))
            {
                reportError(location, "Graph buffer elements must be trivially copyable owned CPU values.");
            }
            return;
        }
        if ((graphConstruction || mGraphEntryState.renderValidation) && !mGraphEntryState.exportValidation &&
            (name == "UGL::SwapchainQueryResult" || name == "UGL::RenderToSwapchainDescriptor" || name == "UGL::Sampler"))
        {
            return;
        }
        if ((mGraphEntryState.renderValidation || graphConstruction) && name == "UGL::Texture")
        {
            return;
        }
        if (mGraphEntryState.renderValidation && matchesAnyName(name, kRenderValueTypeNames))
        {
            return;
        }
        if (graphConstruction && (isTask(type) || name == "UGL::TaskGraph"))
        {
            return;
        }
        if (name.starts_with("UGL::") && name != "UGL::Vector" && name != "UGL::Matrix")
        {
            reportError(location, "CPU graph tasks cannot contain GPU resources or graph runtime objects: " + name + ".");
            return;
        }
        auto &values = mGraphEntryState.exportValidation ? mGraphEntryState.validatedExportValues
            : mGraphEntryState.renderValidation ? mGraphEntryState.validatedRenderValues
            : graphConstruction ? mGraphEntryState.validatedGraphValues
            : mGraphEntryState.validatedValues;
        if (!values.insert(record->getCanonicalDecl()).second)
        {
            return;
        }
        if (isOwningContainer(*record) || name == "UGL::Vector" || name == "UGL::Matrix")
        {
            const auto *specialization = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(record);
            if (specialization == nullptr || specialization->getTemplateArgs().size() == 0 ||
                specialization->getTemplateArgs()[0].getKind() != clang::TemplateArgument::Type)
            {
                reportError(location, "Task container requires a concrete owned element type.");
                return;
            }
            validateGraphValue(specialization->getTemplateArgs()[0].getAsType(), location, graphConstruction);
            if (hasError()) { return; }
            if (isOwningContainer(*record) && name != "eastl::array")
            {
                const auto &arguments = specialization->getTemplateArgs();
                const auto *allocator = arguments[arguments.size() - 1].getAsType()->getAsCXXRecordDecl();
                if (allocator == nullptr || allocator->getQualifiedNameAsString() != "eastl::allocator")
                {
                    reportError(location, "CPU graph containers require the owning default EASTL allocator.");
                    return;
                }
            }
            return;
        }
        if (isFromExcludedFile(record->getLocation()) || !record->hasDefinition())
        {
            reportError(location, "CPU graph value has no registered ownership contract: " + name + ".");
            return;
        }
        record = record->getDefinition();
        for (const auto &base : record->bases())
        {
            validateGraphValue(base.getType(), location, graphConstruction);
            if (hasError()) { return; }
        }
        for (const auto *field : record->fields())
        {
            validateGraphValue(field->getType(), field->getLocation(), graphConstruction);
            if (hasError()) { return; }
            if (const auto *initializer = field->getInClassInitializer())
            {
                validateGraphStatement(*initializer, false);
                if (hasError()) { return; }
            }
        }
        if (const auto *destructor = record->getDestructor(); destructor != nullptr && !destructor->isDefaulted() && !destructor->isImplicit())
        {
            validateGraphFunction(*destructor, false);
            if (hasError()) { return; }
        }
        for (const auto *ctor : record->ctors())
        {
            if (!ctor->isDefaulted() && !ctor->isImplicit() && !ctor->isDeleted() &&
                (ctor->isCopyConstructor() || ctor->isMoveConstructor()))
            {
                validateGraphFunction(*ctor, graphConstruction);
                if (hasError()) { return; }
            }
        }
    }

    void CPPVisitor::validateGraphContainerElementOperations(clang::QualType containerOrElementType, bool graphConstruction)
    {
        std::unordered_set<const clang::CXXRecordDecl *> visited;
        validateGraphContainerElementOperations(containerOrElementType, graphConstruction, visited);
    }

    void CPPVisitor::validateGraphContainerElementOperations(
        clang::QualType containerOrElementType,
        bool graphConstruction,
        std::unordered_set<const clang::CXXRecordDecl *> &visited)
    {
        if (const auto *array = Context->getAsArrayType(containerOrElementType))
        {
            validateGraphContainerElementOperations(array->getElementType(), graphConstruction, visited);
            return;
        }
        const auto *record = containerOrElementType->getAsCXXRecordDecl();
        if (record == nullptr)
        {
            return;
        }
        if (isOwningContainer(*record))
        {
            const auto *specialization = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(record);
            if (specialization != nullptr && specialization->getTemplateArgs().size() > 0 &&
                specialization->getTemplateArgs()[0].getKind() == clang::TemplateArgument::Type)
            {
                validateGraphContainerElementOperations(specialization->getTemplateArgs()[0].getAsType(), graphConstruction, visited);
            }
            return;
        }
        if (isMathValue(*record) || isTask(containerOrElementType) || !record->hasDefinition() ||
            isFromExcludedFile(record->getLocation()))
        {
            return;
        }
        record = record->getDefinition();
        if (!visited.insert(record->getCanonicalDecl()).second)
        {
            return;
        }
        for (const auto &base : record->bases())
        {
            validateGraphContainerElementOperations(base.getType(), graphConstruction, visited);
        }
        for (const auto *field : record->fields())
        {
            validateGraphContainerElementOperations(field->getType(), graphConstruction, visited);
        }
        for (const auto *ctor : record->ctors())
        {
            if (!ctor->isDefaulted() && !ctor->isImplicit() && !ctor->isDeleted())
            {
                validateGraphFunction(*ctor, graphConstruction);
            }
        }
        for (const auto *method : record->methods())
        {
            if (!method->isDefaulted() && !method->isImplicit() && !method->isDeleted() &&
                (method->isCopyAssignmentOperator() || method->isMoveAssignmentOperator()))
            {
                validateGraphFunction(*method, graphConstruction);
            }
        }
    }

    const clang::FunctionDecl *CPPVisitor::resolveGraphCallable(const clang::Expr &expression)
    {
        const auto *value = expression.IgnoreParenImpCasts();
        if (const auto *reference = llvm::dyn_cast<clang::DeclRefExpr>(value))
        {
            if (const auto *function = llvm::dyn_cast<clang::FunctionDecl>(reference->getDecl()))
            {
                return function;
            }
        }
        const auto *record = value->getType()->getAsCXXRecordDecl();
        if (record == nullptr)
        {
            reportError(value, "Graph callable must be a statically named function or an ordinary class value, not a function pointer.");
            return nullptr;
        }
        const bool render = isGraphRenderRecord(*record);
        validateGraphValue(value->getType(), value->getExprLoc(), render);
        if (hasError()) { return nullptr; }
        const clang::CXXMethodDecl *selected = nullptr;
        for (const auto *method : record->methods())
        {
            if (render ? method->getNameAsString() == "build" : method->getOverloadedOperator() == clang::OO_Call)
            {
                if (selected != nullptr)
                {
                    reportError(value, "Graph callable requires one unambiguous concrete call operator.");
                    return nullptr;
                }
                selected = method;
            }
        }
        if (selected == nullptr)
        {
            reportError(value, "Graph callable requires a concrete class call operator.");
            return nullptr;
        }
        return selected;
    }

    void CPPVisitor::validateGraphFunction(const clang::FunctionDecl &function, bool graphConstruction)
    {
        if (hasError())
        {
            return;
        }
        auto &visited = mGraphEntryState.renderValidation ? mGraphEntryState.validatedRenderFunctions
            : graphConstruction ? mGraphEntryState.validatedBuilders
            : mGraphEntryState.validatedFunctions;
        if (!visited.insert(function.getCanonicalDecl()).second)
        {
            return;
        }
        if (const auto *method = llvm::dyn_cast<clang::CXXMethodDecl>(&function))
        {
            if ((method->isImplicit() || method->isDefaulted()) &&
                (method->isCopyAssignmentOperator() || method->isMoveAssignmentOperator()))
            {
                validateGraphValue(Context->getRecordType(method->getParent()), function.getLocation(), graphConstruction);
                return;
            }
            if (method->isVirtual())
            {
                reportError(&function, "CPU graph effects cannot be inferred through virtual dispatch.");
                return;
            }
        }
        const bool allowExplicitNode = mGraphEntryState.renderValidation && isGraphRenderMethod(function);
        const auto explicitNodeParam = validateExplicitRenderNodeParam(*this, function, allowExplicitNode);
        if (hasError()) { return; }
        const bool allowExplicitSubgraph = graphConstruction && !mGraphEntryState.renderValidation && isTask(function.getReturnType());
        const auto explicitSubgraphParam = validateExplicitTaskGraphParam(*this, function, allowExplicitSubgraph);
        if (hasError()) { return; }
        validateGraphValue(function.getReturnType(), function.getLocation(), graphConstruction);
        if (hasError()) { return; }
        for (const auto *parameter : function.parameters())
        {
            if ((explicitNodeParam.has_value() && isQualifiedRecordType(parameter->getType(), "UGL::RenderNode")) ||
                (explicitSubgraphParam.has_value() && isQualifiedRecordType(parameter->getType(), "UGL::TaskGraph")))
            {
                continue;
            }
            validateGraphValue(parameter->getType(), parameter->getLocation(), graphConstruction);
            if (hasError()) { return; }
            if (parameter->hasDefaultArg() && !parameter->hasUninstantiatedDefaultArg())
            {
                if (const auto *defaultArg = parameter->getDefaultArg())
                {
                    validateGraphStatement(*defaultArg, graphConstruction);
                    if (hasError()) { return; }
                }
            }
        }
        const auto *body = function.getBody();
        if (body == nullptr || isFromExcludedFile(function.getLocation()))
        {
            reportError(&function, "CPU graph callable has no complete source effect contract: " + function.getQualifiedNameAsString() + ".");
            return;
        }
        if (const auto *constructor = llvm::dyn_cast<clang::CXXConstructorDecl>(&function))
        {
            for (const auto *initializer : constructor->inits())
            {
                validateGraphStatement(*initializer->getInit(), graphConstruction);
                if (hasError()) { return; }
            }
        }
        validateGraphStatement(*body, graphConstruction);
    }

    bool CPPVisitor::graphHasMutableSubobject(clang::QualType type) const
    {
        std::unordered_set<const clang::CXXRecordDecl *> visited;
        return graphHasMutableSubobject(type, visited);
    }

    bool CPPVisitor::graphHasMutableSubobject(
        clang::QualType type,
        std::unordered_set<const clang::CXXRecordDecl *> &visited) const
    {
        if (const auto *array = Context->getAsArrayType(type))
        {
            return graphHasMutableSubobject(array->getElementType(), visited);
        }
        const auto *record = type->getAsCXXRecordDecl();
        if (record == nullptr || !record->hasDefinition())
        {
            return false;
        }
        if (isOwningContainer(*record))
        {
            const auto *specialization = llvm::cast<clang::ClassTemplateSpecializationDecl>(record);
            return graphHasMutableSubobject(specialization->getTemplateArgs()[0].getAsType(), visited);
        }
        record = record->getDefinition();
        if (!visited.insert(record->getCanonicalDecl()).second)
        {
            return false;
        }
        for (const auto &base : record->bases())
        {
            if (graphHasMutableSubobject(base.getType(), visited))
            {
                return true;
            }
        }
        for (const auto *field : record->fields())
        {
            if (field->isMutable() || graphHasMutableSubobject(field->getType(), visited))
            {
                return true;
            }
        }
        return false;
    }

    void CPPVisitor::validateGraphGlobal(const clang::VarDecl &variable, clang::SourceLocation location)
    {
        if (hasError())
        {
            return;
        }
        if (!variable.isConstexpr())
        {
            reportError(location, "CPU graph tasks require owned inputs instead of shared global or static storage.");
            return;
        }
        validateGraphValue(variable.getType(), location);
        if (hasError()) { return; }
        if (graphHasMutableSubobject(variable.getType()))
        {
            reportError(location, "CPU graph constants cannot contain mutable subobjects.");
        }
    }

    void CPPVisitor::validateGraphStatement(const clang::Stmt &statement, bool graphConstruction)
    {
        if (hasError())
        {
            return;
        }
        if (const auto *assignment = llvm::dyn_cast<clang::CXXOperatorCallExpr>(&statement);
            assignment != nullptr && assignment->getOperator() == clang::OO_Equal && assignment->getNumArgs() != 0)
        {
            const auto *member = llvm::dyn_cast<clang::MemberExpr>(assignment->getArg(0)->IgnoreParenImpCasts());
            if (member != nullptr && isTask(member->getBase()->IgnoreParenImpCasts()->getType()))
            {
                reportError(member, "Deferred task field projections cannot be assigned; connect them as graph inputs.");
                return;
            }
        }
        if (const auto *loop = llvm::dyn_cast<clang::CXXForRangeStmt>(&statement))
        {
            validateGraphValue(loop->getLoopVariable()->getType(), loop->getLoopVariable()->getLocation(), graphConstruction);
            if (hasError()) { return; }
            if (const auto *initializer = loop->getInit())
            {
                validateGraphStatement(*initializer, graphConstruction);
                if (hasError()) { return; }
            }
            validateGraphStatement(*loop->getRangeInit(), graphConstruction);
            if (hasError()) { return; }
            validateGraphStatement(*loop->getBody(), graphConstruction);
            return;
        }
        if (const auto *declarations = llvm::dyn_cast<clang::DeclStmt>(&statement))
        {
            for (const auto *declaration : declarations->decls())
            {
                if (const auto *variable = llvm::dyn_cast<clang::VarDecl>(declaration))
                {
                    validateGraphValue(variable->getType(), variable->getLocation(), graphConstruction);
                    if (hasError()) { return; }
                    if (variable->isStaticLocal() && !variable->isConstexpr())
                    {
                        reportError(variable, "CPU graph tasks cannot access mutable static storage.");
                        return;
                    }
                }
                if (const auto *alias = llvm::dyn_cast<clang::TypedefNameDecl>(declaration))
                {
                    validateGraphValue(alias->getUnderlyingType(), alias->getLocation(), graphConstruction);
                    if (hasError()) { return; }
                }
            }
        }
        if (const auto *reference = llvm::dyn_cast<clang::DeclRefExpr>(&statement))
        {
            if (const auto *variable = llvm::dyn_cast<clang::VarDecl>(reference->getDecl()); variable != nullptr && variable->hasGlobalStorage())
            {
                validateGraphGlobal(*variable, reference->getExprLoc());
                if (hasError()) { return; }
            }
        }
        if (const auto *member = llvm::dyn_cast<clang::MemberExpr>(&statement))
        {
            if (const auto *variable = llvm::dyn_cast<clang::VarDecl>(member->getMemberDecl()); variable != nullptr && variable->hasGlobalStorage())
            {
                validateGraphGlobal(*variable, member->getExprLoc());
                if (hasError()) { return; }
            }
        }
        if (const auto *unary = llvm::dyn_cast<clang::UnaryOperator>(&statement))
        {
            if (unary->getOpcode() == clang::UO_AddrOf || unary->getOpcode() == clang::UO_Deref)
            {
                reportError(unary, "Task graph DSL does not support address-of or pointer dereference.");
                return;
            }
        }
        if (const auto *cast = llvm::dyn_cast<clang::ExplicitCastExpr>(&statement))
        {
            validateGraphValue(cast->getTypeAsWritten(), cast->getExprLoc(), graphConstruction);
            if (hasError()) { return; }
        }
        if (llvm::isa<clang::CXXNewExpr, clang::CXXDeleteExpr, clang::CXXNullPtrLiteralExpr>(&statement))
        {
            reportError(&statement, "Task graph DSL does not support explicit pointer allocation or pointer flow.");
            return;
        }
        if (const auto *handler = llvm::dyn_cast<clang::CXXCatchStmt>(&statement); handler != nullptr && handler->getExceptionDecl() != nullptr)
        {
            validateGraphValue(handler->getCaughtType(), handler->getCatchLoc(), graphConstruction);
            if (hasError()) { return; }
        }
        if (llvm::isa<clang::AsmStmt>(&statement))
        {
            reportError(&statement, "CPU graph effects cannot be inferred from inline assembly.");
            return;
        }
        if (const auto *self = llvm::dyn_cast<clang::CXXThisExpr>(&statement); self != nullptr && !self->isImplicit())
        {
            reportError(self, "Task graph DSL cannot expose the current object's pointer.");
            return;
        }
        if (const auto *call = llvm::dyn_cast<clang::CallExpr>(&statement))
        {
            const auto *arrowCall = llvm::dyn_cast<clang::CXXOperatorCallExpr>(call);
            const bool isResourceArrow = arrowCall != nullptr && arrowCall->getOperator() == clang::OO_Arrow && arrowCall->getNumArgs() == 1 &&
                arrowCall->getArg(0)->getType().getNonReferenceType()->getAsCXXRecordDecl() != nullptr &&
                mGraphEntryState.renderValidation &&
                (arrowCall->getArg(0)->getType().getNonReferenceType()->getAsCXXRecordDecl()->getQualifiedNameAsString() == "UGL::Buffer" ||
                 arrowCall->getArg(0)->getType().getNonReferenceType()->getAsCXXRecordDecl()->getQualifiedNameAsString() == "UGL::Texture" ||
                 arrowCall->getArg(0)->getType().getNonReferenceType()->getAsCXXRecordDecl()->getQualifiedNameAsString() == "UGL::RenderSet");
            if (!isResourceArrow && (call->getType()->isPointerType() || call->getType()->isMemberPointerType()))
            {
                reportError(call, "Task graph DSL does not support pointer-valued calls.");
                return;
            }
            const auto *callee = call->getDirectCallee();
            if (callee == nullptr)
            {
                reportError(call, "CPU graph effects require statically resolved calls.");
                return;
            }
            const auto *method = llvm::dyn_cast<clang::CXXMethodDecl>(callee);
            const bool graphAdd = method != nullptr && method->getParent()->getQualifiedNameAsString() == "UGL::TaskGraph" && method->getNameAsString() == "add";
            const bool container = method != nullptr && isOwningContainer(*method->getParent());
            if (graphAdd && graphConstruction)
            {
                const auto *target = resolveGraphCallable(*call->getArg(0));
                if (target == nullptr || hasError()) { return; }
                validateGraphTarget(*target);
                if (hasError()) { return; }
            }
            else if (container)
            {
                if (const auto *memberCall = llvm::dyn_cast<clang::CXXMemberCallExpr>(call))
                {
                    if (const auto *obj = memberCall->getImplicitObjectArgument())
                    {
                        validateGraphContainerElementOperations(obj->getType(), graphConstruction);
                    }
                }
                else
                {
                    validateGraphContainerElementOperations(
                        Context->getRecordType(method->getParent()), graphConstruction);
                }
                if (hasError()) { return; }
            }
            else if (!(method != nullptr && isMathValue(*method->getParent())))
            {
                const std::string parentName = method != nullptr ? method->getParent()->getQualifiedNameAsString() : "";
                const std::string methodName = method != nullptr ? method->getNameAsString() : "";
                const bool isBufferReadOnlyQuery = parentName == "UGL::BufferImpl" && methodName == "getStorageSize";
                const bool isTextureReadOnlyQuery = parentName == "UGL::TextureImpl" && matchesAnyName(methodName, kTextureReadOnlyQueryMethods);
                const bool isRenderSetReadOrPrepare = parentName == "UGL::RenderSetDataPack" && matchesAnyName(methodName, kRenderSetReadOrPrepareMethods);
                if (mGraphEntryState.renderValidation && (parentName == "UGL::BufferImpl" || parentName == "UGL::TextureImpl") &&
                    !isBufferReadOnlyQuery && !isTextureReadOnlyQuery)
                {
                    reportError(call, "RenderNode cannot invoke host-only resource mutation or mapping method: " + callee->getQualifiedNameAsString() + ".");
                    return;
                }
                if (mGraphEntryState.renderValidation && parentName == "UGL::RenderSetDataPack" && !isRenderSetReadOrPrepare)
                {
                    reportError(call, "RenderNode cannot invoke host-only RenderSet mutation method: " + callee->getQualifiedNameAsString() + ".");
                    return;
                }
                const bool memberIntrinsic = method != nullptr &&
                    (isBufferReadOnlyQuery || isTextureReadOnlyQuery || isRenderSetReadOrPrepare ||
                     matchesAnyName(parentName, kRenderMemberIntrinsicParents));
                const std::string calleeName = callee->getQualifiedNameAsString();
                const bool freeIntrinsic = calleeName == "UGL::pixelLocalPass" ||
                    calleeName == "UGL::nextPixelLocalPass" || calleeName == "UGL::RenderImGui";
                const bool graphViewIntrinsic = graphConstruction && parentName == "UGL::RenderSetView";
                if (!(mGraphEntryState.renderValidation && (memberIntrinsic || freeIntrinsic)) && !graphViewIntrinsic)
                {
                    validateGraphFunction(*callee, graphConstruction);
                    if (hasError()) { return; }
                }
            }
        }
        if (const auto *construction = llvm::dyn_cast<clang::CXXConstructExpr>(&statement))
        {
            validateGraphValue(construction->getType(), construction->getExprLoc(), graphConstruction);
            if (hasError()) { return; }
            const auto *constructor = construction->getConstructor();
            const std::string parentName = constructor->getParent()->getQualifiedNameAsString();
            const bool graph = isTask(construction->getType()) || matchesAnyName(parentName, kGraphCtorIntrinsicParents);
            const bool renderIntrinsic = mGraphEntryState.renderValidation && matchesAnyName(parentName, kRenderCtorIntrinsicParents);
            if (isOwningContainer(*constructor->getParent()))
            {
                validateGraphContainerElementOperations(construction->getType(), graphConstruction);
            }
            else if (!constructor->isDefaulted() && !constructor->isImplicit() &&
                !isMathValue(*constructor->getParent()) && !(graphConstruction && graph) && !renderIntrinsic)
            {
                validateGraphFunction(*constructor, graphConstruction);
            }
            if (hasError()) { return; }
        }
        if (const auto *defaultArg = llvm::dyn_cast<clang::CXXDefaultArgExpr>(&statement))
        {
            if (const auto *param = defaultArg->getParam();
                param != nullptr && !isFromExcludedFile(param->getLocation()))
            {
                if (const auto *expr = defaultArg->getExpr())
                {
                    validateGraphStatement(*expr, graphConstruction);
                    if (hasError()) { return; }
                }
            }
        }
        if (const auto *defaultInit = llvm::dyn_cast<clang::CXXDefaultInitExpr>(&statement))
        {
            if (const auto *field = defaultInit->getField();
                field != nullptr && !isFromExcludedFile(field->getLocation()))
            {
                if (const auto *expr = defaultInit->getExpr())
                {
                    validateGraphStatement(*expr, graphConstruction);
                    if (hasError()) { return; }
                }
            }
        }
        for (const auto *child : statement.children())
        {
            if (child != nullptr)
            {
                validateGraphStatement(*child, graphConstruction);
                if (hasError()) { return; }
            }
        }
    }

    std::string CPPVisitor::graphCallableExpression(const clang::Expr &expression, const clang::FunctionDecl &function)
    {
        if (llvm::isa<clang::CXXMethodDecl>(&function))
        {
            return TranslateExpr(&expression);
        }
        if (isTask(function.getReturnType()) && validateExplicitTaskGraphParam(*this, function, true).has_value())
        {
            const std::string qualified = function.getQualifiedNameAsString();
            return "/* Invokes a statically resolved DSL subgraph builder. */ [] (GVM::Core::TaskGraph &__gvm_subgraph, auto... arguments) -> decltype(::" +
                qualified + "(__gvm_subgraph, arguments...))\n{\n    return ::" +
                qualified + "(__gvm_subgraph, arguments...);\n}";
        }
        const std::string qualified = function.getQualifiedNameAsString();
        return "/* Invokes a statically resolved DSL declaration. */ [] (auto... arguments) -> decltype(::" +
            qualified + "(arguments...))\n{\n    return ::" +
            qualified + "(arguments...);\n}";
    }

    std::optional<std::string> CPPVisitor::translateGraphCall(const clang::CXXMemberCallExpr &call)
    {
        if (const auto renderCall = translateGraphRenderCall(call))
        {
            return renderCall;
        }
        const auto *method = call.getMethodDecl();
        if (method == nullptr || method->getParent() == nullptr)
        {
            return std::nullopt;
        }
        const auto owner = method->getParent()->getQualifiedNameAsString();
        const bool add = owner == "UGL::TaskGraph" && method->getNameAsString() == "add";
        const bool submit = owner == "UGL::TaskRuntime" && method->getNameAsString() == "submit";
        if (!add && !submit)
        {
            return std::nullopt;
        }
        const auto *target = resolveGraphCallable(*call.getArg(0));
        if (target == nullptr || hasError())
        {
            return std::string{};
        }
        if (submit && !isTask(target->getReturnType()))
        {
            reportError(&call, "TaskRuntime entry must return a deferred Task value.");
            return std::string{};
        }
        if (submit)
        {
            if (validateExplicitTaskGraphParam(*this, *target, true).has_value())
            {
                reportError(&call, "TaskRuntime entry must accept one owned input value without an explicit TaskGraph & parameter.");
                return std::string{};
            }
            if (hasError()) { return std::string{}; }
            validateGraphResult(*target);
            validateGraphFunction(*target, true);
        }
        else
        {
            validateGraphTarget(*target);
        }
        if (hasError())
        {
            return std::string{};
        }
        const bool renderTarget = llvm::isa<clang::CXXMethodDecl>(target) &&
            isGraphRenderRecord(*llvm::cast<clang::CXXMethodDecl>(target)->getParent());
        const bool subgraphTarget = !renderTarget && isTask(target->getReturnType());
        for (unsigned index = 1; index < call.getNumArgs(); ++index)
        {
            const auto argType = call.getArg(index)->getType();
            const bool allowGraphArg = submit || (add && (isTask(argType) || isTaskVector(argType) || renderTarget || subgraphTarget));
            validateGraphValue(argType, call.getArg(index)->getExprLoc(), allowGraphArg);
            if (hasError()) { return std::string{}; }
        }
        std::string result = TranslateExpr(call.getImplicitObjectArgument()) + (add ? ".add(" : ".submit(");
        result += graphCallableExpression(*call.getArg(0), *target);
        for (unsigned index = 1; index < call.getNumArgs(); ++index)
        {
            result += ", " + TranslateExpr(call.getArg(index));
        }
        return result + ")";
    }

    void CPPVisitor::validateGraphResult(const clang::FunctionDecl &function)
    {
        const auto *task = llvm::cast<clang::ClassTemplateSpecializationDecl>(function.getReturnType()->getAsCXXRecordDecl());
        ScopedValue<bool> renderScope(mGraphEntryState.renderValidation, true);
        ScopedValue<bool> exportScope(mGraphEntryState.exportValidation, true);
        validateGraphValue(task->getTemplateArgs()[0].getAsType(), function.getLocation());
    }

    bool CPPVisitor::graphContainsResources(clang::QualType type, std::unordered_set<const clang::CXXRecordDecl *> &visited) const
    {
        if (const auto *array = Context->getAsConstantArrayType(type))
        {
            return graphContainsResources(array->getElementType(), visited);
        }
        const auto *record = type->getAsCXXRecordDecl();
        if (record == nullptr || !visited.insert(record->getCanonicalDecl()).second)
        {
            return false;
        }
        if (matchesAnyName(record->getQualifiedNameAsString(), kResourceHandleNames))
        {
            return true;
        }
        if (isOwningContainer(*record))
        {
            const auto *specialization = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(record);
            return specialization != nullptr && graphContainsResources(specialization->getTemplateArgs()[0].getAsType(), visited);
        }
        if (isFromExcludedFile(record->getLocation()) || !record->hasDefinition())
        {
            return false;
        }
        const clang::CXXRecordDecl *definition = record->getDefinition();
        for (const auto &base : definition->bases())
        {
            if (graphContainsResources(base.getType(), visited))
            {
                return true;
            }
        }
        for (const auto *field : definition->fields())
        {
            if (graphContainsResources(field->getType(), visited))
            {
                return true;
            }
        }
        return false;
    }

    bool CPPVisitor::shouldSkipGraphResourceVisitor(const clang::CXXRecordDecl &record) const
    {
        return !record.isThisDeclarationADefinition() || isGraphRenderRecord(record) ||
            checkDerivedClassByName(&record, mUGLAbstractRendererClassName) ||
            checkDerivedClassByName(&record, mUGLRenderSetBaseName) ||
            checkDerivedClassByName(&record, mUGLBindGroupBaseName) ||
            checkDerivedClassByName(&record, mUGLFrameBufferBaseName) ||
            checkDerivedClassByName(&record, mUGLRenderClassBaseName) ||
            checkDerivedClassByName(&record, mUGLComputeClassBaseName) ||
            checkDerivedClassByName(&record, mUGLPixelLocalRenderClassBaseName);
    }

    std::string CPPVisitor::emitGraphResourceVisitor(const clang::CXXRecordDecl &record)
    {
        if (shouldSkipGraphResourceVisitor(record))
        {
            return {};
        }
        std::unordered_set<const clang::CXXRecordDecl *> visited;
        if (!graphContainsResources(Context->getRecordType(&record), visited))
        {
            return {};
        }
        std::string forbidExportExpr = "false";
        for (const auto &base : record.bases())
        {
            const std::string baseName = generateTypeCanonicalName(base.getType());
            forbidExportExpr += " || GVM::Core::Private::containsNonExportableGraphResources<" + baseName + ">";
        }
        for (const auto *field : record.fields())
        {
            const std::string fieldName = field->getNameAsString();
            forbidExportExpr += " || GVM::Core::Private::containsNonExportableGraphResources<decltype(" + fieldName + ")>";
        }
        return "\npublic:\n    static constexpr bool __gvm_containsResources = true;\n"
            "    static constexpr bool __gvm_forbidsExport = " + forbidExportExpr + ";\n";
    }

    std::string CPPVisitor::emitGraphTemplateResourceVisitor(const clang::CXXRecordDecl &record)
    {
        if (shouldSkipGraphResourceVisitor(record))
        {
            return {};
        }

        const clang::ClassTemplateDecl *ownerTemplate = record.getDescribedClassTemplate();
        if (ownerTemplate == nullptr)
        {
            if (const auto *partialSpec = llvm::dyn_cast<clang::ClassTemplatePartialSpecializationDecl>(&record))
            {
                ownerTemplate = partialSpec->getSpecializedTemplate();
            }
        }
        if (ownerTemplate == nullptr)
        {
            return {};
        }

        bool usedWithResources = false;
        for (const auto *spec : ownerTemplate->specializations())
        {
            if (spec == nullptr)
            {
                continue;
            }
            std::unordered_set<const clang::CXXRecordDecl *> visited;
            if (graphContainsResources(Context->getRecordType(spec), visited))
            {
                usedWithResources = true;
                break;
            }
        }
        if (!usedWithResources)
        {
            for (const auto *field : record.fields())
            {
                if (!field->getType()->isDependentType())
                {
                    std::unordered_set<const clang::CXXRecordDecl *> visited;
                    if (graphContainsResources(field->getType(), visited))
                    {
                        usedWithResources = true;
                        break;
                    }
                }
                else if (const auto *tst = field->getType()->getAs<clang::TemplateSpecializationType>();
                         tst != nullptr && tst->getTemplateName().getAsTemplateDecl() != nullptr)
                {
                    if (matchesAnyName(tst->getTemplateName().getAsTemplateDecl()->getQualifiedNameAsString(), kTemplateResourceFieldNames))
                    {
                        usedWithResources = true;
                        break;
                    }
                }
            }
        }
        if (!usedWithResources)
        {
            return {};
        }

        const auto &sourceMgr = Context->getSourceManager();
        const auto &langOpts = Context->getLangOpts();
        std::string hasExpr = "false";
        std::string forbidExpr = "false";
        for (const auto &base : record.bases())
        {
            std::string baseSpell;
            if (base.getType()->isDependentType() && base.getTypeSourceInfo() != nullptr)
            {
                baseSpell = clang::Lexer::getSourceText(
                    clang::CharSourceRange::getTokenRange(base.getTypeSourceInfo()->getTypeLoc().getSourceRange()),
                    sourceMgr,
                    langOpts).str();
            }
            else
            {
                baseSpell = generateTypeCanonicalName(base.getType());
            }
            if (!baseSpell.empty())
            {
                hasExpr += " || GVM::Core::Private::containsGraphResources<" + baseSpell + ">";
                forbidExpr += " || GVM::Core::Private::containsNonExportableGraphResources<" + baseSpell + ">";
            }
        }
        for (const auto *field : record.fields())
        {
            if (field->isBitField())
            {
                continue;
            }
            const std::string fieldName = field->getNameAsString();
            if (fieldName.empty())
            {
                continue;
            }
            hasExpr += " || GVM::Core::Private::containsGraphResources<decltype(" + fieldName + ")>";
            forbidExpr += " || GVM::Core::Private::containsNonExportableGraphResources<decltype(" + fieldName + ")>";
        }

        return "\npublic:\n"
            "    /// Reports at instantiation time whether this template specialization holds GPU allocations.\n"
            "    template <int = 0>\n"
            "    static constexpr bool __gvm_hasResources()\n"
            "    {\n"
            "        return " + hasExpr + ";\n"
            "    }\n"
            "    /// Reports at instantiation time whether this template specialization holds non-exportable graph carriers.\n"
            "    template <int = 0>\n"
            "    static constexpr bool __gvm_hasNonExportableResources()\n"
            "    {\n"
            "        return " + forbidExpr + ";\n"
            "    }\n";
    }

    std::string CPPVisitor::emitGraphEntry(const clang::FunctionDecl &function)
    {
        if (!function.doesThisDeclarationHaveABody() || !isTask(function.getReturnType()) ||
            !checkAttibuteByName(&function, mUGLAttributeExportName))
        {
            return {};
        }
        if (function.getNumParams() != 1 || function.isTemplated() || isQualifiedRecordType(function.getParamDecl(0)->getType(), "UGL::TaskGraph"))
        {
            reportError(&function, "Exported graph entry requires one concrete owned input parameter.");
            return {};
        }
        validateGraphResult(function);
        validateGraphFunction(function, true);
        if (hasError())
        {
            return {};
        }
        const std::string qualified = function.getQualifiedNameAsString();
        return "\nnamespace Entries\n{\n    /// Invokes the statically exported graph with an owned input snapshot.\n    inline constexpr auto " +
            function.getNameAsString() + " = [](auto input) -> decltype(::" + qualified + "(input))\n    {\n        return ::" + qualified + "(input);\n    };\n}\n";
    }
}
