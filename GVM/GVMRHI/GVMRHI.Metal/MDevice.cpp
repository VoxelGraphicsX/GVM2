#include "MDevice.hpp"
#include "MBindGroup.hpp"
#include "MBuffer.hpp"
#include "MComputePipeline.hpp"
#include "MInstance.hpp"
#include "MQuerySet.hpp"
#include "MQueue.hpp"
#include "MRenderPipeline.hpp"
#include "MTexture.hpp"
#include "MUtilShaders/MUtilShaders.hpp"
#include <GVMRHI/Private/GEnumUtils.hpp>
#include <EASTL/make_intrusive.h>
#include <TargetConditionals.h>

namespace GVM::RHI::Metal
{
    namespace
    {
        /** Creates and initializes one uncached Metal RHI handle after checking device usability. */
        template <typename ImplT, typename HandleT, typename DescT>
        HandleT createMetalHandle(MDevice *device, const char *apiName, const DescT &descriptor)
        {
            device->ensureUsable(apiName);
            auto obj = eastl::make_intrusive<ImplT>();
            obj->init(device, descriptor);
            return HandleT(obj);
        }
        MTL::CounterSet *findRetainedCounterSet(MTL::Device *device, NS::String *name)
        {
            if (device == nullptr || name == nullptr)
            {
                return nullptr;
            }
            NS::Array *sets = device->counterSets();
            const NS::UInteger count = sets != nullptr ? sets->count() : 0u;
            for (NS::UInteger i = 0u; i < count; ++i)
            {
                auto *set = sets->object<MTL::CounterSet>(i);
                if (set != nullptr && set->name() != nullptr && set->name()->isEqualToString(name))
                {
                    return set->retain();
                }
            }
            return nullptr;
        }

        template <typename ImplT, typename HandleT, typename DescT>
        HandleT createCachedMetalObject(MDevice *device, Private::DeviceObjectCache &cache, const char *apiName, const DescT &descriptor)
        {
            device->ensureUsable(apiName);
            return cache.getOrCreate(descriptor, [&]()
            {
                auto obj = eastl::make_intrusive<ImplT>();
                obj->init(device, descriptor);
                return HandleT(obj);
            });
        }

        void releaseCounterSet(MTL::CounterSet *&set) noexcept
        {
            if (set != nullptr)
            {
                set->release();
                set = nullptr;
            }
        }
        std::atomic<uint64_t> gNextMetalDeviceId{1u};
    } // namespace

    void MCompletionHandlerTracker::begin() noexcept
    {
        std::lock_guard<std::mutex> lock(mutex);
        ++pending;
    }

