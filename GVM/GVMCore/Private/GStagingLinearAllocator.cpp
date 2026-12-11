#include "GStagingLinearAllocator.hpp"

#include <cstring>

namespace GVM::Core
{
    void StagingLinearAllocator::reserve(size_t capacity)
    {
        mData.reserve(capacity);
    }

    void StagingLinearAllocator::reset()
    {
        mData.clear();
    }

    uint64_t StagingLinearAllocator::appendRaw(const void *data, size_t bytes, size_t align)
    {
        if (bytes == 0u)
        {
            return mData.size();
        }
        GVM_REQUIRE(data != nullptr, "StagingLinearAllocator::appendRaw received null data for non-zero bytes.");
        const uint64_t offset = appendUninitialized(bytes, align);
        std::memcpy(mData.data() + offset, data, bytes);
        return offset;
    }

    uint64_t StagingLinearAllocator::appendUninitialized(size_t bytes, size_t align)
    {
        if (bytes == 0u)
        {
            return mData.size();
        }
        const size_t currentSize = mData.size();
        const size_t alignedSize = xGE::Math::IntAlign(currentSize, align);
        GVM_REQUIRE(alignedSize >= currentSize && bytes <= std::numeric_limits<size_t>::max() - alignedSize,
            "StagingLinearAllocator::appendUninitialized size overflow.");
        mData.resize(alignedSize + bytes);
        return alignedSize;
    }

    const uint8_t *StagingLinearAllocator::data() const
    {
        return mData.data();
    }

    uint8_t *StagingLinearAllocator::mutableData()
    {
        return mData.data();
    }

    size_t StagingLinearAllocator::size() const
    {
        return mData.size();
    }

    bool StagingLinearAllocator::empty() const
    {
        return mData.empty();
    }
} // namespace GVM::Core
