#include "SPIRVModuleBuilder.hpp"

#include "SPIRVCapabilityTracker.hpp"
#include "SPIRVInstructionBuilder.hpp"

#include <CodeGen/UGLIR/UGLIRResourceUsage.hpp>
#include <CodeGen/UGLIR/UGLIRTypeUtils.hpp>
#include <CodeGen/UGLC.Constants.hpp>

#include <llvm/ADT/APFloat.h>
#include <llvm/ADT/APInt.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include <spirv/unified1/GLSL.std.450.h>
#include <spirv/unified1/spirv.hpp>

namespace UGLC::CodeGen::SPIRVEmitter
{
    namespace
    {
        /** Describes the structured value types used at SPIR-V image instruction boundaries. */
        struct SPIRVImagePayloadType
        {
            UGLIR::ValueTypeDescription visibleValueType;
            UGLIR::ValueTypeDescription instructionTexelType;
            UGLIR::ScalarKind sampledScalarKind = UGLIR::ScalarKind::Float;
            uint32_t visibleWidth = 4u;
            uint32_t instructionTexelWidth = 4u;
        };

        /** Returns the compact SPIR-V backend scalar key for one structured scalar category. */
        std::string spvScalarTypeKey(UGLIR::ScalarKind scalarKind)
        {
            switch (scalarKind)
            {
            case UGLIR::ScalarKind::Bool: return "bool";
            case UGLIR::ScalarKind::Int: return "i32";
            case UGLIR::ScalarKind::UInt: return "u32";
            case UGLIR::ScalarKind::Float: return "f32";
            case UGLIR::ScalarKind::Half: return "f16";
            case UGLIR::ScalarKind::None: return {};
            }
            return {};
        }

        /** Returns the scalar lane type key for one structured scalar, vector, or matrix value type. */
        std::string spvScalarTypeKey(const UGLIR::ValueTypeDescription &valueType) { return spvScalarTypeKey(valueType.scalarKind); }

        /** Returns the vector lane count carried by one structured value type. */
        uint32_t spvVectorWidth(const UGLIR::ValueTypeDescription &valueType) { return std::max<uint32_t>(1u, valueType.vectorWidth); }

        /** Returns the compact SPIR-V backend vector key for one scalar category and lane count. */
        std::string spvVectorTypeKey(UGLIR::ScalarKind scalarKind, uint32_t vectorWidth)
        {
            return vectorWidth <= 1u ? spvScalarTypeKey(scalarKind) : spvScalarTypeKey(scalarKind) + "x" + std::to_string(vectorWidth);
        }

        /** Returns the compact SPIR-V backend type key for one scalar, vector, or matrix value type. */
        std::string spvValueTypeKey(const UGLIR::ValueTypeDescription &valueType)
        {
            if (valueType.matrixColumns != 0u && valueType.matrixRows != 0u)
            {
                return spvScalarTypeKey(valueType.scalarKind) + std::to_string(valueType.matrixColumns) + "x" + std::to_string(valueType.matrixRows);
            }
            return spvVectorTypeKey(valueType.scalarKind, spvVectorWidth(valueType));
        }

        /** Returns the SPIR-V image payload types derived from the unified UGLIR TextureFormat table. */
        std::optional<SPIRVImagePayloadType> imagePayloadType(
            const UGLIR::ResourceBinding &resource,
            const std::optional<UGLIR::ValueTypeDescription> &elementValueType,
            const std::optional<UGLIR::ValueTypeDescription> &expressionValueType = std::nullopt)
        {
            std::optional<UGLIR::ValueTypeDescription> visible;
            if (resource.textureFormat != UGLIR::TextureFormat::Unknown)
            {
                static const UGLIR::Module kEmptyModule;
                visible = UGLIR::describeValueType(kEmptyModule, UGLIR::textureFormatValueTypeName(resource.textureFormat));
            }
            else if (elementValueType.has_value() && elementValueType->scalarKind != UGLIR::ScalarKind::None)
            {
                visible = elementValueType;
            }
            if (!visible.has_value())
            {
                return std::nullopt;
            }
            if (expressionValueType.has_value() && expressionValueType->scalarKind != UGLIR::ScalarKind::None &&
                spvVectorWidth(*expressionValueType) > spvVectorWidth(*visible))
            {
                visible->vectorWidth = spvVectorWidth(*expressionValueType);
            }
            const UGLIR::ScalarKind sampled = visible->scalarKind == UGLIR::ScalarKind::UInt ? UGLIR::ScalarKind::UInt
                : visible->scalarKind == UGLIR::ScalarKind::Int ? UGLIR::ScalarKind::Int : UGLIR::ScalarKind::Float;
            const UGLIR::ValueTypeDescription texel{.scalarKind = sampled, .bitWidth = 32u, .vectorWidth = 4u};
            return SPIRVImagePayloadType{*visible, texel, sampled, spvVectorWidth(*visible), 4u};
        }

        /** Stores one SPIR-V SSA value together with its UGLIR type and pointer state. */
        struct SPIRVValue
        {
            uint32_t id = 0;
            std::string typeName;
            std::optional<UGLIR::ValueTypeDescription> valueType;
            bool isPointer = false;
            bool isMemoryObjectDeclaration = false;
            bool isResourceRoot = false;
            spv::StorageClass storageClass = spv::StorageClassFunction;
        };

        /** Stores the ids required to emit calls and definitions for one UGLIR function. */
        struct SPIRVFunctionInfo
        {
            const UGLIR::Function *function = nullptr;
            uint32_t functionId = 0;
            uint32_t functionTypeId = 0;
            uint32_t returnTypeId = 0;
            std::vector<uint32_t> parameterTypeIds;
            std::vector<bool> parameterIsPointer;
        };

        /** Stores SPIR-V ids and reflection metadata for one storage buffer resource. */
        struct SPIRVResourceInfo
        {
            const UGLIR::ResourceBinding *binding = nullptr;
            uint32_t variableId = 0;
            uint32_t blockTypeId = 0;
            uint32_t elementTypeId = 0;
            uint32_t objectTypeId = 0;
            uint32_t elementPointerTypeId = 0;
            bool isObjectArray = false;
            std::string variableName;
        };

        /** Stores one reflected stage input or output global variable. */
        struct SPIRVStageIOInfo
        {
            const UGLIR::StageIOBinding *binding = nullptr;
            uint32_t variableId = 0;
            uint32_t pointerTypeId = 0;
            spv::StorageClass storageClass = spv::StorageClassInput;
            std::string valueTypeName;
        };

        /** Describes one UGL matrix shape as both row and column vector views. */
        struct SPIRVMatrixShape
        {
            std::string scalarTypeName;
            std::string rowVectorTypeName;
            std::string columnVectorTypeName;
            uint32_t rowCount = 0;
            uint32_t columnCount = 0;
        };

        /** Describes one binary operator mapping across numeric and boolean operand categories. */
        struct BinaryOpcodeRule
        {
            const char *operatorName;
            spv::Op floatOp;
            spv::Op uintOp;
            spv::Op sintOp;
            spv::Op boolOp;
        };

        /** Describes one stage-IO semantic mapped to a SPIR-V BuiltIn decoration. */
        struct StageIOBuiltinRule
        {
            UGLIR::BuiltinSemanticKind semanticKind;
            spv::BuiltIn builtIn;
            bool flatDecoration;
        };

        /** Describes one single-operand floating-point GLSL.std.450 intrinsic. */
        struct GLSLUnaryRule
        {
            UGLIR::IntrinsicCallKind kind;
            uint32_t glslOp;
        };

        /** Describes one two-operand GLSL.std.450 intrinsic. */
        struct GLSLBinaryRule
        {
            UGLIR::IntrinsicCallKind kind;
            uint32_t glslOp;
            bool scalarResult;
        };

        /** Maps one UGL texture format to its SPIR-V storage image format. */
        struct SPIRVImageFormatEntry
        {
            UGLIR::TextureFormat textureFormat;
            spv::ImageFormat imageFormat;
        };

        /** Stores merge and continue labels for the innermost structured loop. */
        struct SPIRVLoopTargets
        {
            uint32_t breakLabelId = 0;
            uint32_t continueLabelId = 0;
            bool breakReached = false;
        };

        /** Stores the ids needed to materialize a by-value function parameter into a mutable function local. */
        struct SPIRVParameterLocalCopy
        {
            uint32_t pointerTypeId = 0;
            uint32_t pointerId = 0;
            uint32_t parameterId = 0;
        };

        /** Stores runtime state for a local shader resource alias that can be assigned from multiple reflected resources. */
        struct SPIRVResourceAliasState
        {
            uint32_t selectorPointerId = 0;
            std::vector<const SPIRVResourceInfo *> resources;
        };

        /** Stores one temporary pointer argument that must be copied back after a helper call returns. */
        struct SPIRVPointerArgumentCopyBack
        {
            SPIRVValue destinationPointer;
            SPIRVValue temporaryPointer;
            UGLIR::SourceLocation sourceLocation;
        };

        /** Stores mutable state while emitting one SPIR-V function body. */
        struct SPIRVFunctionContext
        {
            SPIRVInstructionBuilder body;
            const SPIRVFunctionInfo *functionInfo = nullptr;
            uint32_t currentBlockId = 0;
            bool blockTerminated = false;
            std::unordered_map<std::string, SPIRVValue> localPointers;
            std::unordered_map<std::string, SPIRVValue> parameterValues;
            std::unordered_map<std::string, const SPIRVResourceInfo *> resourceAliases;
            std::unordered_map<std::string, SPIRVValue> resourceObjectAliases;
            std::unordered_map<std::string, uint32_t> resourceObjectAliasScopeDepths;
            uint32_t controlFlowDepth = 0u;
            std::unordered_map<std::string, SPIRVResourceAliasState> resourceAliasStates;
            std::unordered_map<std::string, SPIRVValue> constantArrayPointers;
            std::unordered_map<std::string, SPIRVValue> pointerArgumentTemporaries;
            uint32_t drawCommandParamsValueId = 0;
            uint32_t argumentRootPointerId = 0;
            std::vector<SPIRVLoopTargets> loopTargets;
            std::vector<SPIRVParameterLocalCopy> parameterLocalCopies;
        };

        /** Returns the compact backend type key for one structured value type. */
        std::string valueTypeKey(const UGLIR::ValueTypeDescription &valueType)
        {
            return spvValueTypeKey(valueType);
        }

        /** POD key for interning fixed SPIR-V array types by element id, length, and explicit stride. */
        struct SPIRVArrayTypeKey
        {
            uint32_t elementTypeId = 0u;
            uint32_t elementCount = 0u;
            uint32_t arrayStride = 0u;
            bool operator==(const SPIRVArrayTypeKey &) const = default;
        };

        /** Hashes a SPIRVArrayTypeKey without heap allocation. */
        struct SPIRVArrayTypeKeyHash
        {
            size_t operator()(const SPIRVArrayTypeKey &k) const noexcept
            {
                return (static_cast<size_t>(k.elementTypeId) * 1315423911u) ^
                       (static_cast<size_t>(k.elementCount) * 2654435761u) ^
                       static_cast<size_t>(k.arrayStride);
            }
        };

        /** Hashes a compact sequence of SPIR-V type ids for OpTypeFunction deduplication. */
        struct SPIRVIdVectorHash
        {
            size_t operator()(const std::vector<uint32_t> &ids) const noexcept
            {
                size_t hash = ids.size();
                for (uint32_t id : ids)
                {
                    hash ^= static_cast<size_t>(id) + 0x9e3779b9u + (hash << 6u) + (hash >> 2u);
                }
                return hash;
            }
        };

        /** Maps a UGLIR shader stage to a SPIR-V execution model. */
        spv::ExecutionModel executionModelForStage(UGLIR::ShaderStage stage)
        {
            switch (stage)
            {
            case UGLIR::ShaderStage::Vertex:
                return spv::ExecutionModelVertex;
            case UGLIR::ShaderStage::Fragment:
                return spv::ExecutionModelFragment;
            case UGLIR::ShaderStage::Compute:
                return spv::ExecutionModelGLCompute;
            default:
                return spv::ExecutionModelGLCompute;
            }
        }

        /** Maps a structured UGL texture format to the SPIR-V image format enum. */
        spv::ImageFormat spirvImageFormatForTextureFormat(UGLIR::TextureFormat textureFormat)
        {
            static constexpr std::array<SPIRVImageFormatEntry, 37> kImageFormatTable{{
                {UGLIR::TextureFormat::RGBA8Unorm, spv::ImageFormatRgba8},
                {UGLIR::TextureFormat::RGBA8Snorm, spv::ImageFormatRgba8Snorm},
                {UGLIR::TextureFormat::RGBA8Uint, spv::ImageFormatRgba8ui},
                {UGLIR::TextureFormat::RGBA8Sint, spv::ImageFormatRgba8i},
                {UGLIR::TextureFormat::RGBA16Uint, spv::ImageFormatRgba16ui},
                {UGLIR::TextureFormat::RGBA16Sint, spv::ImageFormatRgba16i},
                {UGLIR::TextureFormat::RGBA16Float, spv::ImageFormatRgba16f},
                {UGLIR::TextureFormat::RGBA32Float, spv::ImageFormatRgba32f},
                {UGLIR::TextureFormat::RGBA32Uint, spv::ImageFormatRgba32ui},
                {UGLIR::TextureFormat::RGBA32Sint, spv::ImageFormatRgba32i},
                {UGLIR::TextureFormat::RGB10A2Unorm, spv::ImageFormatRgb10A2},
                {UGLIR::TextureFormat::RGB10A2Uint, spv::ImageFormatRgb10a2ui},
                {UGLIR::TextureFormat::RG11B10Ufloat, spv::ImageFormatR11fG11fB10f},
                {UGLIR::TextureFormat::RG32Float, spv::ImageFormatRg32f},
                {UGLIR::TextureFormat::RG32Uint, spv::ImageFormatRg32ui},
                {UGLIR::TextureFormat::RG32Sint, spv::ImageFormatRg32i},
                {UGLIR::TextureFormat::RG16Float, spv::ImageFormatRg16f},
                {UGLIR::TextureFormat::RG16Unorm, spv::ImageFormatRg16},
                {UGLIR::TextureFormat::RG16Snorm, spv::ImageFormatRg16Snorm},
                {UGLIR::TextureFormat::RG16Uint, spv::ImageFormatRg16ui},
                {UGLIR::TextureFormat::RG16Sint, spv::ImageFormatRg16i},
                {UGLIR::TextureFormat::RG8Unorm, spv::ImageFormatRg8},
                {UGLIR::TextureFormat::RG8Snorm, spv::ImageFormatRg8Snorm},
                {UGLIR::TextureFormat::RG8Uint, spv::ImageFormatRg8ui},
                {UGLIR::TextureFormat::RG8Sint, spv::ImageFormatRg8i},
                {UGLIR::TextureFormat::R32Float, spv::ImageFormatR32f},
                {UGLIR::TextureFormat::R32Uint, spv::ImageFormatR32ui},
                {UGLIR::TextureFormat::R32Sint, spv::ImageFormatR32i},
                {UGLIR::TextureFormat::R16Float, spv::ImageFormatR16f},
                {UGLIR::TextureFormat::R16Unorm, spv::ImageFormatR16},
                {UGLIR::TextureFormat::R16Snorm, spv::ImageFormatR16Snorm},
                {UGLIR::TextureFormat::R16Uint, spv::ImageFormatR16ui},
                {UGLIR::TextureFormat::R16Sint, spv::ImageFormatR16i},
                {UGLIR::TextureFormat::R8Unorm, spv::ImageFormatR8},
                {UGLIR::TextureFormat::R8Snorm, spv::ImageFormatR8Snorm},
                {UGLIR::TextureFormat::R8Uint, spv::ImageFormatR8ui},
                {UGLIR::TextureFormat::R8Sint, spv::ImageFormatR8i},
            }};
            for (const SPIRVImageFormatEntry &entry : kImageFormatTable)
            {
                if (entry.textureFormat == textureFormat)
                {
                    return entry.imageFormat;
                }
            }
            return spv::ImageFormatUnknown;
        }

        /** Returns true when a SPIR-V storage image format requires CapabilityStorageImageExtendedFormats under Vulkan. */
        bool requiresStorageImageExtendedFormatsCapability(spv::ImageFormat imageFormat)
        {
            switch (imageFormat)
            {
            case spv::ImageFormatUnknown:
            case spv::ImageFormatRgba32f:
            case spv::ImageFormatRgba16f:
            case spv::ImageFormatR32f:
            case spv::ImageFormatRgba8:
            case spv::ImageFormatRgba8Snorm:
            case spv::ImageFormatRgba32i:
            case spv::ImageFormatRgba16i:
            case spv::ImageFormatRgba8i:
            case spv::ImageFormatR32i:
            case spv::ImageFormatRgba32ui:
            case spv::ImageFormatRgba16ui:
            case spv::ImageFormatRgba8ui:
            case spv::ImageFormatR32ui:
                return false;
            default:
                return true;
            }
        }

        /** Converts an arbitrary UGLIR symbol into a stable SPIR-V debug identifier. */
        std::string sanitizeSPIRVName(const std::string &name)
        {
            std::string result;
            result.reserve(name.size() + 1u);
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
            return result;
        }


        /** Parses an unsigned integer literal without relying on exception control flow. */
        uint32_t parseUnsignedLiteral(const std::string &value)
        {
            const char *begin = value.c_str();
            char *end = nullptr;
            const unsigned long parsed = std::strtoul(begin, &end, 10);
            (void)end;
            return static_cast<uint32_t>(parsed);
        }

        /** Parses a 32-bit floating-point literal into its IEEE-754 payload. */
        uint32_t parseFloatLiteralBits(const std::string &value)
        {
            const float parsed = std::strtof(value.c_str(), nullptr);
            uint32_t bits = 0;
            std::memcpy(&bits, &parsed, sizeof(bits));
            return bits;
        }

        /** Converts a 32-bit floating-point bit pattern to a 16-bit IEEE-754 half payload with round-to-nearest-even. */
        uint32_t convertFloatBitsToHalfBits(uint32_t floatBits)
        {
            llvm::APFloat value(llvm::APFloat::IEEEsingle(), llvm::APInt(32u, floatBits));
            bool losesInformation = false;
            (void)value.convert(llvm::APFloat::IEEEhalf(), llvm::APFloat::rmNearestTiesToEven, &losesInformation);
            return static_cast<uint32_t>(value.bitcastToAPInt().getZExtValue());
        }

        /** Parses a floating-point literal into the low 16 bits of a SPIR-V half constant word. */
        uint32_t parseHalfLiteralBits(const std::string &value)
        {
            return convertFloatBitsToHalfBits(parseFloatLiteralBits(value));
        }

        /** Returns the vector component index for one swizzle character, or UINT32_MAX when invalid. */
        uint32_t getVectorComponentIndex(char component)
        {
            switch (component)
            {
            case 'x':
            case 'r':
                return 0u;
            case 'y':
            case 'g':
                return 1u;
            case 'z':
            case 'b':
                return 2u;
            case 'w':
            case 'a':
                return 3u;
            default:
                return UINT32_MAX;
            }
        }

        /** Returns component indices for a scalar or vector swizzle name. */
        std::vector<uint32_t> getVectorComponentIndices(const std::string &name)
        {
            std::vector<uint32_t> result;
            if (name.empty() || name.size() > 4u)
            {
                return result;
            }
            result.reserve(name.size());
            for (const char component : name)
            {
                const uint32_t index = getVectorComponentIndex(component);
                if (index == UINT32_MAX)
                {
                    result.clear();
                    return result;
                }
                result.push_back(index);
            }
            return result;
        }

        /** Emits a direct SPIR-V module from one Phase-6 UGLIR compute module. */
        class UGLIRSPIRVModuleBuilder
        {
        public:
            /** Creates a builder that references a UGLIR module without taking ownership of it. */
            explicit UGLIRSPIRVModuleBuilder(const UGLIR::Module &module)
                : mModule(module)
            {
                registerBuiltinValueTypeKeys();
                for (const UGLIR::Type &type : module.types)
                {
                    mTypesByName.emplace(type.name, &type);
                }
            }

            /** Builds the module words or returns diagnostics when the UGLIR subset is unsupported. */
            SPIRVModuleBuildResult run()
            {
                SPIRVModuleBuildResult result;
                const UGLIR::Function *entryFunction = findEntryFunction();
                if (entryFunction == nullptr)
                {
                    result.diagnostics = std::move(mDiagnostics);
                    return result;
                }

                mCapabilityTracker.require(spv::CapabilityShader);
                mMemoryModel.appendInstruction(spv::OpMemoryModel, {
                    static_cast<uint32_t>(mModule.reflection.arguments.enabled ? spv::AddressingModelPhysicalStorageBuffer64 : spv::AddressingModelLogical),
                    static_cast<uint32_t>(spv::MemoryModelGLSL450),
                });

                if (mModule.reflection.arguments.enabled)
                {
                    mCapabilityTracker.require(spv::CapabilityPhysicalStorageBufferAddresses);
                    buildArgumentRoot();
                }
                registerFunctionSignatures();
                buildResources();
                buildEntryInterface(*entryFunction);
                emitFunctions();
                emitEntryPoint(*entryFunction);

                if (!mDiagnostics.empty())
                {
                    result.diagnostics = std::move(mDiagnostics);
                    return result;
                }

                result.words = assembleModuleWords();
                return result;
            }

        private:
            const UGLIR::Module &mModule;
            uint32_t mNextId = 1;
            uint32_t mVoidTypeId = 0;
            uint32_t mBoolTypeId = 0;
            uint32_t mUIntTypeId = 0;
            uint32_t mIntTypeId = 0;
            uint32_t mFloatTypeId = 0;
            uint32_t mHalfTypeId = 0;
            uint32_t mTrueConstantId = 0;
            uint32_t mFalseConstantId = 0;
            uint32_t mGlobalInvocationIdVariableId = 0;
            uint32_t mLocalInvocationIdVariableId = 0;
            uint32_t mWorkgroupIdVariableId = 0;
            uint32_t mLocalInvocationIndexVariableId = 0;
            uint32_t mSubgroupLocalInvocationIdVariableId = 0;
            uint32_t mSubgroupSizeVariableId = 0;
            uint32_t mInstanceIdVariableId = 0;
            uint32_t mEntryPointFunctionId = 0;
            uint32_t mGLSLStd450ImportId = 0;
            uint32_t mSamplerTypeId = 0;
            uint32_t mSubpassCoordinateZeroId = 0;
            uint32_t mArgumentPushConstantId = 0;
            uint32_t mArgumentRootTypeId = 0;
            uint32_t mBindlessHandleTableBlockTypeId = 0;
            std::unordered_map<uint64_t, uint32_t> mArgumentBufferBlockTypeIds;
            std::unordered_map<std::string, const UGLIR::Type *> mTypesByName;
            mutable std::unordered_map<std::string, UGLIR::ValueTypeDescription> mResolvedValueTypesByKey;
            mutable std::unordered_map<std::string, UGLIR::StorageLayoutInfo> mStorageLayoutCache;
            std::unordered_map<std::string, uint32_t> mTypeIdsByName;
            // Buffer aggregates have separate ids so memory decorations never affect function values.
            std::unordered_map<std::string, uint32_t> mStorageTypeIdsByName;
            std::unordered_map<uint64_t, uint32_t> mVectorTypeIdsByShape;
            std::unordered_map<uint64_t, uint32_t> mMatrixTypeIdsByShape;
            std::unordered_map<SPIRVArrayTypeKey, uint32_t, SPIRVArrayTypeKeyHash> mArrayTypeIdsByShape;
            std::unordered_map<uint32_t, uint32_t> mUniformBlockTypeIdsByElementType;
            std::unordered_map<uint64_t, uint32_t> mPointerTypeIds;
            std::unordered_map<std::vector<uint32_t>, uint32_t, SPIRVIdVectorHash> mFunctionTypeIds;
            std::unordered_map<uint64_t, uint32_t> mScalarConstants;
            std::unordered_map<uint32_t, uint32_t> mNullConstants;
            std::unordered_map<uint64_t, uint32_t> mImageTypeIds;
            std::unordered_map<uint32_t, uint32_t> mSampledImageTypeIds;
            std::unordered_map<std::string, SPIRVFunctionInfo> mFunctionsByName;
            std::unordered_map<std::string, SPIRVResourceInfo> mResourcesByUGLIRName;
            std::unordered_set<uint32_t> mBlockDecoratedTypeIds;
            std::unordered_set<uint32_t> mNonUniformDecoratedIds;
            std::vector<SPIRVStageIOInfo> mStageIOVariables;
            std::vector<SPIRVModuleBuildDiagnostic> mDiagnostics;
            SPIRVCapabilityTracker mCapabilityTracker;
            SPIRVInstructionBuilder mExtInstImports;
            SPIRVInstructionBuilder mMemoryModel;
            SPIRVInstructionBuilder mEntryPoints;
            SPIRVInstructionBuilder mExecutionModes;
            SPIRVInstructionBuilder mDebugNames;
            SPIRVInstructionBuilder mAnnotations;
            SPIRVInstructionBuilder mTypesConstantsGlobals;
            SPIRVInstructionBuilder mFunctions;

            /** Allocates one fresh SPIR-V result id. */
            uint32_t allocateId()
            {
                return mNextId++;
            }

            /** Emits a result-producing instruction from a dynamic operand vector and returns its allocated result id. */
            uint32_t emitResultVec(SPIRVFunctionContext &context,
                                   spv::Op opcode,
                                   uint32_t resultTypeId,
                                   const std::vector<uint32_t> &operands)
            {
                const uint32_t resultId = allocateId();
                std::vector<uint32_t> words;
                words.reserve(2u + operands.size());
                words.push_back(resultTypeId);
                words.push_back(resultId);
                words.insert(words.end(), operands.begin(), operands.end());
                context.body.appendInstruction(opcode, words);
                return resultId;
            }

            /** Emits a result-producing instruction into a function body and returns its allocated result id. */
            uint32_t emitResult(SPIRVFunctionContext &context,
                                spv::Op opcode,
                                uint32_t resultTypeId,
                                std::initializer_list<uint32_t> operands)
            {
                return emitResultVec(context, opcode, resultTypeId, std::vector<uint32_t>(operands));
            }

            /** Records an error diagnostic and returns an empty SPIRVValue sentinel. */
            SPIRVValue failValue(const UGLIR::SourceLocation &location, std::string message)
            {
                addDiagnostic(location, std::move(message));
                return {};
            }

            /** Emits a type instruction into the global type section and returns its allocated type id. */
            uint32_t emitType(spv::Op opcode, std::initializer_list<uint32_t> operands)
            {
                const uint32_t typeId = allocateId();
                std::vector<uint32_t> words;
                words.reserve(1u + operands.size());
                words.push_back(typeId);
                words.insert(words.end(), operands.begin(), operands.end());
                mTypesConstantsGlobals.appendInstruction(opcode, words);
                return typeId;
            }

            /** Emits an OpDecorate instruction with zero or one trailing literal operand. */
            void emitDecorate(uint32_t targetId, spv::Decoration decoration)
            {
                mAnnotations.appendInstruction(spv::OpDecorate, {targetId, static_cast<uint32_t>(decoration)});
            }

            /** Emits an OpDecorate instruction with one trailing literal operand. */
            void emitDecorate(uint32_t targetId, spv::Decoration decoration, uint32_t literalOperand)
            {
                mAnnotations.appendInstruction(spv::OpDecorate, {targetId, static_cast<uint32_t>(decoration), literalOperand});
            }

            /** Emits an OpMemberDecorate instruction without a trailing literal operand. */
            void emitMemberDecorate(uint32_t structTypeId, uint32_t memberIndex, spv::Decoration decoration)
            {
                mAnnotations.appendInstruction(spv::OpMemberDecorate, {structTypeId, memberIndex, static_cast<uint32_t>(decoration)});
            }

            /** Emits an OpMemberDecorate instruction with one trailing literal operand. */
            void emitMemberDecorate(uint32_t structTypeId, uint32_t memberIndex, spv::Decoration decoration, uint32_t literalOperand)
            {
                mAnnotations.appendInstruction(spv::OpMemberDecorate, {structTypeId, memberIndex, static_cast<uint32_t>(decoration), literalOperand});
            }

            /** Emits an OpName debug annotation for one SPIR-V id. */
            void emitDebugName(uint32_t targetId, const std::string &name)
            {
                mDebugNames.appendInstructionWithString(spv::OpName, {targetId}, name);
            }

            /** Emits an OpVariable in the chosen section and attaches a debug name when non-empty. */
            uint32_t emitVariable(SPIRVInstructionBuilder &section,
                                  uint32_t valueTypeId,
                                  spv::StorageClass storageClass,
                                  const std::string &debugName = {})
            {
                const uint32_t pointerTypeId = getPointerTypeId(valueTypeId, storageClass);
                const uint32_t variableId = allocateId();
                section.appendInstruction(spv::OpVariable, {pointerTypeId, variableId, static_cast<uint32_t>(storageClass)});
                if (!debugName.empty())
                {
                    emitDebugName(variableId, debugName);
                }
                return variableId;
            }

            /** Interns and returns a cached 32-bit or 16-bit scalar OpConstant id keyed by (typeId, payloadBits). */
            uint32_t getOrCreateScalarConstant(uint32_t typeId, uint32_t payloadBits)
            {
                const uint64_t key = (static_cast<uint64_t>(typeId) << 32u) | static_cast<uint64_t>(payloadBits);
                if (const auto existing = mScalarConstants.find(key); existing != mScalarConstants.end())
                {
                    return existing->second;
                }
                const uint32_t constantId = allocateId();
                mTypesConstantsGlobals.appendInstruction(spv::OpConstant, {typeId, constantId, payloadBits});
                mScalarConstants.emplace(key, constantId);
                return constantId;
            }

            /** Creates or returns a cached SPIR-V BuiltIn input global variable. */
            uint32_t getOrCreateBuiltinInputVariable(uint32_t &cachedId,
                                                     uint32_t valueTypeId,
                                                     spv::BuiltIn builtIn,
                                                     const char *debugName)
            {
                if (cachedId != 0u)
                {
                    return cachedId;
                }
                cachedId = emitVariable(mTypesConstantsGlobals, valueTypeId, spv::StorageClassInput, debugName);
                emitDecorate(cachedId, spv::DecorationBuiltIn, static_cast<uint32_t>(builtIn));
                return cachedId;
            }

            /** Records an unsupported UGLIR construct diagnostic. */
            void addDiagnostic(const UGLIR::SourceLocation &location, std::string message)
            {
                mDiagnostics.push_back({location, std::move(message)});
            }

            /** Creates a structured scalar or vector value type description for direct SPIR-V type selection. */
            static UGLIR::ValueTypeDescription makeVectorValueType(UGLIR::ScalarKind scalarKind, uint32_t vectorWidth = 1u)
            {
                return UGLIR::ValueTypeDescription{
                    .scalarKind = scalarKind,
                    .bitWidth = scalarKind == UGLIR::ScalarKind::Half ? 16u : scalarKind == UGLIR::ScalarKind::Bool ? 1u : 32u,
                    .vectorWidth = std::max<uint32_t>(1u, vectorWidth),
                };
            }

            static std::string boolTypeKey() { return spvScalarTypeKey(UGLIR::ScalarKind::Bool); }
            static std::string uintTypeKey() { return spvScalarTypeKey(UGLIR::ScalarKind::UInt); }
            static std::string floatTypeKey() { return spvScalarTypeKey(UGLIR::ScalarKind::Float); }
            static std::string halfTypeKey() { return spvScalarTypeKey(UGLIR::ScalarKind::Half); }

            /** Registers one structured value type under both its backend key and a source type alias. */
            void registerValueTypeAlias(const std::string &typeName, const UGLIR::ValueTypeDescription &valueType) const
            {
                if (!typeName.empty())
                {
                    mResolvedValueTypesByKey[typeName] = valueType;
                }
                mResolvedValueTypesByKey[valueTypeKey(valueType)] = valueType;
            }

            /** Registers the built-in scalar and vector type keys generated from structured scalar categories. */
            void registerBuiltinValueTypeKeys()
            {
                const UGLIR::ScalarKind scalarKinds[] = {
                    UGLIR::ScalarKind::Bool,
                    UGLIR::ScalarKind::Int,
                    UGLIR::ScalarKind::UInt,
                    UGLIR::ScalarKind::Float,
                    UGLIR::ScalarKind::Half,
                };
                for (UGLIR::ScalarKind scalarKind : scalarKinds)
                {
                    for (uint32_t width = 1u; width <= 4u; ++width)
                    {
                        registerValueTypeAlias(valueTypeKey(makeVectorValueType(scalarKind, width)),
                                               makeVectorValueType(scalarKind, width));
                    }
                }
            }

            /** Resolves one value type name through UGLIR metadata instead of backend spelling heuristics. */
            std::optional<UGLIR::ValueTypeDescription> describeTypeName(const std::string &typeName) const
            {
                if (const auto existing = mResolvedValueTypesByKey.find(typeName); existing != mResolvedValueTypesByKey.end())
                {
                    return existing->second;
                }
                std::optional<UGLIR::ValueTypeDescription> registeredType = UGLIR::describeRegisteredValueType(mModule, typeName);
                if (registeredType.has_value())
                {
                    registerValueTypeAlias(typeName, *registeredType);
                    return registeredType;
                }
                return std::nullopt;
            }

            /** Returns the backend type key for a registered value type or the original user type name. */
            std::string valueTypeKeyForName(const std::string &typeName) const
            {
                const std::optional<UGLIR::ValueTypeDescription> valueType = describeTypeName(typeName);
                return valueType.has_value() ? valueTypeKey(*valueType) : typeName;
            }

            /** Returns the scalar lane category for a registered value type name. */
            UGLIR::ScalarKind valueTypeScalarKind(const std::string &typeName) const
            {
                const std::optional<UGLIR::ValueTypeDescription> valueType = describeTypeName(typeName);
                return valueType.has_value() ? valueType->scalarKind : UGLIR::ScalarKind::None;
            }

            /** Returns the scalar lane count for a registered scalar or vector value type name. */
            uint32_t valueTypeVectorWidth(const std::string &typeName) const
            {
                const std::optional<UGLIR::ValueTypeDescription> valueType = describeTypeName(typeName);
                return valueType.has_value() ? spvVectorWidth(*valueType) : 1u;
            }

            /** Returns the scalar backend key for a registered scalar or vector value type name. */
            std::string valueTypeScalarKey(const std::string &typeName) const
            {
                const std::optional<UGLIR::ValueTypeDescription> valueType = describeTypeName(typeName);
                return valueType.has_value() ? spvScalarTypeKey(*valueType) : typeName;
            }

            /** Returns the backend vector key for a registered scalar key and lane count. */
            std::string vectorKeyForScalar(const std::string &scalarTypeName, uint32_t vectorWidth) const
            {
                const std::optional<UGLIR::ValueTypeDescription> scalarType = describeTypeName(scalarTypeName);
                if (scalarType.has_value())
                {
                    return spvVectorTypeKey(scalarType->scalarKind, vectorWidth);
                }
                return scalarTypeName;
            }

            /** Returns true when a registered value type is a scalar of the requested kind. */
            bool isScalarOf(const std::string &typeName, UGLIR::ScalarKind kind) const
            {
                return valueTypeScalarKind(typeName) == kind && valueTypeVectorWidth(typeName) == 1u;
            }
            bool isUnsignedIntegerScalarValue(const std::string &typeName) const { return isScalarOf(typeName, UGLIR::ScalarKind::UInt); }
            bool isSignedIntegerScalarValue(const std::string &typeName) const { return isScalarOf(typeName, UGLIR::ScalarKind::Int); }
            bool isFloatScalarValue(const std::string &typeName) const { return isScalarOf(typeName, UGLIR::ScalarKind::Float); }
            bool isHalfScalarValue(const std::string &typeName) const { return isScalarOf(typeName, UGLIR::ScalarKind::Half); }
            bool isFloatLikeScalarValue(const std::string &typeName) const { return isFloatScalarValue(typeName) || isHalfScalarValue(typeName); }
            bool isFloatLikeScalarOrVectorValue(const std::string &typeName) const
            {
                const UGLIR::ScalarKind k = valueTypeScalarKind(typeName);
                return k == UGLIR::ScalarKind::Float || k == UGLIR::ScalarKind::Half;
            }
            bool isFloatLikeVectorValue(const std::string &typeName) const { return valueTypeVectorWidth(typeName) > 1u && isFloatLikeScalarOrVectorValue(typeName); }
            bool isBooleanScalarOrVectorValue(const std::string &typeName) const { return valueTypeScalarKind(typeName) == UGLIR::ScalarKind::Bool; }
            bool valueTypeContainsHalf(const std::string &typeName) const { return valueTypeScalarKind(typeName) == UGLIR::ScalarKind::Half; }
            bool isUnsignedIntegerOrVectorTypeName(const std::string &typeName) const { return valueTypeScalarKind(typeName) == UGLIR::ScalarKind::UInt; }
            bool isSignedIntegerOrVectorTypeName(const std::string &typeName) const { return valueTypeScalarKind(typeName) == UGLIR::ScalarKind::Int; }

            /** Returns true when a registered type name denotes a scalar or vector value type. */
            bool hasScalarOrVectorValueType(const std::string &typeName) const
            {
                const std::optional<UGLIR::ValueTypeDescription> valueType = describeTypeName(typeName);
                return valueType.has_value() && valueType->scalarKind != UGLIR::ScalarKind::None && valueType->matrixColumns == 0u;
            }

            /** Returns the bool scalar or vector key matching a registered value type shape. */
            std::string boolTypeKeyForValueType(const std::string &typeName) const
            {
                return spvVectorTypeKey(UGLIR::ScalarKind::Bool, valueTypeVectorWidth(typeName));
            }

            /** Returns the Vulkan stage-output ABI type for one reflected stage binding. */
            std::string stageIOABITypeName(const UGLIR::StageIOBinding &binding, spv::StorageClass storageClass) const
            {
                const std::optional<UGLIR::ValueTypeDescription> valueType = describeTypeName(binding.type);
                if (!valueType.has_value())
                {
                    return binding.type;
                }
                if (storageClass == spv::StorageClassOutput &&
                    (binding.semanticKind == UGLIR::BuiltinSemanticKind::Color ||
                     binding.semanticKind == UGLIR::BuiltinSemanticKind::PixelLocalColor) &&
                    valueType->scalarKind == UGLIR::ScalarKind::Half)
                {
                    return spvVectorTypeKey(UGLIR::ScalarKind::Float, spvVectorWidth(*valueType));
                }
                return valueTypeKey(*valueType);
            }

            /** Attaches a structured value type description to a SPIR-V value when it represents a value type. */
            SPIRVValue attachValueType(SPIRVValue value) const
            {
                if (!value.valueType.has_value() && !value.typeName.empty())
                {
                    value.valueType = describeTypeName(value.typeName);
                }
                return value;
            }

            /** Creates a SPIR-V value and eagerly attaches structured value-type metadata when the UGLIR type is a value type. */
            SPIRVValue makeValue(uint32_t id, std::string typeName, const UGLIR::SourceLocation &location) const
            {
                (void)location;
                SPIRVValue value{
                    .id = id,
                    .typeName = std::move(typeName),
                };
                return attachValueType(std::move(value));
            }

            /** Creates a SPIR-V pointer value and attaches metadata for its pointee when it is a scalar, vector, or matrix value type. */
            SPIRVValue makePointerValue(uint32_t id,
                                        std::string pointeeTypeName,
                                        spv::StorageClass storageClass,
                                        const UGLIR::SourceLocation &location,
                                        bool isMemoryObjectDeclaration = true) const
            {
                SPIRVValue value = makeValue(id, std::move(pointeeTypeName), location);
                value.isPointer = true;
                value.isMemoryObjectDeclaration = isMemoryObjectDeclaration;
                value.storageClass = storageClass;
                return value;
            }

            /** Creates the sentinel value used by expressions that do not produce a SPIR-V SSA result. */
            SPIRVValue makeVoidValue() const
            {
                return SPIRVValue{.id = 0, .typeName = "void"};
            }

            /** Returns the GLSL.std.450 extended instruction import id, declaring it once per module. */
            uint32_t getGLSLStd450ImportId()
            {
                if (mGLSLStd450ImportId == 0)
                {
                    mGLSLStd450ImportId = allocateId();
                    mExtInstImports.appendInstructionWithString(spv::OpExtInstImport, {mGLSLStd450ImportId}, "GLSL.std.450");
                }
                return mGLSLStd450ImportId;
            }

            /** Marks one SPIR-V id as a non-uniform descriptor-indexing value. */
            void decorateNonUniformId(uint32_t id)
            {
                if (id != 0 && mNonUniformDecoratedIds.insert(id).second)
                {
                    emitDecorate(id, spv::DecorationNonUniform);
                }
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

            /** Returns the canonical type record for a UGLIR type name. */
            const UGLIR::Type *findType(const std::string &typeName) const
            {
                const auto iter = mTypesByName.find(typeName);
                return iter == mTypesByName.end() ? nullptr : iter->second;
            }

            /** Returns true when a lowered type name denotes the module's void type. */
            bool isVoidTypeName(const std::string &typeName) const
            {
                const UGLIR::Type *type = findType(typeName);
                return type != nullptr && type->kind == UGLIR::TypeKind::Void;
            }

            /** Returns true when a type stores its value in SPIR-V Workgroup storage. */
            bool isWorkgroupTypeName(const std::string &typeName) const
            {
                const UGLIR::Type *type = findType(typeName);
                if (type == nullptr)
                {
                    return false;
                }
                if (type->kind == UGLIR::TypeKind::Workgroup)
                {
                    return true;
                }
                if (type->kind == UGLIR::TypeKind::Array)
                {
                    return isWorkgroupTypeName(type->elementType);
                }
                return false;
            }

            /** Returns the shader value type contained by workgroup-storage wrappers. */
            std::string storageValueTypeName(const std::string &typeName) const
            {
                const UGLIR::Type *type = findType(typeName);
                if (type != nullptr && type->kind == UGLIR::TypeKind::Workgroup && !type->elementType.empty())
                {
                    return type->elementType;
                }
                return typeName;
            }

            /** Returns the storage class required for a function-local declaration type. */
            spv::StorageClass storageClassForLocalType(const std::string &typeName) const
            {
                return isWorkgroupTypeName(typeName) ? spv::StorageClassWorkgroup : spv::StorageClassFunction;
            }

            /** Returns the std430-compatible array stride in bytes for a UGLIR element type. */
            uint32_t getStorageLayoutArrayStride(const std::string &typeName) const
            {
                return UGLIR::computeStorageLayout(mModule, typeName, &mStorageLayoutCache).arrayStride;
            }

            /** Returns true when a UGLIR type recursively contains a native half field. */
            bool typeContainsHalf(const std::string &typeName) const
            {
                const std::string canonicalName = valueTypeKeyForName(typeName);
                if (valueTypeContainsHalf(canonicalName))
                {
                    return true;
                }
                const UGLIR::Type *type = findType(typeName);
                if (type == nullptr)
                {
                    return false;
                }
                if (type->kind == UGLIR::TypeKind::Half)
                {
                    return true;
                }
                if (!type->elementType.empty() && typeContainsHalf(type->elementType))
                {
                    return true;
                }
                for (const UGLIR::TypeField &field : type->fields)
                {
                    if (typeContainsHalf(field.type))
                    {
                        return true;
                    }
                }
                return false;
            }

            /** Returns the SPIR-V scalar type id for a registered scalar kind, or 0 for None. */
            uint32_t getScalarTypeId(UGLIR::ScalarKind scalarKind)
            {
                switch (scalarKind)
                {
                case UGLIR::ScalarKind::Bool:
                    return getBoolTypeId();
                case UGLIR::ScalarKind::UInt:
                    return getUIntTypeId();
                case UGLIR::ScalarKind::Int:
                    return getIntTypeId();
                case UGLIR::ScalarKind::Float:
                    return getFloatTypeId();
                case UGLIR::ScalarKind::Half:
                    return getHalfTypeId();
                case UGLIR::ScalarKind::None:
                default:
                    return 0u;
                }
            }

            /** Returns a SPIR-V type id for a supported UGLIR type name. */
            uint32_t getTypeId(const std::string &typeName, const UGLIR::SourceLocation &location)
            {
                const std::string canonicalTypeName = valueTypeKeyForName(typeName);
                if (canonicalTypeName != typeName)
                {
                    return getTypeId(canonicalTypeName, location);
                }
                if (const auto existing = mTypeIdsByName.find(typeName); existing != mTypeIdsByName.end())
                {
                    return existing->second;
                }

                if (const std::optional<UGLIR::ValueTypeDescription> valueType = describeTypeName(typeName);
                    valueType.has_value() && valueType->scalarKind != UGLIR::ScalarKind::None)
                {
                    if (valueType->matrixColumns != 0u && valueType->matrixRows != 0u)
                    {
                        if (const std::optional<SPIRVMatrixShape> matrixShape = matrixShapeForRegisteredType(typeName))
                        {
                            return getMatrixTypeId(typeName, *matrixShape, location);
                        }
                        addDiagnostic(location, "unsupported matrix type \"" + typeName + "\".");
                        return getUIntTypeId();
                    }
                    if (valueType->vectorWidth > 1u)
                    {
                        return getBuiltinVectorTypeId(typeName, location);
                    }
                    return getScalarTypeId(valueType->scalarKind);
                }
                const UGLIR::Type *type = findType(typeName);
                if (type == nullptr)
                {
                    addDiagnostic(location, "unsupported UGLIR type \"" + typeName + "\".");
                    return getUIntTypeId();
                }
                switch (type->kind)
                {
                case UGLIR::TypeKind::Void:
                    return getVoidTypeId();
                case UGLIR::TypeKind::Bool:
                    return getBoolTypeId();
                case UGLIR::TypeKind::UInt:
                    return getUIntTypeId();
                case UGLIR::TypeKind::Int:
                    return getIntTypeId();
                case UGLIR::TypeKind::Float:
                    return getFloatTypeId();
                case UGLIR::TypeKind::Half:
                    return getHalfTypeId();
                case UGLIR::TypeKind::Vector:
                    return getBuiltinVectorTypeId(typeName, location);
                case UGLIR::TypeKind::Matrix:
                    if (const std::optional<SPIRVMatrixShape> matrixShape = matrixShapeForRegisteredType(typeName))
                    {
                        return getMatrixTypeId(typeName, *matrixShape, location);
                    }
                    break;
                case UGLIR::TypeKind::Array:
                    return getArrayTypeId(typeName, *type);
                case UGLIR::TypeKind::Struct:
                    return getStructTypeId(typeName, *type);
                case UGLIR::TypeKind::Buffer:
                    if (mModule.reflection.arguments.enabled)
                    {
                        return getVectorTypeIdForShape("u32", 4, location);
                    }
                    break;
                case UGLIR::TypeKind::Texture:
                case UGLIR::TypeKind::Sampler:
                    if (mModule.reflection.arguments.enabled)
                    {
                        return getUIntTypeId();
                    }
                    break;
                case UGLIR::TypeKind::Workgroup:
                    return getTypeId(type->elementType, type->sourceLocation);
                default:
                    break;
                }

                addDiagnostic(location, "unsupported UGLIR type kind for direct SPIR-V emission: \"" + typeName + "\".");
                return getUIntTypeId();
            }

            /** Returns a cached primitive SPIR-V type id, emitting it and registering aliases on first use. */
            uint32_t getOrCreatePrimitiveType(uint32_t &cachedId, spv::Op opcode, std::initializer_list<uint32_t> operands, std::initializer_list<const char *> aliases)
            {
                if (cachedId == 0u)
                {
                    cachedId = emitType(opcode, operands);
                    for (const char *alias : aliases)
                    {
                        mTypeIdsByName.emplace(alias, cachedId);
                    }
                }
                return cachedId;
            }
            uint32_t getVoidTypeId() { return getOrCreatePrimitiveType(mVoidTypeId, spv::OpTypeVoid, {}, {"void"}); }
            uint32_t getBoolTypeId() { return getOrCreatePrimitiveType(mBoolTypeId, spv::OpTypeBool, {}, {"bool"}); }
            uint32_t getUIntTypeId() { return getOrCreatePrimitiveType(mUIntTypeId, spv::OpTypeInt, {32u, 0u}, {"u32", "uint32_t", "unsigned int"}); }
            uint32_t getIntTypeId() { return getOrCreatePrimitiveType(mIntTypeId, spv::OpTypeInt, {32u, 1u}, {"i32", "int32_t"}); }
            uint32_t getFloatTypeId() { return getOrCreatePrimitiveType(mFloatTypeId, spv::OpTypeFloat, {32u}, {"f32"}); }
            uint32_t getHalfTypeId()
            {
                if (mHalfTypeId == 0u)
                {
                    mCapabilityTracker.require(spv::CapabilityFloat16);
                }
                return getOrCreatePrimitiveType(mHalfTypeId, spv::OpTypeFloat, {16u}, {"f16"});
            }

            /** Returns a SPIR-V vector type id, de-duplicated by element type id and lane count. */
            uint32_t getVectorTypeIdForShape(const std::string &scalarTypeName, uint32_t vectorWidth, const UGLIR::SourceLocation &location)
            {
                const std::string canonicalScalarTypeName = valueTypeScalarKey(scalarTypeName);
                const uint32_t elementTypeId = getTypeId(canonicalScalarTypeName, location);
                const uint64_t shapeKey = (static_cast<uint64_t>(elementTypeId) << 32u) | static_cast<uint64_t>(vectorWidth);
                if (const auto existing = mVectorTypeIdsByShape.find(shapeKey); existing != mVectorTypeIdsByShape.end())
                {
                    return existing->second;
                }
                const uint32_t vectorTypeId = emitType(spv::OpTypeVector, {elementTypeId, vectorWidth});
                mVectorTypeIdsByShape.emplace(shapeKey, vectorTypeId);
                mTypeIdsByName.emplace(vectorKeyForScalar(canonicalScalarTypeName, vectorWidth), vectorTypeId);
                return vectorTypeId;
            }

            /** Returns a vector type id for a built-in vector type spelling that may not appear in the UGLIR type table. */
            uint32_t getBuiltinVectorTypeId(const std::string &typeName, const UGLIR::SourceLocation &location)
            {
                if (const auto existing = mTypeIdsByName.find(typeName); existing != mTypeIdsByName.end())
                {
                    return existing->second;
                }
                const uint32_t vectorWidth = valueTypeVectorWidth(typeName);
                if (vectorWidth < 2u || vectorWidth > 4u)
                {
                    addDiagnostic(location, "unsupported vector type \"" + typeName + "\".");
                    return getUIntTypeId();
                }
                const UGLIR::ScalarKind scalarKind = valueTypeScalarKind(typeName);
                if (getScalarTypeId(scalarKind) == 0u)
                {
                    addDiagnostic(location, "unsupported vector scalar type for \"" + typeName + "\".");
                    return getUIntTypeId();
                }
                const uint32_t vectorTypeId = getVectorTypeIdForShape(spvScalarTypeKey(scalarKind), vectorWidth, location);
                mTypeIdsByName.emplace(typeName, vectorTypeId);
                return vectorTypeId;
            }

            /** Returns a native SPIR-V matrix type id for a UGL matrix value. */
            uint32_t getMatrixTypeId(const std::string &typeName,
                                     const SPIRVMatrixShape &matrixShape,
                                     const UGLIR::SourceLocation &location)
            {
                if (const auto existing = mTypeIdsByName.find(typeName); existing != mTypeIdsByName.end())
                {
                    return existing->second;
                }
                if (matrixShape.rowCount < 2u || matrixShape.columnCount < 2u)
                {
                    addDiagnostic(location, "direct SPIR-V matrix values require at least two rows and two columns.");
                    return getUIntTypeId();
                }
                const std::string canonicalScalarTypeName = valueTypeScalarKey(matrixShape.scalarTypeName);
                const uint32_t columnVectorTypeId = getTypeId(vectorKeyForScalar(canonicalScalarTypeName, matrixShape.rowCount), location);
                const uint64_t key = (static_cast<uint64_t>(columnVectorTypeId) << 32u) | static_cast<uint64_t>(matrixShape.columnCount);
                if (const auto existingShape = mMatrixTypeIdsByShape.find(key); existingShape != mMatrixTypeIdsByShape.end())
                {
                    mTypeIdsByName.emplace(typeName, existingShape->second);
                    return existingShape->second;
                }
                const uint32_t matrixTypeId = emitType(spv::OpTypeMatrix, {columnVectorTypeId, matrixShape.columnCount});
                mMatrixTypeIdsByShape.emplace(key, matrixTypeId);
                mTypeIdsByName.emplace(typeName, matrixTypeId);
                return matrixTypeId;
            }

            /** Interns a fixed array, decorating only its explicit buffer-layout variant. */
            uint32_t getArrayTypeIdForLayout(uint32_t elementTypeId,
                                            uint32_t elementCount,
                                            uint32_t arrayStride)
            {
                const SPIRVArrayTypeKey shapeKey{elementTypeId, elementCount, arrayStride};
                if (const auto existing = mArrayTypeIdsByShape.find(shapeKey); existing != mArrayTypeIdsByShape.end())
                {
                    return existing->second;
                }
                const uint32_t arrayTypeId = emitType(spv::OpTypeArray, {elementTypeId, getUIntConstant(elementCount)});
                if (arrayStride != 0u)
                {
                    emitDecorate(arrayTypeId, spv::DecorationArrayStride, arrayStride);
                }
                mArrayTypeIdsByShape.emplace(shapeKey, arrayTypeId);
                return arrayTypeId;
            }

            /** Returns a computation-only array type without a physical ArrayStride. */
            uint32_t getArrayTypeId(const std::string &typeName, const UGLIR::Type &type)
            {
                const auto existing = mTypeIdsByName.find(typeName);
                if (existing != mTypeIdsByName.end())
                {
                    return existing->second;
                }
                if (type.elementType.empty() || type.arrayCount == 0)
                {
                    addDiagnostic(type.sourceLocation, "array type \"" + typeName + "\" is missing an element type or element count.");
                    return getUIntTypeId();
                }
                const uint32_t elementTypeId = getTypeId(type.elementType, type.sourceLocation);
                const uint32_t arrayTypeId = getArrayTypeIdForLayout(elementTypeId, type.arrayCount, 0u);
                mTypeIdsByName.emplace(typeName, arrayTypeId);
                return arrayTypeId;
            }

            /** Returns a computation-only struct; member values never inherit buffer decorations. */
            uint32_t getStructTypeId(const std::string &typeName, const UGLIR::Type &type)
            {
                const auto existing = mTypeIdsByName.find(typeName);
                if (existing != mTypeIdsByName.end())
                {
                    return existing->second;
                }
                const uint32_t structTypeId = allocateId();
                mTypeIdsByName.emplace(typeName, structTypeId);
                std::vector<uint32_t> operands{structTypeId};
                for (const UGLIR::TypeField &field : type.fields)
                {
                    operands.push_back(getTypeId(field.type, field.sourceLocation));
                }
                mTypesConstantsGlobals.appendInstruction(spv::OpTypeStruct, operands);
                mDebugNames.appendInstructionWithString(spv::OpName, {structTypeId}, sanitizeSPIRVName(typeName));
                for (uint32_t index = 0; index < type.fields.size(); ++index)
                {
                    mDebugNames.appendInstructionWithString(spv::OpMemberName, {structTypeId, index}, sanitizeSPIRVName(type.fields[index].name));
                }
                return structTypeId;
            }

            /** Builds a buffer struct using the existing reflected ABI and nested storage types. */
            uint32_t getStorageStructTypeId(const std::string &typeName, const UGLIR::Type &type)
            {
                const uint32_t structTypeId = allocateId();
                mStorageTypeIdsByName.emplace(typeName, structTypeId);
                std::vector<uint32_t> operands{structTypeId};
                for (const UGLIR::TypeField &field : type.fields)
                {
                    operands.push_back(getStorageTypeId(field.type, field.sourceLocation));
                }
                mTypesConstantsGlobals.appendInstruction(spv::OpTypeStruct, operands);
                emitDebugName(structTypeId, "Storage_" + sanitizeSPIRVName(typeName));
                for (uint32_t index = 0; index < type.fields.size(); ++index)
                {
                    const UGLIR::TypeField &field = type.fields[index];
                    mDebugNames.appendInstructionWithString(spv::OpMemberName, {structTypeId, index}, sanitizeSPIRVName(field.name));
                    emitMemberDecorate(structTypeId, index, spv::DecorationOffset, field.offset);
                    decorateMatrixBlockMemberLayoutIfNeeded(structTypeId, index, field.type);
                }
                return structTypeId;
            }

            /**
             * Returns an explicit buffer-layout type while preserving all existing byte offsets.
             * Only structs and arrays need distinct ids; scalar, vector and matrix values share
             * their logical types because matrix memory order belongs to the containing member.
             */
            uint32_t getStorageTypeId(const std::string &typeName,
                                      const UGLIR::SourceLocation &location)
            {
                if (describeTypeName(typeName).has_value())
                {
                    return getTypeId(typeName, location);
                }
                const auto existing = mStorageTypeIdsByName.find(typeName);
                if (existing != mStorageTypeIdsByName.end())
                {
                    return existing->second;
                }
                const UGLIR::Type *type = findType(typeName);
                if (type == nullptr)
                {
                    return getTypeId(typeName, location);
                }
                if (type->kind == UGLIR::TypeKind::Struct)
                {
                    return getStorageStructTypeId(typeName, *type);
                }
                if (type->kind == UGLIR::TypeKind::Array)
                {
                    const uint32_t elementTypeId = getStorageTypeId(type->elementType, location);
                    const uint32_t arrayTypeId = getArrayTypeIdForLayout(
                        elementTypeId, type->arrayCount, getStorageLayoutArrayStride(type->elementType));
                    mStorageTypeIdsByName.emplace(typeName, arrayTypeId);
                    return arrayTypeId;
                }
                return getTypeId(typeName, location);
            }

            /** Selects the pointee representation at a memory boundary, never for an SSA value. */
            uint32_t getMemoryValueTypeId(const std::string &typeName,
                                          spv::StorageClass storageClass,
                                          const UGLIR::SourceLocation &location)
            {
                if (storageClass == spv::StorageClassUniform ||
                    storageClass == spv::StorageClassStorageBuffer || storageClass == spv::StorageClassPhysicalStorageBuffer)
                {
                    return getStorageTypeId(typeName, location);
                }
                return getTypeId(typeName, location);
            }

            /** Returns a SPIR-V pointer type id for a pointee type and storage class. */
            uint32_t getPointerTypeId(uint32_t pointeeTypeId, spv::StorageClass storageClass)
            {
                const uint64_t key = (static_cast<uint64_t>(static_cast<uint32_t>(storageClass)) << 32u) | static_cast<uint64_t>(pointeeTypeId);
                if (const auto existing = mPointerTypeIds.find(key); existing != mPointerTypeIds.end())
                {
                    return existing->second;
                }
                const uint32_t pointerTypeId = emitType(spv::OpTypePointer, {static_cast<uint32_t>(storageClass), pointeeTypeId});
                mPointerTypeIds.emplace(key, pointerTypeId);
                return pointerTypeId;
            }

            /** Returns the SPIR-V storage class used by one reflected resource variable. */
            spv::StorageClass storageClassForResource(const SPIRVResourceInfo &resource) const
            {
                if (resource.binding == nullptr)
                {
                    return spv::StorageClassUniformConstant;
                }
                if (resource.binding->kind == UGLIR::ResourceKind::StorageBuffer)
                {
                    return spv::StorageClassStorageBuffer;
                }
                if (resource.binding->kind == UGLIR::ResourceKind::UniformBuffer)
                {
                    return spv::StorageClassUniform;
                }
                return spv::StorageClassUniformConstant;
            }

            /** Decorates a SPIR-V struct type as a block once for uniform-buffer variables. */
            void decorateBlockTypeOnce(uint32_t typeId)
            {
                if (mBlockDecoratedTypeIds.insert(typeId).second)
                {
                    emitDecorate(typeId, spv::DecorationBlock);
                }
            }

            /** Returns true when a block member type is a matrix or an array of matrices. */
            bool needsMatrixBlockMemberLayout(const std::string &typeName) const
            {
                const UGLIR::Type *type = findType(typeName);
                while (type != nullptr && (type->kind == UGLIR::TypeKind::Workgroup || type->kind == UGLIR::TypeKind::Array))
                {
                    type = findType(type->elementType);
                }
                return type != nullptr && type->kind == UGLIR::TypeKind::Matrix;
            }

            /** Emits MatrixStride and RowMajor decorations for matrix-valued block members. */
            void decorateMatrixBlockMemberLayoutIfNeeded(uint32_t blockTypeId, uint32_t memberIndex, const std::string &memberTypeName)
            {
                if (!needsMatrixBlockMemberLayout(memberTypeName))
                {
                    return;
                }
                const UGLIR::Type *matrixType = findType(memberTypeName);
                while (matrixType != nullptr && matrixType->kind != UGLIR::TypeKind::Matrix)
                {
                    matrixType = findType(matrixType->elementType);
                }
                if (matrixType == nullptr)
                {
                    addDiagnostic(mModule.sourceLocation, "matrix block layout has no registered matrix type.");
                    return;
                }
                const uint32_t scalarSize = matrixType->scalarKind == UGLIR::ScalarKind::Half ? 2u : 4u;
                const uint32_t matrixStride = (matrixType->matrixColumns == 2u ? 2u : 4u) * scalarSize;
                emitMemberDecorate(blockTypeId, memberIndex, spv::DecorationMatrixStride, matrixStride);
                emitMemberDecorate(blockTypeId, memberIndex, spv::DecorationRowMajor);
            }

            /** Returns the canonical SPIR-V sampler type id. */
            uint32_t getSamplerTypeId()
            {
                if (mSamplerTypeId == 0)
                {
                    mSamplerTypeId = emitType(spv::OpTypeSampler, {});
                }
                return mSamplerTypeId;
            }

            /** Returns an image type id for a UGLIR texture resource. */
            uint32_t getImageTypeId(const UGLIR::ResourceBinding &resource)
            {
                spv::Dim dimension = spv::Dim2D;
                uint32_t arrayed = 0;
                if (resource.kind == UGLIR::ResourceKind::InputAttachment)
                {
                    dimension = spv::DimSubpassData;
                }
                else if (resource.textureDimension == UGLIR::TextureDimension::Texture2DArray)
                {
                    dimension = spv::Dim2D;
                    arrayed = 1;
                }
                else if (resource.textureDimension == UGLIR::TextureDimension::Texture3D)
                {
                    dimension = spv::Dim3D;
                }
                const uint32_t sampled = resource.kind == UGLIR::ResourceKind::StorageTexture ||
                                                 resource.kind == UGLIR::ResourceKind::InputAttachment
                                             ? 2u
                                             : 1u;
                const uint32_t depthOperand = UGLIR::isDepthTextureFormat(resource.textureFormat) ? 1u : 2u;
                const spv::ImageFormat imageFormat = resource.kind == UGLIR::ResourceKind::StorageTexture
                                                          ? spirvImageFormatForTextureFormat(resource.textureFormat)
                                                          : spv::ImageFormatUnknown;
                if (resource.kind == UGLIR::ResourceKind::StorageTexture &&
                    requiresStorageImageExtendedFormatsCapability(imageFormat))
                {
                    mCapabilityTracker.require(spv::CapabilityStorageImageExtendedFormats);
                }
                const std::optional<SPIRVImagePayloadType> payloadType = imagePayloadType(resource, describeTypeName(resource.elementType));
                if (!payloadType.has_value())
                {
                    addDiagnostic(resource.sourceLocation, "texture or image resource \"" + resource.name + "\" is missing structured payload metadata for direct SPIR-V emission.");
                    return getUIntTypeId();
                }
                const uint32_t sampledTypeId = getTypeId(spvScalarTypeKey(payloadType->sampledScalarKind), resource.sourceLocation);
                const uint64_t key =
                    (static_cast<uint64_t>(sampledTypeId) << 32u) |
                    (static_cast<uint64_t>(static_cast<uint32_t>(dimension) & 0xffu) << 24u) |
                    (static_cast<uint64_t>(depthOperand & 0x3u) << 22u) |
                    (static_cast<uint64_t>(arrayed & 0x1u) << 21u) |
                    (static_cast<uint64_t>(resource.isMultisampled ? 1u : 0u) << 20u) |
                    (static_cast<uint64_t>(sampled & 0x3u) << 18u) |
                    static_cast<uint64_t>(static_cast<uint32_t>(imageFormat) & 0x3ffffu);
                if (const auto existing = mImageTypeIds.find(key); existing != mImageTypeIds.end())
                {
                    return existing->second;
                }
                const uint32_t imageTypeId = allocateId();
                mTypesConstantsGlobals.appendInstruction(spv::OpTypeImage, {
                    imageTypeId,
                    sampledTypeId,
                    static_cast<uint32_t>(dimension),
                    depthOperand,
                    arrayed,
                    resource.isMultisampled ? 1u : 0u,
                    sampled,
                    static_cast<uint32_t>(imageFormat),
                });
                mImageTypeIds.emplace(key, imageTypeId);
                return imageTypeId;
            }

            /** Returns a sampled-image type id for one image type id. */
            uint32_t getSampledImageTypeId(uint32_t imageTypeId)
            {
                if (const auto existing = mSampledImageTypeIds.find(imageTypeId); existing != mSampledImageTypeIds.end())
                {
                    return existing->second;
                }
                const uint32_t sampledImageTypeId = emitType(spv::OpTypeSampledImage, {imageTypeId});
                mSampledImageTypeIds.emplace(imageTypeId, sampledImageTypeId);
                return sampledImageTypeId;
            }

            /** Returns a SPIR-V unsigned integer constant id. */
            uint32_t getUIntConstant(uint32_t value) { return getOrCreateScalarConstant(getUIntTypeId(), value); }

            /** Returns a SPIR-V signed integer constant id. */
            uint32_t getIntConstant(uint32_t valueBits) { return getOrCreateScalarConstant(getIntTypeId(), valueBits); }

            /** Returns a SPIR-V 32-bit floating-point constant id. */
            uint32_t getFloatConstant(const std::string &value) { return getOrCreateScalarConstant(getFloatTypeId(), parseFloatLiteralBits(value)); }

            /** Returns a SPIR-V native 16-bit floating-point constant id. */
            uint32_t getHalfConstant(const std::string &value) { return getOrCreateScalarConstant(getHalfTypeId(), parseHalfLiteralBits(value)); }

            /** Returns the canonical zero coordinate used by Vulkan subpass input attachment reads. */
            uint32_t getSubpassCoordinateZeroId(const UGLIR::SourceLocation &location)
            {
                if (mSubpassCoordinateZeroId == 0)
                {
                    mSubpassCoordinateZeroId = allocateId();
                    mTypesConstantsGlobals.appendInstruction(spv::OpConstantComposite, {
                        getTypeId(spvVectorTypeKey(UGLIR::ScalarKind::Int, 2u), location),
                        mSubpassCoordinateZeroId,
                        getIntConstant(0),
                        getIntConstant(0),
                    });
                }
                return mSubpassCoordinateZeroId;
            }

            /** Returns true when a UGLIR type is a resource alias that has no direct SPIR-V function ABI parameter. */
            bool isResourceAliasType(const std::string &typeName) const
            {
                const UGLIR::Type *type = findType(typeName);
                if (type != nullptr && mModule.reflection.arguments.enabled &&
                    (type->kind == UGLIR::TypeKind::Buffer || type->kind == UGLIR::TypeKind::Texture || type->kind == UGLIR::TypeKind::Sampler))
                {
                    return false;
                }
                if (type != nullptr &&
                    (type->kind == UGLIR::TypeKind::Resource ||
                     type->kind == UGLIR::TypeKind::Buffer ||
                     type->kind == UGLIR::TypeKind::Texture ||
                     type->kind == UGLIR::TypeKind::Sampler))
                {
                    return true;
                }
                return false;
            }

            /** Returns the canonical SPIR-V boolean constant id. */
            uint32_t getBoolConstant(bool value)
            {
                uint32_t &cachedId = value ? mTrueConstantId : mFalseConstantId;
                if (cachedId == 0u)
                {
                    cachedId = allocateId();
                    mTypesConstantsGlobals.appendInstruction(value ? spv::OpConstantTrue : spv::OpConstantFalse, {getBoolTypeId(), cachedId});
                }
                return cachedId;
            }

            /** Returns true when an lvalue expression ultimately names the requested function parameter. */
            bool expressionTargetsParameter(const UGLIR::Expression &expression, const std::string &parameterName) const
            {
                if (mModule.reflection.arguments.enabled && !expression.operands.empty())
                {
                    if (const auto *base = findType(expression.operands.front().type); base != nullptr && base->kind == UGLIR::TypeKind::Buffer &&
                        (expression.kind == UGLIR::ExpressionKind::Subscript || expression.kind == UGLIR::ExpressionKind::MemberRef))
                    {
                        return false;
                    }
                }

                if (expression.kind == UGLIR::ExpressionKind::DeclRef)
                {
                    return expression.name == parameterName;
                }
                if (expression.kind == UGLIR::ExpressionKind::ThisRef)
                {
                    return parameterName == "this";
                }
                if ((expression.kind == UGLIR::ExpressionKind::MemberRef ||
                     expression.kind == UGLIR::ExpressionKind::Subscript ||
                     expression.kind == UGLIR::ExpressionKind::Cast ||
                     expression.kind == UGLIR::ExpressionKind::Construct) &&
                    !expression.operands.empty())
                {
                    return expressionTargetsParameter(expression.operands.front(), parameterName);
                }
                return false;
            }

            /** Returns true when an expression writes to the requested parameter, optionally including writable call arguments. */
            bool expressionWritesParameter(const UGLIR::Expression &expression,
                                           const std::string &parameterName,
                                           bool includeWritableCalls = false) const
            {
                if (expression.kind == UGLIR::ExpressionKind::Store &&
                    !expression.operands.empty() &&
                    expressionTargetsParameter(expression.operands.front(), parameterName))
                {
                    return true;
                }
                if (expression.kind == UGLIR::ExpressionKind::Unary &&
                    (expression.operatorName == "++" || expression.operatorName == "--") &&
                    !expression.operands.empty() &&
                    expressionTargetsParameter(expression.operands.front(), parameterName))
                {
                    return true;
                }
                if (includeWritableCalls && expression.kind == UGLIR::ExpressionKind::Call)
                {
                    const UGLIR::Function *callee = nullptr;
                    for (const UGLIR::Function &candidate : mModule.functions)
                    {
                        if (candidate.name == expression.name)
                        {
                            callee = &candidate;
                            break;
                        }
                    }
                    if (callee != nullptr)
                    {
                        size_t parameterIndex = 0;
                        for (const UGLIR::Expression &argument : expression.operands)
                        {
                            const UGLIR::FunctionParameter *targetParameter =
                                parameterIndex < callee->parameters.size()
                                    ? &callee->parameters[parameterIndex]
                                    : nullptr;
                            ++parameterIndex;
                            if (isResourceAliasType(argument.type))
                            {
                                continue;
                            }
                            const UGLIR::Type *targetParameterType = targetParameter == nullptr ? nullptr : findType(targetParameter->type);
                            const bool targetIsArray = targetParameterType != nullptr && targetParameterType->kind == UGLIR::TypeKind::Array;
                            const bool targetMayWrite = targetParameter != nullptr &&
                                                        (targetIsArray ||
                                                         (targetParameter->isReference && !targetParameter->isConstReference) ||
                                                         targetParameter->passingMode == UGLIR::ParameterPassingMode::Out ||
                                                         targetParameter->passingMode == UGLIR::ParameterPassingMode::InOut);
                            if (targetMayWrite && expressionTargetsParameter(argument, parameterName))
                            {
                                return true;
                            }
                        }
                    }
                    if (callee == nullptr)
                    {
                        switch (expression.intrinsicCallKind)
                        {
                        case UGLIR::IntrinsicCallKind::MathSincos:
                            for (size_t index = 1u; index < expression.operands.size() && index <= 2u; ++index)
                            {
                                if (expressionTargetsParameter(expression.operands[index], parameterName))
                                {
                                    return true;
                                }
                            }
                            break;
                        case UGLIR::IntrinsicCallKind::MathModf:
                            if (expression.operands.size() > 1u &&
                                expressionTargetsParameter(expression.operands[1], parameterName))
                            {
                                return true;
                            }
                            break;
                        case UGLIR::IntrinsicCallKind::AtomicStore:
                        case UGLIR::IntrinsicCallKind::AtomicAdd:
                        case UGLIR::IntrinsicCallKind::AtomicAnd:
                        case UGLIR::IntrinsicCallKind::AtomicOr:
                        case UGLIR::IntrinsicCallKind::AtomicMin:
                        case UGLIR::IntrinsicCallKind::AtomicMax:
                        case UGLIR::IntrinsicCallKind::AtomicCompareExchange:
                            for (size_t index = 0u; index < expression.operands.size(); ++index)
                            {
                                const bool isAtomicCompareExchangeResult =
                                    expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::AtomicCompareExchange && index == 3u;
                                const bool isWritableIntrinsicOperand =
                                    index == 0u || isAtomicCompareExchangeResult;
                                if (isWritableIntrinsicOperand &&
                                    expressionTargetsParameter(expression.operands[index], parameterName))
                                {
                                    return true;
                                }
                            }
                            break;
                        case UGLIR::IntrinsicCallKind::None:
                            for (const UGLIR::Expression &argument : expression.operands)
                            {
                                if (expressionTargetsParameter(argument, parameterName))
                                {
                                    return true;
                                }
                            }
                            break;
                        default:
                            break;
                        }
                    }
                }
                for (const UGLIR::Expression &operand : expression.operands)
                {
                    if (expressionWritesParameter(operand, parameterName, includeWritableCalls))
                    {
                        return true;
                    }
                }
                return false;
            }

            /** Returns true when a function body writes to one of its parameters, optionally including writable calls. */
            bool functionWritesParameter(const UGLIR::Function &function,
                                         const std::string &parameterName,
                                         bool includeWritableCalls = false) const
            {
                bool writes = false;
                UGLIR::forEachStatementExpression(function.body, [&](const UGLIR::Expression &expression) {
                    if (!writes && expressionWritesParameter(expression, parameterName, includeWritableCalls))
                    {
                        writes = true;
                    }
                });
                return writes;
            }

            /** Returns true when any reference parameter can be written directly or through a writable helper call. */
            bool functionHasWritableReference(const UGLIR::Function &function) const
            {
                for (const UGLIR::FunctionParameter &parameter : function.parameters)
                {
                    const UGLIR::Type *parameterType = findType(parameter.type);
                    const bool isArrayParameter = parameterType != nullptr && parameterType->kind == UGLIR::TypeKind::Array;
                    if ((parameter.isReference || isArrayParameter) && functionWritesParameter(function, parameter.name, true))
                    {
                        return true;
                    }
                }
                return false;
            }

            /** Returns true when a helper parameter must be lowered as a writable function pointer. */
            bool functionParameterRequiresPointer(const UGLIR::Function &function, const UGLIR::FunctionParameter &parameter) const
            {
                if (function.isEntryPoint || isResourceAliasType(parameter.type))
                {
                    return false;
                }
                const UGLIR::Type *parameterType = findType(parameter.type);
                if (parameterType != nullptr && parameterType->kind == UGLIR::TypeKind::Array)
                {
                    return true;
                }
                if (parameter.isReference && parameter.passingMode == UGLIR::ParameterPassingMode::Value)
                {
                    return functionHasWritableReference(function);
                }
                if (parameter.isReference && !parameter.isConstReference)
                {
                    if (parameter.passingMode == UGLIR::ParameterPassingMode::Out ||
                        parameter.passingMode == UGLIR::ParameterPassingMode::InOut)
                    {
                        return true;
                    }
                    return functionWritesParameter(function, parameter.name);
                }
                return false;
            }

            /** Registers all UGLIR function ids and SPIR-V function type records before emitting bodies. */
            void registerFunctionSignatures()
            {
                for (const UGLIR::Function &function : mModule.functions)
                {
                    if (mFunctionsByName.find(function.name) != mFunctionsByName.end())
                    {
                        continue;
                    }

                    SPIRVFunctionInfo info;
                    info.function = &function;
                    info.functionId = allocateId();
                    info.returnTypeId = function.isEntryPoint ? getVoidTypeId() : getTypeId(function.returnType, function.sourceLocation);
                    std::vector<uint32_t> parameterTypeIds;
                    if (!function.isEntryPoint)
                    {
                        for (const UGLIR::FunctionParameter &parameter : function.parameters)
                        {
                            if (isResourceAliasType(parameter.type))
                            {
                                continue;
                            }
                            const bool parameterIsPointer = functionParameterRequiresPointer(function, parameter);
                            const uint32_t parameterTypeId = parameterIsPointer
                                                                 ? getPointerTypeId(getTypeId(parameter.type, parameter.sourceLocation), spv::StorageClassFunction)
                                                                 : getTypeId(parameter.type, parameter.sourceLocation);
                            info.parameterIsPointer.push_back(parameterIsPointer);
                            info.parameterTypeIds.push_back(parameterTypeId);
                            parameterTypeIds.push_back(parameterTypeId);
                        }
                    }
                    std::vector<uint32_t> key;
                    key.reserve(1u + parameterTypeIds.size());
                    key.push_back(info.returnTypeId);
                    key.insert(key.end(), parameterTypeIds.begin(), parameterTypeIds.end());
                    const auto existingFunctionType = mFunctionTypeIds.find(key);
                    if (existingFunctionType != mFunctionTypeIds.end())
                    {
                        info.functionTypeId = existingFunctionType->second;
                    }
                    else
                    {
                        info.functionTypeId = allocateId();
                        std::vector<uint32_t> functionTypeOperands{info.functionTypeId, info.returnTypeId};
                        functionTypeOperands.insert(functionTypeOperands.end(), parameterTypeIds.begin(), parameterTypeIds.end());
                        mTypesConstantsGlobals.appendInstruction(spv::OpTypeFunction, functionTypeOperands);
                        mFunctionTypeIds.emplace(std::move(key), info.functionTypeId);
                    }
                    mFunctionsByName.emplace(function.name, info);
                    mDebugNames.appendInstructionWithString(spv::OpName, {info.functionId}, function.isEntryPoint ? UGLIR::entryPointNameForEntryKind(function.entryKind) : sanitizeSPIRVName(function.name));
                    if (function.isEntryPoint)
                    {
                        mEntryPointFunctionId = info.functionId;
                    }
                }
            }

            /** Declares the internal uvec2 push root and the fixed word layout shared with generated host code. */
            void buildArgumentRoot()
            {
                const auto &location = mModule.sourceLocation;
                const uint32_t addressType = getVectorTypeIdForShape("u32", 2, location);
                const uint32_t pushType = emitType(spv::OpTypeStruct, {addressType});
                emitMemberDecorate(pushType, 0u, spv::DecorationOffset, 0u);
                decorateBlockTypeOnce(pushType);
                mArgumentPushConstantId = emitVariable(mTypesConstantsGlobals, pushType, spv::StorageClassPushConstant, "__ugl_args_root");
                const uint32_t wordsType = getArrayTypeIdForLayout(getUIntTypeId(), mModule.reflection.arguments.byteSize / 4u, 4u);
                mArgumentRootTypeId = emitType(spv::OpTypeStruct, {wordsType});
                emitMemberDecorate(mArgumentRootTypeId, 0u, spv::DecorationOffset, 0u);
                emitMemberDecorate(mArgumentRootTypeId, 0u, spv::DecorationNonWritable);
                decorateBlockTypeOnce(mArgumentRootTypeId);
            }

            /** Loads the root once in the function entry block so it dominates every argument access. */
            void emitArgumentRootLoad(SPIRVFunctionContext &context)
            {
                const uint32_t addressType = getVectorTypeIdForShape("u32", 2, mModule.sourceLocation);
                const uint32_t pushPointer = getPointerTypeId(addressType, spv::StorageClassPushConstant);
                const uint32_t pointer = emitResult(context, spv::OpAccessChain, pushPointer, {mArgumentPushConstantId, getUIntConstant(0u)});
                const uint32_t address = emitResult(context, spv::OpLoad, addressType, {pointer});
                const uint32_t rootPointer = getPointerTypeId(mArgumentRootTypeId, spv::StorageClassPhysicalStorageBuffer);
                context.argumentRootPointerId = emitResult(context, spv::OpBitcast, rootPointer, {address});
            }

            /** Loads one encoded 32-bit word without introducing Int64 or scalar-block-layout requirements. */
            uint32_t emitArgumentWord(SPIRVFunctionContext &context, uint32_t wordOffset)
            {
                const uint32_t pointerType = getPointerTypeId(getUIntTypeId(), spv::StorageClassPhysicalStorageBuffer);
                const uint32_t pointer = emitResult(context, spv::OpAccessChain, pointerType, {context.argumentRootPointerId, getUIntConstant(0u), getUIntConstant(wordOffset)});
                return emitResult(context, spv::OpLoad, getUIntTypeId(), {pointer, static_cast<uint32_t>(spv::MemoryAccessAlignedMask), 4u});
            }

            /** Reconstructs one ordinary value or four-word resource handle from the compiler-owned layout. */
            SPIRVValue emitArgumentValue(SPIRVFunctionContext &context, const std::string &typeName, const std::string &path)
            {
                const auto &location = mModule.sourceLocation;
                for (const auto &resource : mModule.reflection.resources)
                {
                    if (resource.name == path)
                    {
                        if ((resource.kind == UGLIR::ResourceKind::Texture || resource.kind == UGLIR::ResourceKind::StorageTexture ||
                             resource.kind == UGLIR::ResourceKind::Sampler) &&
                            !UGLIR::isBindlessTextureHandleBufferResource(resource))
                        {
                            return makeValue(emitArgumentWord(context, resource.argumentAddressOffset / 4), typeName, location);
                        }
                        const auto vectorType = spvVectorTypeKey(UGLIR::ScalarKind::UInt, 4);
                        const auto value = emitVectorValueFromComponents(context, vectorType,
                            {emitArgumentWord(context, resource.argumentAddressOffset / 4),
                             emitArgumentWord(context, resource.argumentAddressOffset / 4 + 1),
                             emitArgumentWord(context, resource.argumentLengthOffset / 4),
                             emitArgumentWord(context, resource.argumentLengthOffset / 4 + 1)}, location);
                        return makeValue(value.id, findType(typeName) != nullptr ? typeName : vectorType, location);
                    }
                }
                for (const auto &field : mModule.reflection.arguments.values)
                {
                    if (field.path == path)
                    {
                        const auto shape = describeTypeName(typeName);
                        if (!shape)
                        {
                            addDiagnostic(location, "Args field has no scalar representation: " + path);
                            return {};
                        }
                        const auto scalarType = spvScalarTypeKey(shape->scalarKind);
                        std::vector<uint32_t> components;
                        for (uint32_t lane = 0; lane < field.scalarCount; ++lane)
                        {
                            const auto word = emitArgumentWord(context, field.offset / 4 + lane);
                            auto component = word;
                            if (shape->scalarKind == UGLIR::ScalarKind::Bool)
                            {
                                component = emitResult(context, spv::OpINotEqual, getBoolTypeId(), {word, getUIntConstant(0u)});
                            }
                            else if (shape->scalarKind == UGLIR::ScalarKind::Half)
                            {
                                const auto unpacked = emitGLSLExtInst(context, spvVectorTypeKey(UGLIR::ScalarKind::Float, 2), GLSLstd450UnpackHalf2x16,
                                    {makeValue(word, "u32", location)}, location);
                                const uint32_t first = emitResult(context, spv::OpCompositeExtract, getFloatTypeId(), {unpacked.id, 0u});
                                component = emitResult(context, spv::OpFConvert, getHalfTypeId(), {first});
                            }
                            else if (shape->scalarKind != UGLIR::ScalarKind::UInt)
                            {
                                component = emitResult(context, spv::OpBitcast, getTypeId(scalarType, location), {word});
                            }
                            components.push_back(component);
                        }
                        if (shape->matrixColumns != 0)
                        {
                            std::vector<SPIRVValue> rows;
                            for (uint32_t row = 0; row < shape->matrixRows; ++row)
                            {
                                const auto begin = components.begin() + row * shape->matrixColumns;
                                rows.push_back(emitVectorValueFromComponents(context,
                                    spvVectorTypeKey(shape->scalarKind, shape->matrixColumns),
                                    std::vector<uint32_t>(begin, begin + shape->matrixColumns), location));
                            }
                            return emitMatrixValueFromRows(context, typeName, rows, location);
                        }
                        if (components.size() == 1)
                        {
                            return makeValue(components[0], typeName, location);
                        }
                        return emitVectorValueFromComponents(context, typeName, components, location);
                    }
                }
                const auto *type = findType(typeName);
                if (type == nullptr)
                {
                    addDiagnostic(location, "Missing Args type " + typeName);
                    return {};
                }
                if (type->kind == UGLIR::TypeKind::Resource && !type->elementType.empty())
                {
                    return emitArgumentValue(context, type->elementType, path);
                }
                std::vector<uint32_t> elementIds;
                if (type->kind == UGLIR::TypeKind::Array)
                {
                    for (uint32_t index = 0; index < type->arrayCount; ++index)
                    {
                        elementIds.push_back(emitArgumentValue(context, type->elementType, path + "[" + std::to_string(index) + "]").id);
                    }
                }
                else
                {
                    for (const auto &field : type->fields)
                    {
                        elementIds.push_back(emitArgumentValue(context, field.type, path + "." + field.name).id);
                    }
                }
                return makeValue(emitResultVec(context, spv::OpCompositeConstruct, getTypeId(typeName, location), elementIds), typeName, location);
            }

            /** Identifies either a direct reflected buffer or a buffer handle held in an ordinary value. */
            bool isArgumentBufferExpression(const SPIRVFunctionContext &context, const UGLIR::Expression &expression) const
            {
                if (const auto *resource = findResourceForExpression(context, expression))
                {
                    return resource->binding->kind == UGLIR::ResourceKind::StorageBuffer || resource->binding->kind == UGLIR::ResourceKind::UniformBuffer;
                }
                const auto *type = findType(expression.type);
                return type != nullptr && type->kind == UGLIR::TypeKind::Buffer;
            }

            /** Uses the largest stored scalar component alignment, including two-byte half elements. */
            uint32_t argumentMemoryAlignment(const std::string &typeName) const
            {
                if (const auto shape = describeTypeName(typeName))
                {
                    return shape->scalarKind == UGLIR::ScalarKind::Half ? 2u : 4u;
                }
                const auto *type = findType(typeName);
                if (type == nullptr)
                {
                    return 4;
                }
                if (type->kind == UGLIR::TypeKind::Array)
                {
                    return argumentMemoryAlignment(type->elementType);
                }
                uint32_t alignment = 1;
                for (const auto &field : type->fields)
                {
                    alignment = std::max(alignment, argumentMemoryAlignment(field.type));
                }
                return alignment;
            }

            /** Addresses an existing uniform/storage element through its captured BDA handle and original element layout. */
            SPIRVValue emitArgumentBufferPointer(SPIRVFunctionContext &context, const UGLIR::Expression &expression, uint32_t index)
            {
                const auto &location = expression.sourceLocation;
                const auto *resource = findResourceForExpression(context, expression);
                const auto *type = findType(expression.type);
                const bool hasBinding = resource != nullptr && resource->binding != nullptr;
                if (!hasBinding && type == nullptr)
                {
                    return failValue(location, "unable to resolve argument buffer type \"" + expression.type + "\".");
                }
                const auto elementName = hasBinding ? resource->binding->elementType : type->elementType;
                const auto value = hasBinding ? emitArgumentValue(context, expression.type, resource->binding->name) : emitRValue(context, expression);
                const uint32_t address = emitResult(context, spv::OpVectorShuffle, getVectorTypeIdForShape("u32", 2, location), {value.id, value.id, 0u, 1u});
                const uint32_t elementType = getStorageTypeId(elementName, location);
                const bool readOnly = hasBinding ? resource->binding->effectiveAccessMode() == UGLIR::AccessMode::Read : type->accessMode == UGLIR::AccessMode::Read;
                const uint64_t blockKey = (uint64_t(elementType) << 1) | uint64_t(readOnly);
                uint32_t blockType = 0;
                if (const auto found = mArgumentBufferBlockTypeIds.find(blockKey); found != mArgumentBufferBlockTypeIds.end())
                {
                    blockType = found->second;
                }
                else
                {
                    const uint32_t arrayType = emitType(spv::OpTypeRuntimeArray, {elementType});
                    emitDecorate(arrayType, spv::DecorationArrayStride, getStorageLayoutArrayStride(elementName));
                    blockType = emitType(spv::OpTypeStruct, {arrayType});
                    emitMemberDecorate(blockType, 0u, spv::DecorationOffset, 0u);
                    if (readOnly)
                    {
                        emitMemberDecorate(blockType, 0u, spv::DecorationNonWritable);
                    }
                    decorateMatrixBlockMemberLayoutIfNeeded(blockType, 0u, elementName);
                    decorateBlockTypeOnce(blockType);
                    mArgumentBufferBlockTypeIds.emplace(blockKey, blockType);
                }
                const uint32_t base = emitResult(context, spv::OpBitcast, getPointerTypeId(blockType, spv::StorageClassPhysicalStorageBuffer), {address});
                const uint32_t pointer = emitResult(context, spv::OpAccessChain, getPointerTypeId(elementType, spv::StorageClassPhysicalStorageBuffer), {base, getUIntConstant(0u), index});
                return makePointerValue(pointer, elementName, spv::StorageClassPhysicalStorageBuffer, location, false);
            }

            /** Builds SPIR-V storage buffer globals from UGLIR reflection resources. */
            void buildResources()
            {
                for (const UGLIR::ResourceBinding &resource : mModule.reflection.resources)
                {
                    if (mModule.reflection.arguments.enabled && resource.kind != UGLIR::ResourceKind::InputAttachment)
                    {
                        if (typeContainsHalf(resource.elementType))
                        {
                            mCapabilityTracker.require(spv::CapabilityStorageBuffer16BitAccess);
                        }
                        if (resource.kind == UGLIR::ResourceKind::Texture || resource.kind == UGLIR::ResourceKind::StorageTexture ||
                            resource.kind == UGLIR::ResourceKind::Sampler)
                        {
                            const SPIRVResourceInfo *existing = nullptr;
                            for (const auto &[name, candidate] : mResourcesByUGLIRName)
                            {
                                if (candidate.binding->argumentType == resource.argumentType)
                                {
                                    existing = &candidate;
                                    break;
                                }
                            }
                            if (existing != nullptr)
                            {
                                auto alias = *existing;
                                alias.binding = &resource;
                                mResourcesByUGLIRName.emplace(resource.name, std::move(alias));
                            }
                            else
                            {
                                buildOpaqueResource(resource);
                            }
                        }
                        else
                        {
                            mResourcesByUGLIRName.emplace(resource.name, makeResourceInfo(resource));
                        }
                        continue;
                    }
                    declareBufferCapabilities(resource);
                    switch (resource.kind)
                    {
                    case UGLIR::ResourceKind::Texture:
                    case UGLIR::ResourceKind::StorageTexture:
                    case UGLIR::ResourceKind::Sampler:
                    case UGLIR::ResourceKind::InputAttachment:
                        buildOpaqueResource(resource);
                        break;
                    case UGLIR::ResourceKind::UniformBuffer:
                        buildUniformResource(resource);
                        break;
                    case UGLIR::ResourceKind::StorageBuffer:
                        buildStorageResource(resource);
                        break;
                    default:
                        addDiagnostic(resource.sourceLocation,
                            "unsupported resource kind for direct SPIR-V emission.");
                        break;
                    }
                }
            }

            /** Declares existing half-storage capabilities independently of aggregate layout. */
            void declareBufferCapabilities(const UGLIR::ResourceBinding &resource)
            {
                if (!typeContainsHalf(resource.elementType))
                {
                    return;
                }
                if (resource.kind == UGLIR::ResourceKind::StorageBuffer)
                {
                    mCapabilityTracker.require(spv::CapabilityStorageBuffer16BitAccess);
                }
                if (resource.kind == UGLIR::ResourceKind::UniformBuffer)
                {
                    mCapabilityTracker.require(spv::CapabilityUniformAndStorageBuffer16BitAccess);
                }
            }

            /** Creates compiler-owned metadata borrowing one immutable reflection resource. */
            SPIRVResourceInfo makeResourceInfo(const UGLIR::ResourceBinding &resource) const
            {
                SPIRVResourceInfo resourceInfo;
                resourceInfo.binding = &resource;
                resourceInfo.variableName = sanitizeSPIRVName(resource.name);
                return resourceInfo;
            }

            /** Publishes descriptor decorations and transfers metadata into the resource table. */
            void registerResourceVariable(SPIRVResourceInfo resourceInfo)
            {
                const UGLIR::ResourceBinding &resource = *resourceInfo.binding;
                const bool useArgumentTableBinding = mModule.reflection.arguments.enabled && resource.kind != UGLIR::ResourceKind::InputAttachment;
                emitDecorate(resourceInfo.variableId, spv::DecorationDescriptorSet, useArgumentTableBinding ? 0u : resource.bindGroupIndex);
                emitDecorate(resourceInfo.variableId, spv::DecorationBinding, useArgumentTableBinding ? resource.argumentTableBinding : resource.bindingIndex);
                emitDebugName(resourceInfo.variableId, resourceInfo.variableName);
                mResourcesByUGLIRName.emplace(resource.name, std::move(resourceInfo));
            }

            /** Builds a texture, sampler or input-attachment descriptor without a buffer layout. */
            void buildOpaqueResource(const UGLIR::ResourceBinding &resource)
            {
                SPIRVResourceInfo resourceInfo = makeResourceInfo(resource);
                resourceInfo.objectTypeId = resource.kind == UGLIR::ResourceKind::Sampler ? getSamplerTypeId() : getImageTypeId(resource);
                uint32_t variableTypeId = resourceInfo.objectTypeId;
                if ((mModule.reflection.arguments.enabled && resource.kind != UGLIR::ResourceKind::InputAttachment) ||
                    (resource.kind == UGLIR::ResourceKind::Texture && resource.arrayCount > 1u))
                {
                    mCapabilityTracker.require(spv::CapabilityRuntimeDescriptorArray);
                    variableTypeId = emitType(spv::OpTypeRuntimeArray, {resourceInfo.objectTypeId});
                    resourceInfo.isObjectArray = true;
                    resourceInfo.elementPointerTypeId = getPointerTypeId(resourceInfo.objectTypeId, spv::StorageClassUniformConstant);
                }
                resourceInfo.variableId = emitVariable(mTypesConstantsGlobals, variableTypeId, spv::StorageClassUniformConstant);
                if (resource.kind == UGLIR::ResourceKind::InputAttachment)
                {
                    mCapabilityTracker.require(spv::CapabilityInputAttachment);
                    emitDecorate(resourceInfo.variableId, spv::DecorationInputAttachmentIndex, resource.inputAttachmentIndex);
                }
                registerResourceVariable(std::move(resourceInfo));
            }

            /** Returns the reusable Uniform block wrapper around an explicit-layout element. */
            uint32_t getUniformBlockTypeId(const UGLIR::ResourceBinding &resource, uint32_t elementTypeId)
            {
                if (const auto existing = mUniformBlockTypeIdsByElementType.find(elementTypeId); existing != mUniformBlockTypeIdsByElementType.end())
                {
                    return existing->second;
                }
                const uint32_t blockTypeId = emitType(spv::OpTypeStruct, {elementTypeId});
                emitDebugName(blockTypeId, "UniformBlock_" + sanitizeSPIRVName(resource.elementType));
                emitMemberDecorate(blockTypeId, 0u, spv::DecorationOffset, 0u);
                decorateMatrixBlockMemberLayoutIfNeeded(blockTypeId, 0u, resource.elementType);
                decorateBlockTypeOnce(blockTypeId);
                mUniformBlockTypeIdsByElementType.emplace(elementTypeId, blockTypeId);
                return blockTypeId;
            }

            /** Builds a Uniform resource with the original host ABI and a separate value type. */
            void buildUniformResource(const UGLIR::ResourceBinding &resource)
            {
                if (findType(resource.elementType) == nullptr)
                {
                    addDiagnostic(resource.sourceLocation, "UniformBuffer direct SPIR-V emission requires a known element type.");
                    return;
                }
                SPIRVResourceInfo resourceInfo = makeResourceInfo(resource);
                resourceInfo.elementTypeId = getStorageTypeId(resource.elementType, resource.sourceLocation);
                resourceInfo.blockTypeId = getUniformBlockTypeId(resource, resourceInfo.elementTypeId);
                resourceInfo.elementPointerTypeId = getPointerTypeId(resourceInfo.elementTypeId, spv::StorageClassUniform);
                resourceInfo.variableId = emitVariable(mTypesConstantsGlobals, resourceInfo.blockTypeId, spv::StorageClassUniform);
                registerResourceVariable(std::move(resourceInfo));
            }

            /** Builds a runtime-array buffer using only reflected strides and member offsets. */
            void buildStorageResource(const UGLIR::ResourceBinding &resource)
            {
                SPIRVResourceInfo resourceInfo = makeResourceInfo(resource);
                resourceInfo.elementTypeId = getStorageTypeId(resource.elementType, resource.sourceLocation);
                const uint32_t runtimeArrayTypeId = emitType(spv::OpTypeRuntimeArray, {resourceInfo.elementTypeId});
                resourceInfo.blockTypeId = emitType(spv::OpTypeStruct, {runtimeArrayTypeId});
                resourceInfo.elementPointerTypeId = getPointerTypeId(resourceInfo.elementTypeId, spv::StorageClassStorageBuffer);
                resourceInfo.variableId = emitVariable(mTypesConstantsGlobals, resourceInfo.blockTypeId, spv::StorageClassStorageBuffer);
                emitDecorate(runtimeArrayTypeId, spv::DecorationArrayStride, getStorageLayoutArrayStride(resource.elementType));
                emitMemberDecorate(resourceInfo.blockTypeId, 0u, spv::DecorationOffset, 0u);
                decorateMatrixBlockMemberLayoutIfNeeded(resourceInfo.blockTypeId, 0u, resource.elementType);
                decorateBlockTypeOnce(resourceInfo.blockTypeId);
                if (resource.effectiveAccessMode() == UGLIR::AccessMode::Read)
                {
                    emitMemberDecorate(resourceInfo.blockTypeId, 0u, spv::DecorationNonWritable);
                }
                registerResourceVariable(std::move(resourceInfo));
            }

            /** Builds the SPIR-V entry point, execution modes, and stage interface variables. */
            void buildEntryInterface(const UGLIR::Function &entryFunction)
            {
                if (entryFunction.stage == UGLIR::ShaderStage::Compute)
                {
                    buildComputeEntryInterface(entryFunction);
                    return;
                }
                buildRasterStageInterfaceVariables();
                if (entryFunction.stage == UGLIR::ShaderStage::Fragment)
                {
                    buildFragmentExecutionModes();
                }
            }

            /** Declares one compute entry builtin, preserving the existing semantic contract. */
            void declareComputeEntryBuiltin(const UGLIR::FunctionParameter &parameter)
            {
                if (parameter.semanticKind == UGLIR::BuiltinSemanticKind::None || getComputeBuiltinVariableId(parameter) != 0u)
                {
                    return;
                }
                addDiagnostic(parameter.sourceLocation,
                              "unsupported compute entry semantic \"" +
                                  UGLIR::semanticDisplayName(parameter.semanticKind, parameter.semanticIndex) +
                                  "\" for direct SPIR-V emission.");
            }

            /** Declares compute inputs and LocalSize before emitting their function uses. */
            void buildComputeEntryInterface(const UGLIR::Function &entryFunction)
            {
                for (const UGLIR::FunctionParameter &parameter : entryFunction.parameters)
                {
                    declareComputeEntryBuiltin(parameter);
                }
                if (moduleUsesWaveIntrinsics())
                {
                    getSubgroupBuiltinVariableId(false);
                    getSubgroupBuiltinVariableId(true);
                }
                mExecutionModes.appendInstruction(spv::OpExecutionMode, {
                    mEntryPointFunctionId,
                    static_cast<uint32_t>(spv::ExecutionModeLocalSize),
                    entryFunction.workgroupSize[0],
                    entryFunction.workgroupSize[1],
                    entryFunction.workgroupSize[2],
                });
            }

            /** Preserves fragment origin and explicit-depth execution modes. */
            void buildFragmentExecutionModes()
            {
                mExecutionModes.appendInstruction(spv::OpExecutionMode, {
                    mEntryPointFunctionId,
                    static_cast<uint32_t>(spv::ExecutionModeOriginUpperLeft),
                });
                for (const UGLIR::StageIOBinding &binding : mModule.reflection.stageOutputs)
                {
                    if (binding.semanticKind == UGLIR::BuiltinSemanticKind::Depth)
                    {
                        mExecutionModes.appendInstruction(spv::OpExecutionMode, {
                            mEntryPointFunctionId,
                            static_cast<uint32_t>(spv::ExecutionModeDepthReplacing),
                        });
                        if (binding.depthWritePattern == UGLIR::DepthWritePattern::Less)
                        {
                            mExecutionModes.appendInstruction(spv::OpExecutionMode, {
                                mEntryPointFunctionId,
                                static_cast<uint32_t>(spv::ExecutionModeDepthLess),
                            });
                        }
                        else if (binding.depthWritePattern == UGLIR::DepthWritePattern::Greater)
                        {
                            mExecutionModes.appendInstruction(spv::OpExecutionMode, {
                                mEntryPointFunctionId,
                                static_cast<uint32_t>(spv::ExecutionModeDepthGreater),
                            });
                        }
                        return;
                    }
                }
            }

            /**
             * Collects each declared global exactly once for the SPIR-V 1.4 interface.
             * The specification permits this superset of the entry's static call tree.
             * Function-local OpVariable instructions live in function bodies, not this section.
             */
            std::vector<uint32_t> collectEntryPointGlobalVariables() const
            {
                // SPIR-V binary instructions encode word count in the high 16 bits and
                // opcode in the low 16 bits; OpVariable's result id is its second operand.
                constexpr uint32_t instructionWordCountShift = 16u;
                constexpr uint32_t instructionOpcodeMask = 0xffffu;
                constexpr size_t variableResultIdWordOffset = 2u;
                std::vector<uint32_t> globalVariables;
                const std::vector<uint32_t> &words = mTypesConstantsGlobals.words();
                size_t wordOffset = 0;
                while (wordOffset < words.size())
                {
                    const uint32_t instructionHeader = words[wordOffset];
                    const uint32_t opcode = instructionHeader & instructionOpcodeMask;
                    if (opcode == static_cast<uint32_t>(spv::OpVariable))
                    {
                        globalVariables.push_back(words[wordOffset + variableResultIdWordOffset]);
                    }
                    wordOffset += instructionHeader >> instructionWordCountShift;
                }
                return globalVariables;
            }

            /** Emits the entry only after late-declared Workgroup and Private globals are known. */
            void emitEntryPoint(const UGLIR::Function &entryFunction)
            {
                const std::vector<uint32_t> interfaceIds = collectEntryPointGlobalVariables();
                mEntryPoints.appendInstructionWithString(spv::OpEntryPoint, {
                    static_cast<uint32_t>(executionModelForStage(entryFunction.stage)),
                    mEntryPointFunctionId,
                }, UGLIR::entryPointNameForEntryKind(entryFunction.entryKind), interfaceIds);
            }

            /** Builds declared SPIR-V input and output variables for vertex/fragment stages. */
            void buildRasterStageInterfaceVariables()
            {
                for (const UGLIR::StageIOBinding &binding : mModule.reflection.stageInputs)
                {
                    addStageIOVariable(binding, spv::StorageClassInput);
                }
                if (moduleUsesDrawInfoBuiltins())
                {
                    ensureInstanceIdInputVariable(mModule.sourceLocation);
                }
                for (const UGLIR::StageIOBinding &binding : mModule.reflection.stageOutputs)
                {
                    addStageIOVariable(binding, spv::StorageClassOutput);
                }
            }

            /** Returns true when the entry ABI needs DrawEntityID or DrawEntityInstanceID decoding. */
            bool moduleUsesDrawInfoBuiltins() const
            {
                for (const UGLIR::StageIOBinding &binding : mModule.reflection.stageInputs)
                {
                    if (binding.semanticKind == UGLIR::BuiltinSemanticKind::DrawEntityID ||
                        binding.semanticKind == UGLIR::BuiltinSemanticKind::DrawEntityInstanceID)
                    {
                        return true;
                    }
                }
                return false;
            }

            /** Returns true when any reachable UGLIR expression uses a wave/subgroup intrinsic. */
            bool moduleUsesWaveIntrinsics() const
            {
                bool usesWave = false;
                for (const UGLIR::Function &function : mModule.functions)
                {
                    UGLIR::forEachStatementExpression(function.body, [&](const UGLIR::Expression &expression) {
                        if (!usesWave && expression.kind == UGLIR::ExpressionKind::Call && isWaveIntrinsicCallKind(expression.intrinsicCallKind))
                        {
                            usesWave = true;
                        }
                    });
                    if (usesWave)
                    {
                        return true;
                    }
                }
                return false;
            }

            /** Ensures a vertex InstanceIndex input exists for DrawInfo command-parameter decoding. */
            uint32_t ensureInstanceIdInputVariable(const UGLIR::SourceLocation &)
            {
                if (mInstanceIdVariableId != 0)
                {
                    return mInstanceIdVariableId;
                }
                for (const SPIRVStageIOInfo &stageIO : mStageIOVariables)
                {
                    if (stageIO.storageClass == spv::StorageClassInput &&
                        stageIO.binding != nullptr &&
                        stageIO.binding->semanticKind == UGLIR::BuiltinSemanticKind::InstanceID)
                    {
                        mInstanceIdVariableId = stageIO.variableId;
                        return mInstanceIdVariableId;
                    }
                }
                const uint32_t variableId = getOrCreateBuiltinInputVariable(mInstanceIdVariableId, getUIntTypeId(), spv::BuiltInInstanceIndex, "gl_InstanceIndex");
                return variableId;
            }

            /** Adds one SPIR-V stage input or output variable from UGLIR reflection. */
            void addStageIOVariable(const UGLIR::StageIOBinding &binding, spv::StorageClass storageClass)
            {
                if (binding.semanticKind == UGLIR::BuiltinSemanticKind::StageInput ||
                    binding.semanticKind == UGLIR::BuiltinSemanticKind::PixelLocalInput ||
                    binding.semanticKind == UGLIR::BuiltinSemanticKind::PixelLocalDepth ||
                    binding.semanticKind == UGLIR::BuiltinSemanticKind::DrawEntityID ||
                    binding.semanticKind == UGLIR::BuiltinSemanticKind::DrawEntityInstanceID ||
                    binding.semanticKind == UGLIR::BuiltinSemanticKind::VertexInput)
                {
                    return;
                }
                if (storageClass == spv::StorageClassInput &&
                    binding.semanticKind == UGLIR::BuiltinSemanticKind::Depth)
                {
                    return;
                }
                if (storageClass == spv::StorageClassInput &&
                    mModule.reflection.entryKind == UGLIR::ShaderEntryKind::PixelLocal &&
                    (binding.semanticKind == UGLIR::BuiltinSemanticKind::PixelLocalColor ||
                     binding.semanticKind == UGLIR::BuiltinSemanticKind::Color))
                {
                    return;
                }
                const std::string valueTypeName = stageIOABITypeName(binding, storageClass);
                if (valueTypeContainsHalf(valueTypeName))
                {
                    mCapabilityTracker.require(spv::CapabilityStorageInputOutput16);
                }
                const uint32_t typeId = getTypeId(valueTypeName, binding.sourceLocation);
                const uint32_t pointerTypeId = getPointerTypeId(typeId, storageClass);
                const uint32_t variableId = emitVariable(mTypesConstantsGlobals, typeId, storageClass, sanitizeSPIRVName(binding.name));
                decorateStageIOVariable(binding, storageClass, variableId);
                mStageIOVariables.push_back(SPIRVStageIOInfo{
                    .binding = &binding,
                    .variableId = variableId,
                    .pointerTypeId = pointerTypeId,
                    .storageClass = storageClass,
                    .valueTypeName = valueTypeName,
                });
            }

            /** Adds SPIR-V BuiltIn or Location decorations for one stage IO variable. */
            void decorateStageIOVariable(const UGLIR::StageIOBinding &binding, spv::StorageClass storageClass, uint32_t variableId)
            {
                if (binding.semanticKind == UGLIR::BuiltinSemanticKind::Position)
                {
                    const spv::BuiltIn builtIn = storageClass == spv::StorageClassInput && mModule.reflection.stage == UGLIR::ShaderStage::Fragment
                                                     ? spv::BuiltInFragCoord
                                                     : spv::BuiltInPosition;
                    emitDecorate(variableId, spv::DecorationBuiltIn, static_cast<uint32_t>(builtIn));
                    return;
                }
                static constexpr std::array<StageIOBuiltinRule, 8> kStageIOBuiltins{{
                    {UGLIR::BuiltinSemanticKind::VertexID, spv::BuiltInVertexIndex, false},
                    {UGLIR::BuiltinSemanticKind::InstanceID, spv::BuiltInInstanceIndex, false},
                    {UGLIR::BuiltinSemanticKind::PixelCoord, spv::BuiltInFragCoord, false},
                    {UGLIR::BuiltinSemanticKind::SampleIndex, spv::BuiltInSampleId, false},
                    {UGLIR::BuiltinSemanticKind::PrimitiveID, spv::BuiltInPrimitiveId, true},
                    {UGLIR::BuiltinSemanticKind::Barycentrics, spv::BuiltInBaryCoordKHR, false},
                    {UGLIR::BuiltinSemanticKind::ClipDistance, spv::BuiltInClipDistance, false},
                    {UGLIR::BuiltinSemanticKind::Depth, spv::BuiltInFragDepth, false},
                }};
                for (const StageIOBuiltinRule &rule : kStageIOBuiltins)
                {
                    if (rule.semanticKind != binding.semanticKind)
                    {
                        continue;
                    }
                    if (binding.semanticKind == UGLIR::BuiltinSemanticKind::PrimitiveID)
                    {
                        mCapabilityTracker.require(spv::CapabilityTessellation);
                    }
                    else if (binding.semanticKind == UGLIR::BuiltinSemanticKind::SampleIndex)
                    {
                        mCapabilityTracker.require(spv::CapabilitySampleRateShading);
                    }
                    else if (binding.semanticKind == UGLIR::BuiltinSemanticKind::Barycentrics)
                    {
                        mCapabilityTracker.require(spv::CapabilityFragmentBarycentricKHR);
                    }
                    else if (binding.semanticKind == UGLIR::BuiltinSemanticKind::ClipDistance)
                    {
                        mCapabilityTracker.require(spv::CapabilityClipDistance);
                    }
                    emitDecorate(variableId, spv::DecorationBuiltIn, static_cast<uint32_t>(rule.builtIn));
                    if (rule.flatDecoration)
                    {
                        emitDecorate(variableId, spv::DecorationFlat);
                    }
                    return;
                }
                emitDecorate(variableId, spv::DecorationLocation, binding.location);
                const std::string valueTypeName = stageIOABITypeName(binding, storageClass);
                const bool canUseFlatInterpolation = (mModule.reflection.stage == UGLIR::ShaderStage::Fragment && storageClass == spv::StorageClassInput) ||
                                                     (mModule.reflection.stage == UGLIR::ShaderStage::Vertex && storageClass == spv::StorageClassOutput);
                if (canUseFlatInterpolation &&
                    (isSignedIntegerOrVectorTypeName(valueTypeName) ||
                     isUnsignedIntegerOrVectorTypeName(valueTypeName) ||
                     isBooleanScalarOrVectorValue(valueTypeName)))
                {
                    emitDecorate(variableId, spv::DecorationFlat);
                }
            }

            /** Returns the SPIR-V input variable for one compute entry builtin parameter. */
            uint32_t getComputeBuiltinVariableId(const UGLIR::FunctionParameter &parameter)
            {
                switch (parameter.semanticKind)
                {
                case UGLIR::BuiltinSemanticKind::DispatchThreadID:
                    return getOrCreateBuiltinInputVariable(mGlobalInvocationIdVariableId, getTypeId(parameter.type, parameter.sourceLocation), spv::BuiltInGlobalInvocationId, "gl_GlobalInvocationId");
                case UGLIR::BuiltinSemanticKind::GroupThreadID:
                    return getOrCreateBuiltinInputVariable(mLocalInvocationIdVariableId, getTypeId(parameter.type, parameter.sourceLocation), spv::BuiltInLocalInvocationId, "gl_LocalInvocationId");
                case UGLIR::BuiltinSemanticKind::GroupID:
                    return getOrCreateBuiltinInputVariable(mWorkgroupIdVariableId, getTypeId(parameter.type, parameter.sourceLocation), spv::BuiltInWorkgroupId, "gl_WorkgroupId");
                case UGLIR::BuiltinSemanticKind::GroupIndex:
                    return getOrCreateBuiltinInputVariable(mLocalInvocationIndexVariableId, getUIntTypeId(), spv::BuiltInLocalInvocationIndex, "gl_LocalInvocationIndex");
                default:
                    return 0u;
                }
            }

            /** Returns the SPIR-V input variable for a subgroup builtin (lane index or subgroup size). */
            uint32_t getSubgroupBuiltinVariableId(bool isSubgroupSize)
            {
                mCapabilityTracker.require(spv::CapabilityGroupNonUniform);
                return isSubgroupSize
                           ? getOrCreateBuiltinInputVariable(mSubgroupSizeVariableId, getUIntTypeId(), spv::BuiltInSubgroupSize, "gl_SubgroupSize")
                           : getOrCreateBuiltinInputVariable(mSubgroupLocalInvocationIdVariableId, getUIntTypeId(), spv::BuiltInSubgroupLocalInvocationId, "gl_SubgroupLocalInvocationId");
            }

            /** Emits helper functions before the entry point so call targets are easy to inspect in disassembly. */
            void emitFunctions()
            {
                std::unordered_set<std::string> emittedFunctions;
                for (const UGLIR::Function &function : mModule.functions)
                {
                    if (!function.isEntryPoint && emittedFunctions.insert(function.name).second)
                    {
                        emitFunction(function);
                    }
                }
                for (const UGLIR::Function &function : mModule.functions)
                {
                    if (function.isEntryPoint && emittedFunctions.insert(function.name).second)
                    {
                        emitFunction(function);
                    }
                }
            }

            /** Emits one SPIR-V function definition. */
            void emitFunction(const UGLIR::Function &function)
            {
                const auto iter = mFunctionsByName.find(function.name);
                if (iter == mFunctionsByName.end())
                {
                    addDiagnostic(function.sourceLocation, "internal error: missing SPIR-V function signature for \"" + function.name + "\".");
                    return;
                }

                SPIRVFunctionContext context;
                context.functionInfo = &iter->second;
                const spv::FunctionControlMask functionControl =
                    function.isEntryPoint ? spv::FunctionControlMaskNone : spv::FunctionControlInlineMask;
                context.body.appendInstruction(spv::OpFunction, {
                    iter->second.returnTypeId,
                    iter->second.functionId,
                    static_cast<uint32_t>(functionControl),
                    iter->second.functionTypeId,
                });

                if (!function.isEntryPoint)
                {
                    size_t emittedParameterIndex = 0;
                    for (size_t index = 0; index < function.parameters.size(); ++index)
                    {
                        const UGLIR::FunctionParameter &parameter = function.parameters[index];
                        if (isResourceAliasType(parameter.type))
                        {
                            continue;
                        }
                        const uint32_t parameterId = allocateId();
                        context.body.appendInstruction(spv::OpFunctionParameter, {
                            iter->second.parameterTypeIds[emittedParameterIndex++],
                            parameterId,
                        });
                        const bool parameterIsPointer = iter->second.parameterIsPointer[emittedParameterIndex - 1u];
                        if (parameterIsPointer)
                        {
                            context.localPointers.emplace(parameter.name,
                                                          makePointerValue(parameterId,
                                                                           parameter.type,
                                                                           spv::StorageClassFunction,
                                                                           parameter.sourceLocation));
                        }
                        else
                        {
                            if (functionWritesParameter(function, parameter.name, true))
                            {
                                const uint32_t valueTypeId = getTypeId(parameter.type, parameter.sourceLocation);
                                const uint32_t pointerTypeId = getPointerTypeId(valueTypeId, spv::StorageClassFunction);
                                const uint32_t pointerId = allocateId();
                                context.parameterLocalCopies.push_back(SPIRVParameterLocalCopy{
                                    .pointerTypeId = pointerTypeId,
                                    .pointerId = pointerId,
                                    .parameterId = parameterId,
                                });
                                context.localPointers.emplace(parameter.name,
                                                              makePointerValue(pointerId,
                                                                               parameter.type,
                                                                               spv::StorageClassFunction,
                                                                               parameter.sourceLocation));
                                mDebugNames.appendInstructionWithString(spv::OpName, {pointerId}, sanitizeSPIRVName(parameter.name));
                            }
                            else
                            {
                                context.parameterValues.emplace(parameter.name,
                                                                makeValue(parameterId,
                                                                          parameter.type,
                                                                          parameter.sourceLocation));
                            }
                        }
                        mDebugNames.appendInstructionWithString(spv::OpName, {parameterId}, sanitizeSPIRVName(parameter.name));
                    }
                }

                beginBlock(context, allocateId());
                declareFunctionParameterLocalCopies(context);
                declareEntryParameterLocals(context, function);
                declareLocalVariables(context, function.body);
                declareConstantArrayTemporaries(context, function.body);
                declarePointerArgumentTemporaries(context, function.body);
                if (mModule.reflection.arguments.enabled)
                {
                    emitArgumentRootLoad(context);
                }
                emitFunctionParameterLocalCopyStores(context);
                emitEntryParameterMaterialization(context, function);
                emitStatementList(context, function.body, 0u);
                if (!context.blockTerminated)
                {
                    if (isVoidTypeName(function.returnType))
                    {
                        context.body.appendInstruction(spv::OpReturn, {});
                    }
                    else
                    {
                        addDiagnostic(function.sourceLocation, "non-void function \"" + function.name + "\" can fall through without a return value.");
                        context.body.appendInstruction(spv::OpReturnValue, {getDefaultValueId(function.returnType, function.sourceLocation)});
                    }
                    context.blockTerminated = true;
                }
                context.body.appendInstruction(spv::OpFunctionEnd, {});
                mFunctions.appendBuilder(context.body);
            }

            /** Starts a new SPIR-V basic block in a function body. */
            void beginBlock(SPIRVFunctionContext &context, uint32_t labelId)
            {
                context.currentBlockId = labelId;
                context.blockTerminated = false;
                context.body.appendInstruction(spv::OpLabel, {labelId});
            }

            /** Declares mutable local variables that back by-value function parameters. */
            void declareFunctionParameterLocalCopies(SPIRVFunctionContext &context)
            {
                for (const SPIRVParameterLocalCopy &parameterCopy : context.parameterLocalCopies)
                {
                    context.body.appendInstruction(spv::OpVariable, {
                        parameterCopy.pointerTypeId,
                        parameterCopy.pointerId,
                        static_cast<uint32_t>(spv::StorageClassFunction),
                    });
                }
            }

            /** Returns a stable function-local key for a constant array expression that must be materialized before indexing. */
            std::string makeConstantArrayTemporaryKey(const UGLIR::Expression &expression) const
            {
                std::ostringstream stream;
                stream << expression.sourceLocation.file << ':' << expression.sourceLocation.line << ':' << expression.sourceLocation.column << ':' << expression.type;
                return stream.str();
            }

            /** Returns a stable function-local key for a helper pointer argument temporary. */
            std::string makePointerArgumentTemporaryKey(const std::string &calleeName,
                                                        size_t emittedArgumentIndex,
                                                        const UGLIR::Expression &argument,
                                                        const std::string &targetType) const
            {
                std::ostringstream stream;
                stream << calleeName << ':' << emittedArgumentIndex << ':'
                       << argument.sourceLocation.file << ':' << argument.sourceLocation.line << ':' << argument.sourceLocation.column << ':'
                       << targetType;
                return stream.str();
            }

            /** Declares one function-local temporary array used to index a constructed constant array value. */
            void declareConstantArrayTemporary(SPIRVFunctionContext &context, const UGLIR::Expression &expression)
            {
                const std::string key = makeConstantArrayTemporaryKey(expression);
                if (context.constantArrayPointers.contains(key))
                {
                    return;
                }
                const uint32_t pointerId = emitVariable(context.body, getTypeId(expression.type, expression.sourceLocation), spv::StorageClassFunction, "__uglir_constant_array");
                context.constantArrayPointers.emplace(key, makePointerValue(pointerId, expression.type, spv::StorageClassFunction, expression.sourceLocation));
            }

            /** Declares all constructed-array temporaries required by a statement subtree before ordinary instructions. */
            void declareConstantArrayTemporaries(SPIRVFunctionContext &context, const std::vector<UGLIR::Statement> &statements)
            {
                UGLIR::forEachStatementExpression(statements, [&](const UGLIR::Expression &expression) {
                    if (expression.kind != UGLIR::ExpressionKind::Subscript || expression.operands.empty())
                    {
                        return;
                    }
                    const UGLIR::Expression &baseExpression = expression.operands.front();
                    const UGLIR::Type *baseType = findType(baseExpression.type);
                    if (baseType == nullptr)
                    {
                        baseType = findType(valueTypeKeyForName(baseExpression.type));
                    }
                    if (baseExpression.kind == UGLIR::ExpressionKind::Construct && baseType != nullptr && baseType->kind == UGLIR::TypeKind::Array)
                    {
                        declareConstantArrayTemporary(context, baseExpression);
                    }
                });
            }

            /** Declares one function-local temporary used when a pointer helper argument cannot receive a subobject pointer directly. */
            void declarePointerArgumentTemporary(SPIRVFunctionContext &context,
                                                 const std::string &key,
                                                 const std::string &targetType,
                                                 const UGLIR::SourceLocation &location)
            {
                if (context.pointerArgumentTemporaries.contains(key))
                {
                    return;
                }
                const uint32_t pointerId = emitVariable(context.body, getTypeId(targetType, location), spv::StorageClassFunction, "__uglir_pointer_arg");
                context.pointerArgumentTemporaries.emplace(key, makePointerValue(pointerId, targetType, spv::StorageClassFunction, location));
            }

            /** Scans one call expression and declares temporaries for pointer parameters that may receive subobject arguments. */
            void declarePointerArgumentTemporariesForCall(SPIRVFunctionContext &context, const UGLIR::Expression &expression)
            {
                const auto iter = mFunctionsByName.find(expression.name);
                if (iter == mFunctionsByName.end() || iter->second.function == nullptr)
                {
                    return;
                }

                size_t emittedArgumentIndex = 0;
                size_t parameterIndex = 0;
                for (const UGLIR::Expression &argument : expression.operands)
                {
                    const UGLIR::FunctionParameter *targetParameter =
                        parameterIndex < iter->second.function->parameters.size()
                            ? &iter->second.function->parameters[parameterIndex]
                            : nullptr;
                    ++parameterIndex;
                    if (isResourceAliasType(argument.type))
                    {
                        continue;
                    }
                    const bool argumentIsPointer = emittedArgumentIndex < iter->second.parameterIsPointer.size() &&
                                                   iter->second.parameterIsPointer[emittedArgumentIndex];
                    if (argumentIsPointer && targetParameter != nullptr)
                    {
                        const std::string key = makePointerArgumentTemporaryKey(expression.name, emittedArgumentIndex, argument, targetParameter->type);
                        declarePointerArgumentTemporary(context, key, targetParameter->type, argument.sourceLocation);
                    }
                    ++emittedArgumentIndex;
                }
            }

            /** Declares all helper pointer argument temporaries required by a statement subtree. */
            void declarePointerArgumentTemporaries(SPIRVFunctionContext &context, const std::vector<UGLIR::Statement> &statements)
            {
                UGLIR::forEachStatementExpression(statements, [&](const UGLIR::Expression &expression) {
                    if (expression.kind == UGLIR::ExpressionKind::Call)
                    {
                        declarePointerArgumentTemporariesForCall(context, expression);
                    }
                });
            }

            /** Copies immutable SPIR-V function parameters into the mutable locals used by C++ parameter assignments. */
            void emitFunctionParameterLocalCopyStores(SPIRVFunctionContext &context)
            {
                for (const SPIRVParameterLocalCopy &parameterCopy : context.parameterLocalCopies)
                {
                    context.body.appendInstruction(spv::OpStore, {
                        parameterCopy.pointerId,
                        parameterCopy.parameterId,
                    });
                }
            }

            /** Emits an unconditional branch when the current block is not already terminated. */
            void branchTo(SPIRVFunctionContext &context, uint32_t labelId)
            {
                if (!context.blockTerminated)
                {
                    context.body.appendInstruction(spv::OpBranch, {labelId});
                    context.blockTerminated = true;
                }
            }

            /** Declares the selector local used by a resource alias that may be assigned in runtime control flow. */
            void declareResourceAliasSelector(SPIRVFunctionContext &context, const std::string &aliasName)
            {
                SPIRVResourceAliasState &state = context.resourceAliasStates[aliasName];
                if (state.selectorPointerId != 0)
                {
                    return;
                }
                const uint32_t pointerTypeId = getPointerTypeId(getUIntTypeId(), spv::StorageClassFunction);
                state.selectorPointerId = allocateId();
                context.body.appendInstruction(spv::OpVariable, {
                    pointerTypeId,
                    state.selectorPointerId,
                    static_cast<uint32_t>(spv::StorageClassFunction),
                    getUIntConstant(0u),
                });
                mDebugNames.appendInstructionWithString(spv::OpName,
                                                        {state.selectorPointerId},
                                                        "__uglir_resource_alias_" + sanitizeSPIRVName(aliasName) + "_selector");
            }

            /** Records one resource assignment into a local alias and emits the selector store for that assignment. */
            void assignResourceAlias(SPIRVFunctionContext &context,
                                     const std::string &aliasName,
                                     const SPIRVResourceInfo &resource,
                                     const UGLIR::SourceLocation &location)
            {
                auto stateIter = context.resourceAliasStates.find(aliasName);
                if (stateIter == context.resourceAliasStates.end() || stateIter->second.selectorPointerId == 0)
                {
                    addDiagnostic(location, "resource alias \"" + aliasName + "\" was assigned before its selector was declared.");
                    return;
                }

                SPIRVResourceAliasState &state = stateIter->second;
                uint32_t selector = 0;
                bool foundExistingResource = false;
                for (uint32_t index = 0; index < state.resources.size(); ++index)
                {
                    if (state.resources[index] == &resource)
                    {
                        selector = index;
                        foundExistingResource = true;
                        break;
                    }
                }
                if (!foundExistingResource)
                {
                    selector = static_cast<uint32_t>(state.resources.size());
                    state.resources.push_back(&resource);
                }

                context.resourceAliases[aliasName] = &resource;
                context.resourceObjectAliases.erase(aliasName);
                context.body.appendInstruction(spv::OpStore, {state.selectorPointerId, getUIntConstant(selector)});
            }

            /** Declares function-scope locals that represent shader entry parameters. */
            void declareEntryParameterLocals(SPIRVFunctionContext &context, const UGLIR::Function &function)
            {
                if (!function.isEntryPoint)
                {
                    return;
                }
                for (const UGLIR::FunctionParameter &parameter : function.parameters)
                {
                    if (isResourceAliasType(parameter.type))
                    {
                        continue;
                    }
                    const uint32_t pointerId = emitVariable(context.body, getTypeId(parameter.type, parameter.sourceLocation), spv::StorageClassFunction, sanitizeSPIRVName(parameter.name));
                    context.localPointers.emplace(parameter.name, makePointerValue(pointerId, parameter.type, spv::StorageClassFunction, parameter.sourceLocation));
                }
            }

            /** Declares every local variable in a function before ordinary instructions as required by SPIR-V. */
            void declareLocalVariables(SPIRVFunctionContext &context, const std::vector<UGLIR::Statement> &statements)
            {
                UGLIR::forEachStatement(statements, [&](const UGLIR::Statement &statement) {
                    if (statement.kind != UGLIR::StatementKind::VariableDeclaration)
                    {
                        return;
                    }
                    if (isResourceAliasType(statement.type))
                    {
                        declareResourceAliasSelector(context, statement.name);
                        return;
                    }
                    if (!context.localPointers.contains(statement.name))
                    {
                        const spv::StorageClass storageClass = storageClassForLocalType(statement.type);
                        SPIRVInstructionBuilder &variableSection = storageClass == spv::StorageClassWorkgroup ? mTypesConstantsGlobals : context.body;
                        const uint32_t pointerId = emitVariable(variableSection, getTypeId(statement.type, statement.sourceLocation), storageClass, sanitizeSPIRVName(statement.name));
                        context.localPointers.emplace(statement.name, makePointerValue(pointerId, statement.type, storageClass, statement.sourceLocation));
                    }
                });
            }

            /** Copies supported entry inputs into the local names used by UGLIR expressions. */
            void emitEntryParameterMaterialization(SPIRVFunctionContext &context, const UGLIR::Function &function)
            {
                if (!function.isEntryPoint)
                {
                    return;
                }
                for (const UGLIR::FunctionParameter &parameter : function.parameters)
                {
                    const auto localIter = context.localPointers.find(parameter.name);
                    if (localIter == context.localPointers.end())
                    {
                        continue;
                    }
                    if (const uint32_t computeVarId = getComputeBuiltinVariableId(parameter); computeVarId != 0u)
                    {
                        emitBuiltinParameterLoad(context, parameter, localIter->second, computeVarId);
                        continue;
                    }

                    if (parameter.semanticKind == UGLIR::BuiltinSemanticKind::VertexID ||
                        parameter.semanticKind == UGLIR::BuiltinSemanticKind::InstanceID ||
                        parameter.semanticKind == UGLIR::BuiltinSemanticKind::PixelCoord ||
                        parameter.semanticKind == UGLIR::BuiltinSemanticKind::SampleIndex ||
                        parameter.semanticKind == UGLIR::BuiltinSemanticKind::PrimitiveID ||
                        parameter.semanticKind == UGLIR::BuiltinSemanticKind::Barycentrics)
                    {
                        const SPIRVStageIOInfo *stageInput = findStageIOVariable(spv::StorageClassInput,
                                                                                 parameter.name,
                                                                                 parameter.semanticKind,
                                                                                 parameter.semanticIndex);
                        if (stageInput == nullptr)
                        {
                            addDiagnostic(parameter.sourceLocation, "missing stage input variable for entry parameter \"" + parameter.name + "\".");
                            continue;
                        }
                        emitBuiltinParameterLoad(context, parameter, localIter->second, stageInput->variableId);
                        continue;
                    }

                    if (parameter.semanticKind == UGLIR::BuiltinSemanticKind::DrawEntityID ||
                        parameter.semanticKind == UGLIR::BuiltinSemanticKind::DrawEntityInstanceID)
                    {
                        const uint32_t commandParamsValueId = emitDrawInfoCommandParamsLoad(context, parameter.sourceLocation);
                        const uint32_t componentId = emitResult(context, spv::OpCompositeExtract, getUIntTypeId(), {
                            commandParamsValueId,
                            parameter.semanticKind == UGLIR::BuiltinSemanticKind::DrawEntityID ? 0u : 1u,
                        });
                        context.body.appendInstruction(spv::OpStore, {localIter->second.id, componentId});
                        continue;
                    }

                    if (parameter.semanticKind == UGLIR::BuiltinSemanticKind::StageInput ||
                        parameter.semanticKind == UGLIR::BuiltinSemanticKind::PixelLocalInput ||
                        parameter.semanticKind == UGLIR::BuiltinSemanticKind::VertexInput)
                    {
                        emitEntryStructParameterMaterialization(context, parameter, localIter->second);
                        continue;
                    }
                }
            }

            /** Addresses one physical buffer element without converting its storage representation. */
            SPIRVValue emitStorageBufferElementPointer(SPIRVFunctionContext &context,
                                                       const SPIRVResourceInfo &resource,
                                                       uint32_t indexId,
                                                       const UGLIR::SourceLocation &location)
            {
                if (resource.binding != nullptr && UGLIR::isArgumentBackedResource(*resource.binding))
                {
                    UGLIR::Expression bufferRef;
                    bufferRef.kind = UGLIR::ExpressionKind::DeclRef;
                    bufferRef.name = resource.binding->name;
                    bufferRef.type = "resource_selector";
                    bufferRef.sourceLocation = location;
                    return emitArgumentBufferPointer(context, bufferRef, indexId);
                }
                const uint32_t pointerId = emitResult(context, spv::OpAccessChain, resource.elementPointerTypeId, {
                    resource.variableId,
                    getUIntConstant(0u),
                    indexId,
                });
                return makePointerValue(pointerId, resource.binding->elementType, spv::StorageClassStorageBuffer, location);
            }

            /** Loads a buffer element and converts its physical aggregate into a computation value. */
            SPIRVValue emitStorageBufferElementLoad(SPIRVFunctionContext &context,
                                                    const SPIRVResourceInfo &resource,
                                                    uint32_t indexId,
                                                    const UGLIR::SourceLocation &location)
            {
                if (resource.binding == nullptr ||
                    resource.binding->kind != UGLIR::ResourceKind::StorageBuffer)
                {
                    addDiagnostic(location, "direct SPIR-V buffer loads require a storage-buffer resource.");
                    return makeValue(getUIntConstant(0u), uintTypeKey(), location);
                }
                return loadIfPointer(context,
                                     emitStorageBufferElementPointer(context, resource, indexId, location),
                                     location);
            }

            /** Emits `min(value, exclusiveBound - 1)` with zero-safe bounds for unsigned indices. */
            uint32_t emitUIntClampToExclusiveBound(SPIRVFunctionContext &context,
                                                   uint32_t valueId,
                                                   uint32_t exclusiveBoundId,
                                                   const UGLIR::SourceLocation &)
            {
                const uint32_t hasElementsId = emitResult(context, spv::OpUGreaterThan, getBoolTypeId(), {exclusiveBoundId, getUIntConstant(0u)});
                const uint32_t lastIndexId = emitResult(context, spv::OpISub, getUIntTypeId(), {exclusiveBoundId, getUIntConstant(1u)});
                const uint32_t safeLastIndexId = emitResult(context, spv::OpSelect, getUIntTypeId(), {hasElementsId, lastIndexId, getUIntConstant(0u)});
                const uint32_t inRangeId = emitResult(context, spv::OpULessThan, getBoolTypeId(), {valueId, exclusiveBoundId});
                return emitResult(context, spv::OpSelect, getUIntTypeId(), {inRangeId, valueId, safeLastIndexId});
            }

            /** Loads one uint2 entry from the generic component access-bounds buffer. */
            SPIRVValue emitComponentAccessBoundLoad(SPIRVFunctionContext &context,
                                                    uint32_t entryIndex,
                                                    const UGLIR::SourceLocation &location)
            {
                const SPIRVResourceInfo *resource = findFirstComponentABIResource(UGLIR::ResourceRole::AccessBounds);
                if (resource == nullptr)
                {
                    addDiagnostic(location, "component-table direct SPIR-V emission requires access-bounds metadata.");
                    return {};
                }
                return emitStorageBufferElementLoad(context, *resource, getUIntConstant(entryIndex), location);
            }

            /** Extracts one scalar from a generic component access-bounds uint2 entry. */
            uint32_t emitComponentAccessBoundValue(SPIRVFunctionContext &context,
                                                   uint32_t entryIndex,
                                                   uint32_t componentIndex,
                                                   const UGLIR::SourceLocation &location)
            {
                const SPIRVValue bounds = emitComponentAccessBoundLoad(context, entryIndex, location);
                if (bounds.id == 0)
                {
                    return getUIntConstant(0u);
                }
                return emitResult(context, spv::OpCompositeExtract, getUIntTypeId(), {bounds.id, componentIndex});
            }

            /** Loads one draw command parameter record at the requested safe command index. */
            SPIRVValue emitDrawCommandParamsAtIndex(SPIRVFunctionContext &context, uint32_t commandIndexId, const UGLIR::SourceLocation &location)
            {
                const SPIRVResourceInfo *resource = findFirstComponentABIResource(UGLIR::ResourceRole::CommandParams);
                if (resource == nullptr)
                {
                    addDiagnostic(location, "draw command parameter loads require command-parameter metadata.");
                    return {};
                }
                const uint32_t commandCountId = emitComponentAccessBoundValue(context, 0u, 1u, location);
                const uint32_t safeCommandIndexId = emitUIntClampToExclusiveBound(context, commandIndexId, commandCountId, location);
                return emitStorageBufferElementLoad(context, *resource, safeCommandIndexId, location);
            }

            /** Loads and caches draw command params addressed by Vulkan InstanceIndex. */
            uint32_t emitDrawInfoCommandParamsLoad(SPIRVFunctionContext &context, const UGLIR::SourceLocation &location)
            {
                if (context.drawCommandParamsValueId != 0)
                {
                    return context.drawCommandParamsValueId;
                }
                const uint32_t instanceIdValueId = emitResult(context, spv::OpLoad, getUIntTypeId(), {ensureInstanceIdInputVariable(location)});
                const SPIRVValue commandParams = emitDrawCommandParamsAtIndex(context, instanceIdValueId, location);
                context.drawCommandParamsValueId = commandParams.id == 0 ? getDefaultValueId(spvVectorTypeKey(UGLIR::ScalarKind::UInt, 2u), location) : commandParams.id;
                return context.drawCommandParamsValueId;
            }

            /** Loads one SPIR-V input variable and stores it into the corresponding entry parameter local. */
            void emitBuiltinParameterLoad(SPIRVFunctionContext &context,
                                          const UGLIR::FunctionParameter &parameter,
                                          const SPIRVValue &localPointer,
                                          uint32_t inputVariableId)
            {
                const uint32_t valueId = emitResult(context, spv::OpLoad, getTypeId(parameter.type, parameter.sourceLocation), {inputVariableId});
                context.body.appendInstruction(spv::OpStore, {localPointer.id, valueId});
            }

            /** Materializes a stage input record parameter by copying reflected field variables into a local struct. */
            void emitEntryStructParameterMaterialization(SPIRVFunctionContext &context,
                                                         const UGLIR::FunctionParameter &parameter,
                                                         const SPIRVValue &localPointer)
            {
                const UGLIR::Type *parameterType = findType(parameter.type);
                if (parameterType == nullptr || parameterType->kind != UGLIR::TypeKind::Struct)
                {
                    addDiagnostic(parameter.sourceLocation, "stage input parameter \"" + parameter.name + "\" is not a struct type.");
                    return;
                }
                const bool requiresFieldMaterialization = parameter.semanticKind == UGLIR::BuiltinSemanticKind::StageInput ||
                                                          parameter.semanticKind == UGLIR::BuiltinSemanticKind::VertexInput;
                bool materializedAnyField = false;
                for (const UGLIR::TypeField &field : parameterType->fields)
                {
                    const SPIRVStageIOInfo *stageInput = findStageIOVariable(spv::StorageClassInput,
                                                                             field.name,
                                                                             field.semanticKind,
                                                                             field.semanticIndex);
                    if (stageInput == nullptr)
                    {
                        if (requiresFieldMaterialization)
                        {
                            addDiagnostic(field.sourceLocation,
                                          "missing reflected stage input for field \"" + parameter.name + "." + field.name + "\".");
                        }
                        continue;
                    }
                    const uint32_t fieldPointerTypeId = getPointerTypeId(getTypeId(field.type, field.sourceLocation), spv::StorageClassFunction);
                    const uint32_t fieldPointerId = emitResult(context, spv::OpAccessChain, fieldPointerTypeId, {
                        localPointer.id,
                        getUIntConstant(getStructFieldIndex(parameter.type, field.name, field.sourceLocation)),
                    });
                    const uint32_t valueId = emitResult(context, spv::OpLoad, getTypeId(stageInput->binding->type, field.sourceLocation), {stageInput->variableId});
                    const SPIRVValue value = adaptValueToType(context, makeValue(valueId, stageInput->binding->type, field.sourceLocation), field.type, field.sourceLocation);
                    context.body.appendInstruction(spv::OpStore, {fieldPointerId, value.id});
                    materializedAnyField = true;
                }
                if (requiresFieldMaterialization && !materializedAnyField)
                {
                    addDiagnostic(parameter.sourceLocation,
                                  "stage input parameter \"" + parameter.name + "\" was not materialized from any reflected input variable.");
                }
            }

            /** Emits a list of UGLIR statements starting at one child index. */
            void emitStatementList(SPIRVFunctionContext &context, const std::vector<UGLIR::Statement> &statements, size_t startIndex)
            {
                for (size_t index = startIndex; index < statements.size(); ++index)
                {
                    if (context.blockTerminated)
                    {
                        return;
                    }
                    emitStatement(context, statements[index]);
                }
            }

            /** Emits a list of UGLIR statements within a scoped resource-object alias snapshot. */
            void emitScopedStatementList(SPIRVFunctionContext &context,
                                         const std::vector<UGLIR::Statement> &statements,
                                         size_t startIndex,
                                         bool isControlFlowRegion)
            {
                const auto savedResourceAliases = context.resourceAliases;
                const auto savedResourceObjectAliases = context.resourceObjectAliases;
                const auto savedResourceObjectAliasDepths = context.resourceObjectAliasScopeDepths;
                if (isControlFlowRegion)
                {
                    ++context.controlFlowDepth;
                }
                emitStatementList(context, statements, startIndex);
                if (isControlFlowRegion)
                {
                    --context.controlFlowDepth;
                    context.resourceAliases = savedResourceAliases;
                    context.resourceObjectAliases = savedResourceObjectAliases;
                    context.resourceObjectAliasScopeDepths = savedResourceObjectAliasDepths;
                    return;
                }

                // Plain lexical block: keep valid rebindings of outer aliases and erase aliases declared inside this block.
                auto isOuterAlias = [&](const std::string &name)
                {
                    return savedResourceAliases.find(name) != savedResourceAliases.end() ||
                           savedResourceObjectAliasDepths.find(name) != savedResourceObjectAliasDepths.end();
                };
                for (auto iter = context.resourceAliases.begin(); iter != context.resourceAliases.end();)
                {
                    iter = isOuterAlias(iter->first) ? std::next(iter) : context.resourceAliases.erase(iter);
                }
                for (auto iter = context.resourceObjectAliases.begin(); iter != context.resourceObjectAliases.end();)
                {
                    iter = isOuterAlias(iter->first) ? std::next(iter) : context.resourceObjectAliases.erase(iter);
                }
                for (auto iter = context.resourceObjectAliasScopeDepths.begin(); iter != context.resourceObjectAliasScopeDepths.end();)
                {
                    iter = isOuterAlias(iter->first) ? std::next(iter) : context.resourceObjectAliasScopeDepths.erase(iter);
                }
            }

            /** Emits a single UGLIR statement into the current SPIR-V block. */
            void emitStatement(SPIRVFunctionContext &context, const UGLIR::Statement &statement)
            {
                switch (statement.kind)
                {
                case UGLIR::StatementKind::Block:
                    emitScopedStatementList(context, statement.children, 0u, false);
                    return;
                case UGLIR::StatementKind::VariableDeclaration:
                    emitVariableDeclaration(context, statement);
                    return;
                case UGLIR::StatementKind::Return:
                    emitReturnStatement(context, statement);
                    return;
                case UGLIR::StatementKind::If:
                    emitIfStatement(context, statement);
                    return;
                case UGLIR::StatementKind::For:
                    emitForStatement(context, statement);
                    return;
                case UGLIR::StatementKind::While:
                    emitWhileStatement(context, statement);
                    return;
                case UGLIR::StatementKind::Do:
                    emitDoStatement(context, statement);
                    return;
                case UGLIR::StatementKind::Switch:
                    emitSwitchStatement(context, statement);
                    return;
                case UGLIR::StatementKind::Break:
                    emitBreakStatement(context, statement);
                    return;
                case UGLIR::StatementKind::Continue:
                    emitContinueStatement(context, statement);
                    return;
                case UGLIR::StatementKind::Expression:
                    if (statement.expressions.empty())
                    {
                        addDiagnostic(statement.sourceLocation, "expression statement is missing its expression.");
                        return;
                    }
                    emitExpression(context, statement.expressions.front());
                    return;
                default:
                    addDiagnostic(statement.sourceLocation, "unsupported UGLIR statement kind in Phase 6 direct SPIR-V emission.");
                    return;
                }
            }

            /** Emits a variable initializer store for an already-declared local variable. */
            void emitVariableDeclaration(SPIRVFunctionContext &context, const UGLIR::Statement &statement)
            {
                if (isResourceAliasType(statement.type))
                {
                    emitResourceAliasDeclaration(context, statement);
                    return;
                }
                if (statement.expressions.empty())
                {
                    const auto iter = context.localPointers.find(statement.name);
                    if (iter != context.localPointers.end() && iter->second.storageClass == spv::StorageClassFunction)
                    {
                        const std::string defaultType = valueTypeKeyForName(statement.type);
                        if (!describeTypeName(defaultType).has_value() && findType(defaultType) == nullptr)
                        {
                            addDiagnostic(statement.sourceLocation,
                                          "local variable \"" + statement.name + "\" has unsupported default-initializer type \""
                                              + statement.type + "\" with pointer type \"" + iter->second.typeName + "\".");
                        }
                        context.body.appendInstruction(spv::OpStore, {
                            iter->second.id,
                            getDefaultValueId(defaultType, statement.sourceLocation),
                        });
                    }
                    return;
                }
                const auto iter = context.localPointers.find(statement.name);
                if (iter == context.localPointers.end())
                {
                    addDiagnostic(statement.sourceLocation, "local variable \"" + statement.name + "\" was not declared before initialization.");
                    return;
                }
                if (statement.expressions.front().kind == UGLIR::ExpressionKind::Literal)
                {
                    const std::string targetType = valueTypeKeyForName(iter->second.typeName);
                    if (isUnsignedIntegerScalarValue(targetType))
                    {
                        context.body.appendInstruction(spv::OpStore, {iter->second.id, getUIntConstant(parseUnsignedLiteral(statement.expressions.front().value))});
                        return;
                    }
                    if (isSignedIntegerScalarValue(targetType))
                    {
                        context.body.appendInstruction(spv::OpStore, {iter->second.id, getIntConstant(parseUnsignedLiteral(statement.expressions.front().value))});
                        return;
                    }
                    if (isFloatLikeScalarValue(targetType))
                    {
                        context.body.appendInstruction(spv::OpStore, {
                            iter->second.id,
                            isHalfScalarValue(targetType) ? getHalfConstant(statement.expressions.front().value) : getFloatConstant(statement.expressions.front().value),
                        });
                        return;
                    }
                }
                const SPIRVValue value = emitRValue(context, statement.expressions.front());
                emitTypedStore(context, iter->second, value, statement.sourceLocation);
            }

            /** Records a local alias that names an existing reflected resource instead of allocating function storage. */
            void emitResourceAliasDeclaration(SPIRVFunctionContext &context, const UGLIR::Statement &statement)
            {
                context.resourceObjectAliasScopeDepths[statement.name] = context.controlFlowDepth;
                if (statement.expressions.empty())
                {
                    return;
                }
                const UGLIR::Expression &initializer = statement.expressions.front();
                const SPIRVResourceInfo *resource = findResourceAliasInitializer(context, statement.expressions.front());
                if (resource == nullptr)
                {
                    addDiagnostic(statement.sourceLocation, "resource alias local \"" + statement.name + "\" cannot be resolved to a reflected resource.");
                    return;
                }
                assignResourceAlias(context, statement.name, *resource, statement.sourceLocation);
                if (resource->binding != nullptr && resource->binding->kind == UGLIR::ResourceKind::Texture)
                {
                    const SPIRVValue textureObject{.id = loadResourceObjectForExpression(context, initializer, *resource),
                                                   .typeName = resource->binding->elementType};
                    if (textureObject.id != 0)
                    {
                        context.resourceObjectAliases[statement.name] = textureObject;
                    }
                }
            }

            /** Resolves an initializer expression that produces a local texture or sampler alias. */
            const SPIRVResourceInfo *findResourceAliasInitializer(SPIRVFunctionContext &context, const UGLIR::Expression &expression) const
            {
                if (const SPIRVResourceInfo *resource = findResourceForExpression(context, expression))
                {
                    return resource;
                }
                if ((expression.kind == UGLIR::ExpressionKind::Cast ||
                     expression.kind == UGLIR::ExpressionKind::Construct) &&
                    !expression.operands.empty())
                {
                    return findResourceAliasInitializer(context, expression.operands.front());
                }
                return nullptr;
            }

            /** Emits a return or return-value instruction. */
            void emitReturnStatement(SPIRVFunctionContext &context, const UGLIR::Statement &statement)
            {
                const UGLIR::Function *function = context.functionInfo == nullptr ? nullptr : context.functionInfo->function;
                if (function != nullptr && function->isEntryPoint && function->stage != UGLIR::ShaderStage::Compute)
                {
                    if (!statement.expressions.empty())
                    {
                        const SPIRVValue value = emitRValue(context, statement.expressions.front());
                        emitEntryReturnValueStores(context, *function, value, statement.sourceLocation);
                    }
                    context.body.appendInstruction(spv::OpReturn, {});
                    context.blockTerminated = true;
                    return;
                }
                if (statement.expressions.empty())
                {
                    context.body.appendInstruction(spv::OpReturn, {});
                }
                else
                {
                    SPIRVValue value = emitRValue(context, statement.expressions.front());
                    if (function != nullptr)
                    {
                        value = adaptValueToType(context, value, function->returnType, statement.sourceLocation);
                    }
                    context.body.appendInstruction(spv::OpReturnValue, {value.id});
                }
                context.blockTerminated = true;
            }

            /** Stores clip planes individually for portable SPIRV-Cross lowering.
             * Whole-array builtin stores become invalid C-array assignments in MoltenVK's
             * Metal output. Scalar access chains preserve the same SPIR-V semantics.
             * The frontend has already checked the portable float-array contract.
             */
            void emitClipDistanceOutputStores(SPIRVFunctionContext &context,
                                              const SPIRVStageIOInfo &outputInfo,
                                              const SPIRVValue &outputValue,
                                              const UGLIR::Type &arrayType)
            {
                const uint32_t elementTypeId = getTypeId(arrayType.elementType, arrayType.sourceLocation);
                const uint32_t pointerTypeId = getPointerTypeId(elementTypeId, spv::StorageClassOutput);
                for (uint32_t index = 0u; index < arrayType.arrayCount; ++index)
                {
                    const uint32_t elementValueId = emitResult(context, spv::OpCompositeExtract, elementTypeId, {outputValue.id, index});
                    const uint32_t elementPointerId = emitResult(context, spv::OpAccessChain, pointerTypeId, {outputInfo.variableId, getUIntConstant(index)});
                    context.body.appendInstruction(spv::OpStore, {elementPointerId, elementValueId});
                }
            }

            /** Stores a raster entry return record into the reflected SPIR-V stage output variables. */
            void emitEntryReturnValueStores(SPIRVFunctionContext &context,
                                            const UGLIR::Function &function,
                                            const SPIRVValue &returnValue,
                                            const UGLIR::SourceLocation &location)
            {
                const UGLIR::Type *returnType = findType(function.returnType);
                if (returnType == nullptr || returnType->kind != UGLIR::TypeKind::Struct)
                {
                    addDiagnostic(location, "raster entry return type \"" + function.returnType + "\" is not a supported stage output struct.");
                    return;
                }
                for (const SPIRVStageIOInfo &outputInfo : mStageIOVariables)
                {
                    if (outputInfo.storageClass != spv::StorageClassOutput || outputInfo.binding == nullptr)
                    {
                        continue;
                    }
                    uint32_t fieldIndex = 0;
                    const UGLIR::TypeField *field = findStructField(function.returnType, outputInfo.binding->name, fieldIndex);
                    if (field == nullptr)
                    {
                        continue;
                    }
                    const uint32_t fieldValueId = emitResult(context, spv::OpCompositeExtract, getTypeId(field->type, field->sourceLocation), {returnValue.id, fieldIndex});
                    const SPIRVValue outputValue = adaptValueToType(context,
                                                                    makeValue(fieldValueId, field->type, field->sourceLocation),
                                                                    outputInfo.valueTypeName.empty() ? field->type : outputInfo.valueTypeName,
                                                                    field->sourceLocation);
                    if (outputInfo.binding->semanticKind == UGLIR::BuiltinSemanticKind::ClipDistance)
                    {
                        emitClipDistanceOutputStores(context, outputInfo, outputValue, *findType(field->type));
                    }
                    else
                    {
                        context.body.appendInstruction(spv::OpStore, {outputInfo.variableId, outputValue.id});
                    }
                }
            }

            /** Emits a structured SPIR-V selection for a UGLIR if statement. */
            void emitIfStatement(SPIRVFunctionContext &context, const UGLIR::Statement &statement)
            {
                if (statement.expressions.empty())
                {
                    addDiagnostic(statement.sourceLocation, "if statement is missing its condition.");
                    return;
                }
                const SPIRVValue condition = adaptValueToType(context,
                                                               emitRValue(context, statement.expressions.front()),
                                                               boolTypeKey(),
                                                               statement.expressions.front().sourceLocation);
                const uint32_t thenLabel = allocateId();
                const uint32_t elseLabel = statement.elseChildren.empty() ? 0u : allocateId();
                const uint32_t mergeLabel = allocateId();
                context.body.appendInstruction(spv::OpSelectionMerge, {mergeLabel, static_cast<uint32_t>(spv::SelectionControlMaskNone)});
                context.body.appendInstruction(spv::OpBranchConditional, {condition.id, thenLabel, elseLabel == 0u ? mergeLabel : elseLabel});
                context.blockTerminated = true;

                beginBlock(context, thenLabel);
                emitScopedStatementList(context, statement.children, 0u, true);
                const bool thenTerminates = context.blockTerminated;
                branchTo(context, mergeLabel);

                bool elseTerminates = false;
                if (elseLabel != 0u)
                {
                    beginBlock(context, elseLabel);
                    emitScopedStatementList(context, statement.elseChildren, 0u, true);
                    elseTerminates = context.blockTerminated;
                    branchTo(context, mergeLabel);
                }

                beginBlock(context, mergeLabel);
                if (elseLabel != 0u && thenTerminates && elseTerminates)
                {
                    context.body.appendInstruction(spv::OpUnreachable, {});
                    context.blockTerminated = true;
                }
            }

            /** Emits a structured pre-test SPIR-V loop shared by UGLIR for and while statements. */
            void emitStructuredPreTestLoop(SPIRVFunctionContext &context,
                                           const std::vector<UGLIR::Statement> &bodyStatements,
                                           size_t bodyStartIndex,
                                           const UGLIR::Expression *conditionExpression,
                                           const UGLIR::Expression *incrementExpression,
                                           const UGLIR::SourceLocation &location)
            {
                const uint32_t headerLabel = allocateId();
                const uint32_t conditionLabel = allocateId();
                const uint32_t bodyLabel = allocateId();
                const uint32_t continueLabel = allocateId();
                const uint32_t mergeLabel = allocateId();
                branchTo(context, headerLabel);

                beginBlock(context, headerLabel);
                context.body.appendInstruction(spv::OpLoopMerge, {mergeLabel, continueLabel, static_cast<uint32_t>(spv::LoopControlMaskNone)});
                branchTo(context, conditionLabel);
                beginBlock(context, conditionLabel);
                const SPIRVValue condition = conditionExpression == nullptr
                                                 ? makeValue(getBoolConstant(true), boolTypeKey(), location)
                                                 : adaptValueToType(context, emitRValue(context, *conditionExpression), boolTypeKey(), conditionExpression->sourceLocation);
                context.body.appendInstruction(spv::OpBranchConditional, {condition.id, bodyLabel, mergeLabel});
                context.blockTerminated = true;

                beginBlock(context, bodyLabel);
                context.loopTargets.push_back({mergeLabel, continueLabel, false});
                emitScopedStatementList(context, bodyStatements, bodyStartIndex, true);
                context.loopTargets.pop_back();
                branchTo(context, continueLabel);

                beginBlock(context, continueLabel);
                if (incrementExpression != nullptr)
                {
                    emitExpression(context, *incrementExpression);
                }
                branchTo(context, headerLabel);
                beginBlock(context, mergeLabel);
            }

            /** Emits a structured SPIR-V loop for a UGLIR for statement. */
            void emitForStatement(SPIRVFunctionContext &context, const UGLIR::Statement &statement)
            {
                const UGLIR::DecodedForStatement decoded = UGLIR::decodeForStatement(statement);
                for (size_t initIndex = 0u; initIndex < decoded.initCount && !context.blockTerminated; ++initIndex)
                {
                    emitStatement(context, statement.children[initIndex]);
                }
                emitStructuredPreTestLoop(context, statement.children, decoded.initCount, decoded.condition, decoded.increment, statement.sourceLocation);
            }

            /** Emits a structured SPIR-V loop for a UGLIR while statement. */
            void emitWhileStatement(SPIRVFunctionContext &context, const UGLIR::Statement &statement)
            {
                if (statement.expressions.empty())
                {
                    addDiagnostic(statement.sourceLocation, "while statement is missing its condition.");
                    return;
                }
                emitStructuredPreTestLoop(context, statement.children, 0u, &statement.expressions.front(), nullptr, statement.sourceLocation);
            }

            /** Emits a structured SPIR-V loop for a UGLIR do-while statement. */
            void emitDoStatement(SPIRVFunctionContext &context, const UGLIR::Statement &statement)
            {
                if (statement.expressions.empty())
                {
                    addDiagnostic(statement.sourceLocation, "do statement is missing its condition.");
                    return;
                }

                const uint32_t headerLabel = allocateId();
                const uint32_t bodyLabel = allocateId();
                const uint32_t continueLabel = allocateId();
                const uint32_t mergeLabel = allocateId();
                branchTo(context, headerLabel);

                beginBlock(context, headerLabel);
                context.body.appendInstruction(spv::OpLoopMerge, {mergeLabel, continueLabel, static_cast<uint32_t>(spv::LoopControlMaskNone)});
                branchTo(context, bodyLabel);
                beginBlock(context, bodyLabel);
                context.loopTargets.push_back({mergeLabel, continueLabel});
                emitScopedStatementList(context, statement.children, 0u, true);
                context.loopTargets.pop_back();
                branchTo(context, continueLabel);

                beginBlock(context, continueLabel);
                const SPIRVValue condition = adaptValueToType(context,
                                                               emitRValue(context, statement.expressions.front()),
                                                               boolTypeKey(),
                                                               statement.expressions.front().sourceLocation);
                context.body.appendInstruction(spv::OpBranchConditional, {condition.id, headerLabel, mergeLabel});
                context.blockTerminated = true;

                beginBlock(context, mergeLabel);
            }

            /** Returns the 32-bit switch literal value for a supported UGLIR case label. */
            std::optional<uint32_t> getSwitchCaseLiteral(const UGLIR::Expression &expression) const
            {
                if (expression.kind == UGLIR::ExpressionKind::Literal)
                {
                    return parseUnsignedLiteral(expression.value);
                }
                if (expression.kind == UGLIR::ExpressionKind::Unary &&
                    expression.operatorName == "-" &&
                    expression.operands.size() == 1u &&
                    expression.operands.front().kind == UGLIR::ExpressionKind::Literal)
                {
                    return static_cast<uint32_t>(-static_cast<int32_t>(parseUnsignedLiteral(expression.operands.front().value)));
                }
                return std::nullopt;
            }

            /** Emits a structured SPIR-V selection for a UGLIR switch statement. */
            void emitSwitchStatement(SPIRVFunctionContext &context, const UGLIR::Statement &statement)
            {
                if (statement.expressions.empty())
                {
                    addDiagnostic(statement.sourceLocation, "switch statement is missing its selector.");
                    return;
                }

                const SPIRVValue selector = emitRValue(context, statement.expressions.front());
                const uint32_t mergeLabel = allocateId();
                std::vector<uint32_t> caseLabels;
                caseLabels.reserve(statement.switchCases.size());
                uint32_t defaultLabel = mergeLabel;
                bool hasDefaultCase = false;
                for (const UGLIR::SwitchCase &switchCase : statement.switchCases)
                {
                    const uint32_t labelId = allocateId();
                    caseLabels.push_back(labelId);
                    if (switchCase.isDefault)
                    {
                        defaultLabel = labelId;
                        hasDefaultCase = true;
                    }
                }

                std::vector<uint32_t> switchOperands{selector.id, defaultLabel};
                for (size_t index = 0; index < statement.switchCases.size(); ++index)
                {
                    const UGLIR::SwitchCase &switchCase = statement.switchCases[index];
                    for (const UGLIR::Expression &label : switchCase.labels)
                    {
                        const std::optional<uint32_t> literal = getSwitchCaseLiteral(label);
                        if (!literal.has_value())
                        {
                            addDiagnostic(label.sourceLocation, "switch case label must lower to a 32-bit integer literal.");
                            continue;
                        }
                        switchOperands.push_back(*literal);
                        switchOperands.push_back(caseLabels[index]);
                    }
                }

                context.body.appendInstruction(spv::OpSelectionMerge, {mergeLabel, static_cast<uint32_t>(spv::SelectionControlMaskNone)});
                context.body.appendInstruction(spv::OpSwitch, switchOperands);
                context.blockTerminated = true;

                context.loopTargets.push_back({mergeLabel, 0u, false});
                std::vector<bool> caseBodiesTerminate(statement.switchCases.size(), false);
                for (size_t index = 0; index < statement.switchCases.size(); ++index)
                {
                    beginBlock(context, caseLabels[index]);
                    emitScopedStatementList(context, statement.switchCases[index].body, 0u, true);
                    caseBodiesTerminate[index] = context.blockTerminated;
                    const uint32_t fallthroughLabel = index + 1u < caseLabels.size() ? caseLabels[index + 1u] : mergeLabel;
                    branchTo(context, fallthroughLabel);
                }
                const bool switchBreakReached = context.loopTargets.back().breakReached;
                context.loopTargets.pop_back();

                bool allCasesTerminate = hasDefaultCase && !switchBreakReached && !caseBodiesTerminate.empty();
                for (bool caseTerminates : caseBodiesTerminate)
                {
                    allCasesTerminate = allCasesTerminate && caseTerminates;
                }
                beginBlock(context, mergeLabel);
                if (allCasesTerminate)
                {
                    context.body.appendInstruction(spv::OpUnreachable, {});
                    context.blockTerminated = true;
                }
            }

            /** Emits a branch to the innermost loop merge block. */
            void emitBreakStatement(SPIRVFunctionContext &context, const UGLIR::Statement &statement)
            {
                if (context.loopTargets.empty())
                {
                    addDiagnostic(statement.sourceLocation, "break statement is not inside a loop.");
                    return;
                }
                context.loopTargets.back().breakReached = true;
                branchTo(context, context.loopTargets.back().breakLabelId);
            }

            /** Emits a branch to the innermost loop continue block. */
            void emitContinueStatement(SPIRVFunctionContext &context, const UGLIR::Statement &statement)
            {
                auto targetIter = std::find_if(context.loopTargets.rbegin(), context.loopTargets.rend(), [](const SPIRVLoopTargets &targets) {
                    return targets.continueLabelId != 0u;
                });
                if (targetIter == context.loopTargets.rend())
                {
                    addDiagnostic(statement.sourceLocation, "continue statement is not inside a loop.");
                    return;
                }
                branchTo(context, targetIter->continueLabelId);
            }

            /** Emits a UGLIR expression and returns an rvalue whenever the expression produces a value. */
            SPIRVValue emitExpression(SPIRVFunctionContext &context, const UGLIR::Expression &expression)
            {
                SPIRVValue result;
                switch (expression.kind)
                {
                case UGLIR::ExpressionKind::Literal:
                    result = emitLiteralExpression(expression);
                    break;
                case UGLIR::ExpressionKind::ThisRef:
                    if (const auto localIter = context.localPointers.find("this"); localIter != context.localPointers.end())
                    {
                        result = localIter->second;
                        break;
                    }
                    if (const auto parameterIter = context.parameterValues.find("this"); parameterIter != context.parameterValues.end())
                    {
                        result = parameterIter->second;
                        break;
                    }
                    addDiagnostic(expression.sourceLocation, "this reference was emitted outside a member-function helper context.");
                    result = makeValue(0, expression.type, expression.sourceLocation);
                    break;
                case UGLIR::ExpressionKind::DeclRef:
                    result = emitDeclRefExpression(context, expression);
                    break;
                case UGLIR::ExpressionKind::MemberRef:
                    result = emitMemberRefExpression(context, expression);
                    break;
                case UGLIR::ExpressionKind::Subscript:
                    result = emitSubscriptExpression(context, expression);
                    break;
                case UGLIR::ExpressionKind::Call:
                    result = emitCallExpression(context, expression);
                    break;
                case UGLIR::ExpressionKind::Construct:
                    result = emitConstructExpression(context, expression);
                    break;
                case UGLIR::ExpressionKind::Cast:
                    if (expression.operands.empty())
                    {
                        return failValue(expression.sourceLocation, "cast expression is missing its operand.");
                    }
                    if (isVoidTypeName(expression.type))
                    {
                        (void)emitRValue(context, expression.operands.front());
                        result = makeVoidValue();
                        break;
                    }
                    result = adaptValueToType(context, emitRValue(context, expression.operands.front()), expression.type, expression.sourceLocation);
                    break;
                case UGLIR::ExpressionKind::Binary:
                    result = emitBinaryExpression(context, expression);
                    break;
                case UGLIR::ExpressionKind::Unary:
                    result = emitUnaryExpression(context, expression);
                    break;
                case UGLIR::ExpressionKind::Conditional:
                    result = emitConditionalExpression(context, expression);
                    break;
                case UGLIR::ExpressionKind::Store:
                    result = emitStoreExpression(context, expression);
                    break;
                }
                return attachValueType(std::move(result));
            }

            // Half conversions remain explicit, but permit target contraction/reassociation.
            // Automatic NoContraction makes MoltenVK emit costly optnone arithmetic functions.
            /** Emits a UGLIR expression and loads through pointers to produce an rvalue. */
            SPIRVValue emitRValue(SPIRVFunctionContext &context, const UGLIR::Expression &expression)
            {
                return loadIfPointer(context, emitExpression(context, expression), expression.sourceLocation);
            }

            /**
             * Copies logically matching aggregate types across the computation/storage boundary.
             * Identical scalar, vector and matrix types need no copy. SPIR-V 1.4 preserves
             * member values while the downstream compiler handles physical layout conversion.
             */
            uint32_t emitLogicalTypeCopy(SPIRVFunctionContext &context,
                                         uint32_t valueId,
                                         uint32_t sourceTypeId,
                                         uint32_t targetTypeId)
            {
                if (sourceTypeId == targetTypeId)
                {
                    return valueId;
                }
                const uint32_t resultId = allocateId();
                context.body.appendInstruction(spv::OpCopyLogical, {
                    targetTypeId, resultId, valueId,
                });
                return resultId;
            }

            /** Loads memory and returns an undecorated logical value for subsequent computation. */
            SPIRVValue loadIfPointer(SPIRVFunctionContext &context, const SPIRVValue &value, const UGLIR::SourceLocation &location)
            {
                if (!value.isPointer)
                {
                    return value;
                }
                if (value.isResourceRoot)
                {
                    return failValue(location, "resource values must be accessed through a read, write, sample, or subscript operation in direct SPIR-V emission.");
                }
                const std::string valueTypeName = storageValueTypeName(value.typeName);
                const uint32_t memoryTypeId = getMemoryValueTypeId(
                    valueTypeName, value.storageClass, location);
                const uint32_t loadedId = allocateId();
                if (value.storageClass == spv::StorageClassPhysicalStorageBuffer)
                {
                    context.body.appendInstruction(spv::OpLoad, {memoryTypeId, loadedId, value.id,
                        static_cast<uint32_t>(spv::MemoryAccessAlignedMask), argumentMemoryAlignment(valueTypeName)});
                }
                else
                {
                    context.body.appendInstruction(spv::OpLoad, {memoryTypeId, loadedId, value.id});
                }
                const uint32_t resultId = emitLogicalTypeCopy(
                    context, loadedId, memoryTypeId, getTypeId(valueTypeName, location));
                return makeValue(resultId, valueTypeName, location);
            }

            /** Selects the direct SPIR-V conversion opcode between two distinct non-boolean scalar kinds. */
            static std::optional<spv::Op> selectNumericConversionOpcode(UGLIR::ScalarKind sourceKind, UGLIR::ScalarKind targetKind)
            {
                const bool sourceFloat = sourceKind == UGLIR::ScalarKind::Float || sourceKind == UGLIR::ScalarKind::Half;
                const bool targetFloat = targetKind == UGLIR::ScalarKind::Float || targetKind == UGLIR::ScalarKind::Half;
                if (sourceFloat && targetFloat)
                {
                    return spv::OpFConvert;
                }
                if (targetFloat && sourceKind == UGLIR::ScalarKind::UInt)
                {
                    return spv::OpConvertUToF;
                }
                if (targetFloat && sourceKind == UGLIR::ScalarKind::Int)
                {
                    return spv::OpConvertSToF;
                }
                if (sourceFloat && targetKind == UGLIR::ScalarKind::UInt)
                {
                    return spv::OpConvertFToU;
                }
                if (sourceFloat && targetKind == UGLIR::ScalarKind::Int)
                {
                    return spv::OpConvertFToS;
                }
                if ((sourceKind == UGLIR::ScalarKind::Int && targetKind == UGLIR::ScalarKind::UInt) ||
                    (sourceKind == UGLIR::ScalarKind::UInt && targetKind == UGLIR::ScalarKind::Int))
                {
                    return spv::OpBitcast;
                }
                return std::nullopt;
            }

            /** Returns the SPIR-V constant 0 or 1 id for one scalar numeric kind. */
            uint32_t getScalarZeroOrOneConstantId(UGLIR::ScalarKind scalarKind, bool oneValue)
            {
                switch (scalarKind)
                {
                case UGLIR::ScalarKind::Half:
                    return getHalfConstant(oneValue ? "1.0" : "0.0");
                case UGLIR::ScalarKind::Float:
                    return getFloatConstant(oneValue ? "1.0" : "0.0");
                case UGLIR::ScalarKind::UInt:
                    return getUIntConstant(oneValue ? 1u : 0u);
                case UGLIR::ScalarKind::Int:
                    return getIntConstant(oneValue ? 1u : 0u);
                default:
                    return getUIntConstant(0u);
                }
            }

            /** Converts a scalar or vector value to a same-width target type using elementwise SPIR-V conversion ops. */
            SPIRVValue convertSameWidthValue(SPIRVFunctionContext &context,
                                             const SPIRVValue &value,
                                             const std::string &canonicalSourceType,
                                             const std::string &canonicalTargetType,
                                             const UGLIR::SourceLocation &location)
            {
                const UGLIR::ScalarKind sourceKind = valueTypeScalarKind(canonicalSourceType);
                const UGLIR::ScalarKind targetKind = valueTypeScalarKind(canonicalTargetType);
                if (canonicalSourceType == canonicalTargetType || sourceKind == targetKind)
                {
                    return makeValue(value.id, canonicalTargetType, location);
                }
                const uint32_t width = valueTypeVectorWidth(canonicalTargetType);
                const uint32_t targetTypeId = getTypeId(canonicalTargetType, location);
                if (sourceKind == UGLIR::ScalarKind::Bool &&
                    (targetKind == UGLIR::ScalarKind::Float || targetKind == UGLIR::ScalarKind::Half ||
                     targetKind == UGLIR::ScalarKind::UInt || targetKind == UGLIR::ScalarKind::Int))
                {
                    const uint32_t scalarOneId = getScalarZeroOrOneConstantId(targetKind, true);
                    const uint32_t scalarZeroId = getScalarZeroOrOneConstantId(targetKind, false);
                    uint32_t oneId = scalarOneId;
                    uint32_t zeroId = scalarZeroId;
                    if (width > 1u)
                    {
                        std::vector<uint32_t> ones(width, scalarOneId);
                        std::vector<uint32_t> zeros(width, scalarZeroId);
                        oneId = emitVectorValueFromComponents(context, canonicalTargetType, ones, location).id;
                        zeroId = emitVectorValueFromComponents(context, canonicalTargetType, zeros, location).id;
                    }
                    const uint32_t resultId = emitResult(context, spv::OpSelect, targetTypeId, {
                        value.id,
                        oneId,
                        zeroId,
                    });
                    return makeValue(resultId, canonicalTargetType, location);
                }
                if (targetKind == UGLIR::ScalarKind::Bool &&
                    (sourceKind == UGLIR::ScalarKind::Float || sourceKind == UGLIR::ScalarKind::Half ||
                     sourceKind == UGLIR::ScalarKind::UInt || sourceKind == UGLIR::ScalarKind::Int))
                {
                    const bool sourceFloat = sourceKind == UGLIR::ScalarKind::Float || sourceKind == UGLIR::ScalarKind::Half;
                    const uint32_t zeroId = width > 1u ? getDefaultValueId(canonicalSourceType, location) : getScalarZeroOrOneConstantId(sourceKind, false);
                    const uint32_t resultId = emitResult(context, sourceFloat ? spv::OpFUnordNotEqual : spv::OpINotEqual, targetTypeId, {value.id, zeroId});
                    return makeValue(resultId, canonicalTargetType, location);
                }
                if (const std::optional<spv::Op> opcode = selectNumericConversionOpcode(sourceKind, targetKind))
                {
                    const uint32_t resultId = emitResult(context, *opcode, targetTypeId, {value.id});
                    return makeValue(resultId, canonicalTargetType, location);
                }
                if (width <= 1u)
                {
                    return failValue(location, "cannot convert scalar value from \"" + canonicalSourceType + "\" to \"" + canonicalTargetType + "\" for direct SPIR-V emission.");
                }
                return value;
            }

            /** Converts a scalar value to the requested scalar type when SPIR-V requires matching component types. */
            SPIRVValue convertScalarValueToType(SPIRVFunctionContext &context,
                                                const SPIRVValue &value,
                                                const std::string &targetType,
                                                const UGLIR::SourceLocation &location)
            {
                const std::optional<UGLIR::ValueTypeDescription> sourceValueType = value.valueType.has_value() ? value.valueType : describeTypeName(value.typeName);
                const std::optional<UGLIR::ValueTypeDescription> targetValueType = describeTypeName(targetType);
                const std::string sourceType = sourceValueType.has_value() ? valueTypeKey(*sourceValueType) : valueTypeKeyForName(value.typeName);
                const std::string canonicalTargetType = targetValueType.has_value() ? valueTypeKey(*targetValueType) : valueTypeKeyForName(targetType);
                return convertSameWidthValue(context, value, sourceType, canonicalTargetType, location);
            }

            /** Broadcasts a value known from syntax to be scalar even when Clang's callee type spelling is imprecise. */
            SPIRVValue broadcastScalarValueToVector(SPIRVFunctionContext &context,
                                                   const SPIRVValue &value,
                                                   const std::string &targetType,
                                                   const UGLIR::SourceLocation &location)
            {
                const std::string canonicalTargetType = valueTypeKeyForName(targetType);
                const uint32_t targetWidth = valueTypeVectorWidth(canonicalTargetType);
                if (targetWidth <= 1u)
                {
                    return convertScalarValueToType(context, value, canonicalTargetType, location);
                }
                const SPIRVValue scalarValue = convertScalarValueToType(context, value, valueTypeScalarKey(canonicalTargetType), location);
                return emitVectorValueFromComponents(context, canonicalTargetType, std::vector<uint32_t>(targetWidth, scalarValue.id), location);
            }

            /** Adapts a vector value to a narrower target type by extracting and converting each component. */
            SPIRVValue adaptNarrowVectorValue(SPIRVFunctionContext &context,
                                              const SPIRVValue &value,
                                              const std::string &canonicalSourceType,
                                              const std::string &canonicalTargetType,
                                              uint32_t targetWidth,
                                              const UGLIR::SourceLocation &location)
            {
                const std::string sourceScalarType = valueTypeScalarKey(canonicalSourceType);
                const std::string targetScalarType = valueTypeScalarKey(canonicalTargetType);
                const uint32_t sourceScalarTypeId = getTypeId(sourceScalarType, location);
                std::vector<uint32_t> componentIds;
                componentIds.reserve(targetWidth);
                for (uint32_t componentIndex = 0; componentIndex < targetWidth; ++componentIndex)
                {
                    const uint32_t extractedId = emitResult(context, spv::OpCompositeExtract, sourceScalarTypeId, {value.id, componentIndex});
                    componentIds.push_back(convertScalarValueToType(context, makeValue(extractedId, sourceScalarType, location), targetScalarType, location).id);
                }
                return emitVectorValueFromComponents(context, canonicalTargetType, componentIds, location);
            }

            /** Adapts a scalar or vector SSA value to match the requested SPIR-V target type. */
            SPIRVValue adaptValueToType(SPIRVFunctionContext &context,
                                        const SPIRVValue &value,
                                        const std::string &targetType,
                                        const UGLIR::SourceLocation &location)
            {
                if (mModule.reflection.arguments.enabled)
                {
                    if (const auto *type = findType(targetType); type != nullptr &&
                        (type->kind == UGLIR::TypeKind::Buffer || type->kind == UGLIR::TypeKind::Texture || type->kind == UGLIR::TypeKind::Sampler))
                    {
                        return makeValue(value.id, targetType, location);
                    }
                }
                const std::optional<UGLIR::ValueTypeDescription> sourceValueType = value.valueType.has_value() ? value.valueType : describeTypeName(value.typeName);
                const std::optional<UGLIR::ValueTypeDescription> targetValueType = describeTypeName(targetType);
                const std::string canonicalTargetType = targetValueType.has_value() ? valueTypeKey(*targetValueType) : valueTypeKeyForName(targetType);
                const std::string canonicalSourceType = sourceValueType.has_value() ? valueTypeKey(*sourceValueType) : valueTypeKeyForName(value.typeName);
                if (canonicalSourceType == canonicalTargetType)
                {
                    return value;
                }
                const uint32_t targetWidth = valueTypeVectorWidth(canonicalTargetType);
                const uint32_t sourceWidth = valueTypeVectorWidth(canonicalSourceType);
                if (targetWidth <= 1u)
                {
                    if (sourceWidth > 1u)
                    {
                        const std::string sourceScalarType = valueTypeScalarKey(canonicalSourceType);
                        const uint32_t componentId = emitResult(context, spv::OpCompositeExtract, getTypeId(sourceScalarType, location), {value.id, 0u});
                        return convertScalarValueToType(context, makeValue(componentId, sourceScalarType, location), canonicalTargetType, location);
                    }
                    return convertScalarValueToType(context, value, canonicalTargetType, location);
                }
                if (sourceWidth == targetWidth)
                {
                    return convertSameWidthValue(context, value, canonicalSourceType, canonicalTargetType, location);
                }
                if (sourceWidth > targetWidth)
                {
                    return adaptNarrowVectorValue(context, value, canonicalSourceType, canonicalTargetType, targetWidth, location);
                }
                if (sourceWidth != 1u)
                {
                    addDiagnostic(location, "cannot adapt vector value from \"" + canonicalSourceType + "\" to \"" + canonicalTargetType + "\" for direct SPIR-V emission.");
                    return value;
                }
                return broadcastScalarValueToVector(context, value, canonicalTargetType, location);
            }            /** Adapts a logical value and encodes its buffer layout only at the final memory store. */
            void emitTypedStore(SPIRVFunctionContext &context,
                                const SPIRVValue &pointer,
                                const SPIRVValue &value,
                                const UGLIR::SourceLocation &location)
            {
                if (pointer.storageClass == spv::StorageClassUniform)
                {
                    addDiagnostic(location, "UniformBuffer values are read-only and cannot be written by direct SPIR-V emission.");
                    return;
                }
                const std::string valueTypeName = storageValueTypeName(pointer.typeName);
                const SPIRVValue adaptedValue = adaptValueToType(context, value, valueTypeName, location);
                const uint32_t storedId = emitLogicalTypeCopy(
                    context, adaptedValue.id, getTypeId(valueTypeName, location),
                    getMemoryValueTypeId(valueTypeName, pointer.storageClass, location));
                if (pointer.storageClass == spv::StorageClassPhysicalStorageBuffer)
                {
                    context.body.appendInstruction(spv::OpStore, {pointer.id, storedId,
                        static_cast<uint32_t>(spv::MemoryAccessAlignedMask), argumentMemoryAlignment(valueTypeName)});
                }
                else
                {
                    context.body.appendInstruction(spv::OpStore, {pointer.id, storedId});
                }
            }

            /** Returns the dominant arithmetic operand type for one binary operation. */
            std::string binaryOperandTypeName(const SPIRVValue &lhs, const SPIRVValue &rhs) const
            {
                const std::string lhsType = valueTypeKeyForName(lhs.typeName);
                const std::string rhsType = valueTypeKeyForName(rhs.typeName);
                if (valueTypeVectorWidth(lhsType) > 1u)
                {
                    return lhsType;
                }
                if (valueTypeVectorWidth(rhsType) > 1u)
                {
                    return rhsType;
                }
                if (isFloatScalarValue(lhsType) || isFloatScalarValue(rhsType))
                {
                    return floatTypeKey();
                }
                if (isHalfScalarValue(lhsType) || isHalfScalarValue(rhsType))
                {
                    return halfTypeKey();
                }
                return lhsType;
            }

            /** Extends a 2D coordinate with an array layer when a texture-array SPIR-V instruction needs it. */
            SPIRVValue emitImageCoordinate(SPIRVFunctionContext &context,
                                           const UGLIR::Expression &expression,
                                           const SPIRVResourceInfo &textureResource,
                                           size_t coordinateOperandIndex,
                                           size_t layerOperandIndex,
                                           UGLIR::ScalarKind componentScalarKind)
            {
                if (expression.operands.size() <= coordinateOperandIndex)
                {
                    return failValue(expression.sourceLocation, "texture operation is missing its coordinate operand.");
                }
                const std::string componentType = spvScalarTypeKey(componentScalarKind);
                SPIRVValue coordinate = emitRValue(context, expression.operands[coordinateOperandIndex]);
                const bool isArrayTexture = textureResource.binding != nullptr && textureResource.binding->textureDimension == UGLIR::TextureDimension::Texture2DArray;
                const uint32_t expectedWidth = isArrayTexture ? 3u : valueTypeVectorWidth(coordinate.typeName);
                const std::string targetCoordinateType = spvVectorTypeKey(componentScalarKind, expectedWidth);
                if (!isArrayTexture || valueTypeVectorWidth(coordinate.typeName) >= expectedWidth)
                {
                    return adaptValueToType(context, coordinate, targetCoordinateType, expression.sourceLocation);
                }

                coordinate = adaptValueToType(context, coordinate, vectorKeyForScalar(componentType, valueTypeVectorWidth(coordinate.typeName)), expression.sourceLocation);
                SPIRVValue layerValue = layerOperandIndex < expression.operands.size()
                                            ? adaptValueToType(context, emitRValue(context, expression.operands[layerOperandIndex]), componentType, expression.operands[layerOperandIndex].sourceLocation)
                                            : makeValue(getScalarZeroOrOneConstantId(componentScalarKind, false), componentType, expression.sourceLocation);
                const SPIRVValue c0 = adaptValueToType(context, emitVectorComponentValue(context, coordinate, 0u, expression.sourceLocation), componentType, expression.sourceLocation);
                const SPIRVValue c1 = adaptValueToType(context, emitVectorComponentValue(context, coordinate, 1u, expression.sourceLocation), componentType, expression.sourceLocation);
                return emitVectorValueFromComponents(context, targetCoordinateType, {c0.id, c1.id, layerValue.id}, expression.sourceLocation);
            }

            /** Returns true when an expression is the default zero offset used by texture gather wrappers. */
            bool isZeroGatherOffsetExpression(const UGLIR::Expression &expression) const
            {
                const UGLIR::Expression *candidate = &expression;
                while (candidate->kind == UGLIR::ExpressionKind::Cast && candidate->operands.size() == 1u)
                {
                    candidate = &candidate->operands.front();
                }
                if (candidate->kind != UGLIR::ExpressionKind::Construct)
                {
                    return false;
                }
                if (candidate->constructInfo.kind != UGLIR::ConstructKind::VectorSplat ||
                    candidate->constructInfo.targetComponentCount != 2u ||
                    candidate->operands.size() != 1u)
                {
                    return false;
                }
                const UGLIR::Expression &splatValue = candidate->operands.front();
                return splatValue.kind == UGLIR::ExpressionKind::Literal &&
                       splatValue.value == "0" &&
                       isSignedIntegerScalarValue(valueTypeKeyForName(splatValue.type));
            }

            /** Emits a literal value as a SPIR-V constant. */
            SPIRVValue emitLiteralExpression(const UGLIR::Expression &expression)
            {
                const std::string literalType = valueTypeKeyForName(expression.type);
                if (valueTypeScalarKind(literalType) == UGLIR::ScalarKind::Bool)
                {
                    return makeValue(getBoolConstant(expression.value == "true" || expression.value == "1"),
                                     boolTypeKey(),
                                     expression.sourceLocation);
                }
                if (isUnsignedIntegerScalarValue(literalType))
                {
                    return makeValue(getUIntConstant(parseUnsignedLiteral(expression.value)), literalType, expression.sourceLocation);
                }
                if (isSignedIntegerScalarValue(literalType))
                {
                    return makeValue(getIntConstant(parseUnsignedLiteral(expression.value)), literalType, expression.sourceLocation);
                }
                if (isFloatLikeScalarValue(literalType))
                {
                    return makeValue(isHalfScalarValue(literalType) ? getHalfConstant(expression.value) : getFloatConstant(expression.value),
                                     literalType,
                                     expression.sourceLocation);
                }
                addDiagnostic(expression.sourceLocation, "unsupported literal type \"" + expression.type + "\" for direct SPIR-V emission.");
                return makeValue(getUIntConstant(0), "u32", expression.sourceLocation);
            }

            /** Emits a declaration reference as a parameter value or a local pointer. */
            SPIRVValue emitDeclRefExpression(SPIRVFunctionContext &context, const UGLIR::Expression &expression)
            {
                if (const auto parameterIter = context.parameterValues.find(expression.name); parameterIter != context.parameterValues.end())
                {
                    return parameterIter->second;
                }
                if (const auto localIter = context.localPointers.find(expression.name); localIter != context.localPointers.end())
                {
                    return localIter->second;
                }
                if (mModule.reflection.arguments.enabled)
                {
                    if (const auto *resource = findResourceForExpression(context, expression))
                    {
                        return emitArgumentValue(context, expression.type, resource->binding->name);
                    }
                    for (const auto &parameter : mModule.reflection.arguments.parameters)
                    {
                        if (parameter.name == expression.name)
                        {
                            return emitArgumentValue(context, parameter.type, parameter.name);
                        }
                    }
                }
                if (const auto aliasIter = context.resourceAliases.find(expression.name); aliasIter != context.resourceAliases.end())
                {
                    if (const auto stateIter = context.resourceAliasStates.find(expression.name);
                        stateIter != context.resourceAliasStates.end() && stateIter->second.resources.size() > 1u)
                    {
                        return failValue(expression.sourceLocation,
                                         "writing through or taking the address of dynamically rebound resource alias \"" +
                                             expression.name + "\" is not supported in direct SPIR-V emission.");
                    }
                    const SPIRVResourceInfo *resource = aliasIter->second;
                    SPIRVValue value = makePointerValue(resource->variableId,
                                                        expression.type,
                                                        storageClassForResource(*resource),
                                                        expression.sourceLocation,
                                                        false);
                    value.isResourceRoot = true;
                    return value;
                }
                return failValue(expression.sourceLocation, "unknown declaration reference \"" + expression.name + "\" in direct SPIR-V emission.");
            }

            /** Finds a field on a user struct type and returns its declaration order index. */
            const UGLIR::TypeField *findStructField(const std::string &typeName, const std::string &fieldName, uint32_t &fieldIndex) const
            {
                const UGLIR::Type *type = findType(typeName);
                if (type == nullptr || type->kind != UGLIR::TypeKind::Struct)
                {
                    return nullptr;
                }
                for (uint32_t index = 0; index < type->fields.size(); ++index)
                {
                    if (type->fields[index].name == fieldName)
                    {
                        fieldIndex = index;
                        return &type->fields[index];
                    }
                }
                return nullptr;
            }

            /** Returns a field index in a struct type or records a diagnostic when the field is missing. */
            uint32_t getStructFieldIndex(const std::string &typeName,
                                         const std::string &fieldName,
                                         const UGLIR::SourceLocation &location)
            {
                uint32_t fieldIndex = 0;
                if (findStructField(typeName, fieldName, fieldIndex) != nullptr)
                {
                    return fieldIndex;
                }
                addDiagnostic(location, "struct type \"" + typeName + "\" does not contain field \"" + fieldName + "\".");
                return 0;
            }

            /** Finds a reflected stage input or output variable by storage class, field name, and semantic. */
            const SPIRVStageIOInfo *findStageIOVariable(spv::StorageClass storageClass,
                                                        const std::string &name,
                                                        UGLIR::BuiltinSemanticKind semanticKind,
                                                        uint32_t semanticIndex) const
            {
                for (const SPIRVStageIOInfo &info : mStageIOVariables)
                {
                    if (info.binding == nullptr || info.storageClass != storageClass)
                    {
                        continue;
                    }
                    const bool semanticMatches = semanticKind == UGLIR::BuiltinSemanticKind::None ||
                                                 (info.binding->semanticKind == semanticKind && info.binding->semanticIndex == semanticIndex);
                    if (info.binding->name == name && semanticMatches)
                    {
                        return &info;
                    }
                }
                for (const SPIRVStageIOInfo &info : mStageIOVariables)
                {
                    if (info.binding == nullptr || info.storageClass != storageClass)
                    {
                        continue;
                    }
                    if (info.binding->name == name)
                    {
                        return &info;
                    }
                }
                return nullptr;
            }

            /** Emits a pointer to a field inside a local or parameter struct value. */
            SPIRVValue emitStructMemberPointer(SPIRVFunctionContext &context,
                                                const UGLIR::Expression &expression)
            {
                if (expression.operands.empty())
                {
                    return {};
                }
                const SPIRVValue basePointer = emitMemberBasePointer(context, expression.operands.front());
                if (!basePointer.isPointer)
                {
                    return {};
                }
                const std::vector<uint32_t> componentIndices = getVectorComponentIndices(expression.name);
                if (componentIndices.size() == 1u && valueTypeVectorWidth(basePointer.typeName) > 1u)
                {
                    return emitMemberPointer(context, basePointer,
                        valueTypeScalarKey(basePointer.typeName), componentIndices.front(),
                        expression.sourceLocation);
                }
                uint32_t fieldIndex = 0;
                const UGLIR::TypeField *field = findStructField(basePointer.typeName, expression.name, fieldIndex);
                if (field == nullptr)
                {
                    return {};
                }
                return emitMemberPointer(context, basePointer, field->type, fieldIndex, field->sourceLocation);
            }

            /** Resolves an assignable member base while preserving its original memory class. */
            SPIRVValue emitMemberBasePointer(SPIRVFunctionContext &context,
                                             const UGLIR::Expression &expression)
            {
                SPIRVValue basePointer;
                if (expression.kind == UGLIR::ExpressionKind::DeclRef ||
                    expression.kind == UGLIR::ExpressionKind::Subscript ||
                    expression.kind == UGLIR::ExpressionKind::MemberRef ||
                    expression.kind == UGLIR::ExpressionKind::Cast ||
                    expression.kind == UGLIR::ExpressionKind::Construct)
                {
                    basePointer = emitLValue(context, expression);
                }
                if (!basePointer.isPointer)
                {
                    basePointer = emitExpression(context, expression);
                }
                return basePointer;
            }

            /** Addresses a struct member or vector component in its parent's memory representation. */
            SPIRVValue emitMemberPointer(SPIRVFunctionContext &context,
                                         const SPIRVValue &basePointer,
                                         const std::string &memberTypeName,
                                         uint32_t memberIndex,
                                         const UGLIR::SourceLocation &location)
            {
                const uint32_t pointerTypeId = getPointerTypeId(getMemoryValueTypeId(memberTypeName, basePointer.storageClass, location), basePointer.storageClass);
                const uint32_t resultId = emitResult(context, spv::OpAccessChain, pointerTypeId, {basePointer.id, getUIntConstant(memberIndex)});
                return makePointerValue(resultId, memberTypeName, basePointer.storageClass, location, false);
            }

            /** Identifies buffer or workgroup storage without evaluating the expression or following copied values. */
            bool isStorageAccessExpression(const SPIRVFunctionContext &context, const UGLIR::Expression &expression) const
            {
                if (const SPIRVResourceInfo *resource = findResourceForExpression(context, expression);
                    resource != nullptr && resource->binding != nullptr && resource->binding->kind == UGLIR::ResourceKind::StorageBuffer)
                {
                    return true;
                }
                if (expression.kind == UGLIR::ExpressionKind::DeclRef)
                {
                    const auto pointer = context.localPointers.find(expression.name);
                    return pointer != context.localPointers.end() && pointer->second.storageClass == spv::StorageClassWorkgroup;
                }
                if (expression.operands.empty())
                {
                    return false;
                }
                if (expression.kind == UGLIR::ExpressionKind::MemberRef)
                {
                    if (valueTypeVectorWidth(valueTypeKeyForName(expression.operands.front().type)) > 1u && expression.name.size() != 1u)
                    {
                        return false;
                    }
                    return isStorageAccessExpression(context, expression.operands.front());
                }
                if (expression.kind == UGLIR::ExpressionKind::Subscript ||
                    (expression.kind == UGLIR::ExpressionKind::Cast &&
                     valueTypeKeyForName(expression.type) == valueTypeKeyForName(expression.operands.front().type)))
                {
                    return isStorageAccessExpression(context, expression.operands.front());
                }
                return false;
            }

            /** Emits a member reference, including exact integer storage loads, component extraction, and resource path folding. */
            SPIRVValue emitMemberRefExpression(SPIRVFunctionContext &context, const UGLIR::Expression &expression)
            {
                if (mModule.reflection.arguments.enabled && !expression.operands.empty())
                {
                    if (const auto *bufferType = findType(expression.operands.front().type);
                        bufferType != nullptr && bufferType->kind == UGLIR::TypeKind::Buffer && bufferType->resourceKind == UGLIR::ResourceKind::UniformBuffer)
                    {
                        const auto base = emitArgumentBufferPointer(context, expression.operands.front(), getUIntConstant(0));
                        uint32_t fieldIndex = 0;
                        if (const auto *field = findStructField(base.typeName, expression.name, fieldIndex))
                        {
                            return loadIfPointer(context, emitMemberPointer(context, base, field->type, fieldIndex, expression.sourceLocation), expression.sourceLocation);
                        }
                    }
                }
                if (!mModule.reflection.arguments.enabled)
                {
                    if (const SPIRVResourceInfo *resource = findResourceForExpression(context, expression))
                    {
                        SPIRVValue value = makePointerValue(resource->variableId,
                                                            resource->binding->elementType,
                                                            storageClassForResource(*resource),
                                                            expression.sourceLocation,
                                                            false);
                        value.isResourceRoot = true;
                        return value;
                    }
                }
                if (expression.operands.empty())
                {
                    return makeValue(0, expression.type, expression.sourceLocation);
                }
	                if (const SPIRVResourceInfo *baseResource = findResourceForExpression(context, expression.operands.front());
	                    baseResource != nullptr &&
	                    baseResource->binding != nullptr &&
	                    baseResource->binding->kind == UGLIR::ResourceKind::UniformBuffer)
	                {
	                    return emitUniformBufferFieldLoad(context, expression.sourceLocation, *baseResource, expression.name);
	                }
                if (const auto valueType = UGLIR::describeValueType(mModule, expression.type);
                    !expression.name.empty() && valueType.has_value() && valueType->matrixColumns == 0u && valueType->bitWidth == 32u &&
                    (valueType->scalarKind == UGLIR::ScalarKind::Int || valueType->scalarKind == UGLIR::ScalarKind::UInt) &&
                    isStorageAccessExpression(context, expression.operands.front()) &&
                    (getVectorComponentIndices(expression.name).size() <= 1u || valueType->vectorWidth == 1u))
                {
                    return loadIfPointer(context, emitStructMemberPointer(context, expression), expression.sourceLocation);
                }
                SPIRVValue baseValue = emitExpression(context, expression.operands.front());
                if (expression.name.empty())
                {
                    return loadIfPointer(context, baseValue, expression.sourceLocation);
                }

                if (baseValue.isPointer)
                {
                    uint32_t fieldIndex = 0;
                    if (const UGLIR::TypeField *field = findStructField(baseValue.typeName, expression.name, fieldIndex))
                    {
                        return loadIfPointer(context, emitMemberPointer(context, baseValue, field->type, fieldIndex, field->sourceLocation), field->sourceLocation);
                    }
                }
                else
                {
                    uint32_t fieldIndex = 0;
                    if (const UGLIR::TypeField *field = findStructField(baseValue.typeName, expression.name, fieldIndex))
                    {
                        return makeValue(emitResult(context, spv::OpCompositeExtract, getTypeId(field->type, field->sourceLocation), {baseValue.id, fieldIndex}), field->type, field->sourceLocation);
                    }
                }

                if (const SPIRVStageIOInfo *stageInput = findStageIOVariable(spv::StorageClassInput, expression.name, UGLIR::BuiltinSemanticKind::None, 0u))
                {
                    return makeValue(emitResult(context, spv::OpLoad, getTypeId(stageInput->binding->type, expression.sourceLocation), {stageInput->variableId}), stageInput->binding->type, expression.sourceLocation);
                }

                const std::vector<uint32_t> componentIndices = getVectorComponentIndices(expression.name);
                if (!componentIndices.empty())
                {
                    baseValue = loadIfPointer(context, baseValue, expression.sourceLocation);
                    const std::string componentTypeName = valueTypeScalarKey(baseValue.typeName);
                    const std::string resultTypeName = componentIndices.size() == 1u
                                                           ? componentTypeName
                                                           : vectorKeyForScalar(componentTypeName, static_cast<uint32_t>(componentIndices.size()));
                    const uint32_t resultTypeId = getTypeId(resultTypeName, expression.sourceLocation);
                    if (componentIndices.size() == 1u)
                    {
                        return makeValue(emitResult(context, spv::OpCompositeExtract, resultTypeId, {baseValue.id, componentIndices.front()}), resultTypeName, expression.sourceLocation);
                    }
                    std::vector<uint32_t> shuffleOps{baseValue.id, baseValue.id};
                    shuffleOps.insert(shuffleOps.end(), componentIndices.begin(), componentIndices.end());
                    return makeValue(emitResultVec(context, spv::OpVectorShuffle, resultTypeId, shuffleOps), resultTypeName, expression.sourceLocation);
                }

                return failValue(expression.sourceLocation, "unsupported member reference \"" + expression.name + "\" for direct SPIR-V emission.");
            }

            /** Emits an indexed OpSwitch dispatch with per-case value emission and merges results via OpPhi. */
            template <typename CaseEmitter>
            uint32_t emitIndexedSwitchPhi(SPIRVFunctionContext &context,
                                          uint32_t selectorId,
                                          uint32_t caseCount,
                                          uint32_t resultTypeId,
                                          bool includeZeroCaseLiteral,
                                          CaseEmitter &&emitCaseValue)
            {
                std::vector<uint32_t> caseLabels;
                caseLabels.reserve(caseCount);
                for (uint32_t idx = 0u; idx < caseCount; ++idx)
                {
                    caseLabels.push_back(allocateId());
                }
                const uint32_t mergeLabel = allocateId();
                std::vector<uint32_t> switchOperands{selectorId, caseLabels.front()};
                for (uint32_t idx = includeZeroCaseLiteral ? 0u : 1u; idx < caseCount; ++idx)
                {
                    switchOperands.push_back(idx);
                    switchOperands.push_back(caseLabels[idx]);
                }
                context.body.appendInstruction(spv::OpSelectionMerge, {mergeLabel, static_cast<uint32_t>(spv::SelectionControlMaskNone)});
                context.body.appendInstruction(spv::OpSwitch, switchOperands);
                context.blockTerminated = true;

                std::vector<uint32_t> phiOperands;
                phiOperands.reserve(caseCount * 2u);
                for (uint32_t idx = 0u; idx < caseCount; ++idx)
                {
                    beginBlock(context, caseLabels[idx]);
                    phiOperands.push_back(emitCaseValue(idx));
                    phiOperands.push_back(caseLabels[idx]);
                    branchTo(context, mergeLabel);
                }
                beginBlock(context, mergeLabel);
                return emitResultVec(context, spv::OpPhi, resultTypeId, phiOperands);
            }

            /** Emits a read from a fixed-size array SSA value without materializing it into Function storage. */
            SPIRVValue emitFixedArrayValueElementRead(SPIRVFunctionContext &context,
                                                      const SPIRVValue &arrayValue,
                                                      const UGLIR::Type &arrayType,
                                                      const UGLIR::Expression &indexExpression,
                                                      const UGLIR::SourceLocation &location)
            {
                if (arrayType.elementType.empty() || arrayType.arrayCount == 0)
                {
                    return failValue(location, "fixed array value subscript requires a known element type and element count.");
                }
                const std::string elementValueType = storageValueTypeName(arrayType.elementType);
                const uint32_t elementTypeId = getTypeId(elementValueType, location);
                if (const std::optional<uint32_t> literalIndex = getSwitchCaseLiteral(indexExpression))
                {
                    if (*literalIndex >= arrayType.arrayCount)
                    {
                        return failValue(indexExpression.sourceLocation, "fixed array value subscript index is out of bounds.");
                    }
                    return makeValue(emitResult(context, spv::OpCompositeExtract, elementTypeId, {arrayValue.id, *literalIndex}), elementValueType, location);
                }

                const SPIRVValue index = adaptValueToType(context, emitRValue(context, indexExpression), "u32", indexExpression.sourceLocation);
                // Phi accepts aggregate values in SPIR-V 1.3; default arm preserves element zero for out-of-range dynamic index.
                const uint32_t resultId = emitIndexedSwitchPhi(context, index.id, arrayType.arrayCount, elementTypeId, false, [&](uint32_t arrayIndex) {
                    return emitResult(context, spv::OpCompositeExtract, elementTypeId, {arrayValue.id, arrayIndex});
                });
                return makeValue(resultId, elementValueType, location);
            }

            /** Returns the cached PhysicalStorageBuffer block type for uint64 bindless texture handle tables (uvec2 stride 8). */
            uint32_t getBindlessHandleTableBlockTypeId(const UGLIR::SourceLocation &location)
            {
                if (mBindlessHandleTableBlockTypeId != 0u)
                {
                    return mBindlessHandleTableBlockTypeId;
                }
                const uint32_t runtimeArrayId = emitType(spv::OpTypeRuntimeArray, {getVectorTypeIdForShape("u32", 2u, location)});
                emitDecorate(runtimeArrayId, spv::DecorationArrayStride, 8u);
                const uint32_t blockTypeId = emitType(spv::OpTypeStruct, {runtimeArrayId});
                emitMemberDecorate(blockTypeId, 0u, spv::DecorationOffset, 0u);
                emitMemberDecorate(blockTypeId, 0u, spv::DecorationNonWritable);
                decorateBlockTypeOnce(blockTypeId);
                mBindlessHandleTableBlockTypeId = blockTypeId;
                return blockTypeId;
            }

            /** Loads one 32-bit VKArgumentTable sampled-image slot from a 64-bit bindless handle buffer via BDA. */
            SPIRVValue emitBindlessTextureHandleLoad(SPIRVFunctionContext &context,
                                                     const UGLIR::ResourceBinding &binding,
                                                     const UGLIR::Expression &indexExpression,
                                                     const std::string &resultType,
                                                     const UGLIR::SourceLocation &location)
            {
                const SPIRVValue index = adaptValueToType(context, emitRValue(context, indexExpression), uintTypeKey(), indexExpression.sourceLocation);
                const SPIRVValue address = emitVectorValueFromComponents(context, spvVectorTypeKey(UGLIR::ScalarKind::UInt, 2u), {
                    emitArgumentWord(context, binding.argumentAddressOffset / 4u),
                    emitArgumentWord(context, binding.argumentAddressOffset / 4u + 1u),
                }, location);
                const uint32_t basePtrId = emitResult(context, spv::OpBitcast, getPointerTypeId(getBindlessHandleTableBlockTypeId(location), spv::StorageClassPhysicalStorageBuffer), {address.id});
                const uint32_t uvec2TypeId = getVectorTypeIdForShape("u32", 2u, location);
                const uint32_t elemPtrId = emitResult(context, spv::OpAccessChain, getPointerTypeId(uvec2TypeId, spv::StorageClassPhysicalStorageBuffer), {basePtrId, getUIntConstant(0u), index.id});
                const uint32_t handlePairId = emitResult(context, spv::OpLoad, uvec2TypeId, {elemPtrId, static_cast<uint32_t>(spv::MemoryAccessAlignedMask), 8u});
                return makeValue(emitResult(context, spv::OpCompositeExtract, getUIntTypeId(), {handlePairId, 0u}), resultType, location);
            }

            /** Emits a subscript expression by loading from the subscript lvalue pointer. */
            SPIRVValue emitSubscriptExpression(SPIRVFunctionContext &context, const UGLIR::Expression &expression)
            {
                if (expression.operands.size() >= 2u)
                {
                    if (expression.operands[0].kind == UGLIR::ExpressionKind::DeclRef &&
                        context.resourceAliasStates.find(expression.operands[0].name) != context.resourceAliasStates.end())
                    {
                        return emitResourceAliasSubscriptLoad(context,
                                                              expression.operands[0].name,
                                                              expression.operands[1],
                                                              expression.sourceLocation);
                    }

                    if (const SPIRVResourceInfo *baseResource = findResourceForExpression(context, expression.operands[0]);
                        baseResource != nullptr && baseResource->binding != nullptr &&
                        UGLIR::isBindlessTextureHandleBufferResource(*baseResource->binding))
                    {
                        return emitBindlessTextureHandleLoad(context,
                                                             *baseResource->binding,
                                                             expression.operands[1],
                                                             expression.type,
                                                             expression.sourceLocation);
                    }

                    if ((mModule.reflection.arguments.enabled && isArgumentBufferExpression(context, expression.operands[0])) ||
                        findResourceForExpression(context, expression.operands[0]) != nullptr)
                    {
                        return loadIfPointer(context, emitSubscriptPointer(context, expression), expression.sourceLocation);
                    }

                    const UGLIR::Type *baseExpressionType = findType(expression.operands[0].type);
                    if (baseExpressionType == nullptr)
                    {
                        baseExpressionType = findType(valueTypeKeyForName(expression.operands[0].type));
                    }
                    if (baseExpressionType != nullptr && baseExpressionType->kind == UGLIR::TypeKind::Vector &&
                        (baseExpressionType->scalarKind == UGLIR::ScalarKind::Int || baseExpressionType->scalarKind == UGLIR::ScalarKind::UInt) &&
                        isStorageAccessExpression(context, expression.operands[0]))
                    {
                        return loadIfPointer(context, emitSubscriptPointer(context, expression), expression.sourceLocation);
                    }
                    if (baseExpressionType != nullptr && baseExpressionType->kind == UGLIR::TypeKind::Array)
                    {
                        SPIRVValue baseValue = emitExpression(context, expression.operands[0]);
                        if (!baseValue.isPointer)
                        {
                            return emitFixedArrayValueElementRead(context, baseValue, *baseExpressionType, expression.operands[1], expression.sourceLocation);
                        }
                        return loadIfPointer(context, emitSubscriptPointer(context, expression), expression.sourceLocation);
                    }

                    SPIRVValue baseValue = emitRValue(context, expression.operands[0]);
                    if (const std::optional<SPIRVMatrixShape> matrixShape = matrixShapeForRegisteredType(baseValue.typeName);
                        matrixShape.has_value())
                    {
                        if (const std::optional<uint32_t> rowIndex = getSwitchCaseLiteral(expression.operands[1]))
                        {
                            return emitMatrixRowValue(context, baseValue, *rowIndex, expression.sourceLocation);
                        }
                        const SPIRVValue dynamicRowIndex = emitRValue(context, expression.operands[1]);
                        if (dynamicRowIndex.id == 0u)
                        {
                            return {};
                        }
                        const uint32_t scalarTypeId = getTypeId(matrixShape->scalarTypeName, expression.sourceLocation);
                        std::vector<uint32_t> rowComponents;
                        rowComponents.reserve(matrixShape->columnCount);
                        for (uint32_t columnIndex = 0u; columnIndex < matrixShape->columnCount; ++columnIndex)
                        {
                            const SPIRVValue columnValue = emitMatrixColumnValue(context, baseValue, columnIndex, expression.sourceLocation);
                            if (columnValue.id == 0u)
                            {
                                return {};
                            }
                            rowComponents.push_back(emitResult(context, spv::OpVectorExtractDynamic, scalarTypeId, {columnValue.id, dynamicRowIndex.id}));
                        }
                        return emitVectorValueFromComponents(context, matrixShape->rowVectorTypeName, rowComponents, expression.sourceLocation);
                    }

                    if (valueTypeVectorWidth(baseValue.typeName) > 1u)
                    {
                        const std::string resultType = valueTypeScalarKey(baseValue.typeName);
                        const uint32_t resultTypeId = getTypeId(resultType, expression.sourceLocation);
                        const uint32_t resultId = getSwitchCaseLiteral(expression.operands[1]).has_value()
                                                      ? emitResult(context, spv::OpCompositeExtract, resultTypeId, {baseValue.id, *getSwitchCaseLiteral(expression.operands[1])})
                                                      : emitResult(context, spv::OpVectorExtractDynamic, resultTypeId, {baseValue.id, emitRValue(context, expression.operands[1]).id});
                        return makeValue(resultId, resultType, expression.sourceLocation);
                    }
                }
                return loadIfPointer(context, emitSubscriptPointer(context, expression), expression.sourceLocation);
            }

            /** Loads one element from a concrete storage buffer resource. */
            SPIRVValue emitStorageBufferElementLoad(SPIRVFunctionContext &context,
                                                    const SPIRVResourceInfo &resource,
                                                    const SPIRVValue &index,
                                                    const UGLIR::SourceLocation &location)
            {
                return emitStorageBufferElementLoad(context, resource, index.id, location);
            }

            /** Emits a load through a resource alias whose concrete resource is selected at runtime. */
            SPIRVValue emitResourceAliasSubscriptLoad(SPIRVFunctionContext &context,
                                                      const std::string &aliasName,
                                                      const UGLIR::Expression &indexExpression,
                                                      const UGLIR::SourceLocation &location)
            {
                auto stateIter = context.resourceAliasStates.find(aliasName);
                if (stateIter == context.resourceAliasStates.end() || stateIter->second.resources.empty())
                {
                    addDiagnostic(location, "resource alias \"" + aliasName + "\" was used before it was assigned.");
                    return {};
                }

                const SPIRVResourceAliasState &state = stateIter->second;
                const SPIRVResourceInfo *firstResource = state.resources.front();
                if (firstResource == nullptr || firstResource->binding == nullptr)
                {
                    addDiagnostic(location, "resource alias \"" + aliasName + "\" has an invalid first resource.");
                    return {};
                }
                for (const SPIRVResourceInfo *resource : state.resources)
                {
                    if (resource == nullptr || resource->binding == nullptr ||
                        resource->binding->kind != UGLIR::ResourceKind::StorageBuffer ||
                        resource->binding->elementType != firstResource->binding->elementType)
                    {
                        addDiagnostic(location, "resource alias \"" + aliasName + "\" mixes incompatible storage buffer resources.");
                        return {};
                    }
                }

                const SPIRVValue index = emitRValue(context, indexExpression);
                if (state.resources.size() == 1u)
                {
                    return emitStorageBufferElementLoad(context, *firstResource, index, location);
                }

                const uint32_t selectorId = emitResult(context, spv::OpLoad, getUIntTypeId(), {state.selectorPointerId});
                const uint32_t resultTypeId = getTypeId(firstResource->binding->elementType, location);
                const uint32_t resultId = emitIndexedSwitchPhi(context, selectorId, static_cast<uint32_t>(state.resources.size()), resultTypeId, true, [&](uint32_t indexValue) {
                    return emitStorageBufferElementLoad(context, *state.resources[indexValue], index, location).id;
                });
                return makeValue(resultId, firstResource->binding->elementType, location);
            }

            /** Emits a resource-access call (UniformBufferRead fast path plus the bound-resource texture/input-attachment intrinsics). Returns true when the kind matched and result was stored. */
            bool emitResourceAccessCall(SPIRVFunctionContext &context, const UGLIR::Expression &expression, SPIRVValue &result)
            {
                if (mModule.reflection.arguments.enabled && expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::UniformBufferRead && !expression.operands.empty())
                {
                    result = loadIfPointer(context, emitArgumentBufferPointer(context, expression.operands.front(), getUIntConstant(0)), expression.sourceLocation);
                    return true;
                }
                switch (expression.intrinsicCallKind)
                {
                case UGLIR::IntrinsicCallKind::UniformBufferRead:
                case UGLIR::IntrinsicCallKind::InputAttachmentRead:
                case UGLIR::IntrinsicCallKind::TextureRead:
                case UGLIR::IntrinsicCallKind::TextureWrite:
                case UGLIR::IntrinsicCallKind::TextureSample:
                case UGLIR::IntrinsicCallKind::TextureSampleLevel:
                case UGLIR::IntrinsicCallKind::TextureSampleGrad:
                case UGLIR::IntrinsicCallKind::TextureGather:
                case UGLIR::IntrinsicCallKind::TextureGatherRed:
                case UGLIR::IntrinsicCallKind::TextureGatherGreen:
                case UGLIR::IntrinsicCallKind::TextureGatherBlue:
                case UGLIR::IntrinsicCallKind::TextureGatherAlpha:
                case UGLIR::IntrinsicCallKind::TextureGetDimensions:
                    if (expression.operands.empty())
                    {
                        addDiagnostic(expression.sourceLocation, "resource intrinsic call is missing its resource operand.");
                        result = {};
                        return true;
                    }
                    if (const SPIRVResourceInfo *resource = mModule.reflection.arguments.enabled &&
                        expression.intrinsicCallKind != UGLIR::IntrinsicCallKind::InputAttachmentRead ?
                        findOpaqueArgumentResource(expression.operands.front().type) : findResourceForExpression(context, expression.operands.front()))
                    {
                        if (resource->binding != nullptr &&
                            resource->binding->kind == UGLIR::ResourceKind::UniformBuffer &&
                            (expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::UniformBufferRead ||
                             expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::TextureRead))
                        {
                            result = emitUniformBufferResourceLoad(context, expression.sourceLocation, *resource);
                            return true;
                        }
                        if (resource->binding != nullptr &&
                            resource->binding->kind == UGLIR::ResourceKind::InputAttachment &&
                            (expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::InputAttachmentRead ||
                             expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::TextureRead))
                        {
                            result = emitPixelLocalInputAttachmentReadCall(context, expression, *resource);
                            return true;
                        }
                        if (expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::TextureWrite)
                        {
                            result = emitStorageImageWriteCall(context, expression, *resource);
                            return true;
                        }
                        if (expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::TextureSample ||
                            expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::TextureSampleLevel ||
                            expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::TextureSampleGrad)
                        {
                            result = emitTextureSampleCall(context, expression, *resource);
                            return true;
                        }
                        if (expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::TextureGather ||
                            expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::TextureGatherRed ||
                            expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::TextureGatherGreen ||
                            expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::TextureGatherBlue ||
                            expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::TextureGatherAlpha)
                        {
                            result = emitTextureGatherCall(context, expression, *resource);
                            return true;
                        }
                        if (expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::TextureRead)
                        {
                            result = emitTextureReadCall(context, expression, *resource);
                            return true;
                        }
                        if (expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::TextureGetDimensions)
                        {
                            result = emitTextureDimensionsCall(context, expression, *resource);
                            return true;
                        }
                    }
                    addDiagnostic(expression.sourceLocation, "resource intrinsic call could not resolve a reflected resource operand.");
                    result = {};
                    return true;
                default:
                    break;
                }
                return false;
            }

            /** Emits the non-resource non-math intrinsic calls (discard, clip, barriers, atomics, wave, bitcast, min/max). Returns true when the kind matched and result was stored. */
            bool emitNonMathIntrinsicCall(SPIRVFunctionContext &context, const UGLIR::Expression &expression, SPIRVValue &result)
            {
                if (isWaveIntrinsicCallKind(expression.intrinsicCallKind))
                {
                    result = emitWaveIntrinsicCall(context, expression);
                    return true;
                }
                switch (expression.intrinsicCallKind)
                {
                case UGLIR::IntrinsicCallKind::DiscardFragment:
                    context.body.appendInstruction(spv::OpKill, {});
                    context.blockTerminated = true;
                    result = makeVoidValue();
                    return true;
                case UGLIR::IntrinsicCallKind::Clip:
                    result = emitClipCall(context, expression);
                    return true;
                case UGLIR::IntrinsicCallKind::GroupMemoryBarrier:
                case UGLIR::IntrinsicCallKind::GroupMemoryBarrierWithGroupSync:
                case UGLIR::IntrinsicCallKind::DeviceMemoryBarrier:
                case UGLIR::IntrinsicCallKind::DeviceMemoryBarrierWithGroupSync:
                case UGLIR::IntrinsicCallKind::AllMemoryBarrier:
                case UGLIR::IntrinsicCallKind::AllMemoryBarrierWithGroupSync:
                    emitBarrierCall(context, expression);
                    result = makeVoidValue();
                    return true;
                case UGLIR::IntrinsicCallKind::AtomicAdd:
                case UGLIR::IntrinsicCallKind::AtomicAnd:
                case UGLIR::IntrinsicCallKind::AtomicOr:
                case UGLIR::IntrinsicCallKind::AtomicMin:
                case UGLIR::IntrinsicCallKind::AtomicMax:
                case UGLIR::IntrinsicCallKind::AtomicLoad:
                case UGLIR::IntrinsicCallKind::AtomicStore:
                case UGLIR::IntrinsicCallKind::AtomicCompareExchange:
                    result = emitAtomicCall(context, expression);
                    return true;
                case UGLIR::IntrinsicCallKind::BitcastAsFloat:
                case UGLIR::IntrinsicCallKind::BitcastAsUInt:
                case UGLIR::IntrinsicCallKind::BitcastAsInt:
                    result = emitBitcastIntrinsicCall(context, expression);
                    return true;
                case UGLIR::IntrinsicCallKind::MathMin:
                case UGLIR::IntrinsicCallKind::MathMax:
                    result = emitMinMaxCall(context, expression);
                    return true;
                default:
                    return false;
                }
            }

            /** Emits a user-function call after intrinsic dispatch; emits the function-call instruction and any pointer-argument copy-backs. Returns true when the value was stored in result. */
            bool emitFunctionCall(SPIRVFunctionContext &context, const UGLIR::Expression &expression, SPIRVValue &result)
            {
                const auto iter = mFunctionsByName.find(expression.name);
                if (iter == mFunctionsByName.end())
                {
                    addDiagnostic(expression.sourceLocation, "unsupported function call \"" + expression.name + "\" for direct SPIR-V emission.");
                    result = {};
                    return true;
                }
                std::vector<uint32_t> operands;
                const std::string resultType = expression.type.empty() || findType(expression.type) == nullptr
                                                   ? iter->second.function->returnType
                                                   : expression.type;
                const uint32_t resultId = allocateId();
                operands.push_back(getTypeId(resultType, expression.sourceLocation));
                operands.push_back(resultId);
                operands.push_back(iter->second.functionId);
                size_t emittedArgumentIndex = 0;
                size_t parameterIndex = 0;
                std::vector<SPIRVPointerArgumentCopyBack> pointerArgumentCopyBacks;
                for (const UGLIR::Expression &argument : expression.operands)
                {
                    const UGLIR::FunctionParameter *targetParameter =
                        parameterIndex < iter->second.function->parameters.size()
                            ? &iter->second.function->parameters[parameterIndex]
                            : nullptr;
                    ++parameterIndex;
                    if (isResourceAliasType(argument.type))
                    {
                        continue;
                    }
                    const bool argumentIsPointer = emittedArgumentIndex < iter->second.parameterIsPointer.size() &&
                                                   iter->second.parameterIsPointer[emittedArgumentIndex];
                    if (argumentIsPointer)
                    {
                        const SPIRVValue argumentPointer = emitLValue(context, argument);
                        if (argumentPointer.id == 0 || !argumentPointer.isPointer)
                        {
                            addDiagnostic(argument.sourceLocation, "helper pointer argument is not assignable in direct SPIR-V emission.");
                            operands.push_back(0);
                        }
                        else if (targetParameter == nullptr)
                        {
                            addDiagnostic(argument.sourceLocation, "helper pointer argument is missing its target parameter metadata.");
                            operands.push_back(argumentPointer.id);
                        }
                        else
                        {
                            const bool ordinaryReferenceParameter = targetParameter->isReference &&
                                                                     targetParameter->passingMode == UGLIR::ParameterPassingMode::Value;
                            const bool ordinaryMutableReference = ordinaryReferenceParameter &&
                                                                  !targetParameter->isConstReference;
                            const bool explicitValueResultParameter =
                                targetParameter->passingMode == UGLIR::ParameterPassingMode::Out ||
                                targetParameter->passingMode == UGLIR::ParameterPassingMode::InOut;
                            if (ordinaryReferenceParameter &&
                                (!argumentPointer.isMemoryObjectDeclaration || argumentPointer.storageClass != spv::StorageClassFunction))
                            {
                                if (ordinaryMutableReference)
                                {
                                    addDiagnostic(argument.sourceLocation,
                                                  "ordinary mutable reference argument requires a function-local memory object; "
                                                  "a non-memory-object temporary would not preserve aliasing.");
                                }
                                else
                                {
                                    addDiagnostic(argument.sourceLocation,
                                                  "ordinary const reference argument requires a function-local memory object; "
                                                  "a temporary would not preserve aliasing.");
                                }
                                operands.push_back(argumentPointer.id);
                            }
                            else if (explicitValueResultParameter && argumentPointer.storageClass != spv::StorageClassFunction)
                            {
                                addDiagnostic(argument.sourceLocation,
                                              "OUT/INOUT argument cannot cross a non-function SPIR-V storage class; "
                                              "value-result copyback is supported only for function storage.");
                                operands.push_back(argumentPointer.id);
                            }
                            else if (argumentPointer.isMemoryObjectDeclaration)
                            {
                                operands.push_back(argumentPointer.id);
                            }
                            else
                            {
                                const std::string temporaryKey = makePointerArgumentTemporaryKey(expression.name,
                                                                                                 emittedArgumentIndex,
                                                                                                 argument,
                                                                                                 targetParameter->type);
                                const auto temporaryIter = context.pointerArgumentTemporaries.find(temporaryKey);
                                if (temporaryIter == context.pointerArgumentTemporaries.end())
                                {
                                    addDiagnostic(argument.sourceLocation, "helper pointer argument is missing its predeclared SPIR-V temporary.");
                                    operands.push_back(argumentPointer.id);
                                }
                                else
                                {
                                    const SPIRVValue argumentValue = adaptValueToType(context,
                                                                                      loadIfPointer(context, argumentPointer, argument.sourceLocation),
                                                                                      targetParameter->type,
                                                                                      argument.sourceLocation);
                                    emitTypedStore(context, temporaryIter->second, argumentValue, argument.sourceLocation);
                                    operands.push_back(temporaryIter->second.id);
                                    pointerArgumentCopyBacks.push_back(SPIRVPointerArgumentCopyBack{
                                        .destinationPointer = argumentPointer,
                                        .temporaryPointer = temporaryIter->second,
                                        .sourceLocation = argument.sourceLocation,
                                    });
                                }
                            }
                        }
                    }
                    else
                    {
                        SPIRVValue argumentValue;
                        if (targetParameter != nullptr)
                        {
                            if (const SPIRVResourceInfo *resource = findResourceForExpression(context, argument);
                                resource != nullptr &&
                                resource->binding != nullptr &&
                                resource->binding->kind == UGLIR::ResourceKind::UniformBuffer &&
                                resource->binding->elementType == targetParameter->type)
                            {
                                argumentValue = emitUniformBufferResourceLoad(context, argument.sourceLocation, *resource);
                            }
                        }
                        if (argumentValue.id == 0)
                        {
                            argumentValue = emitRValue(context, argument);
                        }
                        if (targetParameter != nullptr)
                        {
                            argumentValue = adaptValueToType(context, argumentValue, targetParameter->type, argument.sourceLocation);
                        }
                        operands.push_back(argumentValue.id);
                    }
                    ++emittedArgumentIndex;
                }
                context.body.appendInstruction(spv::OpFunctionCall, operands);
                for (const SPIRVPointerArgumentCopyBack &copyBack : pointerArgumentCopyBacks)
                {
                    emitTypedStore(context,
                                   copyBack.destinationPointer,
                                   loadIfPointer(context, copyBack.temporaryPointer, copyBack.sourceLocation),
                                   copyBack.sourceLocation);
                }
                result = makeValue(resultId, resultType, expression.sourceLocation);
                return true;
            }

            /** Emits one UGL call expression through the intrinsic dispatch groups, then the user-function path. */
            SPIRVValue emitCallExpression(SPIRVFunctionContext &context, const UGLIR::Expression &expression)
            {
                SPIRVValue result;
                if (emitResourceAccessCall(context, expression, result))
                {
                    return result;
                }
                if (emitNonMathIntrinsicCall(context, expression, result))
                {
                    return result;
                }
                if (emitMathIntrinsicCall(context, expression, result))
                {
                    return result;
                }
                if (emitFunctionCall(context, expression, result))
                {
                    return result;
                }
                return {};
            }

            /** Emits a memory or control barrier for UGL barrier builtins. */
            void emitBarrierCall(SPIRVFunctionContext &context, const UGLIR::Expression &expression)
            {
                const bool hasGroupSync = expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::GroupMemoryBarrierWithGroupSync ||
                                          expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::DeviceMemoryBarrierWithGroupSync ||
                                          expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::AllMemoryBarrierWithGroupSync;
                const bool isAllMemory = expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::AllMemoryBarrier ||
                                         expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::AllMemoryBarrierWithGroupSync;
                const bool deviceScope = expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::DeviceMemoryBarrier ||
                                         expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::DeviceMemoryBarrierWithGroupSync ||
                                         isAllMemory;
                const uint32_t executionScope = getUIntConstant(static_cast<uint32_t>(spv::ScopeWorkgroup));
                const uint32_t memoryScope = getUIntConstant(static_cast<uint32_t>(deviceScope ? spv::ScopeDevice : spv::ScopeWorkgroup));
                uint32_t semanticsBits = static_cast<uint32_t>(spv::MemorySemanticsAcquireReleaseMask);
                if (deviceScope)
                {
                    semanticsBits |= static_cast<uint32_t>(spv::MemorySemanticsUniformMemoryMask) |
                                     static_cast<uint32_t>(spv::MemorySemanticsImageMemoryMask);
                    if (isAllMemory)
                    {
                        semanticsBits |= static_cast<uint32_t>(spv::MemorySemanticsWorkgroupMemoryMask);
                    }
                }
                else
                {
                    semanticsBits |= static_cast<uint32_t>(spv::MemorySemanticsWorkgroupMemoryMask);
                }
                const uint32_t semantics = getUIntConstant(semanticsBits);
                if (hasGroupSync)
                {
                    context.body.appendInstruction(spv::OpControlBarrier, {executionScope, memoryScope, semantics});
                    return;
                }
                context.body.appendInstruction(spv::OpMemoryBarrier, {memoryScope, semantics});
            }

            /** Returns true when the structured intrinsic requires subgroup SPIR-V support. */
            bool isWaveIntrinsicCallKind(UGLIR::IntrinsicCallKind intrinsicCallKind) const
            {
                return intrinsicCallKind == UGLIR::IntrinsicCallKind::WaveGetLaneIndex ||
                       intrinsicCallKind == UGLIR::IntrinsicCallKind::WaveGetLaneCount ||
                       intrinsicCallKind == UGLIR::IntrinsicCallKind::WaveActiveCountBits ||
                       intrinsicCallKind == UGLIR::IntrinsicCallKind::WavePrefixCountBits ||
                       intrinsicCallKind == UGLIR::IntrinsicCallKind::WavePrefixSum ||
                       intrinsicCallKind == UGLIR::IntrinsicCallKind::WaveReadLaneAt ||
                       intrinsicCallKind == UGLIR::IntrinsicCallKind::WaveReadLaneFirst ||
                       intrinsicCallKind == UGLIR::IntrinsicCallKind::WaveActiveBallot ||
                       intrinsicCallKind == UGLIR::IntrinsicCallKind::WaveMatch ||
                       intrinsicCallKind == UGLIR::IntrinsicCallKind::QuadReadLaneAt ||
                       intrinsicCallKind == UGLIR::IntrinsicCallKind::QuadReadAcrossX ||
                       intrinsicCallKind == UGLIR::IntrinsicCallKind::QuadReadAcrossY ||
                       intrinsicCallKind == UGLIR::IntrinsicCallKind::QuadReadAcrossDiagonal;
            }

            /** Emits the subgroup WaveMatch loop across active lanes and returns a uvec4 lane mask. */
            SPIRVValue emitWaveMatchCall(SPIRVFunctionContext &context, const UGLIR::Expression &expression, uint32_t subgroupScope)
            {
                if (expression.operands.empty())
                {
                    addDiagnostic(expression.sourceLocation, "WaveMatch requires a value operand.");
                    return {};
                }
                mCapabilityTracker.require(spv::CapabilityGroupNonUniformBallot);
                mCapabilityTracker.require(spv::CapabilityGroupNonUniformShuffle);
                const SPIRVValue value = emitRValue(context, expression.operands.front());
                const uint32_t valueTypeId = getTypeId(value.typeName, expression.sourceLocation);
                const std::string ballotType = spvVectorTypeKey(UGLIR::ScalarKind::UInt, 4u);
                const uint32_t ballotTypeId = getTypeId(ballotType, expression.sourceLocation);
                const uint32_t boolTypeId = getBoolTypeId();
                const uint32_t bvec4TypeId = getTypeId(spvVectorTypeKey(UGLIR::ScalarKind::Bool, 4u), expression.sourceLocation);
                const uint32_t uintTypeId = getUIntTypeId();

                const uint32_t laneIndexId = emitResult(context, spv::OpLoad, uintTypeId, {getSubgroupBuiltinVariableId(false)});
                const uint32_t laneCountId = emitResult(context, spv::OpLoad, uintTypeId, {getSubgroupBuiltinVariableId(true)});
                const uint32_t zeroMaskId = getDefaultValueId(ballotType, expression.sourceLocation);
                const uint32_t preHeaderLabel = context.currentBlockId;
                const uint32_t headerLabel = allocateId();
                const uint32_t bodyLabel = allocateId();
                const uint32_t continueLabel = allocateId();
                const uint32_t mergeLabel = allocateId();
                const uint32_t lanePhiId = allocateId();
                const uint32_t resultPhiId = allocateId();
                const uint32_t nextLaneId = allocateId();
                const uint32_t nextResultId = allocateId();

                branchTo(context, headerLabel);
                beginBlock(context, headerLabel);
                context.body.appendInstruction(spv::OpPhi, {uintTypeId, lanePhiId, getUIntConstant(0u), preHeaderLabel, nextLaneId, continueLabel});
                context.body.appendInstruction(spv::OpPhi, {ballotTypeId, resultPhiId, zeroMaskId, preHeaderLabel, nextResultId, continueLabel});
                const uint32_t condId = emitResult(context, spv::OpULessThan, boolTypeId, {lanePhiId, laneCountId});
                context.body.appendInstruction(spv::OpLoopMerge, {mergeLabel, continueLabel, static_cast<uint32_t>(spv::LoopControlMaskNone)});
                context.body.appendInstruction(spv::OpBranchConditional, {condId, bodyLabel, mergeLabel});
                context.blockTerminated = true;

                beginBlock(context, bodyLabel);
                const uint32_t sourceValId = emitResult(context, spv::OpGroupNonUniformShuffle, valueTypeId, {subgroupScope, value.id, lanePhiId});
                const uint32_t eqComponentCount = valueTypeVectorWidth(value.typeName);
                const spv::Op equalOp = isBooleanScalarOrVectorValue(value.typeName)
                                            ? spv::OpLogicalEqual
                                            : (isFloatLikeScalarOrVectorValue(value.typeName) ? spv::OpFOrdEqual : spv::OpIEqual);
                uint32_t equalScalarId = 0u;
                if (eqComponentCount > 1u)
                {
                    const uint32_t vecEqId = emitResult(context, equalOp, getTypeId(spvVectorTypeKey(UGLIR::ScalarKind::Bool, eqComponentCount), expression.sourceLocation), {value.id, sourceValId});
                    equalScalarId = emitResult(context, spv::OpAll, boolTypeId, {vecEqId});
                }
                else
                {
                    equalScalarId = emitResult(context, equalOp, boolTypeId, {value.id, sourceValId});
                }
                const uint32_t candidateMaskId = emitResult(context, spv::OpGroupNonUniformBallot, ballotTypeId, {subgroupScope, equalScalarId});
                const uint32_t isMyLaneId = emitResult(context, spv::OpIEqual, boolTypeId, {lanePhiId, laneIndexId});
                const uint32_t isMyLaneVecId = emitResult(context, spv::OpCompositeConstruct, bvec4TypeId, {isMyLaneId, isMyLaneId, isMyLaneId, isMyLaneId});
                context.body.appendInstruction(spv::OpSelect, {ballotTypeId, nextResultId, isMyLaneVecId, candidateMaskId, resultPhiId});
                branchTo(context, continueLabel);

                beginBlock(context, continueLabel);
                context.body.appendInstruction(spv::OpIAdd, {uintTypeId, nextLaneId, lanePhiId, getUIntConstant(1u)});
                branchTo(context, headerLabel);

                beginBlock(context, mergeLabel);
                return makeValue(resultPhiId, ballotType, expression.sourceLocation);
            }

            /** Emits UGL wave/subgroup builtins using Vulkan subgroup SPIR-V instructions. */
            SPIRVValue emitWaveIntrinsicCall(SPIRVFunctionContext &context, const UGLIR::Expression &expression)
            {
                const uint32_t subgroupScope = getUIntConstant(static_cast<uint32_t>(spv::ScopeSubgroup));
                const UGLIR::IntrinsicCallKind kind = expression.intrinsicCallKind;
                if (kind == UGLIR::IntrinsicCallKind::WaveGetLaneIndex || kind == UGLIR::IntrinsicCallKind::WaveGetLaneCount)
                {
                    const uint32_t builtinVarId = getSubgroupBuiltinVariableId(kind == UGLIR::IntrinsicCallKind::WaveGetLaneCount);
                    return makeValue(emitResult(context, spv::OpLoad, getUIntTypeId(), {builtinVarId}), "u32", expression.sourceLocation);
                }
                if (kind == UGLIR::IntrinsicCallKind::WaveMatch)
                {
                    return emitWaveMatchCall(context, expression, subgroupScope);
                }
                if (kind == UGLIR::IntrinsicCallKind::WaveActiveCountBits || kind == UGLIR::IntrinsicCallKind::WavePrefixCountBits)
                {
                    if (expression.operands.empty())
                    {
                        addDiagnostic(expression.sourceLocation, "wave count intrinsic requires a predicate operand.");
                        return {};
                    }
                    mCapabilityTracker.require(spv::CapabilityGroupNonUniformBallot);
                    const SPIRVValue predicate = adaptValueToType(context, emitRValue(context, expression.operands.front()), boolTypeKey(), expression.operands.front().sourceLocation);
                    const uint32_t ballotId = emitResult(context, spv::OpGroupNonUniformBallot, getTypeId(spvVectorTypeKey(UGLIR::ScalarKind::UInt, 4u), expression.sourceLocation), {subgroupScope, predicate.id});
                    const spv::GroupOperation operation = kind == UGLIR::IntrinsicCallKind::WavePrefixCountBits ? spv::GroupOperationExclusiveScan : spv::GroupOperationReduce;
                    return makeValue(emitResult(context, spv::OpGroupNonUniformBallotBitCount, getUIntTypeId(), {subgroupScope, static_cast<uint32_t>(operation), ballotId}), "u32", expression.sourceLocation);
                }
                if (kind == UGLIR::IntrinsicCallKind::WaveActiveBallot)
                {
                    if (expression.operands.empty())
                    {
                        addDiagnostic(expression.sourceLocation, "WaveActiveBallot requires a predicate operand.");
                        return {};
                    }
                    mCapabilityTracker.require(spv::CapabilityGroupNonUniformBallot);
                    const SPIRVValue predicate = adaptValueToType(context, emitRValue(context, expression.operands.front()), boolTypeKey(), expression.operands.front().sourceLocation);
                    const std::string ballotType = spvVectorTypeKey(UGLIR::ScalarKind::UInt, 4u);
                    return makeValue(emitResult(context, spv::OpGroupNonUniformBallot, getTypeId(ballotType, expression.sourceLocation), {subgroupScope, predicate.id}), ballotType, expression.sourceLocation);
                }
                if (kind == UGLIR::IntrinsicCallKind::WaveReadLaneAt || kind == UGLIR::IntrinsicCallKind::QuadReadLaneAt)
                {
                    const bool isQuad = kind == UGLIR::IntrinsicCallKind::QuadReadLaneAt;
                    if (expression.operands.size() < 2u)
                    {
                        addDiagnostic(expression.sourceLocation, std::string(isQuad ? "QuadReadLaneAt" : "WaveReadLaneAt") + " requires value and lane operands.");
                        return {};
                    }
                    if (isQuad)
                    {
                        mCapabilityTracker.require(spv::CapabilityGroupNonUniformQuad);
                    }
                    else
                    {
                        mCapabilityTracker.require(spv::CapabilityGroupNonUniformShuffle);
                    }
                    const SPIRVValue value = emitRValue(context, expression.operands[0]);
                    const SPIRVValue lane = adaptValueToType(context, emitRValue(context, expression.operands[1]), "u32", expression.operands[1].sourceLocation);
                    const std::string resultType = valueTypeKeyForName(expression.type.empty() ? value.typeName : expression.type);
                    const SPIRVValue adaptedValue = adaptValueToType(context, value, resultType, expression.operands[0].sourceLocation);
                    const spv::Op opcode = isQuad ? spv::OpGroupNonUniformQuadBroadcast : spv::OpGroupNonUniformShuffle;
                    return makeValue(emitResult(context, opcode, getTypeId(resultType, expression.sourceLocation), {subgroupScope, adaptedValue.id, lane.id}), resultType, expression.sourceLocation);
                }
                if (kind == UGLIR::IntrinsicCallKind::WaveReadLaneFirst || kind == UGLIR::IntrinsicCallKind::WavePrefixSum)
                {
                    if (expression.operands.empty())
                    {
                        addDiagnostic(expression.sourceLocation, std::string(kind == UGLIR::IntrinsicCallKind::WavePrefixSum ? "WavePrefixSum" : "WaveReadLaneFirst") + " requires a value operand.");
                        return {};
                    }
                    const SPIRVValue value = emitRValue(context, expression.operands.front());
                    const std::string resultType = valueTypeKeyForName(expression.type.empty() ? value.typeName : expression.type);
                    const uint32_t resultTypeId = getTypeId(resultType, expression.sourceLocation);
                    if (kind == UGLIR::IntrinsicCallKind::WaveReadLaneFirst)
                    {
                        mCapabilityTracker.require(spv::CapabilityGroupNonUniformBallot);
                        return makeValue(emitResult(context, spv::OpGroupNonUniformBroadcastFirst, resultTypeId, {subgroupScope, value.id}), resultType, expression.sourceLocation);
                    }
                    mCapabilityTracker.require(spv::CapabilityGroupNonUniformArithmetic);
                    const SPIRVValue adaptedValue = adaptValueToType(context, value, resultType, expression.operands.front().sourceLocation);
                    const spv::Op opCode = isFloatLikeScalarOrVectorValue(resultType) ? spv::OpGroupNonUniformFAdd : spv::OpGroupNonUniformIAdd;
                    return makeValue(emitResult(context, opCode, resultTypeId, {subgroupScope, static_cast<uint32_t>(spv::GroupOperationExclusiveScan), adaptedValue.id}), resultType, expression.sourceLocation);
                }
                if (kind == UGLIR::IntrinsicCallKind::QuadReadAcrossX ||
                    kind == UGLIR::IntrinsicCallKind::QuadReadAcrossY ||
                    kind == UGLIR::IntrinsicCallKind::QuadReadAcrossDiagonal)
                {
                    if (expression.operands.empty())
                    {
                        addDiagnostic(expression.sourceLocation, "QuadReadAcross intrinsic requires a value operand.");
                        return {};
                    }
                    mCapabilityTracker.require(spv::CapabilityGroupNonUniformQuad);
                    const SPIRVValue value = emitRValue(context, expression.operands.front());
                    const std::string resultType = valueTypeKeyForName(expression.type.empty() ? value.typeName : expression.type);
                    const uint32_t direction = kind == UGLIR::IntrinsicCallKind::QuadReadAcrossX ? 0u : (kind == UGLIR::IntrinsicCallKind::QuadReadAcrossY ? 1u : 2u);
                    return makeValue(emitResult(context, spv::OpGroupNonUniformQuadSwap, getTypeId(resultType, expression.sourceLocation), {subgroupScope, value.id, getUIntConstant(direction)}), resultType, expression.sourceLocation);
                }
                return failValue(expression.sourceLocation, "unsupported wave or quad intrinsic \"" + expression.name + "\" for direct SPIR-V emission.");
            }

            /** Emits an integer atomic operation for storage-buffer or workgroup lvalues. */
            SPIRVValue emitAtomicCall(SPIRVFunctionContext &context, const UGLIR::Expression &expression)
            {
                if (expression.operands.empty())
                {
                    return failValue(expression.sourceLocation, "atomic builtin is missing its target operand.");
                }
                const SPIRVValue pointer = emitLValue(context, expression.operands.front());
                if (pointer.id == 0u)
                {
                    return {};
                }
                if (pointer.storageClass != spv::StorageClassStorageBuffer &&
                    pointer.storageClass != spv::StorageClassPhysicalStorageBuffer &&
                    pointer.storageClass != spv::StorageClassWorkgroup)
                {
                    return failValue(expression.operands.front().sourceLocation, "atomic targets must refer to storage-buffer or GroupShared storage; local values are not atomic storage.");
                }
                const std::string valueTypeName = storageValueTypeName(pointer.typeName);
                const uint32_t valueTypeId = getTypeId(valueTypeName, expression.sourceLocation);
                const bool isWorkgroup = pointer.storageClass == spv::StorageClassWorkgroup;
                const uint32_t scope = getUIntConstant(static_cast<uint32_t>(isWorkgroup ? spv::ScopeWorkgroup : spv::ScopeDevice));
                const uint32_t memorySemanticMask = static_cast<uint32_t>(isWorkgroup ? spv::MemorySemanticsWorkgroupMemoryMask : spv::MemorySemanticsUniformMemoryMask);
                if (expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::AtomicLoad)
                {
                    const uint32_t semantics = getUIntConstant(static_cast<uint32_t>(spv::MemorySemanticsAcquireMask) | memorySemanticMask);
                    const uint32_t resultId = emitResult(context, spv::OpAtomicLoad, valueTypeId, {pointer.id, scope, semantics});
                    context.body.appendInstruction(spv::OpMemoryBarrier, {scope, semantics});
                    return makeValue(resultId, valueTypeName, expression.sourceLocation);
                }
                if (expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::AtomicStore)
                {
                    if (expression.operands.size() < 2u)
                    {
                        return failValue(expression.sourceLocation, "atomicStore is missing its value operand.");
                    }
                    const SPIRVValue value = adaptValueToType(context, emitRValue(context, expression.operands[1]), valueTypeName, expression.operands[1].sourceLocation);
                    const uint32_t semantics = getUIntConstant(static_cast<uint32_t>(spv::MemorySemanticsReleaseMask) | memorySemanticMask);
                    context.body.appendInstruction(spv::OpMemoryBarrier, {scope, semantics});
                    context.body.appendInstruction(spv::OpAtomicStore, {pointer.id, scope, semantics, value.id});
                    return makeVoidValue();
                }
                if (expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::AtomicCompareExchange)
                {
                    if (expression.operands.size() < 4u)
                    {
                        return failValue(expression.sourceLocation, "atomicCompareExchange requires target, compare, value, and original-value operands.");
                    }
                    const SPIRVValue compareValue = adaptValueToType(context, emitRValue(context, expression.operands[1]), valueTypeName, expression.operands[1].sourceLocation);
                    const SPIRVValue desiredValue = adaptValueToType(context, emitRValue(context, expression.operands[2]), valueTypeName, expression.operands[2].sourceLocation);
                    const SPIRVValue originalPointer = emitLValue(context, expression.operands[3]);
                    const uint32_t equalSemantics = getUIntConstant(static_cast<uint32_t>(spv::MemorySemanticsAcquireReleaseMask) | memorySemanticMask);
                    const uint32_t unequalSemantics = getUIntConstant(static_cast<uint32_t>(spv::MemorySemanticsAcquireMask) | memorySemanticMask);
                    const uint32_t releaseSemantics = getUIntConstant(static_cast<uint32_t>(spv::MemorySemanticsReleaseMask) | memorySemanticMask);
                    context.body.appendInstruction(spv::OpMemoryBarrier, {scope, releaseSemantics});
                    const uint32_t resultId = emitResult(context, spv::OpAtomicCompareExchange, valueTypeId, {pointer.id, scope, equalSemantics, unequalSemantics, desiredValue.id, compareValue.id});
                    context.body.appendInstruction(spv::OpMemoryBarrier, {scope, unequalSemantics});
                    emitTypedStore(context, originalPointer, makeValue(resultId, valueTypeName, expression.sourceLocation), expression.operands[3].sourceLocation);
                    return makeVoidValue();
                }
                if (expression.operands.size() < 2u)
                {
                    return failValue(expression.sourceLocation, "atomic read-modify-write builtin is missing its value operand.");
                }
                const SPIRVValue value = adaptValueToType(context, emitRValue(context, expression.operands[1]), valueTypeName, expression.operands[1].sourceLocation);
                const bool isSigned = isSignedIntegerScalarValue(valueTypeKeyForName(valueTypeName));
                spv::Op opcode = spv::OpAtomicIAdd;
                if (expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::AtomicAnd)
                {
                    opcode = spv::OpAtomicAnd;
                }
                else if (expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::AtomicOr)
                {
                    opcode = spv::OpAtomicOr;
                }
                else if (expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::AtomicMin)
                {
                    opcode = isSigned ? spv::OpAtomicSMin : spv::OpAtomicUMin;
                }
                else if (expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::AtomicMax)
                {
                    opcode = isSigned ? spv::OpAtomicSMax : spv::OpAtomicUMax;
                }
                const uint32_t resultId = emitResult(context, opcode, valueTypeId, {pointer.id, scope, getUIntConstant(0u), value.id});
                return makeValue(resultId, valueTypeName, expression.sourceLocation);
            }

            /** Emits one UGL bitcast helper as `OpBitcast`. */
            SPIRVValue emitBitcastIntrinsicCall(SPIRVFunctionContext &context, const UGLIR::Expression &expression)
            {
                if (expression.operands.empty())
                {
                    return failValue(expression.sourceLocation, "bitcast intrinsic \"" + expression.name + "\" requires one operand.");
                }
                const SPIRVValue value = emitRValue(context, expression.operands.front());
                const std::string resultType = valueTypeKeyForName(expression.type);
                return makeValue(emitResult(context, spv::OpBitcast, getTypeId(resultType, expression.sourceLocation), {value.id}), resultType, expression.sourceLocation);
            }

            /** Emits one GLSL.std.450 extended instruction with the requested result type and operands. */
            SPIRVValue emitGLSLExtInst(SPIRVFunctionContext &context,
                                       const std::string &resultType,
                                       uint32_t instruction,
                                       const std::vector<SPIRVValue> &arguments,
                                       const UGLIR::SourceLocation &location)
            {
                std::vector<uint32_t> operands{getGLSLStd450ImportId(), instruction};
                operands.reserve(2u + arguments.size());
                for (const SPIRVValue &argument : arguments)
                {
                    operands.push_back(argument.id);
                }
                return makeValue(emitResultVec(context, spv::OpExtInst, getTypeId(resultType, location), operands), resultType, location);
            }

            /** Returns the native SPIR-V matrix shape for one structured matrix value type. */
            std::optional<SPIRVMatrixShape> matrixShapeFromValueType(const UGLIR::ValueTypeDescription &valueType) const
            {
                if (valueType.matrixRows == 0u || valueType.matrixColumns == 0u || valueType.scalarKind == UGLIR::ScalarKind::None)
                {
                    return std::nullopt;
                }
                const std::string scalarTypeName = spvScalarTypeKey(valueType.scalarKind);
                return SPIRVMatrixShape{
                    .scalarTypeName = scalarTypeName,
                    .rowVectorTypeName = spvVectorTypeKey(valueType.scalarKind, valueType.matrixColumns),
                    .columnVectorTypeName = spvVectorTypeKey(valueType.scalarKind, valueType.matrixRows),
                    .rowCount = valueType.matrixRows,
                    .columnCount = valueType.matrixColumns,
                };
            }

            /** Returns the native SPIR-V matrix shape for a registered UGLIR type. */
            std::optional<SPIRVMatrixShape> matrixShapeForRegisteredType(const std::string &matrixTypeName) const
            {
                const std::optional<UGLIR::ValueTypeDescription> valueType = describeTypeName(matrixTypeName);
                return valueType.has_value() ? matrixShapeFromValueType(*valueType) : std::nullopt;
            }

            /** Extracts one row vector from a lowered matrix value. */
            SPIRVValue emitMatrixRowValue(SPIRVFunctionContext &context,
                                          const SPIRVValue &matrixValue,
                                          uint32_t rowIndex,
                                          const UGLIR::SourceLocation &location)
            {
                const SPIRVValue loadedMatrix = loadIfPointer(context, matrixValue, location);
                const UGLIR::Type *directMatrixType = findType(loadedMatrix.typeName);
                if (directMatrixType != nullptr && directMatrixType->kind == UGLIR::TypeKind::Matrix)
                {
                    const std::optional<SPIRVMatrixShape> matrixShape = matrixShapeForRegisteredType(loadedMatrix.typeName);
                    if (!matrixShape.has_value())
                    {
                        return failValue(location, "matrix row extraction requires matrix shape metadata.");
                    }
                    if (rowIndex >= matrixShape->rowCount)
                    {
                        return failValue(location, "matrix row extraction index is out of range.");
                    }
                    std::vector<uint32_t> rowComponents;
                    rowComponents.reserve(matrixShape->columnCount);
                    const uint32_t columnTypeId = getTypeId(matrixShape->columnVectorTypeName, location);
                    const uint32_t scalarTypeId = getTypeId(matrixShape->scalarTypeName, location);
                    for (uint32_t columnIndex = 0; columnIndex < matrixShape->columnCount; ++columnIndex)
                    {
                        const uint32_t columnId = emitResult(context, spv::OpCompositeExtract, columnTypeId, {loadedMatrix.id, columnIndex});
                        rowComponents.push_back(emitResult(context, spv::OpCompositeExtract, scalarTypeId, {columnId, rowIndex}));
                    }
                    return emitVectorValueFromComponents(context, matrixShape->rowVectorTypeName, rowComponents, location);
                }
                return failValue(location, "matrix row extraction requires a native UGLIR matrix type.");
            }

            /** Extracts one scalar component from a vector value. */
            SPIRVValue emitVectorComponentValue(SPIRVFunctionContext &context,
                                                const SPIRVValue &vectorValue,
                                                uint32_t componentIndex,
                                                const UGLIR::SourceLocation &location)
            {
                const SPIRVValue loadedVector = loadIfPointer(context, vectorValue, location);
                const std::string scalarTypeName = valueTypeScalarKey(loadedVector.typeName);
                return makeValue(emitResult(context, spv::OpCompositeExtract, getTypeId(scalarTypeName, location), {loadedVector.id, componentIndex}), scalarTypeName, location);
            }

            /** Builds a vector value from scalar component ids. */
            SPIRVValue emitVectorValueFromComponents(SPIRVFunctionContext &context,
                                                     const std::string &vectorTypeName,
                                                     const std::vector<uint32_t> &componentIds,
                                                     const UGLIR::SourceLocation &location)
            {
                const std::string resultTypeName = valueTypeKeyForName(vectorTypeName);
                if (componentIds.size() == 1u)
                {
                    return makeValue(componentIds.front(), valueTypeScalarKey(resultTypeName), location);
                }
                return makeValue(emitResultVec(context, spv::OpCompositeConstruct, getTypeId(resultTypeName, location), componentIds), resultTypeName, location);
            }

            /** Extracts one column vector from a lowered matrix value. */
            SPIRVValue emitMatrixColumnValue(SPIRVFunctionContext &context,
                                             const SPIRVValue &matrixValue,
                                             uint32_t columnIndex,
                                             const UGLIR::SourceLocation &location)
            {
                const SPIRVValue loadedMatrix = loadIfPointer(context, matrixValue, location);
                const UGLIR::Type *directMatrixType = findType(loadedMatrix.typeName);
                if (directMatrixType != nullptr && directMatrixType->kind == UGLIR::TypeKind::Matrix)
                {
                    const std::optional<SPIRVMatrixShape> matrixShape = matrixShapeForRegisteredType(loadedMatrix.typeName);
                    if (!matrixShape.has_value())
                    {
                        return failValue(location, "matrix column extraction requires matrix shape metadata.");
                    }
                    if (columnIndex >= matrixShape->columnCount)
                    {
                        return failValue(location, "matrix column extraction index is out of range.");
                    }
                    return makeValue(emitResult(context, spv::OpCompositeExtract, getTypeId(matrixShape->columnVectorTypeName, location), {loadedMatrix.id, columnIndex}),
                                     matrixShape->columnVectorTypeName, location);
                }
                return failValue(location, "matrix column extraction requires a native UGLIR matrix type.");
            }

            /** Constructs a UGL row-array matrix value from row vectors while preserving the UGLIR matrix type name. */
            SPIRVValue emitMatrixValueFromRows(SPIRVFunctionContext &context,
                                               const std::string &matrixTypeName,
                                               const std::vector<SPIRVValue> &rowValues,
                                               const UGLIR::SourceLocation &location)
            {
                const std::optional<SPIRVMatrixShape> matrixShape = matrixShapeForRegisteredType(matrixTypeName);
                if (!matrixShape.has_value())
                {
                    return failValue(location, "native matrix construction requires a lowered UGL matrix wrapper type.");
                }
                if (rowValues.size() != matrixShape->rowCount)
                {
                    return failValue(location, "native matrix construction received the wrong row count.");
                }
                std::vector<SPIRVValue> adaptedRows;
                adaptedRows.reserve(matrixShape->rowCount);
                for (uint32_t rowIndex = 0; rowIndex < matrixShape->rowCount; ++rowIndex)
                {
                    adaptedRows.push_back(adaptValueToType(context, rowValues[rowIndex], matrixShape->rowVectorTypeName, location));
                }
                std::vector<uint32_t> elementIds;
                for (uint32_t columnIndex = 0; columnIndex < matrixShape->columnCount; ++columnIndex)
                {
                    std::vector<uint32_t> columnComponents;
                    columnComponents.reserve(matrixShape->rowCount);
                    for (uint32_t rowIndex = 0; rowIndex < matrixShape->rowCount; ++rowIndex)
                    {
                        columnComponents.push_back(emitVectorComponentValue(context, adaptedRows[rowIndex], columnIndex, location).id);
                    }
                    elementIds.push_back(emitVectorValueFromComponents(context, matrixShape->columnVectorTypeName, columnComponents, location).id);
                }
                return makeValue(emitResultVec(context, spv::OpCompositeConstruct, getTypeId(matrixTypeName, location), elementIds), matrixTypeName, location);
            }

            /** Emits a SPIR-V dot product and returns its scalar value. */
            SPIRVValue emitDotValue(SPIRVFunctionContext &context,
                                    const SPIRVValue &lhs,
                                    const SPIRVValue &rhs,
                                    const UGLIR::SourceLocation &location)
            {
                const std::string scalarTypeName = valueTypeScalarKey(lhs.typeName);
                return makeValue(emitResult(context, spv::OpDot, getTypeId(scalarTypeName, location), {lhs.id, rhs.id}), scalarTypeName, location);
            }

            /** Emits matrix*vector or square vector*matrix multiplication using explicit column/row dot products. */
            SPIRVValue emitMatrixVectorMul(SPIRVFunctionContext &context, const UGLIR::Expression &expression, bool vectorOnLeft)
            {
                const UGLIR::Expression &matrixExpr = expression.operands[vectorOnLeft ? 1u : 0u];
                const UGLIR::Expression &vectorExpr = expression.operands[vectorOnLeft ? 0u : 1u];
                SPIRVValue vectorValue = emitRValue(context, vectorExpr);
                const SPIRVValue matrixValue = emitExpression(context, matrixExpr);
                const std::optional<SPIRVMatrixShape> matrixShape = matrixShapeForRegisteredType(matrixValue.typeName);
                if (!matrixShape.has_value())
                {
                    return {};
                }
                if (vectorOnLeft && matrixShape->rowCount != matrixShape->columnCount)
                {
                    return failValue(expression.sourceLocation, "non-square vector-matrix multiplication is unsupported by the cross-backend shader ABI.");
                }
                const std::string resultType = hasScalarOrVectorValueType(expression.type)
                                                   ? valueTypeKeyForName(expression.type)
                                                   : vectorKeyForScalar(matrixShape->scalarTypeName, matrixShape->columnCount);
                vectorValue = adaptValueToType(context, vectorValue, matrixShape->columnVectorTypeName, vectorExpr.sourceLocation);
                const uint32_t laneCount = vectorOnLeft ? matrixShape->rowCount : matrixShape->columnCount;
                std::vector<uint32_t> resultComponents;
                resultComponents.reserve(laneCount);
                for (uint32_t index = 0; index < laneCount; ++index)
                {
                    const SPIRVValue slice = vectorOnLeft
                                                 ? emitMatrixRowValue(context, matrixValue, index, expression.sourceLocation)
                                                 : emitMatrixColumnValue(context, matrixValue, index, expression.sourceLocation);
                    resultComponents.push_back(emitDotValue(context, vectorValue, slice, expression.sourceLocation).id);
                }
                return emitVectorValueFromComponents(context, resultType, resultComponents, expression.sourceLocation);
            }

            /** Emits a square UGL matrix-matrix multiply as right-hand rows dotted with left-hand columns. */
            SPIRVValue emitMatrixMatrixMulCall(SPIRVFunctionContext &context, const UGLIR::Expression &expression)
            {
                const SPIRVValue lhsMatrix = emitExpression(context, expression.operands[0]);
                const SPIRVValue rhsMatrix = emitExpression(context, expression.operands[1]);
                const std::optional<SPIRVMatrixShape> lhsMatrixShape = matrixShapeForRegisteredType(lhsMatrix.typeName);
                const std::optional<SPIRVMatrixShape> rhsMatrixShape = matrixShapeForRegisteredType(rhsMatrix.typeName);
                if (!lhsMatrixShape.has_value() || !rhsMatrixShape.has_value())
                {
                    return {};
                }
                const std::string resultRowTypeName = vectorKeyForScalar(lhsMatrixShape->scalarTypeName, rhsMatrixShape->columnCount);
                std::vector<uint32_t> resultRowIds;
                std::vector<SPIRVValue> resultRows;
                for (uint32_t rowIndex = 0; rowIndex < lhsMatrixShape->rowCount; ++rowIndex)
                {
                    const SPIRVValue rhsRow = emitMatrixRowValue(context, rhsMatrix, rowIndex, expression.sourceLocation);
                    std::vector<uint32_t> rowComponents;
                    for (uint32_t columnIndex = 0; columnIndex < rhsMatrixShape->columnCount; ++columnIndex)
                    {
                        const SPIRVValue lhsColumn = adaptValueToType(context, emitMatrixColumnValue(context, lhsMatrix, columnIndex, expression.sourceLocation),
                                                                      lhsMatrixShape->rowVectorTypeName, expression.sourceLocation);
                        rowComponents.push_back(emitDotValue(context, rhsRow, lhsColumn, expression.sourceLocation).id);
                    }
                    const SPIRVValue rowValue = emitVectorValueFromComponents(context, resultRowTypeName, rowComponents, expression.sourceLocation);
                    resultRowIds.push_back(rowValue.id);
                    resultRows.push_back(rowValue);
                }
                if (matrixShapeForRegisteredType(expression.type).has_value())
                {
                    return emitMatrixValueFromRows(context, expression.type, resultRows, expression.sourceLocation);
                }
                return failValue(expression.sourceLocation, "matrix-matrix mul requires a native UGLIR matrix result type.");
            }

            /** Dispatches UGL matrix/vector `mul` overloads to explicit row-array SPIR-V code paths. */
            SPIRVValue emitMatrixMulCall(SPIRVFunctionContext &context, const UGLIR::Expression &expression)
            {
                if (expression.operands.size() < 2u)
                {
                    return failValue(expression.sourceLocation, "mul requires two operands.");
                }
                const bool lhsIsMatrix = matrixShapeForRegisteredType(expression.operands[0].type).has_value();
                const bool rhsIsMatrix = matrixShapeForRegisteredType(expression.operands[1].type).has_value();
                if (lhsIsMatrix && rhsIsMatrix)
                {
                    return emitMatrixMatrixMulCall(context, expression);
                }
                if (lhsIsMatrix || rhsIsMatrix)
                {
                    return emitMatrixVectorMul(context, expression, !lhsIsMatrix);
                }
                return failValue(expression.sourceLocation, "mul requires at least one matrix operand for direct SPIR-V matrix lowering.");
            }

            /** Emits a dot-product intrinsic for scalar/vector floating-point inputs. */
            SPIRVValue emitDotCall(SPIRVFunctionContext &context, const UGLIR::Expression &expression)
            {
                if (expression.operands.size() < 2u)
                {
                    return failValue(expression.sourceLocation, "dot requires two operands.");
                }
                const SPIRVValue rawLhs = emitRValue(context, expression.operands[0]);
                const SPIRVValue rawRhs = emitRValue(context, expression.operands[1]);
                if (!isFloatLikeScalarOrVectorValue(rawLhs.typeName) && !isFloatLikeScalarOrVectorValue(rawRhs.typeName))
                {
                    return failValue(expression.sourceLocation, "dot requires floating-point vector operands in direct SPIR-V emission.");
                }
                const uint32_t width = valueTypeVectorWidth(rawLhs.typeName);
                const std::string operandScalar = (isFloatLikeScalarOrVectorValue(rawLhs.typeName) && isHalfScalarValue(valueTypeScalarKey(rawLhs.typeName)) &&
                                                   isFloatLikeScalarOrVectorValue(rawRhs.typeName) && isHalfScalarValue(valueTypeScalarKey(rawRhs.typeName)))
                                                      ? "f16"
                                                      : floatTypeKey();
                const std::string operandType = width > 1u ? vectorKeyForScalar(operandScalar, width) : operandScalar;
                const SPIRVValue lhs = adaptValueToType(context, rawLhs, operandType, expression.operands[0].sourceLocation);
                const SPIRVValue rhs = adaptValueToType(context, rawRhs, operandType, expression.operands[1].sourceLocation);
                const std::string resultType = hasScalarOrVectorValueType(expression.type) && valueTypeVectorWidth(expression.type) == 1u
                                                   ? valueTypeKeyForName(expression.type)
                                                   : operandScalar;
                const SPIRVValue dotVal = width > 1u
                    ? makeValue(emitResult(context, spv::OpDot, getTypeId(operandScalar, expression.sourceLocation), {lhs.id, rhs.id}), operandScalar, expression.sourceLocation)
                    : makeValue(emitResult(context, spv::OpFMul, getTypeId(operandScalar, expression.sourceLocation), {lhs.id, rhs.id}), operandScalar, expression.sourceLocation);
                return adaptValueToType(context, dotVal, resultType, expression.sourceLocation);
            }

            /** Emits UGL clip(x) as a conditional fragment kill when any operand lane is negative. */
            SPIRVValue emitClipCall(SPIRVFunctionContext &context, const UGLIR::Expression &expression)
            {
                if (expression.operands.size() != 1u)
                {
                    addDiagnostic(expression.sourceLocation, "clip intrinsic requires one operand.");
                    return makeVoidValue();
                }
                SPIRVValue value = emitRValue(context, expression.operands.front());
                const std::string valueType = valueTypeKeyForName(value.typeName);
                if (!isFloatLikeScalarOrVectorValue(valueType))
                {
                    addDiagnostic(expression.sourceLocation, "clip intrinsic only supports half/float scalar or vector operands.");
                    return makeVoidValue();
                }
                value = makeValue(value.id, valueType, expression.operands.front().sourceLocation);
                const uint32_t valueWidth = valueTypeVectorWidth(valueType);
                const std::string scalarType = valueTypeScalarKey(valueType);
                const SPIRVValue zeroScalar = makeValue(isHalfScalarValue(scalarType) ? getHalfConstant("0.0") : getFloatConstant("0.0"), scalarType, expression.sourceLocation);
                const SPIRVValue zero = valueWidth > 1u ? broadcastScalarValueToVector(context, zeroScalar, valueType, expression.sourceLocation) : zeroScalar;
                const std::string compareType = valueWidth > 1u ? vectorKeyForScalar(boolTypeKey(), valueWidth) : boolTypeKey();
                uint32_t conditionId = emitResult(context, spv::OpFOrdLessThan, getTypeId(compareType, expression.sourceLocation), {value.id, zero.id});
                if (valueWidth > 1u)
                {
                    conditionId = emitResult(context, spv::OpAny, getBoolTypeId(), {conditionId});
                }
                const uint32_t killLabel = allocateId();
                const uint32_t mergeLabel = allocateId();
                context.body.appendInstruction(spv::OpSelectionMerge, {mergeLabel, static_cast<uint32_t>(spv::SelectionControlMaskNone)});
                context.body.appendInstruction(spv::OpBranchConditional, {conditionId, killLabel, mergeLabel});
                context.blockTerminated = true;
                beginBlock(context, killLabel);
                context.body.appendInstruction(spv::OpKill, {});
                context.blockTerminated = true;
                beginBlock(context, mergeLabel);
                return makeVoidValue();
            }

            /** Emits UGL's sincos intrinsic by computing both trigonometric values and storing them into out parameters. */
            SPIRVValue emitSincosCall(SPIRVFunctionContext &context, const UGLIR::Expression &expression)
            {
                if (expression.operands.size() < 3u)
                {
                    return failValue(expression.sourceLocation, "sincos requires angle, sine output, and cosine output operands.");
                }
                const SPIRVValue angle = emitRValue(context, expression.operands[0]);
                const std::string angleType = valueTypeKeyForName(angle.typeName);
                const std::string intrinsicType = isFloatLikeScalarOrVectorValue(angleType)
                                                      ? angleType
                                                      : spvVectorTypeKey(UGLIR::ScalarKind::Float, valueTypeVectorWidth(angleType));
                const SPIRVValue intrinsicAngle = adaptValueToType(context, angle, intrinsicType, expression.operands[0].sourceLocation);
                const SPIRVValue sine = emitGLSLExtInst(context, intrinsicType, GLSLstd450Sin, {intrinsicAngle}, expression.sourceLocation);
                const SPIRVValue cosine = emitGLSLExtInst(context, intrinsicType, GLSLstd450Cos, {intrinsicAngle}, expression.sourceLocation);
                emitTypedStore(context, emitLValue(context, expression.operands[1]), sine, expression.operands[1].sourceLocation);
                emitTypedStore(context, emitLValue(context, expression.operands[2]), cosine, expression.operands[2].sourceLocation);
                return makeVoidValue();
            }

            /** Emits table-driven unary/rounding/binary GLSL.std.450 math intrinsics when matched. */
            bool emitTableDrivenMathIntrinsic(SPIRVFunctionContext &context,
                                              const UGLIR::Expression &expression,
                                              const SPIRVValue &first,
                                              const std::string &resultType,
                                              SPIRVValue &result)
            {
                static constexpr std::array<GLSLUnaryRule, 13> kFloatUnaryRules{{
                    {UGLIR::IntrinsicCallKind::MathNormalize, GLSLstd450Normalize},
                    {UGLIR::IntrinsicCallKind::MathRsqrt, GLSLstd450InverseSqrt},
                    {UGLIR::IntrinsicCallKind::MathSqrt, GLSLstd450Sqrt},
                    {UGLIR::IntrinsicCallKind::MathAsin, GLSLstd450Asin},
                    {UGLIR::IntrinsicCallKind::MathAcos, GLSLstd450Acos},
                    {UGLIR::IntrinsicCallKind::MathAtan, GLSLstd450Atan},
                    {UGLIR::IntrinsicCallKind::MathSin, GLSLstd450Sin},
                    {UGLIR::IntrinsicCallKind::MathCos, GLSLstd450Cos},
                    {UGLIR::IntrinsicCallKind::MathTan, GLSLstd450Tan},
                    {UGLIR::IntrinsicCallKind::MathExp2, GLSLstd450Exp2},
                    {UGLIR::IntrinsicCallKind::MathExp, GLSLstd450Exp},
                    {UGLIR::IntrinsicCallKind::MathLog2, GLSLstd450Log2},
                    {UGLIR::IntrinsicCallKind::MathLog, GLSLstd450Log},
                }};
                for (const GLSLUnaryRule &rule : kFloatUnaryRules)
                {
                    if (rule.kind != expression.intrinsicCallKind)
                    {
                        continue;
                    }
                    const std::string operandType = valueTypeKeyForName(first.typeName);
                    const std::string intrinsicType = isFloatLikeScalarOrVectorValue(operandType)
                                                          ? operandType
                                                          : spvVectorTypeKey(UGLIR::ScalarKind::Float, valueTypeVectorWidth(operandType));
                    const SPIRVValue intrinsicOperand = adaptValueToType(context, first, intrinsicType, expression.operands.front().sourceLocation);
                    const SPIRVValue intrinsicValue = emitGLSLExtInst(context, intrinsicType, rule.glslOp, {intrinsicOperand}, expression.sourceLocation);
                    result = adaptValueToType(context, intrinsicValue, resultType, expression.sourceLocation);
                    return true;
                }
                static constexpr std::array<GLSLUnaryRule, 4> kRoundingRules{{
                    {UGLIR::IntrinsicCallKind::MathFrac, GLSLstd450Fract},
                    {UGLIR::IntrinsicCallKind::MathFloor, GLSLstd450Floor},
                    {UGLIR::IntrinsicCallKind::MathCeil, GLSLstd450Ceil},
                    {UGLIR::IntrinsicCallKind::MathRound, GLSLstd450RoundEven},
                }};
                for (const GLSLUnaryRule &rule : kRoundingRules)
                {
                    if (rule.kind != expression.intrinsicCallKind)
                    {
                        continue;
                    }
                    const std::string operandType = valueTypeKeyForName(first.typeName);
                    if (!isFloatLikeScalarOrVectorValue(operandType))
                    {
                        result = expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::MathFrac
                                     ? makeValue(getDefaultValueId(resultType, expression.sourceLocation), resultType, expression.sourceLocation)
                                     : adaptValueToType(context, first, resultType, expression.operands.front().sourceLocation);
                        return true;
                    }
                    const SPIRVValue intrinsicValue = emitGLSLExtInst(context, operandType, rule.glslOp, {first}, expression.sourceLocation);
                    result = adaptValueToType(context, intrinsicValue, resultType, expression.sourceLocation);
                    return true;
                }
                static constexpr std::array<GLSLBinaryRule, 6> kBinaryRules{{
                    {UGLIR::IntrinsicCallKind::MathDistance, GLSLstd450Distance, true},
                    {UGLIR::IntrinsicCallKind::MathCross, GLSLstd450Cross, false},
                    {UGLIR::IntrinsicCallKind::MathStep, GLSLstd450Step, false},
                    {UGLIR::IntrinsicCallKind::MathReflect, GLSLstd450Reflect, false},
                    {UGLIR::IntrinsicCallKind::MathPow, GLSLstd450Pow, false},
                    {UGLIR::IntrinsicCallKind::MathAtan2, GLSLstd450Atan2, false},
                }};
                if (expression.operands.size() >= 2u)
                {
                    for (const GLSLBinaryRule &rule : kBinaryRules)
                    {
                        if (rule.kind != expression.intrinsicCallKind)
                        {
                            continue;
                        }
                        const bool preserveFirstShape = rule.kind == UGLIR::IntrinsicCallKind::MathDistance || rule.kind == UGLIR::IntrinsicCallKind::MathCross;
                        const std::string operandTargetType = preserveFirstShape ? first.typeName : resultType;
                        const SPIRVValue lhs = preserveFirstShape ? first : adaptValueToType(context, first, operandTargetType, expression.operands[0].sourceLocation);
                        const SPIRVValue rhs = adaptValueToType(context, emitRValue(context, expression.operands[1]), operandTargetType, expression.operands[1].sourceLocation);
                        const std::string outType = rule.scalarResult
                                                        ? (hasScalarOrVectorValueType(expression.type) && valueTypeVectorWidth(expression.type) == 1u
                                                               ? valueTypeKeyForName(expression.type)
                                                               : valueTypeScalarKey(lhs.typeName))
                                                        : (preserveFirstShape
                                                               ? (hasScalarOrVectorValueType(expression.type) ? valueTypeKeyForName(expression.type) : valueTypeKeyForName(lhs.typeName))
                                                               : resultType);
                        const std::string glslResultType = rule.scalarResult ? valueTypeScalarKey(lhs.typeName) : outType;
                        const SPIRVValue rawOut = emitGLSLExtInst(context, glslResultType, rule.glslOp, {lhs, rhs}, expression.sourceLocation);
                        result = adaptValueToType(context, rawOut, outType, expression.sourceLocation);
                        return true;
                    }
                }
                return false;
            }

            /** Emits special-case math intrinsics (derivatives, boolean reductions, abs/sign/clamp/smoothstep/lerp/modf/fmod/bitscan/length). */
            bool emitSpecialMathIntrinsic(SPIRVFunctionContext &context,
                                          const UGLIR::Expression &expression,
                                          const SPIRVValue &first,
                                          const std::string &resultType,
                                          SPIRVValue &result)
            {
                const UGLIR::IntrinsicCallKind kind = expression.intrinsicCallKind;
                if (kind == UGLIR::IntrinsicCallKind::MathFirstBitLow || kind == UGLIR::IntrinsicCallKind::MathFirstBitHigh)
                {
                    const std::string operandType = valueTypeKeyForName(first.typeName);
                    const std::string outType = hasScalarOrVectorValueType(expression.type) ? valueTypeKeyForName(expression.type) : "u32";
                    const uint32_t glslOp = kind == UGLIR::IntrinsicCallKind::MathFirstBitLow
                                                ? GLSLstd450FindILsb
                                                : (isSignedIntegerOrVectorTypeName(operandType) ? GLSLstd450FindSMsb : GLSLstd450FindUMsb);
                    result = emitGLSLExtInst(context, outType, glslOp, {first}, expression.sourceLocation);
                    return true;
                }
                if (kind == UGLIR::IntrinsicCallKind::MathLength)
                {
                    const std::string operandType = valueTypeKeyForName(first.typeName);
                    const std::string operandScalarType = valueTypeScalarKey(operandType);
                    const std::string scalarResultType = hasScalarOrVectorValueType(expression.type) && valueTypeVectorWidth(expression.type) == 1u
                                                             ? valueTypeKeyForName(expression.type)
                                                             : operandScalarType;
                    if (valueTypeVectorWidth(operandType) <= 1u)
                    {
                        const SPIRVValue scalarValue = convertScalarValueToType(context, first, scalarResultType, expression.operands.front().sourceLocation);
                        result = emitGLSLExtInst(context, scalarResultType, GLSLstd450FAbs, {scalarValue}, expression.sourceLocation);
                        return true;
                    }
                    const SPIRVValue rawLen = emitGLSLExtInst(context, operandScalarType, GLSLstd450Length, {first}, expression.sourceLocation);
                    result = adaptValueToType(context, rawLen, scalarResultType, expression.sourceLocation);
                    return true;
                }
                if (kind == UGLIR::IntrinsicCallKind::MathDdx || kind == UGLIR::IntrinsicCallKind::MathDdy)
                {
                    const SPIRVValue value = adaptValueToType(context, first, resultType, expression.operands.front().sourceLocation);
                    const spv::Op op = kind == UGLIR::IntrinsicCallKind::MathDdy ? spv::OpDPdy : spv::OpDPdx;
                    result = makeValue(emitResult(context, op, getTypeId(resultType, expression.sourceLocation), {value.id}), resultType, expression.sourceLocation);
                    return true;
                }
                if (kind == UGLIR::IntrinsicCallKind::MathAll || kind == UGLIR::IntrinsicCallKind::MathAny)
                {
                    const std::string operandType = valueTypeKeyForName(first.typeName);
                    if (valueTypeVectorWidth(operandType) <= 1u)
                    {
                        result = adaptValueToType(context, first, boolTypeKey(), expression.operands.front().sourceLocation);
                        return true;
                    }
                    const SPIRVValue boolVector = adaptValueToType(context, first, vectorKeyForScalar(boolTypeKey(), valueTypeVectorWidth(operandType)), expression.operands.front().sourceLocation);
                    const spv::Op op = kind == UGLIR::IntrinsicCallKind::MathAll ? spv::OpAll : spv::OpAny;
                    result = makeValue(emitResult(context, op, getBoolTypeId(), {boolVector.id}), boolTypeKey(), expression.sourceLocation);
                    return true;
                }
                if (kind == UGLIR::IntrinsicCallKind::MathSign || kind == UGLIR::IntrinsicCallKind::MathAbs)
                {
                    const SPIRVValue value = adaptValueToType(context, first, resultType, expression.operands.front().sourceLocation);
                    if (isUnsignedIntegerOrVectorTypeName(resultType))
                    {
                        if (kind == UGLIR::IntrinsicCallKind::MathSign)
                        {
                            const SPIRVValue one = broadcastScalarValueToVector(
                                context,
                                makeValue(getScalarZeroOrOneConstantId(UGLIR::ScalarKind::UInt, true), "u32", expression.sourceLocation),
                                resultType,
                                expression.sourceLocation);
                            result = emitGLSLExtInst(context, resultType, GLSLstd450UMin, {value, one}, expression.sourceLocation);
                            return true;
                        }
                        result = value;
                        return true;
                    }
                    const bool isFloat = isFloatLikeScalarOrVectorValue(resultType);
                    const uint32_t glslOp = kind == UGLIR::IntrinsicCallKind::MathSign
                                                ? (isFloat ? GLSLstd450FSign : GLSLstd450SSign)
                                                : (isFloat ? GLSLstd450FAbs : GLSLstd450SAbs);
                    result = emitGLSLExtInst(context, resultType, glslOp, {value}, expression.sourceLocation);
                    return true;
                }
                if (kind == UGLIR::IntrinsicCallKind::MathSaturate)
                {
                    const SPIRVValue zero = broadcastScalarValueToVector(context, makeValue(getFloatConstant("0.0"), floatTypeKey(), expression.sourceLocation), first.typeName, expression.sourceLocation);
                    const SPIRVValue one = broadcastScalarValueToVector(context, makeValue(getFloatConstant("1.0"), floatTypeKey(), expression.sourceLocation), first.typeName, expression.sourceLocation);
                    result = emitGLSLExtInst(context, valueTypeKeyForName(first.typeName), GLSLstd450FClamp, {first, zero, one}, expression.sourceLocation);
                    return true;
                }
                if (kind == UGLIR::IntrinsicCallKind::MathClamp && expression.operands.size() >= 3u)
                {
                    const SPIRVValue adaptedValue = adaptValueToType(context, first, resultType, expression.operands[0].sourceLocation);
                    const SPIRVValue minimum = adaptValueToType(context, emitRValue(context, expression.operands[1]), resultType, expression.operands[1].sourceLocation);
                    const SPIRVValue maximum = adaptValueToType(context, emitRValue(context, expression.operands[2]), resultType, expression.operands[2].sourceLocation);
                    if (isFloatLikeScalarOrVectorValue(resultType))
                    {
                        result = emitGLSLExtInst(context, resultType, GLSLstd450FClamp, {adaptedValue, minimum, maximum}, expression.sourceLocation);
                    }
                    else if (isSignedIntegerOrVectorTypeName(resultType))
                    {
                        result = emitGLSLExtInst(context, resultType, GLSLstd450SClamp, {adaptedValue, minimum, maximum}, expression.sourceLocation);
                    }
                    else if (isUnsignedIntegerOrVectorTypeName(resultType))
                    {
                        result = emitGLSLExtInst(context, resultType, GLSLstd450UClamp, {adaptedValue, minimum, maximum}, expression.sourceLocation);
                    }
                    else
                    {
                        addDiagnostic(expression.sourceLocation, "clamp intrinsic result type \"" + resultType + "\" is not supported by the direct SPIR-V backend.");
                        result = {};
                    }
                    return true;
                }
                if ((kind == UGLIR::IntrinsicCallKind::MathSmoothstep || kind == UGLIR::IntrinsicCallKind::MathLerp) && expression.operands.size() >= 3u)
                {
                    const bool isLerp = kind == UGLIR::IntrinsicCallKind::MathLerp;
                    const std::string opType = isLerp ? valueTypeKeyForName(first.typeName) : resultType;
                    const SPIRVValue arg0 = isLerp ? first : adaptValueToType(context, first, opType, expression.operands[0].sourceLocation);
                    const SPIRVValue arg1 = adaptValueToType(context, emitRValue(context, expression.operands[1]), opType, expression.operands[1].sourceLocation);
                    const SPIRVValue arg2 = adaptValueToType(context, emitRValue(context, expression.operands[2]), opType, expression.operands[2].sourceLocation);
                    result = emitGLSLExtInst(context, opType, isLerp ? GLSLstd450FMix : GLSLstd450SmoothStep, {arg0, arg1, arg2}, expression.sourceLocation);
                    return true;
                }
                if (kind == UGLIR::IntrinsicCallKind::MathModf && expression.operands.size() >= 2u)
                {
                    const SPIRVValue adaptedFirst = adaptValueToType(context, first, resultType, expression.operands[0].sourceLocation);
                    const SPIRVValue integerPart = emitLValue(context, expression.operands[1]);
                    result = emitGLSLExtInst(context, resultType, GLSLstd450Modf, {adaptedFirst, integerPart}, expression.sourceLocation);
                    return true;
                }
                if (kind == UGLIR::IntrinsicCallKind::MathFmod && expression.operands.size() >= 2u)
                {
                    const SPIRVValue adaptedFirst = adaptValueToType(context, first, resultType, expression.operands[0].sourceLocation);
                    const SPIRVValue second = adaptValueToType(context, emitRValue(context, expression.operands[1]), resultType, expression.operands[1].sourceLocation);
                    result = makeValue(emitResult(context, spv::OpFRem, getTypeId(resultType, expression.sourceLocation), {adaptedFirst.id, second.id}), resultType, expression.sourceLocation);
                    return true;
                }
                return false;
            }

            /** Emits UGL math intrinsics and returns true when the intrinsic kind belongs to the math family. */
            bool emitMathIntrinsicCall(SPIRVFunctionContext &context, const UGLIR::Expression &expression, SPIRVValue &result)
            {
                const UGLIR::IntrinsicCallKind kind = expression.intrinsicCallKind;
                if (kind == UGLIR::IntrinsicCallKind::MathSincos)
                {
                    result = emitSincosCall(context, expression);
                    return true;
                }
                if (kind == UGLIR::IntrinsicCallKind::MathDot)
                {
                    result = emitDotCall(context, expression);
                    return true;
                }
                if (kind == UGLIR::IntrinsicCallKind::MathMul)
                {
                    result = emitMatrixMulCall(context, expression);
                    return true;
                }
                if (kind == UGLIR::IntrinsicCallKind::MathTranspose)
                {
                    if (expression.operands.size() != 1u || !matrixShapeForRegisteredType(expression.operands.front().type).has_value() ||
                        !matrixShapeForRegisteredType(expression.type).has_value())
                    {
                        addDiagnostic(expression.sourceLocation, "transpose requires a matrix operand for direct SPIR-V emission.");
                        result = {};
                        return true;
                    }
                    const SPIRVValue matrixValue = emitRValue(context, expression.operands.front());
                    const uint32_t transposedId = emitResult(context, spv::OpTranspose, getTypeId(expression.type, expression.sourceLocation), {matrixValue.id});
                    result = makeValue(transposedId, expression.type, expression.sourceLocation);
                    return true;
                }
                if (kind < UGLIR::IntrinsicCallKind::MathAbs || kind > UGLIR::IntrinsicCallKind::MathTranspose)
                {
                    return false;
                }
                if (expression.operands.empty())
                {
                    addDiagnostic(expression.sourceLocation, "math intrinsic \"" + expression.name + "\" requires at least one operand.");
                    result = {};
                    return true;
                }
                const SPIRVValue first = emitRValue(context, expression.operands.front());
                const std::string resultType = hasScalarOrVectorValueType(expression.type) ? valueTypeKeyForName(expression.type) : valueTypeKeyForName(first.typeName);
                if (emitTableDrivenMathIntrinsic(context, expression, first, resultType, result) ||
                    emitSpecialMathIntrinsic(context, expression, first, resultType, result))
                {
                    return true;
                }
                addDiagnostic(expression.sourceLocation, "unsupported math intrinsic \"" + expression.name + "\" for direct SPIR-V emission.");
                result = {};
                return true;
            }

            /** Emits UGL min/max with GLSL numeric semantics for floats and explicit comparison semantics for integers. */
            SPIRVValue emitMinMaxCall(SPIRVFunctionContext &context, const UGLIR::Expression &expression)
            {
                if (expression.operands.size() < 2u)
                {
                    addDiagnostic(expression.sourceLocation, "min/max call is missing one or both operands.");
                    return {};
                }
                const bool isMax = expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::MathMax;
                const SPIRVValue lhs = emitRValue(context, expression.operands[0]);
                const SPIRVValue rhs = adaptValueToType(context, emitRValue(context, expression.operands[1]), lhs.typeName, expression.operands[1].sourceLocation);
                const std::string valueTypeName = valueTypeKeyForName(lhs.typeName);
                if (isFloatLikeScalarOrVectorValue(valueTypeName))
                {
                    return emitGLSLExtInst(context, valueTypeName, isMax ? GLSLstd450NMax : GLSLstd450NMin, {lhs, rhs}, expression.sourceLocation);
                }
                const bool isSigned = isSignedIntegerScalarValue(valueTypeScalarKey(valueTypeName));
                const spv::Op compareOp = isSigned ? (isMax ? spv::OpSGreaterThan : spv::OpSLessThan) : (isMax ? spv::OpUGreaterThan : spv::OpULessThan);
                const uint32_t compareId = emitResult(context, compareOp, getTypeId(boolTypeKeyForValueType(valueTypeName), expression.sourceLocation), {lhs.id, rhs.id});
                const uint32_t resultId = emitResult(context, spv::OpSelect, getTypeId(valueTypeName, expression.sourceLocation), {compareId, lhs.id, rhs.id});
                return makeValue(resultId, valueTypeName, expression.sourceLocation);
            }

            /** Loads the shader-visible value stored in a reflected uniform-buffer resource. */
            SPIRVValue emitUniformBufferResourceLoad(SPIRVFunctionContext &context,
                                                     const UGLIR::SourceLocation &location,
                                                     const SPIRVResourceInfo &resource)
            {
                if (resource.binding == nullptr || resource.binding->kind != UGLIR::ResourceKind::UniformBuffer)
                {
                    addDiagnostic(location, "UniformBuffer read requires a uniform-buffer resource.");
                    return {};
                }
                const uint32_t pointerId = emitResult(context, spv::OpAccessChain, resource.elementPointerTypeId, {resource.variableId, getUIntConstant(0u)});
                return loadIfPointer(context, makePointerValue(pointerId, resource.binding->elementType, spv::StorageClassUniform, location, false), location);
            }

            /** Loads one field from a reflected uniform-buffer resource through a Uniform access chain. */
            SPIRVValue emitUniformBufferFieldLoad(SPIRVFunctionContext &context,
                                                  const UGLIR::SourceLocation &location,
                                                  const SPIRVResourceInfo &resource,
                                                  const std::string &fieldName)
            {
                if (resource.binding == nullptr || resource.binding->kind != UGLIR::ResourceKind::UniformBuffer)
                {
                    addDiagnostic(location, "UniformBuffer field read requires a uniform-buffer resource.");
                    return {};
                }
                uint32_t fieldIndex = 0;
                const UGLIR::TypeField *field = findStructField(resource.binding->elementType, fieldName, fieldIndex);
                if (field == nullptr)
                {
                    addDiagnostic(location, "UniformBuffer element type \"" + resource.binding->elementType + "\" does not contain field \"" + fieldName + "\".");
                    return {};
                }
                const uint32_t fieldPointerTypeId = getPointerTypeId(getStorageTypeId(field->type, field->sourceLocation), spv::StorageClassUniform);
                const uint32_t pointerId = emitResult(context, spv::OpAccessChain, fieldPointerTypeId, {resource.variableId, getUIntConstant(0u), getUIntConstant(fieldIndex)});
                return loadIfPointer(context, makePointerValue(pointerId, field->type, spv::StorageClassUniform, field->sourceLocation, false), field->sourceLocation);
            }

            /** Validates texture/sampler operands and constructs an OpSampledImage with non-uniform decoration when required. */
            uint32_t emitSampledImageForCall(SPIRVFunctionContext &context,
                                             const UGLIR::Expression &expression,
                                             const SPIRVResourceInfo &textureResource,
                                             const char *operationName)
            {
                if (textureResource.binding == nullptr || textureResource.binding->kind != UGLIR::ResourceKind::Texture)
                {
                    addDiagnostic(expression.sourceLocation, std::string("texture ") + operationName + " requires a sampled texture resource.");
                    return 0u;
                }
                if (expression.operands.size() < 3u)
                {
                    addDiagnostic(expression.sourceLocation, std::string("texture ") + operationName + " call is missing texture, sampler, or coordinate operands.");
                    return 0u;
                }
                const SPIRVResourceInfo *samplerResource = mModule.reflection.arguments.enabled
                                                               ? findOpaqueArgumentResource(expression.operands[1].type)
                                                               : findResourceForExpression(context, expression.operands[1]);
                if (samplerResource == nullptr || samplerResource->binding == nullptr || samplerResource->binding->kind != UGLIR::ResourceKind::Sampler)
                {
                    addDiagnostic(expression.sourceLocation, std::string("texture ") + operationName + " call requires a reflected sampler resource.");
                    return 0u;
                }
                const uint32_t imageId = loadResourceObjectForExpression(context, expression.operands.front(), textureResource);
                const uint32_t samplerId = loadResourceObjectForExpression(context, expression.operands[1], *samplerResource);
                const uint32_t sampledImageId = emitResult(context, spv::OpSampledImage, getSampledImageTypeId(textureResource.objectTypeId), {imageId, samplerId});
                if ((!mModule.reflection.arguments.enabled && textureResource.isObjectArray) ||
                    mNonUniformDecoratedIds.count(imageId) != 0 || mNonUniformDecoratedIds.count(samplerId) != 0)
                {
                    mCapabilityTracker.require(spv::CapabilitySampledImageArrayNonUniformIndexing);
                    decorateNonUniformId(sampledImageId);
                }
                return sampledImageId;
            }

            /** Emits a sampled texture call using `OpSampledImage` and an image sampling instruction. */
            SPIRVValue emitTextureSampleCall(SPIRVFunctionContext &context,
                                             const UGLIR::Expression &expression,
                                             const SPIRVResourceInfo &textureResource)
            {
                const uint32_t sampledImageId = emitSampledImageForCall(context, expression, textureResource, "sample");
                if (sampledImageId == 0u)
                {
                    return {};
                }
                const bool isArrayTexture = textureResource.binding->textureDimension == UGLIR::TextureDimension::Texture2DArray;
                const size_t layerOperandIndex = isArrayTexture ? 3u : expression.operands.size();
                const size_t lodOperandIndex = isArrayTexture ? 4u : 3u;
                const SPIRVValue coordinate = emitImageCoordinate(context, expression, textureResource, 2u, layerOperandIndex, UGLIR::ScalarKind::Float);
                const std::optional<SPIRVImagePayloadType> payloadType = imagePayloadType(*textureResource.binding, describeTypeName(textureResource.binding->elementType), describeTypeName(expression.type));
                if (!payloadType.has_value())
                {
                    addDiagnostic(expression.sourceLocation, "texture sample call requires structured image payload metadata.");
                    return {};
                }
                const std::string resultTypeName = valueTypeKey(payloadType->visibleValueType);
                const std::string imageResultTypeName = valueTypeKey(payloadType->instructionTexelType);
                const uint32_t imageResultTypeId = getTypeId(imageResultTypeName, expression.sourceLocation);
                uint32_t imageResultId = 0u;
                if (expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::TextureSampleGrad)
                {
                    const size_t gradientXOperandIndex = isArrayTexture ? 4u : 3u;
                    const size_t gradientYOperandIndex = gradientXOperandIndex + 1u;
                    if (expression.operands.size() <= gradientYOperandIndex)
                    {
                        return failValue(expression.sourceLocation, "texture sampleGrad call is missing gradient operands.");
                    }
                    const SPIRVValue gradientX = emitRValue(context, expression.operands[gradientXOperandIndex]);
                    const SPIRVValue gradientY = adaptValueToType(context, emitRValue(context, expression.operands[gradientYOperandIndex]), gradientX.typeName, expression.operands[gradientYOperandIndex].sourceLocation);
                    imageResultId = emitResult(context, spv::OpImageSampleExplicitLod, imageResultTypeId, {sampledImageId, coordinate.id, static_cast<uint32_t>(spv::ImageOperandsGradMask), gradientX.id, gradientY.id});
                }
                else if (expression.intrinsicCallKind == UGLIR::IntrinsicCallKind::TextureSampleLevel && expression.operands.size() > lodOperandIndex)
                {
                    const SPIRVValue lod = adaptValueToType(context, emitRValue(context, expression.operands[lodOperandIndex]), floatTypeKey(), expression.operands[lodOperandIndex].sourceLocation);
                    imageResultId = emitResult(context, spv::OpImageSampleExplicitLod, imageResultTypeId, {sampledImageId, coordinate.id, static_cast<uint32_t>(spv::ImageOperandsLodMask), lod.id});
                }
                else if (mModule.reflection.entryKind != UGLIR::ShaderEntryKind::Fragment && mModule.reflection.entryKind != UGLIR::ShaderEntryKind::PixelLocal)
                {
                    imageResultId = emitResult(context, spv::OpImageSampleExplicitLod, imageResultTypeId, {sampledImageId, coordinate.id, static_cast<uint32_t>(spv::ImageOperandsLodMask), getFloatConstant("0.0")});
                }
                else
                {
                    imageResultId = emitResult(context, spv::OpImageSampleImplicitLod, imageResultTypeId, {sampledImageId, coordinate.id});
                }
                return adaptValueToType(context, makeValue(imageResultId, imageResultTypeName, expression.sourceLocation), resultTypeName, expression.sourceLocation);
            }

            /** Emits a texture gather call using `OpImageGather`. */
            SPIRVValue emitTextureGatherCall(SPIRVFunctionContext &context,
                                             const UGLIR::Expression &expression,
                                             const SPIRVResourceInfo &textureResource)
            {
                const uint32_t sampledImageId = emitSampledImageForCall(context, expression, textureResource, "gather");
                if (sampledImageId == 0u)
                {
                    return {};
                }
                const bool isArrayTexture = textureResource.binding->textureDimension == UGLIR::TextureDimension::Texture2DArray;
                const SPIRVValue coordinate = emitImageCoordinate(context, expression, textureResource, 2u, isArrayTexture ? 3u : expression.operands.size(), UGLIR::ScalarKind::Float);
                const std::optional<SPIRVImagePayloadType> payloadType = imagePayloadType(*textureResource.binding, describeTypeName(textureResource.binding->elementType), describeTypeName(expression.type));
                if (!payloadType.has_value())
                {
                    return failValue(expression.sourceLocation, "texture gather call requires structured image payload metadata.");
                }
                const std::string resultTypeName = valueTypeKey(payloadType->visibleValueType);
                const std::string imageResultTypeName = valueTypeKey(payloadType->instructionTexelType);
                std::vector<uint32_t> operands{
                    sampledImageId,
                    coordinate.id,
                    getIntConstant(static_cast<int32_t>(getGatherComponentIndex(expression.intrinsicCallKind))),
                };
                const size_t offsetOperandIndex = isArrayTexture ? 4u : 3u;
                if (expression.operands.size() > offsetOperandIndex && !isZeroGatherOffsetExpression(expression.operands[offsetOperandIndex]))
                {
                    mCapabilityTracker.require(spv::CapabilityImageGatherExtended);
                    operands.push_back(static_cast<uint32_t>(spv::ImageOperandsOffsetMask));
                    operands.push_back(emitRValue(context, expression.operands[offsetOperandIndex]).id);
                }
                const uint32_t resultId = emitResultVec(context, spv::OpImageGather, getTypeId(imageResultTypeName, expression.sourceLocation), operands);
                return adaptValueToType(context, makeValue(resultId, imageResultTypeName, expression.sourceLocation), resultTypeName, expression.sourceLocation);
            }

            /** Emits an image read or fetch call for sampled and storage images. */
            SPIRVValue emitTextureReadCall(SPIRVFunctionContext &context,
                                           const UGLIR::Expression &expression,
                                           const SPIRVResourceInfo &textureResource)
            {
                if (textureResource.binding == nullptr ||
                    (textureResource.binding->kind != UGLIR::ResourceKind::Texture &&
                     textureResource.binding->kind != UGLIR::ResourceKind::StorageTexture))
                {
                    return failValue(expression.sourceLocation, "texture read requires a texture or storage texture resource.");
                }
                if (expression.operands.size() < 2u)
                {
                    return failValue(expression.sourceLocation, "texture read call is missing a coordinate operand.");
                }
                const uint32_t imageId = loadResourceObjectForExpression(context, expression.operands.front(), textureResource);
                const bool isArrayTexture = textureResource.binding->textureDimension == UGLIR::TextureDimension::Texture2DArray;
                const size_t layerOperandIndex = isArrayTexture && expression.operands.size() >= 3u ? 2u : expression.operands.size();
                const size_t lodOperandIndex = isArrayTexture ? 3u : 2u;
                const SPIRVValue coordinate = emitImageCoordinate(context, expression, textureResource, 1u, layerOperandIndex, UGLIR::ScalarKind::Int);
                const std::optional<SPIRVImagePayloadType> payloadType = imagePayloadType(*textureResource.binding, describeTypeName(textureResource.binding->elementType), describeTypeName(expression.type));
                if (!payloadType.has_value())
                {
                    return failValue(expression.sourceLocation, "texture read call requires structured image payload metadata.");
                }
                const std::string imageResultTypeName = valueTypeKey(payloadType->instructionTexelType);
                const uint32_t resultTypeId = getTypeId(imageResultTypeName, expression.sourceLocation);
                const uint32_t resultId = textureResource.binding->kind == UGLIR::ResourceKind::StorageTexture
                                              ? emitResult(context, spv::OpImageRead, resultTypeId, {imageId, coordinate.id})
                                              : emitResult(context, spv::OpImageFetch, resultTypeId, {
                                                    imageId,
                                                    coordinate.id,
                                                    static_cast<uint32_t>(spv::ImageOperandsLodMask),
                                                    expression.operands.size() > lodOperandIndex ? emitRValue(context, expression.operands[lodOperandIndex]).id : getUIntConstant(0u),
                                                });
                return adaptValueToType(context, makeValue(resultId, imageResultTypeName, expression.sourceLocation), valueTypeKey(payloadType->visibleValueType), expression.sourceLocation);
            }

            /** Emits an image query-size call and returns the base-level extent as a uint vector. */
            SPIRVValue emitTextureDimensionsCall(SPIRVFunctionContext &context,
                                                 const UGLIR::Expression &expression,
                                                 const SPIRVResourceInfo &textureResource)
            {
                if (textureResource.binding == nullptr || expression.operands.empty())
                {
                    return failValue(expression.sourceLocation, "getDimensions requires a reflected texture operand.");
                }
                const uint32_t imageId = loadResourceObjectForExpression(context, expression.operands.front(), textureResource);
                const uint32_t sizeVectorWidth = textureResource.binding->textureDimension == UGLIR::TextureDimension::Texture3D ||
                                                         textureResource.binding->textureDimension == UGLIR::TextureDimension::Texture2DArray
                                                     ? 3u
                                                     : 2u;
                const std::string sizeType = spvVectorTypeKey(UGLIR::ScalarKind::UInt, sizeVectorWidth);
                const uint32_t sizeTypeId = getTypeId(sizeType, expression.sourceLocation);
                mCapabilityTracker.require(spv::CapabilityImageQuery);
                const uint32_t resultId = textureResource.binding->kind == UGLIR::ResourceKind::Texture
                                              ? emitResult(context, spv::OpImageQuerySizeLod, sizeTypeId, {imageId, getUIntConstant(0u)})
                                              : emitResult(context, spv::OpImageQuerySize, sizeTypeId, {imageId});
                return adaptValueToType(context, makeValue(resultId, sizeType, expression.sourceLocation), valueTypeKeyForName(expression.type), expression.sourceLocation);
            }

            /** Emits a pixel-local read through the Phase-10 Vulkan input-attachment ABI. */
            SPIRVValue emitPixelLocalInputAttachmentReadCall(SPIRVFunctionContext &context,
                                                             const UGLIR::Expression &expression,
                                                             const SPIRVResourceInfo &resource)
            {
                if (resource.binding == nullptr || resource.binding->kind != UGLIR::ResourceKind::InputAttachment)
                {
                    return failValue(expression.sourceLocation, "pixel-local input read requires a reflected input-attachment resource.");
                }
                const std::string resultType = valueTypeKeyForName(expression.type);
                const std::optional<SPIRVImagePayloadType> payloadType = imagePayloadType(*resource.binding, describeTypeName(resource.binding->elementType), describeTypeName(expression.type));
                if (!payloadType.has_value())
                {
                    return failValue(expression.sourceLocation, "pixel-local input read requires structured image payload metadata.");
                }
                const std::string imageResultTypeName = valueTypeKey(payloadType->instructionTexelType);
                const uint32_t resultId = emitResult(context, spv::OpImageRead, getTypeId(imageResultTypeName, expression.sourceLocation), {
                    loadResourceObject(context, resource),
                    getSubpassCoordinateZeroId(expression.sourceLocation),
                });
                if (valueTypeVectorWidth(resultType) <= 1u)
                {
                    const std::string scalarTypeName = valueTypeScalarKey(imageResultTypeName);
                    const uint32_t componentId = emitResult(context, spv::OpCompositeExtract, getTypeId(scalarTypeName, expression.sourceLocation), {resultId, 0u});
                    return adaptValueToType(context, makeValue(componentId, scalarTypeName, expression.sourceLocation), resultType, expression.sourceLocation);
                }
                return adaptValueToType(context, makeValue(resultId, imageResultTypeName, expression.sourceLocation), resultType, expression.sourceLocation);
            }

            /** Evaluates one compound assignment binary operation on current and incoming values. */
            SPIRVValue emitCompoundBinaryValue(SPIRVFunctionContext &context,
                                               const SPIRVValue &currentValue,
                                               const SPIRVValue &incomingValue,
                                               const std::string &operatorName,
                                               const std::string &computationType,
                                               const std::string &targetType,
                                               const UGLIR::SourceLocation &location)
            {
                std::string binaryOperator = operatorName;
                if (!binaryOperator.empty() && binaryOperator.back() == '=')
                {
                    binaryOperator.pop_back();
                }
                if (binaryOperator.empty())
                {
                    return failValue(location, "compound store operator \"" + operatorName + "\" is not supported by direct SPIR-V emission.");
                }
                const std::string valueTypeName = computationType.empty() ? targetType : valueTypeKeyForName(computationType);
                const SPIRVValue lhs = adaptValueToType(context, currentValue, valueTypeName, location);
                const SPIRVValue rhs = adaptValueToType(context, incomingValue, valueTypeName, location);
                const spv::Op opcode = getBinaryOpcode(binaryOperator, valueTypeName, location);
                const uint32_t resultId = emitResult(context, opcode, getTypeId(valueTypeName, location), {lhs.id, rhs.id});
                return adaptValueToType(context, makeValue(resultId, valueTypeName, location), targetType, location);
            }

            /** Emits a native floating-point vector-times-scalar multiply while preserving the shader-visible vector result type. */
            SPIRVValue emitVectorTimesScalarExpression(SPIRVFunctionContext &context,
                                                       const SPIRVValue &rawVector,
                                                       const SPIRVValue &rawScalar,
                                                       const std::string &vectorTypeName,
                                                       const std::string &resultTypeName,
                                                       const UGLIR::SourceLocation &vectorLocation,
                                                       const UGLIR::SourceLocation &scalarLocation,
                                                       const UGLIR::SourceLocation &expressionLocation)
            {
                const std::string canonicalVectorTypeName = valueTypeKeyForName(vectorTypeName);
                const SPIRVValue vectorValue = adaptValueToType(context, rawVector, canonicalVectorTypeName, vectorLocation);
                const SPIRVValue scalarValue = adaptValueToType(context, rawScalar, valueTypeScalarKey(canonicalVectorTypeName), scalarLocation);
                const uint32_t resultId = emitResult(context, spv::OpVectorTimesScalar, getTypeId(canonicalVectorTypeName, expressionLocation), {vectorValue.id, scalarValue.id});
                return adaptValueToType(context, makeValue(resultId, canonicalVectorTypeName, expressionLocation), resultTypeName, expressionLocation);
            }

            /** Loads the object held by a UniformConstant resource variable. */
            uint32_t loadResourceObject(SPIRVFunctionContext &context, const SPIRVResourceInfo &resource)
            {
                if (resource.isObjectArray)
                {
                    return loadResourceObjectAtIndex(context, resource, getUIntConstant(0));
                }
                return emitResult(context, spv::OpLoad, resource.objectTypeId, {resource.variableId});
            }

            /** Loads one object from a UniformConstant descriptor array resource. */
            uint32_t loadResourceObjectAtIndex(SPIRVFunctionContext &context, const SPIRVResourceInfo &resource, uint32_t indexId, bool nonUniform = true)
            {
                if (!resource.isObjectArray)
                {
                    return loadResourceObject(context, resource);
                }
                const bool storage = resource.binding->kind == UGLIR::ResourceKind::StorageTexture;
                if (nonUniform)
                {
                    if (storage)
                    {
                        mCapabilityTracker.require(spv::CapabilityStorageImageArrayNonUniformIndexing);
                    }
                    else
                    {
                        mCapabilityTracker.require(spv::CapabilitySampledImageArrayNonUniformIndexing);
                    }
                    decorateNonUniformId(indexId);
                }
                else
                {
                    mCapabilityTracker.require(storage ? spv::CapabilityStorageImageArrayDynamicIndexing : spv::CapabilitySampledImageArrayDynamicIndexing);
                }
                const uint32_t pointerId = emitResult(context, spv::OpAccessChain, resource.elementPointerTypeId, {resource.variableId, indexId});
                const uint32_t objectId = emitResult(context, spv::OpLoad, resource.objectTypeId, {pointerId});
                if (nonUniform)
                {
                    decorateNonUniformId(pointerId);
                    decorateNonUniformId(objectId);
                }
                return objectId;
            }

            /** Finds the immutable descriptor-table prototype matching a first-class Args resource value. */
            const SPIRVResourceInfo *findOpaqueArgumentResource(const std::string &typeName) const
            {
                for (const auto &[name, resource] : mResourcesByUGLIRName)
                {
                    if (resource.isObjectArray && resource.binding->argumentType == typeName)
                    {
                        return &resource;
                    }
                }
                return nullptr;
            }

            /** Recognizes expressions derived solely from uniform root Args and constants; unknown locals remain conservative. */
            bool isUniformArgumentExpression(const SPIRVFunctionContext &context, const UGLIR::Expression &expression) const
            {
                if (expression.kind == UGLIR::ExpressionKind::Literal)
                {
                    return true;
                }
                if (expression.kind == UGLIR::ExpressionKind::DeclRef)
                {
                    if (context.localPointers.count(expression.name) != 0 || context.parameterValues.count(expression.name) != 0)
                    {
                        return false;
                    }
                    for (const auto &parameter : mModule.reflection.arguments.parameters)
                    {
                        if (parameter.name == expression.name)
                        {
                            return true;
                        }
                    }
                    return false;
                }
                switch (expression.kind)
                {
                case UGLIR::ExpressionKind::MemberRef:
                case UGLIR::ExpressionKind::Subscript:
                case UGLIR::ExpressionKind::Cast:
                case UGLIR::ExpressionKind::Construct:
                case UGLIR::ExpressionKind::Binary:
                case UGLIR::ExpressionKind::Unary:
                case UGLIR::ExpressionKind::Conditional:
                    for (const auto &operand : expression.operands)
                    {
                        if (!isUniformArgumentExpression(context, operand))
                        {
                            return false;
                        }
                    }
                    return !expression.operands.empty();
                default:
                    return false;
                }
            }

            /** Loads a texture/sampler object, honoring any local descriptor-array object alias. */
            uint32_t loadResourceObjectForExpression(SPIRVFunctionContext &context,
                                                     const UGLIR::Expression &resourceExpression,
                                                     const SPIRVResourceInfo &resource)
            {
                if (resourceExpression.kind == UGLIR::ExpressionKind::DeclRef)
                {
                    const auto aliasIter = context.resourceObjectAliases.find(resourceExpression.name);
                    if (aliasIter != context.resourceObjectAliases.end())
                    {
                        return aliasIter->second.id;
                    }
                }
                if (mModule.reflection.arguments.enabled)
                {
                    const auto index = emitRValue(context, resourceExpression);
                    return loadResourceObjectAtIndex(context, resource, index.id, !isUniformArgumentExpression(context, resourceExpression));
                }
                if ((resourceExpression.kind == UGLIR::ExpressionKind::Cast ||
                     resourceExpression.kind == UGLIR::ExpressionKind::Construct) &&
                    !resourceExpression.operands.empty())
                {
                    return loadResourceObjectForExpression(context, resourceExpression.operands.front(), resource);
                }
                if (resourceExpression.kind == UGLIR::ExpressionKind::Subscript &&
                    resourceExpression.operands.size() >= 2u)
                {
                    const SPIRVResourceInfo *baseResource = findResourceForExpression(context, resourceExpression.operands.front());
                    if (baseResource == &resource && resource.isObjectArray)
                    {
                        const SPIRVValue index = adaptValueToType(context,
                                                                  emitRValue(context, resourceExpression.operands[1]),
                                                                  uintTypeKey(),
                                                                  resourceExpression.operands[1].sourceLocation);
                        return loadResourceObjectAtIndex(context, resource, index.id);
                    }
                }
                return loadResourceObject(context, resource);
            }

            /** Returns the SPIR-V gather component index encoded by a symbolized UGLIR gather intrinsic. */
            uint32_t getGatherComponentIndex(UGLIR::IntrinsicCallKind intrinsicCallKind) const
            {
                switch (intrinsicCallKind)
                {
                case UGLIR::IntrinsicCallKind::TextureGatherGreen:
                    return 1;
                case UGLIR::IntrinsicCallKind::TextureGatherBlue:
                    return 2;
                case UGLIR::IntrinsicCallKind::TextureGatherAlpha:
                    return 3;
                case UGLIR::IntrinsicCallKind::TextureGather:
                case UGLIR::IntrinsicCallKind::TextureGatherRed:
                default:
                    return 0;
                }
            }

            /** Emits a storage image write call as `OpImageWrite`. */
            SPIRVValue emitStorageImageWriteCall(SPIRVFunctionContext &context,
                                                 const UGLIR::Expression &expression,
                                                 const SPIRVResourceInfo &resource)
            {
                if (resource.binding == nullptr || resource.binding->kind != UGLIR::ResourceKind::StorageTexture)
                {
                    return failValue(expression.sourceLocation, "texture write is only supported on storage texture resources in direct SPIR-V emission.");
                }
                if (expression.operands.size() < 3u)
                {
                    return failValue(expression.sourceLocation, "storage texture write is missing coordinate or value operands.");
                }
                const uint32_t imageId = loadResourceObjectForExpression(context, expression.operands.front(), resource);
                const bool isArrayTexture = resource.binding->textureDimension == UGLIR::TextureDimension::Texture2DArray;
                const size_t valueOperandIndex = isArrayTexture && expression.operands.size() >= 4u ? 3u : 2u;
                const SPIRVValue coordinate = emitImageCoordinate(context, expression, resource, 1u, isArrayTexture ? 2u : expression.operands.size(), UGLIR::ScalarKind::Int);
                const std::optional<SPIRVImagePayloadType> payloadType = imagePayloadType(*resource.binding,
                                                                                          describeTypeName(resource.binding->elementType),
                                                                                          describeTypeName(expression.operands[valueOperandIndex].type));
                if (!payloadType.has_value())
                {
                    return failValue(expression.sourceLocation, "storage texture write requires structured image payload metadata.");
                }
                const SPIRVValue rawTexel = emitRValue(context, expression.operands[valueOperandIndex]);
                const std::string instructionTexelType = valueTypeKey(payloadType->instructionTexelType);
                const std::string rawTexelType = valueTypeKeyForName(rawTexel.typeName);
                const uint32_t rawWidth = valueTypeVectorWidth(rawTexelType);
                SPIRVValue value;
                if (rawWidth == 1u || rawWidth >= 4u)
                {
                    value = adaptValueToType(context, rawTexel, instructionTexelType, expression.operands[valueOperandIndex].sourceLocation);
                }
                else
                {
                    const std::string targetScalar = valueTypeScalarKey(instructionTexelType);
                    const std::string rawScalar = valueTypeScalarKey(rawTexelType);
                    const uint32_t rawScalarTypeId = getTypeId(rawScalar, expression.operands[valueOperandIndex].sourceLocation);
                    const uint32_t zeroScalarId = getScalarZeroOrOneConstantId(payloadType->sampledScalarKind, false);
                    std::vector<uint32_t> components;
                    components.reserve(4u);
                    for (uint32_t c = 0u; c < rawWidth; ++c)
                    {
                        const uint32_t extracted = emitResult(context, spv::OpCompositeExtract, rawScalarTypeId, {rawTexel.id, c});
                        components.push_back(convertScalarValueToType(context, makeValue(extracted, rawScalar, expression.operands[valueOperandIndex].sourceLocation), targetScalar, expression.operands[valueOperandIndex].sourceLocation).id);
                    }
                    while (components.size() < 4u)
                    {
                        components.push_back(zeroScalarId);
                    }
                    value = emitVectorValueFromComponents(context, instructionTexelType, components, expression.operands[valueOperandIndex].sourceLocation);
                }
                context.body.appendInstruction(spv::OpImageWrite, {imageId, coordinate.id, value.id});
                return makeVoidValue();
            }

            /** Emits a vector or scalar construction expression. */
            /** Emits matrix construction operands into rows and assembles the matrix value. Returns true when the expression is a matrix construct and result was stored. */
            bool emitMatrixConstruct(SPIRVFunctionContext &context, const UGLIR::Expression &expression, SPIRVValue &result, const SPIRVMatrixShape &matrixShape)
            {
                std::vector<SPIRVValue> rowValues;
                if (expression.operands.size() == matrixShape.rowCount)
                {
                    for (const UGLIR::Expression &operand : expression.operands)
                    {
                        rowValues.push_back(adaptValueToType(context,
                                                             emitRValue(context, operand),
                                                             matrixShape.rowVectorTypeName,
                                                             operand.sourceLocation));
                    }
                }
                else if (expression.operands.size() == 1u)
                {
                    const SPIRVValue scalarValue = adaptValueToType(context,
                                                                    emitRValue(context, expression.operands.front()),
                                                                    matrixShape.scalarTypeName,
                                                                    expression.operands.front().sourceLocation);
                    const SPIRVValue zeroValue = makeValue(getDefaultValueId(matrixShape.scalarTypeName, expression.sourceLocation),
                                                           matrixShape.scalarTypeName,
                                                           expression.sourceLocation);
                    for (uint32_t rowIndex = 0; rowIndex < matrixShape.rowCount; ++rowIndex)
                    {
                        std::vector<uint32_t> rowComponents;
                        rowComponents.reserve(matrixShape.columnCount);
                        for (uint32_t columnIndex = 0; columnIndex < matrixShape.columnCount; ++columnIndex)
                        {
                            rowComponents.push_back((rowIndex == columnIndex ? scalarValue : zeroValue).id);
                        }
                        rowValues.push_back(emitVectorValueFromComponents(context,
                                                                          matrixShape.rowVectorTypeName,
                                                                          rowComponents,
                                                                          expression.operands.front().sourceLocation));
                    }
                }
                else if (expression.operands.size() == matrixShape.rowCount * matrixShape.columnCount)
                {
                    size_t operandIndex = 0;
                    for (uint32_t rowIndex = 0; rowIndex < matrixShape.rowCount; ++rowIndex)
                    {
                        std::vector<uint32_t> rowComponents;
                        for (uint32_t columnIndex = 0; columnIndex < matrixShape.columnCount; ++columnIndex)
                        {
                            const UGLIR::Expression &operand = expression.operands[operandIndex++];
                            rowComponents.push_back(adaptValueToType(context,
                                                                     emitRValue(context, operand),
                                                                     matrixShape.scalarTypeName,
                                                                     operand.sourceLocation)
                                                        .id);
                        }
                        rowValues.push_back(emitVectorValueFromComponents(context,
                                                                          matrixShape.rowVectorTypeName,
                                                                          rowComponents,
                                                                          expression.sourceLocation));
                    }
                }
                else
                {
                    addDiagnostic(expression.sourceLocation, "matrix construction received an unsupported operand shape.");
                    result = {};
                    return true;
                }
                result = emitMatrixValueFromRows(context, expression.type, rowValues, expression.sourceLocation);
                return true;
            }

            /** Emits vector-from-components construction through the emitted operand table. Returns true when the kind matched and result was stored. */
            bool emitVectorComponentsConstruct(SPIRVFunctionContext &context, const UGLIR::Expression &expression, SPIRVValue &result, const std::string &resultType)
            {
                {
                    std::vector<uint32_t> componentIds;
                    componentIds.reserve(expression.constructInfo.components.size());
                    std::vector<SPIRVValue> emittedOperands(expression.operands.size());
                    for (const UGLIR::ConstructComponent &component : expression.constructInfo.components)
                    {
                        if (component.operandIndex >= expression.operands.size())
                        {
                            addDiagnostic(expression.sourceLocation, "construct component references a missing operand.");
                            result = {};
                            return true;
                        }
                        const UGLIR::Expression &operand = expression.operands[component.operandIndex];
                        SPIRVValue &emittedOperand = emittedOperands[component.operandIndex];
                        if (emittedOperand.id == 0)
                        {
                            emittedOperand = emitRValue(context, operand);
                        }
                        SPIRVValue value = emittedOperand;
                        if (component.sourceIsVector)
                        {
                            value = emitVectorComponentValue(context, value, component.sourceComponentIndex, operand.sourceLocation);
                        }
                        value = adaptValueToType(context, value, spvScalarTypeKey(component.targetScalarKind), operand.sourceLocation);
                        componentIds.push_back(value.id);
                    }
                    if (componentIds.size() != expression.constructInfo.targetComponentCount)
                    {
                        addDiagnostic(expression.sourceLocation,
                                      "vector construction received " + std::to_string(componentIds.size()) +
                                          " scalar components for target type \"" + resultType + "\".");
                        result = {};
                        return true;
                    }
                    result = emitVectorValueFromComponents(context, resultType, componentIds, expression.sourceLocation);
                    return true;
                }
                return false;
            }

            SPIRVValue emitConstructExpression(SPIRVFunctionContext &context, const UGLIR::Expression &expression)
            {
                if (expression.operands.empty())
                {
                    const std::string defaultType = valueTypeKeyForName(expression.type);
                    if (!describeTypeName(defaultType).has_value() &&
                        expression.constructInfo.targetScalarKind != UGLIR::ScalarKind::None &&
                        expression.constructInfo.targetComponentCount <= 1u)
                    {
                        return makeValue(getDefaultValueId(spvScalarTypeKey(expression.constructInfo.targetScalarKind), expression.sourceLocation),
                                         spvScalarTypeKey(expression.constructInfo.targetScalarKind),
                                         expression.sourceLocation);
                    }
                    const std::optional<SPIRVMatrixShape> matrixShape = matrixShapeForRegisteredType(expression.type);
                    return makeValue(getDefaultValueId(defaultType, expression.sourceLocation),
                                     matrixShape.has_value() ? expression.type : defaultType,
                                     expression.sourceLocation);
                }
                if (expression.operands.size() == 1u &&
                    getTypeId(valueTypeKeyForName(expression.operands.front().type), expression.operands.front().sourceLocation) ==
                        getTypeId(valueTypeKeyForName(expression.type), expression.sourceLocation))
                {
                    return emitRValue(context, expression.operands.front());
                }
                std::string resultType = valueTypeKeyForName(expression.type);
                SPIRVValue result;
                if (const std::optional<SPIRVMatrixShape> matrixShape = matrixShapeForRegisteredType(resultType))
                {
                    if (emitMatrixConstruct(context, expression, result, *matrixShape))
                    {
                        return result;
                    }
                }
                if (expression.constructInfo.kind == UGLIR::ConstructKind::ScalarConvert)
                {
                    return adaptValueToType(context, emitRValue(context, expression.operands.front()), resultType, expression.operands.front().sourceLocation);
                }
                if (expression.constructInfo.kind == UGLIR::ConstructKind::VectorSplat)
                {
                    if (expression.operands.empty())
                    {
                        addDiagnostic(expression.sourceLocation, "vector splat construct is missing its operand.");
                        return {};
                    }
                    SPIRVValue value = emitRValue(context, expression.operands.front());
                    value = adaptValueToType(context, value, spvScalarTypeKey(expression.constructInfo.targetScalarKind), expression.operands.front().sourceLocation);
                    return broadcastScalarValueToVector(context, value, resultType, expression.operands.front().sourceLocation);
                }
                if (expression.constructInfo.kind == UGLIR::ConstructKind::VectorFromComponents &&
                    emitVectorComponentsConstruct(context, expression, result, resultType))
                {
                    return result;
                }

                std::vector<uint32_t> elementIds;
                elementIds.reserve(expression.operands.size());
                for (const UGLIR::Expression &operand : expression.operands)
                {
                    elementIds.push_back(emitRValue(context, operand).id);
                }
                return makeValue(emitResultVec(context, spv::OpCompositeConstruct, getTypeId(resultType, expression.sourceLocation), elementIds), resultType, expression.sourceLocation);
            }

            /** Emits an arithmetic or comparison binary expression. */
            SPIRVValue emitBinaryExpression(SPIRVFunctionContext &context, const UGLIR::Expression &expression)
            {
                if (expression.operands.size() < 2u)
                {
                    return failValue(expression.sourceLocation, "binary expression is missing one or both operands.");
                }
                std::string resultType = valueTypeKeyForName(expression.type);
                if (!expression.isEagerLogical && (expression.operatorName == "||" || expression.operatorName == "&&"))
                {
                    const SPIRVValue lhs = adaptValueToType(context,
                                                            emitRValue(context, expression.operands[0]),
                                                            boolTypeKey(), expression.operands[0].sourceLocation);
                    const uint32_t lhsBlock = context.currentBlockId;
                    const uint32_t rhsLabel = allocateId();
                    const uint32_t mergeLabel = allocateId();
                    context.body.appendInstruction(spv::OpSelectionMerge, {mergeLabel, static_cast<uint32_t>(spv::SelectionControlMaskNone)});
                    context.body.appendInstruction(spv::OpBranchConditional,
                                                   {lhs.id,
                                                    expression.operatorName == "&&" ? rhsLabel : mergeLabel,
                                                    expression.operatorName == "&&" ? mergeLabel : rhsLabel});
                    context.blockTerminated = true;
                    beginBlock(context, rhsLabel);
                    const SPIRVValue rhs = adaptValueToType(context,
                                                            emitRValue(context, expression.operands[1]),
                                                            boolTypeKey(), expression.operands[1].sourceLocation);
                    const uint32_t rhsBlock = context.currentBlockId;
                    const bool rhsReachesMerge = !context.blockTerminated;
                    branchTo(context, mergeLabel);
                    beginBlock(context, mergeLabel);
                    if (!rhsReachesMerge)
                    {
                        return makeValue(lhs.id, boolTypeKey(), expression.sourceLocation);
                    }
                    const uint32_t resultId = emitResult(context, spv::OpPhi, getBoolTypeId(), {lhs.id, lhsBlock, rhs.id, rhsBlock});
                    return makeValue(resultId, boolTypeKey(), expression.sourceLocation);
                }
                const SPIRVValue rawLhs = emitRValue(context, expression.operands[0]);
                const SPIRVValue rawRhs = emitRValue(context, expression.operands[1]);
                const bool comparisonOperation = expression.operatorName == "<" ||
                                                 expression.operatorName == ">" ||
                                                 expression.operatorName == "<=" ||
                                                 expression.operatorName == ">=" ||
                                                 expression.operatorName == "==" ||
                                                 expression.operatorName == "!=";
                if (!hasScalarOrVectorValueType(resultType))
                {
                    resultType = binaryOperandTypeName(rawLhs, rawRhs);
                }
                std::string operandTypeName;
                if (comparisonOperation)
                {
                    operandTypeName = binaryOperandTypeName(rawLhs, rawRhs);
                }
                else if (valueTypeVectorWidth(resultType) > 1u)
                {
                    operandTypeName = resultType;
                }
                else if (valueTypeScalarKind(resultType) == UGLIR::ScalarKind::Bool)
                {
                    const std::string lhsType = valueTypeKeyForName(rawLhs.typeName);
                    operandTypeName = valueTypeVectorWidth(lhsType) > 1u ? lhsType : valueTypeScalarKey(lhsType);
                }
                else if (isFloatLikeScalarValue(resultType) || isUnsignedIntegerScalarValue(resultType) || isSignedIntegerScalarValue(resultType))
                {
                    operandTypeName = valueTypeScalarKey(resultType);
                }
                else
                {
                    operandTypeName = binaryOperandTypeName(rawLhs, rawRhs);
                }
                const bool operationUsesVector = valueTypeVectorWidth(operandTypeName) > 1u;
                if (expression.operatorName == "*" &&
                    operationUsesVector &&
                    isFloatLikeVectorValue(operandTypeName))
                {
                    const uint32_t rawLhsWidth = valueTypeVectorWidth(valueTypeKeyForName(rawLhs.typeName));
                    const uint32_t rawRhsWidth = valueTypeVectorWidth(valueTypeKeyForName(rawRhs.typeName));
                    if (rawLhsWidth > 1u && rawRhsWidth == 1u)
                    {
                        return emitVectorTimesScalarExpression(context,
                                                               rawLhs,
                                                               rawRhs,
                                                               operandTypeName,
                                                               resultType,
                                                               expression.operands[0].sourceLocation,
                                                               expression.operands[1].sourceLocation,
                                                               expression.sourceLocation);
                    }
                    if (rawLhsWidth == 1u && rawRhsWidth > 1u)
                    {
                        return emitVectorTimesScalarExpression(context,
                                                               rawRhs,
                                                               rawLhs,
                                                               operandTypeName,
                                                               resultType,
                                                               expression.operands[1].sourceLocation,
                                                               expression.operands[0].sourceLocation,
                                                               expression.sourceLocation);
                    }
                }
                const SPIRVValue lhs = operationUsesVector && expression.operands[0].kind == UGLIR::ExpressionKind::Literal
                                           ? broadcastScalarValueToVector(context, rawLhs, operandTypeName, expression.operands[0].sourceLocation)
                                           : adaptValueToType(context, rawLhs, operandTypeName, expression.operands[0].sourceLocation);
                const SPIRVValue rhs = operationUsesVector && expression.operands[1].kind == UGLIR::ExpressionKind::Literal
                                           ? broadcastScalarValueToVector(context, rawRhs, operandTypeName, expression.operands[1].sourceLocation)
                                           : adaptValueToType(context, rawRhs, operandTypeName, expression.operands[1].sourceLocation);
                const std::string operationResultType = comparisonOperation ? resultType : operandTypeName;
                const uint32_t resultTypeId = getTypeId(operationResultType, expression.sourceLocation);
                const spv::Op opcode = getBinaryOpcode(expression.operatorName, operandTypeName, expression.sourceLocation);
                const uint32_t resultId = emitResult(context, opcode, resultTypeId, {lhs.id, rhs.id});
                if (comparisonOperation)
                {
                    return makeValue(resultId, resultType, expression.sourceLocation);
                }
                return adaptValueToType(context, makeValue(resultId, operationResultType, expression.sourceLocation), resultType, expression.sourceLocation);
            }

            /** Returns the SPIR-V opcode for one supported UGLIR binary operator and operand type. */
            spv::Op getBinaryOpcode(const std::string &operatorName, const std::string &operandTypeName, const UGLIR::SourceLocation &location)
            {
                static constexpr std::array<BinaryOpcodeRule, 18> kBinaryOpcodeRules{{
                    {"+", spv::OpFAdd, spv::OpIAdd, spv::OpIAdd, spv::OpIAdd},
                    {"-", spv::OpFSub, spv::OpISub, spv::OpISub, spv::OpISub},
                    {"*", spv::OpFMul, spv::OpIMul, spv::OpIMul, spv::OpIMul},
                    {"/", spv::OpFDiv, spv::OpUDiv, spv::OpSDiv, spv::OpSDiv},
                    {"%", spv::OpSRem, spv::OpUMod, spv::OpSRem, spv::OpSRem},
                    {"<", spv::OpFOrdLessThan, spv::OpULessThan, spv::OpSLessThan, spv::OpSLessThan},
                    {">", spv::OpFOrdGreaterThan, spv::OpUGreaterThan, spv::OpSGreaterThan, spv::OpSGreaterThan},
                    {"<=", spv::OpFOrdLessThanEqual, spv::OpULessThanEqual, spv::OpSLessThanEqual, spv::OpSLessThanEqual},
                    {">=", spv::OpFOrdGreaterThanEqual, spv::OpUGreaterThanEqual, spv::OpSGreaterThanEqual, spv::OpSGreaterThanEqual},
                    {"==", spv::OpFOrdEqual, spv::OpIEqual, spv::OpIEqual, spv::OpLogicalEqual},
                    {"!=", spv::OpFUnordNotEqual, spv::OpINotEqual, spv::OpINotEqual, spv::OpLogicalNotEqual},
                    {"&", spv::OpBitwiseAnd, spv::OpBitwiseAnd, spv::OpBitwiseAnd, spv::OpBitwiseAnd},
                    {"|", spv::OpBitwiseOr, spv::OpBitwiseOr, spv::OpBitwiseOr, spv::OpBitwiseOr},
                    {"^", spv::OpBitwiseXor, spv::OpBitwiseXor, spv::OpBitwiseXor, spv::OpBitwiseXor},
                    {"<<", spv::OpShiftLeftLogical, spv::OpShiftLeftLogical, spv::OpShiftLeftLogical, spv::OpShiftLeftLogical},
                    {">>", spv::OpShiftRightArithmetic, spv::OpShiftRightLogical, spv::OpShiftRightArithmetic, spv::OpShiftRightArithmetic},
                    {"||", spv::OpLogicalOr, spv::OpLogicalOr, spv::OpLogicalOr, spv::OpLogicalOr},
                    {"&&", spv::OpLogicalAnd, spv::OpLogicalAnd, spv::OpLogicalAnd, spv::OpLogicalAnd},
                }};
                for (const BinaryOpcodeRule &rule : kBinaryOpcodeRules)
                {
                    if (operatorName != rule.operatorName)
                    {
                        continue;
                    }
                    if (isBooleanScalarOrVectorValue(operandTypeName))
                    {
                        return rule.boolOp;
                    }
                    if (isFloatLikeScalarOrVectorValue(operandTypeName))
                    {
                        return rule.floatOp;
                    }
                    return isUnsignedIntegerOrVectorTypeName(operandTypeName) ? rule.uintOp : rule.sintOp;
                }
                addDiagnostic(location, "unsupported binary operator \"" + operatorName + "\" for direct SPIR-V emission.");
                return spv::OpIAdd;
            }

            /** Emits a supported unary expression. */
            SPIRVValue emitUnaryExpression(SPIRVFunctionContext &context, const UGLIR::Expression &expression)
            {
                if (expression.operands.empty())
                {
                    return failValue(expression.sourceLocation, "unary expression is missing its operand.");
                }
                if (expression.operatorName == "++" || expression.operatorName == "--")
                {
                    const SPIRVValue pointer = emitLValue(context, expression.operands.front());
                    const std::string valueTypeName = storageValueTypeName(pointer.typeName);
                    const SPIRVValue current = loadIfPointer(context, pointer, expression.sourceLocation);
                    const std::string canonicalValueType = valueTypeKeyForName(valueTypeName);
                    const uint32_t oneId = getScalarZeroOrOneConstantId(valueTypeScalarKind(canonicalValueType), true);
                    const spv::Op arithmeticOp = isFloatLikeScalarValue(canonicalValueType)
                                                     ? (expression.operatorName == "++" ? spv::OpFAdd : spv::OpFSub)
                                                     : (expression.operatorName == "++" ? spv::OpIAdd : spv::OpISub);
                    const uint32_t resultId = emitResult(context, arithmeticOp, getTypeId(valueTypeName, expression.sourceLocation), {current.id, oneId});
                    const SPIRVValue incremented{.id = resultId, .typeName = valueTypeName};
                    emitTypedStore(context, pointer, incremented, expression.sourceLocation);
                    return expression.isPostfix ? current : incremented;
                }

                const SPIRVValue operand = emitRValue(context, expression.operands.front());
                if (expression.operatorName == "+")
                {
                    const std::string targetType = hasScalarOrVectorValueType(expression.type)
                                                       ? valueTypeKeyForName(expression.type)
                                                       : valueTypeKeyForName(operand.typeName);
                    return adaptValueToType(context, operand, targetType, expression.sourceLocation);
                }
                if (expression.operatorName == "!")
                {
                    const uint32_t width = valueTypeVectorWidth(operand.typeName);
                    const std::string boolTargetType = width > 1u ? vectorKeyForScalar(boolTypeKey(), width) : boolTypeKey();
                    const SPIRVValue boolOperand = adaptValueToType(context, operand, boolTargetType, expression.operands.front().sourceLocation);
                    return makeValue(emitResult(context, spv::OpLogicalNot, getTypeId(boolTargetType, expression.sourceLocation), {boolOperand.id}), boolTargetType, expression.sourceLocation);
                }
                if (expression.operatorName == "-")
                {
                    const std::string targetType = hasScalarOrVectorValueType(expression.type)
                                                       ? valueTypeKeyForName(expression.type)
                                                       : valueTypeKeyForName(operand.typeName);
                    const SPIRVValue adaptedOperand = adaptValueToType(context, operand, targetType, expression.operands.front().sourceLocation);
                    const spv::Op op = isFloatLikeScalarOrVectorValue(targetType) ? spv::OpFNegate : spv::OpSNegate;
                    return makeValue(emitResult(context, op, getTypeId(targetType, expression.sourceLocation), {adaptedOperand.id}), targetType, expression.sourceLocation);
                }
                if (expression.operatorName == "~")
                {
                    const std::string resultType = hasScalarOrVectorValueType(expression.type) ? valueTypeKeyForName(expression.type) : valueTypeKeyForName(operand.typeName);
                    return makeValue(emitResult(context, spv::OpNot, getTypeId(resultType, expression.sourceLocation), {operand.id}), resultType, expression.sourceLocation);
                }
                addDiagnostic(expression.sourceLocation, "unsupported unary operator \"" + expression.operatorName + "\" for direct SPIR-V emission.");
                return operand;
            }

            /** Emits structured selection so only the chosen conditional operand is evaluated. */
            SPIRVValue emitConditionalExpression(SPIRVFunctionContext &context, const UGLIR::Expression &expression)
            {
                if (expression.operands.size() < 3u)
                {
                    return failValue(expression.sourceLocation, "conditional expression is missing one or more operands.");
                }
                const SPIRVValue condition = adaptValueToType(context, emitRValue(context, expression.operands[0]), boolTypeKey(), expression.operands[0].sourceLocation);
                const std::string resultType = valueTypeKeyForName(expression.type);
                const bool isVoidResult = resultType.empty() || resultType == "void";
                const uint32_t thenLabel = allocateId();
                const uint32_t elseLabel = allocateId();
                const uint32_t mergeLabel = allocateId();
                context.body.appendInstruction(spv::OpSelectionMerge, {mergeLabel, static_cast<uint32_t>(spv::SelectionControlMaskNone)});
                context.body.appendInstruction(spv::OpBranchConditional, {condition.id, thenLabel, elseLabel});
                context.blockTerminated = true;

                beginBlock(context, thenLabel);
                const SPIRVValue rawTrueValue = emitRValue(context, expression.operands[1]);
                const bool thenReachesMerge = !context.blockTerminated;
                const SPIRVValue selectedTrueValue = (!isVoidResult && thenReachesMerge)
                    ? adaptValueToType(context, rawTrueValue, resultType, expression.operands[1].sourceLocation)
                    : rawTrueValue;
                const uint32_t thenValueBlock = context.currentBlockId;
                branchTo(context, mergeLabel);

                beginBlock(context, elseLabel);
                const SPIRVValue rawFalseValue = emitRValue(context, expression.operands[2]);
                const bool elseReachesMerge = !context.blockTerminated;
                const SPIRVValue selectedFalseValue = (!isVoidResult && elseReachesMerge)
                    ? adaptValueToType(context, rawFalseValue, resultType, expression.operands[2].sourceLocation)
                    : rawFalseValue;
                const uint32_t elseValueBlock = context.currentBlockId;
                branchTo(context, mergeLabel);

                beginBlock(context, mergeLabel);
                if (!thenReachesMerge && !elseReachesMerge)
                {
                    context.body.appendInstruction(spv::OpUnreachable, {});
                    context.blockTerminated = true;
                    return makeValue(0, resultType, expression.sourceLocation);
                }
                if (isVoidResult)
                {
                    return makeValue(0, resultType, expression.sourceLocation);
                }
                if (thenReachesMerge && !elseReachesMerge)
                {
                    return selectedTrueValue;
                }
                if (!thenReachesMerge && elseReachesMerge)
                {
                    return selectedFalseValue;
                }
                const uint32_t resultId = emitResult(context, spv::OpPhi, getTypeId(resultType, expression.sourceLocation), {
                    selectedTrueValue.id,
                    thenValueBlock,
                    selectedFalseValue.id,
                    elseValueBlock,
                });
                return makeValue(resultId, resultType, expression.sourceLocation);
            }

            /** Stores a value into a multi-component vector swizzle by rebuilding the base vector. */
            std::optional<SPIRVValue> emitVectorSwizzleStore(SPIRVFunctionContext &context,
                                        const UGLIR::Expression &destination,
                                        const SPIRVValue &incomingValue,
                                        const UGLIR::SourceLocation &location,
                                        const std::string &operatorName,
                                        const std::string &computationType)
            {
                if (destination.kind != UGLIR::ExpressionKind::MemberRef || destination.operands.empty())
                {
                    return std::nullopt;
                }

                const std::vector<uint32_t> componentIndices = getVectorComponentIndices(destination.name);
                if (componentIndices.size() <= 1u)
                {
                    return std::nullopt;
                }
                if (valueTypeVectorWidth(destination.operands.front().type) <= 1u)
                {
                    return std::nullopt;
                }

                const SPIRVValue basePointer = emitLValue(context, destination.operands.front());
                if (!basePointer.isPointer)
                {
                    return failValue(location, "multi-component swizzle assignment requires an assignable vector base.");
                }

                const std::string baseTypeName = storageValueTypeName(basePointer.typeName);
                const uint32_t baseWidth = valueTypeVectorWidth(baseTypeName);
                if (baseWidth <= 1u)
                {
                    return failValue(location, "multi-component swizzle assignment requires a vector base.");
                }

                const std::string componentTypeName = valueTypeScalarKey(baseTypeName);
                const std::string incomingTypeName = componentIndices.size() == 1u
                                                         ? componentTypeName
                                                         : vectorKeyForScalar(componentTypeName, static_cast<uint32_t>(componentIndices.size()));
                const SPIRVValue currentValue = loadIfPointer(context, basePointer, destination.sourceLocation);
                SPIRVValue replacementValue = adaptValueToType(context, incomingValue, incomingTypeName, location);

                if (!operatorName.empty() && operatorName != "=")
                {
                    std::vector<uint32_t> shuffleOps{currentValue.id, currentValue.id};
                    shuffleOps.insert(shuffleOps.end(), componentIndices.begin(), componentIndices.end());
                    const uint32_t currentSwizzleId = emitResultVec(context, spv::OpVectorShuffle, getTypeId(incomingTypeName, location), shuffleOps);
                    replacementValue = emitCompoundBinaryValue(context, makeValue(currentSwizzleId, incomingTypeName, location), incomingValue, operatorName, computationType, incomingTypeName, location);
                }

                std::vector<uint32_t> componentIds;
                componentIds.reserve(baseWidth);
                const uint32_t componentTypeId = getTypeId(componentTypeName, location);
                for (uint32_t componentIndex = 0; componentIndex < baseWidth; ++componentIndex)
                {
                    uint32_t selectedValueId = 0;
                    for (uint32_t swizzleIndex = 0; swizzleIndex < componentIndices.size(); ++swizzleIndex)
                    {
                        if (componentIndices[swizzleIndex] != componentIndex)
                        {
                            continue;
                        }
                        selectedValueId = componentIndices.size() == 1u
                                              ? replacementValue.id
                                              : emitResult(context, spv::OpCompositeExtract, componentTypeId, {replacementValue.id, swizzleIndex});
                        break;
                    }
                    if (selectedValueId == 0)
                    {
                        selectedValueId = emitResult(context, spv::OpCompositeExtract, componentTypeId, {currentValue.id, componentIndex});
                    }
                    componentIds.push_back(selectedValueId);
                }

                const uint32_t rebuiltId = emitResultVec(context, spv::OpCompositeConstruct, getTypeId(baseTypeName, location), componentIds);
                emitTypedStore(context, basePointer, makeValue(rebuiltId, baseTypeName, location), location);
                return replacementValue;
            }

            /** Stores or compounds a scalar into a constant-indexed local matrix element by rebuilding the matrix value. */
            std::optional<SPIRVValue> emitMatrixElementStore(SPIRVFunctionContext &context,
                                        const UGLIR::Expression &destination,
                                        const SPIRVValue &incomingValue,
                                        const std::string &operatorName,
                                        const std::string &computationType,
                                        const UGLIR::SourceLocation &location)
            {
                if (destination.kind != UGLIR::ExpressionKind::Subscript || destination.operands.size() < 2u)
                {
                    return std::nullopt;
                }
                const UGLIR::Expression &rowSubscript = destination.operands.front();
                if (rowSubscript.kind != UGLIR::ExpressionKind::Subscript || rowSubscript.operands.size() < 2u)
                {
                    return std::nullopt;
                }

                const std::optional<uint32_t> rowIndex = getSwitchCaseLiteral(rowSubscript.operands[1]);
                const std::optional<uint32_t> columnIndex = getSwitchCaseLiteral(destination.operands[1]);
                if (!rowIndex.has_value() || !columnIndex.has_value())
                {
                    return std::nullopt;
                }

                const std::optional<SPIRVMatrixShape> matrixShape = matrixShapeForRegisteredType(rowSubscript.operands.front().type);
                if (!matrixShape.has_value())
                {
                    return std::nullopt;
                }
                const SPIRVValue matrixPointer = emitLValue(context, rowSubscript.operands.front());
                if (!matrixPointer.isPointer)
                {
                    return std::nullopt;
                }
                if (*rowIndex >= matrixShape->rowCount || *columnIndex >= matrixShape->columnCount)
                {
                    return failValue(location, "matrix element store index is out of range.");
                }

                const SPIRVValue matrixValue = loadIfPointer(context, matrixPointer, location);
                SPIRVValue replacementScalar;
                if (operatorName.empty() || operatorName == "=")
                {
                    replacementScalar = adaptValueToType(context, incomingValue, matrixShape->scalarTypeName, location);
                }
                else
                {
                    const SPIRVValue rowValue = emitMatrixRowValue(context, matrixValue, *rowIndex, location);
                    const SPIRVValue currentScalar = emitVectorComponentValue(context, rowValue, *columnIndex, location);
                    replacementScalar = emitCompoundBinaryValue(context, currentScalar, incomingValue, operatorName, computationType, matrixShape->scalarTypeName, location);
                    if (replacementScalar.id == 0u)
                    {
                        return SPIRVValue{};
                    }
                }
                std::vector<SPIRVValue> rowValues;
                rowValues.reserve(matrixShape->rowCount);
                for (uint32_t currentRow = 0; currentRow < matrixShape->rowCount; ++currentRow)
                {
                    SPIRVValue rowValue = emitMatrixRowValue(context, matrixValue, currentRow, location);
                    if (currentRow == *rowIndex)
                    {
                        std::vector<uint32_t> rowComponents;
                        rowComponents.reserve(matrixShape->columnCount);
                        for (uint32_t currentColumn = 0; currentColumn < matrixShape->columnCount; ++currentColumn)
                        {
                            if (currentColumn == *columnIndex)
                            {
                                rowComponents.push_back(replacementScalar.id);
                                continue;
                            }
                            rowComponents.push_back(emitVectorComponentValue(context, rowValue, currentColumn, location).id);
                        }
                        rowValue = emitVectorValueFromComponents(context, matrixShape->rowVectorTypeName, rowComponents, location);
                    }
                    rowValues.push_back(rowValue);
                }

                const SPIRVValue rebuiltMatrix = emitMatrixValueFromRows(context, matrixPointer.typeName, rowValues, location);
                emitTypedStore(context, matrixPointer, rebuiltMatrix, location);
                return replacementScalar;
            }

            /** Emits an assignment and returns the converted value that was stored, without re-evaluating its destination. */
            SPIRVValue emitStoreExpression(SPIRVFunctionContext &context, const UGLIR::Expression &expression)
            {
                if (expression.operands.size() < 2u)
                {
                    return failValue(expression.sourceLocation, "store expression is missing its destination or value operand.");
                }
                if (expression.operands[0].kind == UGLIR::ExpressionKind::DeclRef &&
                    isResourceAliasType(expression.operands[0].type))
                {
                    const std::string aliasName = expression.operands[0].name;
                    const SPIRVResourceInfo *resource = findResourceAliasInitializer(context, expression.operands[1]);
                    if (resource == nullptr)
                    {
                        return failValue(expression.sourceLocation, "resource alias assignment cannot resolve a reflected resource.");
                    }
                    const bool isOpaqueTextureOrSampler = resource->binding != nullptr &&
                        (resource->binding->kind == UGLIR::ResourceKind::Texture ||
                         resource->binding->kind == UGLIR::ResourceKind::StorageTexture ||
                         resource->binding->kind == UGLIR::ResourceKind::Sampler);
                    if (!mModule.reflection.arguments.enabled && isOpaqueTextureOrSampler && context.controlFlowDepth > 0u)
                    {
                        const auto depthIter = context.resourceObjectAliasScopeDepths.find(aliasName);
                        if (depthIter == context.resourceObjectAliasScopeDepths.end() || depthIter->second < context.controlFlowDepth)
                        {
                            addDiagnostic(expression.sourceLocation,
                                          "rebinding opaque texture or sampler alias \"" + aliasName +
                                              "\" inside a branch or loop is not supported in BindGroup mode.");
                            return makeVoidValue();
                        }
                    }
                    assignResourceAlias(context, aliasName, *resource, expression.sourceLocation);
                    if (resource->binding != nullptr && resource->binding->kind == UGLIR::ResourceKind::Texture)
                    {
                        const uint32_t objectId = loadResourceObjectForExpression(context, expression.operands[1], *resource);
                        if (objectId != 0)
                        {
                            context.resourceObjectAliases[aliasName] = makeValue(objectId, resource->binding->elementType, expression.sourceLocation);
                        }
                    }
                    return makeVoidValue();
                }
                SPIRVValue value = emitRValue(context, expression.operands[1]);
                if (const auto stored = emitMatrixElementStore(context,
                                                                expression.operands[0],
                                                                value,
                                                                expression.operatorName,
                                                                expression.computationType,
                                                                expression.sourceLocation))
                {
                    return *stored;
                }
                if (const auto stored = emitVectorSwizzleStore(context, expression.operands[0], value, expression.sourceLocation, expression.operatorName, expression.computationType))
                {
                    return *stored;
                }

                const SPIRVValue pointer = emitLValue(context, expression.operands[0]);
                const std::string pointerValueType = storageValueTypeName(pointer.typeName);
                if (!expression.operatorName.empty() && expression.operatorName != "=")
                {
                    const SPIRVValue current = loadIfPointer(context, pointer, expression.operands[0].sourceLocation);
                    value = emitCompoundBinaryValue(context, current, value, expression.operatorName, expression.computationType, pointerValueType, expression.sourceLocation);
                    if (value.id == 0u)
                    {
                        return {};
                    }
                }
                else
                {
                    value = adaptValueToType(context, value, pointerValueType, expression.sourceLocation);
                }
                emitTypedStore(context, pointer, value, expression.sourceLocation);
                return value;
            }

            /** Emits an expression in lvalue position and returns a pointer. */
            SPIRVValue emitLValue(SPIRVFunctionContext &context, const UGLIR::Expression &expression)
            {
                switch (expression.kind)
                {
                case UGLIR::ExpressionKind::DeclRef:
                {
                    const auto iter = context.localPointers.find(expression.name);
                    if (iter != context.localPointers.end())
                    {
                        return iter->second;
                    }
                    return failValue(expression.sourceLocation, "declaration reference \"" + expression.name + "\" is not assignable in direct SPIR-V emission.");
                }
                case UGLIR::ExpressionKind::ThisRef:
                {
                    const auto iter = context.localPointers.find("this");
                    if (iter != context.localPointers.end())
                    {
                        return iter->second;
                    }
                    return failValue(expression.sourceLocation, "this reference is not assignable in direct SPIR-V emission.");
                }
                case UGLIR::ExpressionKind::Subscript:
                    return emitSubscriptPointer(context, expression);
                case UGLIR::ExpressionKind::MemberRef:
                {
                    if (const SPIRVResourceInfo *resource = findResourceForExpression(context, expression))
                    {
                        SPIRVValue resourcePointer = makePointerValue(resource->variableId,
                                                                       resource->binding->elementType,
                                                                       storageClassForResource(*resource),
                                                                       expression.sourceLocation);
                        resourcePointer.isResourceRoot = true;
                        return resourcePointer;
                    }
                    const SPIRVValue memberPointer = emitStructMemberPointer(context, expression);
                    if (memberPointer.id != 0)
                    {
                        return memberPointer;
                    }
                    return failValue(expression.sourceLocation, "member reference \"" + expression.name + "\" is not assignable in direct SPIR-V emission.");
                }
                case UGLIR::ExpressionKind::Cast:
                case UGLIR::ExpressionKind::Construct:
                    if (!expression.operands.empty())
                    {
                        return emitLValue(context, expression.operands.front());
                    }
                    return failValue(expression.sourceLocation, "wrapped lvalue expression is missing its operand.");
                default:
                    if (!expression.operands.empty())
                    {
                        return emitLValue(context, expression.operands.front());
                    }
                    return failValue(expression.sourceLocation, "unsupported lvalue expression in direct SPIR-V emission.");
                }
            }

            /** Emits a pointer to a storage-buffer element or an array/vector component in its original address space. */
            SPIRVValue emitSubscriptPointer(SPIRVFunctionContext &context,
                                             const UGLIR::Expression &expression)
            {
                if (expression.operands.size() < 2u)
                {
                    return failValue(expression.sourceLocation, "subscript expression is missing its base or index operand.");
                }
                if (mModule.reflection.arguments.enabled && isArgumentBufferExpression(context, expression.operands[0]))
                {
                    const auto index = emitRValue(context, expression.operands[1]);
                    return emitArgumentBufferPointer(context, expression.operands[0], index.id);
                }
                const SPIRVResourceInfo *resource = findResourceForExpression(context, expression.operands[0]);
                if (resource == nullptr)
                {
                    return emitArraySubscriptPointer(context, expression);
                }
                if (resource->binding == nullptr || resource->binding->kind != UGLIR::ResourceKind::StorageBuffer)
                {
                    return failValue(expression.sourceLocation,
                        "direct SPIR-V subscript expressions require a StructuredBuffer or RWStructuredBuffer resource.");
                }
                const SPIRVValue index = emitRValue(context, expression.operands[1]);
                return emitStorageBufferElementPointer(context, *resource, index.id, expression.sourceLocation);
            }

            /** Materializes constructed local arrays or resolves an existing array memory object. */
            SPIRVValue emitSubscriptBasePointer(SPIRVFunctionContext &context,
                                                 const UGLIR::Expression &expression)
            {
                const UGLIR::Type *baseType = findType(expression.type);
                if (baseType == nullptr)
                {
                    baseType = findType(valueTypeKeyForName(expression.type));
                }
                if (expression.kind != UGLIR::ExpressionKind::Construct ||
                    baseType == nullptr || baseType->kind != UGLIR::TypeKind::Array)
                {
                    return emitLValue(context, expression);
                }
                const std::string arrayKey = makeConstantArrayTemporaryKey(expression);
                const auto arrayPointer = context.constantArrayPointers.find(arrayKey);
                if (arrayPointer == context.constantArrayPointers.end())
                {
                    return failValue(expression.sourceLocation,
                        "constructed array subscript is missing its predeclared SPIR-V temporary.");
                }
                const SPIRVValue arrayValue = emitConstructExpression(context, expression);
                emitTypedStore(context, arrayPointer->second, arrayValue, expression.sourceLocation);
                return arrayPointer->second;
            }

            /** Addresses an array element using its parent's physical or computation-only layout. */
            SPIRVValue emitArraySubscriptPointer(SPIRVFunctionContext &context,
                                                  const UGLIR::Expression &expression)
            {
                const SPIRVValue basePointer = emitSubscriptBasePointer(context, expression.operands[0]);
                const UGLIR::Type *baseType = findType(basePointer.typeName);
                if (!basePointer.isPointer || baseType == nullptr)
                {
                    return failValue(expression.sourceLocation,
                        "direct SPIR-V subscript expressions require a storage buffer, array, or vector memory object.");
                }
                const bool isArray = baseType->kind == UGLIR::TypeKind::Array;
                const bool isVector = baseType->kind == UGLIR::TypeKind::Vector;
                if (!isArray && !isVector)
                {
                    return failValue(expression.sourceLocation,
                        "direct SPIR-V subscript expressions require a storage buffer, array, or vector memory object.");
                }
                const SPIRVValue index = emitRValue(context, expression.operands[1]);
                const std::string elementValueType = storageValueTypeName(baseType->elementType);
                const uint32_t elementPointerTypeId = getPointerTypeId(
                    getMemoryValueTypeId(elementValueType, basePointer.storageClass, expression.sourceLocation),
                    basePointer.storageClass);
                const uint32_t resultId = emitResult(context, spv::OpAccessChain, elementPointerTypeId, {basePointer.id, index.id});
                return makePointerValue(resultId, baseType->elementType, basePointer.storageClass, expression.sourceLocation, false);
            }

            /** Returns the reflected resource reached by a member-reference expression or local alias. */
            const SPIRVResourceInfo *findResourceForExpression(const SPIRVFunctionContext &context, const UGLIR::Expression &expression) const
            {
                if (expression.kind == UGLIR::ExpressionKind::Cast &&
                    !expression.operands.empty())
                {
                    return findResourceForExpression(context, expression.operands.front());
                }
                if (expression.kind == UGLIR::ExpressionKind::Construct && expression.operands.size() == 1u)
                {
                    const UGLIR::Type *constructedType = findType(expression.type);
                    if (constructedType == nullptr || constructedType->kind != UGLIR::TypeKind::Array)
                    {
                        return findResourceForExpression(context, expression.operands.front());
                    }
                }
                if (expression.kind == UGLIR::ExpressionKind::Subscript &&
                    !expression.operands.empty())
                {
                    const SPIRVResourceInfo *baseResource = findResourceForExpression(context, expression.operands.front());
                    if (baseResource != nullptr &&
                        baseResource->binding != nullptr &&
                        baseResource->binding->kind == UGLIR::ResourceKind::Texture)
                    {
                        return baseResource;
                    }
                }
                if (expression.kind == UGLIR::ExpressionKind::DeclRef)
                {
                    const auto aliasIter = context.resourceAliases.find(expression.name);
                    if (aliasIter != context.resourceAliases.end())
                    {
                        return aliasIter->second;
                    }
                    if (context.localPointers.contains(expression.name) || context.parameterValues.contains(expression.name))
                    {
                        return nullptr;
                    }
                    const auto resourceIter = mResourcesByUGLIRName.find(expression.name);
                    if (resourceIter != mResourcesByUGLIRName.end())
                    {
                        return &resourceIter->second;
                    }
                }
                if (expression.kind == UGLIR::ExpressionKind::MemberRef)
                {
                    const SPIRVResourceInfo *reflected = findReflectedResourceForExpression(expression);
                    if (reflected != nullptr && reflected->binding != nullptr &&
                        reflected->binding->kind == UGLIR::ResourceKind::InputAttachment)
                    {
                        return reflected;
                    }
                    const UGLIR::Expression *root = &expression;
                    while ((root->kind == UGLIR::ExpressionKind::MemberRef ||
                            root->kind == UGLIR::ExpressionKind::Cast ||
                            root->kind == UGLIR::ExpressionKind::Construct) &&
                           !root->operands.empty())
                    {
                        root = &root->operands.front();
                    }
                    if (root->kind == UGLIR::ExpressionKind::DeclRef &&
                        !context.resourceAliases.contains(root->name) &&
                        (context.localPointers.contains(root->name) || context.parameterValues.contains(root->name)))
                    {
                        return nullptr;
                    }
                    return reflected;
                }
                return findReflectedResourceForExpression(expression);
            }

            /** Returns the reflected resource reached by a member-reference expression. */
            const SPIRVResourceInfo *findReflectedResourceForExpression(const UGLIR::Expression &expression) const
            {
                const UGLIR::ResourceBinding *resource = UGLIR::findReflectedResource(mModule, expression);
                if (resource == nullptr)
                {
                    return nullptr;
                }
                const auto iter = mResourcesByUGLIRName.find(resource->name);
                return iter == mResourcesByUGLIRName.end() ? nullptr : &iter->second;
            }

            /** Returns the first reflected resource with the requested component ABI role. */
            const SPIRVResourceInfo *findFirstComponentABIResource(UGLIR::ResourceRole componentKind) const
            {
                for (const UGLIR::ResourceBinding &binding : mModule.reflection.resources)
                {
                    if (binding.resourceRole != componentKind)
                    {
                        continue;
                    }
                    const auto iter = mResourcesByUGLIRName.find(binding.name);
                    if (iter != mResourcesByUGLIRName.end())
                    {
                        return &iter->second;
                    }
                }
                return nullptr;
            }

            /** Returns the zero value for a registered scalar, vector, matrix or aggregate type. */
            uint32_t getDefaultValueId(const std::string &typeName, const UGLIR::SourceLocation &location)
            {
                if (describeTypeName(typeName).has_value() || findType(typeName) != nullptr)
                {
                    const uint32_t typeId = getTypeId(typeName, location);
                    if (const auto existing = mNullConstants.find(typeId); existing != mNullConstants.end())
                    {
                        return existing->second;
                    }
                    const uint32_t constantId = allocateId();
                    mTypesConstantsGlobals.appendInstruction(spv::OpConstantNull, {typeId, constantId});
                    mNullConstants.emplace(typeId, constantId);
                    return constantId;
                }
                addDiagnostic(location, "no default value is available for type \"" + typeName + "\".");
                return getUIntConstant(0);
            }

            /** Assembles all SPIR-V sections into a complete module word vector. */
            std::vector<uint32_t> assembleModuleWords() const
            {
                std::vector<uint32_t> words;
                words.reserve(5u + mCapabilityTracker.getCapabilities().words().size() + mCapabilityTracker.getExtensions().words().size() + mExtInstImports.words().size() + mMemoryModel.words().size() + mEntryPoints.words().size() +
                              mExecutionModes.words().size() + mDebugNames.words().size() + mAnnotations.words().size() +
                              mTypesConstantsGlobals.words().size() + mFunctions.words().size());
                words.push_back(spv::MagicNumber);
                words.push_back(RuntimeSPIRVVersionWord);
                words.push_back(0u);
                words.push_back(mNextId);
                words.push_back(0u);
                appendSection(words, mCapabilityTracker.getCapabilities());
                appendSection(words, mCapabilityTracker.getExtensions());
                appendSection(words, mExtInstImports);
                appendSection(words, mMemoryModel);
                appendSection(words, mEntryPoints);
                appendSection(words, mExecutionModes);
                appendSection(words, mDebugNames);
                appendSection(words, mAnnotations);
                appendSection(words, mTypesConstantsGlobals);
                appendSection(words, mFunctions);
                return words;
            }

            /** Appends one SPIR-V section to the final module word vector. */
            static void appendSection(std::vector<uint32_t> &words, const SPIRVInstructionBuilder &section)
            {
                const std::vector<uint32_t> &sectionWords = section.words();
                words.insert(words.end(), sectionWords.begin(), sectionWords.end());
            }
        };
    } // namespace

    SPIRVModuleBuildResult buildSPIRVModuleFromUGLIR(const UGLIR::Module &module)
    {
        UGLIRSPIRVModuleBuilder builder(module);
        return builder.run();
    }
} // namespace UGLC::CodeGen::SPIRVEmitter
