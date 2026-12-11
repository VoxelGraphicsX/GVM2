#include <gtest/gtest.h>

#include <PixelLocalPassAccess.hpp>
#include <stdexcept>

namespace
{
    GVM::RHI::PixelLocalPassAttachmentAccess makeColorAccess(uint64_t readMask, uint64_t writeMask)
    {
        GVM::RHI::PixelLocalPassAttachmentAccess access = {};
        access.colorReadMask = readMask;
        access.colorWriteMask = writeMask;
        return access;
    }
} // namespace

TEST(PixelLocalPassAccessBuilderTests, AllowsReadAfterExplicitNextPass)
{
    GVM::RHI::Private::PixelLocalPassAccessBuilder builder;

    builder.appendTask(makeColorAccess(0u, 1u));
    builder.nextPass();
    builder.appendTask(makeColorAccess(1u, 0u));

    const eastl::vector<GVM::RHI::PixelLocalPassAttachmentAccess> passes = builder.finish();
    ASSERT_EQ(passes.size(), 2u);
    EXPECT_EQ(passes[0].colorReadMask, 0u);
    EXPECT_EQ(passes[0].colorWriteMask, 1u);
    EXPECT_EQ(passes[1].colorReadMask, 1u);
    EXPECT_EQ(passes[1].colorWriteMask, 0u);
}

TEST(PixelLocalPassAccessBuilderTests, ReturnsOneEmptyPassWithoutDrawTasks)
{
    GVM::RHI::Private::PixelLocalPassAccessBuilder builder;

    const eastl::vector<GVM::RHI::PixelLocalPassAttachmentAccess> passes = builder.finish();
    ASSERT_EQ(passes.size(), 1u);
    EXPECT_EQ(passes[0].colorReadMask, 0u);
    EXPECT_EQ(passes[0].colorWriteMask, 0u);
    EXPECT_FALSE(passes[0].depthWrite);
}

TEST(PixelLocalPassAccessBuilderTests, PreservesTrailingEmptyPassAfterExplicitBoundary)
{
    GVM::RHI::Private::PixelLocalPassAccessBuilder builder;

    builder.appendTask(makeColorAccess(0u, 1u));
    builder.nextPass();

    const eastl::vector<GVM::RHI::PixelLocalPassAttachmentAccess> passes = builder.finish();
    ASSERT_EQ(passes.size(), 2u);
    EXPECT_EQ(passes[0].colorReadMask, 0u);
    EXPECT_EQ(passes[0].colorWriteMask, 1u);
    EXPECT_EQ(passes[1].colorReadMask, 0u);
    EXPECT_EQ(passes[1].colorWriteMask, 0u);
    EXPECT_FALSE(passes[1].depthWrite);
}

TEST(PixelLocalPassAccessBuilderTests, PreservesEmptyPassBetweenExplicitBoundaries)
{
    GVM::RHI::Private::PixelLocalPassAccessBuilder builder;

    builder.appendTask(makeColorAccess(0u, 1u));
    builder.nextPass();
    builder.nextPass();
    builder.appendTask(makeColorAccess(2u, 0u));

    const eastl::vector<GVM::RHI::PixelLocalPassAttachmentAccess> passes = builder.finish();
    ASSERT_EQ(passes.size(), 3u);
    EXPECT_EQ(passes[0].colorWriteMask, 1u);
    EXPECT_EQ(passes[1].colorReadMask, 0u);
    EXPECT_EQ(passes[1].colorWriteMask, 0u);
    EXPECT_FALSE(passes[1].depthWrite);
    EXPECT_EQ(passes[2].colorReadMask, 2u);
}

TEST(PixelLocalPassAccessNormalizationTests, KeepsOrdinaryCompatibilityAccessWhenPixelLocalIsDisabled)
{
    const eastl::vector<GVM::RHI::PixelLocalPassAttachmentAccess> emptyAccesses;

    const eastl::vector<GVM::RHI::PixelLocalPassAttachmentAccess> normalized =
        GVM::RHI::Private::normalizePixelLocalPassAttachmentAccesses(
            3u,
            true,
            false,
            1u,
            emptyAccesses);

    ASSERT_EQ(normalized.size(), 1u);
    EXPECT_EQ(normalized[0].colorReadMask, 0u);
    EXPECT_EQ(normalized[0].colorWriteMask, 0b111u);
    EXPECT_TRUE(normalized[0].depthWrite);
    EXPECT_TRUE(normalized[0].depthRead);
}

TEST(PixelLocalPassAccessBuilderTests, DerivesDepthReadForReadOnlyDepthTestPipeline)
{
    GVM::RHI::RenderPipelineDescriptor desc = {};
    desc.depthStencil.format = GVM::RHI::TextureFormat::Depth32Float;
    desc.depthStencil.depthTestEnabled = true;
    desc.depthStencil.depthWriteEnabled = false;

    const auto access = GVM::RHI::Private::derivePixelLocalAttachmentWriteAccessFromRenderPipelineDescriptor(desc);
    EXPECT_FALSE(access.depthWrite);
    EXPECT_TRUE(access.depthRead);
}
