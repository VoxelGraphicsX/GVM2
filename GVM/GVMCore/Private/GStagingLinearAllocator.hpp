#pragma once
#include <EASTL/vector.h>
#include <GVMRHI/GVMAssert.hpp>
#include <GVMRHI/GVMExport.hpp>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <xGEFoundation/xMath.hpp>

namespace GVM::Core
{
    /** Contiguous CPU staging arena used by RenderSet encoders to batch upload payloads. */
    class GVM_CORE_API StagingLinearAllocator
    {
    public:
        void reserve(size_t capacity);
        void reset();

        /** Appends count trivially copyable elements with alignment and returns the starting byte offset. */
        template <typename T>
        uint64_t append(const T *data, size_t count, size_t align = 64)
        {
            if (count == 0 || data == nullptr)
            {
                return mData.size();
            }
            GVM_REQUIRE(count <= std::numeric_limits<size_t>::max() / sizeof(T),
                "StagingLinearAllocator::append byte size overflow.");
            return appendRaw(data, sizeof(T) * count, align);
        }

        uint64_t appendRaw(const void *data, size_t bytes, size_t align = 64);
        uint64_t appendUninitialized(size_t bytes, size_t align = 64);

        const uint8_t *data() const;
        uint8_t *mutableData();
        size_t size() const;
        bool empty() const;

    private:
        eastl::vector<uint8_t> mData;
    };
} // namespace GVM::Core
