#include "GRenderComponent.hpp"

#include <GVMRHI/Private/GEnumUtils.hpp>
#include <GVMRHI/Private/MappedBufferScope.hpp>
#include <EASTL/algorithm.h>
#include <EASTL/numeric_limits.h>
#include <cstring>

namespace GVM::Core
{
    namespace RenderSetUpdateDetail
    {
        namespace
        {
            /** Parameters describing one chunked compute-copy or compute-fill transfer. */
            struct ChunkedComputeCopySpec
            {
                const GVM::RHI::Buffer &source;
                const GVM::RHI::Buffer &destination;
                const char *regionsLabel = "";
                uint64_t totalBytes = 0u;
                uint64_t chunkLimit = kExpansionCopyChunkBytes;
                uint32_t fixedSrcOffset = 0u;
                bool useFixedSrc = false;
                uint64_t dstBaseOffset = 0u;
                const char *overflowMessage = nullptr;
            };

            /** Splits a contiguous byte transfer into bounded BufferCopyRegion chunks and appends a compute copy task. */
            void appendChunkedComputeCopyTask(
                GVM::RHI::Device device,
                const ChunkedComputeCopySpec &spec,
                eastl::vector<ComputePassTaskDescriptor> &computeTasks)
            {
                eastl::vector<GVM::RHI::BufferCopyRegion> regions;
                regions.reserve(static_cast<size_t>((spec.totalBytes + spec.chunkLimit - 1u) / spec.chunkLimit));
                for (uint64_t cursor = 0u; cursor < spec.totalBytes; cursor += spec.chunkLimit)
                {
                    const uint32_t chunk = static_cast<uint32_t>(eastl::min<uint64_t>(spec.totalBytes - cursor, spec.chunkLimit));
                    const uint32_t dstOff = narrowCopyU32(spec.dstBaseOffset + cursor, spec.overflowMessage);
                    const uint32_t srcOff = spec.useFixedSrc ? spec.fixedSrcOffset : narrowCopyU32(cursor, spec.overflowMessage);
                    regions.push_back({.srcOffset = srcOff, .dstOffset = dstOff, .size = chunk});
                }
                GVM::RHI::Buffer regionsBuffer = createMappedStorageBuffer(
                    device, spec.regionsLabel, regions.data(), regions.size() * sizeof(GVM::RHI::BufferCopyRegion));
                computeTasks.push_back(makeMultiRegionCopyComputeTask(
                    spec.source, spec.destination, eastl::move(regionsBuffer), static_cast<uint32_t>(regions.size()), spec.totalBytes));
            }
        } // namespace

        uint32_t narrowCopyU32(uint64_t value, const char *what)
        {
            GVM_REQUIRE(value <= static_cast<uint64_t>(eastl::numeric_limits<uint32_t>::max()),
                what != nullptr ? what : "RenderSet compute copy offset overflow.");
            return static_cast<uint32_t>(value);
        }

        void writeMappedStorageBuffer(const GVM::RHI::Buffer &buffer, const void *data, uint64_t byteSize, const char *errorMessage)
        {
            GVM::RHI::Private::MappedBufferScope mappedScope(buffer);
            void *mapped = mappedScope.getMappedRange(0u, byteSize);
            GVM_REQUIRE(mapped != nullptr,
                errorMessage != nullptr ? errorMessage : "RenderSet failed to map staging storage buffer.");
            std::memcpy(mapped, data, static_cast<size_t>(byteSize));
        }

        GVM::RHI::Buffer createMappedStorageBuffer(
            GVM::RHI::Device device,
            const eastl::string &label,
            const void *data,
            uint64_t byteSize,
            GVM::RHI::BufferUsageFlags extraUsage)
        {
            const uint64_t allocBytes = eastl::max<uint64_t>(byteSize, kMinimumStorageBufferBytes);
            GVM::RHI::Buffer buffer = device->createBuffer({
                .label = label,
                .usage = GVM::RHI::BufferUsage::Storage | GVM::RHI::BufferUsage::MapWrite | extraUsage,
                .size = allocBytes,
            });
            if (byteSize > 0u && data != nullptr)
            {
                writeMappedStorageBuffer(buffer, data, byteSize, "RenderSet failed to map staging storage buffer.");
            }
            return buffer;
        }

        GVM::RHI::Buffer createStorageTableBuffer(
            GVM::RHI::Device device,
            const eastl::string &label,
            uint64_t byteSize,
            uint64_t minBytes)
        {
            return device->createBuffer({
                .label = label,
                .usage = GVM::RHI::BufferUsage::Storage | GVM::RHI::BufferUsage::CopyDst,
                .size = eastl::max<uint64_t>(byteSize, minBytes),
            });
        }

