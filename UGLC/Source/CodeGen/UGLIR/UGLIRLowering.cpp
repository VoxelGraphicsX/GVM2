#include "UGLIRLowering.hpp"
#include "UGLIRRootCollector.hpp"
#include "UGLIRTypeSpelling.hpp"
#include <CodeGen/BaseASTVisitor.hpp>
#include <CodeGen/Diagnostics.hpp>
#include <CodeGen/UGLIR/UGLIRNameUtils.hpp>
#include <llvm/ADT/StringExtras.h>
#include <CodeGen/UGLIR/UGLIRSourceVerifier.hpp>
#include <CodeGen/UGLIR/UGLIRTypeUtils.hpp>
#include <CodeGen/PixelLocalFieldAnalysis.hpp>
#include <clang/Lex/Lexer.h>
#include <CodeGen/RenderSetMemberCallUtils.hpp>
#include <CodeGen/TextureMemberCallUtils.hpp>
#include <CodeGen/UGLC.Constants.hpp>

#include <clang/AST/Attr.h>
#include <clang/AST/DeclCXX.h>
#include <clang/AST/DeclTemplate.h>
#include <clang/AST/ExprCXX.h>
#include <clang/AST/LambdaCapture.h>
#include <clang/AST/OperationKinds.h>
#include <clang/AST/RecursiveASTVisitor.h>
#include <clang/AST/RecordLayout.h>
#include <clang/AST/Stmt.h>
#include <clang/AST/StmtCXX.h>
#include <clang/AST/Type.h>
#include <clang/Basic/OperatorKinds.h>
#include <clang/Basic/SourceManager.h>

