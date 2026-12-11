#include <gtest/gtest.h>

#include <GVMRHI/GVMRHI.hpp>
#include "TextureCopyFootprint.hpp"
#include "TextureViewResolution.hpp"

#include <string>
#include <vector>

namespace
{
    /** Scopes GoogleTest death tests to threadsafe mode and restores the prior setting on exit. */
    class ThreadsafeDeathTestScope final
    {
    public:
        ThreadsafeDeathTestScope()
            : mPreviousStyle(GTEST_FLAG_GET(death_test_style))
        {
            GTEST_FLAG_SET(death_test_style, "threadsafe");
        }

        ~ThreadsafeDeathTestScope()
        {
            GTEST_FLAG_SET(death_test_style, mPreviousStyle);
        }

    private:
        std::string mPreviousStyle;
    };

    /** Minimal CPU-only buffer implementation for testing BufferRange fail-fast boundaries without GPU init. */
    class FailFastDummyBuffer final : public GVM::RHI::BufferImpl
    {
    public:
        explicit FailFastDummyBuffer(uint64_t storageSize)
            : mStorage(storageSize, 0)
        {
            mLabelName = "FailFastDummyBuffer";
        }

        uint64_t getStorageSize() const override
        {
            return mStorage.size();
        }

        void map() override {}

        void const *getConstMappedRange(uint64_t offset, uint64_t) const override
        {
            return mStorage.data() + offset;
        }

        void *getMappedRange(uint64_t offset, uint64_t) const override
        {
            return const_cast<unsigned char *>(mStorage.data() + offset);
        }

        void unmap() override {}

    private:
        std::vector<unsigned char> mStorage;
    };

    /** Builds a minimal 2D texture descriptor for CPU-side view validation death tests. */
    GVM::RHI::TextureDescriptor makeTexture2DDescriptor(GVM::RHI::TextureFormat format, uint32_t mipLevels)
    {
        GVM::RHI::TextureDescriptor texture = {};
        texture.dimension = GVM::RHI::TextureDimension::e2D;
        texture.size = {4u, 4u, 1u};
        texture.format = format;
        texture.mipLevelCount = mipLevels;
        texture.arrayLayerCount = 1u;
        return texture;
    }

    TEST(RhiFailFastDeathTest, BufferRangeRejectsNullBuffer)
    {
        const ThreadsafeDeathTestScope scope;
        EXPECT_DEATH(
            ([&]() {
                const GVM::RHI::Buffer nullBuffer;
                const GVM::RHI::BufferRange range(nullBuffer, 0, 16);
                (void)range;
            }()),
            "GVM FATAL");
    }

    TEST(RhiFailFastDeathTest, BufferRangeRejectsOutOfBoundsOffset)
    {
        const ThreadsafeDeathTestScope scope;
        EXPECT_DEATH(
            ([&]() {
                const GVM::RHI::Buffer buffer(new FailFastDummyBuffer(64));
                const GVM::RHI::BufferRange range(buffer, 65, 0);
                (void)range;
            }()),
            "GVM FATAL");
    }

    TEST(RhiFailFastDeathTest, BufferRangeRejectsOverflowingSize)
    {
        const ThreadsafeDeathTestScope scope;
        EXPECT_DEATH(
            ([&]() {
                const GVM::RHI::Buffer buffer(new FailFastDummyBuffer(64));
                const GVM::RHI::BufferRange range(buffer, 32, 33);
                (void)range;
            }()),
            "GVM FATAL");
    }

    TEST(RhiFailFastDeathTest, TextureViewResolutionRejectsStencilFormat)
    {
        const ThreadsafeDeathTestScope scope;
        const GVM::RHI::TextureDescriptor texture =
            makeTexture2DDescriptor(GVM::RHI::TextureFormat::Depth24PlusStencil8, 1u);
        const GVM::RHI::TextureViewDescriptor view = {};
        EXPECT_DEATH((void)GVM::RHI::Private::resolveTextureViewDescriptor(texture, view), "GVM FATAL");
    }

    TEST(RhiFailFastDeathTest, TextureViewResolutionRejectsStencilAspect)
    {
        const ThreadsafeDeathTestScope scope;
        const GVM::RHI::TextureDescriptor texture =
            makeTexture2DDescriptor(GVM::RHI::TextureFormat::Depth32Float, 1u);
        GVM::RHI::TextureViewDescriptor view = {};
        view.aspect = GVM::RHI::TextureAspect::StencilOnly;
        EXPECT_DEATH((void)GVM::RHI::Private::resolveTextureViewDescriptor(texture, view), "GVM FATAL");
    }

    TEST(RhiFailFastDeathTest, TextureViewResolutionRejectsOutOfRangeMip)
    {
        const ThreadsafeDeathTestScope scope;
        const GVM::RHI::TextureDescriptor texture =
            makeTexture2DDescriptor(GVM::RHI::TextureFormat::RGBA8Unorm, 2u);
        GVM::RHI::TextureViewDescriptor view = {};
        view.baseMipLevel = 2u;
        EXPECT_DEATH((void)GVM::RHI::Private::resolveTextureViewDescriptor(texture, view), "GVM FATAL");
    }

    TEST(RhiFailFastDeathTest, TextureCopyFootprintRejectsUnalignedOffset)
    {
        const ThreadsafeDeathTestScope scope;
        GVM::RHI::TextureDataLayout layout = {};
        layout.offset = 2u;
        layout.bytesPerRow = 16u;
        layout.rowsPerImage = 4u;
        const GVM::RHI::Extent3D size = {4u, 4u, 1u};
        EXPECT_DEATH(
            (void)GVM::RHI::Private::computeTextureCopyFootprint(
                "test",
                GVM::RHI::TextureFormat::RGBA8Unorm,
                layout,
                size,
                256u),
            "GVM FATAL");
    }

    TEST(RhiFailFastDeathTest, TextureCopyFootprintRejectsUndersizedRowStride)
    {
        const ThreadsafeDeathTestScope scope;
        GVM::RHI::TextureDataLayout layout = {};
        layout.offset = 0u;
        layout.bytesPerRow = 8u;
        layout.rowsPerImage = 4u;
        const GVM::RHI::Extent3D size = {4u, 4u, 1u};
        EXPECT_DEATH(
            (void)GVM::RHI::Private::computeTextureCopyFootprint(
                "test",
                GVM::RHI::TextureFormat::RGBA8Unorm,
                layout,
                size,
                256u),
            "GVM FATAL");
    }
} // namespace
