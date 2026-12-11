#pragma once

#include <GVMRHI/GVMRHI.hpp>

#include <EASTL/vector.h>

#include <cstdint>
#include <mutex>

namespace GVM::RHI::Private
{
    /** Estimates total byte storage for a texture from its public descriptor dimensions and format. */
    [[nodiscard]] uint64_t estimateTextureStorageBytes(const TextureDescriptor &descriptor) noexcept;

    /** Builds a buffer diagnostics snapshot entry from immutable buffer creation metadata. */
    [[nodiscard]] DiagnosticsResourceSnapshotEntry makeBufferSnapshotEntry(
        const eastl::string &label,
        uint64_t storageBytes);

    /** Builds a texture diagnostics snapshot entry from immutable texture creation metadata. */
    [[nodiscard]] DiagnosticsResourceSnapshotEntry makeTextureSnapshotEntry(
        const TextureDescriptor &descriptor);

    /** Lightweight live Buffer/Texture metadata tracker for Device::getDiagnosticsResourceSnapshot(). */
    class ResourceSnapshotTracker final
    {
    public:
        static constexpr uint32_t InvalidSlot = UINT32_MAX;

        /** Records one live buffer or texture entry and stores its swap-remove slot index. */
        void add(uint32_t &slotStorage, const DiagnosticsResourceSnapshotEntry &entry);

        /** Removes a previously recorded entry by its swap-remove slot index. */
        void remove(uint32_t &slotStorage) noexcept;

        /** Copies metadata for every currently live buffer and texture. */
        [[nodiscard]] DiagnosticsResourceSnapshot snapshot() const;

        /** Returns the number of currently tracked live buffers and textures. */
        [[nodiscard]] size_t liveCount() const noexcept;

    private:
        struct Entry
        {
            uint32_t *slotStorage = nullptr;
            DiagnosticsResourceSnapshotEntry snapshot = {};
        };

        mutable std::mutex mMutex;
        eastl::vector<Entry> mEntries;
    };
} // namespace GVM::RHI::Private
