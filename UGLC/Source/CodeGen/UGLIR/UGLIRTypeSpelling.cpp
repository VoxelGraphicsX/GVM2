/** Type-name spelling, parsing, and classification helpers shared by the UGLIR lowering passes. */
#include "UGLIRTypeSpelling.hpp"
#include <clang/AST/Attr.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>

namespace UGLC::CodeGen::UGLIR
{
    namespace TypeSpelling
    {
        namespace
        {
            /** Looks up a mapped value in a static constexpr pair table. */
            template <typename Key, typename Val, size_t N>
            Val lookupMapped(Key key, const std::array<std::pair<Key, Val>, N> &table, Val fallback)
            {
                for (const auto &[entryKey, entryVal] : table)
                {
                    if (entryKey == key)
                    {
                        return entryVal;
                    }
                }
                return fallback;
            }

            /** Returns the Clang class template specialization for a record type when available. */
            const clang::ClassTemplateSpecializationDecl *asClassTemplateSpec(const clang::QualType &type, bool tryCanonical)
            {
                const clang::CXXRecordDecl *recordDecl = type.getNonReferenceType()->getAsCXXRecordDecl();
                if (recordDecl == nullptr && tryCanonical)
                {
                    recordDecl = type.getCanonicalType().getNonReferenceType()->getAsCXXRecordDecl();
                }
                const auto *spec = llvm::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>(recordDecl);
                if (spec == nullptr)
                {
                    spec = llvm::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>(recordDefinition(recordDecl));
                }
                return spec;
            }

            /** Finds a nested TypedefNameDecl inside an owner record by exact unqualified name. */
            clang::QualType findNestedTypeAlias(const clang::CXXRecordDecl *ownerRecord, const std::string &aliasName)
            {
                if (ownerRecord == nullptr)
                {
                    return {};
                }
                for (const clang::Decl *decl : ownerRecord->decls())
                {
                    const auto *aliasDecl = llvm::dyn_cast_or_null<clang::TypedefNameDecl>(decl);
                    if (aliasDecl != nullptr && aliasDecl->getNameAsString() == aliasName)
                    {
                        return aliasDecl->getUnderlyingType();
                    }
                }
                return {};
            }
            std::string makeUGLIntrinsicStem(const std::string &functionName)
            {
                std::string stem = functionName;
                if (const size_t pos = stem.rfind("::"); pos != std::string::npos)
                {
                    stem = stem.substr(pos + 2u);
                }
                if (const size_t pos = stem.rfind('.'); pos != std::string::npos)
                {
                    stem = stem.substr(pos + 1u);
                }
                if (const size_t pos = stem.find("__T"); pos != std::string::npos)
                {
                    stem = stem.substr(0, pos);
                }
                for (const char *prefix : {"UGL__", "std____math__"})
                {
                    const size_t len = std::strlen(prefix);
                    if (stem.starts_with(prefix))
                    {
                        stem = stem.substr(len);
                    }
                }
                return stem;
            }

            std::vector<std::string> splitTemplateArgumentList(const std::string &argumentText)
            {
                std::vector<std::string> result;
                size_t argumentStart = 0;
                int nestedDepth = 0;
                for (size_t i = 0; i <= argumentText.size(); ++i)
                {
                    const bool atEnd = i == argumentText.size();
                    const char ch = atEnd ? ',' : argumentText[i];
                    if (!atEnd)
                    {
                        if (ch == '<')
                        {
                            ++nestedDepth;
                        }
                        else if (ch == '>')
                        {
                            --nestedDepth;
                        }
                    }
                    if ((atEnd || ch == ',') && nestedDepth == 0)
                    {
                        result.push_back(trimCopy(argumentText.substr(argumentStart, i - argumentStart)));
                        argumentStart = i + 1u;
                    }
                }
                return result;
            }

            ScalarKind scalarKindFromUGLTemplateScalarSpelling(std::string scalarName)
            {
                scalarName = trimCopy(scalarName);
                if (scalarName.starts_with("UGL::"))
                {
                    scalarName = scalarName.substr(5u);
                }
                if (scalarName == "int_t")
                {
                    return ScalarKind::Int;
                }
                if (scalarName == "uint_t")
                {
                    return ScalarKind::UInt;
                }
                if (scalarName == "bool_t")
                {
                    return ScalarKind::Bool;
                }
                return scalarKindFromTypeName(scalarName);
            }

            ScalarKind scalarKindFromEncodedUGLTemplateToken(std::string token)
            {
                if (token == "UGL::half_t" || token == "UGL_half_t" || token == "half_t")
                {
                    return ScalarKind::Half;
                }
                if (token == "unsigned_int")
                {
                    return ScalarKind::UInt;
                }
                std::replace(token.begin(), token.end(), '_', ' ');
                return scalarKindFromTypeName(token);
            }
        } // namespace

        bool isFragmentKillCapableEntryKind(ShaderEntryKind entryKind)
        {
            return entryKind == ShaderEntryKind::Fragment || entryKind == ShaderEntryKind::PixelLocal;
        }

        const char *describeEntryKindForDiagnostic(ShaderEntryKind entryKind)
        {
            static constexpr std::array<const char *, 5> kNames = {"shader", "compute", "vertex", "fragment", "pixel"};
            const size_t idx = static_cast<size_t>(entryKind);
            return idx < kNames.size() ? kNames[idx] : "shader";
        }

        const char *getFragmentKillIntrinsicDiagnosticName(IntrinsicCallKind intrinsicCallKind)
        {
            if (intrinsicCallKind == IntrinsicCallKind::DiscardFragment)
            {
                return "discard_fragment";
            }
            return intrinsicCallKind == IntrinsicCallKind::Clip ? "clip" : "";
        }

        IntrinsicCallKind classifyTextureIntrinsicCallKind(const std::string &methodName)
        {
            using K = UGLC::CodeGen::TextureMemberCallKind;
            static constexpr std::array<std::pair<K, IntrinsicCallKind>, 12> kMap = {{
                {K::Read, IntrinsicCallKind::TextureRead},
                {K::Write, IntrinsicCallKind::TextureWrite},
                {K::Sample, IntrinsicCallKind::TextureSample},
                {K::SampleLevel, IntrinsicCallKind::TextureSampleLevel},
                {K::SampleGrad, IntrinsicCallKind::TextureSampleGrad},
                {K::Gather, IntrinsicCallKind::TextureGather},
                {K::GatherCmp, IntrinsicCallKind::TextureGather},
                {K::GatherRed, IntrinsicCallKind::TextureGatherRed},
                {K::GatherGreen, IntrinsicCallKind::TextureGatherGreen},
                {K::GatherBlue, IntrinsicCallKind::TextureGatherBlue},
                {K::GatherAlpha, IntrinsicCallKind::TextureGatherAlpha},
                {K::GetDimensions, IntrinsicCallKind::TextureGetDimensions},
            }};
            return lookupMapped(UGLC::CodeGen::classifyTextureMemberCall(makeUGLIntrinsicStem(methodName)), kMap, IntrinsicCallKind::None);
        }