    void MCompletionHandlerTracker::end() noexcept
    {
        bool notify = false;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (pending > 0u)
            {
                --pending;
                notify = (pending == 0u);
            }
        }
        if (notify)
        {
            cv.notify_all();
        }
    }

    void MCompletionHandlerTracker::waitUntilIdle() noexcept
    {
        std::unique_lock<std::mutex> lock(mutex);
        while (pending != 0u)
        {
            cv.wait(lock);
        }
    }

    MDevice::MDevice()
        : mDeviceId(gNextMetalDeviceId.fetch_add(1u, std::memory_order_relaxed))
    {
        mArgumentPagePool = eastl::make_intrusive<MArgumentPagePool>(*this);
    }

    MDevice::~MDevice() { destroy(); }

    void MDevice::init(MInstance *instance)
    {
        const auto autoreleasePool = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
        mInstance = instance;
        mLogger = instance->getLogger();
        mNativeDevice = MTL::CreateSystemDefaultDevice();
#if TARGET_OS_OSX
        if (mNativeDevice == nullptr)
        {
            if (NS::Array *devices = MTL::CopyAllDevices())
            {
                for (NS::UInteger i = 0u; i < devices->count(); ++i)
                {
                    if (auto *candidate = devices->object<MTL::Device>(i))
                    {
                        mNativeDevice = candidate->retain();
                        break;
                    }
                }
                devices->release();
            }
        }
#endif
        GVM_REQUIRE(mNativeDevice != nullptr, "MDevice::init failed to acquire a native Metal device.");
        mArgumentBuffersTier = mNativeDevice->argumentBuffersSupport();
        mMaxIndirectCountDraws = !mNativeDevice->supportsFamily(MTL::GPUFamilyApple1) && mNativeDevice->supportsFamily(MTL::GPUFamilyMac2) ? 16384u : UINT32_MAX;
        mMemoryProperties.unifiedMemory = mNativeDevice->hasUnifiedMemory() ? True : False;
        mTimestampCounterSet = findRetainedCounterSet(mNativeDevice, MTL::CommonCounterSetTimestamp);
        mStageUtilizationCounterSet = findRetainedCounterSet(mNativeDevice, MTL::CommonCounterSetStageUtilization);
        mStatisticCounterSet = findRetainedCounterSet(mNativeDevice, MTL::CommonCounterSetStatistic);

        const bool stageCounters = mNativeDevice->supportsCounterSampling(MTL::CounterSamplingPointAtStageBoundary);
        const Bool tsSupported = (mTimestampCounterSet != nullptr && stageCounters) ? True : False;
        mTimestampQuerySupport = {tsSupported, tsSupported ? 64u : 0u, 1.0, tsSupported};
        const Bool pcSupported = (mStageUtilizationCounterSet != nullptr && mStatisticCounterSet != nullptr && stageCounters) ? True : False;
        mPassCounterQuerySupport = {
            pcSupported, "metal", False, True,
            pcSupported ? "" : "Metal device does not expose stage utilization/statistic counter sets with stage-boundary sampling.",
        };

        mDestroyed = false;
        mCompletionHandlerTracker = eastl::make_shared<MCompletionHandlerTracker>();
        mFrameSemaphore = dispatch_semaphore_create(MAX_FRAME_COUNT);

        const auto residencyDesc = NS::TransferPtr(MTL::ResidencySetDescriptor::alloc()->init());
        GVM_REQUIRE(residencyDesc.get() != nullptr, "MDevice::init failed to allocate MTLResidencySetDescriptor.");
        residencyDesc->setLabel(NS::String::string("GVM_BindlessResidencySet", NS::UTF8StringEncoding));
        residencyDesc->setInitialCapacity(256u);
        NS::Error *residencyError = nullptr;
        mResidencySet = mNativeDevice->newResidencySet(residencyDesc.get(), &residencyError);
        if (mResidencySet == nullptr)
        {
            eastl::string message = "MDevice::init failed to create Metal residency set";
            if (residencyError != nullptr && residencyError->localizedDescription() != nullptr)
            {
                message += ": ";
                message += residencyError->localizedDescription()->utf8String();
            }
            GVM_FATAL(message.c_str());
        }
        mResidencySet->requestResidency();

        auto mainQueue = eastl::make_unique<MQueue>();
        mainQueue->init(this, "MainQueue");
        mMainQueue = eastl::move(mainQueue);

        mIndirectIndexedRenderCommandConvertShaderExecutor = eastl::make_intrusive<MIndirectBufferConvertShaderExecutorImpl>();
        mIndirectIndexedRenderCommandConvertShaderExecutor->init(this, {});
        const ShaderModule vs = createShaderModule({"FullscreenTextureVertexShader", getFullscreenTextureVertexShader(), {}, {}});
        const ShaderModule fs = createShaderModule({"FullscreenTextureFragmentShader", getFullscreenTextureFragmentShader(), {}, {}});
        mFullscreenTextureExecutor.init(*this, {vs, "vertexMain", fs, "fragmentMain", fs, "fragmentMainFlipped"});
    }

    MQueue *MDevice::getOrCreateSecondaryQueue(eastl::unique_ptr<MQueue> &slot, bool &unavailable, const char *name)
    {
        std::lock_guard lock(mQueueMutex);
        if (mDestroyed.load(std::memory_order_acquire) || mNativeDevice == nullptr)
        {
            return nullptr;
        }
        if (slot == nullptr && !unavailable)
        {
            uint32_t maxCmdBuffers = MQueue::DefaultMaxCommandBufferCount;
            auto native = NS::TransferPtr(mNativeDevice->newCommandQueue(maxCmdBuffers));
            if (!native)
            {
                maxCmdBuffers = 64u;
                native = NS::TransferPtr(mNativeDevice->newCommandQueue());
            }
            if (native)
            {
                auto candidate = eastl::make_unique<MQueue>();
                candidate->init(this, name, native.get(), maxCmdBuffers);
                slot = eastl::move(candidate);
            }
            else
            {
                unavailable = true;
            }
        }
        return slot.get();
    }

    Queue MDevice::getQueue(const QueueDescriptor &descriptor)
    {
        ensureUsable("MDevice::getQueue");
        if (descriptor.index != 0u)
        {
            return DeviceImpl::getQueue(descriptor);
        }
        if (descriptor.prefer == QueuePreference::Transfer)
        {
            if (MQueue *q = getOrCreateSecondaryQueue(mTransferQueue, mTransferUnavailable, "TransferQueue"))
            {
                return q;
            }
            return getQueue({.prefer = QueuePreference::Compute});
        }
        if (descriptor.prefer == QueuePreference::Compute)
        {
            if (MQueue *q = getOrCreateSecondaryQueue(mComputeQueue, mComputeUnavailable, "ComputeQueue"))
            {
                return q;
            }
            return getMainQueue();
        }
        return DeviceImpl::getQueue(descriptor);
    }

    Queue MDevice::getMainQueue() const { return mMainQueue.get(); }

    TimestampQuerySupport MDevice::getTimestampQuerySupport() const { return mTimestampQuerySupport; }
    PassCounterQuerySupport MDevice::getPassCounterQuerySupport() const { return mPassCounterQuerySupport; }
    DeviceMemoryProperties MDevice::getMemoryProperties() const { return mMemoryProperties; }
    eastl::vector<uint8_t> MDevice::getPipelineCacheData() const { return {}; }
    ArgumentMemoryStatistics MDevice::getArgumentMemoryStatistics() const { return mArgumentPagePool->statistics(); }
    const eastl::intrusive_ptr<MArgumentPagePool> &MDevice::getArgumentPagePool() const { return mArgumentPagePool; }
    Private::ResourceSnapshotTracker &MDevice::getResourceSnapshotTracker() noexcept { return mResourceSnapshotTracker; }
    const eastl::shared_ptr<MCompletionHandlerTracker> &MDevice::getCompletionHandlerTracker() const { return mCompletionHandlerTracker; }
    const dispatch_semaphore_t &MDevice::getFrameSemaphore() const { return mFrameSemaphore; }
    MTL::Device *MDevice::getNativeDevice() const { return mNativeDevice; }
    MTL::ArgumentBuffersTier MDevice::getArgumentBuffersTier() const { return mArgumentBuffersTier; }
    uint32_t MDevice::getMaxIndirectCountDraws() const { return mMaxIndirectCountDraws; }
    MQueue *MDevice::getMainQueueImpl() const { return mMainQueue.get(); }
    uint64_t MDevice::getDeviceId() const noexcept { return mDeviceId; }
    Logger MDevice::getLogger() const { return mLogger; }
    MIndirectBufferConvertShaderExecutor MDevice::getIndirectIndexedRenderCommandConvertShaderExecutor() const { return mIndirectIndexedRenderCommandConvertShaderExecutor; }
    Private::FullscreenTextureExecutor &MDevice::getFullscreenTextureExecutor() { return mFullscreenTextureExecutor; }
    Private::DeviceObjectCache &MDevice::getObjectCache() { return mObjectCache; }
    void MDevice::setArgumentMemoryBudget(uint64_t bytes) { mArgumentPagePool->setLimit(bytes); }

    DeviceMemoryBudget MDevice::getMemoryBudget() const
    {
        ensureUsable("MDevice::getMemoryBudget");
        return {{{mNativeDevice->recommendedMaxWorkingSetSize(), mNativeDevice->currentAllocatedSize(), True}}, True};
    }

    DiagnosticsResourceSnapshot MDevice::getDiagnosticsResourceSnapshot() const
    {
        return mResourceSnapshotTracker.snapshot();
    }

    void MDevice::ensureUsable(const char *) const
    {
        GVM_REQUIRE(!mDestroyed.load(std::memory_order_acquire) && mNativeDevice != nullptr,
            "Metal device API called on a destroyed Metal device.");
    }

    Buffer MDevice::createBuffer(const BufferDescriptor &d) { return createMetalHandle<MBuffer, Buffer>(this, "MDevice::createBuffer", d); }

    QuerySet MDevice::createQuerySet(const QuerySetDescriptor &descriptor)
    {
        ensureUsable("MDevice::createQuerySet");
        auto querySet = eastl::make_intrusive<MQuerySet>();
        MTL::CounterSet *set = descriptor.type == QueryType::Timestamp ? mTimestampCounterSet
            : (descriptor.type == QueryType::PassCounterStageUtilization ? mStageUtilizationCounterSet
                : (descriptor.type == QueryType::PassCounterStatistic ? mStatisticCounterSet : nullptr));
        querySet->init(this, descriptor, set);
        return querySet;
    }

    Texture MDevice::createTexture(const TextureDescriptor &d) { return createMetalHandle<MTexture, Texture>(this, "MDevice::createTexture", d); }

    Texture MDevice::wrapNativeTexture(MTL::Texture &nativeTexture, TextureUsageFlags usage, const eastl::string &label)
    {
        ensureUsable("MDevice::wrapNativeTexture");
        auto texture = eastl::make_intrusive<MTexture>();
        texture->initWithNativeTexture(this, &nativeTexture, usage, label);
        return texture;
    }

    ShaderModule MDevice::createShaderModule(const ShaderModuleDescriptor &d) { return createCachedMetalObject<MShaderModule, ShaderModule>(this, mObjectCache, "MDevice::createShaderModule", d); }
    ComputePipeline MDevice::createComputePipeline(const ComputePipelineDescriptor &d) { return createCachedMetalObject<MComputePipeline, ComputePipeline>(this, mObjectCache, "MDevice::createComputePipeline", d); }
    RenderPipeline MDevice::createRenderPipeline(const RenderPipelineDescriptor &d) { return createCachedMetalObject<MRenderPipeline, RenderPipeline>(this, mObjectCache, "MDevice::createRenderPipeline", d); }
    BindGroupLayout MDevice::createBindGroupLayout(const BindGroupLayoutDescriptor &d) { return createCachedMetalObject<MBindGroupLayout, BindGroupLayout>(this, mObjectCache, "MDevice::createBindGroupLayout", d); }
    PipelineLayout MDevice::createPipelineLayout(const PipelineLayoutDescriptor &d) { return createCachedMetalObject<MPipelineLayout, PipelineLayout>(this, mObjectCache, "MDevice::createPipelineLayout", d); }
    BindGroup MDevice::createBindGroup(const BindGroupDescriptor &d) { return createMetalHandle<MBindGroup, BindGroup>(this, "MDevice::createBindGroup", d); }
    Sampler MDevice::createSampler(const SamplerDescriptor &d) { return createMetalHandle<MSampler, Sampler>(this, "MDevice::createSampler", d); }

    Arguments MDevice::createArguments(const ArgumentsDescriptor &descriptor)
    {
        ensureUsable("MDevice::createArguments");
        auto snapshot = eastl::make_intrusive<MArguments>();
        snapshot->init(*this, descriptor);
        return snapshot;
    }

    void MDevice::destroy()
    {
        if (mDestroyed.exchange(true, std::memory_order_acq_rel))
        {
            return;
        }
        eastl::unique_ptr<MQueue> transferQueueToDestroy;
        eastl::unique_ptr<MQueue> computeQueueToDestroy;
        eastl::unique_ptr<MQueue> mainQueueToDestroy;
        {
            std::lock_guard lock(mQueueMutex);
            transferQueueToDestroy = eastl::move(mTransferQueue);
            computeQueueToDestroy = eastl::move(mComputeQueue);
            mainQueueToDestroy = eastl::move(mMainQueue);
        }
        for (eastl::unique_ptr<MQueue> *slot : {&transferQueueToDestroy, &computeQueueToDestroy, &mainQueueToDestroy})
        {
            if (*slot != nullptr)
            {
                (*slot)->destroy();
                slot->reset();
            }
        }
        if (mCompletionHandlerTracker)
        {
            mCompletionHandlerTracker->waitUntilIdle();
        }
        mIndirectIndexedRenderCommandConvertShaderExecutor = nullptr;
        {
            Private::BufferCopyMultipleRegionResources releasedCopy;
            std::lock_guard<std::mutex> lock(mBufferCopyResourcesMutex);
            eastl::swap(mBufferCopyResources, releasedCopy);
        }
        mFullscreenTextureExecutor.reset();
        mObjectCache.clear();
        if (mArgumentPagePool != nullptr)
        {
            mArgumentPagePool->destroyFreePages();
        }
        GVM_REQUIRE(mResourceSnapshotTracker.liveCount() == 0u,
            "MDevice::destroy called while RHI buffers or textures are still alive; release all device resources before destroying the instance.");
        {
            std::lock_guard lock(mResidencyMutex);
            if (mResidencySet != nullptr)
            {
                mResidencySet->endResidency();
                mResidencySet->removeAllAllocations();
                mResidencySet->release();
                mResidencySet = nullptr;
            }
            mResidencyCommittedGen.store(mResidencyDirtyGen.load(std::memory_order_relaxed), std::memory_order_release);
        }
        releaseCounterSet(mTimestampCounterSet);
        releaseCounterSet(mStageUtilizationCounterSet);
        releaseCounterSet(mStatisticCounterSet);
        if (mNativeDevice != nullptr)
        {
            mNativeDevice->release();
            mNativeDevice = nullptr;
        }
        if (mFrameSemaphore != nullptr)
        {
            dispatch_release(mFrameSemaphore);
            mFrameSemaphore = nullptr;
        }
        RHI::flushLogger(mLogger);
        mLogger = nullptr;
        mInstance = nullptr;
    }

    void MDevice::attachResidencySetToQueue(MTL::CommandQueue *queue)
    {
        std::lock_guard lock(mResidencyMutex);
        if (queue != nullptr && mResidencySet != nullptr)
        {
            queue->addResidencySet(mResidencySet);
        }
    }

    void MDevice::detachResidencySetFromQueue(MTL::CommandQueue *queue)
    {
        std::lock_guard lock(mResidencyMutex);
        if (queue != nullptr && mResidencySet != nullptr)
        {
            queue->removeResidencySet(mResidencySet);
        }
    }

    void MDevice::registerResidentAllocation(const MTL::Allocation *allocation)
    {
        std::lock_guard lock(mResidencyMutex);
        if (allocation != nullptr && mResidencySet != nullptr)
        {
            mResidencySet->addAllocation(allocation);
            mResidencyDirtyGen.fetch_add(1u, std::memory_order_release);
        }
    }

    void MDevice::unregisterResidentAllocation(const MTL::Allocation *allocation)
    {
        std::lock_guard lock(mResidencyMutex);
        if (allocation != nullptr && mResidencySet != nullptr)
        {
            mResidencySet->removeAllocation(allocation);
            mResidencyDirtyGen.fetch_add(1u, std::memory_order_release);
        }
    }

    void MDevice::flushResidencySetIfNeeded()
    {
        if (mResidencyCommittedGen.load(std::memory_order_acquire) >= mResidencyDirtyGen.load(std::memory_order_acquire))
        {
            return;
        }
        std::lock_guard lock(mResidencyMutex);
        const uint64_t dirty = mResidencyDirtyGen.load(std::memory_order_relaxed);
        if (mResidencySet != nullptr && mResidencyCommittedGen.load(std::memory_order_relaxed) < dirty)
        {
            mResidencySet->commit();
            mResidencyCommittedGen.store(dirty, std::memory_order_release);
        }
    }

    Private::BufferCopyMultipleRegionResources MDevice::getOrCreateBufferCopyMultipleRegionResources()
    {
        ensureUsable("MDevice::getOrCreateBufferCopyMultipleRegionResources");
        {
            std::lock_guard<std::mutex> lock(mBufferCopyResourcesMutex);
            if (mBufferCopyResources.pipeline != nullptr)
            {
                return mBufferCopyResources;
            }
        }
        static const ShaderModuleDescriptor copyShader = {"BufferCopyMultipleRegionShader", getCopyBufferToBufferMultipleRegion(), {}, {}};
        auto created = Private::createBufferCopyMultipleRegionResources(*this, {&copyShader, "executeCopyBufferCommands"});
        std::lock_guard<std::mutex> lock(mBufferCopyResourcesMutex);
        if (mBufferCopyResources.pipeline == nullptr && !mDestroyed.load(std::memory_order_acquire))
        {
            mBufferCopyResources = created;
        }
        return mBufferCopyResources.pipeline != nullptr ? mBufferCopyResources : created;
    }
} // namespace GVM::RHI::Metal
