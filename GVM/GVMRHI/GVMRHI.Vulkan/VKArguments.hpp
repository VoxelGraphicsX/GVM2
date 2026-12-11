#pragma once

#include "VKCommon.hpp"
#include "VKArgumentTable.hpp"
#include "VKTaskDependencyResolver.hpp"
#include <GVMRHI/Private/ArgumentPagePool.hpp>
#include <EASTL/fixed_vector.h>

namespace GVM::RHI::Vulkan
{
    class VKDevice;
    class VKArgumentPagePool;
    class VKArgumentTable;
    /** Captures immutable Args bytes and keeps every shader-reachable RHI object alive. */
    class GVM_RHI_TEST_API VKArguments final : public ArgumentsImpl
    {
    public:
        /** Encodes ordinary values, buffer addresses, and cached resource slots using one immutable layout. */
        void init(VKDevice &device, const ArgumentsDescriptor &descriptor);
        /** Releases resource references and the CPU snapshot reservation. */
        ~VKArguments() override;
        /** Returns the device whose allocations and layout this snapshot owns. */
        VKDevice &getDevice() const;
        /** Returns the immutable layout selected when the task was created. */
        const PipelineLayout &getLayout() const;
        /** Returns the encoded ordinary values, device addresses, byte lengths, and resource slots. */
        eastl::span<const uint8_t> getBytes() const;
        /** Returns exact captured image-view access scopes for ordered synchronization. */
        eastl::span<const VKTaskDependencyResolver::TextureSubresourceSyncRequest> getTextureUses() const;
        /** Returns the persistent resource table, or null for buffer-only Args. */
        vk::DescriptorSet getResourceTable() const;
        /** Returns captured buffer uses without advancing queue state or splitting overlapping ranges. */
        eastl::span<const VKTaskDependencyResolver::BufferRangeSyncRequest> getBufferUses() const;
    private:
        /** Captures and validates all buffer bindings, writing device addresses and lengths into mBytes. */
        void captureBuffers(VKDevice &device, const ArgumentLayoutDescriptor &abi, eastl::span<const BufferRange> buffers);
        /** Captures and validates all sampler and texture-view bindings into the persistent argument table. */
        void captureResources(
            VKDevice &device,
            VKArgumentTable &table,
            const ArgumentLayoutDescriptor &abi,
            eastl::span<const ArgumentResource> resources);
        /** Validates one sampler binding, allocates its table slot, and returns the encoded handle. */
        uint64_t captureSamplerResource(
            VKDevice &device,
            VKArgumentTable &table,
            const ArgumentResourceLayout &field,
            const ArgumentResource &entry);
        /** Validates one texture-view binding, allocates its table slot, and records its sync scope. */
        uint64_t captureTextureResource(
            VKDevice &device,
            VKArgumentTable &table,
            const ArgumentResourceLayout &field,
            const ArgumentResource &entry);
        /** Merges one visible texture view's layout, pipeline stages, and accesses into mTextureUses. */
        void recordTextureUse(
            VKTextureView *view,
            StorageTextureAccess access,
            vk::ImageLayout imageLayout,
            ShaderStageFlags visibility);
        /** Records an unmodified buffer use, grouping references so each native buffer is kept once. */
        void captureBufferUse(VKTaskDependencyResolver::BufferRangeSyncRequest use, BufferImpl *bufferHandle);
        /** Keeps a single strong reference to each distinct RHI object referenced by this snapshot. */
        void keepObject(RefCountedObject *object);
        VKDevice *mDevice = nullptr;
        PipelineLayout mLayout;
        eastl::fixed_vector<uint8_t, Private::kArgumentInlineValueBytes, true> mBytes;
        eastl::fixed_vector<VKTaskDependencyResolver::BufferRangeSyncRequest, Private::kArgumentInlinePerCategoryCapacity, true> mBufferUses;
        eastl::fixed_vector<VKTaskDependencyResolver::TextureSubresourceSyncRequest, Private::kArgumentInlinePerCategoryCapacity, true> mTextureUses;
        eastl::fixed_vector<eastl::intrusive_ptr<RefCountedObject>, Private::kArgumentInlineCombinedResourceCapacity, true> mObjects;
        eastl::intrusive_ptr<VKArgumentPagePool> mPool;
        uint64_t mReserved = 0;
    };

