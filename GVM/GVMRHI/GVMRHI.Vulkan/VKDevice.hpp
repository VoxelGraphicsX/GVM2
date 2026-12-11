#pragma once

#include "VKCommon.hpp"
#include "VKDeviceCapabilities.hpp"
#include "VKDiagnostics.hpp"
#include "VKArguments.hpp"
#include "VKDescriptorManager.hpp"
#include "VKSwapchain.hpp"
#include "VKRenderPassFramebufferCache.hpp"
#include "VKResourceStateDB.hpp"
#include "VKQueueSelection.hpp"
#include "VKSubmissionTimeline.hpp"
#include <GVMRHI/Private/BufferCopyMultipleRegionExecutor.hpp>
#include <GVMRHI/Private/FullscreenTextureExecutor.hpp>
#include <GVMRHI/Private/ResourceSnapshotTracker.hpp>

#include <GVMRHI/Private/DeviceObjectCache.hpp>
#include "Private/GVMRHIDefines.hpp"

#include <EASTL/atomic.h>
#include <EASTL/array.h>
#include <EASTL/span.h>
#include <EASTL/unique_ptr.h>
#include <EASTL/vector.h>

#include <cstdint>
#include <EASTL/shared_ptr.h>

namespace GVM::RHI::Vulkan
{
    /** Owns the device's VkPipelineCache and its versioned/device-validated serialized representation. */
    class VKPipelineCache final
    {
    public:
        void init(vk::Device device, const vk::PhysicalDeviceProperties &properties, eastl::span<const uint8_t> initialData);
        void destroy();
        [[nodiscard]] vk::PipelineCache getNativePipelineCache() const;
        [[nodiscard]] eastl::vector<uint8_t> serialize() const;
        [[nodiscard]] bool loadedInitialData() const;

    private:
        vk::Device mDevice = nullptr;
        vk::PhysicalDeviceProperties mProperties = {};
        vk::UniquePipelineCache mPipelineCache;
        bool mLoadedInitialData = false;
    };
    class GVM_RHI_TEST_API VKDevice final : public DeviceImpl
    {
    public:
        VKDevice();
        /// Tears down remaining Vulkan resources idempotently if destroy() was not yet called.
        ~VKDevice() override;

        void init(VKInstance *instance);

        Queue getMainQueue() const override;
        /// Returns a stable compatible queue; unsupported indices and diagnostics presentation alias the main queue.
        Queue getQueue(const QueueDescriptor &descriptor) override;
        /// Returns the number of distinct native queues, including auxiliary queues hidden by testing overrides.
        uint32_t queueCount() const;
        /// Returns the native queue owning a stable backend timeline index; aliases never receive another index.
        VKQueue &queue(uint32_t index) const;
        /// Orders device-wide resource history transactions and native queue submissions.
        std::recursive_mutex &submissionMutex();
        /// Lists distinct selected families for private argument pages shared across reusable encoders.
        eastl::vector<uint32_t> queueFamilyIndices() const;
        /// Selects the single-queue fallback in isolated tests before constructing a graph runtime.
        void useSingleQueueForTesting();
        TimestampQuerySupport getTimestampQuerySupport() const override;
        PassCounterQuerySupport getPassCounterQuerySupport() const override;
        /// Returns Vulkan memory topology inferred from the selected physical device memory types.
        DeviceMemoryProperties getMemoryProperties() const override;
        /** Returns the current per-heap budget and usage; reportedByDriver reflects VK_EXT_memory_budget. */
        DeviceMemoryBudget getMemoryBudget() const override;
        /// Returns a snapshot of live Vulkan buffers and textures for runtime diagnostics display.
        DiagnosticsResourceSnapshot getDiagnosticsResourceSnapshot() const override;
        /// Returns the VkPipelineCache contents with the GVM header for the caller to persist.
        eastl::vector<uint8_t> getPipelineCacheData() const override;
        /// Returns the native pipeline cache every Vulkan pipeline creation call must use.
        [[nodiscard]] vk::PipelineCache getNativePipelineCache() const;
        Buffer createBuffer(const BufferDescriptor &descriptor) override;
        QuerySet createQuerySet(const QuerySetDescriptor &descriptor) override;
        Texture createTexture(const TextureDescriptor &descriptor) override;
        Texture createSwapchainImageTexture(const TextureDescriptor &descriptor, vk::Image image);
        ComputePipeline createComputePipeline(const ComputePipelineDescriptor &descriptor) override;
        RenderPipeline createRenderPipeline(const RenderPipelineDescriptor &descriptor) override;
        ShaderModule createShaderModule(const ShaderModuleDescriptor &descriptor) override;
        BindGroupLayout createBindGroupLayout(const BindGroupLayoutDescriptor &descriptor) override;
        PipelineLayout createPipelineLayout(const PipelineLayoutDescriptor &descriptor) override;
        BindGroup createBindGroup(const BindGroupDescriptor &descriptor) override;
        /** Creates an immutable Args snapshot, retaining its reachable native allocations immediately. */
        Arguments createArguments(const ArgumentsDescriptor &descriptor) override;
        /** Sets the parameter-page byte limit; nonzero; may change at any time and applies to later page allocations. */
        void setArgumentMemoryBudget(uint64_t bytes) override;
        /** Returns current Args snapshot and parameter-page usage. */
        ArgumentMemoryStatistics getArgumentMemoryStatistics() const override { return mArgumentResources.statistics(); }
        /** Returns the owner of the Args page pool and shared descriptor table. */
        [[nodiscard]] VKArgumentResources &getArgumentResources();
        Sampler createSampler(const SamplerDescriptor &descriptor) override;