        IntrinsicCallKind classifyCallIntrinsicCallKind(const std::string &functionName)
        {
            static const std::unordered_map<std::string, IntrinsicCallKind> kKinds = {
                {"discard_fragment", IntrinsicCallKind::DiscardFragment},
                {"clip", IntrinsicCallKind::Clip},
                {"GroupMemoryBarrier", IntrinsicCallKind::GroupMemoryBarrier},
                {"GroupMemoryBarrierWithGroupSync", IntrinsicCallKind::GroupMemoryBarrierWithGroupSync},
                {"DeviceMemoryBarrier", IntrinsicCallKind::DeviceMemoryBarrier},
                {"DeviceMemoryBarrierWithGroupSync", IntrinsicCallKind::DeviceMemoryBarrierWithGroupSync},
                {"AllMemoryBarrier", IntrinsicCallKind::AllMemoryBarrier},
                {"AllMemoryBarrierWithGroupSync", IntrinsicCallKind::AllMemoryBarrierWithGroupSync},
                {"atomicAdd", IntrinsicCallKind::AtomicAdd},
                {"atomicAnd", IntrinsicCallKind::AtomicAnd},
                {"atomicOr", IntrinsicCallKind::AtomicOr},
                {"atomicMin", IntrinsicCallKind::AtomicMin},
                {"atomicMax", IntrinsicCallKind::AtomicMax},
                {"atomicLoad", IntrinsicCallKind::AtomicLoad},
                {"atomicStore", IntrinsicCallKind::AtomicStore},
                {"atomicCompareExchange", IntrinsicCallKind::AtomicCompareExchange},
                {"WaveGetLaneIndex", IntrinsicCallKind::WaveGetLaneIndex},
                {"WaveGetLaneCount", IntrinsicCallKind::WaveGetLaneCount},
                {"WaveActiveBallot", IntrinsicCallKind::WaveActiveBallot},
                {"WaveActiveCountBits", IntrinsicCallKind::WaveActiveCountBits},
                {"WavePrefixCountBits", IntrinsicCallKind::WavePrefixCountBits},
                {"WavePrefixSum", IntrinsicCallKind::WavePrefixSum},
                {"WaveReadLaneAt", IntrinsicCallKind::WaveReadLaneAt},
                {"WaveReadLaneFirst", IntrinsicCallKind::WaveReadLaneFirst},
                {"WaveMatch", IntrinsicCallKind::WaveMatch},
                {"QuadReadLaneAt", IntrinsicCallKind::QuadReadLaneAt},
                {"QuadReadAcrossX", IntrinsicCallKind::QuadReadAcrossX},
                {"QuadReadAcrossY", IntrinsicCallKind::QuadReadAcrossY},
                {"QuadReadAcrossDiagonal", IntrinsicCallKind::QuadReadAcrossDiagonal},
                {"WaveReadAcrossX", IntrinsicCallKind::QuadReadAcrossX},
                {"WaveReadAcrossY", IntrinsicCallKind::QuadReadAcrossY},
                {"WaveReadAcrossDiagonal", IntrinsicCallKind::QuadReadAcrossDiagonal},
                {"asfloat", IntrinsicCallKind::BitcastAsFloat},
                {"asuint", IntrinsicCallKind::BitcastAsUInt},
                {"asint", IntrinsicCallKind::BitcastAsInt},
                {"abs", IntrinsicCallKind::MathAbs},
                {"acos", IntrinsicCallKind::MathAcos},
                {"all", IntrinsicCallKind::MathAll},
                {"any", IntrinsicCallKind::MathAny},
                {"asin", IntrinsicCallKind::MathAsin},
                {"atan", IntrinsicCallKind::MathAtan},
                {"atan2", IntrinsicCallKind::MathAtan2},
                {"ceil", IntrinsicCallKind::MathCeil},
                {"clamp", IntrinsicCallKind::MathClamp},
                {"cos", IntrinsicCallKind::MathCos},
                {"cross", IntrinsicCallKind::MathCross},
                {"ddx", IntrinsicCallKind::MathDdx},
                {"ddy", IntrinsicCallKind::MathDdy},
                {"distance", IntrinsicCallKind::MathDistance},
                {"dot", IntrinsicCallKind::MathDot},
                {"exp", IntrinsicCallKind::MathExp},
                {"exp2", IntrinsicCallKind::MathExp2},
                {"floor", IntrinsicCallKind::MathFloor},
                {"frac", IntrinsicCallKind::MathFrac},
                {"fmod", IntrinsicCallKind::MathFmod},
                {"firstbithigh", IntrinsicCallKind::MathFirstBitHigh},
                {"firstbitlow", IntrinsicCallKind::MathFirstBitLow},
                {"length", IntrinsicCallKind::MathLength},
                {"lerp", IntrinsicCallKind::MathLerp},
                {"log", IntrinsicCallKind::MathLog},
                {"log2", IntrinsicCallKind::MathLog2},
                {"max", IntrinsicCallKind::MathMax},
                {"min", IntrinsicCallKind::MathMin},
                {"modf", IntrinsicCallKind::MathModf},
                {"mul", IntrinsicCallKind::MathMul},
                {"normalize", IntrinsicCallKind::MathNormalize},
                {"pow", IntrinsicCallKind::MathPow},
                {"reflect", IntrinsicCallKind::MathReflect},
                {"round", IntrinsicCallKind::MathRound},
                {"rsqrt", IntrinsicCallKind::MathRsqrt},
                {"saturate", IntrinsicCallKind::MathSaturate},
                {"sign", IntrinsicCallKind::MathSign},
                {"sin", IntrinsicCallKind::MathSin},
                {"sincos", IntrinsicCallKind::MathSincos},
                {"sqrt", IntrinsicCallKind::MathSqrt},
                {"step", IntrinsicCallKind::MathStep},
                {"smoothstep", IntrinsicCallKind::MathSmoothstep},
                {"tan", IntrinsicCallKind::MathTan},
                {"transpose", IntrinsicCallKind::MathTranspose},
            };
            const auto iter = kKinds.find(makeUGLIntrinsicStem(functionName));
            return iter != kKinds.end() ? iter->second : IntrinsicCallKind::None;
        }

        bool isOmissibleFramebufferDefaultInitializer(const clang::Expr *expr)
        {
            const clang::Expr *init = PixelLocalFieldAnalysis::stripTransparentExprWrappers(expr);
            if (init == nullptr ||
                llvm::isa<clang::ImplicitValueInitExpr, clang::CXXScalarValueInitExpr, clang::CXXDefaultInitExpr, clang::CXXDefaultArgExpr>(init))
            {
                return true;
            }
            if (const auto *constantExpr = llvm::dyn_cast<clang::ConstantExpr>(init))
            {
                return isOmissibleFramebufferDefaultInitializer(constantExpr->getSubExpr());
            }
            if (const auto *initListExpr = llvm::dyn_cast<clang::InitListExpr>(init))
            {
                return std::all_of(initListExpr->inits().begin(), initListExpr->inits().end(), isOmissibleFramebufferDefaultInitializer);
            }
            if (const auto *constructExpr = llvm::dyn_cast<clang::CXXConstructExpr>(init))
            {
                return std::all_of(constructExpr->arg_begin(), constructExpr->arg_end(), isOmissibleFramebufferDefaultInitializer);
            }
            return false;
        }