#include <algorithm>
#include <cctype>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace UGLC::CodeGen::UGLIR
{
    using namespace TypeSpelling;

    namespace
    {
        /** Synthesizes the canonical UGL::Texture2D<ElementType> specialization type in the AST context. */
        clang::QualType makeSampledTexture2DType(clang::ASTContext &context, clang::QualType compType, clang::QualType elementType)
        {
            if (!compType.isNull())
            {
                if (const clang::CXXRecordDecl *compRecord = recordDefinition(compType->getAsCXXRecordDecl()))
                {
                    for (const clang::Decl *decl : compRecord->decls())
                    {
                        if (const auto *aliasDecl = llvm::dyn_cast<clang::TypedefNameDecl>(decl);
                            aliasDecl != nullptr && aliasDecl->getName() == "SampledTextureType")
                        {
                            return aliasDecl->getUnderlyingType().getCanonicalType();
                        }
                    }
                }
            }
            if (elementType.isNull())
            {
                return {};
            }
            const clang::DeclarationName uglName(&context.Idents.get("UGL"));
            for (clang::NamedDecl *nsDecl : context.getTranslationUnitDecl()->lookup(uglName))
            {
                auto *uglNs = llvm::dyn_cast<clang::NamespaceDecl>(nsDecl);
                if (uglNs == nullptr)
                {
                    continue;
                }
                for (clang::NamedDecl *texDecl : uglNs->lookup(clang::DeclarationName(&context.Idents.get("Texture2D"))))
                {
                    if (auto *texTemplate = llvm::dyn_cast<clang::ClassTemplateDecl>(texDecl))
                    {
                        const clang::TemplateArgument arg(elementType);
                        return context.getTemplateSpecializationType(
                            clang::TemplateName(texTemplate),
                            llvm::ArrayRef<clang::TemplateArgument>(&arg, 1)).getCanonicalType();
                    }
                }
            }
            return {};
        }

        /** Stores one reflected bind-group slot on a compute shader class. */
        struct BindGroupSlot
        {
            const clang::FieldDecl *fieldDecl = nullptr;
            const clang::CXXRecordDecl *bindGroupDecl = nullptr;
            std::string fieldName;
            uint32_t slotIndex = 0;
            bool isRenderSet = false;
        };

        /** Stores one Phase-3 resource binding resolved from a bind-group field. */
        struct LoweredResourceBinding
        {
            const clang::FieldDecl *fieldDecl = nullptr;
            std::string name;
            ResourceKind kind = ResourceKind::Unknown;
            uint32_t bindGroupIndex = 0;
            uint32_t bindingIndex = 0;
            AccessMode accessMode = AccessMode::Read;
            clang::QualType elementType;
            std::string elementTypeName;
            uint32_t arrayCount = 1;
            TextureDimension textureDimension = TextureDimension::None;
            TextureFormat textureFormat = TextureFormat::Unknown;
            ResourceRole resourceRole = ResourceRole::None;
            uint32_t resourceIndex = 0;
            SourceLocation sourceLocation;
        };

        /** Stores one lambda capture after it has been converted into an explicit helper parameter. */
        struct LambdaCaptureLowering
        {
            const clang::ValueDecl *capturedDecl = nullptr;
            const clang::FieldDecl *closureField = nullptr;
            std::string parameterName;
            std::string typeName;
            Expression operand;
            bool isByRef = false;
            SourceLocation sourceLocation;
        };

        /** Stores the lowered helper symbol and explicit capture operands for one local lambda. */
        struct LambdaLocalLowering
        {
            const clang::LambdaExpr *lambdaExpr = nullptr;
            std::string functionName;
            std::vector<LambdaCaptureLowering> captures;
        };

        /** Stores the function body lowering state shared while one module is active. */
        struct FunctionLoweringState
        {
            /** Reserves module Args names so local symbols preserve C++ shadowing in every backend. */
            explicit FunctionLoweringState(Module &owningModule) : module(&owningModule)
            {
                if (owningModule.reflection.arguments.enabled)
                {
                    for (const auto &parameter : owningModule.reflection.arguments.parameters)
                    {
                        allocatedLocalNames.insert(parameter.name);
                    }
                }
                for (const auto &resource : owningModule.reflection.resources)
                {
                    if (resource.backing == ResourceBackingKind::BindGroup)
                    {
                        const size_t dotPos = resource.name.find('.');
                        if (dotPos != std::string::npos && dotPos > 0u)
                        {
                            allocatedLocalNames.insert(resource.name.substr(0u, dotPos));
                        }
                    }
                }
            }

            Module *module = nullptr;
            const clang::FunctionDecl *functionDecl = nullptr;
            std::string ownerFunctionSymbol;
            std::string constructorResultName;
            uint32_t nextLambdaOrdinal = 0;
            uint32_t nextInitializerOrdinal = 0;
            std::unordered_map<const clang::ValueDecl *, std::string> localNames;
            std::unordered_map<std::string, std::string> localTypeNamesByName;
            std::unordered_set<std::string> allocatedLocalNames;
            std::unordered_map<std::string, std::string> integralTemplateArgumentsByName;
            std::unordered_map<std::string, std::string> typeTemplateArgumentsByName;
            std::unordered_map<std::string, clang::QualType> typeTemplateQualTypesByName;
            std::unordered_map<const clang::ValueDecl *, LambdaLocalLowering> lambdaLocals;
            std::unordered_map<const clang::FieldDecl *, std::string> lambdaCaptureFieldNames;
            std::unordered_map<const clang::ValueDecl *, Expression> valueSubstitutions;
            std::unordered_map<std::string, Expression> thisFieldSubstitutions;
            std::unordered_map<std::string, std::unordered_map<std::string, Expression>> objectResourceFieldSubstitutions;
            std::vector<LambdaLocalLowering> immediateLambdas;
            std::vector<Statement> *pendingPreStatements = nullptr;

            /** Allocates a deterministic function-local symbol without colliding with existing symbols. */
            std::string allocateLocalName(const std::string &requestedName)
            {
                const std::string baseName = requestedName.empty() ? "__UGL__local" : requestedName;
                std::string candidate = baseName;
                uint32_t suffix = 1;
                while (!allocatedLocalNames.insert(candidate).second)
                {
                    candidate = baseName + "__" + std::to_string(suffix++);
                }
                return candidate;
            }
        };

        /** RAII guard that binds or suspends statement-prefix temporary hoisting during expression lowering. */
        struct PendingPreStatementsScope
        {
            FunctionLoweringState &state;
            std::vector<Statement> *previous = nullptr;

            PendingPreStatementsScope(FunctionLoweringState &targetState, std::vector<Statement> *sink)
                : state(targetState), previous(targetState.pendingPreStatements)
            {
                state.pendingPreStatements = sink;
            }

            ~PendingPreStatementsScope()
            {
                state.pendingPreStatements = previous;
            }
        };

        /** Returns true when an expression can be safely duplicated without side effects or tree blowup. */
        bool isSimplePureErasedOperand(const Expression &expression)
        {
            const Expression *current = &expression;
            while (current->kind == ExpressionKind::Cast &&
                   current->operands.size() == 1u)
            {
                current = &current->operands.front();
            }
            return current->kind == ExpressionKind::Literal || current->kind == ExpressionKind::DeclRef;
        }

        /** Materializes an expression into a single-evaluation synthetic local when a statement prefix sink is active. */
        Expression materializeErasedResourceTemp(FunctionLoweringState &state, Expression expression, const char *namePrefix)
        {
            if (state.pendingPreStatements == nullptr)
            {
                return expression;
            }
            const SourceLocation location = expression.sourceLocation;
            const std::string tempType = expression.type;
            const std::string tempName = state.allocateLocalName(namePrefix);
            state.localTypeNamesByName[tempName] = tempType;
            Statement decl;
            decl.kind = StatementKind::VariableDeclaration;
            decl.name = tempName;
            decl.type = tempType;
            decl.sourceLocation = location;
            decl.expressions.push_back(std::move(expression));
            state.pendingPreStatements->push_back(std::move(decl));
            Expression ref;
            ref.kind = ExpressionKind::DeclRef;
            ref.name = tempName;
            ref.type = tempType;
            ref.sourceLocation = location;
            return ref;
        }

        /** Encodes a specialization key into a bounded, collision-resistant identifier stem. */
        std::string compactSpecializationKeyStem(const std::string &rawKey)
        {
            bool hasNonIdentifierChar = rawKey.empty();
            for (unsigned char ch : rawKey)
            {
                if (!std::isalnum(ch) && ch != '_')
                {
                    hasNonIdentifierChar = true;
                    break;
                }
            }
            if (!hasNonIdentifierChar && rawKey.size() <= 64u)
            {
                return rawKey;
            }
            uint64_t hash = 14695981039346656037ull;
            for (unsigned char ch : rawKey)
            {
                hash ^= static_cast<uint64_t>(ch);
                hash *= 1099511628211ull;
            }
            std::ostringstream hex;
            hex << std::hex << hash;
            const std::string prefix = rawKey.size() > 32u ? rawKey.substr(0u, 32u) : rawKey;
            return makeUGLIRDebugArtifactStem(prefix) + "_h" + hex.str();
        }

        /** Maps an erased RenderSet draw-info query call to its UGL_DrawInfo_ member name and type. */
        struct DrawInfoFieldRule
        {
            ErasedResourceCallKind kind;
            const char *name;
            const char *type;
        };

        /** Values that UGLIRLowerer::ensureType computes once and shares with its per-category lowering steps.
            The vector and matrix alias fields carry parse results between categories exactly as the original single function did. */
        struct TypeLoweringScratch
        {
            clang::QualType unqualifiedType;
            clang::QualType canonicalValueType;
            std::string spelledType;
            std::string canonicalName;
            std::string primaryTemplateName;
            std::string vectorElementType;
            uint32_t vectorWidth = 0;
            ParsedMatrixAlias matrixAlias;
        };

        /** Lowers one translation unit into Phase-3 UGLIR modules. */
        class UGLIRLowerer
        {
        public:
            explicit UGLIRLowerer(clang::ASTContext &context)
                : mContext(context)
                , mSourceManager(context.getSourceManager())
            {
            }


            UGLIRLoweringResult run(llvm::ArrayRef<ShaderClassRoot> roots)
            {
                for (const ShaderClassRoot &root : roots)
                {
                    lowerShaderRoot(root);
                }
                return mResult;
            }

        private:






            void addDiagnostic(clang::SourceLocation location, const std::string &message)
            {
                UGLIRLoweringDiagnostic diagnostic;
                diagnostic.message = "UGLIR lowering: " + message;
                location = UGLC::CodeGen::normalizeDiagnosticLocation(mSourceManager, location);
                if (location.isValid())
                {
                    const clang::PresumedLoc presumedLoc = mSourceManager.getPresumedLoc(location);
                    if (presumedLoc.isValid())
                    {
                        diagnostic.filePath = presumedLoc.getFilename();
                        diagnostic.line = presumedLoc.getLine();
                        diagnostic.column = presumedLoc.getColumn();
                        diagnostic.hasSourceLocation = true;
                    }
                }
                mResult.diagnostics.push_back(std::move(diagnostic));
            }

            void addDiagnostic(const SourceLocation &location, const std::string &message)
            {
                UGLIRLoweringDiagnostic diagnostic;
                diagnostic.message = "UGLIR lowering: " + message;
                diagnostic.filePath = location.file;
                diagnostic.line = location.line;
                diagnostic.column = location.column;
                diagnostic.hasSourceLocation = !location.file.empty();
                mResult.diagnostics.push_back(std::move(diagnostic));
            }

            SourceLocation makeSourceLocation(clang::SourceLocation location) const
            {
                SourceLocation result;
                location = UGLC::CodeGen::normalizeDiagnosticLocation(mSourceManager, location);
                if (location.isInvalid())
                {
                    return result;
                }
                const clang::PresumedLoc presumedLoc = mSourceManager.getPresumedLoc(location);
                if (!presumedLoc.isValid())
                {
                    return result;
                }
                result.file = presumedLoc.getFilename();
                result.line = presumedLoc.getLine();
                result.column = presumedLoc.getColumn();
                return result;
            }









            void collectArgumentField(Module &module, clang::QualType type, const std::string &path,
                                                   clang::SourceLocation location)
            {
                const auto typeName = ensureType(module, type.getUnqualifiedType(), location);
                const auto description = describeValueType(module, typeName);
                if (description && description->scalarKind != ScalarKind::None)
                {
                    const uint32_t count = description->matrixRows != 0 ? description->matrixRows * description->matrixColumns : description->vectorWidth;
                    module.reflection.arguments.values.push_back({path, typeName, module.reflection.arguments.valueByteSize, count});
                    module.reflection.arguments.valueByteSize += count * 4;
                    return;
                }
                const auto canonical = canonicalRecordName(type);
                if (isSupportedBufferResourceName(canonical))
                {
                    const auto element = getTemplateTypeArgument(type, 0);
                    module.reflection.resources.push_back(ResourceBinding{
                        .name = path,
                        .kind = canonical == mUGLShaderUniformBufferName ? ResourceKind::UniformBuffer : ResourceKind::StorageBuffer,
                        .backing = ResourceBackingKind::ArgumentRoot,
                        .bindingIndex = static_cast<uint32_t>(module.reflection.resources.size()),
                        .accessMode = canonical == mUGLShaderRWStructuredBufferName ? AccessMode::ReadWrite : AccessMode::Read,
                        .elementType = ensureType(module, element, location),
                        .sourceLocation = makeSourceLocation(location),
                        .argumentType = typeName,
                    });
                    return;
                }
                if (canonical == "std::array" || canonical == "eastl::array")
                {
                    const auto count = getTemplateUnsignedIntegerArgument(type, 1).value_or(0);
                    for (uint32_t index = 0; index < count; ++index)
                    {
                        collectArgumentField(module, getTemplateTypeArgument(type, 0), path + "[" + std::to_string(index) + "]", location);
                    }
                    return;
                }
                if (const auto *array = mContext.getAsConstantArrayType(type))
                {
                    for (uint32_t index = 0; index < array->getSize().getZExtValue(); ++index)
                    {
                        collectArgumentField(module, array->getElementType(), path + "[" + std::to_string(index) + "]", location);
                    }
                    return;
                }
                if (isSampledTextureResourceName(canonical) || isStorageTextureResourceName(canonical) || isSamplerResourceName(canonical))
                {
                    const auto *resourceType = findTypeByName(module, typeName);
                    module.reflection.resources.push_back(ResourceBinding{
                        .name = path,
                        .kind = resourceType->resourceKind,
                        .backing = ResourceBackingKind::ArgumentRoot,
                        .bindingIndex = static_cast<uint32_t>(module.reflection.resources.size()),
                        .accessMode = resourceType->accessMode,
                        .elementType = resourceType->elementType,
                        .textureDimension = resourceType->textureDimension,
                        .textureFormat = resourceType->textureFormat,
                        .sourceLocation = makeSourceLocation(location),
                        .argumentType = typeName,
                    });
                    return;
                }
                const auto *record = recordDefinition(type->getAsCXXRecordDecl());
                if (record == nullptr)
                {
                    addDiagnostic(location, "Constructor Args cannot encode field " + path + ".");
                    return;
                }
                for (const auto *field : collectRecordFields(record))
                {
                    collectArgumentField(module, field->getType(), path + "." + field->getNameAsString(), field->getLocation());
                }
            }

            void appendRenderSetResources(Module &module,
                                                        const clang::CXXRecordDecl *renderSetDecl,
                                                        const std::string &ownerName,
                                                        clang::SourceLocation ownerLoc,
                                                        bool isArgumentRoot,
                                                        uint32_t bindGroupIndex,
                                                        const std::vector<ShaderStage> &stages)
            {
                ensureRenderSetAuxiliaryTypes(module, ownerLoc);
                const SourceLocation slotLocation = makeSourceLocation(ownerLoc);
                const std::unordered_map<std::string, clang::QualType> renderSetTypeArgs = collectClassTypeTemplateArguments(renderSetDecl);
                uint32_t syntheticBinding = 0u;

                auto addBuffer = [&](const std::string &suffix, const std::string &elemType, ResourceRole role, uint32_t resIdx, const SourceLocation &loc)
                {
                    module.reflection.resources.push_back(ResourceBinding{
                        .name = ownerName + suffix,
                        .kind = ResourceKind::StorageBuffer,
                        .backing = isArgumentRoot ? ResourceBackingKind::ArgumentRoot : ResourceBackingKind::BindGroup,
                        .ownerParamPath = isArgumentRoot ? ownerName : std::string{},
                        .bindGroupIndex = isArgumentRoot ? 0u : bindGroupIndex,
                        .bindingIndex = isArgumentRoot ? static_cast<uint32_t>(module.reflection.resources.size()) : syntheticBinding++,
                        .accessMode = AccessMode::Read,
                        .elementType = elemType,
                        .arrayCount = 1u,
                        .resourceRole = role,
                        .resourceIndex = resIdx,
                        .visibleStages = stages,
                        .sourceLocation = loc,
                        .argumentType = isArgumentRoot ? ("UGL::StructuredBuffer<" + elemType + ">") : std::string{},
                    });
                };

                addBuffer(".AccessBounds", "uint2", ResourceRole::AccessBounds, 0u, slotLocation);
                uint32_t componentIndex = 0u;
                for (const clang::FieldDecl *compField : collectRecordFields(renderSetDecl))
                {
                    const clang::QualType compType = resolveClassTypeTemplateArgument(renderSetTypeArgs, compField->getType());
                    const std::string compCanonicalName = canonicalRecordName(compType);
                    if (compCanonicalName != UGLC::CodeGen::mUGLRenderSetBufferComponentClassName &&
                        compCanonicalName != UGLC::CodeGen::mUGLRenderSetTextureComponentClassName)
                    {
                        continue;
                    }
                    const bool isTexComponent = compCanonicalName == UGLC::CodeGen::mUGLRenderSetTextureComponentClassName;
                    const clang::QualType compElemQt = resolveTemplateTypeArgument(renderSetTypeArgs, compType, 0);
                    const uint32_t currentComponentIndex = ++componentIndex;
                    const SourceLocation compLocation = makeSourceLocation(compField->getLocation());
                    const std::string compName = compField->getNameAsString();

                    addBuffer("." + compName + "IndexTable",
                              "u32",
                              isTexComponent ? ResourceRole::TextureIndexTable : ResourceRole::BufferIndexTable,
                              currentComponentIndex,
                              compLocation);

                    if (!isTexComponent)
                    {
                        const std::string elemTypeName = ensureType(module, compElemQt, compField->getLocation());
                        addBuffer("." + compName, elemTypeName, ResourceRole::BufferValue, currentComponentIndex, compLocation);
                        continue;
                    }

                    const std::optional<uint32_t> textureCountArg = getTemplateUnsignedIntegerArgument(compType, 1);
                    const uint32_t descriptorSlotCount = isArgumentRoot
                        ? (std::max<uint32_t>(textureCountArg.value_or(1u), 1u) + 1u)
                        : (textureCountArg.has_value() ? std::max<uint32_t>(*textureCountArg, 1u) + 1u : 1u);
                    std::string texElemType;
                    TextureFormat texFormat = TextureFormat::Unknown;
                    std::string argType;
                    if (isArgumentRoot)
                    {
                        const clang::QualType tex2DQt = makeSampledTexture2DType(mContext, compType, compElemQt);
                        argType = ensureType(module, tex2DQt, compField->getLocation());
                        const Type *texResourceType = findTypeByName(module, argType);
                        texElemType = texResourceType != nullptr ? texResourceType->elementType : ensureType(module, compElemQt, compField->getLocation());
                        texFormat = texResourceType != nullptr ? texResourceType->textureFormat : TextureFormat::Unknown;
                        module.reflection.arguments.usesBindlessResourceTable = true;
                    }
                    else
                    {
                        texElemType = ensureType(module, compElemQt, compField->getLocation());
                    }
                    module.reflection.resources.push_back(ResourceBinding{
                        .name = ownerName + "." + compName,
                        .kind = ResourceKind::Texture,
                        .backing = isArgumentRoot ? ResourceBackingKind::ArgumentRoot : ResourceBackingKind::BindGroup,
                        .ownerParamPath = isArgumentRoot ? ownerName : std::string{},
                        .bindGroupIndex = isArgumentRoot ? 0u : bindGroupIndex,
                        .bindingIndex = isArgumentRoot ? static_cast<uint32_t>(module.reflection.resources.size()) : syntheticBinding++,
                        .accessMode = AccessMode::Read,
                        .elementType = texElemType,
                        .arrayCount = descriptorSlotCount,
                        .textureDimension = TextureDimension::Texture2D,
                        .textureFormat = texFormat,
                        .resourceRole = ResourceRole::TextureValue,
                        .resourceIndex = currentComponentIndex,
                        .visibleStages = stages,
                        .sourceLocation = compLocation,
                        .argumentType = argType,
                    });
                }
                addBuffer(".DrawInfo", "UGL_DrawInfo_", ResourceRole::DrawInfo, 0u, slotLocation);
                addBuffer(".CommandParams", "uint2", ResourceRole::CommandParams, 0u, slotLocation);
            }

            void collectClassResourceInterface(const clang::CXXRecordDecl &record, ShaderClassKind kind)
            {
                mClassResourceModule = Module{};
                Module &module = mClassResourceModule;
                module.reflection.shaderClassName = makeUGLIRRecordSymbolName(record);
                std::vector<ShaderStage> stages;
                if (kind == ShaderClassKind::Compute)
                {
                    stages.push_back(ShaderStage::Compute);
                }
                else
                {
                    if (findEntryMethod(&record, mUGLVertexShaderFunctionName))
                    {
                        stages.push_back(ShaderStage::Vertex);
                    }
                    if (kind == ShaderClassKind::PixelLocal || findEntryMethod(&record, mUGLFragmentShaderFunctionName) != nullptr)
                    {
                        stages.push_back(ShaderStage::Fragment);
                    }
                }
                bool hasArguments = false;
                for (const auto *field : collectRecordFields(&record))
                {
                    for (const auto &annotation : getAnnotationStrings(field))
                    {
                        hasArguments = hasArguments || annotation.rfind("Args", 0) == 0;
                    }
                }
                if (hasArguments)
                {
                    module.reflection.arguments.enabled = true;
                    const std::unordered_map<std::string, clang::QualType> shaderTypeArguments = collectClassTypeTemplateArguments(&record);
                    uint32_t renderSetViewCount = 0u;
                    for (const auto *field : collectRecordFields(&record))
                    {
                        bool argument = false;
                        for (const auto &annotation : getAnnotationStrings(field))
                        {
                            argument = argument || annotation.rfind("Args", 0) == 0;
                        }
                        if (!argument)
                        {
                            continue;
                        }
                        const clang::QualType fieldType = resolveClassTypeTemplateArgument(shaderTypeArguments, field->getType().getUnqualifiedType());
                        const std::string fieldCanonicalName = canonicalRecordName(fieldType);
                        if (isRenderSetHandleName(fieldCanonicalName))
                        {
                            addDiagnostic(field->getLocation(), "Args shader class cannot use mutable RenderSet<T>; declare an immutable RenderSetView<T> parameter instead.");
                            continue;
                        }
                        const auto typeName = ensureType(module, fieldType, field->getLocation());
                        if (isRenderSetViewHandleName(fieldCanonicalName))
                        {
                            ++renderSetViewCount;
                            if (renderSetViewCount > 1u)
                            {
                                addDiagnostic(field->getLocation(), "Args shader class supports at most one RenderSetView<T> parameter.");
                                continue;
                            }
                            const clang::QualType renderSetType = resolveTemplateTypeArgument(shaderTypeArguments, fieldType, 0);
                            const clang::CXXRecordDecl *renderSetDecl = recordDefinition(renderSetType->getAsCXXRecordDecl());
                            if (renderSetDecl == nullptr)
                            {
                                addDiagnostic(field->getLocation(), "Args RenderSetView<T> parameter must resolve to a concrete record definition.");
                                continue;
                            }
                            const std::string paramName = field->getNameAsString();
                            module.reflection.arguments.parameters.push_back({paramName, typeName});
                            appendRenderSetResources(module, renderSetDecl, paramName, field->getLocation(), true, 0u, stages);
                            continue;
                        }
                        module.reflection.arguments.parameters.push_back({field->getNameAsString(), typeName});
                        collectArgumentField(module, fieldType, field->getNameAsString(), field->getLocation());
                    }
                    module.reflection.arguments.valueByteSize = std::max(8u, (module.reflection.arguments.valueByteSize + 7u) & ~7u);
                    uint32_t offset = module.reflection.arguments.valueByteSize;
                    uint32_t argumentResourceIndex = 0u;
                    for (auto &resource : module.reflection.resources)
                    {
                        resource.visibleStages = stages;
                        if (!isArgumentBackedResource(resource))
                        {
                            continue;
                        }
                        resource.bindingIndex = argumentResourceIndex++;
                        resource.argumentAddressOffset = offset;
                        if (resource.kind == ResourceKind::UniformBuffer ||
                            resource.kind == ResourceKind::StorageBuffer ||
                            isBindlessTextureHandleBufferResource(resource))
                        {
                            resource.argumentLengthOffset = offset + 8;
                            offset += 16;
                            if (isBindlessTextureHandleBufferResource(resource))
                            {
                                resource.argumentTableBinding = 0u;
                            }
                        }
                        else
                        {
                            resource.argumentTableBinding = resource.kind == ResourceKind::Sampler ? 2u :
                                resource.kind == ResourceKind::StorageTexture ? 1u : 0u;
                            offset += 8;
                        }
                    }
                    module.reflection.arguments.byteSize = offset;
                    if (offset > 1024u * 1024u)
                    {
                        addDiagnostic(record.getLocation(), "Constructor Args layout exceeds the 1 MiB snapshot limit.");
                    }
                    return;
                }
                for (const BindGroupSlot &slot : collectBindGroupSlots(&record))
                {
                    module.reflection.bindGroups.push_back(BindGroupBinding{
                        .name = slot.fieldName,
                        .typeName = makeUGLIRRecordSymbolName(*slot.bindGroupDecl),
                        .bindGroupIndex = slot.slotIndex,
                        .isRenderSet = slot.isRenderSet,
                    });
                    if (slot.isRenderSet)
                    {
                        if (const clang::CXXRecordDecl *renderSetDecl = recordDefinition(slot.bindGroupDecl))
                        {
                            appendRenderSetResources(module,
                                                     renderSetDecl,
                                                     slot.fieldName,
                                                     slot.fieldDecl == nullptr ? renderSetDecl->getLocation() : slot.fieldDecl->getLocation(),
                                                     false,
                                                     slot.slotIndex,
                                                     stages);
                        }
                        continue;
                    }
                    for (const LoweredResourceBinding &binding : collectBindGroupResourceBindings(slot, module))
                    {
                        module.reflection.resources.push_back(ResourceBinding{
                            .name = binding.name,
                            .kind = binding.kind,
                            .bindGroupIndex = binding.bindGroupIndex,
                            .bindingIndex = binding.bindingIndex,
                            .accessMode = binding.accessMode,
                            .elementType = binding.elementTypeName.empty()
                                               ? ensureType(module, binding.elementType, binding.fieldDecl == nullptr ? record.getLocation() : binding.fieldDecl->getLocation())
                                               : binding.elementTypeName,
                            .arrayCount = binding.arrayCount,
                            .textureDimension = binding.textureDimension,
                            .textureFormat = binding.textureFormat,
                            .resourceRole = binding.resourceRole,
                            .resourceIndex = binding.resourceIndex,
                            .visibleStages = stages,
                            .sourceLocation = binding.sourceLocation,
                        });
                    }
                }
            }

            void lowerShaderRoot(const ShaderClassRoot &root)
            {
                const clang::CXXRecordDecl *recordDecl = recordDefinition(root.recordDecl);
                if (recordDecl == nullptr)
                {
                    return;
                }
                collectClassResourceInterface(*recordDecl, root.kind);
                if (root.kind == ShaderClassKind::Compute)
                {
                    lowerComputeRoot(recordDecl);
                    return;
                }
                if (root.kind == ShaderClassKind::Render)
                {
                    lowerRenderRoot(recordDecl);
                    return;
                }
                lowerPixelLocalRoot(recordDecl);
            }

            void lowerComputeRoot(const clang::CXXRecordDecl *recordDecl)
            {
                const clang::CXXMethodDecl *computeEntry = findEntryMethod(recordDecl, UGLC::CodeGen::mUGLComputeShaderFunctionName);
                if (computeEntry == nullptr)
                {
                    addDiagnostic(recordDecl->getLocation(), "compute shader class \"" + recordDecl->getQualifiedNameAsString() + "\" is missing a compute entry.");
                    return;
                }
                const std::optional<std::array<uint32_t, 3>> workgroupSize = readWorkgroupSize(recordDecl);
                if (!workgroupSize.has_value())
                {
                    return;
                }
                if (std::optional<Module> module = lowerEntryModule(recordDecl, computeEntry, ShaderStage::Compute, ShaderEntryKind::Compute, *workgroupSize, false))
                {
                    mResult.modules.push_back(std::move(*module));
                }
            }

            void lowerRenderRoot(const clang::CXXRecordDecl *recordDecl)
            {
                const clang::CXXMethodDecl *vertexEntry = findEntryMethod(recordDecl, UGLC::CodeGen::mUGLVertexShaderFunctionName);
                if (vertexEntry == nullptr)
                {
                    addDiagnostic(recordDecl->getLocation(), "render shader class \"" + recordDecl->getQualifiedNameAsString() + "\" is missing a vertex entry.");
                    return;
                }
                if (const clang::CXXMethodDecl *hullEntry = findEntryMethod(recordDecl, UGLC::CodeGen::mUGLHullShaderFunctionName))
                {
                    addDiagnostic(hullEntry->getLocation(), "hull shaders are outside the supported UGLIR scope.");
                }
                if (const clang::CXXMethodDecl *domainEntry = findEntryMethod(recordDecl, UGLC::CodeGen::mUGLDomainShaderFunctionName))
                {
                    addDiagnostic(domainEntry->getLocation(), "domain shaders are outside the supported UGLIR scope.");
                }

                if (std::optional<Module> vertexModule = lowerEntryModule(recordDecl, vertexEntry, ShaderStage::Vertex, ShaderEntryKind::Vertex, {1, 1, 1}))
                {
                    mResult.modules.push_back(std::move(*vertexModule));
                }
                if (const clang::CXXMethodDecl *fragmentEntry = findEntryMethod(recordDecl, UGLC::CodeGen::mUGLFragmentShaderFunctionName))
                {
                    if (std::optional<Module> fragmentModule = lowerEntryModule(recordDecl, fragmentEntry, ShaderStage::Fragment, ShaderEntryKind::Fragment, {1, 1, 1}))
                    {
                        mResult.modules.push_back(std::move(*fragmentModule));
                    }
                }
            }

            void lowerPixelLocalRoot(const clang::CXXRecordDecl *recordDecl)
            {
                const clang::CXXMethodDecl *pixelEntry = findEntryMethod(recordDecl, UGLC::CodeGen::mUGLPixelShaderFunctionName);
                if (pixelEntry == nullptr)
                {
                    addDiagnostic(recordDecl->getLocation(), "pixel-local shader class \"" + recordDecl->getQualifiedNameAsString() + "\" is missing a pixel entry.");
                    return;
                }
                if (findEntryMethod(recordDecl, UGLC::CodeGen::mUGLVertexShaderFunctionName) != nullptr ||
                    findEntryMethod(recordDecl, UGLC::CodeGen::mUGLFragmentShaderFunctionName) != nullptr)
                {
                    addDiagnostic(recordDecl->getLocation(), "pixel-local shader classes may only declare pixel(...) in Phase 8.");
                    return;
                }
                if (std::optional<Module> pixelModule = lowerEntryModule(recordDecl, pixelEntry, ShaderStage::Fragment, ShaderEntryKind::PixelLocal, {1, 1, 1}))
                {
                    mResult.modules.push_back(std::move(*pixelModule));
                }
            }

            std::optional<Module> lowerEntryModule(const clang::CXXRecordDecl *recordDecl,
                                                                const clang::CXXMethodDecl *entryMethod,
                                                                ShaderStage stage,
                                                                ShaderEntryKind entryKind,
                                                                const std::array<uint32_t, 3> &workgroupSize,
                                                                bool appendEntryNameToModuleName = true)
            {
                if (recordDecl == nullptr || entryMethod == nullptr)
                {
                    return std::nullopt;
                }

                const std::string recordSymbol = makeUGLIRRecordSymbolName(*recordDecl);
                const std::string entryName = entryMethod->getNameAsString();
                Module module = mClassResourceModule;
                ActiveModuleScopeGuard activeModuleScope(*this, &module);
                module.name = appendEntryNameToModuleName ? (recordSymbol + "." + entryName) : recordSymbol;
                module.sourceLocation = makeSourceLocation(recordDecl->getLocation());
                module.reflection.entryName = recordSymbol + "." + entryName;
                module.reflection.stage = stage;
                module.reflection.entryKind = entryKind;
                module.reflection.workgroupSize = workgroupSize;

                addTypeIfMissing(module, Type{.name = "void", .kind = TypeKind::Void, .sourceLocation = module.sourceLocation});
                collectStageInterface(module, entryMethod, entryKind, recordDecl);

                mHelperQueue.clear();
                mQueuedHelpers.clear();
                mLoweredHelpers.clear();
                mSyntheticFunctionNames.clear();
                mSyntheticFunctions.clear();
                module.functions.push_back(lowerFunction(module, entryMethod, true, stage, entryKind, workgroupSize));
                for (size_t index = 0; index < mHelperQueue.size(); ++index)
                {
                    const clang::FunctionDecl *helper = mHelperQueue[index];
                    const std::string key = getFunctionName(helper);
                    if (key.empty() || !mLoweredHelpers.insert(key).second)
                    {
                        continue;
                    }
                    module.functions.push_back(lowerFunction(module, helper, false, ShaderStage::None, ShaderEntryKind::None, {1, 1, 1}));
                }
                module.functions.insert(module.functions.end(), std::make_move_iterator(mSyntheticFunctions.begin()), std::make_move_iterator(mSyntheticFunctions.end()));
                validateLoweredModuleCalls(module);
                return module;
            }

            /** Validates cross-backend mul shapes, resource bindings, and that every non-intrinsic call has a lowered definition. */
            void validateLoweredModuleCalls(const Module &module)
            {
                std::unordered_set<uint64_t> seenResourceBindings;
                seenResourceBindings.reserve(module.reflection.resources.size());
                for (const ResourceBinding &resource : module.reflection.resources)
                {
                    const uint64_t key =
                        (static_cast<uint64_t>(isArgumentBackedResource(resource) ? 1u : 0u) << 63u) |
                        (static_cast<uint64_t>(resource.bindGroupIndex & 0x7fffffffu) << 32u) |
                        static_cast<uint64_t>(resource.bindingIndex);
                    if (!seenResourceBindings.insert(key).second)
                    {
                        addDiagnostic(resource.sourceLocation, "UGLIR validation: duplicate resource binding: " + resource.name);
                    }
                }
                std::unordered_set<std::string> definedFunctions;
                definedFunctions.reserve(module.functions.size());
                for (const Function &function : module.functions)
                {
                    definedFunctions.insert(function.name);
                }
                for (const Function &function : module.functions)
                {
                    forEachStatementExpression(function.body, [&](const Expression &expression) {
                        if (expression.kind != ExpressionKind::Call)
                        {
                            return;
                        }
                        if (expression.intrinsicCallKind == IntrinsicCallKind::MathMul && expression.operands.size() >= 2u)
                        {
                            const auto lhsType = describeValueType(module, expression.operands[0].type);
                            const auto rhsType = describeValueType(module, expression.operands[1].type);
                            if (lhsType.has_value() && rhsType.has_value())
                            {
                                const bool lhsIsMatrix = lhsType->matrixRows != 0u && lhsType->matrixColumns != 0u;
                                const bool rhsIsMatrix = rhsType->matrixRows != 0u && rhsType->matrixColumns != 0u;
                                if (lhsIsMatrix && rhsIsMatrix &&
                                    (lhsType->matrixRows != lhsType->matrixColumns || rhsType->matrixRows != rhsType->matrixColumns ||
                                     lhsType->matrixRows != rhsType->matrixRows))
                                {
                                    addDiagnostic(expression.sourceLocation,
                                                  "UGLIR validation: non-square or mismatched matrix-matrix multiplication is unsupported by the cross-backend shader ABI.");
                                }
                                else if (!lhsIsMatrix && rhsIsMatrix && lhsType->vectorWidth > 1u &&
                                         rhsType->matrixRows != rhsType->matrixColumns)
                                {
                                    addDiagnostic(expression.sourceLocation,
                                                  "UGLIR validation: non-square vector-matrix multiplication is unsupported by the cross-backend shader ABI.");
                                }
                            }
                        }
                        else if (expression.intrinsicCallKind == IntrinsicCallKind::None &&
                                 expression.name != "__uglir_noop" &&
                                 definedFunctions.find(expression.name) == definedFunctions.end())
                        {
                            addDiagnostic(expression.sourceLocation,
                                          "UGLIR validation: function call has no definition: " + expression.name);
                        }
                    }, true);
                }
            }

            const clang::CXXMethodDecl *findEntryMethod(const clang::CXXRecordDecl *recordDecl, std::string_view entryName) const
            {
                if (recordDecl == nullptr)
                {
                    return nullptr;
                }
                for (const clang::CXXMethodDecl *methodDecl : recordDecl->methods())
                {
                    if (methodDecl != nullptr && methodDecl->getNameAsString() == entryName)
                    {
                        return methodDecl;
                    }
                }
                return nullptr;
            }

            std::optional<std::array<uint32_t, 3>> readWorkgroupSize(const clang::CXXRecordDecl *recordDecl)
            {
                std::vector<const clang::AnnotateAttr *> matchedAttrs;
                for (const clang::AnnotateAttr *attr : recordDecl->specific_attrs<clang::AnnotateAttr>())
                {
                    if (attr != nullptr && attr->getAnnotation() == "LocalWorkGroupSize")
                    {
                        matchedAttrs.push_back(attr);
                    }
                }
                if (matchedAttrs.size() != 1u)
                {
                    addDiagnostic(recordDecl->getLocation(), "compute shader class \"" + recordDecl->getQualifiedNameAsString() + "\" requires exactly one LocalWorkGroupSize annotation in Phase 3.");
                    return std::nullopt;
                }

                const clang::AnnotateAttr *workgroupAttr = matchedAttrs.front();
                if (workgroupAttr->args_size() != 3u)
                {
                    addDiagnostic(recordDecl->getLocation(), "LocalWorkGroupSize must contain exactly three integer arguments.");
                    return std::nullopt;
                }

                std::array<uint32_t, 3> result{1u, 1u, 1u};
                size_t index = 0u;
                for (const clang::Expr *argExpr : workgroupAttr->args())
                {
                    std::string exprText;
                    if (argExpr != nullptr)
                    {
                        const llvm::StringRef sourceText = clang::Lexer::getSourceText(
                            clang::CharSourceRange::getTokenRange(argExpr->getSourceRange()),
                            mContext.getSourceManager(),
                            mContext.getLangOpts());
                        exprText = trimCopy(sourceText.str());
                    }
                    clang::Expr::EvalResult evalResult;
                    const bool evaluated = argExpr != nullptr && argExpr->EvaluateAsInt(evalResult, mContext);
                    if (!evaluated || evalResult.Val.getInt().isNegative() || evalResult.Val.getInt().isZero() ||
                        evalResult.Val.getInt().getActiveBits() > 32u)
                    {
                        if (exprText.empty() && evaluated)
                        {
                            exprText = llvm::toString(evalResult.Val.getInt(), 10);
                        }
                        addDiagnostic(recordDecl->getLocation(), "LocalWorkGroupSize argument \"" + exprText + "\" must resolve to a positive integer within 32-bit unsigned range in Phase 3.");
                        return std::nullopt;
                    }
                    result[index++] = static_cast<uint32_t>(evalResult.Val.getInt().getZExtValue());
                }
                return result;
            }

            std::vector<BindGroupSlot> collectBindGroupSlots(const clang::CXXRecordDecl *recordDecl)
            {
                std::vector<BindGroupSlot> result;
                if (recordDecl == nullptr)
                {
                    return result;
                }
                const std::unordered_map<std::string, clang::QualType> shaderTypeArguments = collectClassTypeTemplateArguments(recordDecl);
                for (const clang::FieldDecl *fieldDecl : collectRecordFields(recordDecl))
                {
                    int slotIndex = -1;
                    for (const std::string &rawAttribute : getAnnotationStrings(fieldDecl))
                    {
                        const int currentIndex = getIndexedAttributeNumber(rawAttribute, UGLC::CodeGen::mUGLAttributeSlotName);
                        if (currentIndex >= 0)
                        {
                            slotIndex = currentIndex;
                            break;
                        }
                    }
                    if (slotIndex < 0)
                    {
                        continue;
                    }

                    const clang::QualType fieldType = resolveClassTypeTemplateArgument(shaderTypeArguments, fieldDecl->getType());
                    const std::string slotTypeName = canonicalRecordName(fieldType);
                    const bool isBindGroupSlot = isBindGroupHandleName(slotTypeName);
                    const bool isRenderSetSlot = isRenderSetHandleName(slotTypeName);
                    if (!isBindGroupSlot && !isRenderSetSlot)
                    {
                        addDiagnostic(fieldDecl->getLocation(), "Phase 8 only supports BindGroup<T> and RenderSet<T> fields with SlotN annotations.");
                        continue;
                    }
                    const clang::QualType bindGroupType = resolveTemplateTypeArgument(shaderTypeArguments, fieldType, 0);
                    const clang::CXXRecordDecl *bindGroupDecl = bindGroupType->getAsCXXRecordDecl();
                    bindGroupDecl = recordDefinition(bindGroupDecl);
                    if (bindGroupDecl == nullptr)
                    {
                        addDiagnostic(fieldDecl->getLocation(), "shader resource slot must resolve to a concrete record type.");
                        continue;
                    }
                    result.push_back(BindGroupSlot{
                        .fieldDecl = fieldDecl,
                        .bindGroupDecl = bindGroupDecl,
                        .fieldName = fieldDecl->getNameAsString(),
                        .slotIndex = static_cast<uint32_t>(slotIndex),
                        .isRenderSet = isRenderSetSlot,
                    });
                }
                std::sort(result.begin(), result.end(), [](const BindGroupSlot &left, const BindGroupSlot &right) {
                    return left.slotIndex < right.slotIndex;
                });
                return result;
            }

            void ensureRenderSetAuxiliaryTypes(Module &module, clang::SourceLocation location)
            {
                const SourceLocation sourceLocation = makeSourceLocation(location);
                ensureBuiltinTypeName(module, "u32", location);
                ensureBuiltinTypeName(module, "i32", location);
                ensureBuiltinTypeName(module, "uint2", location);

                Type entityInfoType;
                entityInfoType.name = "UGL_DrawInfo_";
                entityInfoType.kind = TypeKind::Struct;
                entityInfoType.sourceLocation = sourceLocation;
                entityInfoType.fields.push_back(TypeField{.name = "indexCount", .type = "u32", .offset = 0u, .sourceLocation = sourceLocation});
                entityInfoType.fields.push_back(TypeField{.name = "instanceCount", .type = "u32", .offset = 4u, .sourceLocation = sourceLocation});
                entityInfoType.fields.push_back(TypeField{.name = "firstIndex", .type = "u32", .offset = 8u, .sourceLocation = sourceLocation});
                entityInfoType.fields.push_back(TypeField{.name = "vertexOffset", .type = "i32", .offset = 12u, .sourceLocation = sourceLocation});
                entityInfoType.fields.push_back(TypeField{.name = "globalInstanceBase", .type = "u32", .offset = 16u, .sourceLocation = sourceLocation});
                entityInfoType.fields.push_back(TypeField{.name = "vertexCount", .type = "u32", .offset = 20u, .sourceLocation = sourceLocation});
                entityInfoType.fields.push_back(TypeField{.name = "entityVersion", .type = "u32", .offset = 24u, .sourceLocation = sourceLocation});
                entityInfoType.fields.push_back(TypeField{.name = "cmdParamsOffset", .type = "u32", .offset = 28u, .sourceLocation = sourceLocation});
                addTypeIfMissing(module, std::move(entityInfoType));
            }

            std::vector<LoweredResourceBinding> collectBindGroupResourceBindings(const BindGroupSlot &slot, Module &module)
            {
                std::vector<LoweredResourceBinding> result;
                const clang::CXXRecordDecl *bindGroupDecl = recordDefinition(slot.bindGroupDecl);
                if (bindGroupDecl == nullptr)
                {
                    return result;
                }
                const std::unordered_map<std::string, clang::QualType> bindGroupTypeArguments = collectClassTypeTemplateArguments(bindGroupDecl);
                for (const clang::FieldDecl *fieldDecl : collectRecordFields(bindGroupDecl))
                {
                    int bindingIndex = -1;
                    for (const std::string &rawAttribute : getAnnotationStrings(fieldDecl))
                    {
                        const int currentIndex = getIndexedAttributeNumber(rawAttribute, UGLC::CodeGen::mUGLAttributeBindingName);
                        if (currentIndex >= 0)
                        {
                            bindingIndex = currentIndex;
                            break;
                        }
                    }
                    if (bindingIndex < 0)
                    {
                        continue;
                    }

                    const clang::QualType fieldType = resolveClassTypeTemplateArgument(bindGroupTypeArguments, fieldDecl->getType());
                    const std::string resourceTypeName = canonicalRecordName(fieldType);
                    if (!isSupportedBufferResourceName(resourceTypeName) &&
                        !isSampledTextureResourceName(resourceTypeName) &&
                        !isStorageTextureResourceName(resourceTypeName) &&
                        !isSamplerResourceName(resourceTypeName))
                    {
                        addDiagnostic(fieldDecl->getLocation(), "Phase 8 supports buffer, texture, storage texture, and sampler resources.");
                        continue;
                    }

                    ResourceKind kind = ResourceKind::StorageBuffer;
                    AccessMode access = AccessMode::Read;
                    if (resourceTypeName == UGLC::CodeGen::mUGLShaderUniformBufferName)
                    {
                        kind = ResourceKind::UniformBuffer;
                        access = AccessMode::Read;
                    }
                    else if (resourceTypeName == UGLC::CodeGen::mUGLShaderRWStructuredBufferName)
                    {
                        kind = ResourceKind::StorageBuffer;
                        access = AccessMode::ReadWrite;
                    }
                    else if (isSampledTextureResourceName(resourceTypeName))
                    {
                        kind = ResourceKind::Texture;
                        access = AccessMode::Read;
                    }
                    else if (isStorageTextureResourceName(resourceTypeName))
                    {
                        kind = ResourceKind::StorageTexture;
                        access = AccessMode::ReadWrite;
                    }
                    else if (isSamplerResourceName(resourceTypeName))
                    {
                        kind = ResourceKind::Sampler;
                        access = AccessMode::Read;
                    }
                    else
                    {
                        kind = ResourceKind::StorageBuffer;
                        access = AccessMode::Read;
                    }

                    clang::QualType elementType = resolveTemplateTypeArgument(bindGroupTypeArguments, fieldType, 0);
                    std::string elementTypeName;
                    const std::string textureFormatToken = extractTextureFormatToken(elementType.isNull() ? typeSpelling(fieldType) : typeSpelling(elementType));
                    const TextureFormat textureFormat = textureFormatFromToken(textureFormatToken);
                    if (isSamplerResourceName(resourceTypeName))
                    {
                        elementType = mContext.UnsignedIntTy;
                    }
                    if (isStorageTextureResourceName(resourceTypeName))
                    {
                        elementTypeName = ensureBuiltinTypeName(module, textureFormatValueTypeName(textureFormat), fieldDecl->getLocation());
                    }
                    else if (elementType.isNull())
                    {
                        addDiagnostic(fieldDecl->getLocation(), "shader resource requires a concrete element type.");
                        continue;
                    }
                    if (elementTypeName.empty())
                    {
                        ensureType(module, elementType, fieldDecl->getLocation());
                    }
                    result.push_back(LoweredResourceBinding{
                        .fieldDecl = fieldDecl,
                        .name = slot.fieldName + "." + fieldDecl->getNameAsString(),
                        .kind = kind,
                        .bindGroupIndex = slot.slotIndex,
                        .bindingIndex = static_cast<uint32_t>(bindingIndex),
                        .accessMode = access,
                        .elementType = elementType,
                        .elementTypeName = elementTypeName,
                        .textureDimension = (kind == ResourceKind::Texture || kind == ResourceKind::StorageTexture) ? textureDimensionForResourceName(resourceTypeName) : TextureDimension::None,
                        .textureFormat = (isSampledTextureResourceName(resourceTypeName) || isStorageTextureResourceName(resourceTypeName)) ? textureFormat : TextureFormat::Unknown,
                        .sourceLocation = makeSourceLocation(fieldDecl->getLocation()),
                    });
                }
                std::sort(result.begin(), result.end(), [](const LoweredResourceBinding &left, const LoweredResourceBinding &right) {
                    return left.bindingIndex < right.bindingIndex;
                });
                return result;
            }

            void collectStageInterface(Module &module,
                                                     const clang::FunctionDecl *entryMethod,
                                                     ShaderEntryKind entryKind,
                                                     const clang::CXXRecordDecl *shaderRecordDecl)
            {
                if (entryMethod == nullptr)
                {
                    return;
                }
                const std::unordered_map<std::string, clang::QualType> shaderTypeArguments = collectClassTypeTemplateArguments(shaderRecordDecl);

                for (const clang::ParmVarDecl *paramDecl : entryMethod->parameters())
                {
                    const BuiltinSemantic semantic = resolveEntryParameterSemantic(paramDecl, entryKind);
                    bool rejectedLegacyWaveAttr = false;
                    for (const std::string &rawAttribute : getAnnotationStrings(paramDecl))
                    {
                        if (rawAttribute == UGLC::CodeGen::mUGLAttributeWaveLaneIndexName ||
                            rawAttribute == UGLC::CodeGen::mUGLAttributeWaveLaneCountName)
                        {
                            addDiagnostic(
                                paramDecl->getLocation(),
                                "entry parameter attribute \"[[" + rawAttribute +
                                    "]]\" has been removed; call UGL::WaveGetLaneIndex() or UGL::WaveGetLaneCount() instead.");
                            rejectedLegacyWaveAttr = true;
                        }
                    }
                    if (!rejectedLegacyWaveAttr &&
                        entryKind == ShaderEntryKind::Compute &&
                        semantic.kind == BuiltinSemanticKind::None)
                    {
                        addDiagnostic(
                            paramDecl->getLocation(),
                            "compute entry parameter \"" + paramDecl->getNameAsString() +
                                "\" must declare an explicit compute builtin attribute "
                                "([[DispatchThreadID]], [[GroupThreadID]], [[GroupID]], or [[GroupIndex]]); "
                                "implicit stage_in lowering is not available in compute shaders.");
                    }
                    uint32_t location = 0;
                    if (semantic.kind == BuiltinSemanticKind::VertexInput)
                    {
                        location = semantic.index;
                    }

                    const clang::QualType parameterType = resolveClassTypeTemplateArgument(shaderTypeArguments, paramDecl->getType());
                    const clang::CXXRecordDecl *paramRecordDecl = recordDefinition(parameterType.getNonReferenceType()->getAsCXXRecordDecl());

                    module.reflection.stageInputs.push_back(StageIOBinding{
                        .name = paramDecl->getNameAsString(),
                        .type = ensureType(module, parameterType, paramDecl->getLocation()),
                        .semanticKind = semantic.kind,
                        .semanticIndex = semantic.index,
                        .location = location,
                        .index = static_cast<uint32_t>(module.reflection.stageInputs.size()),
                        .sourceLocation = makeSourceLocation(paramDecl->getLocation()),
                    });

                    if (paramRecordDecl != nullptr &&
                        (semantic.kind == BuiltinSemanticKind::StageInput ||
                         semantic.kind == BuiltinSemanticKind::VertexInput ||
                         semantic.kind == BuiltinSemanticKind::PixelLocalInput))
                    {
                        collectRecordStageIO(module, paramRecordDecl, module.reflection.stageInputs, false);
                        if (semantic.kind == BuiltinSemanticKind::PixelLocalInput)
                        {
                            collectPixelLocalInputAttachmentResources(module, entryMethod, paramDecl, paramRecordDecl);
                        }
                    }
                }

                const clang::QualType returnType = resolveClassTypeTemplateArgument(shaderTypeArguments, entryMethod->getReturnType());
                const clang::CXXRecordDecl *returnRecordDecl = recordDefinition(returnType.getNonReferenceType()->getAsCXXRecordDecl());
                if (returnRecordDecl != nullptr)
                {
                    if (entryKind == ShaderEntryKind::Fragment || entryKind == ShaderEntryKind::PixelLocal)
                    {
                        const UGLC::CodeGen::PixelLocalFieldAnalysis::RenderTargetWriteFieldAnalysis writeAnalysis =
                            UGLC::CodeGen::PixelLocalFieldAnalysis::collectRenderTargetWriteFieldAnalysis(entryMethod, returnRecordDecl);
                        if (entryKind == ShaderEntryKind::PixelLocal)
                        {
                            diagnosePixelLocalDepthWrites(entryMethod, returnRecordDecl, writeAnalysis);
                        }
                        if (writeAnalysis.conservativeAllWrites)
                        {
                            if (entryKind == ShaderEntryKind::PixelLocal)
                            {
                                addDiagnostic(entryMethod->getLocation(),
                                              "cannot determine the active framebuffer outputs for \"" + entryMethod->getNameAsString()
                                                  + "\".  UGLIR requires explicit framebuffer field writes before return. Analysis state: variables="
                                                  + std::to_string(writeAnalysis.renderTargetVariableCount)
                                                  + ", returned=" + std::to_string(writeAnalysis.returnedVariableCount)
                                                  + ", written=" + std::to_string(writeAnalysis.writtenVariableCount)
                                                  + ", unknownReturn=" + (writeAnalysis.sawUnknownRenderTargetReturn ? "true" : "false") + ".");
                                return;
                            }
                            collectRecordStageIO(module, returnRecordDecl, module.reflection.stageOutputs, true, nullptr);
                        }
                        else
                        {
                            const std::unordered_set<std::string> *activeOutputFields = &writeAnalysis.fields;
                            bool pruneUnwrittenColorOutputs = entryKind == ShaderEntryKind::PixelLocal;
                            if (!pruneUnwrittenColorOutputs)
                            {
                                const auto recordTypeArgs = collectClassTypeTemplateArguments(returnRecordDecl);
                                for (const clang::FieldDecl *fieldDecl : collectRecordFields(returnRecordDecl))
                                {
                                    const clang::QualType ft = resolveClassTypeTemplateArgument(recordTypeArgs, fieldDecl->getType());
                                    std::string fName = canonicalRecordName(ft);
                                    if (fName.empty())
                                    {
                                        fName = framebufferAttachmentNameFromDependentSpelling(typeSpelling(ft));
                                    }
                                    if (fName == UGLC::CodeGen::mUGLPixelLocalColorAttachmentName ||
                                        fName == UGLC::CodeGen::mUGLPixelLocalDepthAttachmentName)
                                    {
                                        pruneUnwrittenColorOutputs = true;
                                        break;
                                    }
                                }
                            }
                            collectRecordStageIO(module,
                                                 returnRecordDecl,
                                                 module.reflection.stageOutputs,
                                                 true,
                                                 activeOutputFields,
                                                 pruneUnwrittenColorOutputs);
                        }
                    }
                    else
                    {
                        collectRecordStageIO(module, returnRecordDecl, module.reflection.stageOutputs, true);
                    }
                }
            }

            BuiltinSemantic resolveEntryParameterSemantic(const clang::ParmVarDecl *paramDecl, ShaderEntryKind entryKind) const
            {
                if (paramDecl == nullptr)
                {
                    return {};
                }
                for (const std::string &rawAttribute : getAnnotationStrings(paramDecl))
                {
                    if (rawAttribute == UGLC::CodeGen::mUGLAttributeRenderEntityIDName)
                    {
                        return BuiltinSemantic{.kind = BuiltinSemanticKind::DrawEntityID};
                    }
                    if (rawAttribute == UGLC::CodeGen::mUGLAttributeRenderEntityInstanceIDName)
                    {
                        return BuiltinSemantic{.kind = BuiltinSemanticKind::DrawEntityInstanceID};
                    }
                    return builtinSemanticFromToken(rawAttribute);
                }
                const clang::CXXRecordDecl *paramRecordDecl = recordDefinition(paramDecl->getType().getNonReferenceType()->getAsCXXRecordDecl());
                if (entryKind == ShaderEntryKind::Fragment && paramRecordDecl != nullptr)
                {
                    return BuiltinSemantic{.kind = BuiltinSemanticKind::StageInput};
                }
                return {};
            }

            /** Appends Vulkan input-attachment resource reflection for pixel-local fields that are read by the entry. */
            void collectPixelLocalInputAttachmentResources(Module &module,
                                                                         const clang::FunctionDecl *entryMethod,
                                                                         const clang::ParmVarDecl *paramDecl,
                                                                         const clang::CXXRecordDecl *recordDecl)
            {
                recordDecl = recordDefinition(recordDecl);
                if (entryMethod == nullptr || paramDecl == nullptr || recordDecl == nullptr)
                {
                    return;
                }

                const std::unordered_set<std::string> readFields = UGLC::CodeGen::PixelLocalFieldAnalysis::collectPixelLocalReadFields(entryMethod, paramDecl);
                if (readFields.empty())
                {
                    return;
                }

                uint32_t inputAttachmentDescriptorSet = 0;
                for (const ResourceBinding &resource : module.reflection.resources)
                {
                    if (module.reflection.arguments.enabled)
                    {
                        if (resource.kind == ResourceKind::Texture || resource.kind == ResourceKind::StorageTexture ||
                            resource.kind == ResourceKind::Sampler)
                        {
                            inputAttachmentDescriptorSet = 1u;
                        }
                    }
                    else if (resource.kind != ResourceKind::InputAttachment)
                    {
                        inputAttachmentDescriptorSet = std::max<uint32_t>(inputAttachmentDescriptorSet, resource.bindGroupIndex + 1u);
                    }
                }

                uint32_t inputAttachmentIndex = 0;
                const std::unordered_map<std::string, clang::QualType> recordTypeArguments = collectClassTypeTemplateArguments(recordDecl);
                for (const clang::FieldDecl *fieldDecl : collectRecordFields(recordDecl))
                {
                    clang::QualType fieldType = resolveClassTypeTemplateArgument(recordTypeArguments, fieldDecl->getType());
                    std::string fieldTypeName = canonicalRecordName(fieldType);
                    if (fieldTypeName.empty())
                    {
                        fieldTypeName = framebufferAttachmentNameFromDependentSpelling(typeSpelling(fieldType));
                    }
                    if (fieldTypeName != UGLC::CodeGen::mUGLPixelLocalColorAttachmentName)
                    {
                        continue;
                    }
                    if (!readFields.contains(fieldDecl->getNameAsString()))
                    {
                        continue;
                    }

                    clang::QualType storedType = resolveTemplateTypeArgument(recordTypeArguments, fieldType, 0);
                    const TextureFormat textureFormat = textureFormatFromToken(extractTextureFormatToken(storedType.isNull() ? typeSpelling(fieldType) : typeSpelling(storedType)));
                    const std::string elementTypeName = ensureBuiltinTypeName(module,
                                                                              framebufferTextureFormatValueTypeName(textureFormat),
                                                                              fieldDecl->getLocation());
                    module.reflection.resources.push_back(ResourceBinding{
                        .name = paramDecl->getNameAsString() + "." + fieldDecl->getNameAsString(),
                        .kind = ResourceKind::InputAttachment,
                        .backing = ResourceBackingKind::InputAttachment,
                        .bindGroupIndex = inputAttachmentDescriptorSet,
                        .bindingIndex = inputAttachmentIndex,
                        .accessMode = AccessMode::Read,
                        .elementType = elementTypeName,
                        .arrayCount = 1,
                        .textureDimension = TextureDimension::Subpass,
                        .textureFormat = textureFormat,
                        .isMultisampled = false,
                        .inputAttachmentIndex = inputAttachmentIndex,
                        .resourceRole = ResourceRole::PixelLocalInput,
                        .visibleStages = {ShaderStage::Fragment},
                        .sourceLocation = makeSourceLocation(fieldDecl->getLocation()),
                    });
                    ++inputAttachmentIndex;
                }
            }

            DepthWritePattern resolveDepthWritePattern(const std::unordered_map<std::string, clang::QualType> &typeArguments,
                                                                     const clang::QualType &fieldType) const
            {
                const clang::QualType patternType = resolveTemplateTypeArgument(typeArguments, fieldType, 1);
                const std::string patternName = canonicalRecordName(patternType);
                if (patternName == UGLC::CodeGen::mUGLDepthStencilAttachmentWriteLess)
                {
                    return DepthWritePattern::Less;
                }
                if (patternName == UGLC::CodeGen::mUGLDepthStencilAttachmentWriteGreater)
                {
                    return DepthWritePattern::Greater;
                }
                return DepthWritePattern::Any;
            }

            void collectRecordStageIO(Module &module,
                                                    const clang::CXXRecordDecl *recordDecl,
                                                    std::vector<StageIOBinding> &bindings,
                                                    bool outputs,
                                                    const std::unordered_set<std::string> *activeOutputFields = nullptr,
                                                    bool pruneUnwrittenColorOutputs = true)
            {
                recordDecl = recordDefinition(recordDecl);
                if (recordDecl == nullptr)
                {
                    return;
                }
                uint32_t fieldIndex = 0;
                uint32_t colorIndex = 0;
                const std::unordered_map<std::string, clang::QualType> recordTypeArguments = collectClassTypeTemplateArguments(recordDecl);
                for (const clang::FieldDecl *fieldDecl : collectRecordFields(recordDecl))
                {
                    BuiltinSemantic semantic;
                    DepthWritePattern depthWritePattern = DepthWritePattern::Any;
                    uint32_t location = fieldIndex;
                    for (const std::string &rawAttribute : getAnnotationStrings(fieldDecl))
                    {
                        semantic = builtinSemanticFromToken(rawAttribute);
                        if (semantic.kind == BuiltinSemanticKind::Attribute)
                        {
                            location = semantic.index;
                        }
                        break;
                    }

                    clang::QualType fieldType = resolveClassTypeTemplateArgument(recordTypeArguments, fieldDecl->getType());
                    std::string fieldTypeName = canonicalRecordName(fieldType);
                    if (fieldTypeName.empty())
                    {
                        fieldTypeName = framebufferAttachmentNameFromDependentSpelling(typeSpelling(fieldType));
                    }
                    clang::QualType storedType = fieldType;
                    std::string storedTypeName;
                    if (isFramebufferAttachmentName(fieldTypeName))
                    {
                        storedType = resolveTemplateTypeArgument(recordTypeArguments, fieldType, 0);
                        const TextureFormat textureFormat = textureFormatFromToken(extractTextureFormatToken(storedType.isNull() ? typeSpelling(fieldType) : typeSpelling(storedType)));
                        storedTypeName = ensureBuiltinTypeName(module,
                                                               framebufferTextureFormatValueTypeName(textureFormat),
                                                               fieldDecl->getLocation());
                        if (fieldTypeName == UGLC::CodeGen::mUGLDepthAttachmentName)
                        {
                            semantic = BuiltinSemantic{.kind = BuiltinSemanticKind::Depth};
                            depthWritePattern = resolveDepthWritePattern(recordTypeArguments, fieldType);
                            location = 0;
                        }
                        else if (fieldTypeName == UGLC::CodeGen::mUGLPixelLocalDepthAttachmentName)
                        {
                            semantic = BuiltinSemantic{.kind = BuiltinSemanticKind::PixelLocalDepth};
                            location = 0;
                        }
                        else
                        {
                            semantic = BuiltinSemantic{
                                .kind = fieldTypeName == UGLC::CodeGen::mUGLPixelLocalColorAttachmentName
                                            ? BuiltinSemanticKind::PixelLocalColor
                                            : BuiltinSemanticKind::Color,
                            };
                            location = colorIndex++;
                        }
                    }
                    else if (semantic.kind == BuiltinSemanticKind::None && outputs)
                    {
                        semantic = BuiltinSemantic{.kind = BuiltinSemanticKind::Field};
                    }

                    if (outputs && activeOutputFields != nullptr && !activeOutputFields->contains(fieldDecl->getNameAsString()))
                    {
                        const bool isPrunableOutput = semantic.kind == BuiltinSemanticKind::Depth ||
                                                      semantic.kind == BuiltinSemanticKind::PixelLocalDepth ||
                                                      semantic.kind == BuiltinSemanticKind::PixelLocalColor;
                        if (pruneUnwrittenColorOutputs || isPrunableOutput)
                        {
                            ++fieldIndex;
                            continue;
                        }
                    }

                    bindings.push_back(StageIOBinding{
                        .name = fieldDecl->getNameAsString(),
                        .type = storedTypeName.empty() ? ensureType(module, storedType, fieldDecl->getLocation()) : storedTypeName,
                        .semanticKind = semantic.kind,
                        .depthWritePattern = depthWritePattern,
                        .semanticIndex = semantic.index,
                        .location = location,
                        .index = fieldIndex,
                        .sourceLocation = makeSourceLocation(fieldDecl->getLocation()),
                    });
                    ++fieldIndex;
                }
            }

            void diagnosePixelLocalDepthWrites(const clang::FunctionDecl *entryMethod,
                                                             const clang::CXXRecordDecl *returnRecordDecl,
                                                             const UGLC::CodeGen::PixelLocalFieldAnalysis::RenderTargetWriteFieldAnalysis &writeAnalysis)
            {
                returnRecordDecl = recordDefinition(returnRecordDecl);
                if (entryMethod == nullptr || returnRecordDecl == nullptr)
                {
                    return;
                }

                const std::unordered_map<std::string, clang::QualType> recordTypeArguments = collectClassTypeTemplateArguments(returnRecordDecl);
                for (const clang::FieldDecl *fieldDecl : collectRecordFields(returnRecordDecl))
                {
                    const bool writesField = writeAnalysis.conservativeAllWrites || writeAnalysis.fields.contains(fieldDecl->getNameAsString());
                    if (!writesField)
                    {
                        continue;
                    }

                    const clang::QualType fieldType = resolveClassTypeTemplateArgument(recordTypeArguments, fieldDecl->getType());
                    std::string fieldCanonicalName = canonicalRecordName(fieldType);
                    if (fieldCanonicalName.empty())
                    {
                        fieldCanonicalName = framebufferAttachmentNameFromDependentSpelling(typeSpelling(fieldType));
                    }
                    if (fieldCanonicalName != UGLC::CodeGen::mUGLDepthAttachmentName &&
                        fieldCanonicalName != UGLC::CodeGen::mUGLPixelLocalDepthAttachmentName)
                    {
                        continue;
                    }

                    addDiagnostic(fieldDecl->getLocation(),
                                  "IPixelLocalRenderClass::pixel() cannot write depth attachment field \"" + fieldDecl->getNameAsString()
                                      + "\". Write native depth from IRenderClass::fragment(), or store depth needed by later pixel-local passes in a PixelLocalColorAttachment field.");
                }
            }

            clang::QualType resolveTemplateTypeArgument(const std::unordered_map<std::string, clang::QualType> &typeArguments,
                                                                      const clang::QualType &type,
                                                                      unsigned index) const
            {
                clang::QualType argument = getTemplateTypeArgument(type, index);
                if (!argument.isNull())
                {
                    return resolveClassTypeTemplateArgument(typeArguments, argument);
                }

                argument = resolveDependentTypeAliasSpelling(typeArguments, extractTemplateArgumentSpelling(typeSpelling(type), index));
                return argument;
            }




            /** Returns the canonical primary template name for a class template specialization type. */
            std::string canonicalPrimaryTemplateName(const clang::QualType &type)
            {
                clang::QualType recordType = type.getNonReferenceType();
                if (recordType->isPointerType())
                {
                    recordType = recordType->getPointeeType().getNonReferenceType();
                }
                const clang::CXXRecordDecl *recordDecl = recordType->getAsCXXRecordDecl();
                const auto *specializationDecl = llvm::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>(recordDecl);
                if (specializationDecl == nullptr)
                {
                    specializationDecl = llvm::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>(recordDefinition(recordDecl));
                }
                if (specializationDecl == nullptr || specializationDecl->getSpecializedTemplate() == nullptr)
                {
                    return {};
                }
                return normalizeStdName(qualifiedName(specializationDecl->getSpecializedTemplate()->getTemplatedDecl()));
            }

            std::string ensureType(Module &module, const clang::QualType &type, clang::SourceLocation location)
            {
                if (type.isNull())
                {
                    return "void";
                }
                TypeLoweringScratch scratch;
                scratch.unqualifiedType = type.getNonReferenceType().getUnqualifiedType();
                scratch.canonicalValueType = scratch.unqualifiedType.getCanonicalType().getUnqualifiedType();
                scratch.spelledType = typeSpelling(scratch.unqualifiedType);
                scratch.canonicalName = canonicalRecordName(scratch.unqualifiedType);
                scratch.primaryTemplateName = canonicalPrimaryTemplateName(scratch.unqualifiedType);

                Type loweredType;
                loweredType.sourceLocation = makeSourceLocation(location);
                loweredType.role = typeRoleFromSourceTypeName(scratch.canonicalName, scratch.spelledType);

                std::string loweredName;
                if (ensureScalarType(module, location, scratch, loweredType, loweredName) ||
                    ensureAliasType(module, location, scratch, loweredType, loweredName) ||
                    ensureTemplateVectorMatrixType(module, location, scratch, loweredType, loweredName) ||
                    ensureArrayType(module, location, scratch, loweredType, loweredName) ||
                    ensureResourceType(module, location, scratch, loweredType, loweredName) ||
                    ensureRecordType(module, scratch, loweredType, loweredName))
                {
                    return loweredName;
                }

                loweredType.name = scratch.spelledType;
                loweredType.kind = TypeKind::Struct;
                addTypeIfMissing(module, loweredType);
                return loweredType.name;
            }

            bool ensureScalarType(Module &module, clang::SourceLocation location, const TypeLoweringScratch &scratch, Type &loweredType, std::string &loweredName)
            {
                const auto finish = [&](const char *name, TypeKind kind, ScalarKind scalar, uint32_t bits) -> bool {
                    loweredType.name = name;
                    loweredType.kind = kind;
                    loweredType.scalarKind = scalar;
                    loweredType.bitWidth = bits;
                    addTypeIfMissing(module, loweredType);
                    loweredName = loweredType.name;
                    return true;
                };
                const clang::QualType &canonicalValueType = scratch.canonicalValueType;
                if (canonicalValueType->isVoidType())
                {
                    return finish("void", TypeKind::Void, ScalarKind::None, 0u);
                }
                if (canonicalValueType->isBooleanType())
                {
                    return finish("bool", TypeKind::Bool, ScalarKind::Bool, 1u);
                }
                if (canonicalValueType->isEnumeralType())
                {
                    const auto *enumType = canonicalValueType->getAs<clang::EnumType>();
                    const clang::QualType underlyingType = enumType != nullptr && enumType->getDecl() != nullptr
                                                               ? enumType->getDecl()->getIntegerType()
                                                               : clang::QualType();
                    if (!underlyingType.isNull() && underlyingType->isIntegerType())
                    {
                        if (mContext.getTypeSize(underlyingType) != 32u)
                        {
                            addDiagnostic(location, "UGLIR requires 32-bit enum underlying integer types; \"" + scratch.spelledType + "\" is not supported.");
                        }
                        return underlyingType->isUnsignedIntegerType()
                            ? finish("u32", TypeKind::UInt, ScalarKind::UInt, 32u)
                            : finish("i32", TypeKind::Int, ScalarKind::Int, 32u);
                    }
                    return finish("i32", TypeKind::Int, ScalarKind::Int, 32u);
                }
                if (canonicalValueType->isUnsignedIntegerType() || canonicalValueType->isSignedIntegerType())
                {
                    if (mContext.getTypeSize(canonicalValueType) != 32u)
                    {
                        addDiagnostic(location, "UGLIR requires 32-bit integer values; implicit narrowing of type \"" + scratch.spelledType + "\" is not supported.");
                    }
                    return canonicalValueType->isUnsignedIntegerType()
                        ? finish("u32", TypeKind::UInt, ScalarKind::UInt, 32u)
                        : finish("i32", TypeKind::Int, ScalarKind::Int, 32u);
                }
                if (canonicalValueType->isFloatingType())
                {
                    if (mContext.getTypeSize(canonicalValueType) != 32u)
                    {
                        addDiagnostic(location, "UGLIR requires 32-bit built-in floating-point values; implicit narrowing of type \"" + scratch.spelledType + "\" is not supported.");
                    }
                    return finish("f32", TypeKind::Float, ScalarKind::Float, 32u);
                }
                if (scratch.spelledType == "UGL::half" || scratch.spelledType == "half" || scratch.canonicalName == "UGL::half")
                {
                    return finish("f16", TypeKind::Half, ScalarKind::Half, 16u);
                }
                return false;
            }

            bool ensureAliasType(Module &module, clang::SourceLocation location, TypeLoweringScratch &scratch, Type &loweredType, std::string &loweredName)
            {
                if (loweredType.role == TypeRole::SwizzleProxy)
                {
                    if (const clang::QualType dest = getTemplateTypeArgument(scratch.unqualifiedType, 0); !dest.isNull())
                    {
                        loweredName = ensureType(module, dest, location);
                        return true;
                    }
                }
                if (parseVectorAlias(scratch.spelledType, scratch.vectorElementType, scratch.vectorWidth))
                {
                    loweredType.name = scratch.spelledType.starts_with("UGL::") ? scratch.spelledType.substr(5) : scratch.spelledType;
                    loweredType.kind = TypeKind::Vector;
                    loweredType.scalarKind = scalarKindFromTypeName(scratch.vectorElementType);
                    loweredType.elementType = scratch.vectorElementType;
                    loweredType.bitWidth = bitWidthForScalarKind(loweredType.scalarKind);
                    loweredType.vectorWidth = scratch.vectorWidth;
                    addTypeIfMissing(module, loweredType);
                    loweredName = loweredType.name;
                    return true;
                }
                if (parseMatrixAlias(scratch.spelledType, scratch.matrixAlias) || parseMatrixTemplateSpelling(scratch.spelledType, scratch.matrixAlias))
                {
                    loweredType.name = scratch.matrixAlias.canonicalName;
                    loweredType.kind = TypeKind::Matrix;
                    loweredType.scalarKind = scratch.matrixAlias.scalarKind;
                    loweredType.elementType = scratch.matrixAlias.elementType;
                    loweredType.bitWidth = bitWidthForScalarKind(scratch.matrixAlias.scalarKind);
                    loweredType.matrixRows = scratch.matrixAlias.rows;
                    loweredType.matrixColumns = scratch.matrixAlias.columns;
                    addTypeIfMissing(module, loweredType);
                    loweredName = loweredType.name;
                    return true;
                }
                return false;
            }

            bool ensureTemplateVectorMatrixType(Module &module, clang::SourceLocation location, const TypeLoweringScratch &scratch, Type &loweredType, std::string &loweredName)
            {
                if (const auto encoded = parseEncodedUGLVectorSpecialization(scratch.canonicalName);
                    scratch.primaryTemplateName == "UGL::Vector" || encoded.has_value())
                {
                    std::string elementType = ensureType(module, getTemplateTypeArgument(scratch.unqualifiedType, 0), location);
                    ScalarKind kind = scalarKindFromTypeName(elementType);
                    auto width = getTemplateUnsignedIntegerArgument(scratch.unqualifiedType, 1);
                    if ((kind == ScalarKind::None || !width.has_value()) && encoded.has_value())
                    {
                        kind = encoded->scalarKind;
                        elementType = scalarIRTypeName(kind);
                        width = encoded->width;
                    }
                    if (kind != ScalarKind::None && width.has_value() && *width >= 2u && *width <= 4u)
                    {
                        loweredType.name = makeVectorTypeName(kind, *width);
                        loweredType.kind = TypeKind::Vector;
                        loweredType.scalarKind = kind;
                        loweredType.elementType = elementType;
                        loweredType.bitWidth = bitWidthForScalarKind(kind);
                        loweredType.vectorWidth = *width;
                        addTypeIfMissing(module, loweredType);
                        loweredName = loweredType.name;
                        return true;
                    }
                }
                if (const auto encoded = parseEncodedUGLMatrixSpecialization(scratch.canonicalName);
                    scratch.primaryTemplateName == "UGL::Matrix" || encoded.has_value())
                {
                    std::string elementType = ensureType(module, getTemplateTypeArgument(scratch.unqualifiedType, 0), location);
                    ScalarKind kind = scalarKindFromTypeName(elementType);
                    auto rows = getTemplateUnsignedIntegerArgument(scratch.unqualifiedType, 1);
                    auto cols = getTemplateUnsignedIntegerArgument(scratch.unqualifiedType, 2);
                    if ((kind == ScalarKind::None || !rows.has_value() || !cols.has_value()) && encoded.has_value())
                    {
                        kind = encoded->scalarKind;
                        elementType = scalarIRTypeName(kind);
                        rows = encoded->rows;
                        cols = encoded->columns;
                    }
                    if (kind != ScalarKind::None && rows.has_value() && cols.has_value() && *rows >= 2u && *rows <= 4u && *cols >= 2u && *cols <= 4u)
                    {
                        loweredType.name = scalarTypeName(kind) + std::to_string(*cols) + "x" + std::to_string(*rows);
                        loweredType.kind = TypeKind::Matrix;
                        loweredType.scalarKind = kind;
                        loweredType.elementType = elementType;
                        loweredType.bitWidth = bitWidthForScalarKind(kind);
                        loweredType.matrixRows = *rows;
                        loweredType.matrixColumns = *cols;
                        addTypeIfMissing(module, loweredType);
                        loweredName = loweredType.name;
                        return true;
                    }
                }
                return false;
            }

            /** Lowers std::array, eastl::array, and built-in C++ array types; returns false when the type is not an array. */
            bool ensureArrayType(Module &module, clang::SourceLocation location, const TypeLoweringScratch &scratch, Type &loweredType, std::string &loweredName)
            {
                const clang::QualType &unqualifiedType = scratch.unqualifiedType;
                const std::string &spelledType = scratch.spelledType;
                const std::string &primaryTemplateName = scratch.primaryTemplateName;
                if (primaryTemplateName == "std::array" || primaryTemplateName == "eastl::array")
                {
                    loweredType.name = spelledType;
                    loweredType.kind = TypeKind::Array;
                    loweredType.elementType = ensureType(module, getTemplateTypeArgument(unqualifiedType, 0), location);
                    loweredType.arrayCount = getTemplateUnsignedIntegerArgument(unqualifiedType, 1).value_or(0);
                    addTypeIfMissing(module, loweredType);
                    loweredName = loweredType.name;
                    return true;
                }

                if (const clang::ArrayType *arrayType = mContext.getAsArrayType(unqualifiedType))
                {
                    loweredType.name = spelledType;
                    loweredType.kind = TypeKind::Array;
                    loweredType.elementType = ensureType(module, arrayType->getElementType(), location);
                    if (const auto *constantArrayType = llvm::dyn_cast<clang::ConstantArrayType>(arrayType))
                    {
                        loweredType.arrayCount = static_cast<uint32_t>(constantArrayType->getSize().getZExtValue());
                    }
                    addTypeIfMissing(module, loweredType);
                    loweredName = loweredType.name;
                    return true;
                }
                return false;
            }

            /** Lowers buffer, texture, sampler, group-shared, bind-group handle, and RenderSet handle types; returns false otherwise. */
            bool ensureResourceType(Module &module, clang::SourceLocation location, const TypeLoweringScratch &scratch, Type &loweredType, std::string &loweredName)
            {
                const clang::QualType &unqualifiedType = scratch.unqualifiedType;
                const clang::QualType &canonicalValueType = scratch.canonicalValueType;
                const std::string &spelledType = scratch.spelledType;
                const std::string &canonicalName = !scratch.canonicalName.empty() ? scratch.canonicalName : scratch.primaryTemplateName;
                if (isSupportedBufferResourceName(canonicalName))
                {
                    loweredType.name = module.reflection.arguments.enabled ? typeSpelling(canonicalValueType) : spelledType;
                    loweredType.kind = TypeKind::Buffer;
                    loweredType.resourceKind = canonicalName == UGLC::CodeGen::mUGLShaderUniformBufferName ? ResourceKind::UniformBuffer : ResourceKind::StorageBuffer;
                    loweredType.elementType = ensureType(module, getTemplateTypeArgument(unqualifiedType, 0), location);
                    loweredType.accessMode = canonicalName == UGLC::CodeGen::mUGLShaderRWStructuredBufferName ? AccessMode::ReadWrite : AccessMode::Read;
                    addTypeIfMissing(module, loweredType);
                    loweredName = loweredType.name;
                    return true;
                }

                if (isSampledTextureResourceName(canonicalName) || isStorageTextureResourceName(canonicalName))
                {
                    loweredType.name = module.reflection.arguments.enabled ? typeSpelling(canonicalValueType) : spelledType;
                    loweredType.kind = TypeKind::Texture;
                    const clang::QualType textureElementType = getTemplateTypeArgument(unqualifiedType, 0);
                    const TextureFormat textureFormat = textureFormatFromToken(extractTextureFormatToken(textureElementType.isNull() ? spelledType : typeSpelling(textureElementType)));
                    loweredType.resourceKind = isStorageTextureResourceName(canonicalName) ? ResourceKind::StorageTexture : ResourceKind::Texture;
                    loweredType.elementType = textureFormat != TextureFormat::Unknown
                                                ? ensureBuiltinTypeName(module, textureFormatValueTypeName(textureFormat), location)
                                                : ensureType(module, textureElementType, location);
                    loweredType.accessMode = isStorageTextureResourceName(canonicalName) ? AccessMode::ReadWrite : AccessMode::Read;
                    loweredType.textureDimension = textureDimensionForResourceName(canonicalName);
                    loweredType.textureFormat = textureFormat;
                    addTypeIfMissing(module, loweredType);
                    loweredName = loweredType.name;
                    return true;
                }

                if (isSamplerResourceName(canonicalName))
                {
                    loweredType.name = module.reflection.arguments.enabled ? typeSpelling(canonicalValueType) : spelledType;
                    loweredType.kind = TypeKind::Sampler;
                    loweredType.resourceKind = ResourceKind::Sampler;
                    addTypeIfMissing(module, loweredType);
                    loweredName = loweredType.name;
                    return true;
                }

                if (isGroupSharedName(canonicalName))
                {
                    loweredType.name = spelledType;
                    loweredType.kind = TypeKind::Workgroup;
                    loweredType.elementType = ensureType(module, getTemplateTypeArgument(unqualifiedType, 0), location);
                    addTypeIfMissing(module, loweredType);
                    loweredName = loweredType.name;
                    return true;
                }

                if (isBindGroupHandleName(canonicalName) || isRenderSetHandleName(canonicalName) || isRenderSetViewHandleName(canonicalName))
                {
                    loweredType.name = spelledType;
                    loweredType.kind = TypeKind::Resource;
                    loweredType.role = TypeRole::ImplementationOnly;
                    loweredType.elementType = ensureType(module, getTemplateTypeArgument(unqualifiedType, 0), location);
                    addTypeIfMissing(module, loweredType);
                    loweredName = loweredType.name;
                    return true;
                }
                return false;
            }

            /** Lowers a C++ record type as a vector, matrix, or struct and registers its shader fields; returns false when the type has no record definition. */
            bool ensureRecordType(Module &module, TypeLoweringScratch &scratch, Type &loweredType, std::string &loweredName)
            {
                const clang::QualType &unqualifiedType = scratch.unqualifiedType;
                const std::string &spelledType = scratch.spelledType;
                const std::string &canonicalName = scratch.canonicalName;
                std::string &vectorElementType = scratch.vectorElementType;
                uint32_t &vectorWidth = scratch.vectorWidth;
                ParsedMatrixAlias &matrixAlias = scratch.matrixAlias;
                const clang::CXXRecordDecl *rawRecordDecl = unqualifiedType->getAsCXXRecordDecl();
                const clang::CXXRecordDecl *recordDecl = recordDefinition(rawRecordDecl);
                if (recordDecl == nullptr)
                {
                    return false;
                }
                const std::string recordSymbolName = makeUGLIRRecordSymbolName(*(rawRecordDecl == nullptr ? recordDecl : rawRecordDecl));
                const TypeRole recordRole = typeRoleFromSourceTypeName(canonicalName, spelledType, recordSymbolName);
                if (recordRole != TypeRole::Value ||
                    isDerivedFromUGLBase(mSourceManager, recordDecl, UGLC::CodeGen::mUGLRenderSetBaseName))
                {
                    loweredType.role = recordRole == TypeRole::Value ? TypeRole::ImplementationOnly : recordRole;
                }
                if (parseVectorAlias(recordSymbolName, vectorElementType, vectorWidth))
                {
                    loweredType.name = recordSymbolName.starts_with("UGL::") ? recordSymbolName.substr(5) : recordSymbolName;
                    loweredType.kind = TypeKind::Vector;
                    loweredType.scalarKind = scalarKindFromTypeName(vectorElementType);
                    loweredType.elementType = vectorElementType;
                    loweredType.bitWidth = bitWidthForScalarKind(loweredType.scalarKind);
                    loweredType.vectorWidth = vectorWidth;
                    addTypeIfMissing(module, loweredType);
                    loweredName = loweredType.name;
                    return true;
                }
                if (parseMatrixTemplateSpelling(recordSymbolName, matrixAlias))
                {
                    loweredType.name = matrixAlias.canonicalName;
                    loweredType.kind = TypeKind::Matrix;
                    loweredType.scalarKind = matrixAlias.scalarKind;
                    loweredType.elementType = matrixAlias.elementType;
                    loweredType.bitWidth = bitWidthForScalarKind(matrixAlias.scalarKind);
                    loweredType.matrixRows = matrixAlias.rows;
                    loweredType.matrixColumns = matrixAlias.columns;
                    addTypeIfMissing(module, loweredType);
                    loweredName = loweredType.name;
                    return true;
                }
                if (const std::optional<EncodedUGLVectorSpecialization> encodedVector = parseEncodedUGLVectorSpecialization(recordSymbolName))
                {
                    const std::string elementType = scalarIRTypeName(encodedVector->scalarKind);
                    loweredType.name = makeVectorTypeName(encodedVector->scalarKind, encodedVector->width);
                    loweredType.kind = TypeKind::Vector;
                    loweredType.scalarKind = encodedVector->scalarKind;
                    loweredType.elementType = elementType;
                    loweredType.bitWidth = bitWidthForScalarKind(encodedVector->scalarKind);
                    loweredType.vectorWidth = encodedVector->width;
                    addTypeIfMissing(module, loweredType);
                    loweredName = loweredType.name;
                    return true;
                }
                if (const std::optional<EncodedUGLMatrixSpecialization> encodedMatrix = parseEncodedUGLMatrixSpecialization(recordSymbolName))
                {
                    const std::string elementType = scalarIRTypeName(encodedMatrix->scalarKind);
                    const std::string scalarName = scalarTypeName(encodedMatrix->scalarKind);
                    loweredType.name = scalarName + std::to_string(encodedMatrix->columns) + "x" + std::to_string(encodedMatrix->rows);
                    loweredType.kind = TypeKind::Matrix;
                    loweredType.scalarKind = encodedMatrix->scalarKind;
                    loweredType.elementType = elementType;
                    loweredType.bitWidth = bitWidthForScalarKind(encodedMatrix->scalarKind);
                    loweredType.matrixRows = encodedMatrix->rows;
                    loweredType.matrixColumns = encodedMatrix->columns;
                    addTypeIfMissing(module, loweredType);
                    loweredName = loweredType.name;
                    return true;
                }

                loweredType.name = recordSymbolName;
                loweredType.kind = TypeKind::Struct;
                if (recordDecl->isUnion() &&
                    !recordSymbolName.starts_with("UGL::") &&
                    !recordSymbolName.starts_with("glm::") &&
                    !recordSymbolName.starts_with("std::"))
                {
                    addDiagnostic(recordDecl->getLocation(), "union type \"" + recordSymbolName + "\" is not supported in UGLIR shader lowering.");
                    addTypeIfMissing(module, loweredType);
                    loweredName = loweredType.name;
                    return true;
                }
                if (canonicalName == "UGL::Color" && loweredType.role != TypeRole::Value)
                {
                    // Clear-color metadata belongs to the host and has no shader value fields.
                    addTypeIfMissing(module, loweredType);
                    loweredName = loweredType.name;
                    return true;
                }
                if (const Type *existing = findModuleType(module, recordSymbolName);
                    existing != nullptr && !(existing->kind == TypeKind::Struct && existing->fields.empty()))
                {
                    loweredName = recordSymbolName;
                    return true;
                }
                lowerRecordFields(module, recordDecl, loweredType);
                addTypeIfMissing(module, loweredType);
                loweredName = loweredType.name;
                return true;
            }

            /** Appends the shader-visible fields of a non-null record definition to loweredType, assigning semantics, locations, and packed offsets. */
            void lowerRecordFields(Module &module, const clang::CXXRecordDecl *recordDecl, Type &loweredType)
            {
                const std::unordered_map<std::string, clang::QualType> recordTypeArguments = collectClassTypeTemplateArguments(recordDecl);
                uint32_t shaderFieldOffset = 0u;
                const std::vector<const clang::FieldDecl *> recordFields = collectRecordFields(recordDecl);
                for (uint32_t fieldIndex = 0; fieldIndex < recordFields.size(); ++fieldIndex)
                {
                    const clang::FieldDecl *fieldDecl = recordFields[fieldIndex];
                    BuiltinSemantic semantic;
                    uint32_t fieldLocation = 0;
                    for (const std::string &rawAttribute : getAnnotationStrings(fieldDecl))
                    {
                        semantic = builtinSemanticFromToken(rawAttribute);
                        if (semantic.kind == BuiltinSemanticKind::Attribute)
                        {
                            fieldLocation = semantic.index;
                        }
                        break;
                    }
                    if (semantic.kind == BuiltinSemanticKind::Position)
                    {
                        fieldLocation = 0;
                    }
                    const clang::QualType fieldType = resolveClassTypeTemplateArgument(recordTypeArguments, fieldDecl->getType());
                    std::string fieldCanonicalName = canonicalRecordName(fieldType);
                    if (fieldCanonicalName.empty())
                    {
                        fieldCanonicalName = framebufferAttachmentNameFromDependentSpelling(typeSpelling(fieldType));
                    }
                    std::string fieldTypeName;
                    DepthWritePattern depthWritePattern = DepthWritePattern::Any;
                    if (isFramebufferAttachmentName(fieldCanonicalName))
                    {
                        const clang::QualType elementType = resolveTemplateTypeArgument(recordTypeArguments, fieldType, 0);
                        const TextureFormat textureFormat = textureFormatFromToken(extractTextureFormatToken(elementType.isNull() ? typeSpelling(fieldType) : typeSpelling(elementType)));
                        fieldTypeName = ensureBuiltinTypeName(module,
                                                              framebufferTextureFormatValueTypeName(textureFormat),
                                                              fieldDecl->getLocation());
                        if (fieldCanonicalName == UGLC::CodeGen::mUGLDepthAttachmentName)
                        {
                            semantic = BuiltinSemantic{.kind = BuiltinSemanticKind::Depth};
                            depthWritePattern = resolveDepthWritePattern(recordTypeArguments, fieldType);
                        }
                        else if (fieldCanonicalName == UGLC::CodeGen::mUGLPixelLocalDepthAttachmentName)
                        {
                            semantic = BuiltinSemantic{.kind = BuiltinSemanticKind::PixelLocalDepth};
                        }
                        else if (semantic.kind == BuiltinSemanticKind::None)
                        {
                            semantic = BuiltinSemantic{
                                .kind = fieldCanonicalName == UGLC::CodeGen::mUGLPixelLocalColorAttachmentName
                                            ? BuiltinSemanticKind::PixelLocalColor
                                            : BuiltinSemanticKind::Color,
                            };
                        }
                    }
                    const std::string loweredFieldTypeName = fieldTypeName.empty() ? ensureType(module, fieldType, fieldDecl->getLocation()) : fieldTypeName;
                    const Type *loweredFieldType = findModuleType(module, loweredFieldTypeName);
                    if (!module.reflection.arguments.enabled && loweredFieldType != nullptr &&
                        (loweredFieldType->kind == TypeKind::Resource ||
                         loweredFieldType->kind == TypeKind::Buffer ||
                         loweredFieldType->kind == TypeKind::Texture ||
                         loweredFieldType->kind == TypeKind::Sampler))
                    {
                        continue;
                    }
                    const StorageLayoutInfo fieldLayout = computeStorageLayout(module, loweredFieldTypeName);
                    const uint32_t explicitFieldAlign = static_cast<uint32_t>(fieldDecl->getMaxAlignment()) / 8u;
                    const uint32_t fieldAlign = std::max<uint32_t>({1u, fieldLayout.alignment, explicitFieldAlign});
                    shaderFieldOffset = (shaderFieldOffset + fieldAlign - 1u) & ~(fieldAlign - 1u);
                    const uint32_t fieldOffset = shaderFieldOffset;
                    shaderFieldOffset += fieldLayout.byteSize;
                    loweredType.fields.push_back(TypeField{
                        .name = fieldDecl->getNameAsString(),
                        .type = loweredFieldTypeName,
                        .semanticKind = semantic.kind,
                        .depthWritePattern = depthWritePattern,
                        .semanticIndex = semantic.index,
                        .location = fieldLocation,
                        .offset = fieldOffset,
                        .sourceLocation = makeSourceLocation(fieldDecl->getLocation()),
                    });
                }
            }

            std::string ensureBuiltinTypeName(Module &module, const std::string &typeName, clang::SourceLocation location)
            {
                const SourceLocation sourceLocation = makeSourceLocation(location);
                auto registerScalar = [&](const char *name, TypeKind kind, ScalarKind scalar, uint32_t bits) -> std::string
                {
                    addTypeIfMissing(module, Type{.name = name, .kind = kind, .scalarKind = scalar, .bitWidth = bits, .sourceLocation = sourceLocation});
                    return name;
                };
                if (typeName == "void")
                {
                    return registerScalar("void", TypeKind::Void, ScalarKind::None, 0u);
                }
                if (typeName == "bool")
                {
                    return registerScalar("bool", TypeKind::Bool, ScalarKind::Bool, 1u);
                }
                if (typeName == "int" || typeName == "i32")
                {
                    return registerScalar("i32", TypeKind::Int, ScalarKind::Int, 32u);
                }
                if (typeName == "uint" || typeName == "u32")
                {
                    return registerScalar("u32", TypeKind::UInt, ScalarKind::UInt, 32u);
                }
                if (typeName == "float" || typeName == "f32")
                {
                    return registerScalar("f32", TypeKind::Float, ScalarKind::Float, 32u);
                }
                if (typeName == "half" || typeName == "f16")
                {
                    return registerScalar("f16", TypeKind::Half, ScalarKind::Half, 16u);
                }

                std::string elementType;
                uint32_t width = 0;
                if (parseVectorAlias(typeName, elementType, width))
                {
                    const ScalarKind scalar = scalarKindFromTypeName(elementType);
                    addTypeIfMissing(module, Type{
                        .name = typeName,
                        .kind = TypeKind::Vector,
                        .scalarKind = scalar,
                        .bitWidth = bitWidthForScalarKind(scalar),
                        .elementType = elementType,
                        .vectorWidth = width,
                        .sourceLocation = sourceLocation,
                    });
                    return typeName;
                }

                addTypeIfMissing(module, Type{.name = typeName, .kind = TypeKind::Struct, .sourceLocation = sourceLocation});
                return typeName;
            }

            std::string ensureFunctionTypeName(FunctionLoweringState &state, const clang::QualType &type, clang::SourceLocation location)
            {
                if (state.module == nullptr)
                {
                    return "void";
                }
                const clang::QualType resolvedType = resolveClassTypeTemplateArgument(state.typeTemplateQualTypesByName, type);
                std::string typeName = ensureType(*state.module, resolvedType, location);
                if (const auto typeArgumentIter = state.typeTemplateArgumentsByName.find(typeName); typeArgumentIter != state.typeTemplateArgumentsByName.end())
                {
                    typeName = typeArgumentIter->second;
                }
                if (typeName == "int" || typeName == "uint" || typeName == "float" || typeName == "half")
                {
                    return ensureBuiltinTypeName(*state.module, typeName, location);
                }
                return typeName;
            }

            clang::QualType shaderParameterType(const clang::ParmVarDecl *paramDecl) const
            {
                if (paramDecl == nullptr)
                {
                    return {};
                }
                auto tryConstantArray = [&](clang::QualType candidate) -> clang::QualType
                {
                    if (candidate.isNull())
                    {
                        return {};
                    }
                    if (const auto *decayedType = candidate->getAs<clang::DecayedType>())
                    {
                        candidate = decayedType->getOriginalType();
                    }
                    const clang::ArrayType *arrayType = mContext.getAsArrayType(candidate.getNonReferenceType());
                    return (arrayType != nullptr && llvm::isa<clang::ConstantArrayType>(arrayType)) ? candidate : clang::QualType{};
                };
                if (const clang::TypeSourceInfo *sourceInfo = paramDecl->getTypeSourceInfo())
                {
                    if (const clang::QualType arrayType = tryConstantArray(sourceInfo->getType()); !arrayType.isNull())
                    {
                        return arrayType;
                    }
                }
                if (const clang::QualType arrayType = tryConstantArray(paramDecl->getOriginalType()); !arrayType.isNull())
                {
                    return arrayType;
                }
                return paramDecl->getType();
            }

            void normalizeConstructInfo(FunctionLoweringState &state, Expression &expression, clang::SourceLocation location)
            {
                expression.constructInfo = {};
                if (state.module == nullptr || expression.kind != ExpressionKind::Construct)
                {
                    return;
                }
                if (expression.operands.size() == 1u && isWorkgroupWrapperTypeName(*state.module, expression.type))
                {
                    Expression unwrapped = std::move(expression.operands.front());
                    expression = std::move(unwrapped);
                    return;
                }

                const Type *targetType = findTypeByName(*state.module, expression.type);
                if (targetType != nullptr && targetType->kind == TypeKind::Struct)
                {
                    expression.constructInfo.kind = ConstructKind::Aggregate;
                    return;
                }

                ScalarKind targetScalarKind = ScalarKind::None;
                uint32_t targetComponentCount = 0;
                if (!describeConstructValueShape(*state.module, expression.type, targetScalarKind, targetComponentCount))
                {
                    return;
                }

                expression.constructInfo.targetScalarKind = targetScalarKind;
                expression.constructInfo.targetComponentCount = targetComponentCount;

                if (expression.operands.empty())
                {
                    return;
                }

                if (targetComponentCount <= 1u)
                {
                    if (expression.operands.size() != 1u)
                    {
                        addDiagnostic(location, "scalar construction received more than one operand.");
                        return;
                    }
                    ScalarKind sourceScalarKind = ScalarKind::None;
                    uint32_t sourceComponentCount = 0;
                    (void)describeConstructValueShape(*state.module, expression.operands.front().type, sourceScalarKind, sourceComponentCount);
                    expression.constructInfo.kind = ConstructKind::ScalarConvert;
                    expression.constructInfo.components.push_back(ConstructComponent{
                        .operandIndex = 0,
                        .sourceComponentIndex = 0,
                        .sourceScalarKind = sourceScalarKind,
                        .targetScalarKind = targetScalarKind,
                        .sourceIsVector = sourceComponentCount > 1u,
                    });
                    return;
                }

                if (expression.operands.size() == 1u)
                {
                    ScalarKind sourceScalarKind = ScalarKind::None;
                    uint32_t sourceComponentCount = 0;
                    if (!describeConstructValueShape(*state.module, expression.operands.front().type, sourceScalarKind, sourceComponentCount))
                    {
                        addDiagnostic(location, "vector construction received an operand with unsupported value type \"" + expression.operands.front().type + "\".");
                        return;
                    }
                    if (sourceComponentCount <= 1u)
                    {
                        expression.constructInfo.kind = ConstructKind::VectorSplat;
                        expression.constructInfo.components.push_back(ConstructComponent{
                            .operandIndex = 0,
                            .sourceComponentIndex = 0,
                            .sourceScalarKind = sourceScalarKind,
                            .targetScalarKind = targetScalarKind,
                            .sourceIsVector = false,
                        });
                        return;
                    }
                }

                expression.constructInfo.kind = ConstructKind::VectorFromComponents;
                uint32_t emittedComponentCount = 0;
                for (uint32_t operandIndex = 0; operandIndex < expression.operands.size(); ++operandIndex)
                {
                    const Expression &operand = expression.operands[operandIndex];
                    ScalarKind sourceScalarKind = ScalarKind::None;
                    uint32_t sourceComponentCount = 0;
                    if (!describeConstructValueShape(*state.module, operand.type, sourceScalarKind, sourceComponentCount))
                    {
                        addDiagnostic(location, "vector construction received an operand with unsupported value type \"" + operand.type + "\".");
                        return;
                    }
                    for (uint32_t sourceComponentIndex = 0; sourceComponentIndex < sourceComponentCount; ++sourceComponentIndex)
                    {
                        expression.constructInfo.components.push_back(ConstructComponent{
                            .operandIndex = operandIndex,
                            .sourceComponentIndex = sourceComponentIndex,
                            .sourceScalarKind = sourceScalarKind,
                            .targetScalarKind = targetScalarKind,
                            .sourceIsVector = sourceComponentCount > 1u,
                        });
                        ++emittedComponentCount;
                    }
                }

                if (emittedComponentCount != targetComponentCount)
                {
                    addDiagnostic(location, "vector construction received " + std::to_string(emittedComponentCount) +
                                                " scalar components for target type \"" + expression.type + "\".");
                }
            }

            bool isWorkgroupTypeName(const Module &module, const std::string &typeName) const
            {
                const Type *typePtr = findModuleType(module, typeName);
                if (typePtr == nullptr)
                {
                    return false;
                }
                if (typePtr->kind == TypeKind::Workgroup)
                {
                    return true;
                }
                return typePtr->kind == TypeKind::Array && isWorkgroupTypeName(module, typePtr->elementType);
            }

            bool isResourceLikeHelperParameterType(const Module &module, const std::string &typeName) const
            {
                if (typeName == "resource_selector")
                {
                    return true;
                }
                if (const Type *typePtr = findModuleType(module, typeName); typePtr != nullptr)
                {
                    if (module.reflection.arguments.enabled &&
                        (typePtr->kind == TypeKind::Buffer || typePtr->kind == TypeKind::Texture || typePtr->kind == TypeKind::Sampler))
                    {
                        return false;
                    }
                    return typePtr->kind == TypeKind::Resource ||
                           typePtr->kind == TypeKind::Buffer ||
                           typePtr->kind == TypeKind::Texture ||
                           typePtr->kind == TypeKind::Sampler;
                }
                return false;
            }

            std::optional<std::string> collectErasedResourceSelectorPath(FunctionLoweringState &state, const clang::Expr *expr) const
            {
                if (expr == nullptr)
                {
                    return std::nullopt;
                }

                const clang::Expr *current = expr->IgnoreParenImpCasts();
                if (const auto *operatorCall = llvm::dyn_cast<clang::CXXOperatorCallExpr>(current);
                    operatorCall != nullptr && operatorCall->getOperator() == clang::OO_Arrow && operatorCall->getNumArgs() == 1)
                {
                    return collectErasedResourceSelectorPath(state, operatorCall->getArg(0));
                }

                if (const auto *thisExpr = llvm::dyn_cast<clang::CXXThisExpr>(current))
                {
                    if (!thisExpr->isImplicit() && state.module != nullptr && !state.module->reflection.arguments.enabled &&
                        mSourceManager.isWrittenInMainFile(mSourceManager.getExpansionLoc(thisExpr->getLocation())))
                    {
                        return std::nullopt;
                    }
                    if (state.module != nullptr && state.module->reflection.arguments.enabled)
                    {
                        const auto *recordDecl = thisExpr->getType()->getPointeeType()->getAsCXXRecordDecl();
                        if (recordDecl == nullptr || makeUGLIRRecordSymbolName(*recordDecl) != state.module->reflection.shaderClassName)
                        {
                            return std::nullopt;
                        }
                    }
                    return std::string();
                }

                if (const auto *declRef = llvm::dyn_cast<clang::DeclRefExpr>(current))
                {
                    const clang::ValueDecl *valueDecl = declRef->getDecl();
                    const auto substitutionIter = state.valueSubstitutions.find(valueDecl);
                    if (substitutionIter != state.valueSubstitutions.end())
                    {
                        return resourceSpecializationKeyForExpression(substitutionIter->second);
                    }
                    if (state.module != nullptr && state.module->reflection.arguments.enabled &&
                        state.localNames.find(valueDecl) != state.localNames.end())
                    {
                        return std::nullopt;
                    }
                    return valueDecl == nullptr ? std::optional<std::string>() : std::optional<std::string>(valueDecl->getNameAsString());
                }

                const clang::Expr *memberBase = nullptr;
                std::string memberName;
                if (const auto *memberExpr = llvm::dyn_cast<clang::MemberExpr>(current))
                {
                    memberBase = memberExpr->getBase();
                    memberName = memberExpr->getMemberNameInfo().getAsString();
                }
                else if (const auto *dependentMemberExpr = llvm::dyn_cast<clang::CXXDependentScopeMemberExpr>(current))
                {
                    memberBase = dependentMemberExpr->getBase();
                    memberName = dependentMemberExpr->getMemberNameInfo().getAsString();
                }
                if (memberBase != nullptr)
                {
                    const std::optional<std::string> basePath = collectErasedResourceSelectorPath(state, memberBase);
                    if (!basePath.has_value())
                    {
                        return std::nullopt;
                    }
                    if (memberName.empty())
                    {
                        return basePath;
                    }
                    return basePath->empty() ? memberName : (*basePath + "." + memberName);
                }

                return std::nullopt;
            }

            Expression makeErasedResourceSelectorExpression(const std::string &resourcePath, clang::SourceLocation location) const
            {
                Expression result;
                result.kind = ExpressionKind::DeclRef;
                result.type = "resource_selector";
                result.name = resourcePath;
                result.sourceLocation = makeSourceLocation(location);
                return result;
            }

            void collectResourceSpecializationCaptures(const Module &module, const Expression &expression, std::vector<Expression> &captures) const
            {
                if (expression.kind == ExpressionKind::DeclRef &&
                    !expression.name.empty() &&
                    expression.name != "this" &&
                    !isResourceLikeHelperParameterType(module, expression.type))
                {
                    const auto existing = std::find_if(captures.begin(), captures.end(), [&expression](const Expression &capture) {
                        return capture.name == expression.name && capture.type == expression.type;
                    });
                    if (existing == captures.end())
                    {
                        captures.push_back(expression);
                    }
                    return;
                }

                for (const Expression &operand : expression.operands)
                {
                    collectResourceSpecializationCaptures(module, operand, captures);
                }
            }

            std::vector<Expression> getResourceSpecializationExtraCaptures(
                const clang::FunctionDecl *functionDecl,
                const std::unordered_map<const clang::ValueDecl *, Expression> &valueSubstitutions,
                const std::vector<Expression> &captures) const
            {
                std::unordered_set<std::string> existingParameterNames;
                if (functionDecl != nullptr)
                {
                    for (const clang::ParmVarDecl *paramDecl : functionDecl->parameters())
                    {
                        if (valueSubstitutions.find(paramDecl) != valueSubstitutions.end())
                        {
                            continue;
                        }
                        existingParameterNames.insert(paramDecl->getNameAsString());
                    }
                }

                std::vector<Expression> extraCaptures;
                extraCaptures.reserve(captures.size());
                for (const Expression &capture : captures)
                {
                    if (!capture.name.empty() && existingParameterNames.insert(capture.name).second)
                    {
                        extraCaptures.push_back(capture);
                    }
                }
                return extraCaptures;
            }

            void appendResourceSpecializationCaptureParameters(Function &function, const std::vector<Expression> &captures) const
            {
                std::unordered_set<std::string> existingParameterNames;
                for (const FunctionParameter &parameter : function.parameters)
                {
                    existingParameterNames.insert(parameter.name);
                }

                for (const Expression &capture : captures)
                {
                    if (capture.name.empty() || !existingParameterNames.insert(capture.name).second)
                    {
                        continue;
                    }
                    function.parameters.push_back(FunctionParameter{
                        .name = capture.name,
                        .type = capture.type,
                        .isReference = false,
                        .isConstReference = false,
                        .sourceLocation = capture.sourceLocation,
                    });
                }
            }

            std::string resourceSpecializationKeyForExpression(const Expression &expression) const
            {
                if (expression.kind == ExpressionKind::ThisRef)
                {
                    return "this";
                }
                if (expression.kind == ExpressionKind::Literal)
                {
                    return "lit_" + expression.type + "_" + expression.value;
                }
                if ((expression.kind == ExpressionKind::Construct ||
                     expression.kind == ExpressionKind::Cast) &&
                    !expression.operands.empty())
                {
                    return resourceSpecializationKeyForExpression(expression.operands.front());
                }
                if (expression.kind == ExpressionKind::MemberRef)
                {
                    if (!expression.operands.empty())
                    {
                        const std::string ownerKey = resourceSpecializationKeyForExpression(expression.operands.front());
                        if (!ownerKey.empty() && ownerKey != "this")
                        {
                            return ownerKey + "." + expression.name;
                        }
                    }
                    return expression.name.empty() ? expression.type : expression.name;
                }
                if (expression.kind == ExpressionKind::DeclRef)
                {
                    return expression.name.empty() ? expression.type : expression.name;
                }
                if (expression.kind == ExpressionKind::Subscript && !expression.operands.empty())
                {
                    std::string key = resourceSpecializationKeyForExpression(expression.operands.front());
                    for (size_t index = 1; index < expression.operands.size(); ++index)
                    {
                        key += "_index_" + resourceSpecializationKeyForExpression(expression.operands[index]);
                    }
                    return key.empty() ? expression.type : key;
                }
                if (expression.kind == ExpressionKind::Unary && !expression.operands.empty())
                {
                    return "un_" + expression.operatorName + "_" + resourceSpecializationKeyForExpression(expression.operands.front());
                }
                if (expression.kind == ExpressionKind::Binary && expression.operands.size() >= 2u)
                {
                    return "bin_" + expression.operatorName + "_" +
                           resourceSpecializationKeyForExpression(expression.operands[0]) + "_" +
                           resourceSpecializationKeyForExpression(expression.operands[1]);
                }
                if (expression.kind == ExpressionKind::Conditional && expression.operands.size() >= 3u)
                {
                    return "cond_" + resourceSpecializationKeyForExpression(expression.operands[0]) + "_" +
                           resourceSpecializationKeyForExpression(expression.operands[1]) + "_" +
                           resourceSpecializationKeyForExpression(expression.operands[2]);
                }
                if (expression.kind == ExpressionKind::Call)
                {
                    std::string key = expression.name.empty() ? expression.type : expression.name;
                    for (const Expression &operand : expression.operands)
                    {
                        key += "_" + resourceSpecializationKeyForExpression(operand);
                    }
                    return key;
                }
                if (!expression.name.empty())
                {
                    return expression.name;
                }
                return expression.type;
            }

            bool isUnresolvedLocalResourceVariable(const FunctionLoweringState &state,
                                                                 const Expression &expression,
                                                                 std::string &localNameOut) const
            {
                const Expression *current = &expression;
                while ((current->kind == ExpressionKind::Cast ||
                        current->kind == ExpressionKind::Construct) &&
                       !current->operands.empty())
                {
                    current = &current->operands.front();
                }
                if (current->kind != ExpressionKind::DeclRef || current->name.empty() || state.module == nullptr)
                {
                    return false;
                }
                if (state.localTypeNamesByName.find(current->name) == state.localTypeNamesByName.end())
                {
                    return false;
                }
                if (findResourceByName(*state.module, current->name) != nullptr)
                {
                    return false;
                }
                if (!isResourceLikeHelperParameterType(*state.module, current->type))
                {
                    return false;
                }
                localNameOut = current->name;
                return true;
            }

            std::string makeResourceSpecializedHelperName(const clang::FunctionDecl *functionDecl, const std::vector<Expression> &resourceArguments) const
            {
                std::ostringstream stream;
                stream << getFunctionName(functionDecl) << "__R";
                for (const Expression &argument : resourceArguments)
                {
                    stream << "_" << compactSpecializationKeyStem(resourceSpecializationKeyForExpression(argument));
                }
                return stream.str();
            }

            std::string makeThisResourceSpecializedHelperName(const clang::FunctionDecl *functionDecl, const std::unordered_map<std::string, Expression> &fieldSubstitutions) const
            {
                std::vector<std::string> fieldNames;
                fieldNames.reserve(fieldSubstitutions.size());
                for (const auto &entry : fieldSubstitutions)
                {
                    fieldNames.push_back(entry.first);
                }
                std::sort(fieldNames.begin(), fieldNames.end());

                std::ostringstream stream;
                stream << getFunctionName(functionDecl) << "__ThisR";
                for (const std::string &fieldName : fieldNames)
                {
                    const auto iter = fieldSubstitutions.find(fieldName);
                    stream << "_" << makeUGLIRDebugArtifactStem(fieldName) << "_" << compactSpecializationKeyStem(resourceSpecializationKeyForExpression(iter->second));
                }
                return stream.str();
            }

            std::vector<std::string> collectResourceLikeFieldNames(FunctionLoweringState &state, const clang::QualType &type)
            {
                std::vector<std::string> fieldNames;
                if (state.module == nullptr)
                {
                    return fieldNames;
                }
                const clang::QualType resolvedType = resolveClassTypeTemplateArgument(state.typeTemplateQualTypesByName, type);
                const clang::CXXRecordDecl *recordDecl = recordDefinition(resolvedType.getNonReferenceType()->getAsCXXRecordDecl());
                if (recordDecl == nullptr)
                {
                    return fieldNames;
                }
                const std::unordered_map<std::string, clang::QualType> recordTypeArguments = collectClassTypeTemplateArguments(recordDecl);
                for (const clang::FieldDecl *fieldDecl : collectRecordFields(recordDecl))
                {
                    const clang::QualType fieldType = resolveClassTypeTemplateArgument(recordTypeArguments, fieldDecl->getType());
                    const std::string fieldCanonicalName = canonicalRecordName(fieldType);
                    if (!isBindGroupHandleName(fieldCanonicalName) &&
                        !isRenderSetHandleName(fieldCanonicalName) &&
                        !isRenderSetViewHandleName(fieldCanonicalName) &&
                        !isSupportedBufferResourceName(fieldCanonicalName) &&
                        !isSampledTextureResourceName(fieldCanonicalName) &&
                        !isStorageTextureResourceName(fieldCanonicalName) &&
                        !isSamplerResourceName(fieldCanonicalName))
                    {
                        continue;
                    }
                    const std::string fieldTypeName = ensureFunctionTypeName(state, fieldType, fieldDecl->getLocation());
                    if (isResourceLikeHelperParameterType(*state.module, fieldTypeName))
                    {
                        fieldNames.push_back(fieldDecl->getNameAsString());
                    }
                }
                return fieldNames;
            }

            const Type *findModuleType(const Module &module, const std::string &typeName) const
            {
                if (mCachedTypesModule != &module || mTypeIndexByName.size() != module.types.size())
                {
                    mCachedTypesModule = &module;
                    mTypeIndexByName.clear();
                    mTypeIndexByName.reserve(module.types.size());
                    for (size_t i = 0; i < module.types.size(); ++i)
                    {
                        mTypeIndexByName.try_emplace(module.types[i].name, i);
                    }
                }
                const auto it = mTypeIndexByName.find(typeName);
                return it == mTypeIndexByName.end() ? nullptr : &module.types[it->second];
            }

            void addTypeIfMissing(Module &module, Type type)
            {
                if (const ScalarKind kind = scalarKindFromTypeName(type.name);
                    type.name == "int" || type.name == "uint" || type.name == "float" || type.name == "half")
                {
                    type.name = scalarIRTypeName(kind);
                    type.kind = kind == ScalarKind::Int ? TypeKind::Int
                        : kind == ScalarKind::UInt ? TypeKind::UInt
                        : kind == ScalarKind::Float ? TypeKind::Float : TypeKind::Half;
                    type.scalarKind = kind;
                    type.bitWidth = bitWidthForScalarKind(kind);
                }
                if (const Type *existing = findModuleType(module, type.name); existing == nullptr)
                {
                    const size_t newIndex = module.types.size();
                    module.types.push_back(std::move(type));
                    if (mCachedTypesModule == &module)
                    {
                        mTypeIndexByName.emplace(module.types[newIndex].name, newIndex);
                    }
                    return;
                }
                else if (existing->kind == TypeKind::Struct && existing->fields.empty() && !type.fields.empty())
                {
                    if (const auto idxIter = mTypeIndexByName.find(type.name); idxIter != mTypeIndexByName.end())
                    {
                        module.types[idxIter->second] = std::move(type);
                    }
                }
            }

            Function lowerFunction(Module &module,
                                                 const clang::FunctionDecl *functionDecl,
                                                 bool isEntryPoint,
                                                 ShaderStage stage,
                                                 ShaderEntryKind entryKind,
                                                 const std::array<uint32_t, 3> &workgroupSize,
                                                 const std::string &overrideName = {},
                                                 const std::unordered_map<const clang::ValueDecl *, Expression> &valueSubstitutions = {},
                                                 const std::unordered_map<std::string, Expression> &thisFieldSubstitutions = {},
                                                 bool zeroInitializeConstructor = false)
            {
                Function function;
                function.name = overrideName.empty() ? getFunctionName(functionDecl) : overrideName;
                function.linkage = isEntryPoint ? FunctionLinkage::Exported : FunctionLinkage::Internal;
                function.stage = stage;
                function.entryKind = entryKind;
                function.isEntryPoint = isEntryPoint;
                function.workgroupSize = workgroupSize;
                function.sourceLocation = makeSourceLocation(functionDecl->getLocation());

                FunctionLoweringState state(module);
                state.functionDecl = functionDecl;
                state.ownerFunctionSymbol = function.name;
                state.valueSubstitutions = valueSubstitutions;
                state.thisFieldSubstitutions = thisFieldSubstitutions;
                if (const auto *methodDecl = llvm::dyn_cast<clang::CXXMethodDecl>(functionDecl))
                {
                    if (const auto *specializationDecl = llvm::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>(methodDecl->getParent()))
                    {
                        if (const clang::ClassTemplateDecl *templateDecl = specializationDecl->getSpecializedTemplate())
                        {
                            const clang::TemplateParameterList *templateParameters = templateDecl->getTemplateParameters();
                            const clang::TemplateArgumentList &templateArguments = specializationDecl->getTemplateArgs();
                            const unsigned argumentCount = std::min(templateParameters->size(), templateArguments.size());
                            for (unsigned index = 0; index < argumentCount; ++index)
                            {
                                if (const auto *typeParameter = llvm::dyn_cast_or_null<clang::TemplateTypeParmDecl>(templateParameters->getParam(index)))
                                {
                                    const clang::TemplateArgument &argument = templateArguments[index];
                                    if (argument.getKind() == clang::TemplateArgument::Type)
                                    {
                                        state.typeTemplateQualTypesByName[typeParameter->getNameAsString()] = argument.getAsType();
                                        state.typeTemplateArgumentsByName[typeParameter->getNameAsString()] = ensureType(module, argument.getAsType(), typeParameter->getLocation());
                                    }
                                    continue;
                                }
                                const auto *nonTypeParameter = llvm::dyn_cast_or_null<clang::NonTypeTemplateParmDecl>(templateParameters->getParam(index));
                                const clang::TemplateArgument &argument = templateArguments[index];
                                if (nonTypeParameter == nullptr || argument.getKind() != clang::TemplateArgument::Integral)
                                {
                                    continue;
                                }
                                llvm::SmallString<32> valueText;
                                argument.getAsIntegral().toString(valueText, 10);
                                state.integralTemplateArgumentsByName[nonTypeParameter->getNameAsString()] = valueText.str().str();
                            }
                        }
                    }
                }
                const auto *constructor = llvm::dyn_cast<clang::CXXConstructorDecl>(functionDecl);
                function.returnType = constructor == nullptr
                    ? ensureFunctionTypeName(state, functionDecl->getReturnType(), functionDecl->getLocation())
                    : ensureType(module, mContext.getRecordType(constructor->getParent()), constructor->getLocation());
                if (constructor != nullptr)
                {
                    state.constructorResultName = "__UGL__constructedValue";
                    state.allocatedLocalNames.insert(state.constructorResultName);
                    state.localTypeNamesByName[state.constructorResultName] = function.returnType;
                }

                auto recordNeedsThisParameter = [&](const clang::CXXRecordDecl *parentDecl) -> bool
                {
                    if (parentDecl == nullptr)
                    {
                        return false;
                    }
                    const std::vector<const clang::FieldDecl *> fields = collectRecordFields(parentDecl);
                    if (fields.empty())
                    {
                        return false;
                    }
                    if (thisFieldSubstitutions.empty())
                    {
                        return true;
                    }
                    for (const clang::FieldDecl *fieldDecl : fields)
                    {
                        if (fieldDecl != nullptr && !thisFieldSubstitutions.contains(fieldDecl->getNameAsString()))
                        {
                            return true;
                        }
                    }
                    return false;
                };

                if (constructor == nullptr && !isEntryPoint)
                {
                    if (const auto *methodDecl = llvm::dyn_cast<clang::CXXMethodDecl>(functionDecl))
                    {
                        if (!methodDecl->isStatic())
                        {
                            const clang::CXXRecordDecl *parentDecl = recordDefinition(methodDecl->getParent());
                            if (recordNeedsThisParameter(parentDecl))
                            {
                                const std::string thisType = ensureType(module, mContext.getRecordType(parentDecl), methodDecl->getLocation());
                                state.allocatedLocalNames.insert("this");
                                state.localTypeNamesByName["this"] = thisType;
                                function.parameters.push_back(FunctionParameter{
                                    .name = "this",
                                    .type = thisType,
                                    .passingMode = ParameterPassingMode::Value,
                                    .isReference = true,
                                    .isConstReference = methodDecl->isConst(),
                                    .sourceLocation = makeSourceLocation(methodDecl->getLocation()),
                                });
                            }
                        }
                    }
                }

                for (const clang::ParmVarDecl *paramDecl : functionDecl->parameters())
                {
                    if (state.valueSubstitutions.find(paramDecl) != state.valueSubstitutions.end())
                    {
                        continue;
                    }
                    const std::string paramName = state.allocateLocalName(paramDecl->getNameAsString());
                    state.localNames[paramDecl] = paramName;
                    const clang::QualType parameterType = shaderParameterType(paramDecl);
                    std::string paramType = ensureFunctionTypeName(state, parameterType, paramDecl->getLocation());
                    state.localTypeNamesByName[paramName] = paramType;
                    std::string semantic;
                    if (!isEntryPoint)
                    {
                        for (const std::string &rawAttribute : getAnnotationStrings(paramDecl))
                        {
                            semantic = rawAttribute;
                            break;
                        }
                    }
                    const Type *paramTypeRecord = findTypeByName(module, paramType);
                    const bool isArrayParameter = paramTypeRecord != nullptr && paramTypeRecord->kind == TypeKind::Array;
                    const bool isClangReference = parameterType->isReferenceType();
                    BuiltinSemantic builtinSemantic;
                    ParameterPassingMode passingMode = ParameterPassingMode::Value;
                    if (isEntryPoint)
                    {
                        builtinSemantic = resolveEntryParameterSemantic(paramDecl, entryKind);
                        semantic = semanticDisplayName(builtinSemantic.kind, builtinSemantic.index);
                    }
                    else
                    {
                        passingMode = parameterPassingModeFromToken(semantic);
                        if (passingMode == ParameterPassingMode::Value)
                        {
                            builtinSemantic = builtinSemanticFromToken(semantic);
                        }
                        else
                        {
                            semantic.clear();
                        }
                    }
                    const bool isInputAttribute = passingMode == ParameterPassingMode::In;
                    const bool isOutputAttribute = passingMode == ParameterPassingMode::Out || passingMode == ParameterPassingMode::InOut;
                    const bool isReference = isClangReference || isArrayParameter || isInputAttribute || isOutputAttribute;
                    function.parameters.push_back(FunctionParameter{
                        .name = paramName,
                        .type = paramType,
                        .semanticKind = builtinSemantic.kind,
                        .semanticIndex = builtinSemantic.index,
                        .passingMode = passingMode,
                        .isReference = isReference,
                        .isConstReference = isReference && !isOutputAttribute &&
                                            (isInputAttribute || parameterType.getNonReferenceType().isConstQualified()),
                        .sourceLocation = makeSourceLocation(paramDecl->getLocation()),
                    });
                }

                const clang::FunctionDecl *bodyDefinition = nullptr;
                const clang::Stmt *body = functionDecl->getBody(bodyDefinition);
                if (body == nullptr)
                {
                    addDiagnostic(functionDecl->getLocation(), "shader function has no concrete definition after semantic preparation.");
                }
                if (constructor != nullptr)
                {
                    Statement storage;
                    storage.kind = StatementKind::VariableDeclaration;
                    storage.name = state.constructorResultName;
                    storage.type = function.returnType;
                    storage.sourceLocation = function.sourceLocation;
                    if (zeroInitializeConstructor)
                    {
                        Expression initialValue;
                        initialValue.kind = ExpressionKind::Construct;
                        initialValue.type = function.returnType;
                        initialValue.name = function.returnType;
                        initialValue.sourceLocation = function.sourceLocation;
                        normalizeConstructInfo(state, initialValue, constructor->getLocation());
                        storage.expressions.push_back(std::move(initialValue));
                    }
                    function.body.push_back(std::move(storage));
                    Expression receiver;
                    receiver.kind = ExpressionKind::DeclRef;
                    receiver.type = function.returnType;
                    receiver.name = state.constructorResultName;
                    receiver.sourceLocation = function.sourceLocation;
                    for (const auto *initializer : constructor->inits())
                    {
                        if (!initializer->isMemberInitializer() && !initializer->isDelegatingInitializer())
                        {
                            addDiagnostic(initializer->getSourceLocation(), "base-class constructor initialization is not supported in shader value records.");
                            continue;
                        }
                        Expression destination = receiver;
                        if (initializer->isMemberInitializer())
                        {
                            const auto *field = initializer->getMember();
                            destination.kind = ExpressionKind::MemberRef;
                            destination.name = field->getNameAsString();
                            destination.type = ensureFunctionTypeName(state, field->getType(), field->getLocation());
                            destination.operands.push_back(receiver);
                        }
                        appendConstructorInitializer(state, destination, *initializer->getInit(), function.body);
                    }
                    if (body != nullptr)
                    {
                        auto statements = lowerStatement(state, body);
                        function.body.insert(function.body.end(), std::make_move_iterator(statements.begin()), std::make_move_iterator(statements.end()));
                    }
                    Statement returned;
                    returned.kind = StatementKind::Return;
                    returned.sourceLocation = function.sourceLocation;
                    returned.expressions.push_back(std::move(receiver));
                    function.body.push_back(std::move(returned));
                }
                else if (body != nullptr)
                {
                    function.body = lowerStatement(state, body);
                }
                return function;
            }

            Expression lowerConstructExpression(FunctionLoweringState &state,
                                                              const clang::CXXConstructExpr &expression,
                                                              const std::string &constructedType)
            {
                Expression result;
                result.type = constructedType;
                result.sourceLocation = makeSourceLocation(expression.getBeginLoc());
                const auto *constructor = expression.getConstructor();
                if (constructor != nullptr && isUserAuthoredRecordDecl(mSourceManager, constructor->getParent()))
                {
                    if (constructor->isTrivial() && constructor->isCopyOrMoveConstructor())
                        return lowerExpression(state, expression.getArg(0));
                    if (!constructor->isTrivial())
                    {
                        result.kind = ExpressionKind::Call;
                        result.name = getFunctionName(constructor);
                        if (expression.requiresZeroInitialization())
                            result.name += "__zero_initialized";
                        if (mSyntheticFunctionNames.insert(result.name).second)
                        {
                            // Clang has resolved initializer order, default members and the body.
                            // Reuse normal function lowering, with a local result receiver.
                            Function factory = lowerFunction(*state.module, constructor, false, ShaderStage::None,
                                                             ShaderEntryKind::None, {1, 1, 1}, result.name, {}, {},
                                                             expression.requiresZeroInitialization());
                            mSyntheticFunctions.push_back(std::move(factory));
                        }
                        for (const auto *argument : expression.arguments())
                            result.operands.push_back(lowerExpression(state, argument));
                        return result;
                    }
                }
                result.kind = ExpressionKind::Construct;
                result.name = result.type;
                for (const clang::Expr *arg : expression.arguments())
                {
                    result.operands.push_back(lowerFloatingConversionOperand(state, *arg, result.type));
                }
                normalizeConstructInfo(state, result, expression.getBeginLoc());
                return result;
            }

            void appendConstructorInitializer(FunctionLoweringState &state,
                                                            const Expression &destination,
                                                            const clang::Expr &initializer,
                                                            std::vector<Statement> &statements)
            {
                const clang::Expr *source = initializer.IgnoreParens();
                if (const auto *defaultMember = llvm::dyn_cast<clang::CXXDefaultInitExpr>(source))
                {
                    appendConstructorInitializer(state, destination, *defaultMember->getExpr(), statements);
                    return;
                }
                const Type *type = findTypeByName(*state.module, destination.type);
                if (type != nullptr && type->kind == TypeKind::Array)
                {
                    // Copy metadata before recursively lowering can grow the module type table.
                    const std::string elementType = type->elementType;
                    const uint32_t count = type->arrayCount;
                    const SourceLocation location = makeSourceLocation(source->getBeginLoc());
                    const auto indexType = ensureBuiltinTypeName(*state.module, "u32", source->getBeginLoc());
                    (void)ensureBuiltinTypeName(*state.module, "bool", source->getBeginLoc());
                    uint32_t firstElement = 0;
                    if (const auto *list = llvm::dyn_cast<clang::InitListExpr>(source))
                    {
                        for (const auto *element : list->inits())
                        {
                            const Expression target = makeSubscriptExpression(destination,
                                makeUIntLiteralExpression(firstElement++, location), elementType, location);
                            appendConstructorInitializer(state, target, *element, statements);
                        }
                        if (firstElement == count)
                            return;
                        source = list->getArrayFiller();
                    }
                    if (source == nullptr || (!llvm::isa<clang::CXXConstructExpr>(source) &&
                                              !llvm::isa<clang::ImplicitValueInitExpr>(source)))
                    {
                        addDiagnostic(initializer.getBeginLoc(), "array member initialization requires a concrete Clang element initializer.");
                        return;
                    }
                    const std::string indexName = state.allocateLocalName("__UGL__initializerIndex" + std::to_string(state.nextInitializerOrdinal++));
                    state.localTypeNamesByName[indexName] = indexType;
                    Expression index;
                    index.kind = ExpressionKind::DeclRef;
                    index.name = indexName;
                    index.type = indexType;
                    index.sourceLocation = location;
                    Statement loop;
                    loop.kind = StatementKind::For;
                    loop.forInitCount = 1u;
                    loop.forHasCondition = true;
                    loop.forHasIncrement = true;
                    loop.sourceLocation = location;
                    Statement declaration;
                    declaration.kind = StatementKind::VariableDeclaration;
                    declaration.name = indexName;
                    declaration.type = indexType;
                    declaration.sourceLocation = location;
                    declaration.expressions.push_back(makeUIntLiteralExpression(firstElement, location));
                    loop.children.push_back(std::move(declaration));
                    loop.expressions.push_back(makeBinaryExpression("<", index,
                        makeUIntLiteralExpression(count, location), "bool", location));
                    Expression increment;
                    increment.kind = ExpressionKind::Unary;
                    increment.type = indexType;
                    increment.operatorName = "++";
                    increment.operands.push_back(index);
                    increment.sourceLocation = location;
                    loop.expressions.push_back(std::move(increment));
                    appendConstructorInitializer(state,
                        makeSubscriptExpression(destination, index, elementType, location), *source, loop.children);
                    statements.push_back(std::move(loop));
                    return;
                }
                Expression value;
                if (const auto *construction = llvm::dyn_cast<clang::CXXConstructExpr>(source))
                    value = lowerConstructExpression(state, *construction, destination.type);
                else if (llvm::isa<clang::ImplicitValueInitExpr>(source))
                {
                    value.kind = ExpressionKind::Construct;
                    value.name = destination.type;
                    value.type = destination.type;
                    value.sourceLocation = makeSourceLocation(source->getBeginLoc());
                    normalizeConstructInfo(state, value, source->getBeginLoc());
                }
                else
                    value = lowerExpression(state, source);
                Expression store = makeStoreExpression(destination, std::move(value), destination.sourceLocation);
                store.type = destination.type;
                store.operatorName = "=";
                Statement statement;
                statement.kind = StatementKind::Expression;
                statement.sourceLocation = store.sourceLocation;
                statement.expressions.push_back(std::move(store));
                statements.push_back(std::move(statement));
            }

            /** Returns the matching RenderSet role resource for either Args owner path or BindGroup slot index. */
            const ResourceBinding *findRenderSetRoleResource(const Module &module,
                                                             const std::optional<std::string> &ownerPath,
                                                             const std::optional<uint32_t> &bindGroupIndex,
                                                             ResourceRole role)
            {
                if (ownerPath.has_value())
                {
                    return findResourceByOwnerAndRole(module, *ownerPath, role);
                }
                if (bindGroupIndex.has_value())
                {
                    return findResourceByRole(module, *bindGroupIndex, role);
                }
                return nullptr;
            }

            /** Materializes expression into a temporary when it is not a pure literal/DeclRef operand. */
            Expression ensurePureErasedOperand(FunctionLoweringState &state, Expression expr, const char *prefix)
            {
                return isSimplePureErasedOperand(expr) ? expr : materializeErasedResourceTemp(state, std::move(expr), prefix);
            }

            /** Builds an AccessBounds[entryIndex] uint2 subscript expression. */
            Expression makeAccessBoundsEntry(const ResourceBinding &accessBoundsResource, uint32_t entryIndex, const SourceLocation &location)
            {
                return makeSubscriptExpression(makeResourceDeclRefExpression(accessBoundsResource),
                                               makeUIntLiteralExpression(entryIndex, location),
                                               "uint2",
                                               location);
            }

            Expression expandErasedResourceCallExpression(FunctionLoweringState &state, ErasedResourceCallKind callKind, Expression expression)
            {
                Module &module = *state.module;
                const SourceLocation location = expression.sourceLocation;
                const size_t payloadOffset = erasedResourcePayloadOffset(expression);
                const ResourceBinding *selectedResource = findSelectedResource(module, expression);
                const std::string selectedResourceName = payloadOffset == 1u && !expression.operands.empty()
                                                             ? expression.operands.front().name
                                                             : std::string();
                if (callKind == ErasedResourceCallKind::BufferGet ||
                    callKind == ErasedResourceCallKind::BufferGetRaw ||
                    callKind == ErasedResourceCallKind::BufferCheckValid)
                {
                    if (selectedResource == nullptr || selectedResource->resourceRole != ResourceRole::BufferValue)
                    {
                        addDiagnostic(location, "indexed buffer component call could not resolve buffer resource selector \"" + selectedResourceName + "\".");
                        return expression;
                    }
                    const ResourceBinding *accessBoundsResource = findSiblingRenderSetResource(module, *selectedResource, ResourceRole::AccessBounds);
                    if (callKind == ErasedResourceCallKind::BufferGetRaw)
                    {
                        if (expression.operands.size() < payloadOffset + 1u)
                        {
                            addDiagnostic(location, "indexed buffer raw access is missing its index operand.");
                            return expression;
                        }
                        Expression rawIndex = makeUIntExpression(expression.operands[payloadOffset], location);
                        if (accessBoundsResource != nullptr)
                        {
                            Expression elementCount = makeMemberRefExpression(makeAccessBoundsEntry(*accessBoundsResource, selectedResource->resourceIndex, location), "y", "u32", location);
                            rawIndex = makeSafeUnsignedIndexExpression(std::move(rawIndex), std::move(elementCount), location);
                        }
                        return makeSubscriptExpression(makeResourceDeclRefExpression(*selectedResource), std::move(rawIndex), expression.type, location);
                    }

                    const ResourceBinding *indexTableResource = findSiblingRenderSetResource(module, *selectedResource, ResourceRole::BufferIndexTable, selectedResource->resourceIndex);
                    if (indexTableResource == nullptr || accessBoundsResource == nullptr || expression.operands.size() < payloadOffset + 1u)
                    {
                        addDiagnostic(location, "indexed buffer component call for \"" + selectedResource->name + "\" is missing access bounds, index table, or entity operand.");
                        return expression;
                    }

                    Expression accessBounds = makeAccessBoundsEntry(*accessBoundsResource, selectedResource->resourceIndex, location);
                    Expression componentCount = makeMemberRefExpression(accessBounds, "x", "u32", location);
                    Expression elementCount = makeMemberRefExpression(accessBounds, "y", "u32", location);
                    Expression entity = ensurePureErasedOperand(state, makeUIntExpression(expression.operands[payloadOffset], location), "__ugl_entity");
                    Expression rawBase = materializeErasedResourceTemp(
                        state,
                        makeSubscriptExpression(makeResourceDeclRefExpression(*indexTableResource),
                                                makeSafeUnsignedIndexExpression(entity, componentCount, location),
                                                "u32",
                                                location),
                        "__ugl_raw_base");
                    Expression lookupValid = makeBoolAndExpression(
                        makeBinaryExpression("<", entity, componentCount, "bool", location),
                        makeBoolAndExpression(
                            makeBinaryExpression("!=", rawBase, makeUIntLiteralExpression(UINT32_MAX, location), "bool", location),
                            makeBinaryExpression("<", rawBase, elementCount, "bool", location),
                            location),
                        location);
                    if (callKind == ErasedResourceCallKind::BufferCheckValid)
                    {
                        return lookupValid;
                    }
                    if (expression.operands.size() < payloadOffset + 2u)
                    {
                        addDiagnostic(location, "indexed buffer get call for \"" + selectedResource->name + "\" is missing its sub-index operand.");
                        return expression;
                    }

                    Expression safeBase = materializeErasedResourceTemp(
                        state,
                        makeConditionalExpression(std::move(lookupValid), std::move(rawBase), makeUIntLiteralExpression(0u, location), "u32", location),
                        "__ugl_safe_base");
                    Expression elementCountMax = makeGenericCallExpression("max", "u32", {elementCount, makeUIntLiteralExpression(1u, location)}, location);
                    Expression lastElement = makeBinaryExpression("-", std::move(elementCountMax), makeUIntLiteralExpression(1u, location), "u32", location);
                    Expression remainingElementCount = makeBinaryExpression("+", makeBinaryExpression("-", std::move(lastElement), safeBase, "u32", location), makeUIntLiteralExpression(1u, location), "u32", location);
                    Expression subIndex = ensurePureErasedOperand(state, makeUIntExpression(expression.operands[payloadOffset + 1u], location), "__ugl_sub_idx");
                    Expression finalIndex = makeBinaryExpression("+", std::move(safeBase), makeSafeUnsignedIndexExpression(std::move(subIndex), std::move(remainingElementCount), location), "u32", location);
                    return makeSubscriptExpression(makeResourceDeclRefExpression(*selectedResource), std::move(finalIndex), expression.type, location);
                }

                if (callKind == ErasedResourceCallKind::TextureSelect &&
                    selectedResource != nullptr &&
                    selectedResource->resourceRole == ResourceRole::TextureValue)
                {
                    const ResourceBinding *indexTableResource = findSiblingRenderSetResource(module, *selectedResource, ResourceRole::TextureIndexTable, selectedResource->resourceIndex);
                    const ResourceBinding *accessBoundsResource = findSiblingRenderSetResource(module, *selectedResource, ResourceRole::AccessBounds);
                    if (indexTableResource == nullptr || accessBoundsResource == nullptr || expression.operands.size() < payloadOffset + 2u)
                    {
                        addDiagnostic(location, "indexed texture component call for \"" + selectedResource->name + "\" is missing access bounds, index table, entity operand, or slot operand.");
                        return expression;
                    }

                    Expression accessBounds = makeAccessBoundsEntry(*accessBoundsResource, selectedResource->resourceIndex, location);
                    Expression componentListCount = makeMemberRefExpression(accessBounds, "x", "u32", location);
                    Expression descriptorCount = makeMemberRefExpression(accessBounds, "y", "u32", location);
                    Expression entity = makeUIntExpression(expression.operands[payloadOffset], location);
                    Expression slot = makeUIntExpression(expression.operands[payloadOffset + 1u], location);
                    const bool pureLiteralSelection = entity.kind == ExpressionKind::Literal && slot.kind == ExpressionKind::Literal;
                    entity = ensurePureErasedOperand(state, std::move(entity), "__ugl_entity");
                    slot = ensurePureErasedOperand(state, std::move(slot), "__ugl_slot");
                    Expression safeSlot = makeGenericCallExpression("min", "u32", {std::move(slot), makeUIntLiteralExpression(UGLC::CodeGen::RenderTextureMaxTextureCountPerEntity - 1u, location)}, location);
                    Expression rawComponentIndex = makeBinaryExpression(
                        "+",
                        makeBinaryExpression("*", std::move(entity), makeUIntLiteralExpression(UGLC::CodeGen::RenderTextureMaxTextureCountPerEntity, location), "u32", location),
                        std::move(safeSlot),
                        "u32",
                        location);
                    if (!pureLiteralSelection)
                    {
                        rawComponentIndex = materializeErasedResourceTemp(state, std::move(rawComponentIndex), "__ugl_comp_idx");
                    }
                    Expression rawDescriptor = makeSubscriptExpression(
                        makeResourceDeclRefExpression(*indexTableResource),
                        makeSafeUnsignedIndexExpression(rawComponentIndex, componentListCount, location),
                        "u32",
                        location);
                    if (!pureLiteralSelection)
                    {
                        rawDescriptor = materializeErasedResourceTemp(state, std::move(rawDescriptor), "__ugl_desc_idx");
                    }
                    Expression descriptorUsable = makeBoolAndExpression(
                        makeBinaryExpression("<", rawComponentIndex, componentListCount, "bool", location),
                        makeBoolAndExpression(
                            makeBinaryExpression("!=", rawDescriptor, makeUIntLiteralExpression(UINT32_MAX, location), "bool", location),
                            makeBinaryExpression("<", rawDescriptor, descriptorCount, "bool", location),
                            location),
                        location);
                    const uint32_t fallbackDescriptorSlot = selectedResource->arrayCount > 0u ? selectedResource->arrayCount - 1u : 0u;
                    Expression safeDescriptor = makeConditionalExpression(std::move(descriptorUsable), std::move(rawDescriptor), makeUIntLiteralExpression(fallbackDescriptorSlot, location), "u32", location);
                    return makeSubscriptExpression(makeResourceDeclRefExpression(*selectedResource), std::move(safeDescriptor), expression.type, location);
                }

                const std::optional<std::string> selectedOwnerPath = findSelectedOwnerPath(module, expression);
                const std::optional<uint32_t> selectedBindGroupIndex = findSelectedBindGroupIndex(module, expression);
                const ResourceBinding *drawInfoResource = findRenderSetRoleResource(module, selectedOwnerPath, selectedBindGroupIndex, ResourceRole::DrawInfo);
                const ResourceBinding *accessBoundsResource = findRenderSetRoleResource(module, selectedOwnerPath, selectedBindGroupIndex, ResourceRole::AccessBounds);
                if (drawInfoResource != nullptr && accessBoundsResource != nullptr && expression.operands.size() >= payloadOffset + 1u)
                {
                    Expression entity = ensurePureErasedOperand(state, makeUIntExpression(expression.operands[payloadOffset], location), "__ugl_entity");
                    Expression entityCount = makeMemberRefExpression(makeAccessBoundsEntry(*accessBoundsResource, 0u, location), "x", "u32", location);
                    Expression drawInfo = makeSubscriptExpression(makeResourceDeclRefExpression(*drawInfoResource), makeSafeUnsignedIndexExpression(entity, entityCount, location), "UGL_DrawInfo_", location);
                    if (callKind == ErasedResourceCallKind::DrawInfoCheckValid)
                    {
                        Expression indexCount = makeMemberRefExpression(drawInfo, "indexCount", "u32", location);
                        Expression instanceCount = makeMemberRefExpression(drawInfo, "instanceCount", "u32", location);
                        Expression countsPositive = makeBoolAndExpression(
                            makeBinaryExpression(">", indexCount, makeUIntLiteralExpression(0u, location), "bool", location),
                            makeBinaryExpression(">", instanceCount, makeUIntLiteralExpression(0u, location), "bool", location),
                            location);
                        Expression countsNotSentinel = makeBoolAndExpression(
                            makeBinaryExpression("!=", std::move(indexCount), makeUIntLiteralExpression(UINT32_MAX, location), "bool", location),
                            makeBinaryExpression("!=", std::move(instanceCount), makeUIntLiteralExpression(UINT32_MAX, location), "bool", location),
                            location);
                        return makeBoolAndExpression(
                            makeBinaryExpression("<", std::move(entity), std::move(entityCount), "bool", location),
                            makeBoolAndExpression(std::move(countsPositive), std::move(countsNotSentinel), location),
                            location);
                    }

                    static constexpr DrawInfoFieldRule kDrawInfoFields[] = {
                        {ErasedResourceCallKind::DrawInfoIndexCount, "indexCount", "u32"},
                        {ErasedResourceCallKind::DrawInfoInstanceCount, "instanceCount", "u32"},
                        {ErasedResourceCallKind::DrawInfoFirstIndex, "firstIndex", "u32"},
                        {ErasedResourceCallKind::DrawInfoVertexOffset, "vertexOffset", "i32"},
                        {ErasedResourceCallKind::DrawInfoGlobalInstanceBase, "globalInstanceBase", "u32"},
                        {ErasedResourceCallKind::DrawInfoVersion, "entityVersion", "u32"},
                    };
                    for (const DrawInfoFieldRule &rule : kDrawInfoFields)
                    {
                        if (rule.kind == callKind)
                        {
                            return makeMemberRefExpression(std::move(drawInfo), rule.name, rule.type, location);
                        }
                    }
                }

                return expression;
            }

            std::vector<Statement> expandErasedDrawDataStatement(Module &module, ErasedResourceCallKind callKind, const Expression &expression)
            {
                if (!isErasedDrawDataStoreCall(callKind))
                {
                    return {};
                }

                const SourceLocation location = expression.sourceLocation;
                const size_t payloadOffset = erasedResourcePayloadOffset(expression);
                const std::optional<std::string> selectedOwnerPath = findSelectedOwnerPath(module, expression);
                const std::optional<uint32_t> selectedBindGroupIndex = findSelectedBindGroupIndex(module, expression);
                const ResourceBinding *accessBoundsResource = findRenderSetRoleResource(module, selectedOwnerPath, selectedBindGroupIndex, ResourceRole::AccessBounds);
                if (accessBoundsResource == nullptr || expression.operands.size() < payloadOffset + 1u)
                {
                    return {};
                }

                const bool isCommandParams = callKind == ErasedResourceCallKind::DrawCommandParamsStoreFields;
                const ResourceBinding *targetResource = findRenderSetRoleResource(
                    module, selectedOwnerPath, selectedBindGroupIndex, isCommandParams ? ResourceRole::CommandParams : ResourceRole::DrawInfo);
                if (targetResource == nullptr)
                {
                    return {};
                }

                Expression boundCount = makeMemberRefExpression(makeAccessBoundsEntry(*accessBoundsResource, 0u, location), isCommandParams ? "y" : "x", "u32", location);
                Expression entryExpr = makeSubscriptExpression(
                    makeResourceDeclRefExpression(*targetResource),
                    makeSafeUnsignedIndexExpression(makeUIntExpression(expression.operands[payloadOffset], location), std::move(boundCount), location),
                    isCommandParams ? "uint2" : "UGL_DrawInfo_",
                    location);

                static constexpr const char *kCmdFieldNames[] = {"x", "y"};
                static constexpr const char *kCmdFieldTypes[] = {"u32", "u32"};
                static constexpr const char *kDrawFieldNames[] = {"indexCount", "instanceCount", "firstIndex", "vertexOffset", "globalInstanceBase"};
                static constexpr const char *kDrawFieldTypes[] = {"u32", "u32", "u32", "i32", "u32"};
                const char *const *fieldNames = isCommandParams ? kCmdFieldNames : kDrawFieldNames;
                const char *const *fieldTypes = isCommandParams ? kCmdFieldTypes : kDrawFieldTypes;
                const size_t maxFields = isCommandParams ? 2u : 5u;

                std::vector<Statement> statements;
                const size_t outputCount = std::min<size_t>(expression.operands.size() - payloadOffset - 1u, maxFields);
                for (size_t index = 0; index < outputCount; ++index)
                {
                    statements.push_back(makeExpressionStatement(makeStoreExpression(
                        expression.operands[payloadOffset + index + 1u],
                        makeMemberRefExpression(entryExpr, fieldNames[index], fieldTypes[index], location),
                        location)));
                }
                return statements;
            }

            std::optional<std::vector<Statement>> lowerErasedDrawDataExpressionStatement(FunctionLoweringState &state, const clang::Expr *expr)
            {
                const auto *memberCallExpr = llvm::dyn_cast_or_null<clang::CXXMemberCallExpr>(expr == nullptr ? nullptr : expr->IgnoreParenImpCasts());
                if (memberCallExpr == nullptr || state.module == nullptr)
                {
                    return std::nullopt;
                }

                const clang::Expr *objectExpr = memberCallExpr->getImplicitObjectArgument();
                const std::string objectTypeName = objectExpr == nullptr ? std::string() : canonicalRecordName(objectExpr->getType());
                if (!isDrawDataPackName(objectTypeName))
                {
                    return std::nullopt;
                }

                const clang::FunctionDecl *callee = memberCallExpr->getDirectCallee();
                const std::string calleeName = callee == nullptr ? std::string() : callee->getNameAsString();
                const ErasedResourceCallKind callKind = classifyErasedDrawDataCall(calleeName);
                if (!isErasedDrawDataStoreCall(callKind))
                {
                    return std::nullopt;
                }

                std::optional<std::string> erasedResourcePath = collectErasedResourceSelectorPath(state, objectExpr);
                if (!erasedResourcePath.has_value() || erasedResourcePath->empty())
                {
                    addDiagnostic(memberCallExpr->getBeginLoc(), "lowered draw-data call could not resolve its reflected resource selector.");
                    return std::vector<Statement>{};
                }

                Expression loweredCall;
                loweredCall.kind = ExpressionKind::Call;
                loweredCall.type = "void";
                loweredCall.sourceLocation = makeSourceLocation(memberCallExpr->getBeginLoc());
                loweredCall.operands.push_back(makeErasedResourceSelectorExpression(*erasedResourcePath, objectExpr == nullptr ? memberCallExpr->getBeginLoc() : objectExpr->getBeginLoc()));
                for (const clang::Expr *argument : memberCallExpr->arguments())
                {
                    loweredCall.operands.push_back(lowerExpression(state, argument));
                }

                return expandErasedDrawDataStatement(*state.module, callKind, loweredCall);
            }

            const LambdaLocalLowering *registerLambdaExpression(FunctionLoweringState &state,
                                                                              const clang::LambdaExpr *lambdaExpr,
                                                                              const clang::ValueDecl *localDecl)
            {
                if (lambdaExpr == nullptr || state.module == nullptr)
                {
                    return nullptr;
                }
                if (localDecl != nullptr)
                {
                    const auto existing = state.lambdaLocals.find(localDecl);
                    if (existing != state.lambdaLocals.end())
                    {
                        return &existing->second;
                    }
                }

                LambdaLocalLowering info;
                info.lambdaExpr = lambdaExpr;
                info.functionName = makeUGLIRLambdaSymbolName(state.ownerFunctionSymbol, state.nextLambdaOrdinal++);

                llvm::DenseMap<const clang::ValueDecl *, clang::FieldDecl *> captureFieldMap;
                clang::FieldDecl *thisCaptureField = nullptr;
                if (const clang::CXXRecordDecl *lambdaClass = lambdaExpr->getLambdaClass())
                {
                    lambdaClass->getCaptureFields(captureFieldMap, thisCaptureField);
                }

                size_t captureIndex = 0;
                for (const clang::LambdaCapture &capture : lambdaExpr->captures())
                {
                    const clang::Expr *captureInitializer = nullptr;
                    if (captureIndex < static_cast<size_t>(lambdaExpr->capture_size()))
                    {
                        captureInitializer = lambdaExpr->capture_init_begin()[captureIndex];
                    }
                    ++captureIndex;

                    if (capture.capturesThis())
                    {
                        continue;
                    }
                    if (!capture.capturesVariable())
                    {
                        addDiagnostic(capture.getLocation(), "lambda capture kind is not supported in Phase 7 lowering.");
                        continue;
                    }

                    const clang::ValueDecl *capturedDecl = capture.getCapturedVar();
                    LambdaCaptureLowering loweredCapture;
                    loweredCapture.capturedDecl = capturedDecl;
                    loweredCapture.closureField = captureFieldMap.lookup(capturedDecl);
                    loweredCapture.isByRef = capture.getCaptureKind() == clang::LCK_ByRef;
                    loweredCapture.parameterName = "capture_" + capturedDecl->getNameAsString();
                    if (loweredCapture.parameterName == "capture_")
                    {
                        loweredCapture.parameterName += std::to_string(captureIndex);
                    }
                    loweredCapture.typeName = ensureType(*state.module, capturedDecl->getType(), capture.getLocation());
                    loweredCapture.sourceLocation = makeSourceLocation(capture.getLocation());
                    if (captureInitializer != nullptr)
                    {
                        loweredCapture.operand = lowerExpression(state, captureInitializer);
                    }
                    else
                    {
                        loweredCapture.operand.kind = ExpressionKind::DeclRef;
                        loweredCapture.operand.type = loweredCapture.typeName;
                        const auto nameIter = state.localNames.find(capturedDecl);
                        loweredCapture.operand.name = nameIter == state.localNames.end() ? capturedDecl->getNameAsString() : nameIter->second;
                        loweredCapture.operand.sourceLocation = makeSourceLocation(capture.getLocation());
                    }
                    // Snapshot by-value captures at the lambda definition point so later mutations to the outer variable do not alter the closure.
                    if (!loweredCapture.isByRef && localDecl != nullptr && state.pendingPreStatements != nullptr &&
                        !isResourceLikeHelperParameterType(*state.module, loweredCapture.typeName))
                    {
                        const std::string snapshotName = state.allocateLocalName("__uglir_lambda_cap_" + capturedDecl->getNameAsString());
                        state.localTypeNamesByName[snapshotName] = loweredCapture.typeName;
                        Statement snapshotDecl;
                        snapshotDecl.kind = StatementKind::VariableDeclaration;
                        snapshotDecl.name = snapshotName;
                        snapshotDecl.type = loweredCapture.typeName;
                        snapshotDecl.sourceLocation = loweredCapture.sourceLocation;
                        snapshotDecl.expressions.push_back(std::move(loweredCapture.operand));
                        state.pendingPreStatements->push_back(std::move(snapshotDecl));
                        loweredCapture.operand = Expression{
                            .kind = ExpressionKind::DeclRef,
                            .type = loweredCapture.typeName,
                            .name = snapshotName,
                            .sourceLocation = loweredCapture.sourceLocation,
                        };
                    }
                    info.captures.push_back(std::move(loweredCapture));
                }

                const clang::CXXMethodDecl *callOperator = lambdaExpr->getCallOperator();
                if (callOperator == nullptr || lambdaExpr->isGenericLambda())
                {
                    addDiagnostic(lambdaExpr->getBeginLoc(), "generic lambda lowering is not supported in Phase 7.");
                    return nullptr;
                }

                Function lambdaFunction;
                lambdaFunction.name = info.functionName;
                lambdaFunction.returnType = ensureType(*state.module, callOperator->getReturnType(), callOperator->getLocation());
                lambdaFunction.linkage = FunctionLinkage::Internal;
                lambdaFunction.stage = ShaderStage::None;
                lambdaFunction.entryKind = ShaderEntryKind::None;
                lambdaFunction.isEntryPoint = false;
                lambdaFunction.sourceLocation = makeSourceLocation(lambdaExpr->getBeginLoc());

                FunctionLoweringState lambdaState(*state.module);
                lambdaState.functionDecl = callOperator;
                lambdaState.ownerFunctionSymbol = lambdaFunction.name;

                for (LambdaCaptureLowering &captureInfo : info.captures)
                {
                    captureInfo.parameterName = lambdaState.allocateLocalName(captureInfo.parameterName);
                    lambdaFunction.parameters.push_back(FunctionParameter{
                        .name = captureInfo.parameterName,
                        .type = captureInfo.typeName,
                        .isReference = captureInfo.isByRef,
                        .isConstReference = false,
                        .sourceLocation = captureInfo.sourceLocation,
                    });
                    if (captureInfo.closureField != nullptr)
                    {
                        lambdaState.lambdaCaptureFieldNames[captureInfo.closureField] = captureInfo.parameterName;
                    }
                    if (captureInfo.capturedDecl != nullptr)
                    {
                        lambdaState.localNames[captureInfo.capturedDecl] = captureInfo.parameterName;
                    }
                    lambdaState.localTypeNamesByName[captureInfo.parameterName] = captureInfo.typeName;
                }

                for (const clang::ParmVarDecl *paramDecl : callOperator->parameters())
                {
                    const std::string paramName = lambdaState.allocateLocalName(paramDecl->getNameAsString());
                    lambdaState.localNames[paramDecl] = paramName;
                    std::string semantic;
                    for (const std::string &rawAttribute : getAnnotationStrings(paramDecl))
                    {
                        semantic = rawAttribute;
                        break;
                    }
                    const bool isClangReference = paramDecl->getType()->isReferenceType();
                    const ParameterPassingMode passingMode = parameterPassingModeFromToken(semantic);
                    const bool isInputAttribute = passingMode == ParameterPassingMode::In;
                    const bool isOutputAttribute = passingMode == ParameterPassingMode::Out || passingMode == ParameterPassingMode::InOut;
                    const bool isReference = isClangReference || isInputAttribute || isOutputAttribute;
                    const std::string paramType = ensureType(*state.module, paramDecl->getType(), paramDecl->getLocation());
                    lambdaState.localTypeNamesByName[paramName] = paramType;
                    lambdaFunction.parameters.push_back(FunctionParameter{
                        .name = paramName,
                        .type = paramType,
                        .semanticKind = passingMode == ParameterPassingMode::Value ? builtinSemanticFromToken(semantic).kind : BuiltinSemanticKind::None,
                        .semanticIndex = passingMode == ParameterPassingMode::Value ? builtinSemanticFromToken(semantic).index : 0u,
                        .passingMode = passingMode,
                        .isReference = isReference,
                        .isConstReference = isReference && !isOutputAttribute &&
                                            (isInputAttribute || paramDecl->getType().getNonReferenceType().isConstQualified()),
                        .sourceLocation = makeSourceLocation(paramDecl->getLocation()),
                    });
                }

                if (const clang::Stmt *body = callOperator->getBody())
                {
                    lambdaFunction.body = lowerStatement(lambdaState, body);
                }
                mSyntheticFunctions.push_back(std::move(lambdaFunction));

                if (localDecl != nullptr)
                {
                    auto inserted = state.lambdaLocals.emplace(localDecl, std::move(info));
                    return &inserted.first->second;
                }
                state.immediateLambdas.push_back(std::move(info));
                return &state.immediateLambdas.back();
            }

            const LambdaLocalLowering *resolveLambdaCallTarget(FunctionLoweringState &state, const clang::Expr *calleeObject)
            {
                if (calleeObject == nullptr)
                {
                    return nullptr;
                }
                const clang::Expr *object = calleeObject->IgnoreParenImpCasts();
                if (const auto *declRef = llvm::dyn_cast<clang::DeclRefExpr>(object))
                {
                    const auto iter = state.lambdaLocals.find(declRef->getDecl());
                    if (iter != state.lambdaLocals.end())
                    {
                        return &iter->second;
                    }
                }
                if (const auto *lambdaExpr = llvm::dyn_cast_or_null<clang::LambdaExpr>(UGLC::CodeGen::stripTransparentExprWrappers(object)))
                {
                    return registerLambdaExpression(state, lambdaExpr, nullptr);
                }
                addDiagnostic(calleeObject->getBeginLoc(), "lambda call target is not a supported non-escaping local lambda.");
                return nullptr;
            }

            std::vector<Statement> lowerStatement(FunctionLoweringState &state, const clang::Stmt *stmt)
            {
                std::vector<Statement> result;
                if (stmt == nullptr)
                {
                    return result;
                }
                stmt = stripNonSemanticStatementWrappers(stmt);
                if (const auto *compoundStmt = llvm::dyn_cast<clang::CompoundStmt>(stmt))
                {
                    Statement blockStatement;
                    blockStatement.kind = StatementKind::Block;
                    blockStatement.sourceLocation = makeSourceLocation(compoundStmt->getBeginLoc());
                    for (const clang::Stmt *child : compoundStmt->body())
                    {
                        std::vector<Statement> childStatements = lowerStatement(state, child);
                        blockStatement.children.insert(blockStatement.children.end(),
                                                       std::make_move_iterator(childStatements.begin()),
                                                       std::make_move_iterator(childStatements.end()));
                    }
                    result.push_back(std::move(blockStatement));
                    return result;
                }
                if (const auto *declStmt = llvm::dyn_cast<clang::DeclStmt>(stmt))
                {
                    return lowerDeclarationStatement(state, declStmt);
                }
                if (const auto *returnStmt = llvm::dyn_cast<clang::ReturnStmt>(stmt))
                {
                    return lowerReturnStatement(state, returnStmt);
                }
                if (const auto *ifStmt = llvm::dyn_cast<clang::IfStmt>(stmt))
                {
                    return lowerIfStatement(state, ifStmt);
                }
                if (const auto *forStmt = llvm::dyn_cast<clang::ForStmt>(stmt))
                {
                    return lowerForStatement(state, forStmt);
                }
                if (const auto *whileStmt = llvm::dyn_cast<clang::WhileStmt>(stmt);
                    whileStmt != nullptr || llvm::isa<clang::DoStmt>(stmt))
                {
                    const auto *doStmt = llvm::dyn_cast<clang::DoStmt>(stmt);
                    Statement loopStatement;
                    loopStatement.kind = doStmt != nullptr ? StatementKind::Do : StatementKind::While;
                    loopStatement.sourceLocation = makeSourceLocation(stmt->getBeginLoc());
                    {
                        PendingPreStatementsScope suspendPre(state, nullptr);
                        loopStatement.expressions.push_back(lowerExpression(state, doStmt != nullptr ? doStmt->getCond() : whileStmt->getCond()));
                    }
                    const auto savedSubstitutions = state.objectResourceFieldSubstitutions;
                    loopStatement.children = lowerStatement(state, doStmt != nullptr ? doStmt->getBody() : whileStmt->getBody());
                    state.objectResourceFieldSubstitutions = savedSubstitutions;
                    result.push_back(std::move(loopStatement));
                    return result;
                }
                if (const auto *switchStmt = llvm::dyn_cast<clang::SwitchStmt>(stmt))
                {
                    Statement switchStatement;
                    switchStatement.kind = StatementKind::Switch;
                    switchStatement.sourceLocation = makeSourceLocation(switchStmt->getBeginLoc());
                    std::vector<Statement> preStatements;
                    {
                        PendingPreStatementsScope preScope(state, &preStatements);
                        switchStatement.expressions.push_back(lowerExpression(state, switchStmt->getCond()));
                    }
                    SwitchCase *currentCase = nullptr;
                    const auto savedSubstitutions = state.objectResourceFieldSubstitutions;
                    collectSwitchCasesFromStmt(state, switchStmt->getBody(), switchStatement.switchCases, currentCase, savedSubstitutions);
                    state.objectResourceFieldSubstitutions = savedSubstitutions;
                    result.insert(result.end(), std::make_move_iterator(preStatements.begin()), std::make_move_iterator(preStatements.end()));
                    result.push_back(std::move(switchStatement));
                    return result;
                }
                if (llvm::isa<clang::BreakStmt>(stmt))
                {
                    result.push_back(Statement{.kind = StatementKind::Break, .sourceLocation = makeSourceLocation(stmt->getBeginLoc())});
                    return result;
                }
                if (llvm::isa<clang::NullStmt>(stmt))
                {
                    return result;
                }
                if (const auto *attributedStmt = llvm::dyn_cast<clang::AttributedStmt>(stmt))
                {
                    return lowerStatement(state, attributedStmt->getSubStmt());
                }
                if (llvm::isa<clang::ContinueStmt>(stmt))
                {
                    result.push_back(Statement{.kind = StatementKind::Continue, .sourceLocation = makeSourceLocation(stmt->getBeginLoc())});
                    return result;
                }
                if (const auto *expr = llvm::dyn_cast<clang::Expr>(stmt))
                {
                    if (std::optional<std::vector<Statement>> erasedDrawDataStatements = lowerErasedDrawDataExpressionStatement(state, expr))
                    {
                        return std::move(*erasedDrawDataStatements);
                    }
                    std::vector<Statement> preStatements;
                    Expression loweredExpression;
                    {
                        PendingPreStatementsScope preScope(state, &preStatements);
                        loweredExpression = lowerExpression(state, expr);
                    }
                    result.insert(result.end(), std::make_move_iterator(preStatements.begin()), std::make_move_iterator(preStatements.end()));
                    if (loweredExpression.kind == ExpressionKind::Call && loweredExpression.name == "__uglir_noop")
                    {
                        return result;
                    }
                    Statement exprStatement;
                    exprStatement.kind = StatementKind::Expression;
                    exprStatement.sourceLocation = makeSourceLocation(expr->getBeginLoc());
                    exprStatement.expressions.push_back(std::move(loweredExpression));
                    result.push_back(std::move(exprStatement));
                    return result;
                }

                addDiagnostic(stmt->getBeginLoc(), std::string(stmt->getStmtClassName()) + " is not supported in Phase 3.");
                return result;
            }

            /** Lowers the variable declarations of one DeclStmt, registering lambdas and local names and skipping empty trivially initialized records. */
            std::vector<Statement> lowerDeclarationStatement(FunctionLoweringState &state, const clang::DeclStmt *declStmt)
            {
                std::vector<Statement> result;
                for (const clang::Decl *decl : declStmt->decls())
                {
                    const auto *varDecl = llvm::dyn_cast<clang::VarDecl>(decl);
                    if (varDecl == nullptr)
                    {
                        continue;
                    }
                    if (const clang::Expr *initializer = varDecl->getInit())
                    {
                        if (const auto *lambdaExpr = llvm::dyn_cast_or_null<clang::LambdaExpr>(UGLC::CodeGen::stripTransparentExprWrappers(initializer)))
                        {
                            PendingPreStatementsScope preScope(state, &result);
                            (void)registerLambdaExpression(state, lambdaExpr, varDecl);
                            continue;
                        }
                    }
                    const clang::CXXRecordDecl *varRecordDecl = recordDefinition(varDecl->getType().getNonReferenceType()->getAsCXXRecordDecl());
                    bool hasTrivialEmptyRecordInitializer = varDecl->getInit() == nullptr;
                    if (!hasTrivialEmptyRecordInitializer)
                    {
                        if (const auto *constructExpr = llvm::dyn_cast<clang::CXXConstructExpr>(varDecl->getInit()->IgnoreParenImpCasts()))
                        {
                            hasTrivialEmptyRecordInitializer = constructExpr->getNumArgs() == 0 && constructExpr->getConstructor()->isTrivial();
                        }
                    }
                    const bool isGroupSharedVariable = isGroupSharedName(canonicalRecordName(varDecl->getType()));
                    const std::vector<std::string> resourceFieldNames = (varRecordDecl != nullptr && !isGroupSharedVariable && state.module != nullptr && !state.module->reflection.arguments.enabled)
                                                                            ? collectResourceLikeFieldNames(state, varDecl->getType())
                                                                            : std::vector<std::string>{};
                    const bool isPureResourceHolderRecord = varRecordDecl != nullptr && !isGroupSharedVariable &&
                                                            !resourceFieldNames.empty() &&
                                                            resourceFieldNames.size() == collectRecordFields(varRecordDecl).size();
                    bool hasZeroArgImplicitConstructorInit = varDecl->getInit() == nullptr;
                    if (!hasZeroArgImplicitConstructorInit)
                    {
                        if (const auto *constructExpr = llvm::dyn_cast<clang::CXXConstructExpr>(varDecl->getInit()->IgnoreParenImpCasts()))
                        {
                            hasZeroArgImplicitConstructorInit = constructExpr->getNumArgs() == 0 && constructExpr->getConstructor()->isImplicit();
                        }
                    }
                    if ((hasTrivialEmptyRecordInitializer && varRecordDecl != nullptr && varRecordDecl->field_empty() && !isGroupSharedVariable) ||
                        (isPureResourceHolderRecord && hasZeroArgImplicitConstructorInit))
                    {
                        const std::string variableName = state.allocateLocalName(varDecl->getNameAsString());
                        state.localNames[varDecl] = variableName;
                        if (!isPureResourceHolderRecord)
                        {
                            std::string variableType = ensureFunctionTypeName(state, varDecl->getType(), varDecl->getLocation());
                            state.localTypeNamesByName[variableName] = variableType;
                        }
                        continue;
                    }
                    Statement variableStatement;
                    variableStatement.kind = StatementKind::VariableDeclaration;
                    variableStatement.name = state.allocateLocalName(varDecl->getNameAsString());
                    variableStatement.type = ensureFunctionTypeName(state, varDecl->getType(), varDecl->getLocation());
                    variableStatement.sourceLocation = makeSourceLocation(varDecl->getLocation());
                    state.localNames[varDecl] = variableStatement.name;
                    state.localTypeNamesByName[variableStatement.name] = variableStatement.type;
                    const bool isWorkgroupStatementType = state.module != nullptr && isWorkgroupTypeName(*state.module, variableStatement.type);
                    if (const clang::Expr *initializer = isWorkgroupStatementType ? nullptr : varDecl->getInit())
                    {
                        if (varDecl->getType()->isArrayType() &&
                            llvm::isa<clang::CXXConstructExpr>(initializer->IgnoreParenImpCasts()))
                        {
                            Expression destination;
                            destination.kind = ExpressionKind::DeclRef;
                            destination.name = variableStatement.name;
                            destination.type = variableStatement.type;
                            destination.sourceLocation = variableStatement.sourceLocation;
                            result.push_back(std::move(variableStatement));
                            appendConstructorInitializer(state, destination, *initializer->IgnoreParenImpCasts(), result);
                            continue;
                        }
                        bool omitTrivialRecordDefaultInitializer = false;
                        const bool isFramebufferVariable =
                            varRecordDecl != nullptr && isDerivedFromUGLBase(mSourceManager, varRecordDecl, UGLC::CodeGen::mUGLFrameBufferBaseName);
                        if (const auto *constructExpr = llvm::dyn_cast<clang::CXXConstructExpr>(initializer->IgnoreParenImpCasts()))
                        {
                            omitTrivialRecordDefaultInitializer =
                                constructExpr->getNumArgs() == 0 && constructExpr->getConstructor()->isTrivial() &&
                                !constructExpr->requiresZeroInitialization() &&
                                recordDefinition(varDecl->getType().getNonReferenceType()->getAsCXXRecordDecl()) != nullptr;
                        }
                        if (!omitTrivialRecordDefaultInitializer && isFramebufferVariable)
                        {
                            omitTrivialRecordDefaultInitializer = isOmissibleFramebufferDefaultInitializer(initializer);
                        }
                        if (!omitTrivialRecordDefaultInitializer)
                        {
                            std::vector<Statement> preStatements;
                            Expression loweredInit;
                            {
                                PendingPreStatementsScope preScope(state, &preStatements);
                                loweredInit = lowerExpression(state, initializer);
                            }
                            result.insert(result.end(), std::make_move_iterator(preStatements.begin()), std::make_move_iterator(preStatements.end()));
                            variableStatement.expressions.push_back(std::move(loweredInit));
                        }
                    }
                    result.push_back(std::move(variableStatement));
                }
                return result;
            }

            /** Lowers a return statement, returning the constructor result variable when a constructor body returns without a value. */
            std::vector<Statement> lowerReturnStatement(FunctionLoweringState &state, const clang::ReturnStmt *returnStmt)
            {
                std::vector<Statement> result;
                Statement returnStatement;
                returnStatement.kind = StatementKind::Return;
                returnStatement.sourceLocation = makeSourceLocation(returnStmt->getBeginLoc());
                if (const clang::Expr *returnValue = returnStmt->getRetValue())
                {
                    std::vector<Statement> preStatements;
                    Expression loweredReturn;
                    {
                        PendingPreStatementsScope preScope(state, &preStatements);
                        loweredReturn = lowerExpression(state, returnValue);
                    }
                    result.insert(result.end(), std::make_move_iterator(preStatements.begin()), std::make_move_iterator(preStatements.end()));
                    returnStatement.expressions.push_back(std::move(loweredReturn));
                }
                else if (!state.constructorResultName.empty())
                {
                    Expression receiver;
                    receiver.kind = ExpressionKind::DeclRef;
                    if (const auto typeIter = state.localTypeNamesByName.find(state.constructorResultName);
                        typeIter != state.localTypeNamesByName.end())
                    {
                        receiver.type = typeIter->second;
                    }
                    receiver.name = state.constructorResultName;
                    receiver.sourceLocation = returnStatement.sourceLocation;
                    returnStatement.expressions.push_back(std::move(receiver));
                }
                result.push_back(std::move(returnStatement));
                return result;
            }

            /** Lowers an if or if constexpr statement, wrapping init statements and condition variables in an enclosing block. */
            std::vector<Statement> lowerIfStatement(FunctionLoweringState &state, const clang::IfStmt *ifStmt)
            {
                std::vector<Statement> result;
                Statement scope;
                scope.kind = StatementKind::Block;
                scope.sourceLocation = makeSourceLocation(ifStmt->getBeginLoc());
                scope.children = lowerStatement(state, ifStmt->getInit());
                auto conditionDeclarations = lowerStatement(state, ifStmt->getConditionVariableDeclStmt());
                scope.children.insert(scope.children.end(), std::make_move_iterator(conditionDeclarations.begin()),
                                      std::make_move_iterator(conditionDeclarations.end()));
                if (ifStmt->isConstexpr())
                {
                    const auto selectedCase = ifStmt->getNondiscardedCase(mContext);
                    if (!selectedCase.has_value())
                        addDiagnostic(ifStmt->getBeginLoc(), "if constexpr remains dependent after shader semantic preparation.");
                    else
                        result = lowerStatement(state, *selectedCase);
                }
                else
                {
                    Statement ifStatement;
                    ifStatement.kind = StatementKind::If;
                    ifStatement.sourceLocation = scope.sourceLocation;
                    std::vector<Statement> preStatements;
                    {
                        PendingPreStatementsScope preScope(state, &preStatements);
                        ifStatement.expressions.push_back(lowerExpression(state, ifStmt->getCond()));
                    }
                    result.insert(result.end(), std::make_move_iterator(preStatements.begin()), std::make_move_iterator(preStatements.end()));
                    const auto savedSubstitutions = state.objectResourceFieldSubstitutions;
                    ifStatement.children = lowerStatement(state, ifStmt->getThen());
                    state.objectResourceFieldSubstitutions = savedSubstitutions;
                    ifStatement.elseChildren = lowerStatement(state, ifStmt->getElse());
                    state.objectResourceFieldSubstitutions = savedSubstitutions;
                    result.push_back(std::move(ifStatement));
                }
                if (ifStmt->getInit() != nullptr || ifStmt->getConditionVariableDeclStmt() != nullptr)
                {
                    scope.children.insert(scope.children.end(), std::make_move_iterator(result.begin()),
                                          std::make_move_iterator(result.end()));
                    result.clear();
                    result.push_back(std::move(scope));
                }
                return result;
            }

            /** Lowers a for loop into one For statement whose children start with the lowered init statements. */
            std::vector<Statement> lowerForStatement(FunctionLoweringState &state, const clang::ForStmt *forStmt)
            {
                std::vector<Statement> result;
                Statement forStatement;
                forStatement.kind = StatementKind::For;
                forStatement.sourceLocation = makeSourceLocation(forStmt->getBeginLoc());
                if (const clang::Stmt *initStmt = forStmt->getInit())
                {
                    std::vector<Statement> initStatements = lowerStatement(state, initStmt);
                    forStatement.forInitCount = static_cast<uint32_t>(initStatements.size());
                    forStatement.children.insert(forStatement.children.end(), std::make_move_iterator(initStatements.begin()), std::make_move_iterator(initStatements.end()));
                }
                if (const clang::Expr *condExpr = forStmt->getCond())
                {
                    forStatement.forHasCondition = true;
                    PendingPreStatementsScope suspendPre(state, nullptr);
                    forStatement.expressions.push_back(lowerExpression(state, condExpr));
                }
                if (const clang::Expr *incExpr = forStmt->getInc())
                {
                    forStatement.forHasIncrement = true;
                    PendingPreStatementsScope suspendPre(state, nullptr);
                    forStatement.expressions.push_back(lowerExpression(state, incExpr));
                }
                const auto savedSubstitutions = state.objectResourceFieldSubstitutions;
                std::vector<Statement> bodyStatements = lowerStatement(state, forStmt->getBody());
                state.objectResourceFieldSubstitutions = savedSubstitutions;
                forStatement.children.insert(forStatement.children.end(), std::make_move_iterator(bodyStatements.begin()), std::make_move_iterator(bodyStatements.end()));
                result.push_back(std::move(forStatement));
                return result;
            }

            void collectSwitchCasesFromStmt(
                FunctionLoweringState &state,
                const clang::Stmt *stmt,
                std::vector<SwitchCase> &cases,
                SwitchCase *&currentCase,
                const std::unordered_map<std::string, std::unordered_map<std::string, Expression>> &entrySubstitutions)
            {
                if (stmt == nullptr)
                {
                    return;
                }
                if (const auto *compoundStmt = llvm::dyn_cast<clang::CompoundStmt>(stmt))
                {
                    bool containsCaseLabel = false;
                    for (const clang::Stmt *child : compoundStmt->body())
                    {
                        if (llvm::isa<clang::SwitchCase>(child))
                        {
                            containsCaseLabel = true;
                            break;
                        }
                    }
                    if (currentCase != nullptr && !containsCaseLabel)
                    {
                        Statement blockStatement;
                        blockStatement.kind = StatementKind::Block;
                        blockStatement.sourceLocation = makeSourceLocation(compoundStmt->getBeginLoc());
                        for (const clang::Stmt *child : compoundStmt->body())
                        {
                            std::vector<Statement> loweredChild = lowerStatement(state, child);
                            blockStatement.children.insert(blockStatement.children.end(),
                                                           std::make_move_iterator(loweredChild.begin()),
                                                           std::make_move_iterator(loweredChild.end()));
                        }
                        currentCase->body.push_back(std::move(blockStatement));
                        return;
                    }
                    for (const clang::Stmt *child : compoundStmt->body())
                    {
                        collectSwitchCasesFromStmt(state, child, cases, currentCase, entrySubstitutions);
                    }
                    return;
                }
                if (const auto *caseStmt = llvm::dyn_cast<clang::CaseStmt>(stmt))
                {
                    state.objectResourceFieldSubstitutions = entrySubstitutions;
                    SwitchCase switchCase;
                    switchCase.sourceLocation = makeSourceLocation(caseStmt->getBeginLoc());
                    if (const clang::Expr *lhs = caseStmt->getLHS())
                    {
                        switchCase.labels.push_back(lowerExpression(state, lhs));
                    }
                    if (const clang::Expr *rhs = caseStmt->getRHS())
                    {
                        switchCase.labels.push_back(lowerExpression(state, rhs));
                        addDiagnostic(rhs->getBeginLoc(), "case ranges are not supported in UGLIR switch lowering.");
                    }
                    cases.push_back(std::move(switchCase));
                    currentCase = &cases.back();
                    collectSwitchCasesFromStmt(state, caseStmt->getSubStmt(), cases, currentCase, entrySubstitutions);
                    return;
                }
                if (const auto *defaultStmt = llvm::dyn_cast<clang::DefaultStmt>(stmt))
                {
                    state.objectResourceFieldSubstitutions = entrySubstitutions;
                    SwitchCase switchCase;
                    switchCase.isDefault = true;
                    switchCase.sourceLocation = makeSourceLocation(defaultStmt->getBeginLoc());
                    cases.push_back(std::move(switchCase));
                    currentCase = &cases.back();
                    collectSwitchCasesFromStmt(state, defaultStmt->getSubStmt(), cases, currentCase, entrySubstitutions);
                    return;
                }
                if (currentCase == nullptr)
                {
                    addDiagnostic(stmt->getBeginLoc(), "switch statement body contains code before the first case/default label.");
                    return;
                }
                std::vector<Statement> loweredStatements = lowerStatement(state, stmt);
                currentCase->body.insert(currentCase->body.end(),
                                         std::make_move_iterator(loweredStatements.begin()),
                                         std::make_move_iterator(loweredStatements.end()));
            }

            bool canCompareInBinary32(const clang::Expr &expr) const
            {
                if (!expr.getType()->isFloatingType())
                {
                    return false;
                }
                const clang::QualType sourceType = expr.IgnoreParenImpCasts()->getType();
                if (sourceType->isFloatingType() && mContext.getTypeSize(sourceType) == 32u)
                {
                    return true;
                }
                clang::Expr::EvalResult evaluated;
                if (!expr.isCXX11ConstantExpr(mContext) || !expr.EvaluateAsRValue(evaluated, mContext) || !evaluated.Val.isFloat())
                {
                    return false;
                }
                bool losesInformation = false;
                evaluated.Val.getFloat().convert(llvm::APFloat::IEEEsingle(), llvm::APFloat::rmNearestTiesToEven, &losesInformation);
                return !losesInformation;
            }

            Expression lowerFloatingConversionOperand(FunctionLoweringState &state, const clang::Expr &expr, const std::string &targetTypeName)
            {
                const auto targetType = describeValueType(*state.module, targetTypeName);
                if (targetType.has_value() &&
                    (targetType->scalarKind == ScalarKind::Float || targetType->scalarKind == ScalarKind::Half) &&
                    expr.getType()->isFloatingType())
                {
                    const bool isHalf = targetType->scalarKind == ScalarKind::Half;
                    const auto scalarTypeName = ensureBuiltinTypeName(*state.module, isHalf ? "f16" : "f32", expr.getBeginLoc());
                    if (const auto *conditional = llvm::dyn_cast<clang::ConditionalOperator>(expr.IgnoreParenImpCasts()))
                    {
                        Expression result;
                        result.kind = ExpressionKind::Conditional;
                        result.type = scalarTypeName;
                        result.sourceLocation = makeSourceLocation(expr.getBeginLoc());
                        result.operands.push_back(lowerExpression(state, conditional->getCond()));
                        result.operands.push_back(lowerFloatingConversionOperand(state, *conditional->getTrueExpr(), scalarTypeName));
                        result.operands.push_back(lowerFloatingConversionOperand(state, *conditional->getFalseExpr(), scalarTypeName));
                        return result;
                    }
                    clang::Expr::EvalResult evaluated;
                    if (expr.isCXX11ConstantExpr(mContext) && expr.EvaluateAsRValue(evaluated, mContext) && evaluated.Val.isFloat())
                    {
                        bool losesInformation = false;
                        evaluated.Val.getFloat().convert(isHalf ? llvm::APFloat::IEEEhalf() : llvm::APFloat::IEEEsingle(),
                                                        llvm::APFloat::rmNearestTiesToEven, &losesInformation);
                        llvm::SmallString<32> literalText;
                        evaluated.Val.getFloat().toString(literalText);
                        Expression result;
                        result.kind = ExpressionKind::Literal;
                        result.type = scalarTypeName;
                        result.sourceLocation = makeSourceLocation(expr.getBeginLoc());
                        result.value = literalText.str().str();
                        return result;
                    }
                    const clang::Expr *operandExpr = &expr;
                    if (const auto *promotion = llvm::dyn_cast<clang::ImplicitCastExpr>(expr.IgnoreParens());
                        promotion != nullptr && promotion->getCastKind() == clang::CK_FloatingCast &&
                        promotion->getSubExpr()->getType()->isFloatingType() &&
                        mContext.getTypeSize(promotion->getSubExpr()->getType()) == 32u &&
                        mContext.getTypeSize(promotion->getType()) > 32u)
                    {
                        // A binary32 value widened without arithmetic can be read
                        // directly at this already-validated binary32 boundary.
                        operandExpr = promotion->getSubExpr();
                    }
                    Expression operand = lowerExpression(state, operandExpr);
                    if (operand.type == scalarTypeName)
                    {
                        return operand;
                    }
                    Expression result;
                    result.kind = ExpressionKind::Cast;
                    result.type = scalarTypeName;
                    result.sourceLocation = makeSourceLocation(expr.getBeginLoc());
                    result.operands.push_back(std::move(operand));
                    return result;
                }
                return lowerExpression(state, &expr);
            }

            Expression lowerExpression(FunctionLoweringState &state, const clang::Expr *expr)
            {
                Expression result;
                if (expr == nullptr)
                {
                    result.type = "void";
                    return result;
                }
                const bool isValueRead = expr->isPRValue();
                // Peel transparent expression wrappers and non-numeric implicit casts without discarding nested numeric implicit casts.
                auto isNumericImplicitCastKind = [](clang::CastKind ck) {
                    switch (ck)
                    {
                    case clang::CK_IntegralCast:
                    case clang::CK_IntegralToBoolean:
                    case clang::CK_IntegralToFloating:
                    case clang::CK_FloatingToIntegral:
                    case clang::CK_FloatingToBoolean:
                    case clang::CK_FloatingCast:
                        return true;
                    default:
                        return false;
                    }
                };
                while (expr != nullptr)
                {
                    if (const auto *paren = llvm::dyn_cast<clang::ParenExpr>(expr))
                    {
                        expr = paren->getSubExpr();
                        continue;
                    }
                    if (const auto *cleanups = llvm::dyn_cast<clang::ExprWithCleanups>(expr))
                    {
                        expr = cleanups->getSubExpr();
                        continue;
                    }
                    if (const auto *mat = llvm::dyn_cast<clang::MaterializeTemporaryExpr>(expr))
                    {
                        expr = mat->getSubExpr();
                        continue;
                    }
                    if (const auto *constantExpr = llvm::dyn_cast<clang::ConstantExpr>(expr))
                    {
                        expr = constantExpr->getSubExpr();
                        continue;
                    }
                    if (const auto *bindTemp = llvm::dyn_cast<clang::CXXBindTemporaryExpr>(expr))
                    {
                        expr = bindTemp->getSubExpr();
                        continue;
                    }
                    if (const auto *impCast = llvm::dyn_cast<clang::ImplicitCastExpr>(expr);
                        impCast != nullptr && !isNumericImplicitCastKind(impCast->getCastKind()))
                    {
                        expr = impCast->getSubExpr();
                        continue;
                    }
                    break;
                }
                if (const auto *cast = llvm::dyn_cast<clang::CastExpr>(expr);
                    cast != nullptr && cast->getCastKind() == clang::CK_FloatingCast &&
                    cast->getType()->isFloatingType() && mContext.getTypeSize(cast->getType()) == 32u)
                {
                    const auto targetType = ensureFunctionTypeName(state, cast->getType(), cast->getBeginLoc());
                    return lowerFloatingConversionOperand(state, *cast->getSubExpr(), targetType);
                }
                if (const auto *cast = llvm::dyn_cast<clang::ImplicitCastExpr>(expr))
                {
                    result.kind = ExpressionKind::Cast;
                    result.type = ensureFunctionTypeName(state, cast->getType(), cast->getBeginLoc());
                    result.sourceLocation = makeSourceLocation(cast->getBeginLoc());
                    result.operands.push_back(lowerExpression(state, cast->getSubExpr()));
                    return result;
                }
                if (expr->isTypeDependent() || expr->isValueDependent())
                {
                    addDiagnostic(expr->getBeginLoc(), "dependent expression remains after shader semantic preparation.");
                    result.type = "void";
                    return result;
                }
                result.type = ensureFunctionTypeName(state, expr->getType(), expr->getBeginLoc());
                result.sourceLocation = makeSourceLocation(expr->getBeginLoc());

                if (const auto *defaultArgExpr = llvm::dyn_cast<clang::CXXDefaultArgExpr>(expr))
                {
                    return lowerExpression(state, defaultArgExpr->getExpr());
                }
                if (const auto *defaultInitExpr = llvm::dyn_cast<clang::CXXDefaultInitExpr>(expr))
                {
                    if (const clang::Expr *initializer = defaultInitExpr->getExpr())
                    {
                        return lowerExpression(state, initializer);
                    }
                    result.kind = ExpressionKind::Construct;
                    result.name = result.type;
                    normalizeConstructInfo(state, result, expr->getBeginLoc());
                    return result;
                }
                if (const auto *integerLiteral = llvm::dyn_cast<clang::IntegerLiteral>(expr))
                {
                    llvm::SmallString<32> literalText;
                    integerLiteral->getValue().toString(literalText, 10, false);
                    result.kind = ExpressionKind::Literal;
                    result.value = literalText.str().str();
                    return result;
                }
                if (const auto *floatingLiteral = llvm::dyn_cast<clang::FloatingLiteral>(expr))
                {
                    llvm::SmallString<32> literalText;
                    floatingLiteral->getValue().toString(literalText);
                    result.kind = ExpressionKind::Literal;
                    result.value = literalText.str().str();
                    return result;
                }
                if (const auto *boolLiteral = llvm::dyn_cast<clang::CXXBoolLiteralExpr>(expr))
                {
                    result.kind = ExpressionKind::Literal;
                    result.value = boolLiteral->getValue() ? "true" : "false";
                    return result;
                }
                if (const auto *thisExpr = llvm::dyn_cast<clang::CXXThisExpr>(expr))
                {
                    if (!thisExpr->isImplicit() && state.module != nullptr && !state.module->reflection.arguments.enabled &&
                        mSourceManager.isWrittenInMainFile(mSourceManager.getExpansionLoc(thisExpr->getLocation())))
                    {
                        addDiagnostic(thisExpr->getBeginLoc(),
                                      "UGL shader code does not allow explicit this-pointer access. Access members directly and omit \"this->\".");
                    }
                    if (!state.constructorResultName.empty())
                    {
                        result.kind = ExpressionKind::DeclRef;
                        result.name = state.constructorResultName;
                        if (const auto typeIter = state.localTypeNamesByName.find(result.name);
                            typeIter != state.localTypeNamesByName.end())
                        {
                            result.type = typeIter->second;
                        }
                        return result;
                    }
                    result.kind = ExpressionKind::ThisRef;
                    result.name.clear();
                    if (const auto typeIter = state.localTypeNamesByName.find("this"); typeIter != state.localTypeNamesByName.end())
                    {
                        result.type = typeIter->second;
                    }
                    return result;
                }
                if (const auto *declRef = llvm::dyn_cast<clang::DeclRefExpr>(expr))
                {
                    return lowerDeclRef(state, declRef);
                }
                if (const auto *substExpr = llvm::dyn_cast<clang::SubstNonTypeTemplateParmExpr>(expr))
                {
                    return lowerExpression(state, substExpr->getReplacement());
                }
                if (const auto *memberExpr = llvm::dyn_cast<clang::MemberExpr>(expr))
                {
                    return lowerMemberExpr(state, memberExpr);
                }
                if (const auto *dependentMemberExpr = llvm::dyn_cast<clang::CXXDependentScopeMemberExpr>(expr))
                {
                    return lowerDependentScopeMemberExpr(state, dependentMemberExpr);
                }
                if (const auto *arraySubscriptExpr = llvm::dyn_cast<clang::ArraySubscriptExpr>(expr))
                {
                    if (std::optional<Expression> folded = isValueRead ? lowerConstantArraySubscript(state, arraySubscriptExpr) : std::nullopt)
                    {
                        return *folded;
                    }
                    result.kind = ExpressionKind::Subscript;
                    result.operands.push_back(lowerExpression(state, arraySubscriptExpr->getBase()));
                    result.operands.push_back(lowerExpression(state, arraySubscriptExpr->getIdx()));
                    return result;
                }
                if (const auto *operatorCall = llvm::dyn_cast<clang::CXXOperatorCallExpr>(expr))
                {
                    return lowerOperatorCallExpr(state, operatorCall);
                }
                if (const auto *binaryOperator = llvm::dyn_cast<clang::BinaryOperator>(expr))
                {
                    if (binaryOperator->getOpcode() == clang::BO_Assign && !state.thisFieldSubstitutions.empty())
                    {
                        if (const auto *memberExpr = llvm::dyn_cast<clang::MemberExpr>(binaryOperator->getLHS()->IgnoreParenImpCasts());
                            memberExpr != nullptr && memberExpr->getBase() != nullptr &&
                            llvm::isa<clang::CXXThisExpr>(memberExpr->getBase()->IgnoreParenImpCasts()) &&
                            state.thisFieldSubstitutions.contains(memberExpr->getMemberNameInfo().getAsString()))
                        {
                            result.kind = ExpressionKind::Call;
                            result.name = "__uglir_noop";
                            result.type = "void";
                            return result;
                        }
                    }
                    result.kind = binaryOperator->isAssignmentOp() ? ExpressionKind::Store : ExpressionKind::Binary;
                    result.operatorName = clang::BinaryOperator::getOpcodeStr(binaryOperator->getOpcode()).str();
                    if (const auto *compound = llvm::dyn_cast<clang::CompoundAssignOperator>(binaryOperator))
                        result.computationType = ensureFunctionTypeName(state, compound->getComputationResultType(), compound->getBeginLoc());
                    if (binaryOperator->isComparisonOp() && canCompareInBinary32(*binaryOperator->getLHS()) &&
                        canCompareInBinary32(*binaryOperator->getRHS()))
                    {
                        const auto comparisonType = ensureBuiltinTypeName(*state.module, "f32", binaryOperator->getBeginLoc());
                        result.operands.push_back(lowerFloatingConversionOperand(state, *binaryOperator->getLHS(), comparisonType));
                        result.operands.push_back(lowerFloatingConversionOperand(state, *binaryOperator->getRHS(), comparisonType));
                    }
                    else
                    {
                        result.operands.push_back(lowerExpression(state, binaryOperator->getLHS()));
                        if (binaryOperator->getOpcode() == clang::BO_LAnd || binaryOperator->getOpcode() == clang::BO_LOr)
                        {
                            PendingPreStatementsScope suspendPre(state, nullptr);
                            result.operands.push_back(lowerExpression(state, binaryOperator->getRHS()));
                        }
                        else
                        {
                            result.operands.push_back(lowerExpression(state, binaryOperator->getRHS()));
                        }
                    }
                    return result;
                }
                if (const auto *unaryOperator = llvm::dyn_cast<clang::UnaryOperator>(expr))
                {
                    result.kind = ExpressionKind::Unary;
                    result.operatorName = clang::UnaryOperator::getOpcodeStr(unaryOperator->getOpcode()).str();
                    result.isPostfix = unaryOperator->isPostfix();
                    result.operands.push_back(lowerExpression(state, unaryOperator->getSubExpr()));
                    return result;
                }
                if (const auto *conditionalOperator = llvm::dyn_cast<clang::ConditionalOperator>(expr))
                {
                    result.kind = ExpressionKind::Conditional;
                    result.operands.push_back(lowerExpression(state, conditionalOperator->getCond()));
                    {
                        PendingPreStatementsScope suspendPre(state, nullptr);
                        result.operands.push_back(lowerExpression(state, conditionalOperator->getTrueExpr()));
                        result.operands.push_back(lowerExpression(state, conditionalOperator->getFalseExpr()));
                    }
                    return result;
                }
                if (const auto *callExpr = llvm::dyn_cast<clang::CallExpr>(expr))
                {
                    return lowerCallExpr(state, callExpr);
                }
                if (const auto *initListExpr = llvm::dyn_cast<clang::InitListExpr>(expr))
                {
                    result.kind = ExpressionKind::Construct;
                    result.name = result.type;
                    const std::string elementTargetType = [&]() -> std::string {
                        if (const auto *arrayType = mContext.getAsConstantArrayType(initListExpr->getType()))
                        {
                            return ensureFunctionTypeName(state, arrayType->getElementType(), initListExpr->getBeginLoc());
                        }
                        return result.type;
                    }();
                    for (const clang::Expr *init : initListExpr->inits())
                    {
                        result.operands.push_back(lowerFloatingConversionOperand(state, *init, elementTargetType));
                    }
                    if (const auto *arrayType = mContext.getAsConstantArrayType(initListExpr->getType());
                        arrayType != nullptr && initListExpr->hasArrayFiller())
                    {
                        const uint64_t expectedCount = arrayType->getSize().getZExtValue();
                        while (result.operands.size() < expectedCount)
                        {
                            result.operands.push_back(lowerFloatingConversionOperand(state, *initListExpr->getArrayFiller(), elementTargetType));
                        }
                    }
                    normalizeConstructInfo(state, result, initListExpr->getBeginLoc());
                    return result;
                }
                if (llvm::isa<clang::ImplicitValueInitExpr>(expr))
                {
                    result.kind = ExpressionKind::Construct;
                    result.name = result.type;
                    normalizeConstructInfo(state, result, expr->getBeginLoc());
                    return result;
                }
                if (const auto *constructExpr = llvm::dyn_cast<clang::CXXConstructExpr>(expr))
                    return lowerConstructExpression(state, *constructExpr, result.type);
                if (const auto *castExpr = llvm::dyn_cast<clang::ExplicitCastExpr>(expr))
                {
                    result.kind = ExpressionKind::Cast;
                    result.operands.push_back(lowerExpression(state, castExpr->getSubExpr()));
                    return result;
                }

                result.kind = ExpressionKind::Literal;
                result.value = "<unsupported:" + std::string(expr->getStmtClassName()) + ">";
                addDiagnostic(expr->getBeginLoc(), std::string(expr->getStmtClassName()) + " expression is not supported in Phase 3.");
                return result;
            }

            Expression lowerDeclRef(FunctionLoweringState &state, const clang::DeclRefExpr *expr)
            {
                Expression result;
                const clang::ValueDecl *valueDecl = expr->getDecl();
                const std::string valueName = valueDecl == nullptr ? std::string() : valueDecl->getNameAsString();
                const auto substitutionIter = state.valueSubstitutions.find(valueDecl);
                if (substitutionIter != state.valueSubstitutions.end())
                {
                    return substitutionIter->second;
                }
                const auto localIter = state.localNames.find(valueDecl);
                if (localIter != state.localNames.end())
                {
                    result.kind = ExpressionKind::DeclRef;
                    result.type = ensureFunctionTypeName(state, expr->getType(), expr->getBeginLoc());
                    result.sourceLocation = makeSourceLocation(expr->getBeginLoc());
                    result.name = localIter->second;
                    const auto typeIter = state.localTypeNamesByName.find(result.name);
                    if (typeIter != state.localTypeNamesByName.end())
                    {
                        result.type = typeIter->second;
                    }
                    return result;
                }
                const auto constantIter = state.integralTemplateArgumentsByName.find(valueName);
                if (constantIter != state.integralTemplateArgumentsByName.end())
                {
                    result.kind = ExpressionKind::Literal;
                    const std::string resolvedType = expr->getType().isNull() || expr->getType()->isDependentType()
                                                         ? ensureBuiltinTypeName(*state.module, "u32", expr->getBeginLoc())
                                                         : ensureFunctionTypeName(state, expr->getType(), expr->getBeginLoc());
                    result.type = resolvedType;
                    result.value = constantIter->second;
                    result.sourceLocation = makeSourceLocation(expr->getBeginLoc());
                    return result;
                }
                if (const auto *enumConstantDecl = llvm::dyn_cast_or_null<clang::EnumConstantDecl>(valueDecl))
                {
                    llvm::SmallString<32> literalText;
                    enumConstantDecl->getInitVal().toString(literalText, 10, enumConstantDecl->getType()->isSignedIntegerOrEnumerationType());
                    result.kind = ExpressionKind::Literal;
                    result.type = ensureFunctionTypeName(state, expr->getType(), expr->getBeginLoc());
                    result.value = literalText.str().str();
                    result.sourceLocation = makeSourceLocation(expr->getBeginLoc());
                    return result;
                }
                if (const auto *varDecl = llvm::dyn_cast_or_null<clang::VarDecl>(valueDecl))
                {
                    if (isSafeConstantVarDeclForUGLIR(varDecl, mContext))
                    {
                        const clang::Expr *initializer = varDecl->getAnyInitializer();
                        if (initializer != nullptr)
                        {
                            clang::Expr::EvalResult evalResult;
                            if (initializer->EvaluateAsInt(evalResult, mContext))
                            {
                                llvm::SmallString<32> literalText;
                                evalResult.Val.getInt().toString(literalText, 10, expr->getType()->isSignedIntegerOrEnumerationType());
                                result.kind = ExpressionKind::Literal;
                                result.type = ensureFunctionTypeName(state, expr->getType(), expr->getBeginLoc());
                                result.value = literalText.str().str();
                                result.sourceLocation = makeSourceLocation(expr->getBeginLoc());
                                return result;
                            }
                            llvm::APFloat floatValue(0.0f);
                            if (initializer->EvaluateAsFloat(floatValue, mContext))
                            {
                                llvm::SmallString<32> literalText;
                                floatValue.toString(literalText);
                                result.kind = ExpressionKind::Literal;
                                result.type = ensureFunctionTypeName(state, expr->getType(), expr->getBeginLoc());
                                result.value = literalText.str().str();
                                result.sourceLocation = makeSourceLocation(expr->getBeginLoc());
                                return result;
                            }
                            return lowerExpression(state, initializer);
                        }
                    }
                }
                result.kind = ExpressionKind::DeclRef;
                result.type = ensureFunctionTypeName(state, expr->getType(), expr->getBeginLoc());
                result.sourceLocation = makeSourceLocation(expr->getBeginLoc());
                result.name = valueDecl->getNameAsString();
                return result;
            }

            std::optional<Expression> lowerConstantArraySubscript(FunctionLoweringState &state, const clang::ArraySubscriptExpr *expr)
            {
                if (expr == nullptr)
                {
                    return std::nullopt;
                }
                clang::Expr::EvalResult indexResult;
                if (!expr->getIdx()->isIntegerConstantExpr(mContext) ||
                    !expr->getIdx()->EvaluateAsInt(indexResult, mContext))
                {
                    return std::nullopt;
                }
                const uint64_t elementIndex = indexResult.Val.getInt().getZExtValue();
                const clang::Expr *base = expr->getBase()->IgnoreParenImpCasts();
                const auto *declRef = llvm::dyn_cast_or_null<clang::DeclRefExpr>(base);
                const auto *varDecl = declRef == nullptr ? nullptr : llvm::dyn_cast_or_null<clang::VarDecl>(declRef->getDecl());
                if (varDecl == nullptr || !isSafeConstantVarDeclForUGLIR(varDecl, mContext))
                {
                    return std::nullopt;
                }
                const clang::Expr *initializer = varDecl->getAnyInitializer();
                const auto *initListExpr = llvm::dyn_cast_or_null<clang::InitListExpr>(initializer == nullptr ? nullptr : initializer->IgnoreParenImpCasts());
                if (initListExpr == nullptr)
                {
                    return std::nullopt;
                }
                if (elementIndex < initListExpr->getNumInits())
                {
                    return lowerExpression(state, initListExpr->getInit(static_cast<unsigned>(elementIndex)));
                }
                if (const auto *arrayType = mContext.getAsConstantArrayType(initListExpr->getType());
                    arrayType != nullptr && elementIndex < arrayType->getSize().getZExtValue() && initListExpr->hasArrayFiller())
                {
                    return lowerExpression(state, initListExpr->getArrayFiller());
                }
                return std::nullopt;
            }

            std::optional<Expression> lowerConstIntegralDefaultMember(FunctionLoweringState &state,
                                                                                    const clang::FieldDecl *fieldDecl,
                                                                                    const clang::MemberExpr *expr)
            {
                if (fieldDecl == nullptr || expr == nullptr || !fieldDecl->hasInClassInitializer())
                {
                    return std::nullopt;
                }
                if (!fieldDecl->getType().isConstQualified() || !fieldDecl->getType()->isIntegralOrEnumerationType())
                {
                    return std::nullopt;
                }

                const auto *recordDecl = llvm::dyn_cast_or_null<clang::CXXRecordDecl>(fieldDecl->getParent());
                if (recordDecl == nullptr)
                {
                    return std::nullopt;
                }
                // A value-record aggregate initializer can override its member default.
                // Only the shader receiver's immutable configuration has no such instance override.
                if (state.module == nullptr || !llvm::isa<clang::CXXThisExpr>(expr->getBase()->IgnoreParenImpCasts()) ||
                    makeUGLIRRecordSymbolName(*recordDecl) != state.module->reflection.shaderClassName)
                    return std::nullopt;
                for (const clang::CXXConstructorDecl *constructorDecl : recordDecl->ctors())
                {
                    if (constructorDecl != nullptr && !constructorDecl->isImplicit())
                    {
                        return std::nullopt;
                    }
                }

                const clang::Expr *initializer = fieldDecl->getInClassInitializer();
                if (initializer == nullptr)
                {
                    return std::nullopt;
                }
                clang::Expr::EvalResult evalResult;
                if (!initializer->EvaluateAsInt(evalResult, mContext))
                {
                    return std::nullopt;
                }

                llvm::SmallString<32> literalText;
                evalResult.Val.getInt().toString(literalText, 10, expr->getType()->isSignedIntegerOrEnumerationType());

                Expression result;
                result.kind = ExpressionKind::Literal;
                result.type = ensureFunctionTypeName(state, expr->getType(), expr->getBeginLoc());
                result.value = literalText.str().str();
                result.sourceLocation = makeSourceLocation(expr->getBeginLoc());
                return result;
            }

            Expression lowerMemberExpr(FunctionLoweringState &state, const clang::MemberExpr *expr)
            {
                if (expr != nullptr && expr->getBase() != nullptr && state.module != nullptr && !state.module->reflection.arguments.enabled)
                {
                    if (const auto *baseThis = llvm::dyn_cast<clang::CXXThisExpr>(expr->getBase()->IgnoreParenImpCasts());
                        baseThis != nullptr && !baseThis->isImplicit() &&
                        mSourceManager.isWrittenInMainFile(mSourceManager.getExpansionLoc(baseThis->getLocation())))
                    {
                        addDiagnostic(baseThis->getBeginLoc(),
                                      "UGL shader code does not allow explicit this-pointer access. Access members directly and omit \"this->\".");
                    }
                }
                Expression result;
                if (state.module != nullptr)
                {
                    if (const std::optional<std::string> resourcePath = collectErasedResourceSelectorPath(state, expr);
                        resourcePath.has_value())
                    {
                        if (const ResourceBinding *resource = findResourceByName(*state.module, *resourcePath))
                        {
                            return makeResourceDeclRefExpression(*resource,
                                (isArgumentBackedResource(*resource) && resource->resourceRole == ResourceRole::None)
                                    ? ensureFunctionTypeName(state, expr->getType(), expr->getBeginLoc())
                                    : "resource_selector");
                        }
                    }
                }
                if (state.module != nullptr && state.module->reflection.arguments.enabled &&
                    llvm::isa<clang::CXXThisExpr>(expr->getBase()->IgnoreParenImpCasts()))
                {
                    const auto *fieldDecl = llvm::dyn_cast_or_null<clang::FieldDecl>(expr->getMemberDecl());
                    const auto *recordDecl = fieldDecl == nullptr ? nullptr : llvm::dyn_cast<clang::CXXRecordDecl>(fieldDecl->getParent());
                    if (recordDecl != nullptr && makeUGLIRRecordSymbolName(*recordDecl) == state.module->reflection.shaderClassName)
                    {
                        for (const auto &parameter : state.module->reflection.arguments.parameters)
                        {
                            if (parameter.name == expr->getMemberNameInfo().getAsString())
                            {
                                result.kind = ExpressionKind::DeclRef;
                                result.type = parameter.type;
                                result.name = parameter.name;
                                result.sourceLocation = makeSourceLocation(expr->getBeginLoc());
                                return result;
                            }
                        }
                    }
                }
                if (const auto *fieldDecl = llvm::dyn_cast_or_null<clang::FieldDecl>(expr->getMemberDecl()))
                {
                    if (fieldDecl->isAnonymousStructOrUnion())
                    {
                        if (const clang::Expr *base = expr->getBase())
                        {
                            return lowerExpression(state, base);
                        }
                    }
                    if (std::optional<Expression> foldedMember = lowerConstIntegralDefaultMember(state, fieldDecl, expr))
                    {
                        return *foldedMember;
                    }
                }
                result.kind = ExpressionKind::MemberRef;
                result.type = ensureFunctionTypeName(state, expr->getType(), expr->getBeginLoc());
                result.name = expr->getMemberNameInfo().getAsString();
                result.sourceLocation = makeSourceLocation(expr->getBeginLoc());
                if (const auto *fieldDecl = llvm::dyn_cast_or_null<clang::FieldDecl>(expr->getMemberDecl()))
                {
                    const std::string fieldCanonicalName = canonicalRecordName(fieldDecl->getType());
                    if (isFramebufferAttachmentName(fieldCanonicalName))
                    {
                        result.type = ensureBuiltinTypeName(*state.module,
                                                            framebufferTextureFormatValueTypeName(textureFormatFromToken(extractTextureFormatToken(typeSpelling(fieldDecl->getType())))),
                                                            fieldDecl->getLocation());
                    }
                    const auto captureIter = state.lambdaCaptureFieldNames.find(fieldDecl);
                    if (captureIter != state.lambdaCaptureFieldNames.end())
                    {
                        result.kind = ExpressionKind::DeclRef;
                        result.name = captureIter->second;
                        return result;
                    }
                    if (const clang::Expr *base = expr->getBase())
                    {
                        if (llvm::isa<clang::CXXThisExpr>(base->IgnoreParenImpCasts()))
                        {
                            const auto substitutionIter = state.thisFieldSubstitutions.find(fieldDecl->getNameAsString());
                            if (substitutionIter != state.thisFieldSubstitutions.end())
                            {
                                return substitutionIter->second;
                            }
                        }
                    }
                }
                if (const clang::Expr *base = expr->getBase())
                {
                    Expression loweredBase = lowerExpression(state, base);
                    if (state.module != nullptr)
                    {
                        if (const Type *baseType = findTypeByName(*state.module, loweredBase.type))
                        {
                            const auto fieldIter = std::find_if(baseType->fields.begin(), baseType->fields.end(), [&result](const TypeField &field) {
                                return field.name == result.name;
                            });
                            if (fieldIter != baseType->fields.end())
                            {
                                result.type = fieldIter->type;
                            }
                        }
                        if (isVectorSwizzleName(result.name))
                        {
                            Expression *swizzleBase = &loweredBase;
                            std::optional<ValueTypeDescription> swizzleBaseType = describeValueType(*state.module, swizzleBase->type);
                            if ((!swizzleBaseType.has_value() || swizzleBaseType->vectorWidth <= 1u || swizzleBaseType->scalarKind == ScalarKind::None) &&
                                swizzleBase->kind == ExpressionKind::MemberRef &&
                                !swizzleBase->operands.empty())
                            {
                                Expression *candidateBase = &swizzleBase->operands.front();
                                std::optional<ValueTypeDescription> candidateBaseType = describeValueType(*state.module, candidateBase->type);
                                if (candidateBaseType.has_value() && candidateBaseType->vectorWidth > 1u && candidateBaseType->scalarKind != ScalarKind::None)
                                {
                                    swizzleBase = candidateBase;
                                    swizzleBaseType = candidateBaseType;
                                }
                            }
                            if (swizzleBaseType.has_value() && swizzleBaseType->vectorWidth > 1u && swizzleBaseType->scalarKind != ScalarKind::None)
                            {
                                result.type = ensureBuiltinTypeName(*state.module, makeVectorTypeName(swizzleBaseType->scalarKind, static_cast<uint32_t>(result.name.size())), expr->getBeginLoc());
                                // Copy before reassigning loweredBase because swizzleBase may alias loweredBase.operands[0].
                                Expression copiedBase = *swizzleBase;
                                loweredBase = std::move(copiedBase);
                            }
                        }
                    }
                    result.operands.push_back(std::move(loweredBase));
                }
                return result;
            }

            Expression lowerDependentScopeMemberExpr(FunctionLoweringState &state, const clang::CXXDependentScopeMemberExpr *expr)
            {
                Expression result;
                if (state.module != nullptr)
                {
                    if (const std::optional<std::string> resourcePath = collectErasedResourceSelectorPath(state, expr);
                        resourcePath.has_value())
                    {
                        if (const ResourceBinding *resource = findResourceByName(*state.module, *resourcePath))
                        {
                            return makeResourceDeclRefExpression(*resource,
                                (isArgumentBackedResource(*resource) && resource->resourceRole == ResourceRole::None)
                                    ? ensureFunctionTypeName(state, expr->getType(), expr->getBeginLoc())
                                    : "resource_selector");
                        }
                    }
                }
                result.kind = ExpressionKind::MemberRef;
                result.type = ensureFunctionTypeName(state, expr->getType(), expr->getBeginLoc());
                result.name = expr->getMemberNameInfo().getAsString();
                result.sourceLocation = makeSourceLocation(expr->getBeginLoc());
                if (const clang::Expr *base = expr->getBase())
                {
                    Expression loweredBase = lowerExpression(state, base);
                    if (state.module != nullptr)
                    {
                        if (const Type *baseType = findTypeByName(*state.module, loweredBase.type))
                        {
                            const auto fieldIter = std::find_if(baseType->fields.begin(), baseType->fields.end(), [&result](const TypeField &field) {
                                return field.name == result.name;
                            });
                            if (fieldIter != baseType->fields.end())
                            {
                                result.type = fieldIter->type;
                            }
                        }
                        if (isVectorSwizzleName(result.name))
                        {
                            const std::optional<ValueTypeDescription> swizzleBaseType = describeValueType(*state.module, loweredBase.type);
                            if (swizzleBaseType.has_value() && swizzleBaseType->vectorWidth > 1u && swizzleBaseType->scalarKind != ScalarKind::None)
                            {
                                result.type = ensureBuiltinTypeName(*state.module, makeVectorTypeName(swizzleBaseType->scalarKind, static_cast<uint32_t>(result.name.size())), expr->getBeginLoc());
                            }
                        }
                    }
                    result.operands.push_back(std::move(loweredBase));
                }
                return result;
            }

            Expression lowerCallExpr(FunctionLoweringState &state, const clang::CallExpr *expr)
            {
                Expression result;
                result.kind = ExpressionKind::Call;
                result.type = ensureFunctionTypeName(state, expr->getType(), expr->getBeginLoc());
                result.sourceLocation = makeSourceLocation(expr->getBeginLoc());
                const clang::FunctionDecl *callee = expr->getDirectCallee();
                result.name = getFunctionName(callee);
                bool prependedObject = false;
                bool handledThisSpecialization = false;
                ErasedResourceCallKind erasedResourceCallKind = ErasedResourceCallKind::None;
                std::optional<Expression> erasedResourceSelector;
                const clang::Expr *userMemberObjectExpr = nullptr;
                clang::QualType userMemberObjectType;
                const auto *memberCallExpr = llvm::dyn_cast<clang::CXXMemberCallExpr>(expr);
                const auto *method = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(callee);
                const bool operatorHasObject = llvm::isa<clang::CXXOperatorCallExpr>(expr) && method != nullptr && !method->isStatic();
                if (memberCallExpr != nullptr || operatorHasObject)
                {
                    const clang::Expr *objectExpr = memberCallExpr != nullptr
                                                       ? memberCallExpr->getImplicitObjectArgument() : expr->getArg(0);
                    const std::string objectTypeName = objectExpr == nullptr ? std::string() : canonicalRecordName(objectExpr->getType());
                    const std::string calleeName = callee == nullptr ? std::string() : callee->getNameAsString();
                    const bool isMemberConversionOperator = llvm::isa_and_nonnull<clang::CXXConversionDecl>(callee) ||
                                                            calleeName.rfind("operator ", 0) == 0;
                    if (isMemberConversionOperator && objectExpr != nullptr && !isUserAuthoredFunction(mSourceManager, callee))
                    {
                        Expression objectExpression = lowerExpression(state, objectExpr);
                        if (objectExpression.type == result.type)
                        {
                            return objectExpression;
                        }
                        result.kind = ExpressionKind::Cast;
                        result.operands.push_back(std::move(objectExpression));
                        return result;
                    }
                    const ErasedResourceCallKind erasedBufferCallKind = isBufferComponentDataPackName(objectTypeName)
                                                                            ? classifyErasedBufferComponentCall(calleeName)
                                                                            : ErasedResourceCallKind::None;
                    const ErasedResourceCallKind erasedTextureCallKind = isTextureComponentDataPackName(objectTypeName)
                                                                             ? classifyErasedTextureComponentCall(calleeName)
                                                                             : ErasedResourceCallKind::None;
                    const ErasedResourceCallKind erasedDrawDataCallKind = isDrawDataPackName(objectTypeName)
                                                                              ? classifyErasedDrawDataCall(calleeName)
                                                                              : ErasedResourceCallKind::None;
                    if (erasedBufferCallKind != ErasedResourceCallKind::None ||
                        erasedTextureCallKind != ErasedResourceCallKind::None ||
                        erasedDrawDataCallKind != ErasedResourceCallKind::None)
                    {
                        erasedResourceCallKind = erasedBufferCallKind != ErasedResourceCallKind::None
                                                     ? erasedBufferCallKind
                                                     : (erasedTextureCallKind != ErasedResourceCallKind::None ? erasedTextureCallKind : erasedDrawDataCallKind);
                        result.name.clear();
                        if (objectExpr != nullptr)
                        {
                            const std::optional<std::string> erasedResourcePath = collectErasedResourceSelectorPath(state, objectExpr);
                            if (!erasedResourcePath.has_value() || erasedResourcePath->empty())
                            {
                                addDiagnostic(objectExpr->getBeginLoc(), "lowered indexed-resource call could not resolve its reflected resource selector.");
                            }
                            else
                            {
                                erasedResourceSelector = makeErasedResourceSelectorExpression(*erasedResourcePath, objectExpr->getBeginLoc());
                            }
                            prependedObject = true;
                        }
                    }
                    else if (isSampledTextureResourceName(objectTypeName) ||
                        isStorageTextureResourceName(objectTypeName) ||
                        isTextureAccessPackerName(objectTypeName) ||
                        isUniformBufferDataPackerName(objectTypeName) ||
                        isSamplerResourceName(objectTypeName) ||
                        isFramebufferAttachmentName(objectTypeName) ||
                        isBindGroupHandleName(objectTypeName) ||
                        isRenderSetHandleName(objectTypeName) ||
                        isRenderSetViewHandleName(objectTypeName))
                    {
                        result.name = callee == nullptr ? std::string() : callee->getNameAsString();
                        if (objectExpr != nullptr)
                        {
                            result.operands.push_back(lowerExpression(state, objectExpr));
                            prependedObject = true;
                        }
                        const IntrinsicCallKind resourceIntrinsic = classifyTextureIntrinsicCallKind(result.name);
                        if (resourceIntrinsic == IntrinsicCallKind::TextureRead && isUniformBufferDataPackerName(objectTypeName))
                        {
                            result.intrinsicCallKind = IntrinsicCallKind::UniformBufferRead;
                        }
                        else if (resourceIntrinsic == IntrinsicCallKind::TextureRead && isFramebufferAttachmentName(objectTypeName))
                        {
                            result.intrinsicCallKind = IntrinsicCallKind::InputAttachmentRead;
                        }
                        else
                        {
                            result.intrinsicCallKind = resourceIntrinsic;
                        }
                    }
                    else if (objectExpr != nullptr)
                    {
                        if (state.module != nullptr)
                        {
                            const IntrinsicCallKind resourceIntrinsic = classifyTextureIntrinsicCallKind(calleeName);
                            if (resourceIntrinsic != IntrinsicCallKind::None)
                            {
                                if (const auto resourcePath = collectErasedResourceSelectorPath(state, objectExpr); resourcePath.has_value())
                                {
                                    if (const ResourceBinding *resource = findResourceByName(*state.module, *resourcePath))
                                    {
                                        result.name = calleeName;
                                        result.operands.push_back(makeResourceDeclRefExpression(*resource));
                                        prependedObject = true;
                                        result.intrinsicCallKind = resourceIntrinsic;
                                    }
                                }
                                if (!prependedObject)
                                {
                                    Expression objectExpression = lowerExpression(state, objectExpr);
                                    if (isResourceLikeHelperParameterType(*state.module, objectExpression.type))
                                    {
                                        result.name = calleeName;
                                        result.operands.push_back(std::move(objectExpression));
                                        prependedObject = true;
                                        result.intrinsicCallKind = resourceIntrinsic;
                                    }
                                }
                            }
                        }
                        if (!prependedObject && getAnalyzableDefinition(callee) != nullptr && isUserAuthoredFunction(mSourceManager, getAnalyzableDefinition(callee)))
                        {
                            result.name = getFunctionName(callee);
                            userMemberObjectExpr = objectExpr;
                            userMemberObjectType = objectExpr->getType();
                        }
                    }
                }
                if (callee != nullptr && result.type.find("dependent") != std::string::npos)
                {
                    result.type = ensureFunctionTypeName(state, callee->getReturnType(), callee->getLocation());
                }
                std::vector<Expression> loweredArguments;
                loweredArguments.reserve(expr->getNumArgs());
                for (unsigned argumentIndex = operatorHasObject ? 1u : 0u; argumentIndex < expr->getNumArgs(); ++argumentIndex)
                {
                    const clang::Expr *arg = expr->getArg(argumentIndex);
                    const unsigned parameterIndex = argumentIndex - (operatorHasObject ? 1u : 0u);
                    bool isOutput = false;
                    if (callee != nullptr && parameterIndex < callee->getNumParams())
                    {
                        for (const std::string &attribute : getAnnotationStrings(callee->getParamDecl(parameterIndex)))
                        {
                            const ParameterPassingMode mode = parameterPassingModeFromToken(attribute);
                            isOutput = isOutput || mode == ParameterPassingMode::Out || mode == ParameterPassingMode::InOut;
                        }
                    }
                    if (isOutput)
                    {
                        if (callee != nullptr && parameterIndex < callee->getNumParams() && state.module != nullptr)
                        {
                            const clang::ParmVarDecl *paramDecl = callee->getParamDecl(parameterIndex);
                            const std::string paramTypeName = ensureFunctionTypeName(state, shaderParameterType(paramDecl), paramDecl->getLocation());
                            if (isResourceLikeHelperParameterType(*state.module, paramTypeName))
                            {
                                const std::string canonicalParamType = canonicalRecordName(paramDecl->getType());
                                const bool isSampled = isSampledTextureResourceName(canonicalParamType) || isSamplerResourceName(canonicalParamType);
                                addDiagnostic(paramDecl->getLocation(),
                                              std::string("shader helper parameter \"") + paramDecl->getNameAsString() +
                                                  "\" uses a " + (isSampled ? "sampled texture/sampler handle" : "shader resource handle") +
                                                  " with [[OUT]] or [[INOUT]], but " +
                                                  (isSampled ? "sampled texture/sampler helper parameters" : "shader resource helper parameters") +
                                                  " can only be input parameters.");
                            }
                        }
                        arg = arg->IgnoreParenImpCasts();
                        // OUT annotations use C++ value parameters; remove the implicit copy of the destination.
                        const auto *copy = llvm::dyn_cast<clang::CXXConstructExpr>(arg);
                        if (copy != nullptr && copy->getNumArgs() == 1 && copy->getConstructor()->isCopyOrMoveConstructor())
                        {
                            arg = copy->getArg(0)->IgnoreParenImpCasts();
                        }
                        if (!arg->isLValue() || arg->getType().isConstQualified())
                        {
                            addDiagnostic(arg->getBeginLoc(), "Shader output argument requires a writable lvalue.");
                        }
                    }
                    loweredArguments.push_back(lowerExpression(state, arg));
                }

                if (erasedResourceCallKind != ErasedResourceCallKind::None)
                {
                    if (isErasedDrawDataStoreCall(erasedResourceCallKind))
                    {
                        addDiagnostic(expr->getBeginLoc(), "draw-data out-parameter call must be lowered as a statement.");
                        return result;
                    }
                    if (state.module == nullptr || !erasedResourceSelector.has_value())
                    {
                        addDiagnostic(expr->getBeginLoc(), "lowered indexed-resource call could not resolve its reflected resource selector.");
                        return result;
                    }
                    result.operands.clear();
                    result.operands.push_back(std::move(*erasedResourceSelector));
                    for (Expression &argument : loweredArguments)
                    {
                        result.operands.push_back(std::move(argument));
                    }
                    return expandErasedResourceCallExpression(state, erasedResourceCallKind, std::move(result));
                }

                std::unordered_map<const clang::ValueDecl *, Expression> initResourceParamSubstitutions;
                if (userMemberObjectExpr != nullptr && callee != nullptr && state.module != nullptr)
                {
                    Expression objectExpression = lowerExpression(state, userMemberObjectExpr);
                    const std::string objectName = objectExpression.kind == ExpressionKind::DeclRef ? objectExpression.name : std::string();
                    const std::vector<std::string> resourceFieldNames = collectResourceLikeFieldNames(state, userMemberObjectType);
                    if (callee->getNameAsString() == "init" && !objectName.empty() && !resourceFieldNames.empty())
                    {
                        const size_t substitutionCount = std::min(resourceFieldNames.size(), loweredArguments.size());
                        const clang::FunctionDecl *initDef = getAnalyzableDefinition(callee);
                        for (size_t index = 0; index < substitutionCount; ++index)
                        {
                            if (isResourceLikeHelperParameterType(*state.module, loweredArguments[index].type))
                            {
                                state.objectResourceFieldSubstitutions[objectName][resourceFieldNames[index]] = loweredArguments[index];
                                if (initDef != nullptr && index < initDef->getNumParams())
                                {
                                    initResourceParamSubstitutions[initDef->getParamDecl(static_cast<unsigned>(index))] = loweredArguments[index];
                                }
                            }
                        }
                        const auto *initBody = initDef != nullptr ? llvm::dyn_cast_or_null<clang::CompoundStmt>(initDef->getBody()) : nullptr;
                        if (initBody == nullptr || initBody->size() <= substitutionCount)
                        {
                            result.name = "__uglir_noop";
                            result.type = "void";
                            result.operands.clear();
                            return result;
                        }
                    }

                    const std::unordered_map<std::string, Expression> *fieldSubstitutions = nullptr;
                    if (objectName == "this")
                    {
                        fieldSubstitutions = &state.thisFieldSubstitutions;
                    }
                    else if (!objectName.empty())
                    {
                        const auto substitutionIter = state.objectResourceFieldSubstitutions.find(objectName);
                        if (substitutionIter != state.objectResourceFieldSubstitutions.end())
                        {
                            fieldSubstitutions = &substitutionIter->second;
                        }
                    }

                    if (fieldSubstitutions != nullptr && !fieldSubstitutions->empty())
                    {
                        const std::string specializedName = makeThisResourceSpecializedHelperName(callee, *fieldSubstitutions);
                        result.name = specializedName;
                        handledThisSpecialization = true;
                        const clang::CXXRecordDecl *objRecord = recordDefinition(userMemberObjectType.getNonReferenceType()->getAsCXXRecordDecl());
                        bool needsThisOperand = false;
                        if (objRecord != nullptr)
                        {
                            for (const clang::FieldDecl *fieldDecl : collectRecordFields(objRecord))
                            {
                                if (fieldDecl != nullptr && !fieldSubstitutions->contains(fieldDecl->getNameAsString()))
                                {
                                    needsThisOperand = true;
                                    break;
                                }
                            }
                        }
                        if (needsThisOperand && !prependedObject)
                        {
                            result.operands.push_back(std::move(objectExpression));
                            prependedObject = true;
                        }
                        if (mSyntheticFunctionNames.insert(specializedName).second)
                        {
                            mSyntheticFunctions.push_back(lowerFunction(*state.module,
                                                                        callee,
                                                                        false,
                                                                        ShaderStage::None,
                                                                        ShaderEntryKind::None,
                                                                        {1, 1, 1},
                                                                        specializedName,
                                                                        initResourceParamSubstitutions,
                                                                        *fieldSubstitutions));
                        }
                    }
                    else if (!prependedObject)
                    {
                        if (!isStatelessRecordType(userMemberObjectType))
                        {
                            result.operands.push_back(std::move(objectExpression));
                            prependedObject = true;
                        }
                        enqueueUserHelper(callee);
                    }
                }

                bool usesResourceSpecialization = false;
                std::unordered_map<const clang::ValueDecl *, Expression> valueSubstitutions;
                std::vector<Expression> resourceArguments;
                std::vector<Expression> resourceCaptureArguments;
                const clang::FunctionDecl *definition = getAnalyzableDefinition(callee);
                if (!prependedObject && !handledThisSpecialization && definition != nullptr && state.module != nullptr && isUserAuthoredFunction(mSourceManager, definition))
                {
                    const unsigned argumentCount = std::min<unsigned>(definition->getNumParams(), static_cast<unsigned>(loweredArguments.size()));
                    for (unsigned index = 0; index < argumentCount; ++index)
                    {
                        const Expression &argument = loweredArguments[index];
                        if (isResourceLikeHelperParameterType(*state.module, argument.type))
                        {
                            std::string unresolvedLocalName;
                            if (!state.module->reflection.arguments.enabled &&
                                isUnresolvedLocalResourceVariable(state, argument, unresolvedLocalName))
                            {
                                addDiagnostic(expr->getBeginLoc(),
                                              "passing local resource variable \"" + unresolvedLocalName +
                                                  "\" to helper \"" + definition->getNameAsString() +
                                                  "\" is not supported in BindGroup mode; pass the resource expression directly or use constructor Args mode.");
                                continue;
                            }
                            valueSubstitutions[definition->getParamDecl(index)] = argument;
                            resourceArguments.push_back(argument);
                            collectResourceSpecializationCaptures(*state.module, argument, resourceCaptureArguments);
                            usesResourceSpecialization = true;
                        }
                    }
                }
                const std::vector<Expression> extraResourceCaptureArguments = usesResourceSpecialization
                                                                                   ? getResourceSpecializationExtraCaptures(definition, valueSubstitutions, resourceCaptureArguments)
                                                                                   : std::vector<Expression>();
                if (usesResourceSpecialization)
                {
                    const std::string specializedName = makeResourceSpecializedHelperName(definition, resourceArguments);
                    result.name = specializedName;
                    if (mSyntheticFunctionNames.insert(specializedName).second)
                    {
                        Function specializedFunction = lowerFunction(*state.module,
                                                                      definition,
                                                                      false,
                                                                      ShaderStage::None,
                                                                      ShaderEntryKind::None,
                                                                      {1, 1, 1},
                                                                      specializedName,
                                                                      valueSubstitutions);
                        appendResourceSpecializationCaptureParameters(specializedFunction, extraResourceCaptureArguments);
                        mSyntheticFunctions.push_back(std::move(specializedFunction));
                    }
                }
                else if (!prependedObject && !handledThisSpecialization)
                {
                    enqueueUserHelper(callee);
                }

                for (Expression &argument : loweredArguments)
                {
                    if (state.module != nullptr &&
                        (usesResourceSpecialization || !initResourceParamSubstitutions.empty()) &&
                        isResourceLikeHelperParameterType(*state.module, argument.type))
                    {
                        continue;
                    }
                    const Type *argumentType = state.module == nullptr ? nullptr : findModuleType(*state.module, argument.type);
                    if (argumentType != nullptr && argumentType->kind == TypeKind::Resource)
                    {
                        continue;
                    }
                    result.operands.push_back(std::move(argument));
                }
                for (const Expression &capture : extraResourceCaptureArguments)
                {
                    result.operands.push_back(capture);
                }
                if (result.intrinsicCallKind == IntrinsicCallKind::None && state.module != nullptr && !result.operands.empty())
                {
                    const IntrinsicCallKind resourceIntrinsic = classifyTextureIntrinsicCallKind(result.name);
                    if (resourceIntrinsic != IntrinsicCallKind::None &&
                        isResourceLikeHelperParameterType(*state.module, result.operands.front().type))
                    {
                        result.intrinsicCallKind = resourceIntrinsic;
                    }
                }
                if (result.intrinsicCallKind == IntrinsicCallKind::None &&
                    !(callee != nullptr && isUserAuthoredFunction(mSourceManager, callee)))
                {
                    result.intrinsicCallKind = classifyCallIntrinsicCallKind(result.name);
                }
                if (state.module != nullptr)
                {
                    const std::string entryDesc = "\"" + state.module->reflection.entryName + "\" is a " +
                                                  describeEntryKindForDiagnostic(state.module->reflection.entryKind) + " shader entry.";
                    if ((result.intrinsicCallKind == IntrinsicCallKind::DiscardFragment || result.intrinsicCallKind == IntrinsicCallKind::Clip) &&
                        !isFragmentKillCapableEntryKind(state.module->reflection.entryKind))
                    {
                        addDiagnostic(expr->getBeginLoc(),
                                      std::string(getFragmentKillIntrinsicDiagnosticName(result.intrinsicCallKind)) +
                                          "() is only supported in fragment or pixel-local shaders, but " + entryDesc);
                    }
                    else if (state.module->reflection.entryKind != ShaderEntryKind::Compute)
                    {
                        const std::string displayName = callee != nullptr ? callee->getNameAsString() : result.name;
                        switch (result.intrinsicCallKind)
                        {
                        case IntrinsicCallKind::GroupMemoryBarrier:
                        case IntrinsicCallKind::GroupMemoryBarrierWithGroupSync:
                        case IntrinsicCallKind::DeviceMemoryBarrier:
                        case IntrinsicCallKind::DeviceMemoryBarrierWithGroupSync:
                        case IntrinsicCallKind::AllMemoryBarrier:
                        case IntrinsicCallKind::AllMemoryBarrierWithGroupSync:
                            addDiagnostic(expr->getBeginLoc(), displayName + "() is only supported in compute shaders, but " + entryDesc);
                            break;
                        case IntrinsicCallKind::WaveGetLaneIndex:
                        case IntrinsicCallKind::WaveGetLaneCount:
                            addDiagnostic(expr->getBeginLoc(), "WaveGetLaneIndex() and WaveGetLaneCount() are currently only supported in compute shaders, but " + entryDesc);
                            break;
                        case IntrinsicCallKind::WaveReadLaneAt:
                            addDiagnostic(expr->getBeginLoc(), "WaveReadLaneAt() is currently only supported in compute shaders, but " + entryDesc + " Use QuadReadLaneAt() if quad semantics were intended.");
                            break;
                        case IntrinsicCallKind::WaveActiveBallot:
                        case IntrinsicCallKind::WaveActiveCountBits:
                        case IntrinsicCallKind::WavePrefixCountBits:
                        case IntrinsicCallKind::WavePrefixSum:
                        case IntrinsicCallKind::WaveReadLaneFirst:
                        case IntrinsicCallKind::WaveMatch:
                            addDiagnostic(expr->getBeginLoc(), displayName + "() is currently only supported in compute shaders, but " + entryDesc);
                            break;
                        default:
                            break;
                        }
                    }
                }
                return result;
            }

            /** Preserves the float arithmetic followed by half conversion defined by UGL half operators. */
            Expression preserveHalfArithmetic(FunctionLoweringState &state, Expression result, clang::SourceLocation location)
            {
                const std::string &op = result.operatorName;
                if (state.module == nullptr ||
                    (op != "+" && op != "-" && op != "*" && op != "/" &&
                     op != "+=" && op != "-=" && op != "*=" && op != "/="))
                {
                    return result;
                }
                ScalarKind scalarKind = ScalarKind::None;
                uint32_t width = 0;
                if (!describeConstructValueShape(*state.module, result.type, scalarKind, width) || scalarKind != ScalarKind::Half)
                {
                    return result;
                }
                const std::string floatType = ensureBuiltinTypeName(*state.module,
                    width == 1u ? "f32" : "float" + std::to_string(width), location);
                if (result.kind == ExpressionKind::Store)
                {
                    result.computationType = floatType;
                    return result;
                }
                Expression rounded;
                rounded.kind = ExpressionKind::Cast;
                rounded.type = result.type;
                rounded.sourceLocation = result.sourceLocation;
                result.type = floatType;
                for (Expression &operand : result.operands)
                {
                    ScalarKind operandKind = ScalarKind::None;
                    uint32_t operandWidth = 0;
                    if (!describeConstructValueShape(*state.module, operand.type, operandKind, operandWidth))
                    {
                        continue;
                    }
                    Expression converted;
                    converted.kind = ExpressionKind::Cast;
                    converted.type = ensureBuiltinTypeName(*state.module,
                        operandWidth == 1u ? "f32" : "float" + std::to_string(operandWidth), location);
                    converted.sourceLocation = operand.sourceLocation;
                    converted.operands.push_back(std::move(operand));
                    operand = std::move(converted);
                }
                rounded.operands.push_back(std::move(result));
                return rounded;
            }

            Expression lowerOperatorCallExpr(FunctionLoweringState &state, const clang::CXXOperatorCallExpr *expr)
            {
                Expression result;
                result.type = ensureFunctionTypeName(state, expr->getType(), expr->getBeginLoc());
                result.sourceLocation = makeSourceLocation(expr->getBeginLoc());
                const auto *resolvedOperator = expr->getDirectCallee();
                const auto *method = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(resolvedOperator);
                if (resolvedOperator != nullptr && isUserAuthoredFunction(mSourceManager, resolvedOperator) &&
                    !resolvedOperator->isDefaulted() &&
                    (method == nullptr || !method->getParent()->isLambda()))
                {
                    return lowerCallExpr(state, expr);
                }
                const clang::OverloadedOperatorKind op = expr->getOperator();
                if (expr->getNumArgs() == 0)
                {
                    const clang::FunctionDecl *callee = expr->getDirectCallee();
                    const std::string calleeName = callee == nullptr ? std::string() : callee->getNameAsString();
                    const bool isMemberConversionOperator = llvm::isa_and_nonnull<clang::CXXConversionDecl>(callee) ||
                                                            calleeName.rfind("operator ", 0) == 0;
                    const auto *calleeMemberExpr = llvm::dyn_cast_or_null<clang::MemberExpr>(
                        expr->getCallee() == nullptr ? nullptr : expr->getCallee()->IgnoreParenImpCasts());
                    if (isMemberConversionOperator && calleeMemberExpr != nullptr && calleeMemberExpr->getBase() != nullptr)
                    {
                        Expression objectExpression = lowerExpression(state, calleeMemberExpr->getBase());
                        if (objectExpression.type == result.type)
                        {
                            return objectExpression;
                        }
                        result.kind = ExpressionKind::Cast;
                        result.operands.push_back(std::move(objectExpression));
                        return result;
                    }
                }
                if (op == clang::OO_Arrow && expr->getNumArgs() == 1)
                {
                    return lowerExpression(state, expr->getArg(0));
                }
                if (op == clang::OO_Subscript && expr->getNumArgs() >= 2)
                {
                    result.kind = ExpressionKind::Subscript;
                    result.operands.push_back(lowerExpression(state, expr->getArg(0)));
                    const clang::Expr *index = expr->getArg(1);
                    const auto *method = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(expr->getDirectCallee());
                    const auto owner = method == nullptr ? std::string() : qualifiedName(method->getParent());
                    if (owner == mUGLShaderStructuredBufferName || owner == mUGLShaderRWStructuredBufferName ||
                        owner == "std::array" || owner == "eastl::array")
                    {
                        if (const auto *promotion = llvm::dyn_cast<clang::ImplicitCastExpr>(index->IgnoreParens());
                            promotion != nullptr && promotion->getCastKind() == clang::CK_IntegralCast &&
                            mContext.getTypeSize(promotion->getType()) == 64u &&
                            mContext.getTypeSize(promotion->getSubExpr()->getType()) == 32u)
                        {
                            // Buffer wrappers and fixed arrays accept a host 64-bit index;
                            // its shader intrinsic consumes the original 32-bit index.
                            index = promotion->getSubExpr();
                        }
                    }
                    result.operands.push_back(lowerExpression(state, index));
                    return result;
                }
                if (op == clang::OO_Equal && expr->getNumArgs() >= 2)
                {
                    if (!state.thisFieldSubstitutions.empty())
                    {
                        if (const auto *memberExpr = llvm::dyn_cast<clang::MemberExpr>(expr->getArg(0)->IgnoreParenImpCasts());
                            memberExpr != nullptr && memberExpr->getBase() != nullptr &&
                            llvm::isa<clang::CXXThisExpr>(memberExpr->getBase()->IgnoreParenImpCasts()) &&
                            state.thisFieldSubstitutions.contains(memberExpr->getMemberNameInfo().getAsString()))
                        {
                            result.kind = ExpressionKind::Call;
                            result.name = "__uglir_noop";
                            result.type = "void";
                            return result;
                        }
                    }
                    result.kind = ExpressionKind::Store;
                    result.operatorName = "=";
                    result.operands.push_back(lowerExpression(state, expr->getArg(0)));
                    result.operands.push_back(lowerExpression(state, expr->getArg(1)));
                    return result;
                }
                if (expr->getNumArgs() == 1)
                {
                    if (op == clang::OO_Plus)
                    {
                        return lowerExpression(state, expr->getArg(0));
                    }
                    if (op == clang::OO_Minus || op == clang::OO_Exclaim || op == clang::OO_Tilde)
                    {
                        result.kind = ExpressionKind::Unary;
                        result.operatorName = clang::getOperatorSpelling(op);
                        result.operands.push_back(lowerExpression(state, expr->getArg(0)));
                        return result;
                    }
                }
                if (expr->getNumArgs() >= 2)
                {
                    switch (op)
                    {
                    case clang::OO_PlusEqual:
                    case clang::OO_MinusEqual:
                    case clang::OO_StarEqual:
                    case clang::OO_SlashEqual:
                    case clang::OO_PercentEqual:
                    case clang::OO_CaretEqual:
                    case clang::OO_AmpEqual:
                    case clang::OO_PipeEqual:
                    case clang::OO_LessLessEqual:
                    case clang::OO_GreaterGreaterEqual:
                        result.kind = ExpressionKind::Store;
                        result.operatorName = clang::getOperatorSpelling(op);
                        result.operands.push_back(lowerExpression(state, expr->getArg(0)));
                        result.operands.push_back(lowerExpression(state, expr->getArg(1)));
                        return preserveHalfArithmetic(state, std::move(result), expr->getBeginLoc());
                    case clang::OO_Plus:
                    case clang::OO_Minus:
                    case clang::OO_Star:
                    case clang::OO_Slash:
                    case clang::OO_Percent:
                    case clang::OO_Amp:
                    case clang::OO_Pipe:
                    case clang::OO_Caret:
                    case clang::OO_LessLess:
                    case clang::OO_GreaterGreater:
                    case clang::OO_AmpAmp:
                    case clang::OO_PipePipe:
                    case clang::OO_EqualEqual:
                    case clang::OO_ExclaimEqual:
                    case clang::OO_Less:
                    case clang::OO_Greater:
                    case clang::OO_LessEqual:
                    case clang::OO_GreaterEqual:
                        result.kind = ExpressionKind::Binary;
                        result.operatorName = clang::getOperatorSpelling(op);
                        result.isEagerLogical = op == clang::OO_AmpAmp || op == clang::OO_PipePipe;
                        result.operands.push_back(lowerExpression(state, expr->getArg(0)));
                        result.operands.push_back(lowerExpression(state, expr->getArg(1)));
                        return preserveHalfArithmetic(state, std::move(result), expr->getBeginLoc());
                    default:
                        break;
                    }
                }
                if (op == clang::OO_Call && expr->getNumArgs() >= 1)
                {
                    if (const LambdaLocalLowering *lambdaInfo = resolveLambdaCallTarget(state, expr->getArg(0)))
                    {
                        result.kind = ExpressionKind::Call;
                        result.name = lambdaInfo->functionName;
                        for (const LambdaCaptureLowering &capture : lambdaInfo->captures)
                        {
                            result.operands.push_back(capture.operand);
                        }
                        for (unsigned index = 1; index < expr->getNumArgs(); ++index)
                        {
                            result.operands.push_back(lowerExpression(state, expr->getArg(index)));
                        }
                        return result;
                    }
                }

                result.kind = ExpressionKind::Call;
                const clang::FunctionDecl *callee = expr->getDirectCallee();
                if (callee != nullptr)
                {
                    result.name = getFunctionName(callee);
                    enqueueUserHelper(callee);
                }
                else
                {
                    result.name = clang::getOperatorSpelling(op);
                }
                for (const clang::Expr *arg : expr->arguments())
                {
                    Expression argument = lowerExpression(state, arg);
                    const Type *argumentType = state.module == nullptr ? nullptr : findModuleType(*state.module, argument.type);
                    if (argumentType != nullptr && argumentType->kind == TypeKind::Resource)
                    {
                        continue;
                    }
                    result.operands.push_back(std::move(argument));
                }
                if (result.intrinsicCallKind == IntrinsicCallKind::None &&
                    !(callee != nullptr && isUserAuthoredFunction(mSourceManager, callee)))
                {
                    result.intrinsicCallKind = classifyCallIntrinsicCallKind(result.name);
                }
                return result;
            }

            void enqueueUserHelper(const clang::FunctionDecl *functionDecl)
            {
                const clang::FunctionDecl *definition = getAnalyzableDefinition(functionDecl);
                const std::string key = getFunctionName(definition);
                if (definition == nullptr || key.empty() || !isUserAuthoredFunction(mSourceManager, definition) || !mQueuedHelpers.insert(key).second)
                {
                    return;
                }
                mHelperQueue.push_back(definition);
            }

            const clang::FunctionDecl *getAnalyzableDefinition(const clang::FunctionDecl *functionDecl) const
            {
                const clang::FunctionDecl *definition = nullptr;
                return (functionDecl != nullptr && functionDecl->hasBody(definition)) ? definition : nullptr;
            }

            std::string getFunctionName(const clang::FunctionDecl *functionDecl) const
            {
                return functionDecl == nullptr ? std::string{} : makeUGLIRFunctionSymbolName(*functionDecl);
            }

            clang::ASTContext &mContext;
            clang::SourceManager &mSourceManager;
            UGLIRLoweringResult mResult;
            Module mClassResourceModule;
            Module *mActiveModule = nullptr;
            std::vector<const clang::FunctionDecl *> mHelperQueue;
            std::unordered_set<std::string> mQueuedHelpers;
            std::unordered_set<std::string> mLoweredHelpers;
            std::unordered_set<std::string> mSyntheticFunctionNames;
            std::vector<Function> mSyntheticFunctions;
            /** Clears cached module-pointer type lookup entries so stack-reused Module instances never alias. */
            void resetTypeLookupCache() const
            {
                mCachedTypesModule = nullptr;
                mTypeIndexByName.clear();
            }

            /** Binds mActiveModule and clears the per-module type lookup cache on both scope entry and exit. */
            struct ActiveModuleScopeGuard
            {
                UGLIRLowerer &lowerer;

                ActiveModuleScopeGuard(UGLIRLowerer &owner, Module *module)
                    : lowerer(owner)
                {
                    lowerer.resetTypeLookupCache();
                    lowerer.mActiveModule = module;
                }

                ~ActiveModuleScopeGuard()
                {
                    lowerer.mActiveModule = nullptr;
                    lowerer.resetTypeLookupCache();
                }
            };

            mutable const Module *mCachedTypesModule = nullptr;
            mutable std::unordered_map<std::string, size_t> mTypeIndexByName;
        };
    } // namespace

    std::vector<ShaderClassRoot> discoverShaderRoots(clang::ASTContext &context)
    {
        UGLIRRootCollector collector(context);
        return collector.collectRoots();
    }

    UGLIRLoweringResult lowerTranslationUnitToUGLIR(clang::ASTContext &context, llvm::ArrayRef<ShaderClassRoot> roots)
    {
        UGLIRLowerer lowerer(context);
        return lowerer.run(roots);
    }

    /** Converts the lowering diagnostics into structured records for DiagnosticsEngine reporting. */
    std::vector<DiagnosticRecord> collectUGLIRLoweringDiagnosticRecords(const UGLIRLoweringResult &result)
    {
        std::vector<DiagnosticRecord> records;
        for (const UGLIRLoweringDiagnostic &diagnostic : result.diagnostics)
        {
            DiagnosticRecord record = {};
            record.message = diagnostic.message;
            record.level = clang::DiagnosticsEngine::Error;
            if (diagnostic.hasSourceLocation)
            {
                record.file = diagnostic.filePath;
                record.line = diagnostic.line;
                record.column = diagnostic.column;
            }
            records.push_back(std::move(record));
        }
        return records;
    }
} // namespace UGLC::CodeGen::UGLIR