        Logger getLogger() const override;
        void destroy() override;
        [[nodiscard]] bool isDestroyed() const noexcept { return mDestroyed.load(eastl::memory_order_acquire); }

        [[nodiscard]] vk::Device getNativeDevice() const;
        /** Names a native Vulkan object for debuggers when VK_EXT_debug_utils is enabled; a no-op otherwise. */
        void setDebugObjectName(vk::ObjectType type, uint64_t handle, const char *name) const;
        [[nodiscard]] vk::PhysicalDevice getPhysicalDevice() const;
        /** Returns the device capability survey collected during initialization. */
        [[nodiscard]] const VKDeviceCapabilities &getCapabilities() const { return mCapabilities; }
        [[nodiscard]] VKInstance *getInstance() const;

        const eastl::shared_ptr<Internal::LogContext> &getLogContext() const;

        [[nodiscard]] VmaAllocator getAllocator() const;
        [[nodiscard]] VKQueue *getMainQueueImpl() const;
        /** Returns the lightweight live Buffer/Texture tracker for diagnostics snapshots. */
        [[nodiscard]] Private::ResourceSnapshotTracker &getResourceSnapshotTracker() noexcept;
        /// Returns the device-owned resource history; mutations currently require the canonical queue submission lock.
        [[nodiscard]] VKResourceStateDB &getResourceStateDB();
        /// Returns the device-owned resource history for backend queries.
        [[nodiscard]] const VKResourceStateDB &getResourceStateDB() const;
        /** Terminates via GVM_REQUIRE when the device is destroyed or has no native device. */
        void ensureAlive(const char *apiName) const;
        /** Terminates via GVM_REQUIRE when the device is destroyed or unusable. */
        void ensureUsable(const char *apiName) const;
        /** Returns a process-unique identifier for same-device validation. */
        [[nodiscard]] uint64_t getDeviceId() const noexcept;
        [[nodiscard]] VKPresentManager &getPresentManager();
        [[nodiscard]] const VKPresentManager &getPresentManager() const;
        /** Returns the shared device-object cache so queues can release unreferenced entries after submit. */
        [[nodiscard]] Private::DeviceObjectCache &getObjectCache() { return mObjectCache; }