        const clang::CXXRecordDecl *recordDefinition(const clang::CXXRecordDecl *recordDecl)
        {
            if (recordDecl == nullptr)
            {
                return nullptr;
            }
            const clang::CXXRecordDecl *definition = recordDecl->getDefinition();
            return definition != nullptr ? definition : recordDecl;
        }

        const clang::Stmt *stripNonSemanticStatementWrappers(const clang::Stmt *stmt)
        {
            const clang::Stmt *current = stmt;
            while (const auto *attributedStmt = llvm::dyn_cast_or_null<clang::AttributedStmt>(current))
            {
                current = attributedStmt->getSubStmt();
            }
            return current;
        }

        std::vector<const clang::FieldDecl *> collectRecordFields(const clang::CXXRecordDecl *recordDecl)
        {
            std::vector<const clang::FieldDecl *> result;
            recordDecl = recordDefinition(recordDecl);
            if (recordDecl == nullptr)
            {
                return result;
            }
            if (recordDecl->isThisDeclarationADefinition())
            {
                for (const clang::CXXBaseSpecifier &base : recordDecl->bases())
                {
                    const clang::CXXRecordDecl *baseRecord = recordDefinition(base.getType()->getAsCXXRecordDecl());
                    if (baseRecord == nullptr || baseRecord->isEmpty())
                    {
                        continue;
                    }
                    const std::vector<const clang::FieldDecl *> baseFields = collectRecordFields(baseRecord);
                    result.insert(result.end(), baseFields.begin(), baseFields.end());
                }
                for (const clang::FieldDecl *fieldDecl : recordDecl->fields())
                {
                    result.push_back(fieldDecl);
                }
                if (!result.empty())
                {
                    return result;
                }
            }
            if (const clang::CXXRecordDecl *memberPattern = recordDecl->getInstantiatedFromMemberClass())
            {
                return collectRecordFields(memberPattern);
            }
            const auto *specDecl = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(recordDecl);
            if (specDecl == nullptr || specDecl->getSpecializedTemplate() == nullptr)
            {
                return result;
            }
            const clang::CXXRecordDecl *patternDecl = recordDefinition(specDecl->getSpecializedTemplate()->getTemplatedDecl());
            if (patternDecl != nullptr && patternDecl->isThisDeclarationADefinition())
            {
                for (const clang::FieldDecl *fieldDecl : patternDecl->fields())
                {
                    result.push_back(fieldDecl);
                }
            }
            return result;
        }

        bool isStatelessRecordType(clang::QualType type)
        {
            if (type.isNull())
            {
                return false;
            }
            if (type->isPointerType())
            {
                type = type->getPointeeType();
            }
            const clang::CXXRecordDecl *recordDecl = recordDefinition(type.getNonReferenceType()->getAsCXXRecordDecl());
            return recordDecl != nullptr && collectRecordFields(recordDecl).empty();
        }

        bool containsPathFragment(const std::string &value, const std::string &fragment)
        {
            std::string normalizedValue = value;
            std::string normalizedFragment = fragment;
            std::replace(normalizedValue.begin(), normalizedValue.end(), '\\', '/');
            std::replace(normalizedFragment.begin(), normalizedFragment.end(), '\\', '/');
            return normalizedValue.find(normalizedFragment) != std::string::npos;
        }

        std::string trimCopy(const std::string &input)
        {
            const size_t first = input.find_first_not_of(" \t\r\n");
            if (first == std::string::npos)
            {
                return {};
            }
            return input.substr(first, input.find_last_not_of(" \t\r\n") - first + 1u);
        }

        std::vector<std::string> getAnnotationStrings(const clang::Decl *decl)
        {
            std::vector<std::string> result;
            if (decl == nullptr || !decl->hasAttrs())
            {
                return result;
            }
            for (const clang::Attr *attr : decl->getAttrs())
            {
                if (const auto *annotateAttr = llvm::dyn_cast<clang::AnnotateAttr>(attr))
                {
                    result.push_back(annotateAttr->getAnnotation().str());
                }
            }
            return result;
        }

        bool isExactIndexedAttribute(std::string_view rawAttribute, std::string_view attributeName)
        {
            if (!rawAttribute.starts_with(attributeName) || rawAttribute.size() == attributeName.size())
            {
                return false;
            }
            return std::all_of(rawAttribute.begin() + static_cast<std::ptrdiff_t>(attributeName.size()),
                               rawAttribute.end(),
                               [](char ch) { return std::isdigit(static_cast<unsigned char>(ch)) != 0; });
        }

        int getIndexedAttributeNumber(std::string_view rawAttribute, std::string_view attributeName)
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

        std::string stripElaboratedPrefix(std::string name)
        {
            for (const char *prefix : {"struct ", "class "})
            {
                const size_t len = std::strlen(prefix);
                if (name.rfind(prefix, 0) == 0)
                {
                    return name.substr(len);
                }
            }
            return name;
        }

        std::string typeSpelling(const clang::QualType &type)
        {
            clang::LangOptions langOptions;
            clang::PrintingPolicy policy(langOptions);
            policy.SuppressTagKeyword = true;
            policy.SuppressScope = false;
            policy.FullyQualifiedName = false;
            return stripElaboratedPrefix(type.getUnqualifiedType().getAsString(policy));
        }

        std::string qualifiedName(const clang::NamedDecl *decl)
        {
            return decl != nullptr ? decl->getQualifiedNameAsString() : std::string{};
        }

        std::string normalizeStdName(std::string name)
        {
            const std::string libcxxPrefix = "std::__1::";
            return name.starts_with(libcxxPrefix) ? "std::" + name.substr(libcxxPrefix.size()) : name;
        }

        bool parseVectorAlias(const std::string &name, std::string &elementType, uint32_t &width)
        {
            const std::string localName = name.starts_with("UGL::") ? name.substr(5u) : name;
            if (localName.size() < 4u || localName.back() < '2' || localName.back() > '4')
            {
                return false;
            }
            const std::string scalarName = localName.substr(0, localName.size() - 1u);
            const ScalarKind kind = scalarKindFromTypeName(scalarName);
            if (kind == ScalarKind::None || scalarName != scalarTypeName(kind))
            {
                return false;
            }
            elementType = scalarIRTypeName(kind);
            width = static_cast<uint32_t>(localName.back() - '0');
            return true;
        }

