#pragma once
#include "GGPUVector.hpp"
#include "GProgressiveData.hpp"
#include "GRenderEntity.hpp"
#include "GRenderSetInternalCommand.hpp"
#include "GStagingLinearAllocator.hpp"
#include "GSync.hpp"
#include "RenderSetViewData.hpp"
#include <EASTL/intrusive_ptr.h>
#include <EASTL/span.h>
#include <EASTL/unordered_map.h>
#include <EASTL/unordered_set.h>
#include <EASTL/vector.h>
#include <GVMRHI/GVMAssert.hpp>
#include <GVMRHI/GVMRHI.hpp>
#include <xGEFoundation/xFreeList.hpp>

namespace GVM::Core
{
    enum class RenderComponentType : int64_t
    {
        BufferComponent,
        TextureComponent
    };

    namespace RenderSetUpdateDetail
    {
        /** Static 64 KiB fill-pattern half size (128 KiB total: [0, 64 KiB)=0x00, [64 KiB, 128 KiB)=0xFF). */
        inline constexpr uint32_t kPatternHalfBytes = 64u * 1024u;
        inline constexpr uint32_t kPatternBufferBytes = kPatternHalfBytes * 2u;
        inline constexpr uint32_t kExpansionCopyChunkBytes = kPatternHalfBytes;
        inline constexpr uint64_t kMinimumStorageBufferBytes = sizeof(uint32_t);
        inline constexpr size_t kMaxTextureMipLevels = 32u;
        inline constexpr uint64_t kMinimumMipOffsetAlignmentBytes = sizeof(uint32_t);

        uint32_t narrowCopyU32(uint64_t value, const char *what);

        /** Writes raw CPU bytes into a MapWrite buffer via MappedBufferScope. */
        void writeMappedStorageBuffer(const GVM::RHI::Buffer &buffer, const void *data, uint64_t byteSize, const char *errorMessage);

        /** Allocates and initializes a MapWrite|Storage buffer (with optional extra usage) from raw CPU bytes. */
        GVM::RHI::Buffer createMappedStorageBuffer(
            GVM::RHI::Device device,
            const eastl::string &label,
            const void *data,
            uint64_t byteSize,
            GVM::RHI::BufferUsageFlags extraUsage = GVM::RHI::BufferUsage::None);

        /** Allocates a GPU-only Storage|CopyDst table buffer clamped to at least minBytes. */
        GVM::RHI::Buffer createStorageTableBuffer(
            GVM::RHI::Device device,
            const eastl::string &label,
            uint64_t byteSize,
            uint64_t minBytes);

        /** Allocates a Storage|CopyDst table buffer and uploads initial host bytes via MainQueue::writeBuffer. */
        GVM::RHI::Buffer createAndUploadStorageBufferHost(
            GVM::RHI::Device device,
            const eastl::string &label,
            const void *data,
            uint64_t byteSize,
            uint64_t minBytes);

        /** Allocates the shared 128 KB compute fill pattern buffer: [0..64KB)=0x00, [64KB..128KB)=0xFF. */
        GVM::RHI::Buffer createFillPatternBuffer(GVM::RHI::Device device, const eastl::string &label);

        /** Creates, commits, and optionally host-fills an initial GPUVector backing buffer during create(). */
        eastl::unique_ptr<GPUVector<uint8_t>> createInitialGPUVector(
            GVM::RHI::Device device,
            eastl::string label,
            GVM::RHI::BufferUsageFlags usage,
            uint64_t initialBytes,
            bool fillHost = false,
            uint8_t fillPattern = 0u);

        /** Appends a read-only storage buffer BindGroupLayoutEntry visible to all stages and increments bindingIndex. */
        void appendReadOnlyStorageLayoutEntry(eastl::vector<GVM::RHI::BindGroupLayoutEntry> &entries, uint32_t &bindingIndex);

        /** Appends a buffer BindGroupEntry and increments bindingIndex. */
        void appendBufferBindGroupEntry(
            eastl::vector<GVM::RHI::BindGroupEntry> &entries,
            uint32_t &bindingIndex,
            const GVM::RHI::Buffer &buffer);

        /** Resolved texel-block geometry and offset alignment for a 2D texture mip chain. */
        struct TextureMipSpec
        {
            uint64_t blockWidth = 1u;
            uint64_t blockHeight = 1u;
            uint64_t blockBytes = sizeof(uint32_t);
            uint64_t requiredAlignment = kMinimumMipOffsetAlignmentBytes;
        };

        /** Result of validating a texture mip-chain upload layout. */
        struct TextureMipValidationResult
        {
            TextureMipSpec spec;
            bool hasUnalignedMip = false;
        };

        /** Computes the tight byte size of one 2D texture mip level, returning false on 64-bit multiplication overflow. */
        bool tryComputeMipByteSize(
            uint32_t baseWidth,
            uint32_t baseHeight,
            size_t level,
            const TextureMipSpec &spec,
            uint64_t &outBytes) noexcept;

        /** Populates texel-block geometry for a texture format and dimensions, returning false when unsupported. */
        bool resolveTextureMipSpec(
            GVM::RHI::TextureFormat format,
            uint32_t width,
            uint32_t height,
            size_t mipCount,
            TextureMipSpec &outSpec) noexcept;

        /** Validates ascending in-bounds mip offsets and reports alignment requirements. */
        TextureMipValidationResult validateTextureMipOffsets(
            GVM::RHI::TextureFormat format,
            uint32_t width,
            uint32_t height,
            uint64_t dataStorageBytes,
            const eastl::vector<uint64_t> &mipOffsets);

