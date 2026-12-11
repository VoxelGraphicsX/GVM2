#include "UGLIRToMSLEmitter.hpp"

#include <CodeGen/Diagnostics.hpp>
#include <CodeGen/UGLIR/UGLIRTypeUtils.hpp>
#include <CodeGen/UGLIR/UGLIRResourceUsage.hpp>
#include <CodeGen/MSL/MSLTextureTypes.hpp>
#include <CodeGen/TextureMemberCallUtils.hpp>
#include <CodeGen/UGLC.Constants.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace UGLC::CodeGen::MSLEmitter
{
    namespace
    {
        /** Stores the Metal spelling and binding metadata for one reflected UGLIR resource. */
        struct MSLResourceParameter
        {
            std::string uglirName;
            std::string metalName;
            std::string entryExpression;
            std::string declaration;
            std::string helperDeclaration;
            std::string argumentBufferFieldDeclaration;
            std::string bindGroupName;
            std::string bindGroupMetalName;
            std::string bindGroupTypeName;
            std::string resourceFieldName;
            UGLIR::ResourceKind kind = UGLIR::ResourceKind::StorageBuffer;
            std::string elementType;
            UGLIR::TextureFormat textureFormat = UGLIR::TextureFormat::Unknown;
            UGLIR::TextureDimension textureDimension = UGLIR::TextureDimension::None;
            UGLIR::ResourceRole resourceRole = UGLIR::ResourceRole::None;
            uint32_t bindingIndex = 0;
            uint32_t resourceIndex = 0;
            uint32_t arrayCount = 1;
        };

        /** Stores one Metal argument-buffer bind group used by a UGLIR module. */
        struct MSLBindGroupParameter
        {
            std::string bindGroupName;
            std::string metalName;
            std::string typeName;
            uint32_t metalBufferIndex = 0;
        };

        /** Describes the address space and access permissions of a buffer or workgroup storage expression. */
        struct MSLStorageAccess
        {
            const char *addressSpace = nullptr;
            UGLIR::AccessMode accessMode = UGLIR::AccessMode::Read;
        };

        /** Stores one Metal framebuffer-fetch parameter generated from a pixel-local input attachment. */
        struct MSLPixelLocalInputAttachment
        {
            std::string fieldName;
            std::string metalParameterName;
            std::string metalTypeName;
            uint32_t colorAttachmentIndex = 0;
            UGLIR::SourceLocation sourceLocation;
        };

        /** Stores the entry ABI expansion for one UGLIR PixelLocalInput parameter. */
        struct MSLPixelLocalInputParameter
        {
            std::string parameterName;
            std::string parameterTypeName;
            std::string inputStructName;
            std::vector<MSLPixelLocalInputAttachment> attachments;
            UGLIR::SourceLocation sourceLocation;
        };

        /** Classifies why a struct appears in a Metal shader ABI. */
        enum class MSLStructRole
        {
            Value,
            VertexInput,
            StageVarying,
            Framebuffer
        };

        /** Maps one UGLIR intrinsic kind to its Metal function name. */
        struct MSLIntrinsicNameEntry
        {
            UGLIR::IntrinsicCallKind kind;
            const char *name;
        };

        /** Maps one UGLIR entry parameter semantic to its Metal attribute and optional forced uint type. */
        struct MSLEntrySemanticRule
        {
            UGLIR::BuiltinSemanticKind semanticKind;
            const char *attribute;
            bool forceUIntType;
        };

        /** Maps one UGLIR texture intrinsic kind to its TextureMemberCallKind. */
        struct MSLTextureCallKindEntry
        {
            UGLIR::IntrinsicCallKind kind;
            UGLC::CodeGen::TextureMemberCallKind callKind;
        };

        /** Returns true when the identifier is a Metal or C++ keyword that should not be emitted directly. */
        bool isReservedMSLIdentifier(const std::string &identifier)
        {
            static const std::unordered_set<std::string> reservedIdentifiers = {
                "alignas", "alignof", "and", "and_eq", "asm", "auto", "bitand", "bitor", "bool", "break",
                "case", "catch", "char", "class", "compl", "const", "constexpr", "const_cast", "continue",
                "decltype", "default", "delete", "device", "do", "double", "dynamic_cast", "else", "enum",
                "explicit", "export", "extern", "false", "float", "for", "friend", "goto", "half", "if",
                "inline", "int", "kernel", "long", "mutable", "namespace", "new", "noexcept", "not", "not_eq",
                "nullptr", "operator", "or", "or_eq", "private", "protected", "public", "reinterpret_cast",
                "return", "sampler", "short", "signed", "sizeof", "static", "static_assert", "static_cast",
                "struct", "switch", "template", "this", "thread", "threadgroup", "throw", "true", "try",
                "typedef", "typeid", "typename", "union", "unsigned", "using", "virtual", "void", "volatile",
                "while", "xor", "xor_eq",
            };
            return reservedIdentifiers.contains(identifier);
        }

        /** Converts an arbitrary UGLIR symbol into a stable Metal identifier. */
        std::string sanitizeMSLIdentifier(const std::string &name)
        {
            std::string result;
            result.reserve(name.size() + 1);
            for (char ch : name)
            {
                result.push_back((std::isalnum(static_cast<unsigned char>(ch)) || ch == '_') ? ch : '_');
            }
            if (result.empty())
            {
                result = "unnamed";
            }
            if (!std::isalpha(static_cast<unsigned char>(result.front())) && result.front() != '_')
            {
                result.insert(result.begin(), '_');
            }
            if (isReservedMSLIdentifier(result))
            {
                result += "_";
            }
            return result;
        }


        /** Emits one indentation level using four spaces per generated Metal block level. */
        std::string makeIndent(int indentLevel)
        {
            return std::string(static_cast<size_t>(std::max(indentLevel, 0)) * 4u, ' ');
        }

        /** Joins generated Metal expression fragments with a comma separator. */
        std::string joinCommaSeparated(const std::vector<std::string> &items)
        {
            std::string result;
            for (size_t index = 0; index < items.size(); ++index)
            {
                result += items[index];
                if (index + 1 < items.size())
                {
                    result += ", ";
                }
            }
            return result;
        }

        /** Returns the Metal function qualifier for a UGLIR entry kind. */
        std::string metalEntryQualifierForEntryKind(UGLIR::ShaderEntryKind entryKind)
        {
            switch (entryKind)
            {
            case UGLIR::ShaderEntryKind::Vertex:
                return "vertex";
            case UGLIR::ShaderEntryKind::Fragment:
            case UGLIR::ShaderEntryKind::PixelLocal:
                return "fragment";
            case UGLIR::ShaderEntryKind::Compute:
                return "kernel";
            default:
                return "kernel";
            }
        }

        /** Returns the Metal attribute suffix for a stage IO field in the requested ABI role. */
        std::string metalStageFieldAttribute(const UGLIR::TypeField &field, MSLStructRole role, uint32_t location)
        {
            if (field.semanticKind == UGLIR::BuiltinSemanticKind::Position)
            {
                return " [[position]]";
            }
            if (field.semanticKind == UGLIR::BuiltinSemanticKind::ClipDistance)
            {
                return " [[clip_distance]]";
            }
            if (field.semanticKind == UGLIR::BuiltinSemanticKind::Color ||
                field.semanticKind == UGLIR::BuiltinSemanticKind::PixelLocalColor)
            {
                return " [[color(" + std::to_string(location) + ")]]";
            }
            if (field.semanticKind == UGLIR::BuiltinSemanticKind::Depth)
            {
                switch (field.depthWritePattern)
                {
                case UGLIR::DepthWritePattern::Less:
                    return " [[depth(less)]]";
                case UGLIR::DepthWritePattern::Greater:
                    return " [[depth(greater)]]";
                case UGLIR::DepthWritePattern::Any:
                    return " [[depth(any)]]";
                }
            }
            if (field.semanticKind == UGLIR::BuiltinSemanticKind::Attribute)
            {
                if (role == MSLStructRole::VertexInput)
                {
                    return " [[attribute(" + std::to_string(location) + ")]]";
                }
                return " [[user(locn" + std::to_string(location) + ")]]";
            }
            return {};
        }

        /** Returns a Metal swizzle component name for a zero-based vector component index. */
        std::string metalVectorComponentName(uint32_t componentIndex)
        {
            static constexpr const char *componentNames[] = {"x", "y", "z", "w"};
            return componentIndex < 4u ? componentNames[componentIndex] : std::string();
        }

        /** Returns the scalar Metal texture element type for a UGLIR resource value type. */
        std::string metalTextureElementType(const std::string &typeName)
        {
            switch (UGLIR::scalarKindFromTypeName(typeName))
            {
            case UGLIR::ScalarKind::UInt:
                return "uint";
            case UGLIR::ScalarKind::Int:
                return "int";
            case UGLIR::ScalarKind::Half:
                return "half";
            case UGLIR::ScalarKind::Bool:
                return "bool";
            case UGLIR::ScalarKind::Float:
            case UGLIR::ScalarKind::None:
                return "float";
            }
            return "float";
        }

        /** Returns true when a reflected resource is represented by a Metal texture object. */
        bool isTextureResourceKind(UGLIR::ResourceKind kind)
        {
            return kind == UGLIR::ResourceKind::Texture || kind == UGLIR::ResourceKind::StorageTexture;
        }

        /** Returns the Metal texture object spelling for one structured UGLIR texture dimension. */
        std::string metalTextureObjectTypeName(UGLIR::TextureDimension dimension)
        {
            switch (dimension)
            {
            case UGLIR::TextureDimension::Texture2DArray:
                return "texture2d_array";
            case UGLIR::TextureDimension::Texture3D:
                return "texture3d";
            case UGLIR::TextureDimension::Texture2D:
            case UGLIR::TextureDimension::Subpass:
            case UGLIR::TextureDimension::None:
                return "texture2d";
            }
            return "texture2d";
        }

        /** Returns the four-component Metal value type produced by texture read operations. */
        std::string metalTextureReadVectorType(const MSLResourceParameter &resource)
        {
            std::string scalarType;
            if (resource.textureFormat != UGLIR::TextureFormat::Unknown && resource.kind == UGLIR::ResourceKind::StorageTexture)
            {
                scalarType = UGLC::CodeGen::MSL::MakeFormatToVectorTypeForStorageTexture(UGLIR::textureFormatToken(resource.textureFormat))
                    .value_or(metalTextureElementType(resource.elementType));
            }
            else if (resource.textureFormat != UGLIR::TextureFormat::Unknown && resource.kind == UGLIR::ResourceKind::Texture)
            {
                scalarType = UGLC::CodeGen::MSL::MakeFormatToVectorTypeForTexture(UGLIR::textureFormatToken(resource.textureFormat))
                    .value_or(metalTextureElementType(resource.elementType));
            }
            else
            {
                scalarType = metalTextureElementType(resource.elementType);
            }
            return scalarType + "4";
        }

        /** Returns the Metal access qualifier suffix required by a storage texture's effective MSL access mode. */
        std::string metalTextureAccessSuffix(const UGLIR::ResourceBinding &resource, UGLIR::AccessMode accessMode)
        {
            if (resource.kind != UGLIR::ResourceKind::StorageTexture)
            {
                return {};
            }
            return accessMode == UGLIR::AccessMode::ReadWrite ? ", access::read_write" : ", access::read";
        }

        /** Returns a Metal intrinsic or prelude function name for a structured UGLIR intrinsic. */
        std::string mapMetalIntrinsicName(UGLIR::IntrinsicCallKind intrinsicCallKind)
        {
            static constexpr std::array<MSLIntrinsicNameEntry, 69> kIntrinsicNames{{
                {UGLIR::IntrinsicCallKind::DiscardFragment, "discard_fragment"},
                {UGLIR::IntrinsicCallKind::Clip, "UGLC_clip"},
                {UGLIR::IntrinsicCallKind::GroupMemoryBarrier, "GroupMemoryBarrier"},
                {UGLIR::IntrinsicCallKind::GroupMemoryBarrierWithGroupSync, "GroupMemoryBarrierWithGroupSync"},
                {UGLIR::IntrinsicCallKind::DeviceMemoryBarrier, "DeviceMemoryBarrier"},
                {UGLIR::IntrinsicCallKind::DeviceMemoryBarrierWithGroupSync, "DeviceMemoryBarrierWithGroupSync"},
                {UGLIR::IntrinsicCallKind::AllMemoryBarrier, "AllMemoryBarrier"},
                {UGLIR::IntrinsicCallKind::AllMemoryBarrierWithGroupSync, "AllMemoryBarrierWithGroupSync"},
                {UGLIR::IntrinsicCallKind::AtomicAdd, "atomicAdd"},
                {UGLIR::IntrinsicCallKind::AtomicAnd, "atomicAnd"},
                {UGLIR::IntrinsicCallKind::AtomicCompareExchange, "atomicCompareExchange"},
                {UGLIR::IntrinsicCallKind::AtomicLoad, "atomicLoad"},
                {UGLIR::IntrinsicCallKind::AtomicMax, "atomicMax"},
                {UGLIR::IntrinsicCallKind::AtomicMin, "atomicMin"},
                {UGLIR::IntrinsicCallKind::AtomicOr, "atomicOr"},
                {UGLIR::IntrinsicCallKind::AtomicStore, "atomicStore"},
                {UGLIR::IntrinsicCallKind::QuadReadLaneAt, "QuadReadLaneAt"},
                {UGLIR::IntrinsicCallKind::QuadReadAcrossX, "QuadReadAcrossX"},
                {UGLIR::IntrinsicCallKind::QuadReadAcrossY, "QuadReadAcrossY"},
                {UGLIR::IntrinsicCallKind::QuadReadAcrossDiagonal, "QuadReadAcrossDiagonal"},
                {UGLIR::IntrinsicCallKind::MathAbs, "abs"},
                {UGLIR::IntrinsicCallKind::MathAcos, "acos"},
                {UGLIR::IntrinsicCallKind::MathAll, "all"},
                {UGLIR::IntrinsicCallKind::MathAny, "any"},
                {UGLIR::IntrinsicCallKind::MathAsin, "asin"},
                {UGLIR::IntrinsicCallKind::MathAtan, "atan"},
                {UGLIR::IntrinsicCallKind::MathAtan2, "atan2"},
                {UGLIR::IntrinsicCallKind::MathCeil, "ceil"},
                {UGLIR::IntrinsicCallKind::MathClamp, "clamp"},
                {UGLIR::IntrinsicCallKind::MathCos, "cos"},
                {UGLIR::IntrinsicCallKind::MathCross, "cross"},
                {UGLIR::IntrinsicCallKind::MathDdx, "dfdx"},
                {UGLIR::IntrinsicCallKind::MathDdy, "dfdy"},
                {UGLIR::IntrinsicCallKind::MathDistance, "distance"},
                {UGLIR::IntrinsicCallKind::MathDot, "dot"},
                {UGLIR::IntrinsicCallKind::MathExp, "exp"},
                {UGLIR::IntrinsicCallKind::MathExp2, "exp2"},
                {UGLIR::IntrinsicCallKind::MathFloor, "floor"},
                {UGLIR::IntrinsicCallKind::MathFrac, "frac"},
                {UGLIR::IntrinsicCallKind::MathFmod, "fmod"},
                {UGLIR::IntrinsicCallKind::MathFirstBitHigh, "firstbithigh"},
                {UGLIR::IntrinsicCallKind::MathFirstBitLow, "firstbitlow"},
                {UGLIR::IntrinsicCallKind::MathLength, "length"},
                {UGLIR::IntrinsicCallKind::MathLerp, "lerp"},
                {UGLIR::IntrinsicCallKind::MathLog, "log"},
                {UGLIR::IntrinsicCallKind::MathLog2, "log2"},
                {UGLIR::IntrinsicCallKind::MathMax, "max"},
                {UGLIR::IntrinsicCallKind::MathMin, "min"},
                {UGLIR::IntrinsicCallKind::MathModf, "modf"},
                {UGLIR::IntrinsicCallKind::MathMul, "mul"},
                {UGLIR::IntrinsicCallKind::MathNormalize, "normalize"},
                {UGLIR::IntrinsicCallKind::MathPow, "pow"},
                {UGLIR::IntrinsicCallKind::MathReflect, "reflect"},
                {UGLIR::IntrinsicCallKind::MathRound, "rint"},
                {UGLIR::IntrinsicCallKind::MathRsqrt, "rsqrt"},
                {UGLIR::IntrinsicCallKind::MathSaturate, "saturate"},
                {UGLIR::IntrinsicCallKind::MathSign, "sign"},
                {UGLIR::IntrinsicCallKind::MathSin, "sin"},
                {UGLIR::IntrinsicCallKind::MathSincos, "sincos"},
                {UGLIR::IntrinsicCallKind::MathSqrt, "sqrt"},
                {UGLIR::IntrinsicCallKind::MathStep, "step"},
                {UGLIR::IntrinsicCallKind::MathSmoothstep, "smoothstep"},
                {UGLIR::IntrinsicCallKind::MathTan, "tan"},
                {UGLIR::IntrinsicCallKind::MathTranspose, "transpose"},
                {UGLIR::IntrinsicCallKind::WaveActiveCountBits, "WaveActiveCountBits"},
                {UGLIR::IntrinsicCallKind::WavePrefixCountBits, "WavePrefixCountBits"},
                {UGLIR::IntrinsicCallKind::WavePrefixSum, "WavePrefixSum"},
                {UGLIR::IntrinsicCallKind::WaveReadLaneAt, "WaveReadLaneAt"},
                {UGLIR::IntrinsicCallKind::WaveReadLaneFirst, "WaveReadLaneFirst"},
            }};
            for (const MSLIntrinsicNameEntry &entry : kIntrinsicNames)
            {
                if (entry.kind == intrinsicCallKind)
                {
                    return entry.name;
                }
            }
            return {};
        }

        /** Emits the Phase-4 Metal source body for one UGLIR module. */
        class UGLIRToMSLEmitter
        {
        public:
            /** Creates an emitter that owns no module data and reports diagnostics into the supplied result. */
            explicit UGLIRToMSLEmitter(const UGLIR::Module &module)
                : mModule(module)
            {
                for (const UGLIR::Type &type : module.types)
                {
                    mTypesByName.emplace(type.name, &type);
                }
                for (const UGLIR::BindGroupBinding &group : module.reflection.bindGroups)
                {
                    if (!group.name.empty())
                    {
                        mBindGroupsByIndex.emplace(group.bindGroupIndex, &group);
                    }
                }
                for (const UGLIR::ResourceBinding &resource : module.reflection.resources)
                {
                    if (resource.kind == UGLIR::ResourceKind::InputAttachment)
                    {
                        continue;
                    }
                    const UGLIR::BindGroupBinding *bindGroup = UGLIR::isArgumentBackedResource(resource) ? nullptr : findBindGroupForResource(resource);
                    if (!UGLIR::isArgumentBackedResource(resource) && bindGroup == nullptr)
                    {
                        addDiagnostic(resource.sourceLocation, "Metal resource layout is missing a bind-group entry for reflected resource \"" + resource.name + "\".");
                        continue;
                    }
                    MSLResourceParameter parameter;
                    parameter.uglirName = resource.name;
                    parameter.metalName = sanitizeMSLIdentifier(resource.name);
                    if (UGLIR::isArgumentBackedResource(resource))
                    {
                        parameter.resourceFieldName = "r" + std::to_string(resource.bindingIndex);
                        parameter.entryExpression = "__ugl_args->" + parameter.resourceFieldName;
                    }
                    else
                    {
                        const std::string fieldName = resource.name.substr(bindGroup->name.size() + 1u);
                        parameter.bindGroupName = bindGroup->name;
                        parameter.bindGroupMetalName = sanitizeMSLIdentifier(bindGroup->name);
                        parameter.bindGroupTypeName = sanitizeMSLIdentifier(bindGroup->typeName.empty() ? bindGroup->name + "BindGroup" : bindGroup->typeName);
                        parameter.resourceFieldName = fieldName;
                        parameter.entryExpression = parameter.bindGroupMetalName + "->" + sanitizeMSLIdentifier(fieldName);
                    }
                    parameter.kind = resource.kind;
                    parameter.elementType = resource.elementType;
                    parameter.textureFormat = resource.textureFormat;
                    parameter.textureDimension = resource.textureDimension;
                    parameter.resourceRole = resource.resourceRole;
                    parameter.bindingIndex = resource.bindingIndex;
                    parameter.resourceIndex = resource.resourceIndex;
                    parameter.arrayCount = std::max<uint32_t>(resource.arrayCount, 1u);
                    mResourcesByUGLIRName.emplace(resource.name, std::move(parameter));
                }
                for (const UGLIR::Function &function : module.functions)
                {
                    mFunctionsByName.emplace(function.name, &function);
                }
            }

            /** Emits the module and returns either source text or accumulated diagnostics. */
            UGLIRToMSLEmissionResult run()
            {
                UGLIRToMSLEmissionResult result;
                const UGLIR::Function *entryFunction = findEntryFunction();
                if (entryFunction == nullptr)
                {
                    result.diagnostics = std::move(mDiagnostics);
                    return result;
                }

                classifyStructRoles(*entryFunction);
                collectMSLResourceNarrowingConstraints();
                buildResourceParameterDeclarations();
                mFunctionResourceUsage = UGLIR::collectFunctionResourceRequirements(mModule);
                collectHiddenWaveParameterUsage();
                mPixelLocalInputParameters = collectPixelLocalInputParameters(*entryFunction);

                std::ostringstream stream;
                emitHalfArithmeticFunctions(stream);
                emitStructDeclarations(stream);
                emitPixelLocalInputStructDeclarations(stream);
                emitBindGroupArgumentStructDeclarations(stream);
                emitArgumentDeclarations(stream);
                emitInternalHelperFunctionPrototypes(stream);
                emitInternalHelperFunctions(stream);
                emitEntryFunction(stream, *entryFunction);

                if (!mDiagnostics.empty())
                {
                    result.diagnostics = std::move(mDiagnostics);
                    return result;
                }

                UGLC::CodeGen::EmittedShaderSource source;
                source.stage = UGLIR::toShaderStageKind(entryFunction->stage);
                source.backendName = "MSL";
                source.stageName = UGLC::CodeGen::getShaderStageDisplayName(source.stage);
                source.entryPoint = UGLIR::entryPointNameForEntryKind(entryFunction->entryKind);
                source.debugName = mModule.name + "::" + entryFunction->name;
                source.sourceName = mModule.sourceLocation.file;
                source.sourceText = stream.str();
                source.enableLineDirectives = false;
                result.source = std::move(source);
                return result;
            }

        private:
            const UGLIR::Module &mModule;
            std::unordered_map<std::string, const UGLIR::Type *> mTypesByName;
            std::unordered_map<std::string, MSLResourceParameter> mResourcesByUGLIRName;
            std::unordered_map<std::string, const UGLIR::Function *> mFunctionsByName;
            std::unordered_map<uint32_t, const UGLIR::BindGroupBinding *> mBindGroupsByIndex;
            std::vector<MSLBindGroupParameter> mBindGroupParameters;
            std::unordered_set<std::string> mVertexInputStructNames;
            std::unordered_set<std::string> mStageVaryingStructNames;
            std::unordered_set<std::string> mFramebufferStructNames;
            std::vector<MSLPixelLocalInputParameter> mPixelLocalInputParameters;
            UGLIR::FunctionResourceUsageMap mFunctionResourceUsage;
            std::unordered_set<const UGLIR::Function *> mFunctionUsesWaveHiddenParams;
            std::unordered_set<std::string> mKeepWritableInMSL;
            std::unordered_set<std::string> mUsedAggregateArgumentParameters;
            std::string mHiddenWaveLaneIndexName = "__uglc_hidden_wave_lane_index";
            std::string mHiddenWaveLaneCountName = "__uglc_hidden_wave_lane_count";
            const UGLIR::Function *mCurrentFunction = nullptr;
            bool mEmittingEntryBody = false;
            std::vector<std::unordered_set<std::string>> mLocalNameScopes;
            std::vector<UGLIRToMSLEmissionDiagnostic> mDiagnostics;

            /** Pushes one lexical local-variable scope onto mLocalNameScopes and pops it on destruction. */
            struct LocalScopeGuard
            {
                std::vector<std::unordered_set<std::string>> &scopes;

                explicit LocalScopeGuard(std::vector<std::unordered_set<std::string>> &targetScopes)
                    : scopes(targetScopes)
                {
                    scopes.emplace_back();
                }

                ~LocalScopeGuard()
                {
                    if (!scopes.empty())
                    {
                        scopes.pop_back();
                    }
                }
            };

            /** Registers a function parameter or local variable name in the innermost active lexical scope. */
            void declareLocalName(const std::string &name)
            {
                if (!mLocalNameScopes.empty() && !name.empty())
                {
                    mLocalNameScopes.back().insert(name);
                }
            }

            /** Returns true when name is shadowed by a function parameter or local variable in an enclosing scope. */
            bool isShadowedByLocalOrParameter(const std::string &name) const
            {
                for (auto iter = mLocalNameScopes.rbegin(); iter != mLocalNameScopes.rend(); ++iter)
                {
                    if (iter->find(name) != iter->end())
                    {
                        return true;
                    }
                }
                return false;
            }

            /** Returns the access mode to emit in MSL without breaking aggregate or local RW handle type matching. */
            UGLIR::AccessMode effectiveMSLResourceAccessMode(const UGLIR::ResourceBinding &resource) const
            {
                if (resource.provenReadOnly && mKeepWritableInMSL.contains(resource.name))
                {
                    return resource.accessMode;
                }
                return resource.effectiveAccessMode();
            }

            /** Records which provenReadOnly Args resources flow into typed RW handles or materialized aggregates. */
            void collectMSLResourceNarrowingConstraints()
            {
                mKeepWritableInMSL.clear();
                mUsedAggregateArgumentParameters.clear();
                if (!mModule.reflection.arguments.enabled)
                {
                    return;
                }
                std::unordered_set<std::string> aggregateParams;
                for (const auto &parameter : mModule.reflection.arguments.parameters)
                {
                    const UGLIR::Type *type = findType(parameter.type);
                    if (type != nullptr && (type->kind == UGLIR::TypeKind::Struct || type->kind == UGLIR::TypeKind::Array))
                    {
                        aggregateParams.insert(parameter.name);
                    }
                }
                auto markResourcesInExpression = [&](const UGLIR::Expression &root) {
                    UGLIR::forEachExpression(root, [&](const UGLIR::Expression &expr) {
                        if (const UGLIR::ResourceBinding *resource = UGLIR::findReflectedResource(mModule, expr))
                        {
                            mKeepWritableInMSL.insert(resource->name);
                        }
                    });
                };
                for (const UGLIR::Function &function : mModule.functions)
                {
                    UGLIR::forEachStatement(function.body, [&](const UGLIR::Statement &statement) {
                        if (statement.kind == UGLIR::StatementKind::VariableDeclaration && !statement.expressions.empty())
                        {
                            const UGLIR::Type *declType = findType(statement.type);
                            if (declType != nullptr &&
                                (declType->kind == UGLIR::TypeKind::Buffer || declType->kind == UGLIR::TypeKind::Texture) &&
                                declType->accessMode == UGLIR::AccessMode::ReadWrite)
                            {
                                markResourcesInExpression(statement.expressions.front());
                            }
                        }
                        for (const UGLIR::Expression &expression : statement.expressions)
                        {
                            UGLIR::forEachExpression(expression, [&](const UGLIR::Expression &expr) {
                                if (expr.kind == UGLIR::ExpressionKind::DeclRef && aggregateParams.contains(expr.name))
                                {
                                    mUsedAggregateArgumentParameters.insert(expr.name);
                                    const std::string dotPrefix = expr.name + ".";
                                    const std::string bracketPrefix = expr.name + "[";
                                    for (const auto &resource : mModule.reflection.resources)
                                    {
                                        if (resource.name == expr.name || resource.name.starts_with(dotPrefix) ||
                                            resource.name.starts_with(bracketPrefix))
                                        {
                                            mKeepWritableInMSL.insert(resource.name);
                                        }
                                    }
                                }
                                if (expr.kind == UGLIR::ExpressionKind::Store && expr.operands.size() >= 2u)
                                {
                                    const UGLIR::Type *lhsType = findType(expr.operands.front().type);
                                    if (lhsType != nullptr &&
                                        (lhsType->kind == UGLIR::TypeKind::Buffer || lhsType->kind == UGLIR::TypeKind::Texture) &&
                                        lhsType->accessMode == UGLIR::AccessMode::ReadWrite)
                                    {
                                        markResourcesInExpression(expr.operands[1]);
                                    }
                                }
                                if (expr.kind == UGLIR::ExpressionKind::Conditional && expr.operands.size() >= 3u)
                                {
                                    const UGLIR::Type *condType = findType(expr.type);
                                    if (condType != nullptr &&
                                        (condType->kind == UGLIR::TypeKind::Buffer || condType->kind == UGLIR::TypeKind::Texture))
                                    {
                                        markResourcesInExpression(expr.operands[1]);
                                        markResourcesInExpression(expr.operands[2]);
                                    }
                                }
                            });
                        }
                    });
                }
            }

            /** Records one MSL emission diagnostic against the most precise UGLIR location available. */
            void addDiagnostic(const UGLIR::SourceLocation &location, std::string message)
            {
                mDiagnostics.push_back({location, std::move(message)});
            }

            /** Propagates hidden wave-lane parameter requirements across helper call chains and picks collision-free parameter names. */
            void collectHiddenWaveParameterUsage()
            {
                mFunctionUsesWaveHiddenParams.clear();
                std::unordered_map<const UGLIR::Function *, std::vector<const UGLIR::Function *>> callEdges;
                std::unordered_set<std::string> usedIdentifiers;
                for (const UGLIR::Function &function : mModule.functions)
                {
                    for (const UGLIR::FunctionParameter &param : function.parameters)
                    {
                        usedIdentifiers.insert(sanitizeMSLIdentifier(param.name));
                    }
                    bool usesDirectly = false;
                    UGLIR::forEachStatement(function.body, [&](const UGLIR::Statement &statement) {
                        if (statement.kind == UGLIR::StatementKind::VariableDeclaration && !statement.name.empty())
                        {
                            usedIdentifiers.insert(sanitizeMSLIdentifier(statement.name));
                        }
                        for (const UGLIR::Expression &expression : statement.expressions)
                        {
                            UGLIR::forEachExpression(expression, [&](const UGLIR::Expression &expr) {
                                if (expr.kind == UGLIR::ExpressionKind::Call && !expr.name.empty())
                                {
                                    if (const auto iter = mFunctionsByName.find(expr.name); iter != mFunctionsByName.end())
                                    {
                                        callEdges[&function].push_back(iter->second);
                                    }
                                }
                                if (expr.intrinsicCallKind == UGLIR::IntrinsicCallKind::WaveGetLaneIndex ||
                                    expr.intrinsicCallKind == UGLIR::IntrinsicCallKind::WaveGetLaneCount ||
                                    expr.intrinsicCallKind == UGLIR::IntrinsicCallKind::WaveActiveBallot ||
                                    expr.intrinsicCallKind == UGLIR::IntrinsicCallKind::WaveMatch)
                                {
                                    usesDirectly = true;
                                }
                            });
                        }
                    });
                    if (usesDirectly)
                    {
                        mFunctionUsesWaveHiddenParams.insert(&function);
                    }
                }
                bool changed = true;
                while (changed)
                {
                    changed = false;
                    for (const auto &[caller, callees] : callEdges)
                    {
                        if (mFunctionUsesWaveHiddenParams.contains(caller))
                        {
                            continue;
                        }
                        for (const UGLIR::Function *callee : callees)
                        {
                            if (mFunctionUsesWaveHiddenParams.contains(callee))
                            {
                                mFunctionUsesWaveHiddenParams.insert(caller);
                                changed = true;
                                break;
                            }
                        }
                    }
                }
                auto pickUniqueName = [&](std::string baseName) -> std::string
                {
                    std::string candidate = baseName;
                    uint32_t suffix = 0u;
                    while (usedIdentifiers.contains(candidate))
                    {
                        candidate = baseName + "_" + std::to_string(suffix++);
                    }
                    usedIdentifiers.insert(candidate);
                    return candidate;
                };
                mHiddenWaveLaneIndexName = pickUniqueName("__uglc_hidden_wave_lane_index");
                mHiddenWaveLaneCountName = pickUniqueName("__uglc_hidden_wave_lane_count");
            }

            /** Returns the reflected type record for a lowered UGLIR type name when it exists. */
            const UGLIR::Type *findType(const std::string &typeName) const
            {
                const auto iter = mTypesByName.find(typeName);
                return iter == mTypesByName.end() ? nullptr : iter->second;
            }

            /** Returns the structured scalar/vector/matrix description for one lowered type name. */
            std::optional<UGLIR::ValueTypeDescription> describeValueType(const std::string &typeName) const
            {
                const auto it = mValueTypeDescCache.find(typeName);
                if (it != mValueTypeDescCache.end())
                {
                    return it->second;
                }
                const auto desc = UGLIR::describeValueType(mModule, typeName);
                mValueTypeDescCache.emplace(typeName, desc);
                return desc;
            }
            mutable std::unordered_map<std::string, std::optional<UGLIR::ValueTypeDescription>> mValueTypeDescCache;

            /** Returns the Metal scalar spelling for one structured scalar lane category. */
            std::string metalScalarTypeName(UGLIR::ScalarKind scalarKind) const
            {
                switch (scalarKind)
                {
                case UGLIR::ScalarKind::Bool:
                    return "bool";
                case UGLIR::ScalarKind::Int:
                    return "int";
                case UGLIR::ScalarKind::UInt:
                    return "uint";
                case UGLIR::ScalarKind::Float:
                    return "float";
                case UGLIR::ScalarKind::Half:
                    return "half";
                case UGLIR::ScalarKind::None:
                    return {};
                }
                return {};
            }

            /** Returns the Metal value spelling for one structured scalar, vector, or matrix description. */
            std::string metalValueTypeName(const UGLIR::ValueTypeDescription &valueType) const
            {
                const std::string scalarName = metalScalarTypeName(valueType.scalarKind);
                if (scalarName.empty())
                {
                    return {};
                }
                if (valueType.matrixRows != 0 && valueType.matrixColumns != 0)
                {
                    return scalarName + std::to_string(valueType.matrixRows) + "x" + std::to_string(valueType.matrixColumns);
                }
                if (valueType.vectorWidth > 1u)
                {
                    return scalarName + std::to_string(valueType.vectorWidth);
                }
                return scalarName;
            }

            /** Returns the native Metal spelling for a lowered scalar, vector, matrix, or void type. */
            std::string canonicalMetalValueTypeName(const std::string &typeName) const
            {
                if (const UGLIR::Type *type = findType(typeName); type != nullptr && type->kind == UGLIR::TypeKind::Void)
                {
                    return "void";
                }
                const std::optional<UGLIR::ValueTypeDescription> valueType = describeValueType(typeName);
                return valueType.has_value() ? metalValueTypeName(*valueType) : std::string();
            }

            /** Returns true when one lowered type is a scalar value matching the requested scalar kind. */
            bool isScalarValueType(const std::string &typeName, UGLIR::ScalarKind scalarKind) const
            {
                const std::optional<UGLIR::ValueTypeDescription> valueType = describeValueType(typeName);
                return valueType.has_value() && valueType->scalarKind == scalarKind &&
                       valueType->vectorWidth == 1u && valueType->matrixColumns == 0u;
            }

            /** Returns true when one lowered type is the void type registered by lowering. */
            bool isVoidType(const std::string &typeName) const
            {
                const UGLIR::Type *type = findType(typeName);
                return type != nullptr && type->kind == UGLIR::TypeKind::Void;
            }

            /** Returns the scalar Metal texture element spelling for one lowered resource element type. */
            std::string metalTextureElementType(const std::string &typeName) const
            {
                const std::optional<UGLIR::ValueTypeDescription> valueType = describeValueType(typeName);
                return valueType.has_value() ? metalScalarTypeName(valueType->scalarKind) : UGLC::CodeGen::MSLEmitter::metalTextureElementType(typeName);
            }

            /** Returns the scalar Metal texture element spelling for one reflected resource contract. */
            std::string metalTextureElementType(const UGLIR::ResourceBinding &resource) const
            {
                if (resource.kind == UGLIR::ResourceKind::StorageTexture && resource.textureFormat != UGLIR::TextureFormat::Unknown)
                {
                    if (const auto mapped = UGLC::CodeGen::MSL::MakeFormatToVectorTypeForStorageTexture(UGLIR::textureFormatToken(resource.textureFormat)))
                    {
                        return *mapped;
                    }
                }
                if (resource.kind == UGLIR::ResourceKind::Texture && resource.textureFormat != UGLIR::TextureFormat::Unknown)
                {
                    if (const auto mapped = UGLC::CodeGen::MSL::MakeFormatToVectorTypeForTexture(UGLIR::textureFormatToken(resource.textureFormat)))
                    {
                        return *mapped;
                    }
                }
                return metalTextureElementType(resource.elementType);
            }

            /** Finds the reflected bind group that owns one bind-group-backed resource. */
            const UGLIR::BindGroupBinding *findBindGroupForResource(const UGLIR::ResourceBinding &resource) const
            {
                const auto iter = mBindGroupsByIndex.find(resource.bindGroupIndex);
                if (iter == mBindGroupsByIndex.end())
                {
                    return nullptr;
                }
                const std::string prefix = iter->second->name + ".";
                return resource.name.rfind(prefix, 0) == 0 ? iter->second : nullptr;
            }

            /** Finds the single shader entry supported by Phase 8. */
            const UGLIR::Function *findEntryFunction()
            {
                const UGLIR::Function *entryFunction = nullptr;
                for (const UGLIR::Function &function : mModule.functions)
                {
                    if (!function.isEntryPoint)
                    {
                        continue;
                    }
                    if (entryFunction != nullptr)
                    {
                        addDiagnostic(function.sourceLocation, "multiple shader entry functions were found in one UGLIR module.");
                        continue;
                    }
                    entryFunction = &function;
                }
                if (entryFunction == nullptr && mDiagnostics.empty())
                {
                    addDiagnostic(mModule.sourceLocation, "no shader entry function was found in the UGLIR module.");
                }
                return entryFunction;
            }

            /** Returns true when a type name refers to a user-visible record type rather than a scalar, vector, or resource. */
            bool isStructTypeName(const std::string &typeName) const
            {
                const UGLIR::Type *type = findType(typeName);
                return type != nullptr && type->kind == UGLIR::TypeKind::Struct;
            }

            /** Records how entry parameters and return values use struct types in Metal shader ABI. */
            void classifyStructRoles(const UGLIR::Function &entryFunction)
            {
                if (entryFunction.entryKind == UGLIR::ShaderEntryKind::Vertex)
                {
                    for (const UGLIR::FunctionParameter &parameter : entryFunction.parameters)
                    {
                        if (isStructTypeName(parameter.type))
                        {
                            mVertexInputStructNames.insert(parameter.type);
                        }
                    }
                    if (isStructTypeName(entryFunction.returnType))
                    {
                        mStageVaryingStructNames.insert(entryFunction.returnType);
                    }
                    return;
                }

                if (entryFunction.entryKind == UGLIR::ShaderEntryKind::Fragment ||
                    entryFunction.entryKind == UGLIR::ShaderEntryKind::PixelLocal)
                {
                    for (const UGLIR::FunctionParameter &parameter : entryFunction.parameters)
                    {
                        if (isStructTypeName(parameter.type))
                        {
                            mStageVaryingStructNames.insert(parameter.type);
                        }
                    }
                    if (isStructTypeName(entryFunction.returnType))
                    {
                        mFramebufferStructNames.insert(entryFunction.returnType);
                    }
                }
            }

            /** Returns the Metal ABI role for a struct type name. */
            MSLStructRole structRoleForTypeName(const std::string &typeName) const
            {
                if (mFramebufferStructNames.contains(typeName))
                {
                    return MSLStructRole::Framebuffer;
                }
                if (mVertexInputStructNames.contains(typeName))
                {
                    return MSLStructRole::VertexInput;
                }
                if (mStageVaryingStructNames.contains(typeName))
                {
                    return MSLStructRole::StageVarying;
                }
                return MSLStructRole::Value;
            }

            /** Returns the stage-output location for a framebuffer field when reflection carries a more precise value. */
            uint32_t stageOutputLocationForField(const UGLIR::TypeField &field) const
            {
                for (const UGLIR::StageIOBinding &output : mModule.reflection.stageOutputs)
                {
                    if (output.name == field.name)
                    {
                        return output.location;
                    }
                }
                return field.location;
            }

            /** Returns true when a framebuffer struct field is part of the active reflected output ABI. */
            bool isActiveFramebufferOutputField(const UGLIR::TypeField &field) const
            {
                for (const UGLIR::StageIOBinding &output : mModule.reflection.stageOutputs)
                {
                    if (output.name == field.name)
                    {
                        return true;
                    }
                }
                return false;
            }

            /** Returns the field metadata for a named field inside a lowered struct type. */
            const UGLIR::TypeField *findTypeField(const std::string &typeName, const std::string &fieldName) const
            {
                const UGLIR::Type *type = findType(typeName);
                if (type == nullptr)
                {
                    return nullptr;
                }
                for (const UGLIR::TypeField &field : type->fields)
                {
                    if (field.name == fieldName)
                    {
                        return &field;
                    }
                }
                return nullptr;
            }

            /** Returns the framebuffer color location used by Metal framebuffer-fetch parameters. */
            uint32_t pixelLocalInputColorAttachmentIndex(const UGLIR::FunctionParameter &parameter,
                                                         const UGLIR::ResourceBinding &resource,
                                                         const std::string &fieldName) const
            {
                for (const UGLIR::StageIOBinding &input : mModule.reflection.stageInputs)
                {
                    if (input.name == fieldName &&
                        (input.semanticKind == UGLIR::BuiltinSemanticKind::PixelLocalColor ||
                         input.semanticKind == UGLIR::BuiltinSemanticKind::Color))
                    {
                        return input.location;
                    }
                }
                if (const UGLIR::TypeField *field = findTypeField(parameter.type, fieldName))
                {
                    return field->location;
                }
                return resource.inputAttachmentIndex;
            }

            /** Returns the Metal parameter type for one pixel-local framebuffer-fetch attachment. */
            std::string pixelLocalInputAttachmentTypeName(const UGLIR::ResourceBinding &resource)
            {
                if (resource.textureFormat != UGLIR::TextureFormat::Unknown)
                {
                    if (const auto mapped = UGLC::CodeGen::MSL::MakeFormatToVectorTypeForFrameBuffer(UGLIR::textureFormatToken(resource.textureFormat)))
                    {
                        return *mapped;
                    }
                    addDiagnostic(resource.sourceLocation, "Texture format " + UGLIR::textureFormatToken(resource.textureFormat) + " cannot be used as a framebuffer or color attachment format.");
                }
                return emitTypeName(resource.elementType, resource.sourceLocation);
            }

            /** Describes the scalar or vector payload of a value, including GroupShared storage wrappers. */
            std::optional<UGLIR::ValueTypeDescription> describeStorageValueType(const std::string &typeName) const
            {
                const UGLIR::Type *type = findType(typeName);
                return describeValueType(type != nullptr && type->kind == UGLIR::TypeKind::Workgroup
                                             ? type->elementType : typeName);
            }

            /** Resolves storage provenance without treating local copies or value conversions as resource addresses. */
            MSLStorageAccess storageAccessForExpression(const UGLIR::Expression &expression) const
            {
                if (const UGLIR::ResourceBinding *resource = UGLIR::findReflectedResource(mModule, expression))
                {
                    if (resource->kind == UGLIR::ResourceKind::StorageBuffer)
                    {
                        return {"device", effectiveMSLResourceAccessMode(*resource)};
                    }
                    if (resource->kind == UGLIR::ResourceKind::UniformBuffer)
                    {
                        return {"constant", UGLIR::AccessMode::Read};
                    }
                }
                const UGLIR::Type *type = findType(expression.type);
                while (type != nullptr && type->kind == UGLIR::TypeKind::Array)
                {
                    type = findType(type->elementType);
                }
                if (type != nullptr && type->kind == UGLIR::TypeKind::Workgroup && expression.kind == UGLIR::ExpressionKind::DeclRef)
                {
                    return {"threadgroup", UGLIR::AccessMode::ReadWrite};
                }
                if (type != nullptr && type->kind == UGLIR::TypeKind::Buffer)
                {
                    if (type->resourceKind == UGLIR::ResourceKind::UniformBuffer)
                    {
                        return {"constant", UGLIR::AccessMode::Read};
                    }
                    return {"device", type->accessMode};
                }
                if (!expression.operands.empty() &&
                    (expression.kind == UGLIR::ExpressionKind::MemberRef ||
                     expression.kind == UGLIR::ExpressionKind::Subscript))
                {
                    return storageAccessForExpression(expression.operands.front());
                }
                return {};
            }

            /** Emits an integer buffer or workgroup vector component through a scalar pointer without touching adjacent lanes. */
            std::string emitStorageVectorComponent(const UGLIR::Expression &expression)
            {
                if (expression.operands.empty())
                {
                    return {};
                }
                const auto valueType = describeStorageValueType(expression.operands.front().type);
                if (!valueType.has_value() || valueType->vectorWidth <= 1u || valueType->matrixColumns != 0u ||
                    (valueType->scalarKind != UGLIR::ScalarKind::Int && valueType->scalarKind != UGLIR::ScalarKind::UInt))
                {
                    return {};
                }
                if (expression.operands.front().kind == UGLIR::ExpressionKind::MemberRef &&
                    !expression.operands.front().operands.empty() && expression.operands.front().name.size() != 1u)
                {
                    const auto parentType = describeStorageValueType(expression.operands.front().operands.front().type);
                    if (parentType.has_value() && parentType->vectorWidth > 1u && parentType->matrixColumns == 0u)
                    {
                        return {};
                    }
                }
                const MSLStorageAccess storage = storageAccessForExpression(expression.operands.front());
                if (storage.addressSpace == nullptr || std::string(storage.addressSpace) == "constant")
                {
                    return {};
                }
                std::string index;
                if (expression.kind == UGLIR::ExpressionKind::Subscript && expression.operands.size() == 2u)
                {
                    index = emitExpression(expression.operands[1]);
                }
                else if (expression.kind == UGLIR::ExpressionKind::MemberRef && expression.name.size() == 1u)
                {
                    switch (expression.name.front())
                    {
                    case 'x': case 'r': case 's':
                        index = "0";
                        break;
                    case 'y': case 'g': case 't':
                        index = "1";
                        break;
                    case 'z': case 'b': case 'p':
                        index = "2";
                        break;
                    case 'w': case 'a': case 'q':
                        index = "3";
                        break;
                    default:
                        return {};
                    }
                }
                else
                {
                    return {};
                }
                const std::string qualifier = std::string(storage.accessMode == UGLIR::AccessMode::Read ? "const " : "") +
                                              storage.addressSpace + " ";
                return "((" + qualifier + metalScalarTypeName(valueType->scalarKind) + "*)&(" +
                       emitExpression(expression.operands.front()) + "))[" + index + "]";
            }

            /** Creates an operation-local integer atomic view of genuine buffer or workgroup storage. */
            std::string emitAtomicTargetArgument(const UGLIR::Expression &expression, bool isLoad)
            {
                const MSLStorageAccess storage = storageAccessForExpression(expression);
                const auto valueType = describeStorageValueType(expression.type);
                if (!valueType.has_value() || valueType->bitWidth != 32u || valueType->vectorWidth != 1u ||
                    valueType->matrixColumns != 0u ||
                    (valueType->scalarKind != UGLIR::ScalarKind::UInt && valueType->scalarKind != UGLIR::ScalarKind::Int))
                {
                    addDiagnostic(expression.sourceLocation, "Metal atomic targets must be scalar 32-bit int or uint storage.");
                    return {};
                }
                if (storage.addressSpace == nullptr || std::string(storage.addressSpace) == "constant")
                {
                    addDiagnostic(expression.sourceLocation, "Metal atomic targets must refer to storage-buffer or GroupShared storage; local values are not atomic storage.");
                    return {};
                }
                if (!isLoad && storage.accessMode == UGLIR::AccessMode::Read)
                {
                    addDiagnostic(expression.sourceLocation, "Metal atomic writes require writable storage-buffer or GroupShared storage.");
                    return {};
                }
                const std::string qualifier = std::string(isLoad ? "const " : "") + storage.addressSpace + " ";
                return "(*(" + qualifier + "atomic_" + metalScalarTypeName(valueType->scalarKind) + "*)&(" +
                       emitExpression(expression) + "))";
            }

            /** Collects the Metal ABI expansion required for all UGLIR PixelLocalInput parameters. */
            std::vector<MSLPixelLocalInputParameter> collectPixelLocalInputParameters(const UGLIR::Function &function)
            {
                std::vector<MSLPixelLocalInputParameter> result;
                for (const UGLIR::FunctionParameter &parameter : function.parameters)
                {
                    if (parameter.semanticKind != UGLIR::BuiltinSemanticKind::PixelLocalInput)
                    {
                        continue;
                    }
                    if (findType(parameter.type) == nullptr)
                    {
                        addDiagnostic(parameter.sourceLocation, "PixelLocalInput parameter \"" + parameter.name + "\" uses an unknown framebuffer type \"" + parameter.type + "\".");
                        continue;
                    }

                    MSLPixelLocalInputParameter inputParameter;
                    inputParameter.parameterName = sanitizeMSLIdentifier(parameter.name);
                    inputParameter.parameterTypeName = parameter.type;
                    inputParameter.inputStructName = sanitizeMSLIdentifier(parameter.type) + "_PixelLocalInput";
                    inputParameter.sourceLocation = parameter.sourceLocation;

                    const std::string resourcePrefix = parameter.name + ".";
                    for (const UGLIR::ResourceBinding &resource : mModule.reflection.resources)
                    {
                        if (resource.kind != UGLIR::ResourceKind::InputAttachment ||
                            resource.name.rfind(resourcePrefix, 0) != 0)
                        {
                            continue;
                        }
                        const std::string fieldName = resource.name.substr(resourcePrefix.size());
                        inputParameter.attachments.push_back(MSLPixelLocalInputAttachment{
                            .fieldName = fieldName,
                            .metalParameterName = "_UGLC_PixelLocalInput_" + inputParameter.parameterName + "_" + sanitizeMSLIdentifier(fieldName),
                            .metalTypeName = pixelLocalInputAttachmentTypeName(resource),
                            .colorAttachmentIndex = pixelLocalInputColorAttachmentIndex(parameter, resource, fieldName),
                            .sourceLocation = resource.sourceLocation,
                        });
                    }

                    std::sort(inputParameter.attachments.begin(),
                              inputParameter.attachments.end(),
                              [](const MSLPixelLocalInputAttachment &left, const MSLPixelLocalInputAttachment &right) {
                                  if (left.colorAttachmentIndex != right.colorAttachmentIndex)
                                  {
                                      return left.colorAttachmentIndex < right.colorAttachmentIndex;
                                  }
                                  return left.fieldName < right.fieldName;
                              });
                    result.push_back(std::move(inputParameter));
                }
                return result;
            }

            /** Finds a previously collected PixelLocalInput expansion plan by sanitized parameter name. */
            const MSLPixelLocalInputParameter *findPixelLocalInputParameter(const UGLIR::FunctionParameter &parameter) const
            {
                const std::string parameterName = sanitizeMSLIdentifier(parameter.name);
                for (const MSLPixelLocalInputParameter &inputParameter : mPixelLocalInputParameters)
                {
                    if (inputParameter.parameterName == parameterName)
                    {
                        return &inputParameter;
                    }
                }
                return nullptr;
            }

            /** Returns true when a struct field should be emitted for the requested Metal ABI role. */
            bool shouldEmitStructField(const UGLIR::TypeField &field, MSLStructRole role) const
            {
                if (field.semanticKind == UGLIR::BuiltinSemanticKind::ClipDistance &&
                    role == MSLStructRole::StageVarying &&
                    mModule.reflection.stage == UGLIR::ShaderStage::Fragment)
                {
                    return false;
                }
                if (role != MSLStructRole::Framebuffer)
                {
                    return true;
                }
                return field.semanticKind != UGLIR::BuiltinSemanticKind::PixelLocalDepth && isActiveFramebufferOutputField(field);
            }

            /** Returns true when a type name denotes UGL workgroup storage. */
            bool isWorkgroupTypeName(const std::string &typeName) const
            {
                const UGLIR::Type *type = findType(typeName);
                return type != nullptr && type->kind == UGLIR::TypeKind::Workgroup;
            }

            /** Returns the shader value type stored inside a workgroup-storage wrapper. */
            std::string workgroupElementTypeName(const std::string &typeName, const UGLIR::SourceLocation &location)
            {
                const UGLIR::Type *type = findType(typeName);
                if (type == nullptr || type->kind != UGLIR::TypeKind::Workgroup || type->elementType.empty())
                {
                    addDiagnostic(location, "workgroup type \"" + typeName + "\" is missing its element type.");
                    return "uint";
                }
                return type->elementType;
            }

            /** Converts one UGLIR type name into the Metal type spelling supported by Phase 4. */
            std::string emitTypeName(const std::string &typeName, const UGLIR::SourceLocation &location)
            {
                if (const std::string canonicalTypeName = canonicalMetalValueTypeName(typeName); !canonicalTypeName.empty())
                {
                    return canonicalTypeName;
                }

                const UGLIR::Type *type = findType(typeName);
                if (type == nullptr)
                {
                    addDiagnostic(location, "unsupported UGLIR type \"" + typeName + "\".");
                    return sanitizeMSLIdentifier(typeName);
                }

                switch (type->kind)
                {
                case UGLIR::TypeKind::Void:
                    return "void";
                case UGLIR::TypeKind::Bool:
                    return "bool";
                case UGLIR::TypeKind::Int:
                    if (type->bitWidth == 32)
                    {
                        return "int";
                    }
                    break;
                case UGLIR::TypeKind::UInt:
                    if (type->bitWidth == 32)
                    {
                        return "uint";
                    }
                    break;
                case UGLIR::TypeKind::Float:
                    if (type->bitWidth == 32)
                    {
                        return "float";
                    }
                    break;
                case UGLIR::TypeKind::Half:
                    return "half";
                case UGLIR::TypeKind::Vector:
                    return emitTypeName(type->elementType, location) + std::to_string(type->vectorWidth);
                case UGLIR::TypeKind::Struct:
                    return sanitizeMSLIdentifier(type->name);
                case UGLIR::TypeKind::Array:
                    return emitTypeName(type->elementType, location);
                case UGLIR::TypeKind::Workgroup:
                    return emitTypeName(type->elementType, location);
                case UGLIR::TypeKind::Buffer:
                    return std::string(type->resourceKind == UGLIR::ResourceKind::UniformBuffer ? "constant " : type->accessMode == UGLIR::AccessMode::Read ? "device const " : "device ") + emitTypeName(type->elementType, location) + "*";
                case UGLIR::TypeKind::Texture:
                {
                    const std::string textureType = metalTextureObjectTypeName(type->textureDimension);
                    std::string accessSuffix;
                    if (type->accessMode == UGLIR::AccessMode::ReadWrite)
                    {
                        accessSuffix = ", access::read_write";
                    }
                    else if (type->accessMode == UGLIR::AccessMode::Write)
                    {
                        accessSuffix = ", access::write";
                    }
                    else if (type->resourceKind == UGLIR::ResourceKind::StorageTexture)
                    {
                        accessSuffix = ", access::read";
                    }
                    std::string elementType = metalTextureElementType(type->elementType);
                    if (type->textureFormat != UGLIR::TextureFormat::Unknown)
                    {
                        const std::string token = UGLIR::textureFormatToken(type->textureFormat);
                        const auto mapped = type->resourceKind == UGLIR::ResourceKind::StorageTexture
                            ? UGLC::CodeGen::MSL::MakeFormatToVectorTypeForStorageTexture(token)
                            : UGLC::CodeGen::MSL::MakeFormatToVectorTypeForTexture(token);
                        if (mapped.has_value())
                        {
                            elementType = *mapped;
                        }
                        else
                        {
                            addDiagnostic(location, "Unsupported Metal texture format \"" + token + "\".");
                        }
                    }
                    return textureType + "<" + elementType + accessSuffix + ">";
                }
                case UGLIR::TypeKind::Sampler:
                    return "sampler";
                default:
                    break;
                }

                addDiagnostic(location, "unsupported UGLIR type kind for \"" + typeName + "\".");
                return sanitizeMSLIdentifier(typeName);
            }

            /** Returns true when a UGLIR type is a shader resource alias that should not appear in helper ABI. */
            bool isResourceAliasType(const std::string &typeName) const
            {
                const UGLIR::Type *type = findType(typeName);
                return type != nullptr && type->kind == UGLIR::TypeKind::Resource;
            }

            /** Returns true when a struct is a DSL resource holder rather than a shader-value struct. */
            bool hasResourceField(const UGLIR::Type &type) const
            {
                for (const UGLIR::TypeField &field : type.fields)
                {
                    const UGLIR::Type *fieldType = findType(field.type);
                    if (fieldType != nullptr && fieldType->role != UGLIR::TypeRole::Value)
                    {
                        return true;
                    }
                    if (fieldType != nullptr &&
                        (fieldType->kind == UGLIR::TypeKind::Resource || fieldType->kind == UGLIR::TypeKind::Buffer ||
                         fieldType->kind == UGLIR::TypeKind::Texture || fieldType->kind == UGLIR::TypeKind::Sampler))
                    {
                        return true;
                    }
                }
                return false;
            }

            /** Emits every fixed-size array dimension, from the outermost array to its element type. */
            std::string emitArrayDimensions(const UGLIR::Type &type) const
            {
                std::string dimensions;
                const UGLIR::Type *arrayType = &type;
                while (arrayType != nullptr && arrayType->kind == UGLIR::TypeKind::Array)
                {
                    dimensions += "[" + std::to_string(arrayType->arrayCount) + "]";
                    arrayType = findType(arrayType->elementType);
                }
                return dimensions;
            }

            /** Emits a Metal struct field declaration while preserving fixed-size array fields. */
            std::string emitStructFieldDeclaration(const UGLIR::TypeField &field,
                                                   const std::string &fieldType,
                                                   const std::string &fieldAttribute) const
            {
                const UGLIR::Type *type = findType(field.type);
                if (type != nullptr && type->kind == UGLIR::TypeKind::Array)
                {
                    if (field.semanticKind == UGLIR::BuiltinSemanticKind::ClipDistance)
                    {
                        return fieldType + " " + sanitizeMSLIdentifier(field.name) +
                            fieldAttribute + emitArrayDimensions(*type);
                    }
                    return fieldType + " " + sanitizeMSLIdentifier(field.name) + emitArrayDimensions(*type) + fieldAttribute;
                }
                return fieldType + " " + sanitizeMSLIdentifier(field.name) + fieldAttribute;
            }

            /** Emits all user struct declarations required by helper signatures and local variables. */
            void emitStructDeclarations(std::ostringstream &stream)
            {
                for (const UGLIR::Type &type : mModule.types)
                {
                    if (type.kind != UGLIR::TypeKind::Struct || type.fields.empty() || (!mModule.reflection.arguments.enabled && hasResourceField(type)) ||
                        type.role != UGLIR::TypeRole::Value)
                    {
                        continue;
                    }
                    const MSLStructRole role = structRoleForTypeName(type.name);
                    stream << "struct " << sanitizeMSLIdentifier(type.name) << "\n{\n";
                    for (const UGLIR::TypeField &field : type.fields)
                    {
                        if (!shouldEmitStructField(field, role))
                        {
                            continue;
                        }
                        const uint32_t location = role == MSLStructRole::Framebuffer ? stageOutputLocationForField(field) : field.location;
                        std::string fieldType = emitTypeName(field.type, field.sourceLocation);
                        stream << "    " << emitStructFieldDeclaration(field, fieldType, metalStageFieldAttribute(field, role, location)) << ";\n";
                    }
                    stream << "};\n\n";
                }
            }

            /** Emits plain pixel-local input structs used to materialize Metal framebuffer-fetch parameters. */
            void emitPixelLocalInputStructDeclarations(std::ostringstream &stream)
            {
                std::unordered_set<std::string> emittedStructNames;
                for (const MSLPixelLocalInputParameter &inputParameter : mPixelLocalInputParameters)
                {
                    if (!emittedStructNames.insert(inputParameter.inputStructName).second)
                    {
                        continue;
                    }
                    const UGLIR::Type *inputType = findType(inputParameter.parameterTypeName);
                    if (inputType == nullptr)
                    {
                        addDiagnostic(inputParameter.sourceLocation, "PixelLocalInput struct type \"" + inputParameter.parameterTypeName + "\" was not registered in UGLIR.");
                        continue;
                    }

                    stream << "struct " << inputParameter.inputStructName << "\n{\n";
                    for (const UGLIR::TypeField &field : inputType->fields)
                    {
                        stream << "    " << emitTypeName(field.type, field.sourceLocation) << " "
                               << sanitizeMSLIdentifier(field.name) << ";\n";
                    }
                    stream << "};\n\n";
                }
            }

            /** Reconstructs one Args value or resource aggregate from the canonical scalar words and resource fields. */
            std::string emitArgumentValue(const std::string &typeName, const std::string &path)
            {
                const auto *type = findType(typeName);
                if (type == nullptr)
                {
                    addDiagnostic(mModule.sourceLocation, "Missing Args value type " + typeName);
                    return "0";
                }
                for (const auto &resource : mModule.reflection.resources)
                {
                    if (UGLIR::isArgumentBackedResource(resource) && resource.name == path)
                    {
                        return "__ugl_args->r" + std::to_string(resource.bindingIndex);
                    }
                }
                for (const auto &field : mModule.reflection.arguments.values)
                {
                    if (field.path != path)
                    {
                        continue;
                    }
                    const auto value = describeValueType(typeName);
                    const std::string scalar = (value && value->scalarKind != UGLIR::ScalarKind::None) ? metalScalarTypeName(value->scalarKind) : "float";
                    auto decodeWord = [&](uint32_t wordIndex) -> std::string {
                        const std::string word = "__ugl_args->words[" + std::to_string(wordIndex) + "]";
                        if (scalar == "bool")
                        {
                            return "bool(" + word + ")";
                        }
                        if (scalar == "uint")
                        {
                            return word;
                        }
                        if (scalar == "half")
                        {
                            return "as_type<half>(ushort(" + word + "))";
                        }
                        return "as_type<" + scalar + ">(" + word + ")";
                    };
                    std::vector<std::string> items;
                    if (type->kind == UGLIR::TypeKind::Matrix)
                    {
                        for (uint32_t row = 0; row < type->matrixRows; ++row)
                        {
                            std::vector<std::string> rowItems;
                            for (uint32_t col = 0; col < type->matrixColumns; ++col)
                            {
                                rowItems.push_back(decodeWord(field.offset / 4u + row * type->matrixColumns + col));
                            }
                            items.push_back(scalar + std::to_string(type->matrixColumns) + "(" + joinCommaSeparated(rowItems) + ")");
                        }
                    }
                    else
                    {
                        for (uint32_t lane = 0; lane < field.scalarCount; ++lane)
                        {
                            items.push_back(decodeWord(field.offset / 4u + lane));
                        }
                    }
                    return emitTypeName(typeName, mModule.sourceLocation) + "(" + joinCommaSeparated(items) + ")";
                }
                std::vector<std::string> elements;
                if (type->kind == UGLIR::TypeKind::Array)
                {
                    for (uint32_t index = 0; index < type->arrayCount; ++index)
                    {
                        elements.push_back(emitArgumentValue(type->elementType, path + "[" + std::to_string(index) + "]"));
                    }
                }
                else
                {
                    for (const auto &field : type->fields)
                    {
                        elements.push_back(emitArgumentValue(field.type, path + "." + field.name));
                    }
                }
                return "{" + joinCommaSeparated(elements) + "}";
            }

            /** Emits a directly encoded Metal argument block and ordinary-value readers using the same offsets as host code. */
            void emitArgumentDeclarations(std::ostringstream &stream)
            {
                const auto &layout = mModule.reflection.arguments;
                if (!layout.enabled)
                {
                    return;
                }
                stream << "struct UGLArgs\n{\n    uint words[" << layout.valueByteSize / 4 << "];\n";
                for (const auto &resource : mModule.reflection.resources)
                {
                    if (!UGLIR::isArgumentBackedResource(resource))
                    {
                        continue;
                    }
                    const auto paramIter = mResourcesByUGLIRName.find(resource.name);
                    if (paramIter == mResourcesByUGLIRName.end())
                    {
                        continue;
                    }
                    const auto &parameter = paramIter->second;
                    const auto end = parameter.argumentBufferFieldDeclaration.find(" [[id(");
                    stream << "    " << parameter.argumentBufferFieldDeclaration.substr(0, end) << ";\n";
                    if (resource.kind == UGLIR::ResourceKind::StorageBuffer ||
                        resource.kind == UGLIR::ResourceKind::UniformBuffer ||
                        UGLIR::isBindlessTextureHandleBufferResource(resource))
                    {
                        stream << "    ulong r" << resource.bindingIndex << "_length;\n";
                    }
                }
                stream << "};\nstatic_assert(sizeof(UGLArgs) == " << layout.byteSize << ", \"Args ABI size mismatch\");\n\n";
                for (const auto &parameter : layout.parameters)
                {
                    const auto *type = findType(parameter.type);
                    if (type == nullptr || type->kind == UGLIR::TypeKind::Buffer || type->kind == UGLIR::TypeKind::Resource ||
                        type->kind == UGLIR::TypeKind::Texture || type->kind == UGLIR::TypeKind::Sampler)
                    {
                        continue;
                    }
                    if ((type->kind == UGLIR::TypeKind::Struct || type->kind == UGLIR::TypeKind::Array) &&
                        !mUsedAggregateArgumentParameters.contains(parameter.name))
                    {
                        continue;
                    }
                    std::string resultType = emitTypeName(parameter.type, mModule.sourceLocation);
                    std::string value = emitArgumentValue(parameter.type, parameter.name);
                    if (type->kind == UGLIR::TypeKind::Array)
                    {
                        std::function<std::string(const UGLIR::Type &)> emitMetalArrayType = [&](const UGLIR::Type &arr) -> std::string {
                            const UGLIR::Type *elem = findType(arr.elementType);
                            const std::string elemTypeName = (elem != nullptr && elem->kind == UGLIR::TypeKind::Array)
                                                                 ? emitMetalArrayType(*elem)
                                                                 : emitTypeName(arr.elementType, mModule.sourceLocation);
                            return "array<" + elemTypeName + ", " + std::to_string(arr.arrayCount) + ">";
                        };
                        resultType = emitMetalArrayType(*type);
                        value = "{" + value + "}";
                    }
                    stream << "inline " << resultType << " __ugl_read_" << sanitizeMSLIdentifier(parameter.name) << "(constant UGLArgs* __ugl_args)\n{\n    return "
                           << value << ";\n}\n\n";
                }
            }

            /** Emits the Metal argument-buffer structs that mirror host bind-group layouts. */
            void emitBindGroupArgumentStructDeclarations(std::ostringstream &stream)
            {
                std::unordered_set<std::string> emittedTypeNames;
                for (const MSLBindGroupParameter &bindGroup : mBindGroupParameters)
                {
                    if (!emittedTypeNames.insert(bindGroup.typeName).second)
                    {
                        continue;
                    }
                    stream << "struct " << bindGroup.typeName << "\n{\n";
                    for (const UGLIR::ResourceBinding &resource : mModule.reflection.resources)
                    {
                        const auto iter = mResourcesByUGLIRName.find(resource.name);
                        if (iter == mResourcesByUGLIRName.end() || iter->second.bindGroupName != bindGroup.bindGroupName)
                        {
                            continue;
                        }
                        stream << "    " << iter->second.argumentBufferFieldDeclaration << ";\n";
                    }
                    stream << "};\n\n";
                }
            }

            /** Populates the helper and argument-buffer field declarations for one resource parameter. */
            static void assignResourceTypeDeclarations(MSLResourceParameter &parameter, const std::string &metalTypeDeclaration)
            {
                parameter.helperDeclaration = metalTypeDeclaration + " " + parameter.metalName;
                parameter.argumentBufferFieldDeclaration = metalTypeDeclaration + " " + sanitizeMSLIdentifier(parameter.resourceFieldName)
                                                           + " [[id(" + std::to_string(parameter.bindingIndex) + ")]]";
            }

            /** Builds all Metal resource parameter declarations from UGLIR reflection. */
            void buildResourceParameterDeclarations()
            {
                std::unordered_set<std::string> usedBindGroups;
                for (const UGLIR::ResourceBinding &resource : mModule.reflection.resources)
                {
                    auto iter = mResourcesByUGLIRName.find(resource.name);
                    if (iter == mResourcesByUGLIRName.end())
                    {
                        continue;
                    }
                    if (usedBindGroups.insert(iter->second.bindGroupName).second)
                    {
                        if (const UGLIR::BindGroupBinding *bindGroup = findBindGroupForResource(resource))
                        {
                            mBindGroupParameters.push_back(MSLBindGroupParameter{
                                .bindGroupName = bindGroup->name,
                                .metalName = sanitizeMSLIdentifier(bindGroup->name),
                                .typeName = sanitizeMSLIdentifier(bindGroup->typeName.empty() ? bindGroup->name + "BindGroup" : bindGroup->typeName),
                                .metalBufferIndex = bindGroup->bindGroupIndex,
                            });
                        }
                    }

                    if (resource.kind == UGLIR::ResourceKind::StorageBuffer)
                    {
                        const std::string addressSpace = effectiveMSLResourceAccessMode(resource) == UGLIR::AccessMode::Read ? "const device " : "device ";
                        assignResourceTypeDeclarations(iter->second, addressSpace + emitTypeName(resource.elementType, resource.sourceLocation) + "*");
                        continue;
                    }
                    if (resource.kind == UGLIR::ResourceKind::UniformBuffer)
                    {
                        assignResourceTypeDeclarations(iter->second, "constant " + emitTypeName(resource.elementType, resource.sourceLocation) + "*");
                        continue;
                    }
                    if (resource.kind == UGLIR::ResourceKind::Texture || resource.kind == UGLIR::ResourceKind::StorageTexture)
                    {
                        const UGLIR::AccessMode effectiveAccess = effectiveMSLResourceAccessMode(resource);
                        if (resource.resourceRole == UGLIR::ResourceRole::TextureValue && resource.arrayCount > 1u)
                        {
                            const std::string wrapperType = UGLC::CodeGen::MSL::getBindlessTextureWrapperFromTemplateType(
                                effectiveAccess == UGLIR::AccessMode::ReadWrite, metalTextureElementType(resource));
                            if (wrapperType.empty())
                            {
                                addDiagnostic(resource.sourceLocation, "Metal texture component array requires a supported scalar element type.");
                                continue;
                            }
                            const std::string qualifier = UGLIR::isArgumentBackedResource(resource) ? "const device " : "device ";
                            assignResourceTypeDeclarations(iter->second, qualifier + wrapperType + "*");
                            continue;
                        }
                        const std::string textureObjectType = metalTextureObjectTypeName(resource.textureDimension) + "<"
                                                              + metalTextureElementType(resource) + metalTextureAccessSuffix(resource, effectiveAccess) + ">";
                        assignResourceTypeDeclarations(iter->second, textureObjectType);
                        continue;
                    }
                    if (resource.kind == UGLIR::ResourceKind::Sampler)
                    {
                        assignResourceTypeDeclarations(iter->second, "sampler");
                        continue;
                    }
                    addDiagnostic(resource.sourceLocation, "unsupported resource kind for Phase 8 MSL emission.");
                }
            }

            /** Returns the texture DSL operation represented by a UGLIR call expression. */
            UGLC::CodeGen::TextureMemberCallKind textureMemberCallKindForExpression(const UGLIR::Expression &expression) const
            {
                static constexpr std::array<MSLTextureCallKindEntry, 11> kTextureCallKinds{{
                    {UGLIR::IntrinsicCallKind::TextureRead, UGLC::CodeGen::TextureMemberCallKind::Read},
                    {UGLIR::IntrinsicCallKind::TextureWrite, UGLC::CodeGen::TextureMemberCallKind::Write},
                    {UGLIR::IntrinsicCallKind::TextureSample, UGLC::CodeGen::TextureMemberCallKind::Sample},
                    {UGLIR::IntrinsicCallKind::TextureSampleLevel, UGLC::CodeGen::TextureMemberCallKind::SampleLevel},
                    {UGLIR::IntrinsicCallKind::TextureSampleGrad, UGLC::CodeGen::TextureMemberCallKind::SampleGrad},
                    {UGLIR::IntrinsicCallKind::TextureGather, UGLC::CodeGen::TextureMemberCallKind::Gather},
                    {UGLIR::IntrinsicCallKind::TextureGatherRed, UGLC::CodeGen::TextureMemberCallKind::GatherRed},
                    {UGLIR::IntrinsicCallKind::TextureGatherGreen, UGLC::CodeGen::TextureMemberCallKind::GatherGreen},
                    {UGLIR::IntrinsicCallKind::TextureGatherBlue, UGLC::CodeGen::TextureMemberCallKind::GatherBlue},
                    {UGLIR::IntrinsicCallKind::TextureGatherAlpha, UGLC::CodeGen::TextureMemberCallKind::GatherAlpha},
                    {UGLIR::IntrinsicCallKind::TextureGetDimensions, UGLC::CodeGen::TextureMemberCallKind::GetDimensions},
                }};
                for (const MSLTextureCallKindEntry &entry : kTextureCallKinds)
                {
                    if (entry.kind == expression.intrinsicCallKind)
                    {
                        return entry.callKind;
                    }
                }
                return UGLC::CodeGen::TextureMemberCallKind::Unknown;
            }

            /** Emits helper function declarations so mutually ordered helper calls resolve in Metal. */
            void emitInternalHelperFunctionPrototypes(std::ostringstream &stream)
            {
                bool emittedAnyPrototype = false;
                for (const UGLIR::Function &function : mModule.functions)
                {
                    if (function.isEntryPoint)
                    {
                        continue;
                    }
                    stream << emitFunctionSignature(function) << ";\n";
                    emittedAnyPrototype = true;
                }
                if (emittedAnyPrototype)
                {
                    stream << "\n";
                }
            }

            /** Emits all internal helper function definitions before the entry function body. */
            void emitInternalHelperFunctions(std::ostringstream &stream)
            {
                for (const UGLIR::Function &function : mModule.functions)
                {
                    if (function.isEntryPoint)
                    {
                        continue;
                    }
                    emitHelperFunction(stream, function);
                    stream << "\n";
                }
            }

            /** Returns the local thread-copy variable name used when a constant resource value must bind to a helper reference. */
            std::string uniformThreadCopyName(const MSLResourceParameter &resource) const
            {
                return "__uglc_thread_" + resource.metalName;
            }

            /** Returns the UniformBuffer resource whose value must be copied before passing the expression to a thread reference. */
            const MSLResourceParameter *findUniformThreadReferenceResource(const UGLIR::Expression &expression) const
            {
                if (const MSLResourceParameter *resource = findResourceParameterForExpression(expression))
                {
                    return resource->kind == UGLIR::ResourceKind::UniformBuffer ? resource : nullptr;
                }
                if (expression.kind == UGLIR::ExpressionKind::Call &&
                    expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::UniformBufferRead &&
                    !expression.operands.empty())
                {
                    const MSLResourceParameter *resource = findResourceParameterForExpression(expression.operands.front());
                    return resource != nullptr && resource->kind == UGLIR::ResourceKind::UniformBuffer ? resource : nullptr;
                }
                return nullptr;
            }

            /** Emits local thread copies for UniformBuffer records that must bind to helper reference parameters. */
            void emitUniformThreadCopyDeclarations(std::ostringstream &stream,
                                                   const UGLIR::Function &function,
                                                   int indentLevel)
            {
                std::unordered_set<std::string> resourceNames;
                UGLIR::forEachStatementExpression(function.body, [&](const UGLIR::Expression &expression) {
                    if (expression.kind != UGLIR::ExpressionKind::Call)
                    {
                        return;
                    }
                    const auto functionIter = mFunctionsByName.find(expression.name);
                    if (functionIter == mFunctionsByName.end())
                    {
                        return;
                    }
                    const UGLIR::Function &callee = *functionIter->second;
                    size_t parameterIndex = 0;
                    for (const UGLIR::Expression &operand : expression.operands)
                    {
                        if (isResourceAliasType(operand.type))
                        {
                            continue;
                        }
                        const UGLIR::FunctionParameter *parameter = nextEmittedHelperParameter(callee, parameterIndex);
                        if (parameter == nullptr)
                        {
                            break;
                        }
                        if (parameter->isReference)
                        {
                            if (const MSLResourceParameter *resource = findUniformThreadReferenceResource(operand))
                            {
                                resourceNames.insert(resource->uglirName);
                            }
                        }
                    }
                });
                if (resourceNames.empty())
                {
                    return;
                }

                std::vector<std::string> orderedResourceNames(resourceNames.begin(), resourceNames.end());
                std::sort(orderedResourceNames.begin(), orderedResourceNames.end());
                const std::string indent = makeIndent(indentLevel);
                for (const std::string &resourceName : orderedResourceNames)
                {
                    const auto resourceIter = mResourcesByUGLIRName.find(resourceName);
                    if (resourceIter == mResourcesByUGLIRName.end())
                    {
                        continue;
                    }
                    const MSLResourceParameter &resource = resourceIter->second;
                    stream << indent << emitTypeName(resource.elementType, mModule.sourceLocation)
                           << " " << uniformThreadCopyName(resource)
                           << " = (*" << resourceAccessExpression(resource) << ");\n";
                }
            }

            /** Emits local variables for RenderEntity entry parameters decoded from command-parameter metadata. */
            void emitDrawEntityParameterMaterialization(std::ostringstream &stream,
                                                        const UGLIR::Function &function,
                                                        int indentLevel)
            {
                if (!functionUsesDrawEntityParameters(function))
                {
                    return;
                }

                const std::string indent = makeIndent(indentLevel);
                const std::string commandParamsName = "__uglc_draw_command_params";
                const MSLResourceParameter *commandParamsResource = findFirstResourceByRole(UGLIR::ResourceRole::CommandParams);
                const MSLResourceParameter *accessBoundsResource = findFirstResourceByRole(UGLIR::ResourceRole::AccessBounds);
                if (commandParamsResource == nullptr || accessBoundsResource == nullptr)
                {
                    addDiagnostic(function.sourceLocation, "DrawEntity entry parameters require command-parameter and access-bounds resources.");
                    stream << indent << "uint2 " << commandParamsName << " = uint2(0u);\n";
                }
                else
                {
                    const std::string commandIndex = drawEntityInstanceIDSourceExpression(function);
                    const std::string commandCount = resourceAccessExpression(*accessBoundsResource) + "[0].y";
                    const std::string safeCommandIndex = "min(" + commandIndex + ", (max(" + commandCount + ", 1u) - 1u))";
                    stream << indent << "uint2 " << commandParamsName << " = "
                           << resourceAccessExpression(*commandParamsResource) << "[" << safeCommandIndex << "];\n";
                }
                for (const UGLIR::FunctionParameter &parameter : function.parameters)
                {
                    if (parameter.semanticKind == UGLIR::BuiltinSemanticKind::DrawEntityID)
                    {
                        stream << indent << "uint " << sanitizeMSLIdentifier(parameter.name) << " = " << commandParamsName << ".x;\n";
                    }
                    else if (parameter.semanticKind == UGLIR::BuiltinSemanticKind::DrawEntityInstanceID)
                    {
                        stream << indent << "uint " << sanitizeMSLIdentifier(parameter.name) << " = " << commandParamsName << ".y;\n";
                    }
                }
            }

            /** Emits a Metal shader entry with reflected resources and stage parameters. */
            void emitEntryFunction(std::ostringstream &stream, const UGLIR::Function &function)
            {
                const bool isCompute = function.entryKind == UGLIR::ShaderEntryKind::Compute;
                const std::string returnType = isCompute ? "void" : emitTypeName(function.returnType, function.sourceLocation);
                stream << metalEntryQualifierForEntryKind(function.entryKind) << " " << returnType << " "
                       << entryPointNameForEntryKind(function.entryKind) << "(\n";
                std::vector<std::string> parameters;
                if (mModule.reflection.arguments.enabled)
                {
                    parameters.push_back("constant UGLArgs* __ugl_args [[buffer(" + std::to_string(MetalArgumentRootBufferIndex) + ")]]");
                }
                for (const MSLBindGroupParameter &bindGroup : mBindGroupParameters)
                {
                    parameters.push_back("const constant " + bindGroup.typeName + "* " + bindGroup.metalName
                                         + " [[buffer(" + std::to_string(bindGroup.metalBufferIndex) + ")]]");
                }
                if (isCompute)
                {
                    parameters.push_back("uint " + mHiddenWaveLaneIndexName + " [[thread_index_in_simdgroup]]");
                    parameters.push_back("uint " + mHiddenWaveLaneCountName + " [[threads_per_simdgroup]]");
                }
                if (functionUsesDrawEntityParameters(function) && !findInstanceIDParameterName(function).has_value())
                {
                    parameters.push_back("uint __uglc_draw_instance_id [[instance_id]]");
                }
                std::vector<const MSLPixelLocalInputParameter *> pixelLocalInputParameters;
                for (const UGLIR::FunctionParameter &parameter : function.parameters)
                {
                    if (isResourceAliasType(parameter.type))
                    {
                        continue;
                    }
                    if (parameter.semanticKind == UGLIR::BuiltinSemanticKind::DrawEntityID ||
                        parameter.semanticKind == UGLIR::BuiltinSemanticKind::DrawEntityInstanceID)
                    {
                        continue;
                    }
                    if (parameter.semanticKind == UGLIR::BuiltinSemanticKind::PixelLocalInput)
                    {
                        const MSLPixelLocalInputParameter *inputParameter = findPixelLocalInputParameter(parameter);
                        if (inputParameter == nullptr)
                        {
                            addDiagnostic(parameter.sourceLocation, "PixelLocalInput parameter \"" + parameter.name + "\" could not be mapped to Metal framebuffer-fetch parameters.");
                            continue;
                        }
                        pixelLocalInputParameters.push_back(inputParameter);
                        for (const MSLPixelLocalInputAttachment &attachment : inputParameter->attachments)
                        {
                            parameters.push_back(attachment.metalTypeName + " " + attachment.metalParameterName
                                                 + " [[color(" + std::to_string(attachment.colorAttachmentIndex) + ")]]");
                        }
                        continue;
                    }
                    parameters.push_back(emitEntryParameter(parameter, function.entryKind));
                }
                for (size_t index = 0; index < parameters.size(); ++index)
                {
                    stream << "    " << parameters[index];
                    if (index + 1 < parameters.size())
                    {
                        stream << ",";
                    }
                    stream << "\n";
                }
                stream << ")\n";
                const UGLIR::Function *previousFunction = mCurrentFunction;
                mCurrentFunction = &function;
                mEmittingEntryBody = true;
                {
                    LocalScopeGuard functionScope(mLocalNameScopes);
                    for (const UGLIR::FunctionParameter &parameter : function.parameters)
                    {
                        if (!isResourceAliasType(parameter.type))
                        {
                            declareLocalName(parameter.name);
                        }
                    }
                    stream << "{\n";
                    emitUniformThreadCopyDeclarations(stream, function, 1);
                    if (!pixelLocalInputParameters.empty())
                    {
                        for (const MSLPixelLocalInputParameter *inputParameter : pixelLocalInputParameters)
                        {
                            stream << "    " << inputParameter->inputStructName << " " << inputParameter->parameterName << ";\n";
                            const UGLIR::Type *inputStructType = findType(inputParameter->parameterTypeName);
                            for (const MSLPixelLocalInputAttachment &attachment : inputParameter->attachments)
                            {
                                std::string fieldMetalType;
                                if (inputStructType != nullptr)
                                {
                                    for (const UGLIR::TypeField &field : inputStructType->fields)
                                    {
                                        if (field.name == attachment.fieldName)
                                        {
                                            fieldMetalType = emitTypeName(field.type, field.sourceLocation);
                                            break;
                                        }
                                    }
                                }
                                const std::string convertedValue = fieldMetalType.empty() || fieldMetalType == attachment.metalTypeName
                                                                       ? attachment.metalParameterName
                                                                       : fieldMetalType + "(" + attachment.metalParameterName + ")";
                                stream << "    " << inputParameter->parameterName << "." << sanitizeMSLIdentifier(attachment.fieldName)
                                       << " = " << convertedValue << ";\n";
                            }
                        }
                    }
                    emitDrawEntityParameterMaterialization(stream, function, 1);
                    for (const UGLIR::Statement &statement : function.body)
                    {
                        emitStatement(stream, statement, 1);
                    }
                    stream << "}\n";
                }
                mEmittingEntryBody = false;
                mCurrentFunction = previousFunction;
            }

            /** Emits one helper function using the function name preserved by UGLIR lowering. */
            void emitHelperFunction(std::ostringstream &stream, const UGLIR::Function &function)
            {
                const UGLIR::Function *previousFunction = mCurrentFunction;
                mCurrentFunction = &function;
                stream << emitFunctionSignature(function) << "\n";
                {
                    LocalScopeGuard functionScope(mLocalNameScopes);
                    for (const UGLIR::FunctionParameter &parameter : function.parameters)
                    {
                        if (!isResourceAliasType(parameter.type))
                        {
                            declareLocalName(parameter.name);
                        }
                    }
                    stream << "{\n";
                    emitUniformThreadCopyDeclarations(stream, function, 1);
                    for (const UGLIR::Statement &statement : function.body)
                    {
                        emitStatement(stream, statement, 1);
                    }
                    stream << "}\n";
                }
                mCurrentFunction = previousFunction;
            }

            /** Emits one non-entry helper parameter while preserving C++ reference semantics for Metal. */
            std::string emitHelperParameterDeclaration(const UGLIR::FunctionParameter &parameter)
            {
                const std::string parameterName = sanitizeMSLIdentifier(parameter.name);
                const UGLIR::Type *parameterType = findType(parameter.type);
                if (parameterType != nullptr && parameterType->kind == UGLIR::TypeKind::Array)
                {
                    const std::string elementTypeName = emitTypeName(parameterType->elementType, parameter.sourceLocation);
                    return std::string(parameter.isConstReference ? "const thread " : "thread ") + elementTypeName + " (&" + parameterName + ")"
                           + emitArrayDimensions(*parameterType);
                }

                const std::string typeName = emitTypeName(parameter.type, parameter.sourceLocation);
                const bool isOpaqueResourceHandle = parameterType != nullptr &&
                    (parameterType->kind == UGLIR::TypeKind::Sampler ||
                     parameterType->kind == UGLIR::TypeKind::Texture ||
                     (parameter.isConstReference && parameterType->kind == UGLIR::TypeKind::Buffer));
                if (parameter.isReference && !isOpaqueResourceHandle)
                {
                    return std::string(parameter.isConstReference ? "const thread " : "thread ") + typeName + "& " + parameterName;
                }
                return typeName + " " + parameterName;
            }

            /** Emits an always-inline GPU function signature so Metal can eliminate call-boundary copies and unused arguments. */
            std::string emitFunctionSignature(const UGLIR::Function &function)
            {
                std::string result = "inline __attribute__((always_inline)) " + emitTypeName(function.returnType, function.sourceLocation) + " " + sanitizeMSLIdentifier(function.name) + "(";
                std::vector<std::string> parameters;
                if (mModule.reflection.arguments.enabled)
                {
                    parameters.push_back("constant UGLArgs* __ugl_args");
                }
                for (const UGLIR::FunctionParameter &parameter : function.parameters)
                {
                    if (isResourceAliasType(parameter.type))
                    {
                        continue;
                    }
                    parameters.push_back(emitHelperParameterDeclaration(parameter));
                }
                const auto usageIter = mFunctionResourceUsage.find(&function);
                for (size_t resourceIndex = 0; usageIter != mFunctionResourceUsage.end() && resourceIndex < mModule.reflection.resources.size(); ++resourceIndex)
                {
                    if (!usageIter->second.requiredResources[resourceIndex])
                    {
                        continue;
                    }
                    const UGLIR::ResourceBinding &resource = mModule.reflection.resources[resourceIndex];
                    const auto iter = mResourcesByUGLIRName.find(resource.name);
                    if (iter != mResourcesByUGLIRName.end() && !iter->second.helperDeclaration.empty())
                    {
                        parameters.push_back(iter->second.helperDeclaration);
                    }
                }
                if (mFunctionUsesWaveHiddenParams.contains(&function))
                {
                    parameters.push_back("uint " + mHiddenWaveLaneIndexName);
                    parameters.push_back("uint " + mHiddenWaveLaneCountName);
                }
                return result + joinCommaSeparated(parameters) + ")";
            }

            /** Emits one entry parameter and maps supported UGLIR semantics to Metal attributes. */
            std::string emitEntryParameter(const UGLIR::FunctionParameter &parameter, UGLIR::ShaderEntryKind entryKind)
            {
                const std::string typeName = emitTypeName(parameter.type, parameter.sourceLocation);
                const std::string parameterName = sanitizeMSLIdentifier(parameter.name);
                static constexpr std::array<MSLEntrySemanticRule, 12> kEntrySemanticRules{{
                    {UGLIR::BuiltinSemanticKind::DispatchThreadID, "[[thread_position_in_grid]]", false},
                    {UGLIR::BuiltinSemanticKind::GroupThreadID, "[[thread_position_in_threadgroup]]", false},
                    {UGLIR::BuiltinSemanticKind::GroupID, "[[threadgroup_position_in_grid]]", false},
                    {UGLIR::BuiltinSemanticKind::GroupIndex, "[[thread_index_in_threadgroup]]", true},
                    {UGLIR::BuiltinSemanticKind::VertexID, "[[vertex_id]]", true},
                    {UGLIR::BuiltinSemanticKind::InstanceID, "[[instance_id]]", true},
                    {UGLIR::BuiltinSemanticKind::PixelCoord, "[[position]]", false},
                    {UGLIR::BuiltinSemanticKind::SampleIndex, "[[sample_id]]", true},
                    {UGLIR::BuiltinSemanticKind::Barycentrics, "[[barycentric_coord]]", false},
                    {UGLIR::BuiltinSemanticKind::PrimitiveID, "[[primitive_id]]", true},
                    {UGLIR::BuiltinSemanticKind::StageInput, "[[stage_in]]", false},
                    {UGLIR::BuiltinSemanticKind::VertexInput, "[[stage_in]]", false},
                }};
                for (const MSLEntrySemanticRule &rule : kEntrySemanticRules)
                {
                    if (rule.semanticKind == parameter.semanticKind)
                    {
                        return (rule.forceUIntType ? std::string("uint") : typeName) + " " + parameterName + " " + rule.attribute;
                    }
                }
                if (parameter.semanticKind != UGLIR::BuiltinSemanticKind::None)
                {
                    addDiagnostic(parameter.sourceLocation,
                                  "unsupported entry semantic \"" + UGLIR::semanticDisplayName(parameter.semanticKind, parameter.semanticIndex) + "\".");
                    return typeName + " " + parameterName;
                }
                if ((entryKind == UGLIR::ShaderEntryKind::Vertex && mVertexInputStructNames.contains(parameter.type)) ||
                    ((entryKind == UGLIR::ShaderEntryKind::Fragment || entryKind == UGLIR::ShaderEntryKind::PixelLocal) && mStageVaryingStructNames.contains(parameter.type)))
                {
                    return typeName + " " + parameterName + " [[stage_in]]";
                }
                return typeName + " " + parameterName;
            }

            /** Returns true when one entry function needs draw command parameter decoding for RenderEntity parameters. */
            bool functionUsesDrawEntityParameters(const UGLIR::Function &function) const
            {
                for (const UGLIR::FunctionParameter &parameter : function.parameters)
                {
                    if (parameter.semanticKind == UGLIR::BuiltinSemanticKind::DrawEntityID ||
                        parameter.semanticKind == UGLIR::BuiltinSemanticKind::DrawEntityInstanceID)
                    {
                        return true;
                    }
                }
                return false;
            }

            /** Returns the sanitized name of the entry's explicit instance_id parameter when present. */
            std::optional<std::string> findInstanceIDParameterName(const UGLIR::Function &function) const
            {
                for (const UGLIR::FunctionParameter &parameter : function.parameters)
                {
                    if (parameter.semanticKind == UGLIR::BuiltinSemanticKind::InstanceID)
                    {
                        return sanitizeMSLIdentifier(parameter.name);
                    }
                }
                return std::nullopt;
            }

            /** Returns the local expression that carries the Metal instance_id value for draw entity decoding. */
            std::string drawEntityInstanceIDSourceExpression(const UGLIR::Function &function) const
            {
                return findInstanceIDParameterName(function).value_or("__uglc_draw_instance_id");
            }

            /** Emits a statement list wrapped in braces at the requested indentation level. */
            void emitStatementListAsBlock(std::ostringstream &stream, const std::vector<UGLIR::Statement> &statements, int indentLevel)
            {
                stream << makeIndent(indentLevel) << "{\n";
                LocalScopeGuard blockScope(mLocalNameScopes);
                for (const UGLIR::Statement &statement : statements)
                {
                    emitStatement(stream, statement, indentLevel + 1);
                }
                stream << makeIndent(indentLevel) << "}\n";
            }

            /** Emits a single structured UGLIR statement as Metal source. */
            void emitStatement(std::ostringstream &stream, const UGLIR::Statement &statement, int indentLevel)
            {
                const std::string indent = makeIndent(indentLevel);
                switch (statement.kind)
                {
                case UGLIR::StatementKind::Block:
                    emitStatementListAsBlock(stream, statement.children, indentLevel);
                    return;
                case UGLIR::StatementKind::VariableDeclaration:
                    stream << indent << emitVariableDeclaration(statement) << ";\n";
                    return;
                case UGLIR::StatementKind::Return:
                    if (statement.expressions.empty())
                    {
                        stream << indent << "return;\n";
                    }
                    else if (mCurrentFunction != nullptr && mCurrentFunction->isEntryPoint && mCurrentFunction->entryKind == UGLIR::ShaderEntryKind::Vertex)
                    {
                        emitVertexEntryReturnStatement(stream, statement, indentLevel);
                    }
                    else
                    {
                        stream << indent << "return " << emitExpression(statement.expressions.front()) << ";\n";
                    }
                    return;
                case UGLIR::StatementKind::If:
                    emitIfStatement(stream, statement, indentLevel);
                    return;
                case UGLIR::StatementKind::For:
                    emitForStatement(stream, statement, indentLevel);
                    return;
                case UGLIR::StatementKind::While:
                    emitWhileStatement(stream, statement, indentLevel);
                    return;
                case UGLIR::StatementKind::Do:
                    emitDoStatement(stream, statement, indentLevel);
                    return;
                case UGLIR::StatementKind::Switch:
                    emitSwitchStatement(stream, statement, indentLevel);
                    return;
                case UGLIR::StatementKind::Break:
                    stream << indent << "break;\n";
                    return;
                case UGLIR::StatementKind::Continue:
                    stream << indent << "continue;\n";
                    return;
                case UGLIR::StatementKind::Expression:
                    if (statement.expressions.empty())
                    {
                        addDiagnostic(statement.sourceLocation, "expression statement is missing its expression.");
                        return;
                    }
                    stream << indent << emitExpression(statement.expressions.front()) << ";\n";
                    return;
                default:
                    addDiagnostic(statement.sourceLocation, "unsupported UGLIR statement kind in Phase 4 MSL emission.");
                    return;
                }
            }

            /** Emits a UGLIR variable declaration without its trailing semicolon. */
            std::string emitVariableDeclaration(const UGLIR::Statement &statement)
            {
                std::string result;
                const UGLIR::Type *type = findType(statement.type);
                if (type != nullptr && type->kind == UGLIR::TypeKind::Array)
                {
                    const UGLIR::Type *leafType = type;
                    std::string leafTypeName = statement.type;
                    while (leafType != nullptr && leafType->kind == UGLIR::TypeKind::Array)
                    {
                        leafTypeName = leafType->elementType;
                        leafType = findType(leafTypeName);
                    }
                    const bool isWorkgroupArray = leafType != nullptr && leafType->kind == UGLIR::TypeKind::Workgroup;
                    const std::string valueTypeName = isWorkgroupArray ? workgroupElementTypeName(leafTypeName, statement.sourceLocation) : leafTypeName;
                    result = std::string(isWorkgroupArray ? "threadgroup " : "") + emitTypeName(valueTypeName, statement.sourceLocation) + " "
                           + sanitizeMSLIdentifier(statement.name) + emitArrayDimensions(*type);
                }
                else if (isWorkgroupTypeName(statement.type))
                {
                    const std::string valueTypeName = workgroupElementTypeName(statement.type, statement.sourceLocation);
                    result = "threadgroup " + emitTypeName(valueTypeName, statement.sourceLocation) + " "
                           + sanitizeMSLIdentifier(statement.name);
                }
                else
                {
                    result = emitTypeName(statement.type, statement.sourceLocation) + " " + sanitizeMSLIdentifier(statement.name);
                }
                if (!statement.expressions.empty())
                {
                    if (type != nullptr && type->kind == UGLIR::TypeKind::Array)
                    {
                        result += " = " + emitArrayInitializerExpression(type->arrayCount, statement.expressions.front());
                    }
                    else
                    {
                        result += " = " + emitExpression(statement.expressions.front());
                    }
                }
                if (!isResourceAliasType(statement.type))
                {
                    declareLocalName(statement.name);
                }
                return result;
            }

            /** Emits a Metal initializer list for a local fixed-size array declaration. */
            std::string emitArrayInitializerExpression(uint32_t arrayCount, const UGLIR::Expression &expression)
            {
                if (expression.kind != UGLIR::ExpressionKind::Construct)
                {
                    return emitExpression(expression);
                }
                if (expression.operands.empty())
                {
                    return "{}";
                }
                if (expression.operands.size() != arrayCount)
                {
                    addDiagnostic(expression.sourceLocation, "array constructor operand count does not match the fixed array size.");
                    return "{}";
                }
                std::vector<std::string> elements;
                elements.reserve(expression.operands.size());
                for (const UGLIR::Expression &operand : expression.operands)
                {
                    elements.push_back(emitExpression(operand));
                }
                return "{" + joinCommaSeparated(elements) + "}";
            }

            /** Emits a Metal vertex return after validating that the output record declares a [[Position]] field. */
            void emitVertexEntryReturnStatement(std::ostringstream &stream, const UGLIR::Statement &statement, int indentLevel)
            {
                if (mCurrentFunction == nullptr || statement.expressions.empty())
                {
                    addDiagnostic(statement.sourceLocation, "vertex return emission requires a current function and return expression.");
                    return;
                }
                const UGLIR::Type *returnType = findType(mCurrentFunction->returnType);
                if (returnType == nullptr || returnType->kind != UGLIR::TypeKind::Struct)
                {
                    addDiagnostic(statement.sourceLocation, "MSL vertex entry \"" + mCurrentFunction->name + "\" must return a record type with a [[Position]] field.");
                }
                else
                {
                    const bool hasPosition = std::any_of(returnType->fields.begin(), returnType->fields.end(), [](const UGLIR::TypeField &field) {
                        return field.semanticKind == UGLIR::BuiltinSemanticKind::Position;
                    });
                    if (!hasPosition)
                    {
                        addDiagnostic(statement.sourceLocation, "MSL vertex output record \"" + mCurrentFunction->returnType + "\" is missing required [[Position]] field.");
                    }
                }
                stream << makeIndent(indentLevel) << "return " << emitExpression(statement.expressions.front()) << ";\n";
            }

            /** Emits a UGLIR if statement with optional else branch. */
            void emitIfStatement(std::ostringstream &stream, const UGLIR::Statement &statement, int indentLevel)
            {
                if (statement.expressions.empty())
                {
                    addDiagnostic(statement.sourceLocation, "if statement is missing its condition.");
                    return;
                }

                stream << makeIndent(indentLevel) << "if (" << emitExpression(statement.expressions.front()) << ")\n";
                emitStatementListAsBlock(stream, statement.children, indentLevel);
                if (!statement.elseChildren.empty())
                {
                    stream << makeIndent(indentLevel) << "else\n";
                    emitStatementListAsBlock(stream, statement.elseChildren, indentLevel);
                }
            }

            /** Emits a UGLIR for loop using explicit init/condition/increment metadata. */
            void emitForStatement(std::ostringstream &stream, const UGLIR::Statement &statement, int indentLevel)
            {
                LocalScopeGuard forScope(mLocalNameScopes);
                const UGLIR::DecodedForStatement decoded = UGLIR::decodeForStatement(statement);

                const bool inlineSingleInit = decoded.initCount == 1u &&
                    (statement.children.front().kind == UGLIR::StatementKind::VariableDeclaration ||
                     (statement.children.front().kind == UGLIR::StatementKind::Expression &&
                      !statement.children.front().expressions.empty()));
                const bool needsInitScope = decoded.initCount > 0u && !inlineSingleInit;
                if (needsInitScope)
                {
                    stream << makeIndent(indentLevel) << "{\n";
                    ++indentLevel;
                    for (size_t i = 0u; i < decoded.initCount; ++i)
                    {
                        emitStatement(stream, statement.children[i], indentLevel);
                    }
                }

                std::string init;
                if (inlineSingleInit)
                {
                    const auto &initStmt = statement.children.front();
                    init = initStmt.kind == UGLIR::StatementKind::VariableDeclaration
                               ? emitVariableDeclaration(initStmt)
                               : emitExpression(initStmt.expressions.front());
                }

                const std::string condition = decoded.condition != nullptr ? emitExpression(*decoded.condition) : std::string();
                const std::string increment = decoded.increment != nullptr ? emitExpression(*decoded.increment) : std::string();

                stream << makeIndent(indentLevel) << "for (" << init << "; " << condition << "; " << increment << ")\n";
                stream << makeIndent(indentLevel) << "{\n";
                {
                    LocalScopeGuard bodyScope(mLocalNameScopes);
                    for (size_t index = decoded.initCount; index < statement.children.size(); ++index)
                    {
                        emitStatement(stream, statement.children[index], indentLevel + 1);
                    }
                }
                stream << makeIndent(indentLevel) << "}\n";
                if (needsInitScope)
                {
                    --indentLevel;
                    stream << makeIndent(indentLevel) << "}\n";
                }
            }

            /** Emits a UGLIR while loop. */
            void emitWhileStatement(std::ostringstream &stream, const UGLIR::Statement &statement, int indentLevel)
            {
                if (statement.expressions.empty())
                {
                    addDiagnostic(statement.sourceLocation, "while statement is missing its condition.");
                    return;
                }

                stream << makeIndent(indentLevel) << "while (" << emitExpression(statement.expressions.front()) << ")\n";
                emitStatementListAsBlock(stream, statement.children, indentLevel);
            }

            /** Emits a UGLIR do-while loop. */
            void emitDoStatement(std::ostringstream &stream, const UGLIR::Statement &statement, int indentLevel)
            {
                if (statement.expressions.empty())
                {
                    addDiagnostic(statement.sourceLocation, "do statement is missing its condition.");
                    return;
                }

                stream << makeIndent(indentLevel) << "do\n";
                emitStatementListAsBlock(stream, statement.children, indentLevel);
                stream << makeIndent(indentLevel) << "while (" << emitExpression(statement.expressions.front()) << ");\n";
            }

            /** Emits a UGLIR switch statement with explicit case/default arms. */
            void emitSwitchStatement(std::ostringstream &stream, const UGLIR::Statement &statement, int indentLevel)
            {
                if (statement.expressions.empty())
                {
                    addDiagnostic(statement.sourceLocation, "switch statement is missing its selector.");
                    return;
                }

                stream << makeIndent(indentLevel) << "switch (" << emitExpression(statement.expressions.front()) << ")\n";
                stream << makeIndent(indentLevel) << "{\n";
                {
                    LocalScopeGuard switchScope(mLocalNameScopes);
                    for (const UGLIR::SwitchCase &switchCase : statement.switchCases)
                    {
                        if (switchCase.isDefault)
                        {
                            stream << makeIndent(indentLevel + 1) << "default:\n";
                        }
                        for (const UGLIR::Expression &label : switchCase.labels)
                        {
                            stream << makeIndent(indentLevel + 1) << "case " << emitExpression(label) << ":\n";
                        }
                        for (const UGLIR::Statement &child : switchCase.body)
                        {
                            emitStatement(stream, child, indentLevel + 2);
                        }
                    }
                }
                stream << makeIndent(indentLevel) << "}\n";
            }

            /** Emits the current method receiver expression using the lowered helper ABI parameter. */
            std::string emitThisRefExpression(const UGLIR::SourceLocation &location)
            {
                if (mCurrentFunction != nullptr)
                {
                    for (const UGLIR::FunctionParameter &parameter : mCurrentFunction->parameters)
                    {
                        if (parameter.name == "this")
                        {
                            return sanitizeMSLIdentifier(parameter.name);
                        }
                    }
                }
                addDiagnostic(location, "`this` expression is only valid inside lowered non-static method helpers.");
                return {};
            }

            /** Emits one UGLIR expression as a Metal expression fragment. */
            std::string emitExpression(const UGLIR::Expression &expression)
            {
                switch (expression.kind)
                {
                case UGLIR::ExpressionKind::Literal:
                    return emitLiteralExpression(expression);
                case UGLIR::ExpressionKind::ThisRef:
                    return emitThisRefExpression(expression.sourceLocation);
                case UGLIR::ExpressionKind::DeclRef:
                    if (isShadowedByLocalOrParameter(expression.name))
                    {
                        return sanitizeMSLIdentifier(expression.name);
                    }
                    if (const MSLResourceParameter *resource = findResourceParameterForExpression(expression))
                    {
                        return resourceAccessExpression(*resource);
                    }
                    if (mModule.reflection.arguments.enabled)
                    {
                        for (const auto &parameter : mModule.reflection.arguments.parameters)
                        {
                            if (parameter.name == expression.name)
                            {
                                return "__ugl_read_" + sanitizeMSLIdentifier(parameter.name) + "(__ugl_args)";
                            }
                        }
                    }
                    return sanitizeMSLIdentifier(expression.name);
                case UGLIR::ExpressionKind::MemberRef:
                    return emitMemberRefExpression(expression);
                case UGLIR::ExpressionKind::Subscript:
                    return emitSubscriptExpression(expression);
                case UGLIR::ExpressionKind::Call:
                    return emitCallExpression(expression);
                case UGLIR::ExpressionKind::Construct:
                    return emitConstructExpression(expression);
                case UGLIR::ExpressionKind::Cast:
                    return emitCastExpression(expression);
                case UGLIR::ExpressionKind::Binary:
                    return emitBinaryExpression(expression);
                case UGLIR::ExpressionKind::Unary:
                    return emitUnaryExpression(expression);
                case UGLIR::ExpressionKind::Conditional:
                    return emitConditionalExpression(expression);
                case UGLIR::ExpressionKind::Store:
                    return emitStoreExpression(expression);
                }
                addDiagnostic(expression.sourceLocation, "unsupported UGLIR expression kind in Phase 4 MSL emission.");
                return {};
            }

            /** Emits a typed literal with Metal suffixes where UGLIR carries enough information. */
            std::string emitLiteralExpression(const UGLIR::Expression &expression)
            {
                if (isScalarValueType(expression.type, UGLIR::ScalarKind::Half))
                {
                    UGLIR::Expression floatLiteral = expression;
                    floatLiteral.type = "f32";
                    return "half(" + emitLiteralExpression(floatLiteral) + ")";
                }
                if (isScalarValueType(expression.type, UGLIR::ScalarKind::Bool))
                {
                    return expression.value == "0" ? "false" : expression.value == "1" ? "true" : expression.value;
                }
                if (isScalarValueType(expression.type, UGLIR::ScalarKind::UInt))
                {
                    if (!expression.value.empty() && expression.value.back() != 'u' && expression.value.back() != 'U')
                    {
                        return expression.value + "u";
                    }
                }
                if (isScalarValueType(expression.type, UGLIR::ScalarKind::Float))
                {
                    if (expression.value.find('.') == std::string::npos && expression.value.find('e') == std::string::npos && expression.value.find('E') == std::string::npos)
                    {
                        return expression.value + ".0f";
                    }
                }
                return expression.value;
            }

            /** Emits a member reference, collapsing reflected resource member paths into resource parameter names. */
            std::string emitMemberRefExpression(const UGLIR::Expression &expression)
            {
                if (std::string component = emitStorageVectorComponent(expression); !component.empty())
                {
                    return component;
                }
                if (const MSLResourceParameter *resource = findResourceParameterForExpression(expression))
                {
                    return resourceAccessExpression(*resource);
                }
                if (expression.operands.empty())
                {
                    return sanitizeMSLIdentifier(expression.name);
                }

                const MSLResourceParameter *baseResource = findResourceParameterForExpression(expression.operands.front());
                const std::string base = emitExpression(expression.operands.front());
                if (expression.name.empty())
                {
                    return base;
                }
                const auto *baseType = findType(expression.operands.front().type);
                if ((baseResource != nullptr && baseResource->kind == UGLIR::ResourceKind::UniformBuffer) ||
                    (baseType != nullptr && baseType->kind == UGLIR::TypeKind::Buffer && baseType->resourceKind == UGLIR::ResourceKind::UniformBuffer))
                {
                    return base + "->" + sanitizeMSLIdentifier(expression.name);
                }
                return base + "." + sanitizeMSLIdentifier(expression.name);
            }

            /** Emits a dynamic subscript over an inline array construct as a nested conditional expression. */
            std::string emitInlineArrayConstructSubscript(const UGLIR::Expression &arrayExpression,
                                                          const UGLIR::Expression &indexExpression)
            {
                const UGLIR::Type *arrayType = findType(arrayExpression.type);
                if (arrayType == nullptr || arrayType->kind != UGLIR::TypeKind::Array || arrayExpression.operands.empty())
                {
                    return {};
                }

                const std::string indexText = emitExpression(indexExpression);
                if (indexExpression.kind == UGLIR::ExpressionKind::Literal)
                {
                    char *endPointer = nullptr;
                    const unsigned long literalIndex = std::strtoul(indexExpression.value.c_str(), &endPointer, 10);
                    if (endPointer != indexExpression.value.c_str() && literalIndex < arrayExpression.operands.size())
                    {
                        return emitExpression(arrayExpression.operands[literalIndex]);
                    }
                }

                std::string elements;
                for (size_t i = 0u; i < arrayExpression.operands.size(); ++i)
                {
                    if (i > 0u)
                    {
                        elements += ", ";
                    }
                    elements += emitExpression(arrayExpression.operands[i]);
                }
                const std::string elemTypeName = emitTypeName(arrayType->elementType, arrayExpression.sourceLocation);
                return "(array<" + elemTypeName + ", " + std::to_string(arrayExpression.operands.size()) + ">{" + elements + "}[" + indexText + "])";
            }

            /** Emits an array or resource subscript expression. */
            std::string emitSubscriptExpression(const UGLIR::Expression &expression)
            {
                if (expression.operands.size() < 2)
                {
                    addDiagnostic(expression.sourceLocation, "subscript expression is missing its base or index operand.");
                    return {};
                }
                if (std::string component = emitStorageVectorComponent(expression); !component.empty())
                {
                    return component;
                }
                if (expression.operands[0].kind == UGLIR::ExpressionKind::Construct)
                {
                    if (std::string inlineArraySubscript = emitInlineArrayConstructSubscript(expression.operands[0], expression.operands[1]);
                        !inlineArraySubscript.empty())
                    {
                        return inlineArraySubscript;
                    }
                }
                if (const MSLResourceParameter *baseResource = findResourceParameterForExpression(expression.operands[0]))
                {
                    if (isTextureResourceKind(baseResource->kind) && baseResource->resourceRole == UGLIR::ResourceRole::TextureValue)
                    {
                        return resourceAccessExpression(*baseResource) + "[" + emitExpression(expression.operands[1]) + "].texture";
                    }
                }
                const std::string index = emitExpression(expression.operands[1]);
                return emitExpression(expression.operands[0]) + "[" + index + "]";
            }

            /** Emits one helper-call argument while preserving Metal address-space rules for resource-backed reference values. */
            std::string emitHelperCallArgument(const UGLIR::FunctionParameter *parameter,
                                               const UGLIR::Expression &operand)
            {
                if (parameter != nullptr && parameter->isReference)
                {
                    if (const MSLResourceParameter *resource = findUniformThreadReferenceResource(operand))
                    {
                        if (!parameter->isConstReference)
                        {
                            addDiagnostic(operand.sourceLocation, "UniformBuffer resource \"" + resource->uglirName + "\" cannot bind to a mutable helper reference.");
                            return emitExpression(operand);
                        }
                        return uniformThreadCopyName(*resource);
                    }
                }
                return emitExpression(operand);
            }

            /** Returns the non-resource-alias helper parameter corresponding to one emitted call argument. */
            const UGLIR::FunctionParameter *nextEmittedHelperParameter(const UGLIR::Function &callee,
                                                                       size_t &parameterIndex) const
            {
                while (parameterIndex < callee.parameters.size() &&
                       isResourceAliasType(callee.parameters[parameterIndex].type))
                {
                    ++parameterIndex;
                }
                if (parameterIndex >= callee.parameters.size())
                {
                    return nullptr;
                }
                return &callee.parameters[parameterIndex++];
            }

            /** Emits a direct helper call expression. */
            std::string emitCallExpression(const UGLIR::Expression &expression)
            {
                if (!expression.operands.empty())
                {
                    const MSLResourceParameter *resource = findResourceParameterForExpression(expression.operands.front());
                    const UGLC::CodeGen::TextureMemberCallKind methodKind = textureMemberCallKindForExpression(expression);
                    if (resource != nullptr)
                    {
                        if (isTextureResourceKind(resource->kind) && methodKind != UGLC::CodeGen::TextureMemberCallKind::Unknown)
                        {
                            return emitTextureMemberCallExpression(expression, resourceAccessExpression(*resource), *resource, methodKind);
                        }
                    }
                    if (methodKind != UGLC::CodeGen::TextureMemberCallKind::Unknown &&
                        isTextureValueExpression(expression.operands.front()))
                    {
                        if (const UGLIR::Type *textureType = findType(expression.operands.front().type))
                        {
                            MSLResourceParameter valueResource;
                            valueResource.kind = textureType->resourceKind;
                            valueResource.textureDimension = textureType->textureDimension;
                            valueResource.textureFormat = textureType->textureFormat;
                            valueResource.elementType = textureType->elementType;
                            return emitTextureMemberCallExpression(expression, emitExpression(expression.operands.front()), valueResource, methodKind);
                        }
                        addDiagnostic(expression.sourceLocation, "texture value intrinsic is missing its resource type.");
                        return {};
                    }
                    if (expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::UniformBufferRead)
                    {
                        if (resource != nullptr && resource->kind == UGLIR::ResourceKind::UniformBuffer)
                        {
                            return "(*" + resourceAccessExpression(*resource) + ")";
                        }
                        const auto *bufferType = findType(expression.operands.front().type);
                        if (bufferType != nullptr && bufferType->kind == UGLIR::TypeKind::Buffer && bufferType->resourceKind == UGLIR::ResourceKind::UniformBuffer)
                        {
                            return "(*" + emitExpression(expression.operands.front()) + ")";
                        }
                        return emitExpression(expression.operands.front());
                    }
                    if (expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::InputAttachmentRead)
                    {
                        return emitInputAttachmentReadExpression(expression.operands.front());
                    }
                }

                if (std::string mappedCall = emitMappedIntrinsicOrOperatorCall(expression); !mappedCall.empty())
                {
                    return mappedCall;
                }

                std::string result = sanitizeMSLIdentifier(expression.name) + "(";
                std::vector<std::string> arguments;
                const UGLIR::Function *calleeFunction = nullptr;
                const auto calleeIter = mFunctionsByName.find(expression.name);
                if (calleeIter != mFunctionsByName.end())
                {
                    calleeFunction = calleeIter->second;
                }
                if (calleeFunction != nullptr && mModule.reflection.arguments.enabled)
                {
                    arguments.push_back("__ugl_args");
                }
                size_t parameterIndex = 0;
                for (const UGLIR::Expression &operand : expression.operands)
                {
                    if (isResourceAliasType(operand.type))
                    {
                        continue;
                    }
                    const UGLIR::FunctionParameter *parameter = calleeFunction == nullptr
                                                                    ? nullptr
                                                                    : nextEmittedHelperParameter(*calleeFunction, parameterIndex);
                    arguments.push_back(emitHelperCallArgument(parameter, operand));
                }
                if (calleeFunction != nullptr && !calleeFunction->isEntryPoint)
                {
                    const auto usageIter = mFunctionResourceUsage.find(calleeFunction);
                    for (size_t resourceIndex = 0; usageIter != mFunctionResourceUsage.end() && resourceIndex < mModule.reflection.resources.size(); ++resourceIndex)
                    {
                        if (!usageIter->second.requiredResources[resourceIndex])
                        {
                            continue;
                        }
                        const UGLIR::ResourceBinding &resource = mModule.reflection.resources[resourceIndex];
                        const auto iter = mResourcesByUGLIRName.find(resource.name);
                        if (iter != mResourcesByUGLIRName.end() && !iter->second.metalName.empty())
                        {
                            arguments.push_back(resourceAccessExpression(iter->second));
                        }
                    }
                    if (mFunctionUsesWaveHiddenParams.contains(calleeFunction))
                    {
                        arguments.push_back(mHiddenWaveLaneIndexName);
                        arguments.push_back(mHiddenWaveLaneCountName);
                    }
                }
                return result + joinCommaSeparated(arguments) + ")";
            }

            /** Emits the already materialized local value for a pixel-local input attachment read. */
            std::string emitInputAttachmentReadExpression(const UGLIR::Expression &operand)
            {
                if (operand.kind == UGLIR::ExpressionKind::DeclRef && operand.name.find('.') != std::string::npos)
                {
                    std::string result;
                    size_t segmentBegin = 0;
                    while (segmentBegin <= operand.name.size())
                    {
                        const size_t segmentEnd = operand.name.find('.', segmentBegin);
                        const std::string segment = segmentEnd == std::string::npos
                                                        ? operand.name.substr(segmentBegin)
                                                        : operand.name.substr(segmentBegin, segmentEnd - segmentBegin);
                        if (!result.empty())
                        {
                            result += ".";
                        }
                        result += sanitizeMSLIdentifier(segment);
                        if (segmentEnd == std::string::npos)
                        {
                            break;
                        }
                        segmentBegin = segmentEnd + 1;
                    }
                    return result;
                }
                return emitExpression(operand);
            }

            /** Returns the expression used to access one resource in the active function emission context. */
            std::string resourceAccessExpression(const MSLResourceParameter &resource) const
            {
                return (mEmittingEntryBody || resource.metalName.empty()) ? resource.entryExpression : resource.metalName;
            }

            /** Finds the first reflected resource with one ordinary ABI role. */
            const MSLResourceParameter *findFirstResourceByRole(UGLIR::ResourceRole role) const
            {
                for (const auto &[unusedName, resource] : mResourcesByUGLIRName)
                {
                    (void)unusedName;
                    if (resource.resourceRole == role)
                    {
                        return &resource;
                    }
                }
                return nullptr;
            }

            /** Emits a UGL intrinsic or overloaded operator call as native Metal syntax when possible. */
            std::string emitMappedIntrinsicOrOperatorCall(const UGLIR::Expression &expression)
            {
                if (expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::None && mFunctionsByName.contains(expression.name))
                {
                    return {};
                }
                std::vector<std::string> arguments;
                for (const UGLIR::Expression &operand : expression.operands)
                {
                    if (!isResourceAliasType(operand.type))
                    {
                        arguments.push_back(emitExpression(operand));
                    }
                }

                if (expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::BitcastAsFloat ||
                    expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::BitcastAsUInt ||
                    expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::BitcastAsInt)
                {
                    return emitBitcastIntrinsicCall(expression);
                }
                if (std::string waveCall = emitWaveIntrinsicCall(expression); !waveCall.empty())
                {
                    return waveCall;
                }

                const std::string intrinsicName = mapMetalIntrinsicName(expression.intrinsicCallKind);
                if (intrinsicName.empty())
                {
                    return {};
                }
                if (isAtomicIntrinsicCall(expression.intrinsicCallKind) && !expression.operands.empty() && !arguments.empty())
                {
                    arguments.front() = emitAtomicTargetArgument(expression.operands.front(),
                                                                expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::AtomicLoad);
                }
                if (intrinsicName == "min" || intrinsicName == "max" || intrinsicName == "clamp" || intrinsicName == "smoothstep")
                {
                    return emitTypeAdaptedIntrinsicCall(expression, intrinsicName);
                }
                if (intrinsicName == "saturate" && arguments.size() == 1)
                {
                    return "saturate(" + arguments.front() + ")";
                }
                return intrinsicName + "(" + joinCommaSeparated(arguments) + ")";
            }

            /** Emits a Metal bitcast intrinsic for UGL asfloat/asuint/asint calls. */
            std::string emitBitcastIntrinsicCall(const UGLIR::Expression &expression)
            {
                if (expression.operands.size() != 1)
                {
                    addDiagnostic(expression.sourceLocation, "bitcast intrinsic \"" + expression.name + "\" requires exactly one operand.");
                    return {};
                }
                const std::string targetType = emitTypeName(expression.type, expression.sourceLocation);
                return "as_type<" + targetType + ">(" + emitExpression(expression.operands.front()) + ")";
            }

            /** Emits a Metal wave intrinsic or injected wave-lane builtin access. */
            std::string emitWaveIntrinsicCall(const UGLIR::Expression &expression)
            {
                if (expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::WaveGetLaneIndex)
                {
                    return mHiddenWaveLaneIndexName;
                }
                if (expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::WaveGetLaneCount)
                {
                    return mHiddenWaveLaneCountName;
                }
                if (expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::WaveActiveBallot)
                {
                    if (expression.operands.size() != 1)
                    {
                        addDiagnostic(expression.sourceLocation, "WaveActiveBallot requires exactly one predicate operand.");
                        return {};
                    }
                    return "UGLC_WaveActiveBallot(" + emitExpression(expression.operands.front()) + ", " + mHiddenWaveLaneCountName + ")";
                }
                if (expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::WaveMatch)
                {
                    if (expression.operands.size() != 1)
                    {
                        addDiagnostic(expression.sourceLocation, "WaveMatch requires exactly one value operand.");
                        return {};
                    }
                    return "UGLC_WaveMatch(" + emitExpression(expression.operands.front()) + ", " + mHiddenWaveLaneIndexName + ", " + mHiddenWaveLaneCountName + ")";
                }
                return {};
            }

            /** Emits a Metal math intrinsic after converting every operand to the UGLIR result type. */
            std::string emitTypeAdaptedIntrinsicCall(const UGLIR::Expression &expression, const std::string &intrinsicName)
            {
                const std::string resultType = canonicalMetalValueTypeName(expression.type);
                const std::string resultTypeName = resultType.empty() ? std::string() : emitTypeName(expression.type, expression.sourceLocation);
                std::vector<std::string> args;
                for (const UGLIR::Expression &operand : expression.operands)
                {
                    if (!isResourceAliasType(operand.type))
                    {
                        args.push_back(emitOperandValueConvertedToType(operand, resultType, resultTypeName));
                    }
                }
                return intrinsicName + "(" + joinCommaSeparated(args) + ")";
            }

            /** Emits a Metal value expression converted to the requested canonical type when needed. */
            std::string emitValueConvertedToType(const std::string &expressionText,
                                                 const std::string &sourceCanonicalType,
                                                 const std::string &targetCanonicalType,
                                                 const std::string &targetTypeName) const
            {
                if (targetCanonicalType.empty() || targetTypeName.empty() ||
                    sourceCanonicalType.empty() || sourceCanonicalType == targetCanonicalType)
                {
                    return expressionText;
                }
                const auto srcDesc = describeValueType(sourceCanonicalType);
                const auto dstDesc = describeValueType(targetCanonicalType);
                if (srcDesc.has_value() && dstDesc.has_value() &&
                    srcDesc->matrixColumns == 0u && dstDesc->matrixColumns == 0u &&
                    srcDesc->vectorWidth > dstDesc->vectorWidth && dstDesc->vectorWidth >= 1u)
                {
                    static constexpr const char *kSwizzles[4] = {"", ".x", ".xy", ".xyz"};
                    const bool needsParens = expressionText.find(' ') != std::string::npos ||
                                             expressionText.find('?') != std::string::npos;
                    const std::string narrowed = (needsParens ? "(" + expressionText + ")" : expressionText) + kSwizzles[dstDesc->vectorWidth];
                    if (srcDesc->scalarKind == dstDesc->scalarKind)
                    {
                        return narrowed;
                    }
                    return targetTypeName + "(" + narrowed + ")";
                }
                return targetTypeName + "(" + expressionText + ")";
            }

            /** Emits an operand expression converted to the requested canonical Metal type when needed. */
            std::string emitOperandValueConvertedToType(const UGLIR::Expression &expression,
                                                        const std::string &targetCanonicalType,
                                                        const std::string &targetTypeName)
            {
                return emitValueConvertedToType(emitExpression(expression),
                                                canonicalMetalValueTypeName(expression.type),
                                                targetCanonicalType,
                                                targetTypeName);
            }

            /** Emits one normalized construct component from a UGLIR component mapping. */
            std::string emitConstructComponentExpression(const UGLIR::Expression &expression,
                                                         const UGLIR::ConstructComponent &component)
            {
                if (component.operandIndex >= expression.operands.size())
                {
                    addDiagnostic(expression.sourceLocation, "construct component references a missing operand.");
                    return {};
                }
                std::string componentText = emitExpression(expression.operands[component.operandIndex]);
                if (component.sourceIsVector)
                {
                    componentText += "." + metalVectorComponentName(component.sourceComponentIndex);
                }
                const std::string sourceScalarTypeName = UGLIR::scalarTypeName(component.sourceScalarKind);
                const std::string targetScalarTypeName = UGLIR::scalarTypeName(component.targetScalarKind);
                return emitValueConvertedToType(componentText,
                                                sourceScalarTypeName,
                                                targetScalarTypeName,
                                                targetScalarTypeName);
            }

            /** Converts storage writes to the texture's scalar type before calling Metal's typed write overload. */
            std::string emitTextureWriteValue(const UGLIR::Expression &expression, size_t index,
                                              const std::string &textureVectorType)
            {
                if (index >= expression.operands.size())
                {
                    addDiagnostic(expression.sourceLocation, "texture write is missing its value operand.");
                    return {};
                }
                const auto &value = expression.operands[index];
                const std::string sourceType = canonicalMetalValueTypeName(value.type);
                // Metal accepts matching scalar values by splatting them to all four channels.
                if (sourceType + "4" == textureVectorType)
                {
                    return emitExpression(value);
                }
                const auto srcDesc = describeValueType(sourceType);
                const auto dstDesc = describeValueType(textureVectorType);
                if (srcDesc.has_value() && dstDesc.has_value() && dstDesc->vectorWidth == 4u &&
                    srcDesc->vectorWidth >= 2u && srcDesc->vectorWidth <= 3u)
                {
                    const std::string targetScalar = UGLIR::scalarTypeName(dstDesc->scalarKind);
                    const std::string convertedPrefix = emitValueConvertedToType(
                        emitExpression(value),
                        sourceType,
                        targetScalar + std::to_string(srcDesc->vectorWidth),
                        targetScalar + std::to_string(srcDesc->vectorWidth));
                    const std::string pad = srcDesc->vectorWidth == 2u ? ", 0, 0" : ", 0";
                    return textureVectorType + "(" + convertedPrefix + pad + ")";
                }
                return emitOperandValueConvertedToType(value, textureVectorType, textureVectorType);
            }

            /** Emits a Metal texture or storage-texture method call for both reflected bindings and first-class texture values. */
            std::string emitTextureMemberCallExpression(const UGLIR::Expression &expression,
                                                        const std::string &resourceExpression,
                                                        const MSLResourceParameter &resource,
                                                        UGLC::CodeGen::TextureMemberCallKind methodKind)
            {
                const bool isArray = resource.textureDimension == UGLIR::TextureDimension::Texture2DArray;
                const bool is3D = resource.textureDimension == UGLIR::TextureDimension::Texture3D;
                const size_t extraIdx = isArray ? 4u : 3u;
                const std::string samplePrefix = emitCallOperand(expression, 1) + ", " + emitCallOperand(expression, 2) + (isArray ? ", " + emitCallOperand(expression, 3) : "");
                switch (methodKind)
                {
                case UGLC::CodeGen::TextureMemberCallKind::Sample:
                    return castTextureReadIfNeeded(expression, resource, resourceExpression + ".sample(" + samplePrefix + ")");
                case UGLC::CodeGen::TextureMemberCallKind::SampleLevel:
                    return castTextureReadIfNeeded(expression, resource, resourceExpression + ".sample(" + samplePrefix + ", level(" + emitCallOperand(expression, extraIdx) + "))");
                case UGLC::CodeGen::TextureMemberCallKind::SampleGrad:
                    return castTextureReadIfNeeded(expression, resource, resourceExpression + ".sample(" + samplePrefix + ", " + (is3D && !isArray ? "gradient3d(" : "gradient2d(") +
                           emitCallOperand(expression, extraIdx) + ", " + emitCallOperand(expression, extraIdx + 1u) + "))");
                case UGLC::CodeGen::TextureMemberCallKind::Read:
                {
                    std::string args = std::string(is3D ? "uint3(" : "uint2(") + emitCallOperand(expression, 1) + ")";
                    if (isArray)
                    {
                        args += ", " + emitOptionalCallOperand(expression, 2, "0") + ", " + emitOptionalCallOperand(expression, 3, "0");
                    }
                    else if (!is3D || resource.kind != UGLIR::ResourceKind::StorageTexture)
                    {
                        args += ", " + emitOptionalCallOperand(expression, 2, "0");
                    }
                    return castTextureReadIfNeeded(expression, resource, resourceExpression + ".read(" + args + ")");
                }
                case UGLC::CodeGen::TextureMemberCallKind::Write:
                {
                    if (isArray && expression.operands.size() <= 3u)
                    {
                        addDiagnostic(expression.sourceLocation, "Texture2DArray::write requires coordinate, layer, and value operands.");
                        return resourceExpression;
                    }
                    const std::string coordTarget = is3D ? "uint3" : "uint2";
                    const std::string rawCoord = emitCallOperand(expression, 1);
                    const std::string coordType = expression.operands.size() > 1u ? canonicalMetalValueTypeName(expression.operands[1].type) : std::string();
                    const std::string coordExpr = coordType == coordTarget ? rawCoord : coordTarget + "(" + rawCoord + ")";
                    return resourceExpression + ".write(" + emitTextureWriteValue(expression, isArray ? 3u : 2u, metalTextureReadVectorType(resource)) +
                           ", " + coordExpr + (isArray ? ", " + emitCallOperand(expression, 2) : "") + ")";
                }
                case UGLC::CodeGen::TextureMemberCallKind::Gather:
                case UGLC::CodeGen::TextureMemberCallKind::GatherRed:
                case UGLC::CodeGen::TextureMemberCallKind::GatherGreen:
                case UGLC::CodeGen::TextureMemberCallKind::GatherBlue:
                case UGLC::CodeGen::TextureMemberCallKind::GatherAlpha:
                    return resourceExpression + ".gather(" + samplePrefix + ", " + emitOptionalCallOperand(expression, extraIdx, "int2(0)") +
                           ", " + std::string(UGLC::CodeGen::getMSLGatherComponent(methodKind)) + ")";
                case UGLC::CodeGen::TextureMemberCallKind::GetDimensions:
                    if (isArray || is3D)
                    {
                        return "uint3(" + resourceExpression + ".get_width(), " + resourceExpression + ".get_height(), " +
                               resourceExpression + (isArray ? ".get_array_size())" : ".get_depth())");
                    }
                    return "uint2(" + resourceExpression + ".get_width(), " + resourceExpression + ".get_height())";
                default:
                    addDiagnostic(expression.sourceLocation, "unsupported texture member call \"" + expression.name + "\" for Metal emission.");
                    return resourceExpression;
                }
            }

            /** Returns true when an expression carries a Metal texture object value instead of a reflected resource access. */
            bool isTextureValueExpression(const UGLIR::Expression &expression) const
            {
                const UGLIR::Type *type = findType(expression.type);
                return type != nullptr && type->kind == UGLIR::TypeKind::Texture;
            }

            /** Casts a Metal texture read expression when the DSL result type is narrower than the Metal texture scalar. */
            std::string castTextureReadIfNeeded(const UGLIR::Expression &expression,
                                                const MSLResourceParameter &resource,
                                                const std::string &readExpression)
            {
                const std::string expectedType = canonicalMetalValueTypeName(expression.type);
                if (expectedType.empty() || expectedType == metalTextureReadVectorType(resource))
                {
                    return readExpression;
                }
                return emitValueConvertedToType(readExpression,
                                                metalTextureReadVectorType(resource),
                                                expectedType,
                                                emitTypeName(expression.type, expression.sourceLocation));
            }

            /** Emits one operand from a call expression or returns an empty string when it is absent. */
            std::string emitCallOperand(const UGLIR::Expression &expression, size_t index)
            {
                return index < expression.operands.size() ? emitExpression(expression.operands[index]) : std::string();
            }

            /** Emits one optional call operand or a legacy-compatible default value when it is absent. */
            std::string emitOptionalCallOperand(const UGLIR::Expression &expression, size_t index, const std::string &defaultValue)
            {
                return index < expression.operands.size() ? emitExpression(expression.operands[index]) : defaultValue;
            }

            /** Returns the generated arithmetic function that preserves a half result boundary. */
            std::string halfArithmeticFunctionName(const std::string &op) const
            {
                if (op == "+")
                {
                    return "__uglc_half_add";
                }
                if (op == "-")
                {
                    return "__uglc_half_subtract";
                }
                if (op == "*")
                {
                    return "__uglc_half_multiply";
                }
                if (op == "/")
                {
                    return "__uglc_half_divide";
                }
                return {};
            }

            /** Emits inline half arithmetic with contraction and reassociation disabled only inside these operations. */
            void emitHalfArithmeticFunctions(std::ostringstream &stream)
            {
                for (const char *op : {"+", "-", "*", "/"})
                {
                    stream << "/** Evaluates float arithmetic and rounds its result to the requested half type. */\n"
                           << "template<typename HalfType, typename FloatType> HalfType " << halfArithmeticFunctionName(op)
                           << "(FloatType lhs, FloatType rhs) {\n"
                           << "#pragma clang fp contract(off)\n#pragma clang fp reassociate(off)\n"
                           << "    return HalfType(lhs " << op << " rhs);\n}\n";
                }
            }

            /** Emits arithmetic at a half conversion boundary without changing unrelated float expressions. */
            std::string emitRoundedHalfBinary(const UGLIR::Expression &conversion, const UGLIR::Expression &operand)
            {
                const auto target = describeValueType(conversion.type);
                if (!target.has_value() || target->scalarKind != UGLIR::ScalarKind::Half || target->matrixColumns != 0u ||
                    operand.kind != UGLIR::ExpressionKind::Binary || operand.operands.size() != 2u)
                {
                    return {};
                }
                const auto source = describeValueType(operand.type);
                if (!source.has_value() || source->scalarKind != UGLIR::ScalarKind::Float || source->matrixColumns != 0u ||
                    (source->vectorWidth > 1u && source->vectorWidth != target->vectorWidth))
                {
                    return {};
                }
                const std::string functionName = halfArithmeticFunctionName(operand.operatorName);
                if (functionName.empty())
                {
                    return {};
                }
                const std::string floatType = target->vectorWidth <= 1u ? "float" : "float" + std::to_string(target->vectorWidth);
                return functionName + "<" + canonicalMetalValueTypeName(conversion.type) + ">(" +
                       emitOperandValueConvertedToType(operand.operands[0], floatType, floatType) + ", " +
                       emitOperandValueConvertedToType(operand.operands[1], floatType, floatType) + ")";
            }

            /** Emits an explicit value conversion while preserving required DSL numeric casts. */
            std::string emitCastExpression(const UGLIR::Expression &expression)
            {
                if (expression.operands.empty())
                {
                    addDiagnostic(expression.sourceLocation, "cast expression is missing its operand.");
                    return {};
                }
                const UGLIR::Expression &operand = expression.operands.front();
                if (const std::string arithmetic = emitRoundedHalfBinary(expression, operand); !arithmetic.empty())
                {
                    return arithmetic;
                }
                const std::string operandExpression = emitExpression(operand);
                if (isVoidType(expression.type))
                {
                    return "((void)" + operandExpression + ")";
                }
                const std::string targetType = canonicalMetalValueTypeName(expression.type);
                const std::string sourceType = canonicalMetalValueTypeName(operand.type);
                return emitValueConvertedToType(operandExpression,
                                                sourceType,
                                                targetType,
                                                emitTypeName(expression.type, expression.sourceLocation));
            }

            /** Emits a constructor-style expression for supported scalar and vector types. */
            std::string emitConstructExpression(const UGLIR::Expression &expression)
            {
                if (expression.operands.size() == 1u)
                {
                    if (const std::string arithmetic = emitRoundedHalfBinary(expression, expression.operands.front()); !arithmetic.empty())
                    {
                        return arithmetic;
                    }
                }
                const UGLIR::Type *constructType = findType(expression.type);
                if (constructType != nullptr && constructType->role == UGLIR::TypeRole::SwizzleProxy && expression.operands.size() == 1)
                {
                    return emitExpression(expression.operands.front());
                }
                if (expression.operands.size() == 1 && expression.operands.front().type == expression.type)
                {
                    return emitExpression(expression.operands.front());
                }
                if (expression.operands.size() == 1 &&
                    canonicalMetalValueTypeName(expression.type) == canonicalMetalValueTypeName(expression.operands.front().type))
                {
                    return emitExpression(expression.operands.front());
                }
                const std::string targetTypeName = emitTypeName(expression.type, expression.sourceLocation);
                switch (expression.constructInfo.kind)
                {
                case UGLIR::ConstructKind::ScalarConvert:
                {
                    if (expression.operands.empty())
                    {
                        addDiagnostic(expression.sourceLocation, "scalar construct is missing its operand.");
                        return {};
                    }
                    const std::string sourceScalarTypeName = expression.constructInfo.components.empty()
                                                                 ? canonicalMetalValueTypeName(expression.operands.front().type)
                                                                 : UGLIR::scalarTypeName(expression.constructInfo.components.front().sourceScalarKind);
                    const std::string targetScalarTypeName = UGLIR::scalarTypeName(expression.constructInfo.targetScalarKind);
                    return emitValueConvertedToType(emitExpression(expression.operands.front()),
                                                    sourceScalarTypeName,
                                                    targetScalarTypeName,
                                                    targetTypeName);
                }
                case UGLIR::ConstructKind::VectorSplat:
                    if (expression.constructInfo.components.empty())
                    {
                        addDiagnostic(expression.sourceLocation, "vector splat construct is missing its component mapping.");
                        return targetTypeName + "()";
                    }
                    return targetTypeName + "(" + emitConstructComponentExpression(expression, expression.constructInfo.components.front()) + ")";
                case UGLIR::ConstructKind::VectorFromComponents:
                {
                    if (expression.constructInfo.components.size() != expression.constructInfo.targetComponentCount)
                    {
                        addDiagnostic(expression.sourceLocation,
                                      "vector construction received " + std::to_string(expression.constructInfo.components.size()) +
                                          " scalar components for target type \"" + expression.type + "\".");
                        return targetTypeName + "()";
                    }
                    std::string result = targetTypeName + "(";
                    size_t componentIndex = 0;
                    for (size_t operandIndex = 0; operandIndex < expression.operands.size(); ++operandIndex)
                    {
                        const size_t firstComponent = componentIndex;
                        while (componentIndex < expression.constructInfo.components.size() &&
                               expression.constructInfo.components[componentIndex].operandIndex == operandIndex)
                        {
                            if (expression.constructInfo.components[componentIndex].sourceComponentIndex != componentIndex - firstComponent)
                            {
                                addDiagnostic(expression.sourceLocation, "vector construction requires consecutive operand components.");
                                return {};
                            }
                            ++componentIndex;
                        }
                        const size_t componentCount = componentIndex - firstComponent;
                        if (componentCount == 0)
                        {
                            addDiagnostic(expression.sourceLocation, "vector construction is missing an operand component mapping.");
                            return {};
                        }
                        const std::string scalarType = UGLIR::scalarTypeName(expression.constructInfo.targetScalarKind);
                        const std::string operandTargetType = scalarType + (componentCount > 1 ? std::to_string(componentCount) : "");
                        if (expression.operands.size() == 1 && componentIndex == expression.constructInfo.components.size())
                        {
                            return emitOperandValueConvertedToType(expression.operands.front(), operandTargetType, targetTypeName);
                        }
                        result += emitOperandValueConvertedToType(expression.operands[operandIndex], operandTargetType, operandTargetType);
                        if (operandIndex + 1u < expression.operands.size())
                        {
                            result += ", ";
                        }
                    }
                    if (componentIndex != expression.constructInfo.components.size())
                    {
                        addDiagnostic(expression.sourceLocation, "vector construction references an invalid operand.");
                        return {};
                    }
                    result += ")";
                    return result;
                }
                case UGLIR::ConstructKind::Aggregate:
                case UGLIR::ConstructKind::None:
                    break;
                }
                const std::string canonicalConstructType = canonicalMetalValueTypeName(expression.type);
                const UGLIR::Type *constructedType = findType(expression.type);
                const bool useAggregateBraces = canonicalConstructType.empty() &&
                                                constructedType != nullptr &&
                                                constructedType->kind == UGLIR::TypeKind::Struct &&
                                                !expression.operands.empty();
                std::vector<std::string> emittedOperands;
                emittedOperands.reserve(expression.operands.size());
                for (const UGLIR::Expression &operand : expression.operands)
                {
                    emittedOperands.push_back(emitExpression(operand));
                }
                return targetTypeName + (useAggregateBraces ? "{" : "(") + joinCommaSeparated(emittedOperands) + (useAggregateBraces ? "}" : ")");
            }

            /** Emits a parenthesized binary expression. */
            std::string emitBinaryExpression(const UGLIR::Expression &expression)
            {
                if (expression.operands.size() < 2)
                {
                    addDiagnostic(expression.sourceLocation, "binary expression is missing one or both operands.");
                    return {};
                }
                if (expression.isEagerLogical)
                {
                    return canonicalMetalValueTypeName(expression.type) + "((" + emitExpression(expression.operands[0]) + ") " +
                           (expression.operatorName == "&&" ? "&" : "|") + " (" + emitExpression(expression.operands[1]) + "))";
                }
                return "(" + emitExpression(expression.operands[0]) + " " + expression.operatorName + " " + emitExpression(expression.operands[1]) + ")";
            }

            /** Emits a unary expression with ordinary C++ update semantics. */
            std::string emitUnaryExpression(const UGLIR::Expression &expression)
            {
                if (expression.operands.empty())
                {
                    addDiagnostic(expression.sourceLocation, "unary expression is missing its operand.");
                    return {};
                }
                const std::string operand = emitExpression(expression.operands.front());
                return expression.isPostfix ? "(" + operand + expression.operatorName + ")"
                                            : "(" + expression.operatorName + operand + ")";
            }

            /** Emits a ternary conditional expression. */
            std::string emitConditionalExpression(const UGLIR::Expression &expression)
            {
                if (expression.operands.size() < 3)
                {
                    addDiagnostic(expression.sourceLocation, "conditional expression is missing one or more operands.");
                    return {};
                }
                return "(" + emitExpression(expression.operands[0]) + " ? " + emitExpression(expression.operands[1]) + " : " + emitExpression(expression.operands[2]) + ")";
            }

            /** Emits promoted half compound arithmetic with one destination evaluation and one rounded writeback. */
            std::string emitHalfCompoundStore(const UGLIR::Expression &expression)
            {
                const std::string floatType = canonicalMetalValueTypeName(expression.computationType);
                const std::string halfType = canonicalMetalValueTypeName(expression.type);
                std::string result = "([&]() { auto __uglc_rhs = " + floatType + "(" + emitExpression(expression.operands[1]) + "); ";
                const UGLIR::Expression *base = &expression.operands[0];
                std::vector<const UGLIR::Expression *> selectors;
                while (!base->operands.empty() &&
                       (base->kind == UGLIR::ExpressionKind::MemberRef || base->kind == UGLIR::ExpressionKind::Subscript))
                {
                    const auto baseType = describeValueType(base->operands[0].type);
                    if (!baseType.has_value() || baseType->vectorWidth <= 1u || baseType->matrixColumns != 0u)
                    {
                        break;
                    }
                    selectors.push_back(base);
                    base = &base->operands[0];
                }
                result += "auto __uglc_target = &(" + emitExpression(*base) + "); ";
                std::string destination = "(*__uglc_target)";
                for (size_t index = selectors.size(); index > 0; --index)
                {
                    const UGLIR::Expression &selector = *selectors[index - 1u];
                    if (selector.kind == UGLIR::ExpressionKind::MemberRef)
                    {
                        destination += "." + selector.name;
                    }
                    else
                    {
                        const std::string indexName = "__uglc_index" + std::to_string(index);
                        result += "auto " + indexName + " = " + emitExpression(selector.operands[1]) + "; ";
                        destination += "[" + indexName + "]";
                    }
                }
                result += "auto __uglc_value = " + halfArithmeticFunctionName(expression.operatorName.substr(0, expression.operatorName.size() - 1u)) +
                          "<" + halfType + ">(" + floatType + "(" + destination + "), __uglc_rhs); ";
                return result + destination + " = __uglc_value; return __uglc_value; }())";
            }

            /** Emits a store expression as an assignment fragment. */
            std::string emitStoreExpression(const UGLIR::Expression &expression)
            {
                if (expression.operands.size() < 2)
                {
                    addDiagnostic(expression.sourceLocation, "store expression is missing its destination or value operand.");
                    return {};
                }
                const std::string op = expression.operatorName.empty() ? "=" : expression.operatorName;
                if (const auto valueType = describeValueType(expression.type);
                    op != "=" && !expression.computationType.empty() && valueType.has_value() &&
                    valueType->scalarKind == UGLIR::ScalarKind::Half)
                {
                    return emitHalfCompoundStore(expression);
                }
                std::string value = emitExpression(expression.operands[1]);
                return "(" + emitExpression(expression.operands[0]) + " " + op + " " + value + ")";
            }

            /** Returns the resource parameter reached by a member-reference expression when it names a reflected resource. */
            const MSLResourceParameter *findResourceParameterForExpression(const UGLIR::Expression &expression) const
            {
                if (expression.kind == UGLIR::ExpressionKind::DeclRef)
                {
                    if (isShadowedByLocalOrParameter(expression.name))
                    {
                        return nullptr;
                    }
                    const auto direct = mResourcesByUGLIRName.find(expression.name);
                    return direct == mResourcesByUGLIRName.end() ? nullptr : &direct->second;
                }
                if (expression.kind != UGLIR::ExpressionKind::MemberRef &&
                    expression.kind != UGLIR::ExpressionKind::Cast &&
                    expression.kind != UGLIR::ExpressionKind::Construct)
                {
                    return nullptr;
                }
                const UGLIR::ResourceBinding *resource = UGLIR::findReflectedResource(mModule, expression);
                if (resource == nullptr)
                {
                    return nullptr;
                }
                const auto iter = mResourcesByUGLIRName.find(resource->name);
                return iter == mResourcesByUGLIRName.end() ? nullptr : &iter->second;
            }

            /** Returns the reflected resource name referenced by an expression or an access into that expression. */
            std::string resourceNameForAccessExpression(const UGLIR::Expression &expression) const
            {
                if (const MSLResourceParameter *resource = findResourceParameterForExpression(expression))
                {
                    return resource->uglirName;
                }
                if (expression.kind == UGLIR::ExpressionKind::Subscript && !expression.operands.empty())
                {
                    return resourceNameForAccessExpression(expression.operands.front());
                }
                if ((expression.kind == UGLIR::ExpressionKind::Cast ||
                     expression.kind == UGLIR::ExpressionKind::Construct) &&
                    !expression.operands.empty())
                {
                    return resourceNameForAccessExpression(expression.operands.front());
                }
                return {};
            }

            /** Returns true when the call name denotes an atomic intrinsic that requires a Metal atomic resource view. */
            bool isAtomicIntrinsicCall(UGLIR::IntrinsicCallKind intrinsicCallKind) const
            {
                return intrinsicCallKind == UGLIR::IntrinsicCallKind::AtomicAdd ||
                       intrinsicCallKind == UGLIR::IntrinsicCallKind::AtomicAnd ||
                       intrinsicCallKind == UGLIR::IntrinsicCallKind::AtomicCompareExchange ||
                       intrinsicCallKind == UGLIR::IntrinsicCallKind::AtomicLoad ||
                       intrinsicCallKind == UGLIR::IntrinsicCallKind::AtomicMax ||
                       intrinsicCallKind == UGLIR::IntrinsicCallKind::AtomicMin ||
                       intrinsicCallKind == UGLIR::IntrinsicCallKind::AtomicOr ||
                       intrinsicCallKind == UGLIR::IntrinsicCallKind::AtomicStore;
            }


        };
    } // namespace

    UGLIRToMSLEmissionResult emitModuleAsMSL(const UGLIR::Module &module)
    {
        UGLIRToMSLEmitter emitter(module);
        return emitter.run();
    }

    /** Converts the emission diagnostics into structured records for DiagnosticsEngine reporting. */
    std::vector<UGLC::CodeGen::DiagnosticRecord> collectUGLIRToMSLEmissionDiagnosticRecords(const UGLIRToMSLEmissionResult &result)
    {
        std::vector<UGLC::CodeGen::DiagnosticRecord> records;
        for (const UGLIRToMSLEmissionDiagnostic &diagnostic : result.diagnostics)
        {
            UGLC::CodeGen::DiagnosticRecord record = {};
            record.message = "UGLIR MSL emitter: " + diagnostic.message;
            record.level = clang::DiagnosticsEngine::Error;
            record.file = diagnostic.sourceLocation.file;
            record.line = diagnostic.sourceLocation.line;
            record.column = diagnostic.sourceLocation.column;
            records.push_back(std::move(record));
        }
        return records;
    }
} // namespace UGLC::CodeGen::MSLEmitter