        bool parseMatrixAlias(const std::string &name, ParsedMatrixAlias &result)
        {
            const std::string localName = name.starts_with("UGL::") ? name.substr(5u) : name;
            const size_t sep = localName.rfind('x');
            if (sep == std::string::npos || sep < 2u || sep + 2u != localName.size())
            {
                return false;
            }
            const char rowChar = localName[sep - 1u];
            const char colChar = localName[sep + 1u];
            if (colChar < '2' || colChar > '4' || rowChar < '2' || rowChar > '4')
            {
                return false;
            }
            const std::string scalarName = localName.substr(0, sep - 1u);
            if (scalarName == "float")
            {
                result.scalarKind = ScalarKind::Float;
                result.elementType = "f32";
            }
            else if (scalarName == "half")
            {
                result.scalarKind = ScalarKind::Half;
                result.elementType = "f16";
            }
            else
            {
                return false;
            }
            result.columns = static_cast<uint32_t>(colChar - '0');
            result.rows = static_cast<uint32_t>(rowChar - '0');
            result.canonicalName = scalarName + std::to_string(result.columns) + "x" + std::to_string(result.rows);
            return true;
        }

        bool parseMatrixTemplateSpelling(const std::string &name, ParsedMatrixAlias &result)
        {
            const std::string localName = name.starts_with("UGL::") ? name.substr(5u) : name;
            if (!localName.starts_with("Matrix<") || localName.back() != '>')
            {
                return false;
            }
            const std::vector<std::string> arguments = splitTemplateArgumentList(localName.substr(7u, localName.size() - 8u));
            if (arguments.size() != 3u)
            {
                return false;
            }
            const ScalarKind scalarKind = scalarKindFromUGLTemplateScalarSpelling(arguments[0]);
            const std::string rowsText = trimCopy(arguments[1]);
            const std::string colsText = trimCopy(arguments[2]);
            if (scalarKind == ScalarKind::None || rowsText.size() != 1u || colsText.size() != 1u ||
                rowsText[0] < '1' || rowsText[0] > '4' || colsText[0] < '1' || colsText[0] > '4')
            {
                return false;
            }
            result.scalarKind = scalarKind;
            result.elementType = scalarIRTypeName(scalarKind);
            result.rows = static_cast<uint32_t>(rowsText[0] - '0');
            result.columns = static_cast<uint32_t>(colsText[0] - '0');
            result.canonicalName = scalarTypeName(scalarKind) + std::to_string(result.columns) + "x" + std::to_string(result.rows);
            return true;
        }

        bool isWorkgroupWrapperTypeName(const Module &module, const std::string &typeName)
        {
            if (const Type *type = findTypeByName(module, typeName))
            {
                return type->kind == TypeKind::Workgroup;
            }
            return typeName.find("GroupShared<") != std::string::npos;
        }

        uint32_t bitWidthForScalarKind(ScalarKind kind)
        {
            static constexpr std::array<uint32_t, 6> kBits = {0u, 1u, 32u, 32u, 32u, 16u};
            const size_t idx = static_cast<size_t>(kind);
            return idx < kBits.size() ? kBits[idx] : 0u;
        }

        std::string scalarIRTypeName(ScalarKind kind)
        {
            static constexpr std::array<const char *, 6> kNames = {"", "bool", "i32", "u32", "f32", "f16"};
            const size_t idx = static_cast<size_t>(kind);
            return idx < kNames.size() ? kNames[idx] : "";
        }

        bool describeConstructValueShape(const Module &module,
                                         const std::string &typeName,
                                         ScalarKind &scalarKind,
                                         uint32_t &componentCount)
        {
            std::string vectorElementType;
            uint32_t vectorWidth = 0;
            if (parseVectorAlias(typeName, vectorElementType, vectorWidth))
            {
                scalarKind = scalarKindFromTypeName(vectorElementType);
                componentCount = vectorWidth;
                return scalarKind != ScalarKind::None;
            }
            if (const Type *type = findTypeByName(module, typeName))
            {
                if (type->kind == TypeKind::Bool || type->kind == TypeKind::Int ||
                    type->kind == TypeKind::UInt || type->kind == TypeKind::Float ||
                    type->kind == TypeKind::Half)
                {
                    scalarKind = type->scalarKind;
                    componentCount = 1u;
                    return scalarKind != ScalarKind::None;
                }
                if (type->kind == TypeKind::Vector)
                {
                    scalarKind = type->scalarKind != ScalarKind::None ? type->scalarKind : scalarKindFromTypeName(type->elementType);
                    componentCount = type->vectorWidth;
                    return scalarKind != ScalarKind::None && componentCount > 1u;
                }
            }
            scalarKind = scalarKindFromTypeName(typeName);
            componentCount = scalarKind == ScalarKind::None ? 0u : 1u;
            return scalarKind != ScalarKind::None;
        }

        bool isVectorSwizzleName(const std::string &memberName)
        {
            if (memberName.empty() || memberName.size() > 4u)
            {
                return false;
            }
            return memberName.find_first_not_of("xyzwrgba") == std::string::npos;
        }

        Expression makeUIntLiteralExpression(uint32_t value, SourceLocation location)
        {
            return Expression{.kind = ExpressionKind::Literal, .type = "u32", .value = std::to_string(value), .sourceLocation = std::move(location)};
        }

        Expression makeResourceDeclRefExpression(const ResourceBinding &resource, std::string typeName)
        {
            return Expression{.kind = ExpressionKind::DeclRef, .type = std::move(typeName), .name = resource.name, .sourceLocation = resource.sourceLocation};
        }

        Expression makeMemberRefExpression(Expression base, std::string memberName, std::string typeName, SourceLocation location)
        {
            Expression result{.kind = ExpressionKind::MemberRef, .type = std::move(typeName), .name = std::move(memberName), .sourceLocation = std::move(location)};
            result.operands.push_back(std::move(base));
            return result;
        }

        Expression makeSubscriptExpression(Expression base, Expression index, std::string typeName, SourceLocation location)
        {
            Expression result{.kind = ExpressionKind::Subscript, .type = std::move(typeName), .sourceLocation = std::move(location)};
            result.operands.push_back(std::move(base));
            result.operands.push_back(std::move(index));
            return result;
        }

        Expression makeBinaryExpression(std::string operatorName, Expression lhs, Expression rhs, std::string typeName, SourceLocation location)
        {
            Expression result{.kind = ExpressionKind::Binary, .type = std::move(typeName), .operatorName = std::move(operatorName), .sourceLocation = std::move(location)};
            result.operands.push_back(std::move(lhs));
            result.operands.push_back(std::move(rhs));
            return result;
        }

        Expression makeConditionalExpression(Expression condition, Expression trueValue, Expression falseValue, std::string typeName, SourceLocation location)
        {
            Expression result{.kind = ExpressionKind::Conditional, .type = std::move(typeName), .sourceLocation = std::move(location)};
            result.operands.push_back(std::move(condition));
            result.operands.push_back(std::move(trueValue));
            result.operands.push_back(std::move(falseValue));
            return result;
        }

        Expression makeStoreExpression(Expression destination, Expression value, SourceLocation location)
        {
            Expression result{.kind = ExpressionKind::Store, .type = "void", .sourceLocation = std::move(location)};
            result.operands.push_back(std::move(destination));
            result.operands.push_back(std::move(value));
            return result;
        }

