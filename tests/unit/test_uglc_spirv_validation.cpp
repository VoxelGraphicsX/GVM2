#include <gtest/gtest.h>
#include <CodeGen/SPIRVEmitter/SPIRVValidation.hpp>
#include <CodeGen/UGLIR/UGLIRTypeUtils.hpp>
#include <spirv-tools/libspirv.hpp>

using namespace UGLC::CodeGen::SPIRVEmitter;

namespace
{
    /** Assembles an independent minimal compute module for validator and optimizer boundary tests. */
    std::vector<uint32_t> assembleValidComputeModule()
    {
        spvtools::SpirvTools assembler(SPV_ENV_VULKAN_1_2);
        std::vector<uint32_t> words;
        const char *assembly = R"(
OpCapability Shader
OpMemoryModel Logical GLSL450
OpEntryPoint GLCompute %main "main"
OpExecutionMode %main LocalSize 1 1 1
%void = OpTypeVoid
%function = OpTypeFunction %void
%main = OpFunction %void None %function
%entry = OpLabel
OpReturn
OpFunctionEnd
)";
        if (!assembler.Assemble(assembly, &words)) { return {}; }
        return words;
    }

    TEST(UGLCSPIRVValidation, ValidatesActualOptimizedWords)
    {
        const auto words = assembleValidComputeModule();
        ASSERT_FALSE(words.empty());
        ASSERT_TRUE(validateAndDisassembleSPIRVWords(words).valid);
        const auto optimized = optimizeSPIRVWordsForRuntime(words);
        ASSERT_TRUE(optimized.optimized) << optimized.diagnostics;
        const auto finalValidation = validateAndDisassembleSPIRVWords(optimized.words);
        EXPECT_TRUE(finalValidation.valid) << finalValidation.diagnostics;
        EXPECT_FALSE(finalValidation.disassembly.empty());
    }

    TEST(UGLCSPIRVValidation, RejectsCorruptionAfterSuccessfulOptimization)
    {
        auto optimized = optimizeSPIRVWordsForRuntime(assembleValidComputeModule());
        ASSERT_TRUE(optimized.optimized);
        ASSERT_FALSE(optimized.words.empty());
        optimized.words.back() = 0u;
        const auto finalValidation = validateAndDisassembleSPIRVWords(optimized.words);
        EXPECT_FALSE(finalValidation.valid);
        EXPECT_FALSE(finalValidation.diagnostics.empty());
    }

    TEST(UGLCSPIRVValidation, RejectsInvalidOptimizerInputAndDisassembly)
    {
        const std::vector<uint32_t> invalid = {0x07230203u, 0x00010300u, 0u, 1u, 0u, 0u};
        EXPECT_FALSE(optimizeSPIRVWordsForRuntime(invalid).optimized);
        EXPECT_FALSE(validateAndDisassembleSPIRVWords(invalid).valid);
        EXPECT_FALSE(disassembleSPIRVWords(invalid).disassembled);
    }

    TEST(UGLIRTypeUtilsTests, ComputeStorageLayoutAlignsFloat3Half3AndNestedArrays)
    {
        using namespace UGLC::CodeGen::UGLIR;

        Module module;
        module.types.push_back(Type{.name = "f32", .kind = TypeKind::Float, .scalarKind = ScalarKind::Float, .bitWidth = 32u});
        module.types.push_back(Type{.name = "f16", .kind = TypeKind::Half, .scalarKind = ScalarKind::Half, .bitWidth = 16u});
        module.types.push_back(Type{.name = "float3", .kind = TypeKind::Vector, .scalarKind = ScalarKind::Float, .bitWidth = 32u, .elementType = "f32", .vectorWidth = 3u});
        module.types.push_back(Type{.name = "half3", .kind = TypeKind::Vector, .scalarKind = ScalarKind::Half, .bitWidth = 16u, .elementType = "f16", .vectorWidth = 3u});
        module.types.push_back(Type{.name = "float3_4", .kind = TypeKind::Array, .elementType = "float3", .arrayCount = 4u});
        module.types.push_back(Type{
            .name = "Float3ArrayStruct",
            .kind = TypeKind::Struct,
            .fields = {
                TypeField{.name = "a", .type = "float3_4", .offset = 0u},
                TypeField{.name = "b", .type = "f32", .offset = 64u},
            },
        });
        module.types.push_back(Type{
            .name = "CyclicStruct",
            .kind = TypeKind::Struct,
            .fields = {TypeField{.name = "self", .type = "CyclicStruct", .offset = 0u}},
        });

        std::unordered_map<std::string, StorageLayoutInfo> cache;
        const StorageLayoutInfo f3 = computeStorageLayout(module, "float3", &cache);
        EXPECT_EQ(f3.alignment, 16u);
        EXPECT_EQ(f3.byteSize, 12u);
        EXPECT_EQ(f3.arrayStride, 16u);

        const StorageLayoutInfo h3 = computeStorageLayout(module, "half3", &cache);
        EXPECT_EQ(h3.alignment, 8u);
        EXPECT_EQ(h3.byteSize, 6u);
        EXPECT_EQ(h3.arrayStride, 8u);

        const StorageLayoutInfo arr = computeStorageLayout(module, "float3_4", &cache);
        EXPECT_EQ(arr.alignment, 16u);
        EXPECT_EQ(arr.byteSize, 64u);
        EXPECT_EQ(arr.arrayStride, 64u);

        const StorageLayoutInfo record = computeStorageLayout(module, "Float3ArrayStruct", &cache);
        EXPECT_EQ(record.alignment, 16u);
        EXPECT_EQ(record.byteSize, 80u);
        EXPECT_EQ(record.arrayStride, 80u);

        // Second lookup hits the memoization cache cleanly, and cyclic types terminate safely.
        EXPECT_EQ(computeStorageLayout(module, "Float3ArrayStruct", &cache).arrayStride, 80u);
        const StorageLayoutInfo cyclic = computeStorageLayout(module, "CyclicStruct", &cache);
        EXPECT_EQ(cyclic.alignment, 1u);
        EXPECT_EQ(cyclic.byteSize, 0u);
    }

    TEST(UGLIRTypeUtilsTests, DecodeForStatementPreservesBodyDeclarationsOnInfiniteLoop)
    {
        using namespace UGLC::CodeGen::UGLIR;

        Statement infiniteLoop;
        infiniteLoop.kind = StatementKind::For;
        infiniteLoop.forInitCount = 0u;
        infiniteLoop.forHasCondition = false;
        infiniteLoop.forHasIncrement = false;
        infiniteLoop.children.push_back(Statement{.kind = StatementKind::VariableDeclaration, .name = "x", .type = "i32"});

        const DecodedForStatement decodedInfinite = decodeForStatement(infiniteLoop);
        EXPECT_EQ(decodedInfinite.initCount, 0u);
        EXPECT_EQ(decodedInfinite.condition, nullptr);
        EXPECT_EQ(decodedInfinite.increment, nullptr);

        Statement countedLoop;
        countedLoop.kind = StatementKind::For;
        countedLoop.forInitCount = 1u;
        countedLoop.forHasCondition = true;
        countedLoop.forHasIncrement = true;
        countedLoop.children.push_back(Statement{.kind = StatementKind::VariableDeclaration, .name = "i", .type = "u32"});
        countedLoop.expressions.push_back(Expression{.kind = ExpressionKind::Binary, .operatorName = "<"});
        countedLoop.expressions.push_back(Expression{.kind = ExpressionKind::Unary, .operatorName = "++"});

        const DecodedForStatement decodedCounted = decodeForStatement(countedLoop);
        EXPECT_EQ(decodedCounted.initCount, 1u);
        ASSERT_NE(decodedCounted.condition, nullptr);
        ASSERT_NE(decodedCounted.increment, nullptr);
        EXPECT_EQ(decodedCounted.condition->operatorName, "<");
        EXPECT_EQ(decodedCounted.increment->operatorName, "++");
    }
}
