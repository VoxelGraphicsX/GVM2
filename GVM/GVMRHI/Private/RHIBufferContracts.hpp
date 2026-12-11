#pragma once

#include <GVMRHI/GVMRHI.hpp>

#include <cstdint>

namespace GVM::RHI::Detail
{
    struct ResolvedMapRange
    {
        bool valid = false;
        uint64_t resolvedSize = 0;
    };

    constexpr bool isBufferMappable(BufferUsageFlags usage)
    {
        return (usage & (BufferUsage::MapRead | BufferUsage::MapWrite)) != 0u;
    }

    constexpr ResolvedMapRange resolveMappedRange(uint64_t storageSize, uint64_t offset, uint64_t requestedSize)
    {
        if (offset > storageSize)
        {
            return {};
        }

        const uint64_t remainingBytes = storageSize - offset;
        const uint64_t resolvedSize = requestedSize == WholeMapSize ? remainingBytes : requestedSize;
        if (resolvedSize > remainingBytes)
        {
            return {};
        }

        return {.valid = true, .resolvedSize = resolvedSize};
    }

    /** Validates usage, alignment and bounds for one encoder buffer input and resolves WholeSize in place. */
    inline void validateEncoderBufferRange(BufferUsageFlags bufferUsage, uint64_t storageSize, BufferRange &range,
        BufferUsageFlags requiredUsage, uint32_t alignment)
    {
        GVM_REQUIRE((bufferUsage & requiredUsage) == requiredUsage, "Buffer usage does not match the operation.");
        GVM_REQUIRE(alignment != 0u && range.offset % alignment == 0u && range.offset < storageSize,
            "Buffer offset is outside its allocation or misaligned.");
        const uint64_t length = range.size == WholeSize ? storageSize - range.offset : range.size;
        GVM_REQUIRE(length != 0u && length <= storageSize - range.offset, "Buffer range is empty or exceeds its allocation.");
        range.size = length;
    }
} // namespace GVM::RHI::Detail