        Expression makeGenericCallExpression(std::string name, std::string typeName, std::vector<Expression> operands, SourceLocation location)
        {
            const IntrinsicCallKind intrinsic = classifyCallIntrinsicCallKind(name);
            return Expression{
                .kind = ExpressionKind::Call,
                .intrinsicCallKind = intrinsic,
                .type = std::move(typeName),
                .name = std::move(name),
                .operands = std::move(operands),
                .sourceLocation = std::move(location),
            };
        }

        Expression makeSafeUnsignedIndexExpression(Expression index, Expression exclusiveBound, SourceLocation location)
        {
            Expression maxBound = makeGenericCallExpression("max", "u32", {std::move(exclusiveBound), makeUIntLiteralExpression(1u, location)}, location);
            Expression lastIndex = makeBinaryExpression("-", std::move(maxBound), makeUIntLiteralExpression(1u, location), "u32", location);
            return makeGenericCallExpression("min", "u32", {std::move(index), std::move(lastIndex)}, location);
        }

        Expression makeBoolAndExpression(Expression lhs, Expression rhs, SourceLocation location)
        {
            return makeBinaryExpression("&&", std::move(lhs), std::move(rhs), "bool", std::move(location));
        }

        Statement makeExpressionStatement(Expression expression)
        {
            Statement statement{.kind = StatementKind::Expression, .sourceLocation = expression.sourceLocation};
            statement.expressions.push_back(std::move(expression));
            return statement;
        }

        Expression makeUIntExpression(Expression value, SourceLocation location)
        {
            std::string valueElementType;
            uint32_t valueVectorWidth = 1u;
            const bool valueIsScalar = !parseVectorAlias(value.type, valueElementType, valueVectorWidth) || valueVectorWidth <= 1u;
            if (value.type == "u32" || (valueIsScalar && scalarKindFromTypeName(value.type) == ScalarKind::UInt))
            {
                return value;
            }
            const ScalarKind sourceScalarKind = scalarKindFromTypeName(value.type);
            Expression result;
            result.kind = ExpressionKind::Construct;
            result.type = "u32";
            result.name = "u32";
            result.operands.push_back(std::move(value));
            result.sourceLocation = std::move(location);
            result.constructInfo = ConstructInfo{
                .kind = ConstructKind::ScalarConvert,
                .targetScalarKind = ScalarKind::UInt,
                .targetComponentCount = 1u,
                .components = {ConstructComponent{
                    .operandIndex = 0u,
                    .sourceComponentIndex = 0u,
                    .sourceScalarKind = sourceScalarKind,
                    .targetScalarKind = ScalarKind::UInt,
                    .sourceIsVector = false,
                }},
            };
            return result;
        }

        const ResourceBinding *findResourceByName(const Module &module, const std::string &name)
        {
            const auto iter = std::find_if(module.reflection.resources.begin(), module.reflection.resources.end(),
                                           [&name](const ResourceBinding &r) { return r.name == name; });
            return iter == module.reflection.resources.end() ? nullptr : &*iter;
        }

        const ResourceBinding *findResourceByRole(const Module &module,
                                                  uint32_t bindGroupIndex,
                                                  ResourceRole role,
                                                  std::optional<uint32_t> resourceIndex)
        {
            const auto iter = std::find_if(module.reflection.resources.begin(), module.reflection.resources.end(), [&](const ResourceBinding &r) {
                return r.bindGroupIndex == bindGroupIndex && r.resourceRole == role &&
                       (!resourceIndex.has_value() || r.resourceIndex == *resourceIndex);
            });
            return iter == module.reflection.resources.end() ? nullptr : &*iter;
        }

        const ResourceBinding *findResourceByOwnerAndRole(const Module &module,
                                                          const std::string &ownerParamPath,
                                                          ResourceRole role,
                                                          std::optional<uint32_t> resourceIndex)
        {
            const auto iter = std::find_if(module.reflection.resources.begin(), module.reflection.resources.end(), [&](const ResourceBinding &r) {
                return isArgumentBackedResource(r) && r.ownerParamPath == ownerParamPath && r.resourceRole == role &&
                       (!resourceIndex.has_value() || r.resourceIndex == *resourceIndex);
            });
            return iter == module.reflection.resources.end() ? nullptr : &*iter;
        }

        const ResourceBinding *findSiblingRenderSetResource(const Module &module,
                                                            const ResourceBinding &anchor,
                                                            ResourceRole role,
                                                            std::optional<uint32_t> resourceIndex)
        {
            if (isArgumentBackedResource(anchor) && !anchor.ownerParamPath.empty())
            {
                return findResourceByOwnerAndRole(module, anchor.ownerParamPath, role, resourceIndex);
            }
            return findResourceByRole(module, anchor.bindGroupIndex, role, resourceIndex);
        }

        std::optional<std::string> findSelectedOwnerPath(const Module &module, const Expression &expression)
        {
            if (expression.operands.empty() || expression.operands.front().type != "resource_selector")
            {
                return std::nullopt;
            }
            const std::string &selectorName = expression.operands.front().name;
            if (const ResourceBinding *resource = findResourceByName(module, selectorName))
            {
                if (isArgumentBackedResource(*resource) && !resource->ownerParamPath.empty())
                {
                    return resource->ownerParamPath;
                }
            }
            for (const ResourceBinding &resource : module.reflection.resources)
            {
                if (isArgumentBackedResource(resource) && !resource.ownerParamPath.empty() &&
                    (selectorName == resource.ownerParamPath || selectorName.starts_with(resource.ownerParamPath + ".")))
                {
                    return resource.ownerParamPath;
                }
            }
            return std::nullopt;
        }

        size_t erasedResourcePayloadOffset(const Expression &expression)
        {
            return !expression.operands.empty() && expression.operands.front().type == "resource_selector" ? 1u : 0u;
        }

        const ResourceBinding *findSelectedResource(const Module &module, const Expression &expression)
        {
            if (expression.operands.empty() || expression.operands.front().type != "resource_selector")
            {
                return nullptr;
            }
            return findResourceByName(module, expression.operands.front().name);
        }

        std::optional<uint32_t> findSelectedBindGroupIndex(const Module &module, const Expression &expression)
        {
            if (expression.operands.empty() || expression.operands.front().type != "resource_selector")
            {
                return std::nullopt;
            }
            const std::string &selectorName = expression.operands.front().name;
            if (const ResourceBinding *resource = findResourceByName(module, selectorName))
            {
                return resource->bindGroupIndex;
            }
            const size_t dot = selectorName.find('.');
            const std::string bgName = dot == std::string::npos ? selectorName : selectorName.substr(0, dot);
            for (const ResourceBinding &resource : module.reflection.resources)
            {
                if (resource.name == bgName || resource.name.starts_with(bgName + "."))
                {
                    return resource.bindGroupIndex;
                }
            }
            return std::nullopt;
        }

