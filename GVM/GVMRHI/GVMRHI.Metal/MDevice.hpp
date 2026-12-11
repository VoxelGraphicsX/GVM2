#pragma once
#include "MDefines.hpp"
#include "MArguments.hpp"
#include "MUtilShaders/MIndirectBufferConvertShaderExecutor.hpp"
#include <GVMRHI/GVMRHI.hpp>
#include <GVMRHI/Private/BufferCopyMultipleRegionExecutor.hpp>
#include <GVMRHI/Private/DeviceObjectCache.hpp>
#include <GVMRHI/Private/FullscreenTextureExecutor.hpp>
#include <GVMRHI/Private/ResourceSnapshotTracker.hpp>
#include <EASTL/shared_ptr.h>
#include <EASTL/unique_ptr.h>
#include <EASTL/vector.h>
#include <Metal/Metal.hpp>
#include <dispatch/dispatch.h>
#include <atomic>
#include <condition_variable>
#include <mutex>

namespace GVM::RHI::Metal
{
    /** Tracks in-flight Metal command-buffer completion handlers so teardown waits until every callback finishes. */
    struct MCompletionHandlerTracker final
    {
        std::mutex mutex;
        std::condition_variable cv;
        uint64_t pending = 0u;

        void begin() noexcept;
        void end() noexcept;
        void waitUntilIdle() noexcept;
    };

    class GVM_RHI_TEST_API MDevice final : public DeviceImpl
    {
    public:
        static constexpr uint32_t MAX_FRAME_COUNT = 3;

        MDevice();
        ~MDevice() override;
        void init(MInstance *instance);
        Queue getMainQueue() const override;
        Queue getQueue(const QueueDescriptor &descriptor) override;
        TimestampQuerySupport getTimestampQuerySupport() const override;
        PassCounterQuerySupport getPassCounterQuerySupport() const override;
        DeviceMemoryProperties getMemoryProperties() const override;
        Texture wrapNativeTexture(MTL::Texture &nativeTexture, TextureUsageFlags usage, const eastl::string &label);
        DeviceMemoryBudget getMemoryBudget() const override;
        DiagnosticsResourceSnapshot getDiagnosticsResourceSnapshot() const override;
        eastl::vector<uint8_t> getPipelineCacheData() const override;
        Buffer createBuffer(const BufferDescriptor &descriptor) override;
        QuerySet createQuerySet(const QuerySetDescriptor &descriptor) override;
        Texture createTexture(const TextureDescriptor &descriptor) override;
        ShaderModule createShaderModule(const ShaderModuleDescriptor &descriptor) override;
        ComputePipeline createComputePipeline(const ComputePipelineDescriptor &descriptor) override;
        RenderPipeline createRenderPipeline(const RenderPipelineDescriptor &descriptor) override;
        BindGroupLayout createBindGroupLayout(const BindGroupLayoutDescriptor &descriptor) override;
        PipelineLayout createPipelineLayout(const PipelineLayoutDescriptor &descriptor) override;
        BindGroup createBindGroup(const BindGroupDescriptor &descriptor) override;
        Arguments createArguments(const ArgumentsDescriptor &descriptor) override;
        void setArgumentMemoryBudget(uint64_t bytes) override;
        ArgumentMemoryStatistics getArgumentMemoryStatistics() const override;
        const eastl::intrusive_ptr<MArgumentPagePool> &getArgumentPagePool() const;
        Sampler createSampler(const SamplerDescriptor &descriptor) override;
        Logger getLogger() const override;
        void destroy() override;
        [[nodiscard]] Private::ResourceSnapshotTracker &getResourceSnapshotTracker() noexcept;
        [[nodiscard]] const eastl::shared_ptr<MCompletionHandlerTracker> &getCompletionHandlerTracker() const;
        const dispatch_semaphore_t &getFrameSemaphore() const;
        MTL::Device *getNativeDevice() const;
        MTL::ArgumentBuffersTier getArgumentBuffersTier() const;
        uint32_t getMaxIndirectCountDraws() const;
        MQueue *getMainQueueImpl() const;
        /** Returns a process-unique identifier for same-device validation. */
        uint64_t getDeviceId() const noexcept;
        MIndirectBufferConvertShaderExecutor getIndirectIndexedRenderCommandConvertShaderExecutor() const;
        [[nodiscard]] Private::FullscreenTextureExecutor &getFullscreenTextureExecutor();
        [[nodiscard]] Private::BufferCopyMultipleRegionResources getOrCreateBufferCopyMultipleRegionResources();
        void ensureUsable(const char *apiName) const;
        [[nodiscard]] Private::DeviceObjectCache &getObjectCache();
        void attachResidencySetToQueue(MTL::CommandQueue *queue);
        void detachResidencySetFromQueue(MTL::CommandQueue *queue);
        void registerResidentAllocation(const MTL::Allocation *allocation);
        void unregisterResidentAllocation(const MTL::Allocation *allocation);
        void flushResidencySetIfNeeded();

    private:
        /** Lazily creates one auxiliary Metal queue slot under mQueueMutex, or marks it unavailable. */
        MQueue *getOrCreateSecondaryQueue(eastl::unique_ptr<MQueue> &slot, bool &unavailable, const char *name);

        uint32_t mMaxIndirectCountDraws = UINT32_MAX;
        eastl::intrusive_ptr<MArgumentPagePool> mArgumentPagePool;
        MInstance *mInstance = nullptr;
        MTL::Device *mNativeDevice = nullptr;
        MTL::ArgumentBuffersTier mArgumentBuffersTier = MTL::ArgumentBuffersTier1;
        MTL::CounterSet *mTimestampCounterSet = nullptr;
        MTL::CounterSet *mStageUtilizationCounterSet = nullptr;
        MTL::CounterSet *mStatisticCounterSet = nullptr;
        TimestampQuerySupport mTimestampQuerySupport = {};
        PassCounterQuerySupport mPassCounterQuerySupport = {};
        DeviceMemoryProperties mMemoryProperties = {};
        eastl::unique_ptr<MQueue> mMainQueue;
        eastl::unique_ptr<MQueue> mComputeQueue;
        eastl::unique_ptr<MQueue> mTransferQueue;
        std::mutex mQueueMutex;
        bool mComputeUnavailable = false;
        bool mTransferUnavailable = false;
        Logger mLogger;
        uint64_t mDeviceId = 0;
        dispatch_semaphore_t mFrameSemaphore = nullptr;
        MIndirectBufferConvertShaderExecutor mIndirectIndexedRenderCommandConvertShaderExecutor = nullptr;
        Private::FullscreenTextureExecutor mFullscreenTextureExecutor;
        mutable std::mutex mBufferCopyResourcesMutex;
        Private::BufferCopyMultipleRegionResources mBufferCopyResources;
        Private::DeviceObjectCache mObjectCache;
        mutable std::mutex mResidencyMutex;
        MTL::ResidencySet *mResidencySet = nullptr;
        std::atomic<uint64_t> mResidencyDirtyGen{0};
        std::atomic<uint64_t> mResidencyCommittedGen{0};
        eastl::shared_ptr<MCompletionHandlerTracker> mCompletionHandlerTracker = eastl::make_shared<MCompletionHandlerTracker>();
        Private::ResourceSnapshotTracker mResourceSnapshotTracker;
        std::atomic<bool> mDestroyed{false};
    };
} // namespace GVM::RHI::Metal