        GVM::RHI::Buffer createAndUploadStorageBufferHost(
            GVM::RHI::Device device,
            const eastl::string &label,
            const void *data,
            uint64_t byteSize,
            uint64_t minBytes)
        {
            GVM::RHI::Buffer buffer = createStorageTableBuffer(device, label, byteSize, minBytes);
            device->getMainQueue()->writeBuffer(GVM::RHI::BufferRange(buffer, 0u, byteSize), data, byteSize);
            return buffer;
        }

        GVM::RHI::Buffer createFillPatternBuffer(GVM::RHI::Device device, const eastl::string &label)
        {
            GVM::RHI::Buffer buffer = device->createBuffer({
                .label = label,
                .usage = GVM::RHI::BufferUsage::Storage | GVM::RHI::BufferUsage::MapWrite,
                .size = kPatternBufferBytes,
            });
            GVM::RHI::Private::MappedBufferScope mappedScope(buffer);
            auto *mapped = static_cast<uint8_t *>(mappedScope.getMappedRange(0u, kPatternBufferBytes));
            GVM_REQUIRE(mapped != nullptr, "RenderSet failed to map compute fill pattern buffer.");
            std::memset(mapped, 0x00, kPatternHalfBytes);
            std::memset(mapped + kPatternHalfBytes, 0xFF, kPatternHalfBytes);
            return buffer;
        }

        eastl::unique_ptr<GPUVector<uint8_t>> createInitialGPUVector(
            GVM::RHI::Device device,
            eastl::string label,
            GVM::RHI::BufferUsageFlags usage,
            uint64_t initialBytes,
            bool fillHost,
            uint8_t fillPattern)
        {
            auto vec = eastl::make_unique<GPUVector<uint8_t>>(device, eastl::move(label), usage, initialBytes, initialBytes);
            vec->reserveGPUBytes(initialBytes);
            vec->commitStorage();
            if (fillHost)
            {
                fillNewGPUVectorBytesHost(device, *vec, 0u, fillPattern);
            }
            return vec;
        }

        void appendReadOnlyStorageLayoutEntry(eastl::vector<GVM::RHI::BindGroupLayoutEntry> &entries, uint32_t &bindingIndex)
        {
            GVM::RHI::BindGroupLayoutEntry entry = {};
            entry.binding = bindingIndex++;
            entry.visibility = GVM::RHI::ShaderStage::Compute | GVM::RHI::ShaderStage::Vertex | GVM::RHI::ShaderStage::Fragment;
            entry.buffer.type = GVM::RHI::BufferBindingType::Storage;
            entry.buffer.access = GVM::RHI::StorageBufferAccess::ReadOnly;
            entries.push_back(entry);
        }

        void appendBufferBindGroupEntry(
            eastl::vector<GVM::RHI::BindGroupEntry> &entries,
            uint32_t &bindingIndex,
            const GVM::RHI::Buffer &buffer)
        {
            GVM::RHI::BindGroupEntry entry = {};
            entry.binding = bindingIndex++;
            entry.buffer = !buffer.isNull() ? GVM::RHI::BufferRange(buffer) : GVM::RHI::BufferRange();
            entries.push_back(entry);
        }

        bool tryComputeMipByteSize(
            uint32_t baseWidth,
            uint32_t baseHeight,
            size_t level,
            const TextureMipSpec &spec,
            uint64_t &outBytes) noexcept
        {
            const uint32_t mipWidth = eastl::max(1u, baseWidth >> level);
            const uint32_t mipHeight = eastl::max(1u, baseHeight >> level);
            const uint64_t blocksX = (uint64_t(mipWidth) + spec.blockWidth - 1u) / spec.blockWidth;
            const uint64_t blocksY = (uint64_t(mipHeight) + spec.blockHeight - 1u) / spec.blockHeight;
            const uint64_t rowBytes = blocksX * spec.blockBytes;
            if (blocksY != 0u && rowBytes > (~uint64_t(0) / blocksY))
            {
                return false;
            }
            outBytes = rowBytes * blocksY;
            return true;
        }

        bool resolveTextureMipSpec(
            GVM::RHI::TextureFormat format,
            uint32_t width,
            uint32_t height,
            size_t mipCount,
            TextureMipSpec &outSpec) noexcept
        {
            if (width == 0u || height == 0u || mipCount == 0u || mipCount > kMaxTextureMipLevels)
            {
                return false;
            }
            const uint64_t blockBytes = RHI::Private::tryGetTextureBytesPerBlock(format);
            if (blockBytes == 0u)
            {
                return false;
            }
            outSpec.blockWidth = eastl::max<uint64_t>(1u, RHI::Private::getTextureBlockWidth(format));
            outSpec.blockHeight = eastl::max<uint64_t>(1u, RHI::Private::getTextureBlockHeight(format));
            outSpec.blockBytes = blockBytes;
            outSpec.requiredAlignment = eastl::max<uint64_t>(kMinimumMipOffsetAlignmentBytes, blockBytes);
            return true;
        }