        std::string extractTemplateArgumentSpelling(const std::string &typeName, unsigned argumentIndex)
        {
            const size_t left = typeName.find('<');
            const size_t right = typeName.rfind('>');
            if (left == std::string::npos || right == std::string::npos || right <= left)
            {
                return {};
            }
            const std::vector<std::string> args = splitTemplateArgumentList(typeName.substr(left + 1u, right - left - 1u));
            return argumentIndex < args.size() ? args[argumentIndex] : std::string{};
        }

        std::unordered_map<std::string, clang::QualType> collectClassTypeTemplateArguments(const clang::CXXRecordDecl *recordDecl)
        {
            std::unordered_map<std::string, clang::QualType> result;
            const auto *specDecl = llvm::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>(recordDefinition(recordDecl));
            if (specDecl == nullptr || specDecl->getSpecializedTemplate() == nullptr)
            {
                return result;
            }
            const clang::TemplateParameterList *params = specDecl->getSpecializedTemplate()->getTemplateParameters();
            const clang::TemplateArgumentList &args = specDecl->getTemplateArgs();
            const unsigned count = std::min(params->size(), args.size());
            for (unsigned i = 0; i < count; ++i)
            {
                const auto *typeParm = llvm::dyn_cast_or_null<clang::TemplateTypeParmDecl>(params->getParam(i));
                if (typeParm != nullptr && args[i].getKind() == clang::TemplateArgument::Type)
                {
                    result[typeParm->getNameAsString()] = args[i].getAsType();
                }
            }
            return result;
        }

        clang::QualType resolveDependentTypeAliasSpelling(const std::unordered_map<std::string, clang::QualType> &typeArguments,
                                                         std::string typeName)
        {
            typeName = trimCopy(typeName);
            if (typeName.starts_with("typename "))
            {
                typeName = trimCopy(typeName.substr(9u));
            }
            if (const auto directIter = typeArguments.find(typeName); directIter != typeArguments.end())
            {
                return directIter->second;
            }
            const size_t sep = typeName.find("::");
            if (sep == std::string::npos)
            {
                return {};
            }
            const auto ownerIter = typeArguments.find(typeName.substr(0, sep));
            if (ownerIter == typeArguments.end())
            {
                return {};
            }
            return findNestedTypeAlias(recordDefinition(ownerIter->second.getNonReferenceType()->getAsCXXRecordDecl()),
                                       typeName.substr(sep + 2u));
        }

        clang::QualType resolveClassTypeTemplateArgument(const std::unordered_map<std::string, clang::QualType> &typeArguments,
                                                        const clang::QualType &type)
        {
            const clang::Type *typePtr = type.getNonReferenceType().getUnqualifiedType().getTypePtrOrNull();
            if (const auto *templateType = llvm::dyn_cast_or_null<clang::TemplateTypeParmType>(typePtr))
            {
                if (const auto iter = typeArguments.find(templateType->getDecl()->getNameAsString()); iter != typeArguments.end())
                {
                    return iter->second;
                }
            }
            if (const auto *substType = llvm::dyn_cast_or_null<clang::SubstTemplateTypeParmType>(typePtr))
            {
                return substType->getReplacementType();
            }
            if (const auto *depNameType = llvm::dyn_cast_or_null<clang::DependentNameType>(typePtr))
            {
                clang::QualType qualifierType;
                if (const clang::NestedNameSpecifier *qual = depNameType->getQualifier())
                {
                    if (qual->getKind() == clang::NestedNameSpecifier::Identifier && qual->getPrefix() == nullptr)
                    {
                        if (const auto iter = typeArguments.find(qual->getAsIdentifier()->getName().str()); iter != typeArguments.end())
                        {
                            qualifierType = iter->second;
                        }
                    }
                    else if (qual->getKind() == clang::NestedNameSpecifier::TypeSpec ||
                             qual->getKind() == clang::NestedNameSpecifier::TypeSpecWithTemplate)
                    {
                        qualifierType = clang::QualType(qual->getAsType(), 0);
                    }
                }
                if (!qualifierType.isNull() && depNameType->getIdentifier() != nullptr)
                {
                    qualifierType = resolveClassTypeTemplateArgument(typeArguments, qualifierType);
                    const clang::QualType resolved = findNestedTypeAlias(
                        recordDefinition(qualifierType.getNonReferenceType()->getAsCXXRecordDecl()),
                        depNameType->getIdentifier()->getName().str());
                    if (!resolved.isNull())
                    {
                        return resolved;
                    }
                }
            }
            const std::string spelled = typeSpelling(type);
            if (const auto iter = typeArguments.find(spelled); iter != typeArguments.end())
            {
                return iter->second;
            }
            const clang::QualType nestedAlias = resolveDependentTypeAliasSpelling(typeArguments, spelled);
            return nestedAlias.isNull() ? type : nestedAlias;
        }

        std::string extractTextureFormatToken(const std::string &spelledType)
        {
            const std::string marker = "TextureFormat::";
            const size_t offset = spelledType.find(marker);
            if (offset == std::string::npos)
            {
                return {};
            }
            const size_t begin = offset + marker.size();
            size_t end = begin;
            while (end < spelledType.size() && (std::isalnum(static_cast<unsigned char>(spelledType[end])) || spelledType[end] == '_'))
            {
                ++end;
            }
            return spelledType.substr(begin, end - begin);
        }

        std::optional<EncodedUGLVectorSpecialization> parseEncodedUGLVectorSpecialization(const std::string &canonicalName)
        {
            const std::string localName = canonicalName.starts_with("UGL::") ? canonicalName.substr(5u) : canonicalName;
            constexpr std::string_view kPrefix = "Vector__T";
            const size_t widthMarker = localName.rfind("_I");
            if (!localName.starts_with(kPrefix) || widthMarker == std::string::npos || widthMarker + 3u != localName.size())
            {
                return std::nullopt;
            }
            const char widthCh = localName[widthMarker + 2u];
            if (widthCh < '2' || widthCh > '4')
            {
                return std::nullopt;
            }
            const ScalarKind kind = scalarKindFromEncodedUGLTemplateToken(localName.substr(kPrefix.size(), widthMarker - kPrefix.size()));
            if (kind == ScalarKind::None)
            {
                return std::nullopt;
            }
            return EncodedUGLVectorSpecialization{.scalarKind = kind, .width = static_cast<uint32_t>(widthCh - '0')};
        }

