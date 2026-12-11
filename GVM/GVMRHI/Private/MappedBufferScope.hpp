#pragma once

#include <GVMRHI/GVMRHI.hpp>
#include <cstdint>

namespace GVM::RHI::Private
{
    /// Maps an RHI buffer for host access on construction and guarantees unmap() on scope exit.
    class GVM_RHI_API MappedBufferScope final
    {
    public:
        /// Maps the supplied live buffer for the duration of this scope; throws if buffer is null or map() fails.
        explicit MappedBufferScope(const Buffer &buffer);
        /// Unmaps the guarded buffer when leaving scope.
        ~MappedBufferScope();

        MappedBufferScope(const MappedBufferScope &) = delete;
        MappedBufferScope &operator=(const MappedBufferScope &) = delete;
        MappedBufferScope(MappedBufferScope &&) = delete;
        MappedBufferScope &operator=(MappedBufferScope &&) = delete;

        /// Returns a writable pointer to the mapped subrange [offset, offset + size).
        [[nodiscard]] void *getMappedRange(uint64_t offset, uint64_t size) const;
        /// Returns a read-only pointer to the mapped subrange [offset, offset + size).
        [[nodiscard]] const void *getConstMappedRange(uint64_t offset, uint64_t size) const;

    private:
        Buffer mBuffer;
    };
} // namespace GVM::RHI::Private
