#include <gtest/gtest.h>

#include "Execution.hpp"
#include "GProgressiveData.hpp"
#include "GReadback.hpp"
#include "GStagingLinearAllocator.hpp"

#include <cstdint>
#include <limits>
#include <string>

namespace
{
    /** Scopes GoogleTest death tests to threadsafe mode and restores the prior setting on exit. */
    class CoreThreadsafeDeathTestScope final
    {
    public:
        CoreThreadsafeDeathTestScope()
            : mPreviousStyle(GTEST_FLAG_GET(death_test_style))
        {
            GTEST_FLAG_SET(death_test_style, "threadsafe");
        }

        ~CoreThreadsafeDeathTestScope()
        {
            GTEST_FLAG_SET(death_test_style, mPreviousStyle);
        }

    private:
        std::string mPreviousStyle;
    };

    TEST(CoreFailFastDeathTest, ExecutionRejectsNullStateStatus)
    {
        const CoreThreadsafeDeathTestScope scope;
        EXPECT_DEATH(
            {
                const GVM::Core::Execution<int> empty(nullptr);
                (void)empty.status();
            },
            "GVM FATAL");
    }

    TEST(CoreFailFastDeathTest, ExecutionRejectsNullStateWait)
    {
        const CoreThreadsafeDeathTestScope scope;
        EXPECT_DEATH(
            {
                const GVM::Core::Execution<int> empty(nullptr);
                (void)empty.wait();
            },
            "GVM FATAL");
    }

    TEST(CoreFailFastDeathTest, ExecutionRejectsNullStateGet)
    {
        const CoreThreadsafeDeathTestScope scope;
        EXPECT_DEATH(
            {
                const GVM::Core::Execution<int> empty(nullptr);
                (void)empty.get();
            },
            "GVM FATAL");
    }

    TEST(CoreFailFastDeathTest, GpuReadbackRejectsEmptyWait)
    {
        const CoreThreadsafeDeathTestScope scope;
        EXPECT_DEATH(
            {
                GVM::Core::GpuReadback<uint32_t> readback;
                readback.wait();
            },
            "GVM FATAL");
    }

    TEST(CoreFailFastDeathTest, GpuReadbackRejectsEmptyGet)
    {
        const CoreThreadsafeDeathTestScope scope;
        EXPECT_DEATH(
            {
                const GVM::Core::GpuReadback<uint32_t> readback;
                (void)readback.get();
            },
            "GVM FATAL");
    }

    TEST(CoreFailFastDeathTest, ProgressiveDataRejectsOutOfRangeRead)
    {
        const CoreThreadsafeDeathTestScope scope;
        EXPECT_DEATH(
            {
                GVM::Core::ProgressiveData<uint32_t> data;
                (void)data.read(0u);
            },
            "GVM FATAL");
    }

    TEST(CoreFailFastDeathTest, ProgressiveDataRejectsNullWriteRange)
    {
        const CoreThreadsafeDeathTestScope scope;
        EXPECT_DEATH(
            {
                GVM::Core::ProgressiveData<uint32_t> data;
                data.writeRange(0u, nullptr, 4u);
            },
            "GVM FATAL");
    }

    TEST(CoreFailFastDeathTest, StagingLinearAllocatorRejectsCountOverflow)
    {
        const CoreThreadsafeDeathTestScope scope;
        EXPECT_DEATH(
            {
                GVM::Core::StagingLinearAllocator allocator;
                const uint32_t value = 1u;
                const size_t overflowingCount = (std::numeric_limits<size_t>::max() / sizeof(uint32_t)) + 1u;
                (void)allocator.append(&value, overflowingCount, 4u);
            },
            "GVM FATAL");
    }
} // namespace
