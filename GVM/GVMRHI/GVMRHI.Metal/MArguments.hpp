#pragma once

#include <GVMRHI/GVMRHI.hpp>
#include <Metal/Metal.hpp>
#include <EASTL/fixed_vector.h>
#include <EASTL/shared_ptr.h>
#include <GVMRHI/Private/ArgumentPagePool.hpp>

namespace GVM::RHI::Metal
{
    class MDevice;
    class MArgumentPagePool;

    /** Caches one Metal resource's shader residency and access requirements for hot-path encoding. */
    struct MArgumentResourceUse
    {
        MTL::Resource *resource = nullptr;
        MTL::ResourceUsage usage = 0;
        MTL::RenderStages stages = 0;
        bool compute = false;
    };

    /** Owns encoded inputs and RHI resource references independently of external handle lifetimes. */
    class MArguments final : public ArgumentsImpl
    {
    public:
        /** Captures values and typed resources using the pipeline's immutable argument layout. */
        void init(MDevice &device, const ArgumentsDescriptor &descriptor);
        /** Releases the CPU snapshot's memory reservation when its last task or submission reference ends. */
        ~MArguments() override;
        /** Returns the layout that must match the selected pipeline before any native command is recorded. */
        const PipelineLayout &getLayout() const;
        /** Returns the already encoded values, addresses, and byte lengths. */
        eastl::span<const uint8_t> getBytes() const;
        /** Declares the buffer and texture access and stage visibility prepared for this snapshot. */
        void trackUsage(MTL::RenderCommandEncoder &encoder) const;
        /** Declares the indirect buffer and texture residency and access modes for a compute dispatch. */
        void trackUsage(MTL::ComputeCommandEncoder &encoder) const;
        /** Returns true when this snapshot writes any render-visible texture usable via bindless handles. */
        [[nodiscard]] bool writesRenderBindless() const noexcept;
        /** Returns true when this snapshot writes any compute-visible texture usable via bindless handles. */
        [[nodiscard]] bool writesComputeBindless() const noexcept;
    private:
        /** Captures and validates all buffer bindings, writing GPU addresses and lengths into mBytes. */
        void captureBuffers(MDevice &device, const ArgumentLayoutDescriptor &abi, eastl::span<const BufferRange> buffers);
        /** Captures and validates all sampler and texture-view bindings and records bindless write flags. */
        void captureResources(MDevice &device, const ArgumentLayoutDescriptor &abi, eastl::span<const ArgumentResource> resources);
        /** Validates one sampler binding and returns its encoded Metal resource identifier. */
        uint64_t captureSamplerResource(MDevice &device, const ArgumentResourceLayout &field, const ArgumentResource &entry);
        /** Records and merges a captured Metal resource's stage and access requirements once. */
        void recordResourceUse(MTL::Resource *resource, MTL::ResourceUsage usage, ShaderStageFlags visibility);
        /** Keeps a single strong reference to each distinct RHI object referenced by this snapshot. */
        void keepObject(RefCountedObject *object);
        PipelineLayout mLayout;
        eastl::fixed_vector<uint8_t, Private::kArgumentInlineValueBytes, true> mBytes;
        eastl::fixed_vector<MArgumentResourceUse, Private::kArgumentInlineCombinedResourceCapacity, true> mResources;
        eastl::fixed_vector<eastl::intrusive_ptr<RefCountedObject>, Private::kArgumentInlineCombinedResourceCapacity, true> mObjects;
        bool mWritesRenderBindless = false;
        bool mWritesComputeBindless = false;
        eastl::intrusive_ptr<MArgumentPagePool> mPool;
        uint64_t mReserved = 0;
    };

    /** Identifies one immutable interval within a submission-owned Metal parameter page. */
    struct MArgumentAllocation
    {
        MTL::Buffer *buffer = nullptr;
        uint64_t offset = 0;
        Arguments arguments;
    };

    /** Owns one Metal parameter page tracked by the device-wide Args page pool. */
    struct MArgumentPage
    {
        NS::SharedPtr<MTL::Buffer> buffer;
        uint64_t size = 0;
    };

    /** Pools and bounds Metal parameter pages for one device; waits on asynchronous submission completion. */
    class MArgumentPagePool final : public Private::ArgumentPagePool<MArgumentPage>
    {
    public:
        /** Creates the device-wide pool; the device must outlive the pool. */
        explicit MArgumentPagePool(MDevice &device);
        /** Destroys pooled free pages while the device is still alive. */
        ~MArgumentPagePool() override;
    protected:
        /** Allocates one shared-mode Metal buffer for the page. */
        MArgumentPage createPage(uint64_t size) override;
        /** Releases the page's Metal buffer. */
        void destroyPage(MArgumentPage &page) override;
        /** Waits until an in-flight submission's completion handler releases pages. */
        bool waitForSubmittedWork() override;
    private:
        MDevice &mDevice;
    };

    /** Owns bounded parameter pages and snapshots until abandonment or native GPU completion. */
    class MArgumentStorage final : public RefCountedObject
    {
    public:
        /** Creates storage that draws pages from the device's argument page pool. */
        explicit MArgumentStorage(eastl::intrusive_ptr<MArgumentPagePool> pool);
        /** Releases page reservations when an unsubmitted encoder is discarded. */
        ~MArgumentStorage();
        /** Copies a snapshot into a new aligned interval; earlier intervals are never overwritten. */
        MArgumentAllocation allocate(MDevice &device, Arguments arguments);
        /** Moves this storage's page bytes from recording to in-flight once its encoder reaches the GPU. */
        void markSubmitted();
        /** Releases native parameter pages without dropping retained Arguments references; safe under registry lock. */
        void releasePagesNative() noexcept;
        /** Releases submission-owned pages and snapshots after GPU completion; recording must have ended. */
        void complete();
    private:
        eastl::intrusive_ptr<MArgumentPagePool> mPool;
        eastl::vector<MArgumentPage> mPages;
        eastl::vector<Arguments> mArguments;
        uint64_t mCursor = 0;
        uint64_t mReserved = 0;
        bool mSubmitted = false;
    };
}