    /** Identifies an immutable interval and borrows its snapshot from encoder-owned submission storage. */
    struct VKArgumentAllocation
    {
        vk::DeviceAddress address = 0;
        VKArguments *arguments = nullptr;
    };

    /** Owns one persistently mapped, device-addressable parameter page. */
    struct VKArgumentPage
    {
        VkBuffer buffer = VK_NULL_HANDLE;
        VmaAllocation allocation = nullptr;
        void *data = nullptr;
        vk::DeviceAddress address = 0;
        uint64_t size = 0;
        bool coherent = false;
    };

    /** Pools and bounds Vulkan parameter pages for one device; waits on the main queue's oldest submission. */
    class VKArgumentPagePool final : public Private::ArgumentPagePool<VKArgumentPage>
    {
    public:
        /** Creates the device-wide pool; the device must outlive the pool. */
        explicit VKArgumentPagePool(VKDevice &device);
        /** Destroys pooled free pages while the VMA allocator is still alive. */
        ~VKArgumentPagePool() override;
    protected:
        /** Allocates one persistently mapped device-address page through VMA. */
        VKArgumentPage createPage(uint64_t size) override;
        /** Destroys the page's VMA buffer. */
        void destroyPage(VKArgumentPage &page) override;
        /** Waits for the oldest pending submission on the main queue so its pages are released. */
        bool waitForSubmittedWork() override;
    private:
        VKDevice &mDevice;
    };

    /** Holds bounded parameter pages until encoder abandonment or timeline completion. */
    class VKArgumentStorage final
    {
    public:
        /** Creates submission storage drawing pages from the owning device's Args page pool. */
        explicit VKArgumentStorage(VKDevice &device);
        /** Prevents copying ownership of native parameter-page allocations. */
        VKArgumentStorage(const VKArgumentStorage &) = delete;
        /** Prevents assigning ownership of native parameter-page allocations. */
        VKArgumentStorage &operator=(const VKArgumentStorage &) = delete;
        /** Releases pages when an unsubmitted encoder is discarded. */
        ~VKArgumentStorage();
        /** Copies a validated snapshot to a fresh aligned interval and flushes non-coherent writes. */
        VKArgumentAllocation allocate(Arguments arguments);
        /** Moves this storage's page bytes from recording to in-flight once its encoder reaches the GPU. */
        void markSubmitted();
        /** Releases native VMA parameter pages without dropping Arguments references; safe under registry lock. */
        void releasePagesNative() noexcept;
        /** Releases pages and captured allocations after native GPU execution has completed. */
        void complete();
    private:
        VKDevice &mDevice;
        eastl::intrusive_ptr<VKArgumentPagePool> mPool;
        eastl::vector<VKArgumentPage> mPages;
        eastl::vector<Arguments> mArguments;
        uint64_t mCursor = 0;
        uint64_t mReserved = 0;
        bool mSubmitted = false;
    };

    /** Owns the Vulkan Args page pool and lazily created shared Args descriptor table. */
    class GVM_RHI_TEST_API VKArgumentResources final
    {
    public:
        explicit VKArgumentResources(VKDevice &device);
        void createPagePool();
        [[nodiscard]] const eastl::intrusive_ptr<VKArgumentPagePool> &getPagePool() const;
        [[nodiscard]] VKArgumentTable &getOrCreateTable();
        void setTableCapacitiesForTesting(uint32_t sampledImages, uint32_t storageImages, uint32_t samplers);
        [[nodiscard]] const VKArgumentTableCapacities &getTableCapacities() const;
        void setBudget(uint64_t bytes);
        [[nodiscard]] ArgumentMemoryStatistics statistics() const;
        void destroyFreePages();
        void destroyTable();

    private:
        VKDevice &mDevice;
        eastl::intrusive_ptr<VKArgumentPagePool> mPagePool;
        Mutex mTableMutex;
        eastl::intrusive_ptr<VKArgumentTable> mTable;
        VKArgumentTableCapacities mTableCapacities{};
    };

    /** Keeps the internal eight-byte root compatible across all directly supported shader stages. */
    inline constexpr vk::ShaderStageFlags ArgumentShaderStages = vk::ShaderStageFlagBits::eVertex |
        vk::ShaderStageFlagBits::eFragment | vk::ShaderStageFlagBits::eCompute;
}
