#include "ResourceSnapshotTracker.hpp"

#include "GEnumUtils.hpp"

#include <EASTL/algorithm.h>

namespace GVM::RHI::Private
{
    namespace
    {
        /** Rounds a texel extent up to a compressed-format block count. */
        uint64_t divideRoundUp(uint64_t value, uint64_t divisor) noexcept
        {
            return divisor == 0u ? 0u : (value + divisor - 1u) / divisor;
        }
    } // namespace

    uint64_t estimateTextureStorageBytes(const TextureDescriptor &descriptor) noexcept
    {
        const uint64_t bytesPerBlock = tryGetTextureBytesPerBlock(descriptor.format);
        if (bytesPerBlock == 0u)
        {
            return 0u;
        }
        const uint64_t blockWidth = getTextureBlockWidth(descriptor.format);
        const uint64_t blockHeight = getTextureBlockHeight(descriptor.format);
        uint64_t estimatedBytes = 0u;
        for (uint32_t mipLevel = 0u; mipLevel < descriptor.mipLevelCount; ++mipLevel)
        {
            const uint64_t mipWidth = eastl::max(1u, descriptor.size.width >> mipLevel);
            const uint64_t mipHeight = eastl::max(1u, descriptor.size.height >> mipLevel);
            const uint64_t mipDepth = eastl::max(1u, descriptor.size.depth >> mipLevel);
            const uint64_t blockColumns = divideRoundUp(mipWidth, blockWidth);
            const uint64_t blockRows = divideRoundUp(mipHeight, blockHeight);
            estimatedBytes += blockColumns * blockRows * mipDepth * descriptor.arrayLayerCount * bytesPerBlock;
        }
        return estimatedBytes;
    }

    DiagnosticsResourceSnapshotEntry makeBufferSnapshotEntry(const eastl::string &label, uint64_t storageBytes)
    {
        return {.kind = DiagnosticsResourceKind::Buffer, .label = label, .estimatedBytes = storageBytes};
    }

    DiagnosticsResourceSnapshotEntry makeTextureSnapshotEntry(const TextureDescriptor &d)
    {
        return {
            .kind = DiagnosticsResourceKind::Texture, .label = d.label, .estimatedBytes = estimateTextureStorageBytes(d),
            .width = d.size.width, .height = d.size.height, .depth = d.size.depth,
            .mipLevelCount = d.mipLevelCount, .arrayLayerCount = d.arrayLayerCount, .format = d.format,
        };
    }

    void ResourceSnapshotTracker::add(uint32_t &slotStorage, const DiagnosticsResourceSnapshotEntry &entry)
    {
        std::lock_guard<std::mutex> lock(mMutex);
        slotStorage = static_cast<uint32_t>(mEntries.size());
        mEntries.push_back({&slotStorage, entry});
    }

    void ResourceSnapshotTracker::remove(uint32_t &slotStorage) noexcept
    {
        std::lock_guard<std::mutex> lock(mMutex);
        const uint32_t slot = slotStorage;
        if (slot >= mEntries.size() || mEntries[slot].slotStorage != &slotStorage)
        {
            return;
        }
        const uint32_t lastIndex = static_cast<uint32_t>(mEntries.size() - 1u);
        if (slot != lastIndex)
        {
            mEntries[slot] = eastl::move(mEntries[lastIndex]);
            *mEntries[slot].slotStorage = slot;
        }
        mEntries.pop_back();
        slotStorage = InvalidSlot;
    }

    DiagnosticsResourceSnapshot ResourceSnapshotTracker::snapshot() const
    {
        DiagnosticsResourceSnapshot result = {};
        std::lock_guard<std::mutex> lock(mMutex);
        result.entries.reserve(mEntries.size());
        for (const Entry &entry : mEntries)
        {
            result.totalEstimatedBytes += entry.snapshot.estimatedBytes;
            result.entries.push_back(entry.snapshot);
        }
        return result;
    }

    size_t ResourceSnapshotTracker::liveCount() const noexcept
    {
        std::lock_guard<std::mutex> lock(mMutex);
        return mEntries.size();
    }
} // namespace GVM::RHI::Private