        std::optional<EncodedUGLMatrixSpecialization> parseEncodedUGLMatrixSpecialization(const std::string &canonicalName)
        {
            const std::string localName = canonicalName.starts_with("UGL::") ? canonicalName.substr(5u) : canonicalName;
            constexpr std::string_view kPrefix = "Matrix__T";
            const size_t colMarker = localName.rfind("_I");
            if (!localName.starts_with(kPrefix) || colMarker == std::string::npos || colMarker + 3u != localName.size())
            {
                return std::nullopt;
            }
            const size_t rowMarker = localName.rfind("_I", colMarker - 1u);
            if (rowMarker == std::string::npos || rowMarker <= kPrefix.size() || rowMarker + 3u != colMarker)
            {
                return std::nullopt;
            }
            const char rowCh = localName[rowMarker + 2u];
            const char colCh = localName[colMarker + 2u];
            if (rowCh < '2' || rowCh > '4' || colCh < '2' || colCh > '4')
            {
                return std::nullopt;
            }
            const ScalarKind kind = scalarKindFromEncodedUGLTemplateToken(localName.substr(kPrefix.size(), rowMarker - kPrefix.size()));
            if (kind == ScalarKind::None)
            {
                return std::nullopt;
            }
            return EncodedUGLMatrixSpecialization{
                .scalarKind = kind,
                .rows = static_cast<uint32_t>(rowCh - '0'),
                .columns = static_cast<uint32_t>(colCh - '0'),
            };
        }

        bool isBindGroupHandleName(const std::string &canonicalName)
        {
            return canonicalName == UGLC::CodeGen::mUGLBindGroupName;
        }

        bool isRenderSetHandleName(const std::string &canonicalName)
        {
            return canonicalName == UGLC::CodeGen::mUGLRenderSetName;
        }

        bool isRenderSetViewHandleName(const std::string &canonicalName)
        {
            return canonicalName == UGLC::CodeGen::mUGLRenderSetViewName;
        }

        bool isSamplerResourceName(const std::string &canonicalName)
        {
            return canonicalName == UGLC::CodeGen::mUGLShaderSamplerName;
        }

        bool isGroupSharedName(const std::string &canonicalName)
        {
            return canonicalName == "UGL::GroupShared";
        }

        bool isSupportedBufferResourceName(const std::string &canonicalName)
        {
            return canonicalName == UGLC::CodeGen::mUGLShaderUniformBufferName ||
                   canonicalName == UGLC::CodeGen::mUGLShaderStructuredBufferName ||
                   canonicalName == UGLC::CodeGen::mUGLShaderRWStructuredBufferName;
        }

        bool isSampledTextureResourceName(const std::string &canonicalName)
        {
            return canonicalName == UGLC::CodeGen::mUGLShaderTexture2DName ||
                   canonicalName == UGLC::CodeGen::mUGLShaderTexture2DArrayName ||
                   canonicalName == UGLC::CodeGen::mUGLShaderTexture3DName;
        }

        bool isStorageTextureResourceName(const std::string &canonicalName)
        {
            return canonicalName == UGLC::CodeGen::mUGLShaderRWTexture2DName ||
                   canonicalName == UGLC::CodeGen::mUGLShaderRWTexture2DArrayName ||
                   canonicalName == UGLC::CodeGen::mUGLShaderRWTexture3DName;
        }

        bool isTextureAccessPackerName(const std::string &canonicalName)
        {
            for (const char *token : {"Texture2DAccessPacker", "Texture2DArrayAccessPacker", "Texture3DAccessPacker",
                                      "RWTexture2DAccessPacker", "RWTexture2DArrayAccessPacker", "RWTexture3DAccessPacker"})
            {
                if (canonicalName.find(token) != std::string::npos)
                {
                    return true;
                }
            }
            return false;
        }

        bool isUniformBufferDataPackerName(const std::string &canonicalName)
        {
            return canonicalName.find("UniformBufferDataPacker") != std::string::npos;
        }

        bool isBufferComponentDataPackName(const std::string &canonicalName)
        {
            return canonicalName.find("BufferComponentDataPack") != std::string::npos;
        }

        bool isTextureComponentDataPackName(const std::string &canonicalName)
        {
            return canonicalName.find("TextureComponentDataPack") != std::string::npos;
        }

        bool isDrawDataPackName(const std::string &canonicalName)
        {
            return canonicalName.find("RenderSetDataPack") != std::string::npos ||
                   canonicalName.find("RenderSetViewDataPack") != std::string::npos;
        }

        ErasedResourceCallKind classifyErasedBufferComponentCall(std::string_view methodName)
        {
            using K = UGLC::CodeGen::RenderSetBufferComponentCallKind;
            static constexpr std::array<std::pair<K, ErasedResourceCallKind>, 3> kMap = {{
                {K::GetRaw, ErasedResourceCallKind::BufferGetRaw},
                {K::CheckValid, ErasedResourceCallKind::BufferCheckValid},
                {K::Get, ErasedResourceCallKind::BufferGet},
            }};
            return lookupMapped(UGLC::CodeGen::classifyRenderSetBufferComponentCall(methodName), kMap, ErasedResourceCallKind::None);
        }

        ErasedResourceCallKind classifyErasedTextureComponentCall(std::string_view methodName)
        {
            return UGLC::CodeGen::classifyRenderSetTextureComponentCall(methodName) == UGLC::CodeGen::RenderSetTextureComponentCallKind::Get
                       ? ErasedResourceCallKind::TextureSelect
                       : ErasedResourceCallKind::None;
        }

        ErasedResourceCallKind classifyErasedDrawDataCall(std::string_view methodName)
        {
            using K = UGLC::CodeGen::RenderSetDataPackCallKind;
            static constexpr std::array<std::pair<K, ErasedResourceCallKind>, 9> kMap = {{
                {K::GetRenderEntityInfo, ErasedResourceCallKind::DrawInfoStoreFields},
                {K::GetRenderEntityCMDParams, ErasedResourceCallKind::DrawCommandParamsStoreFields},
                {K::GetRenderEntityIndexCount, ErasedResourceCallKind::DrawInfoIndexCount},
                {K::GetRenderEntityInstanceCount, ErasedResourceCallKind::DrawInfoInstanceCount},
                {K::GetRenderEntityFirstIndex, ErasedResourceCallKind::DrawInfoFirstIndex},
                {K::GetRenderEntityVertexOffset, ErasedResourceCallKind::DrawInfoVertexOffset},
                {K::GetRenderEntityGlobalInstanceBase, ErasedResourceCallKind::DrawInfoGlobalInstanceBase},
                {K::GetRenderEntityVersion, ErasedResourceCallKind::DrawInfoVersion},
                {K::CheckValid, ErasedResourceCallKind::DrawInfoCheckValid},
            }};
            return lookupMapped(UGLC::CodeGen::classifyRenderSetDataPackCall(methodName), kMap, ErasedResourceCallKind::None);
        }

        bool isErasedDrawDataStoreCall(ErasedResourceCallKind callKind)
        {
            return callKind == ErasedResourceCallKind::DrawInfoStoreFields ||
                   callKind == ErasedResourceCallKind::DrawCommandParamsStoreFields;
        }

        bool isFramebufferAttachmentName(const std::string &canonicalName)
        {
            return canonicalName == UGLC::CodeGen::mUGLColorAttachmentName ||
                   canonicalName == UGLC::CodeGen::mUGLDepthAttachmentName ||
                   canonicalName == UGLC::CodeGen::mUGLPixelLocalColorAttachmentName ||
                   canonicalName == UGLC::CodeGen::mUGLPixelLocalDepthAttachmentName;
        }

