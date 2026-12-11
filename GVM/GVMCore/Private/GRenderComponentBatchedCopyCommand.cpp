#include "GRenderComponentBatchedCopyCommand.hpp"
#include "GRenderComponent.hpp"
#include <EASTL/algorithm.h>
#include <EASTL/map.h>
#include <EASTL/sort.h>

namespace GVM::Core
{
    namespace
    {
        static_assert((RenderComponentBatchedCopyCommand::MaxCopyBytesPerRegion % sizeof(uint32_t)) == 0u,
                      "RenderComponentBatchedCopyCommand::MaxCopyBytesPerRegion must stay 4-byte aligned for BufferCopyRegion execution.");

        /** Pairs one BufferCopyRegion with its original chronological insertion index for overlap resolution. */
        struct OrderedCopyRegion
        {
            GVM::RHI::BufferCopyRegion region = {};
            uint32_t order = 0u;
        };

        /** Finds the earliest interval in covered that overlaps (or touches when includeTouching is true) offset. */
        template <class MapType>
        auto findOverlapStart(MapType &covered, uint64_t offset, bool includeTouching)
        {
            auto it = covered.upper_bound(offset);
            if (it != covered.begin())
            {
                auto prev = it;
                --prev;
                if (includeTouching ? (prev->second >= offset) : (prev->second > offset))
                {
                    return prev;
                }
            }
            return it;
        }

        /** Appends uncovered slices of [baseDst, curEnd) against the disjoint covered interval map. */
        void appendUncoveredCopySegments(
            const eastl::map<uint64_t, uint64_t> &covered,
            uint64_t baseSrc,
            uint64_t baseDst,
            uint64_t curEnd,
            uint32_t order,
            eastl::vector<OrderedCopyRegion> &resolved)
        {
            auto pushSegment = [&](uint64_t segStart, uint64_t segEnd)
            {
                resolved.push_back(OrderedCopyRegion{
                    .region = {
                        .srcOffset = static_cast<uint32_t>(baseSrc + (segStart - baseDst)),
                        .dstOffset = static_cast<uint32_t>(segStart),
                        .size = static_cast<uint32_t>(segEnd - segStart),
                    },
                    .order = order,
                });
            };
            uint64_t cursor = baseDst;
            for (auto it = findOverlapStart(covered, baseDst, false); it != covered.end() && it->first < curEnd; ++it)
            {
                if (cursor < it->first)
                {
                    pushSegment(cursor, eastl::min(curEnd, it->first));
                }
                if (it->second > cursor)
                {
                    cursor = it->second;
                }
                if (cursor >= curEnd)
                {
                    break;
                }
            }
            if (cursor < curEnd)
            {
                pushSegment(cursor, curEnd);
            }
        }

        /** Inserts [begin, end) into covered, coalescing any overlapping or adjacent intervals. */
        void insertCoveredInterval(eastl::map<uint64_t, uint64_t> &covered, uint64_t begin, uint64_t end)
        {
            uint64_t mergeBegin = begin;
            uint64_t mergeEnd = end;
            auto mergeIt = findOverlapStart(covered, mergeBegin, true);
            while (mergeIt != covered.end() && mergeIt->first <= mergeEnd)
            {
                mergeBegin = eastl::min(mergeBegin, mergeIt->first);
                mergeEnd = eastl::max(mergeEnd, mergeIt->second);
                mergeIt = covered.erase(mergeIt);
            }
            covered.emplace_hint(mergeIt, mergeBegin, mergeEnd);
        }

        /** Orders tagged copy regions by destination start offset and then chronological insertion index. */
        bool compareByDestinationOffset(const OrderedCopyRegion &left, const OrderedCopyRegion &right) noexcept
        {
            return left.region.dstOffset != right.region.dstOffset
                ? left.region.dstOffset < right.region.dstOffset
                : left.order < right.order;
        }

        /** Restores surviving non-overlapping copy regions to their original chronological order. */
        bool compareByInsertionOrder(const OrderedCopyRegion &left, const OrderedCopyRegion &right) noexcept
        {
            return left.order != right.order
                ? left.order < right.order
                : left.region.dstOffset < right.region.dstOffset;
        }
    } // namespace