        TextureMipValidationResult validateTextureMipOffsets(
            GVM::RHI::TextureFormat format,
            uint32_t width,
            uint32_t height,
            uint64_t dataStorageBytes,
            const eastl::vector<uint64_t> &mipOffsets)
        {
            TextureMipValidationResult result = {};
            GVM_REQUIRE(resolveTextureMipSpec(format, width, height, mipOffsets.size(), result.spec),
                "RenderSet texture upload received invalid dimensions, mip count, or format.");
            uint64_t previousOffset = 0u;
            for (size_t level = 0u; level < mipOffsets.size(); ++level)
            {
                const uint64_t mipOffset = mipOffsets[level];
                uint64_t mipBytes = 0u;
                GVM_REQUIRE(tryComputeMipByteSize(width, height, level, result.spec, mipBytes),
                    "RenderSet texture mip byte size overflowed.");
                GVM_REQUIRE(level == 0u || mipOffset >= previousOffset,
                    "RenderSet texture upload requires mip offsets in ascending order.");
                GVM_REQUIRE(mipOffset <= dataStorageBytes && mipBytes <= (dataStorageBytes - mipOffset),
                    "RenderSet texture upload mip offsets exceed payload byte size.");
                if ((mipOffset % result.spec.requiredAlignment) != 0u)
                {
                    result.hasUnalignedMip = true;
                }
                previousOffset = mipOffset;
            }
            return result;
        }

        ComputePassTaskDescriptor makeMultiRegionCopyComputeTask(
            GVM::RHI::Buffer source,
            GVM::RHI::Buffer destination,
            GVM::RHI::Buffer regionsBuffer,
            uint32_t regionCount,
            uint64_t estimatedBytes)
        {
            ComputePassTaskDescriptor task;
            task.weight = Private::estimateTransferPassWeight(estimatedBytes);
            task.resources.complete = true;
            task.resources.accesses = {
                Private::PassResourceAccess::buffer(GVM::RHI::BufferRange(source), false),
                Private::PassResourceAccess::buffer(GVM::RHI::BufferRange(regionsBuffer), false),
                Private::PassResourceAccess::buffer(GVM::RHI::BufferRange(destination), true),
            };
            task.dispatchFn = [source = eastl::move(source),
                               destination = eastl::move(destination),
                               regionsBuffer = eastl::move(regionsBuffer),
                               regionCount](GVM::RHI::ComputePassEncoder compute)
            {
                compute->copyBufferToBufferMultipleRegion(source, destination, regionsBuffer, regionCount);
            };
            return task;
        }

        void appendComputeCopyRangeTask(
            GVM::RHI::Device device,
            const GVM::RHI::Buffer &source,
            const GVM::RHI::Buffer &destination,
            uint64_t copyBytes,
            eastl::vector<ComputePassTaskDescriptor> &computeTasks)
        {
            if (copyBytes == 0u)
            {
                return;
            }
            GVM_REQUIRE(!source.isNull() && !destination.isNull(),
                "RenderSet compute copy requires non-null source and destination buffers.");
            appendChunkedComputeCopyTask(
                device,
                ChunkedComputeCopySpec{
                    .source = source,
                    .destination = destination,
                    .regionsLabel = "RenderSetExpandCopyRegions",
                    .totalBytes = copyBytes,
                    .chunkLimit = kExpansionCopyChunkBytes,
                    .overflowMessage = "RenderSet compute copy offset overflow.",
                },
                computeTasks);
        }

        void appendComputeFillRangeTask(
            GVM::RHI::Device device,
            const GVM::RHI::Buffer &patternBuffer,
            const GVM::RHI::Buffer &destination,
            uint64_t dstOffset,
            uint64_t fillBytes,
            uint8_t fillByte,
            eastl::vector<ComputePassTaskDescriptor> &computeTasks)
        {
            if (fillBytes == 0u)
            {
                return;
            }
            GVM_REQUIRE(!destination.isNull() && !patternBuffer.isNull(),
                "RenderSet compute fill requires non-null pattern and destination buffers.");
            GVM_REQUIRE(fillByte == 0x00u || fillByte == 0xFFu,
                "RenderSet compute fill only supports 0x00 and 0xFF fill patterns.");
            appendChunkedComputeCopyTask(
                device,
                ChunkedComputeCopySpec{
                    .source = patternBuffer,
                    .destination = destination,
                    .regionsLabel = "RenderSetFillRegions",
                    .totalBytes = fillBytes,
                    .chunkLimit = kPatternHalfBytes,
                    .fixedSrcOffset = fillByte == 0x00u ? 0u : kPatternHalfBytes,
                    .useFixedSrc = true,
                    .dstBaseOffset = dstOffset,
                    .overflowMessage = "RenderSet compute fill offset overflow.",
                },
                computeTasks);
        }