        TypeRole typeRoleFromSourceTypeName(const std::string &canonicalName, const std::string &spelledType, const std::string &recordSymbolName)
        {
            const std::string &name = recordSymbolName.empty() ? spelledType : recordSymbolName;
            if (canonicalName == "UGL::detail::Swizzle" ||
                name.find("::detail::Swizzle__") != std::string::npos ||
                spelledType.find("UGL::detail::Swizzle<") != std::string::npos)
            {
                return TypeRole::SwizzleProxy;
            }
            if (canonicalName == "UGL::Color" || canonicalName == "UGL::LoadOp" || canonicalName == "UGL::StoreOp" ||
                canonicalName.starts_with("UGL::TextureFormat::") || spelledType.starts_with("UGL::TextureFormat::") ||
                name.find("::(anonymous union") != std::string::npos || name.find(" *") != std::string::npos)
            {
                return TypeRole::ImplementationOnly;
            }
            for (const char *prefix : {"ColorAttachment__", "DepthStencilAttachment__", "PixelLocalColorAttachment__",
                                       "PixelLocalDepthAttachment__", "UGL::ColorAttachment__", "UGL::DepthStencilAttachment__",
                                       "UGL::PixelLocalColorAttachment__", "UGL::PixelLocalDepthAttachment__",
                                       "BufferComponent__", "TextureComponent__", "UGL__BufferComponent__", "UGL__TextureComponent__"})
            {
                if (name.starts_with(prefix))
                {
                    return TypeRole::ImplementationOnly;
                }
            }
            return TypeRole::Value;
        }

        std::string framebufferAttachmentNameFromDependentSpelling(const std::string &typeName)
        {
            const std::string local = typeName.starts_with("UGL::") ? typeName.substr(5u) : typeName;
            if (local.starts_with("ColorAttachment<"))
            {
                return std::string(UGLC::CodeGen::mUGLColorAttachmentName);
            }
            if (local.starts_with("DepthStencilAttachment<"))
            {
                return std::string(UGLC::CodeGen::mUGLDepthAttachmentName);
            }
            if (local.starts_with("PixelLocalColorAttachment<"))
            {
                return std::string(UGLC::CodeGen::mUGLPixelLocalColorAttachmentName);
            }
            if (local.starts_with("PixelLocalDepthAttachment<"))
            {
                return std::string(UGLC::CodeGen::mUGLPixelLocalDepthAttachmentName);
            }
            return {};
        }

        TextureDimension textureDimensionForResourceName(const std::string &canonicalName)
        {
            if (canonicalName == UGLC::CodeGen::mUGLShaderTexture2DArrayName || canonicalName == UGLC::CodeGen::mUGLShaderRWTexture2DArrayName)
            {
                return TextureDimension::Texture2DArray;
            }
            if (canonicalName == UGLC::CodeGen::mUGLShaderTexture3DName || canonicalName == UGLC::CodeGen::mUGLShaderRWTexture3DName)
            {
                return TextureDimension::Texture3D;
            }
            return TextureDimension::Texture2D;
        }

        bool isIgnoredLocation(const clang::SourceManager &sourceManager, clang::SourceLocation location)
        {
            location = UGLC::CodeGen::normalizeDiagnosticLocation(sourceManager, location);
            if (location.isInvalid() || sourceManager.isInSystemHeader(location) || sourceManager.isInExternCSystemHeader(location))
            {
                return true;
            }
            const clang::PresumedLoc presumedLoc = sourceManager.getPresumedLoc(location);
            if (presumedLoc.isInvalid())
            {
                return true;
            }
            const std::string filePath = presumedLoc.getFilename();
            return containsPathFragment(filePath, "/UGLHeaders/");
        }

        clang::QualType getTemplateTypeArgument(const clang::QualType &type, unsigned index)
        {
            const clang::ClassTemplateSpecializationDecl *spec = asClassTemplateSpec(type, true);
            if (spec == nullptr || spec->getTemplateArgs().size() <= index ||
                spec->getTemplateArgs()[index].getKind() != clang::TemplateArgument::Type)
            {
                return {};
            }
            return spec->getTemplateArgs()[index].getAsType();
        }

        std::optional<uint32_t> getTemplateUnsignedIntegerArgument(const clang::QualType &type, unsigned index)
        {
            const clang::ClassTemplateSpecializationDecl *spec = asClassTemplateSpec(type, false);
            if (spec == nullptr || spec->getTemplateArgs().size() <= index ||
                spec->getTemplateArgs()[index].getKind() != clang::TemplateArgument::Integral)
            {
                return std::nullopt;
            }
            const llvm::APSInt value = spec->getTemplateArgs()[index].getAsIntegral();
            return value.isNegative() ? std::nullopt : std::optional<uint32_t>(static_cast<uint32_t>(value.getZExtValue()));
        }

        std::string canonicalRecordName(const clang::QualType &type)
        {
            clang::QualType recordType = type.getNonReferenceType();
            if (recordType->isPointerType())
            {
                recordType = recordType->getPointeeType().getNonReferenceType();
            }
            const clang::CXXRecordDecl *recordDecl = recordDefinition(recordType->getAsCXXRecordDecl());
            return recordDecl != nullptr ? normalizeStdName(qualifiedName(recordDecl)) : std::string{};
        }

        bool isUserAuthoredDecl(const clang::SourceManager &sourceManager, const clang::Decl *decl)
        {
            return decl != nullptr && !decl->isImplicit() && !isIgnoredLocation(sourceManager, decl->getLocation());
        }

        bool isUserAuthoredRecordDecl(const clang::SourceManager &sourceManager, const clang::CXXRecordDecl *recordDecl)
        {
            if (isUserAuthoredDecl(sourceManager, recordDecl))
            {
                return true;
            }
            const auto *spec = llvm::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>(recordDecl);
            return spec != nullptr && spec->getSpecializedTemplate() != nullptr &&
                   isUserAuthoredDecl(sourceManager, spec->getSpecializedTemplate()->getTemplatedDecl());
        }

        bool isUserAuthoredFunction(const clang::SourceManager &sourceManager, const clang::FunctionDecl *functionDecl)
        {
            return functionDecl != nullptr && isUserAuthoredDecl(sourceManager, functionDecl);
        }

        bool isDerivedFromUGLBase(const clang::SourceManager &sourceManager, const clang::CXXRecordDecl *decl, std::string_view baseName)
        {
            const clang::CXXRecordDecl *definition = decl == nullptr ? nullptr : decl->getDefinition();
            if (definition == nullptr)
            {
                return false;
            }
            for (const clang::CXXBaseSpecifier &base : definition->bases())
            {
                const clang::CXXRecordDecl *baseDecl = base.getType()->getAsCXXRecordDecl();
                if (baseDecl != nullptr &&
                    (qualifiedName(baseDecl) == baseName || isDerivedFromUGLBase(sourceManager, baseDecl, baseName)))
                {
                    return true;
                }
            }
            return false;
        }
    } // namespace TypeSpelling
} // namespace UGLC::CodeGen::UGLIR
