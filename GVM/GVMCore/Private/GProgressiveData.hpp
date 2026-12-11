#pragma once
#include <EASTL/algorithm.h>
#include <EASTL/string.h>
#include <EASTL/vector.h>
#include <GVMRHI/GVMAssert.hpp>
#include <algorithm>
#include <cstdint>
#include <limits>

namespace GVM::Core
{
    struct ProgressiveDataCreateInfo
    {
        eastl::string dataName;
        uint64_t dataElementStorageSize = 0;
        uint64_t dataElementIncreamentCount = 10000;
    };

    /**
     * Grow-on-demand dense table aligned to arbitrary element increments.
     * External synchronization (e.g., RenderSet::mCommandMTX) serializes concurrent access.
     */
    template <class T>
    class ProgressiveData final
    {
        eastl::vector<T> mData;
        T mInitValue{};
        uint64_t mDataElementIncreamentCount = 0;

        void ensureCapacity(uint64_t index)
        {
            if (index < mData.size())
            {
                return;
            }
            GVM_REQUIRE(index < std::numeric_limits<uint64_t>::max(),
                "ProgressiveData::resize index overflowed uint64_t.");
            const uint64_t increment = eastl::max<uint64_t>(1u, mDataElementIncreamentCount);
            const uint64_t required = index + 1u;
            const uint64_t remainder = required % increment;
            const uint64_t padding = remainder == 0u ? 0u : (increment - remainder);
            const uint64_t alignedSize = required > (std::numeric_limits<uint64_t>::max() - padding)
                ? std::numeric_limits<uint64_t>::max()
                : (required + padding);
            mData.resize(alignedSize, mInitValue);
        }

    public:
        ProgressiveData() = default;
        ProgressiveData(const ProgressiveData &) = delete;
        ProgressiveData &operator=(const ProgressiveData &) = delete;

        void create(const ProgressiveDataCreateInfo &info, const T &initValue)
        {
            mInitValue = initValue;
            mDataElementIncreamentCount = eastl::max<uint64_t>(1u, info.dataElementIncreamentCount);
            mData.assign(mDataElementIncreamentCount, mInitValue);
        }

        void resize(uint64_t index)
        {
            ensureCapacity(index);
        }

        void write(uint64_t index, const T &value)
        {
            ensureCapacity(index);
            mData[index] = value;
        }

        void writeRange(uint64_t startIndex, const T *values, uint64_t length)
        {
            if (length == 0u)
            {
                return;
            }
            GVM_REQUIRE(values != nullptr, "ProgressiveData::writeRange requires a non-null source pointer.");
            GVM_REQUIRE(startIndex <= std::numeric_limits<uint64_t>::max() - (length - 1u),
                "ProgressiveData::writeRange end index overflow.");
            ensureCapacity(startIndex + length - 1u);
            std::copy_n(values, length, mData.begin() + startIndex);
        }

        T read(uint64_t index) const
        {
            GVM_REQUIRE(index < mData.size(), "ProgressiveData::read index is out of range.");
            return mData[index];
        }

        /** Invokes fn(const T &) without copying when index is in bounds; returns true when present. */
        template <class Fn>
        bool withRead(uint64_t index, Fn &&fn) const
        {
            if (index >= mData.size())
            {
                return false;
            }
            fn(mData[index]);
            return true;
        }

        void copyRangeTo(uint64_t startIndex, T *destination, uint64_t length) const
        {
            if (length == 0u)
            {
                return;
            }
            GVM_REQUIRE(destination != nullptr, "ProgressiveData::copyRangeTo requires a non-null destination pointer.");
            GVM_REQUIRE(startIndex <= mData.size() && length <= (mData.size() - startIndex),
                "ProgressiveData::copyRangeTo range is out of bounds.");
            std::copy_n(mData.data() + startIndex, length, destination);
        }

        void fillRange(const T &value, uint64_t startIndex, uint64_t length)
        {
            if (length == 0u)
            {
                return;
            }
            GVM_REQUIRE(startIndex <= mData.size() && length <= (mData.size() - startIndex),
                "ProgressiveData::fillRange range is out of bounds.");
            std::fill_n(mData.data() + startIndex, length, value);
        }

        uint64_t getLength() const noexcept { return mData.size(); }
        uint64_t getByteSize() const noexcept { return mData.size() * sizeof(T); }
        bool contains(uint64_t index) const noexcept { return index < mData.size(); }
        void clear() { mData.clear(); }
    };
} // namespace GVM::Core