        void appendComputeUploadBytesTask(
            GVM::RHI::Device device,
            const eastl::string &label,
            const void *data,
            uint64_t byteSize,
            const GVM::RHI::Buffer &destination,
            eastl::vector<ComputePassTaskDescriptor> &computeTasks)
        {
            if (byteSize == 0u)
            {
                return;
            }
            GVM_REQUIRE(data != nullptr && !destination.isNull(),
                "RenderSet compute upload requires non-null data and destination buffer.");
            GVM::RHI::Buffer staging = createMappedStorageBuffer(device, label, data, byteSize);
            appendComputeCopyRangeTask(device, staging, destination, byteSize, computeTasks);
        }

        void fillNewGPUVectorBytesHost(
            GVM::RHI::Device device,
            GPUVector<uint8_t> &buffer,
            uint64_t previousBytes,
            uint8_t pattern)
        {
            GVM_REQUIRE(device != nullptr && !buffer.gpuBuffer().isNull(),
                "RenderSet host tail-fill requires a live device and backing buffer.");
            const uint64_t currentBytes = buffer.gpuCapacityBytes();
            if (currentBytes <= previousBytes)
            {
                return;
            }
            device->getMainQueue()->fillBuffer(
                GVM::RHI::BufferRange(buffer.gpuBuffer(), previousBytes, currentBytes - previousBytes),
                pattern);
        }

        void expandGPUVectorForCompute(
            GVM::RHI::Device device,
            const GVM::RHI::Buffer &patternBuffer,
            GPUVector<uint8_t> *vec,
            bool fillTail,
            uint8_t fillPattern,
            eastl::vector<ComputePassTaskDescriptor> &computeTasks)
        {
            if (vec == nullptr)
            {
                return;
            }
            const GPUVectorGrowthResult growth = vec->growStorageWithoutCopy();
            if (!growth.expanded)
            {
                return;
            }
            const uint64_t newBytes = vec->gpuCapacityBytes();
            if (!growth.oldBuffer.isNull() && growth.oldBytes > 0u)
            {
                appendComputeCopyRangeTask(device, growth.oldBuffer, vec->gpuBuffer(), eastl::min(growth.oldBytes, newBytes), computeTasks);
            }
            if (fillTail && newBytes > growth.oldBytes)
            {
                appendComputeFillRangeTask(device, patternBuffer, vec->gpuBuffer(), growth.oldBytes, newBytes - growth.oldBytes, fillPattern, computeTasks);
            }
        }
    } // namespace RenderSetUpdateDetail

    void IRenderComponent::appendBindGroupLayoutEntries(
        eastl::vector<GVM::RHI::BindGroupLayoutEntry> &entries,
        uint32_t &bindingIndex) const
    {
        RenderSetUpdateDetail::appendReadOnlyStorageLayoutEntry(entries, bindingIndex);
        GVM::RHI::BindGroupLayoutEntry resourceEntry = getBindGroupLayoutEntry();
        resourceEntry.binding = bindingIndex++;
        resourceEntry.visibility = GVM::RHI::ShaderStage::Compute | GVM::RHI::ShaderStage::Vertex | GVM::RHI::ShaderStage::Fragment;
        entries.push_back(resourceEntry);
    }

    void IRenderComponent::appendBindGroupEntries(
        eastl::vector<GVM::RHI::BindGroupEntry> &entries,
        uint32_t &bindingIndex) const
    {
        RenderSetUpdateDetail::appendBufferBindGroupEntry(entries, bindingIndex, getComponentIndexBuffer());
        GVM::RHI::BindGroupEntry resourceEntry = getResourceBindGroupEntry();
        resourceEntry.binding = bindingIndex++;
        entries.push_back(resourceEntry);
    }

    RenderComponentBindingGeneration IRenderComponent::getBindGroupGeneration() const
    {
        return {
            .resource = getResourceGenerationCounter(),
            .componentIndex = getComponentIndexBufferGenerationCounter(),
        };
    }

    GVM::RHI::Buffer IRenderComponent::getDataBuffer() const
    {
        return {};
    }

    GVM::RHI::TextureView IRenderComponent::getTextureViewAtSlot(size_t) const
    {
        return {};
    }

    IRenderComponent::~IRenderComponent() = default;
} // namespace GVM::Core