    void RenderComponentBatchedCopyCommand::resolveOverlappingRegions()
    {
        if (regions.size() <= 1u)
        {
            return;
        }

        bool strictlyIncreasingDisjoint = true;
        for (size_t index = 1u; index < regions.size(); ++index)
        {
            if (regions[index].dstOffset < uint64_t(regions[index - 1u].dstOffset) + regions[index - 1u].size)
            {
                strictlyIncreasingDisjoint = false;
                break;
            }
        }
        if (strictlyIncreasingDisjoint)
        {
            return;
        }

        eastl::vector<OrderedCopyRegion> sortedByDst;
        sortedByDst.reserve(regions.size());
        for (size_t index = 0u; index < regions.size(); ++index)
        {
            sortedByDst.push_back(OrderedCopyRegion{.region = regions[index], .order = static_cast<uint32_t>(index)});
        }
        eastl::sort(sortedByDst.begin(), sortedByDst.end(), compareByDestinationOffset);

        bool hasOverlap = false;
        uint64_t maxEnd = uint64_t(sortedByDst[0].region.dstOffset) + sortedByDst[0].region.size;
        for (size_t index = 1u; index < sortedByDst.size(); ++index)
        {
            const uint64_t begin = sortedByDst[index].region.dstOffset;
            if (begin < maxEnd)
            {
                hasOverlap = true;
                break;
            }
            maxEnd = eastl::max(maxEnd, begin + sortedByDst[index].region.size);
        }
        if (!hasOverlap)
        {
            return;
        }

        eastl::map<uint64_t, uint64_t> covered;
        eastl::vector<OrderedCopyRegion> resolved;
        resolved.reserve(regions.size());
        for (size_t reverseStep = regions.size(); reverseStep > 0u; --reverseStep)
        {
            const size_t index = reverseStep - 1u;
            const GVM::RHI::BufferCopyRegion &current = regions[index];
            if (current.size == 0u)
            {
                continue;
            }
            const uint64_t curEnd = uint64_t(current.dstOffset) + current.size;
            appendUncoveredCopySegments(covered, current.srcOffset, current.dstOffset, curEnd, static_cast<uint32_t>(index), resolved);
            insertCoveredInterval(covered, current.dstOffset, curEnd);
        }

        eastl::sort(resolved.begin(), resolved.end(), compareByInsertionOrder);
        regions.clear();
        regions.reserve(resolved.size());
        for (const OrderedCopyRegion &entry : resolved)
        {
            regions.push_back(entry.region);
        }
    }

    void RenderComponentBatchedCopyCommand::create(GVM::RHI::Device device)
    {
        resolveOverlappingRegions();

        size_t writeIdx = 0u;
        totalBytes = 0u;
        for (const GVM::RHI::BufferCopyRegion &region : regions)
        {
            if (region.size != 0u)
            {
                regions[writeIdx++] = region;
                totalBytes += region.size;
            }
        }
        regions.resize(writeIdx);

        gpuCommandBuffer.reset();
        if (regions.empty())
        {
            return;
        }
        gpuCommandBuffer = RenderSetUpdateDetail::createMappedStorageBuffer(
            device,
            "Copy Region Cmd",
            regions.data(),
            regions.size() * sizeof(GVM::RHI::BufferCopyRegion),
            GVM::RHI::BufferUsage::CopySrc);
    }

    void RenderComponentBatchedCopyCommand::add(uint32_t tSrcOffset, uint32_t tDstOffset, uint32_t tSize)
    {
        uint64_t srcOffset = tSrcOffset;
        uint64_t dstOffset = tDstOffset;
        uint32_t remainingBytes = tSize;
        while (remainingBytes > 0u)
        {
            const uint32_t chunkBytes = eastl::min<uint32_t>(remainingBytes, MaxCopyBytesPerRegion);
            regions.push_back({
                .srcOffset = RenderSetUpdateDetail::narrowCopyU32(srcOffset, "RenderComponentBatchedCopyCommand::add overflowed a BufferCopyRegion offset."),
                .dstOffset = RenderSetUpdateDetail::narrowCopyU32(dstOffset, "RenderComponentBatchedCopyCommand::add overflowed a BufferCopyRegion offset."),
                .size = chunkBytes,
            });
            remainingBytes -= chunkBytes;
            srcOffset += chunkBytes;
            dstOffset += chunkBytes;
        }
    }

    void RenderComponentBatchedCopyCommand::destroy()
    {
        regions.clear();
        gpuCommandBuffer.reset();
        totalBytes = 0u;
    }

} // namespace GVM::Core
