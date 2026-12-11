#pragma once

#include <EASTL/algorithm.h>
#include <EASTL/numeric_limits.h>
#include <EASTL/string.h>
#include <EASTL/utility.h>
#include <GVMRHI/GVMAssert.hpp>
#include <GVMRHI/GVMRHI.hpp>
#include <cstdint>

namespace GVM::Core
{
    /** Result of replacing a GPUVector backing buffer before emitting copy/fill compute tasks. */
    struct GPUVectorGrowthResult
    {
        GVM::RHI::Buffer oldBuffer;
        uint64_t oldBytes = 0u;
        bool expanded = false;
    };

    /**
     * Owns growable GPU-private storage for RenderSet streaming data.
     */
    template <class T>
    class GPUVector final
    {
    public:
        /** Creates a GPU storage object with a device, label, usage flags, initial capacity, and growth alignment. */
        GPUVector(GVM::RHI::Device device, eastl::string label, GVM::RHI::BufferUsageFlags usage, uint64_t initialCapacityBytes, uint64_t growthAlignmentBytes)
            : mDevice(device)
            , mLabel(eastl::move(label))
            , mUsage(usage)
            , mRequiredGPUBytes(initialCapacityBytes)
            , mGrowthAlignmentBytes(growthAlignmentBytes)
        {
            GVM_REQUIRE(mDevice != nullptr, "GPUVector requires a valid device.");
            if (mLabel.empty())
            {
                mLabel = "GPUVector";
            }
        }

        ~GPUVector()
        {
            mBuffer.reset();
        }

        /** Ensures the backing GPU buffer can store at least the requested byte count. */
        void reserveGPUBytes(uint64_t requestedBytes) noexcept
        {
            if (requestedBytes > mRequiredGPUBytes)
            {
                mRequiredGPUBytes = requestedBytes;
            }
        }

        /** Creates or grows GPU storage synchronously on MainQueue, preserving existing GPU contents. */
        void commitStorage()
        {
            const GPUVectorGrowthResult growth = growStorageWithoutCopy();
            if (growth.expanded && !growth.oldBuffer.isNull() && growth.oldBytes > 0u)
            {
                const uint64_t copyBytes = eastl::min(growth.oldBytes, gpuCapacityBytes());
                mDevice->getMainQueue()->copyBufferToBuffer(
                    GVM::RHI::BufferRange(growth.oldBuffer, 0u, copyBytes),
                    GVM::RHI::BufferRange(mBuffer, 0u, copyBytes));
            }
        }

        /** Allocates and adopts a larger backing buffer when required, returning the previous buffer for compute copying. */
        GPUVectorGrowthResult growStorageWithoutCopy()
        {
            const uint64_t requiredBytes = requiredGPUBytes();
            if (!mBuffer.isNull() && mBuffer->getStorageSize() >= requiredBytes)
            {
                return {};
            }
            GPUVectorGrowthResult result;
            result.oldBuffer = eastl::move(mBuffer);
            result.oldBytes = result.oldBuffer.isNull() ? 0u : result.oldBuffer->getStorageSize();
            result.expanded = true;

            const uint64_t allocationBytes = computeExpandedGPUSize(result.oldBytes, requiredBytes);
            mBuffer = mDevice->createBuffer({
                .label = mLabel + "_GEN_" + eastl::to_string(mGeneration + 1u),
                .usage = GVM::RHI::BufferUsage::Storage | GVM::RHI::BufferUsage::CopyDst | GVM::RHI::BufferUsage::CopySrc | mUsage,
                .size = allocationBytes,
            });
            ++mGeneration;
            return result;
        }

        [[nodiscard]] const GVM::RHI::Buffer &gpuBuffer() const noexcept { return mBuffer; }
        [[nodiscard]] uint64_t gpuCapacityBytes() const { return mBuffer.isNull() ? 0u : mBuffer->getStorageSize(); }
        [[nodiscard]] uint64_t requiredGPUBytes() const noexcept { return eastl::max<uint64_t>(mRequiredGPUBytes, 1u); }
        [[nodiscard]] bool needsExpansion() const { return mBuffer.isNull() || mBuffer->getStorageSize() < requiredGPUBytes(); }
        [[nodiscard]] uint64_t generation() const noexcept { return mGeneration; }

        void destroy()
        {
            mBuffer.reset();
            mRequiredGPUBytes = 0u;
            mGeneration = 0u;
        }

    private:
        [[nodiscard]] uint64_t computeExpandedGPUSize(uint64_t currentBytes, uint64_t requiredBytes) const
        {
            const uint64_t minimumBytes = eastl::max<uint64_t>(requiredBytes, 1u);
            if (mGrowthAlignmentBytes == 0u)
            {
                return minimumBytes;
            }
            uint64_t targetBytes = currentBytes == 0u ? mGrowthAlignmentBytes : alignUp(currentBytes, mGrowthAlignmentBytes);
            while (targetBytes < minimumBytes)
            {
                const uint64_t growthStep = eastl::max<uint64_t>(targetBytes / 2u, mGrowthAlignmentBytes);
                if (growthStep > (eastl::numeric_limits<uint64_t>::max() - targetBytes))
                {
                    targetBytes = minimumBytes;
                    break;
                }
                targetBytes += growthStep;
            }
            return alignUp(targetBytes, mGrowthAlignmentBytes);
        }

        [[nodiscard]] static uint64_t alignUp(uint64_t value, uint64_t alignment) noexcept
        {
            if (alignment == 0u)
            {
                return value;
            }
            const uint64_t remainder = value % alignment;
            return remainder == 0u ? value : value + (alignment - remainder);
        }

        GVM::RHI::Device mDevice = nullptr;
        eastl::string mLabel;
        GVM::RHI::BufferUsageFlags mUsage = GVM::RHI::BufferUsage::Storage;
        GVM::RHI::Buffer mBuffer;
        uint64_t mRequiredGPUBytes = 0u;
        uint64_t mGrowthAlignmentBytes = 0u;
        uint64_t mGeneration = 0u;
    };
} // namespace GVM::Core