        vk::DescriptorSet allocateDescriptorSet(
            vk::DescriptorSetLayout layout,
            const eastl::vector<vk::DescriptorPoolSize> &poolSizesPerSet,
            vk::DescriptorPoolCreateFlags poolFlags,
            vk::DescriptorPool &owningPool);
        void freeDescriptorSet(vk::DescriptorPool pool, vk::DescriptorSet descriptorSet);
        /** Returns the device-wide empty descriptor set layout used for skipped bind-group slots. */
        [[nodiscard]] vk::DescriptorSetLayout getEmptyDescriptorSetLayout() const;
        /** Returns the render-pass/framebuffer cache that owns its own lock. */
        [[nodiscard]] VKRenderPassFramebufferCache &getRenderPassFramebufferCache();
        using FramebufferOwner = VKRenderPassFramebufferCache::FramebufferOwner;
        using FramebufferHandle = VKRenderPassFramebufferCache::FramebufferHandle;

        [[nodiscard]] Private::FullscreenTextureExecutor &getFullscreenTextureExecutor();
        /** Returns the device-retained pipeline resources for copyBufferToBufferMultipleRegion, initializing lazily. */
        [[nodiscard]] Private::BufferCopyMultipleRegionResources getOrCreateBufferCopyMultipleRegionResources();
        HostTimeline createHostTimeline() override;

    private:
        /** Surveys instance physical devices and records the selected device's capabilities. */
        void selectAndSurveyPhysicalDevice();
        /** Builds the feature chain, creates the logical device, and loads device-level function pointers. */
        void createNativeDevice();
        /** Creates the VMA allocator used by every device allocation. */
        void createVulkanMemoryAllocator();
        /** Initializes the resource pools and device-side caches. */
        void initResourcePoolsAndCaches();
        /** Creates and initializes one optional secondary queue when its queue family selection is valid. */
        eastl::unique_ptr<VKQueue> createOptionalQueue(
            const VKQueueSelection &selection,
            const char *queueName,
            eastl::vector<VKQueue *> &createdQueues);
        /** Creates the device queues from the selected physical queue families. */
        void createDeviceQueues();
        /** Creates the internal fullscreen-texture pipeline used by swapchain presentation. */
        void initFullscreenTextureExecutor();
        /** Emits the device_init_end capability summary log. */
        void logDeviceInitEnd();

        VKInstance *mInstance = nullptr;
        eastl::shared_ptr<Internal::LogContext> mLogContext;
        Logger mLogger;
        VKDeviceCapabilities mCapabilities = {};
        vk::UniqueDevice mDevice;
        VmaAllocator mAllocator = nullptr;
        VKArgumentResources mArgumentResources{*this};
        eastl::unique_ptr<VKQueue> mMainQueue;
        eastl::unique_ptr<VKQueue> mComputeQueue;
        eastl::unique_ptr<VKQueue> mTransferQueue;
        eastl::array<VKQueueSelection, MaxDeviceQueues> mQueueSelections{};
        eastl::vector<VKQueue *> mQueues;
        bool mSingleQueueForTesting = false;
        Private::FullscreenTextureExecutor mFullscreenTextureExecutor;
        mutable std::mutex mBufferCopyResourcesMutex;
        Private::BufferCopyMultipleRegionResources mBufferCopyResources;
        VKPresentManager mPresentManager;
        std::recursive_mutex mSubmissionMutex;
        eastl::atomic<bool> mDestroyed{false};
        Private::ResourceSnapshotTracker mResourceSnapshotTracker;
        VKResourceStateDB mResourceStateDB;
        uint64_t mDeviceId = 0;
        mutable Mutex mDescriptorPoolMutex;
        VKDescriptorPoolStore mDescriptorPoolStore;
        VKPipelineCache mPipelineCache;
        VKRenderPassFramebufferCache mRenderPassFramebufferCache;
        vk::UniqueDescriptorSetLayout mEmptyDescriptorSetLayout;
        Private::DeviceObjectCache mObjectCache;
        std::mutex mHostTimelinesMutex;
        eastl::vector<eastl::weak_ptr<VKHostTimelineState>> mHostTimelines;
    };
} // namespace GVM::RHI::Vulkan