        /** Builds a standard ComputePassTaskDescriptor invoking copyBufferToBufferMultipleRegion. */
        ComputePassTaskDescriptor makeMultiRegionCopyComputeTask(
            GVM::RHI::Buffer source,
            GVM::RHI::Buffer destination,
            GVM::RHI::Buffer regionsBuffer,
            uint32_t regionCount,
            uint64_t estimatedBytes);

        /** Appends a compute copy task copying [0, copyBytes) from source into destination. */
        void appendComputeCopyRangeTask(
            GVM::RHI::Device device,
            const GVM::RHI::Buffer &source,
            const GVM::RHI::Buffer &destination,
            uint64_t copyBytes,
            eastl::vector<ComputePassTaskDescriptor> &computeTasks);

        /** Appends a compute fill task writing 0x00 or 0xFF across [dstOffset, dstOffset + fillBytes). */
        void appendComputeFillRangeTask(
            GVM::RHI::Device device,
            const GVM::RHI::Buffer &patternBuffer,
            const GVM::RHI::Buffer &destination,
            uint64_t dstOffset,
            uint64_t fillBytes,
            uint8_t fillByte,
            eastl::vector<ComputePassTaskDescriptor> &computeTasks);

        /** Appends a compute upload task copying host bytes via a transient MapWrite|Storage staging buffer. */
        void appendComputeUploadBytesTask(
            GVM::RHI::Device device,
            const eastl::string &label,
            const void *data,
            uint64_t byteSize,
            const GVM::RHI::Buffer &destination,
            eastl::vector<ComputePassTaskDescriptor> &computeTasks);

        /** Shared host-init helper filling newly allocated GPUVector tail bytes during RenderSet::create(). */
        void fillNewGPUVectorBytesHost(
            GVM::RHI::Device device,
            GPUVector<uint8_t> &buffer,
            uint64_t previousBytes,
            uint8_t pattern);

        /** Grows vec in place when required and appends compute copy + optional tail-fill tasks. */
        void expandGPUVectorForCompute(
            GVM::RHI::Device device,
            const GVM::RHI::Buffer &patternBuffer,
            GPUVector<uint8_t> *vec,
            bool fillTail,
            uint8_t fillPattern,
            eastl::vector<ComputePassTaskDescriptor> &computeTasks);
    } // namespace RenderSetUpdateDetail

    /** Tracks the GPU resource generations that define one RenderSet component's bind-group entries. */
    struct RenderComponentBindingGeneration
    {
        uint64_t resource = 0u;
        uint64_t componentIndex = 0u;
    };

    /** Base polymorphic interface for BufferComponent and TextureComponent managed by a RenderSet. */
    class GVM_CORE_API IRenderComponent : public GVM::RHI::RefCountedObject
    {
    public:
        /** Returns the concrete component kind for type-safe downcasts without RTTI. */
        [[nodiscard]] virtual RenderComponentType getComponentType() const noexcept = 0;
        virtual GVM::RHI::BindGroupLayoutEntry getBindGroupLayoutEntry() const = 0;
        virtual GVM::RHI::BindGroupEntry getResourceBindGroupEntry() const = 0;
        void appendBindGroupLayoutEntries(eastl::vector<GVM::RHI::BindGroupLayoutEntry> &entries, uint32_t &bindingIndex) const;
        void appendBindGroupEntries(eastl::vector<GVM::RHI::BindGroupEntry> &entries, uint32_t &bindingIndex) const;
        RenderComponentBindingGeneration getBindGroupGeneration() const;
        virtual GVM::RHI::Buffer getComponentIndexBuffer() const = 0;
        virtual GVM::RHI::Buffer getDataBuffer() const;
        virtual GVM::RHI::TextureView getTextureViewAtSlot(size_t) const;
        virtual uint64_t getResourceGenerationCounter() const = 0;
        virtual uint64_t getComponentIndexBufferGenerationCounter() const = 0;
        virtual bool needsStorageExpansion() const = 0;
        /** Grows any under-sized backing buffers in place and appends compute copy/tail-fill tasks. */
        virtual void expandStorage(
            GVM::RHI::Device device,
            const GVM::RHI::Buffer &patternBuffer,
            eastl::vector<ComputePassTaskDescriptor> &computeTasks) = 0;
        /** Refreshes GPU bindless handle tables after entity removals complete (no-op for buffer components). */
        virtual void syncBindlessTable(
            GVM::RHI::Device,
            eastl::vector<ComputePassTaskDescriptor> &)
        {
        }
        /** Populates one component slot of an immutable RenderSetViewData from current state. */
        virtual void populateViewComponentData(Private::RenderSetViewComponentData &outData) const = 0;
        virtual bool check(const eastl::string &Name) const = 0;
        virtual bool check(RenderComponentIndex index) const = 0;
        virtual void remove(RenderEntityIndex entity) = 0;
        virtual uint64_t getPerEntityComponentIndexStorageBytes() const = 0;
        virtual RenderComponentIndexCopyInfo getComponentIndexAllocInfo(RenderEntityIndex entity, StagingLinearAllocator &allocator) = 0;
        virtual RenderComponentIndexCopyInfo getComponentIndexRemoveInfo(RenderEntityIndex entity, StagingLinearAllocator &allocator) = 0;
        virtual uint64_t getComponentIndexElementCountForRenderSetAccessBounds() const = 0;
        virtual uint64_t getResourceElementCountForRenderSetAccessBounds() const = 0;
        virtual void destroy() = 0;
        virtual ~IRenderComponent();
    };
} // namespace GVM::Core
