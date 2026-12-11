#include "VKDevice.hpp"
#include "VKEnumUtils.hpp"

#include "VKBindGroup.hpp"
#include "VKBindingUtils.hpp"
#include "VKBuffer.hpp"
#include "VKBufferCopyMultipleRegionSpirv.hpp"
#include "VKDiagnostics.hpp"
#include "VKInstance.hpp"
#include "VKQuerySet.hpp"
#include "VKQueue.hpp"
#include "VKRenderPipeline.hpp"
#include "VKRenderToSwapchainShaders.hpp"
#include "VKTexture.hpp"

#include "Private/LoggingCore.hpp"
#include "Private/TimeUtils.hpp"

#include <GVMRHI/Private/GEnumUtils.hpp>

#include <EASTL/algorithm.h>
#include <EASTL/atomic.h>
#include <EASTL/make_intrusive.h>
#include <EASTL/string.h>
#include <EASTL/unique_ptr.h>
#include <EASTL/vector.h>

#include <cstdint>
#include <cstring>

namespace GVM::RHI::Vulkan
{
    namespace
    {
        constexpr eastl::string_view DeviceLogCategory = "gvmrhi.vulkan.device";
        constexpr uint32_t PipelineCacheMagic = 0x43505647u;
        constexpr uint32_t PipelineCacheFormatVersion = 1u;
        constexpr uint32_t PipelineCacheBackendId = static_cast<uint32_t>(GraphicsBackend::Vulkan);

        /** Fixed-size prefix written before the driver's VkPipelineCache payload. */
        struct PipelineCacheHeader
        {
            uint32_t magic = PipelineCacheMagic;
            uint32_t formatVersion = PipelineCacheFormatVersion;
            uint32_t backend = PipelineCacheBackendId;
            uint32_t vendorID = 0u;
            uint32_t deviceID = 0u;
            uint32_t driverVersion = 0u;
            uint8_t pipelineCacheUUID[VK_UUID_SIZE] = {};
            uint64_t payloadBytes = 0u;
        };

        /** Builds the pipeline cache header for a physical device and payload size. */
        PipelineCacheHeader makePipelineCacheHeader(const vk::PhysicalDeviceProperties &properties, uint64_t payloadBytes)
        {
            PipelineCacheHeader header;
            header.vendorID = properties.vendorID;
            header.deviceID = properties.deviceID;
            header.driverVersion = properties.driverVersion;
            std::memcpy(header.pipelineCacheUUID, properties.pipelineCacheUUID.data(), VK_UUID_SIZE);
            header.payloadBytes = payloadBytes;
            return header;
        }

        /** Returns the driver payload of data when its header matches properties, or an empty span otherwise. */
        eastl::span<const uint8_t> findCompatiblePipelineCachePayload(
            eastl::span<const uint8_t> data, const vk::PhysicalDeviceProperties &properties)
        {
            if (data.size() < sizeof(PipelineCacheHeader))
            {
                return {};
            }
            const PipelineCacheHeader expected = makePipelineCacheHeader(properties, data.size() - sizeof(PipelineCacheHeader));
            if (std::memcmp(data.data(), &expected, sizeof(expected)) != 0)
            {
                return {};
            }
            return data.subspan(sizeof(PipelineCacheHeader));
        }

        template <typename FeatureStruct>
        void appendFeatureChainStruct(void *&featureChainHead, FeatureStruct &featureStruct)
        {
            featureStruct.pNext = featureChainHead;
            featureChainHead = &featureStruct;
        }

        /** Allocates and initializes one Vulkan RHI object wrapped in its intrusive handle. */
        template <typename Handle, typename Impl, typename Descriptor>
        Handle createInitializedHandle(VKDevice &device, const Descriptor &descriptor)
        {
            Handle handle = new Impl();
            static_cast<Impl *>(handle.get())->init(device, descriptor);
            return handle;
        }
        eastl::atomic<uint64_t> gNextVulkanDeviceId{1u};
    } // namespace

    void VKPipelineCache::init(vk::Device device, const vk::PhysicalDeviceProperties &properties, eastl::span<const uint8_t> initialData)
    {
        mDevice = device;
        mProperties = properties;
        const eastl::span<const uint8_t> payload = findCompatiblePipelineCachePayload(initialData, properties);
        if (!payload.empty())
        {
            auto created = device.createPipelineCacheUnique(vk::PipelineCacheCreateInfo{{}, payload.size(), payload.data()});
            if (created.result == vk::Result::eSuccess)
            {
                mPipelineCache = std::move(created.value);
                mLoadedInitialData = true;
                return;
            }
        }
        mPipelineCache = vkUnwrap(device.createPipelineCacheUnique(vk::PipelineCacheCreateInfo{}), "vkCreatePipelineCache");
        mLoadedInitialData = false;
    }

    void VKPipelineCache::destroy() { mPipelineCache.reset(); mDevice = nullptr; mLoadedInitialData = false; }
    vk::PipelineCache VKPipelineCache::getNativePipelineCache() const { return mPipelineCache.get(); }
    bool VKPipelineCache::loadedInitialData() const { return mLoadedInitialData; }

    eastl::vector<uint8_t> VKPipelineCache::serialize() const
    {
        if (!mPipelineCache)
        {
            return {};
        }
        for (uint32_t attempt = 0u; attempt < 4u; ++attempt)
        {
            size_t payloadBytes = 0u;
            if (vkGetPipelineCacheData(static_cast<VkDevice>(mDevice), static_cast<VkPipelineCache>(mPipelineCache.get()), &payloadBytes, nullptr) != VK_SUCCESS ||
                payloadBytes == 0u)
            {
                return {};
            }
            eastl::vector<uint8_t> data(sizeof(PipelineCacheHeader) + payloadBytes);
            const VkResult result = vkGetPipelineCacheData(static_cast<VkDevice>(mDevice), static_cast<VkPipelineCache>(mPipelineCache.get()), &payloadBytes,
                data.data() + sizeof(PipelineCacheHeader));
            if (result == VK_INCOMPLETE)
            {
                continue;
            }
            if (result != VK_SUCCESS)
            {
                return {};
            }
            data.resize(sizeof(PipelineCacheHeader) + payloadBytes);
            const PipelineCacheHeader header = makePipelineCacheHeader(mProperties, payloadBytes);
            std::memcpy(data.data(), &header, sizeof(header));
            return data;
        }
        return {};
    }

    VKDevice::VKDevice()
        : mDeviceId(gNextVulkanDeviceId.fetch_add(1u, eastl::memory_order_relaxed))
    {
    }
    VKDevice::~VKDevice() { destroy(); }

    void VKDevice::setDebugObjectName(vk::ObjectType type, uint64_t handle, const char *name) const
    {
        if (mInstance == nullptr || !mInstance->supportsDebugUtils() || vkSetDebugUtilsObjectNameEXT == nullptr ||
            handle == 0u || name == nullptr || name[0] == '\0')
        {
            return;
        }
        const VkDebugUtilsObjectNameInfoEXT info{VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT, nullptr, static_cast<VkObjectType>(type), handle, name};
        vkSetDebugUtilsObjectNameEXT(static_cast<VkDevice>(mDevice.get()), &info);
    }

    void VKDevice::init(VKInstance *instance)
    {
        GVM_REQUIRE(instance != nullptr, "VKDevice::init requires a valid instance.");
        mInstance = instance;
        mLogContext = instance->getLogContext();
        mLogger = instance->getLogger();
        if (!mLogger && mLogContext)
        {
            mLogger = Internal::createPublicLogger(mLogContext);
        }
        GVMLogInfo(this, DeviceLogCategory, "event=device_init_begin");
        mPresentManager.reset();
        mResourceStateDB.reset();

        selectAndSurveyPhysicalDevice();
        createNativeDevice();
        createVulkanMemoryAllocator();
        initResourcePoolsAndCaches();
        createDeviceQueues();
        initFullscreenTextureExecutor();
        logDeviceInitEnd();
    }

    void VKDevice::selectAndSurveyPhysicalDevice() { mCapabilities.init(mInstance->getNativeInstance(), this); }

    void VKDevice::createNativeDevice()
    {
        const VulkanCapabilitySurvey &survey = mCapabilities.getSurvey();
        const auto &families = mCapabilities.getQueueFamilyProperties();
        mQueueSelections = selectDeviceQueues({families.data(), families.size()}, mCapabilities.getGraphicsQueueFamilyIndex());
        const float priorities[MaxDeviceQueues] = {1.0f, 1.0f, 1.0f};
        eastl::vector<vk::DeviceQueueCreateInfo> queues;
        for (const auto &selection : mQueueSelections)
        {
            if (selection.family == VK_QUEUE_FAMILY_IGNORED)
            {
                continue;
            }
            auto request = eastl::find_if(queues.begin(), queues.end(), [&](const vk::DeviceQueueCreateInfo &info)
            {
                return info.queueFamilyIndex == selection.family;
            });
            if (request == queues.end())
            {
                queues.push_back(vk::DeviceQueueCreateInfo{}.setQueueFamilyIndex(selection.family).setPQueuePriorities(priorities));
                request = queues.end() - 1;
            }
            request->queueCount = eastl::max(request->queueCount, selection.index + 1u);
        }

        eastl::vector<const char *> enabledDeviceExtensions;
        if (mCapabilities.hasSelectedDeviceExtension(PortabilitySubsetExtensionName))
        {
            enabledDeviceExtensions.push_back(PortabilitySubsetExtensionName);
        }
        if (mCapabilities.hasSelectedDeviceExtension(SwapchainExtensionName))
        {
            enabledDeviceExtensions.push_back(SwapchainExtensionName);
            mCapabilities.setSupportsSwapchain(true);
        }
        if (mCapabilities.hasSelectedDeviceExtension(MemoryBudgetExtensionName))
        {
            enabledDeviceExtensions.push_back(MemoryBudgetExtensionName);
        }

        vk::PhysicalDeviceVulkan12Features vk12 = {};
        vk::PhysicalDeviceVulkan13Features vk13 = {};
        vk13.synchronization2 = VK_TRUE;
        vk::PhysicalDeviceFragmentShaderBarycentricFeaturesKHR barycentric = {};
        vk::PhysicalDeviceRobustness2FeaturesEXT robustness2 = {};
        vk::PhysicalDeviceFeatures2 features2 = {};
        auto &f = features2.features;
        f.shaderSampledImageArrayDynamicIndexing = VK_TRUE;
        f.shaderStorageImageArrayDynamicIndexing = survey.supportsStorageImageArrayDynamicIndexing;
        f.robustBufferAccess = survey.supportsRobustBufferAccess;
        f.samplerAnisotropy = survey.supportsSamplerAnisotropy;
        f.independentBlend = survey.supportsIndependentBlend;
        f.shaderStorageImageExtendedFormats = survey.supportsStorageImageExtendedFormats;
        f.shaderImageGatherExtended = survey.supportsImageGatherExtended;
        f.multiDrawIndirect = survey.supportsMultiDrawIndirect;
        f.drawIndirectFirstInstance = survey.supportsDrawIndirectFirstInstance;
        f.shaderClipDistance = survey.supportsShaderClipDistance;
        f.vertexPipelineStoresAndAtomics = survey.supportsVertexPipelineStoresAndAtomics;
        f.fragmentStoresAndAtomics = survey.supportsFragmentStoresAndAtomics;
        f.tessellationShader = survey.supportsTessellationShaderFeature;

        void *featureChainHead = nullptr;
        vk::PhysicalDevice16BitStorageFeatures storage16 = survey.storage16BitFeatures;
        appendFeatureChainStruct(featureChainHead, storage16);
        vk12.descriptorIndexing = VK_TRUE;
        vk12.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
        vk12.runtimeDescriptorArray = VK_TRUE;
        vk12.timelineSemaphore = VK_TRUE;
        vk12.separateDepthStencilLayouts = survey.supportsSeparateDepthStencilLayouts;
        vk12.bufferDeviceAddress = VK_TRUE;
        vk12.drawIndirectCount = survey.supportsDrawIndirectCount;
        vk12.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
        vk12.descriptorBindingStorageBufferUpdateAfterBind = VK_TRUE;
        vk12.descriptorBindingPartiallyBound = VK_TRUE;
        vk12.shaderStorageImageArrayNonUniformIndexing = survey.supportsStorageImageArrayNonUniformIndexing;
        vk12.descriptorBindingStorageImageUpdateAfterBind = survey.supportsStorageImageUpdateAfterBind;
        vk12.shaderFloat16 = survey.supportsShaderFloat16;
        vk12.shaderSubgroupExtendedTypes = survey.supportsShaderSubgroupExtendedTypes;

        if (survey.supportsFragmentShaderBarycentric)
        {
            enabledDeviceExtensions.push_back(FragmentShaderBarycentricExtensionName);
            barycentric.fragmentShaderBarycentric = VK_TRUE;
            appendFeatureChainStruct(featureChainHead, barycentric);
        }
        if (survey.supportsRobustBufferAccess2)
        {
            enabledDeviceExtensions.push_back(Robustness2ExtensionName);
            robustness2.robustBufferAccess2 = VK_TRUE;
            appendFeatureChainStruct(featureChainHead, robustness2);
        }
        appendFeatureChainStruct(featureChainHead, vk12);
        appendFeatureChainStruct(featureChainHead, vk13);
        features2.pNext = featureChainHead;

        vk::DeviceCreateInfo deviceCreateInfo = {};
        deviceCreateInfo.pNext = &features2;
        deviceCreateInfo.queueCreateInfoCount = static_cast<uint32_t>(queues.size());
        deviceCreateInfo.pQueueCreateInfos = queues.data();
        deviceCreateInfo.enabledExtensionCount = static_cast<uint32_t>(enabledDeviceExtensions.size());
        deviceCreateInfo.ppEnabledExtensionNames = enabledDeviceExtensions.data();

        GVMLogInfo(this, DeviceLogCategory,
            "event=device_create enabled_extension_count={} enabled_extensions=[{}] swapchain_supported={} descriptor_indexing_path={} robust_buffer_access={} robust_buffer_access2={} sampler_anisotropy={} independent_blend={} multi_draw_indirect={} barycentric={} tessellation={} shader_float16={} shader_float16_path={}",
            enabledDeviceExtensions.size(), joinDeviceExtensionNames(enabledDeviceExtensions).c_str(),
            mCapabilities.supportsSwapchain(), descriptorIndexingPathName(survey),
            survey.supportsRobustBufferAccess, survey.supportsRobustBufferAccess2,
            survey.supportsSamplerAnisotropy, survey.supportsIndependentBlend,
            survey.supportsMultiDrawIndirect, survey.supportsFragmentShaderBarycentric,
            survey.supportsTessellationShaderFeature, survey.supportsShaderFloat16, shaderFloat16PathName(survey));

        mDevice = vkUnwrap(mCapabilities.getPhysicalDevice().createDeviceUnique(deviceCreateInfo), "vkCreateDevice");
        volkLoadDevice(static_cast<VkDevice>(mDevice.get()));
        VULKAN_HPP_DEFAULT_DISPATCHER.init(mDevice.get());
        mCapabilities.noteLogicalDeviceCreated(features2.features);
    }

    void VKDevice::createVulkanMemoryAllocator()
    {
        VmaVulkanFunctions vulkanFunctions = {};
        vulkanFunctions.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
        vulkanFunctions.vkGetDeviceProcAddr = vkGetDeviceProcAddr;

        VmaAllocatorCreateInfo allocatorCreateInfo = {};
        allocatorCreateInfo.physicalDevice = static_cast<VkPhysicalDevice>(mCapabilities.getPhysicalDevice());
        allocatorCreateInfo.device = static_cast<VkDevice>(mDevice.get());
        allocatorCreateInfo.instance = static_cast<VkInstance>(mInstance->getNativeInstance());
        allocatorCreateInfo.pVulkanFunctions = &vulkanFunctions;
        allocatorCreateInfo.vulkanApiVersion = VulkanApiVersion;
        allocatorCreateInfo.flags = VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT |
            (mCapabilities.supportsMemoryBudget() ? VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT : 0u);
        GVM_REQUIRE(vmaCreateAllocator(&allocatorCreateInfo, &mAllocator) == VK_SUCCESS,
            "VKDevice::init failed to create the VMA allocator.");
        mArgumentResources.createPagePool();
    }

    void VKDevice::initResourcePoolsAndCaches()
    {
        mDestroyed.store(false, eastl::memory_order_release);
        mDescriptorPoolStore.init(this);
        mEmptyDescriptorSetLayout = vkUnwrap(mDevice->createDescriptorSetLayoutUnique(vk::DescriptorSetLayoutCreateInfo{}), "vkCreateDescriptorSetLayout");
        setDebugObjectName(vk::ObjectType::eDescriptorSetLayout, reinterpret_cast<uint64_t>(static_cast<VkDescriptorSetLayout>(mEmptyDescriptorSetLayout.get())), "GVM empty descriptor set layout");
        mRenderPassFramebufferCache.init(mDevice.get(), mLogger);
        const eastl::vector<uint8_t> &initialPipelineCacheData = mInstance->getDescriptor().pipelineCache.initialData;
        mPipelineCache.init(mDevice.get(), mCapabilities.getPhysicalDeviceProperties(),
            eastl::span<const uint8_t>(initialPipelineCacheData.data(), initialPipelineCacheData.size()));
        GVMLogInfo(this, DeviceLogCategory, "event=pipeline_cache_init initial_bytes={} loaded={}",
            initialPipelineCacheData.size(), mPipelineCache.loadedInitialData());
    }

    eastl::unique_ptr<VKQueue> VKDevice::createOptionalQueue(
        const VKQueueSelection &selection, const char *queueName, eastl::vector<VKQueue *> &createdQueues)
    {
        if (selection.family == VK_QUEUE_FAMILY_IGNORED)
        {
            return nullptr;
        }
        auto queue = eastl::make_unique<VKQueue>();
        queue->init(this, selection.family, mDevice->getQueue(selection.family, selection.index), queueName, static_cast<uint32_t>(createdQueues.size()));
        createdQueues.push_back(queue.get());
        return queue;
    }

    void VKDevice::createDeviceQueues()
    {
        eastl::vector<VKQueue *> createdQueues;
        createdQueues.reserve(mQueueSelections.size());
        auto mainQueue = createOptionalQueue(mQueueSelections[0], "MainQueue", createdQueues);
        auto computeQueue = createOptionalQueue(mQueueSelections[1], "ComputeQueue", createdQueues);
        auto transferQueue = createOptionalQueue(mQueueSelections[2], "TransferQueue", createdQueues);

        mQueues = eastl::move(createdQueues);
        mMainQueue = eastl::move(mainQueue);
        mComputeQueue = eastl::move(computeQueue);
        mTransferQueue = eastl::move(transferQueue);
    }

    void VKDevice::initFullscreenTextureExecutor()
    {
        auto makeModule = [&](const char *label, const uint32_t *words, size_t wordCount)
        {
            return createShaderModule({.label = label, .spirv = eastl::vector<uint32_t>(words, words + wordCount)});
        };
        mFullscreenTextureExecutor.init(*this, {
            .vertex = makeModule("FullscreenTextureVertexShader", Detail::RenderToSwapchainVertexShaderSpirv, Detail::RenderToSwapchainVertexShaderSpirvWordCount),
            .vertexEntryPoint = "vertexMain",
            .fragment = makeModule("FullscreenTextureFragmentShader", Detail::RenderToSwapchainFragmentShaderSpirv, Detail::RenderToSwapchainFragmentShaderSpirvWordCount),
            .fragmentEntryPoint = "fragmentMain",
            .flippedFragment = makeModule("FullscreenTextureFragmentShaderFlipped", Detail::RenderToSwapchainFragmentFlippedShaderSpirv, Detail::RenderToSwapchainFragmentFlippedShaderSpirvWordCount),
            .flippedFragmentEntryPoint = "fragmentMainFlipped",
        });
    }

    void VKDevice::logDeviceInitEnd()
    {
        const VulkanCapabilitySurvey &survey = mCapabilities.getSurvey();
        GVMLogInfo(this, DeviceLogCategory,
            "event=device_init_end queue_family_index={} supports_swapchain={} robust_buffer_access={} robust_buffer_access2={} max_sampler_anisotropy={}",
            mCapabilities.getGraphicsQueueFamilyIndex(), mCapabilities.supportsSwapchain(),
            survey.supportsRobustBufferAccess, survey.supportsRobustBufferAccess2, mCapabilities.getMaxSamplerAnisotropy());
    }

    vk::Device VKDevice::getNativeDevice() const { return mDevice.get(); }
    vk::PhysicalDevice VKDevice::getPhysicalDevice() const { return mCapabilities.getPhysicalDevice(); }
    VKInstance *VKDevice::getInstance() const { return mInstance; }
    const eastl::shared_ptr<Internal::LogContext> &VKDevice::getLogContext() const { return mLogContext; }
    Logger VKDevice::getLogger() const { return mLogger; }
    DeviceMemoryProperties VKDevice::getMemoryProperties() const { return mCapabilities.getMemoryProperties(); }
    eastl::vector<uint8_t> VKDevice::getPipelineCacheData() const { return mPipelineCache.serialize(); }
    vk::PipelineCache VKDevice::getNativePipelineCache() const { return mPipelineCache.getNativePipelineCache(); }
    VmaAllocator VKDevice::getAllocator() const { return mAllocator; }
    VKQueue *VKDevice::getMainQueueImpl() const { return mMainQueue.get(); }
    Private::ResourceSnapshotTracker &VKDevice::getResourceSnapshotTracker() noexcept { return mResourceSnapshotTracker; }
    VKResourceStateDB &VKDevice::getResourceStateDB() { return mResourceStateDB; }
    const VKResourceStateDB &VKDevice::getResourceStateDB() const { return mResourceStateDB; }
    VKRenderPassFramebufferCache &VKDevice::getRenderPassFramebufferCache() { return mRenderPassFramebufferCache; }
    VKPresentManager &VKDevice::getPresentManager() { return mPresentManager; }
    const VKPresentManager &VKDevice::getPresentManager() const { return mPresentManager; }
    Private::FullscreenTextureExecutor &VKDevice::getFullscreenTextureExecutor() { return mFullscreenTextureExecutor; }
    uint32_t VKDevice::queueCount() const { return static_cast<uint32_t>(mQueues.size()); }
    VKQueue &VKDevice::queue(uint32_t index) const { return *mQueues.at(index); }
    std::recursive_mutex &VKDevice::submissionMutex() { return mSubmissionMutex; }
    void VKDevice::useSingleQueueForTesting() { mSingleQueueForTesting = true; }
    uint64_t VKDevice::getDeviceId() const noexcept { return mDeviceId; }
    void VKDevice::setArgumentMemoryBudget(uint64_t bytes) { mArgumentResources.setBudget(bytes); }
    VKArgumentResources &VKDevice::getArgumentResources() { return mArgumentResources; }
    vk::DescriptorSetLayout VKDevice::getEmptyDescriptorSetLayout() const { return mEmptyDescriptorSetLayout.get(); }

    DeviceMemoryBudget VKDevice::getMemoryBudget() const
    {
        ensureAlive("VKDevice::getMemoryBudget");
        const vk::PhysicalDeviceMemoryProperties memProps = mCapabilities.getPhysicalDevice().getMemoryProperties();
        DeviceMemoryBudget budget = {};
        budget.reportedByDriver = mCapabilities.supportsMemoryBudget();
        if (mAllocator == nullptr || memProps.memoryHeapCount == 0u)
        {
            return budget;
        }
        eastl::vector<VmaBudget> heapBudgets(memProps.memoryHeapCount);
        vmaGetHeapBudgets(mAllocator, heapBudgets.data());
        budget.heaps.resize(memProps.memoryHeapCount);
        for (uint32_t i = 0u; i < memProps.memoryHeapCount; ++i)
        {
            budget.heaps[i] = {heapBudgets[i].budget, heapBudgets[i].usage,
                (memProps.memoryHeaps[i].flags & vk::MemoryHeapFlagBits::eDeviceLocal) != vk::MemoryHeapFlags{}};
        }
        return budget;
    }

    DiagnosticsResourceSnapshot VKDevice::getDiagnosticsResourceSnapshot() const { ensureAlive("VKDevice::getDiagnosticsResourceSnapshot"); return mResourceSnapshotTracker.snapshot(); }
    TimestampQuerySupport VKDevice::getTimestampQuerySupport() const { ensureAlive("VKDevice::getTimestampQuerySupport"); return mCapabilities.getTimestampQuerySupport(); }
    PassCounterQuerySupport VKDevice::getPassCounterQuerySupport() const { ensureAlive("VKDevice::getPassCounterQuerySupport"); return mCapabilities.getPassCounterQuerySupport(); }

    Private::BufferCopyMultipleRegionResources VKDevice::getOrCreateBufferCopyMultipleRegionResources()
    {
        ensureUsable("VKDevice::getOrCreateBufferCopyMultipleRegionResources");
        {
            std::lock_guard<std::mutex> lock(mBufferCopyResourcesMutex);
            if (mBufferCopyResources.pipeline != nullptr)
            {
                return mBufferCopyResources;
            }
        }
        static const ShaderModuleDescriptor copyShaderDescriptor = {
            .label = "BufferCopyMultipleRegionShader",
            .spirv = eastl::vector<uint32_t>(
                Detail::CopyBufferToBufferMultipleRegionSpirvWords,
                Detail::CopyBufferToBufferMultipleRegionSpirvWords + Detail::CopyBufferToBufferMultipleRegionSpirvWordCount),
        };
        Private::BufferCopyMultipleRegionResources created = Private::createBufferCopyMultipleRegionResources(
            *this, {.moduleDescriptor = &copyShaderDescriptor, .entryPoint = "main"});
        std::lock_guard<std::mutex> lock(mBufferCopyResourcesMutex);
        if (mBufferCopyResources.pipeline == nullptr && !mDestroyed.load(eastl::memory_order_acquire))
        {
            mBufferCopyResources = created;
        }
        return mBufferCopyResources.pipeline != nullptr ? mBufferCopyResources : created;
    }

    Queue VKDevice::getQueue(const QueueDescriptor &descriptor)
    {
        if (descriptor.prefer == QueuePreference::Transfer && descriptor.index == 0u && mTransferQueue != nullptr && !mSingleQueueForTesting)
        {
            return mTransferQueue.get();
        }
        if ((descriptor.prefer == QueuePreference::Compute || descriptor.prefer == QueuePreference::Transfer) &&
            descriptor.index == 0u && mComputeQueue != nullptr && !mSingleQueueForTesting)
        {
            return mComputeQueue.get();
        }
        return DeviceImpl::getQueue(descriptor);
    }

    eastl::vector<uint32_t> VKDevice::queueFamilyIndices() const
    {
        if (mSingleQueueForTesting && mMainQueue != nullptr)
        {
            return {mMainQueue->getQueueFamilyIndex()};
        }
        eastl::vector<uint32_t> families;
        for (const auto &selection : mQueueSelections)
        {
            if (selection.family != VK_QUEUE_FAMILY_IGNORED && eastl::find(families.begin(), families.end(), selection.family) == families.end())
            {
                families.push_back(selection.family);
            }
        }
        return families;
    }

    Queue VKDevice::getMainQueue() const
    {
        ensureAlive("VKDevice::getMainQueue");
        return mMainQueue.get();
    }

    HostTimeline VKDevice::createHostTimeline()
    {
        ensureUsable("VKDevice::createHostTimeline");
        auto state = eastl::make_shared<VKHostTimelineState>(mDevice.get(), mDeviceId);
        {
            std::lock_guard lock(mHostTimelinesMutex);
            mHostTimelines.erase(
                eastl::remove_if(mHostTimelines.begin(), mHostTimelines.end(),
                    [](const eastl::weak_ptr<VKHostTimelineState> &weakState) { return weakState.expired(); }),
                mHostTimelines.end());
            mHostTimelines.push_back(state);
        }
        return makeHostTimeline(eastl::move(state));
    }

    void VKDevice::destroy()
    {
        {
            ScopedLock submitLock(mSubmissionMutex);
            if (mDestroyed.exchange(true, eastl::memory_order_acq_rel))
            {
                return;
            }
        }
        GVMLogInfo(this, DeviceLogCategory, "event=device_destroy_begin");
        if (mDevice)
        {
            GVMLogWarn(this, DeviceLogCategory, "event=device_wait_idle_begin");
            vkCheck(mDevice->waitIdle(), "vkDeviceWaitIdle");
            GVMLogWarn(this, DeviceLogCategory, "event=device_wait_idle_end");
        }

        eastl::vector<eastl::shared_ptr<VKHostTimelineState>> liveHostTimelines;
        {
            std::lock_guard lock(mHostTimelinesMutex);
            for (const auto &weakState : mHostTimelines)
            {
                if (auto sp = weakState.lock())
                {
                    liveHostTimelines.push_back(eastl::move(sp));
                }
            }
            mHostTimelines.clear();
        }
        for (const auto &state : liveHostTimelines)
        {
            state->close();
        }

        if (mMainQueue != nullptr)
        {
            for (eastl::unique_ptr<VKQueue> *slot : {&mTransferQueue, &mComputeQueue, &mMainQueue})
            {
                if (*slot != nullptr)
                {
                    (*slot)->destroyAfterDeviceIdle();
                    slot->reset();
                }
            }
        }
        mQueues.clear();
        mPresentManager.reset();
        {
            Private::BufferCopyMultipleRegionResources releasedCopyResources;
            std::lock_guard<std::mutex> lock(mBufferCopyResourcesMutex);
            eastl::swap(mBufferCopyResources, releasedCopyResources);
        }
        mFullscreenTextureExecutor.reset();
        mObjectCache.clear();
        mArgumentResources.destroyFreePages();
        mArgumentResources.destroyTable();
        GVM_REQUIRE(mResourceSnapshotTracker.liveCount() == 0u,
            "VKDevice::destroy called while RHI buffers or textures are still alive; release all device resources before destroying the instance.");
        mResourceStateDB.reset();
        if (mAllocator != nullptr)
        {
            vmaDestroyAllocator(mAllocator);
            mAllocator = nullptr;
        }
        {
            ScopedLock lock(mDescriptorPoolMutex);
            mDescriptorPoolStore.destroy();
        }
        mRenderPassFramebufferCache.destroy();
        mEmptyDescriptorSetLayout.reset();
        mPipelineCache.destroy();
        mDevice.reset();
        mCapabilities = VKDeviceCapabilities{};
        mInstance = nullptr;
        GVMLogInfo(this, DeviceLogCategory, "event=device_destroy_end");
        if (mLogger != nullptr)
        {
            mLogger->flush();
        }
        mLogger = nullptr;
        mLogContext.reset();
    }

    void VKDevice::ensureAlive(const char *apiName) const
    {
        (void)apiName;
        GVM_REQUIRE(!mDestroyed.load(eastl::memory_order_acquire) && static_cast<bool>(mDevice),
            "Vulkan device API was called on a destroyed device.");
    }

    void VKDevice::ensureUsable(const char *apiName) const { ensureAlive(apiName); }

    ComputePipeline VKDevice::createComputePipeline(const ComputePipelineDescriptor &d)
    {
        ensureUsable("VKDevice::createComputePipeline");
        return mObjectCache.getOrCreate(d, [&]() { return createInitializedHandle<ComputePipeline, VKComputePipeline>(*this, d); });
    }

    RenderPipeline VKDevice::createRenderPipeline(const RenderPipelineDescriptor &d)
    {
        ensureUsable("VKDevice::createRenderPipeline");
        return mObjectCache.getOrCreate(d, [&]() { return createInitializedHandle<RenderPipeline, VKRenderPipeline>(*this, d); });
    }

    ShaderModule VKDevice::createShaderModule(const ShaderModuleDescriptor &d)
    {
        ensureUsable("VKDevice::createShaderModule");
        return mObjectCache.getOrCreate(d, [&]() { return createInitializedHandle<ShaderModule, VKShaderModule>(*this, d); });
    }

    BindGroupLayout VKDevice::createBindGroupLayout(const BindGroupLayoutDescriptor &d)
    {
        ensureUsable("VKDevice::createBindGroupLayout");
        return mObjectCache.getOrCreate(d, [&]() { return createInitializedHandle<BindGroupLayout, VKBindGroupLayout>(*this, d); });
    }

    PipelineLayout VKDevice::createPipelineLayout(const PipelineLayoutDescriptor &descriptor)
    {
        ensureUsable("VKDevice::createPipelineLayout");
        const auto &arguments = descriptor.arguments;
        GVM_REQUIRE(arguments.byteSize != 0u || (arguments.buffers.empty() && arguments.resources.empty()),
            "A zero-byte Vulkan Args layout cannot contain shader resource fields.");
        if (arguments.byteSize != 0u)
        {
            GVM_REQUIRE(descriptor.bindGroupLayouts.empty() && arguments.byteSize <= 1024u * 1024u && arguments.byteSize % 8u == 0u,
                "Vulkan Args require a bounded root layout without legacy BindGroup slots.");
            for (const auto &field : arguments.buffers)
            {
                GVM_REQUIRE(field.addressOffset <= arguments.byteSize && arguments.byteSize - field.addressOffset >= 8u &&
                    field.lengthOffset <= arguments.byteSize && arguments.byteSize - field.lengthOffset >= 8u &&
                    field.addressOffset % 8u == 0u && field.lengthOffset % 8u == 0u && field.addressOffset != field.lengthOffset &&
                    (field.type == BufferBindingType::Uniform || field.type == BufferBindingType::Storage || field.type == BufferBindingType::ReadOnlyStorage),
                    "Vulkan Args buffer metadata is invalid.");
                GVM_REQUIRE(field.type != BufferBindingType::Storage ||
                    (((field.visibility & ShaderStage::Vertex) == 0u || mCapabilities.getEnabledShaderFeatures().vertexPipelineStoresAndAtomics) &&
                     ((field.visibility & ShaderStage::Fragment) == 0u || mCapabilities.getEnabledShaderFeatures().fragmentStoresAndAtomics)),
                    "Writable Args buffers require storage writes to be enabled for every visible graphics stage.");
            }
            for (const auto &field : arguments.resources)
            {
                const auto &entry = field.entry;
                const uint32_t kinds = uint32_t(entry.sampler.type != SamplerBindingType::Undefined) +
                    uint32_t(entry.texture.sampleType != TextureSampleType::Undefined) +
                    uint32_t(entry.storageTexture.access != StorageTextureAccess::Undefined);
                GVM_REQUIRE(field.offset <= arguments.byteSize && arguments.byteSize - field.offset >= 8u && field.offset % 8u == 0u &&
                    entry.buffer.type == BufferBindingType::Undefined && kinds == 1u && entry.maxCount == 1u,
                    "Vulkan Args texture or sampler metadata is invalid.");
            }
        }
        GVM_REQUIRE(descriptor.bindGroupLayouts.size() <= VKMaxBindGroupCount,
            "VKDevice::createPipelineLayout supports at most 32 bind group layouts.");
        return mObjectCache.getOrCreate(descriptor, [&]()
        {
            return createInitializedHandle<PipelineLayout, VKPipelineLayout>(*this, descriptor);
        });
    }

    Arguments VKDevice::createArguments(const ArgumentsDescriptor &d) { ensureUsable("VKDevice::createArguments"); return createInitializedHandle<Arguments, VKArguments>(*this, d); }
    Buffer VKDevice::createBuffer(const BufferDescriptor &d) { ensureUsable("VKDevice::createBuffer"); return createInitializedHandle<Buffer, VKBuffer>(*this, d); }
    QuerySet VKDevice::createQuerySet(const QuerySetDescriptor &d) { ensureUsable("VKDevice::createQuerySet"); return createInitializedHandle<QuerySet, VKQuerySet>(*this, d); }
    Sampler VKDevice::createSampler(const SamplerDescriptor &d) { ensureUsable("VKDevice::createSampler"); return createInitializedHandle<Sampler, VKSampler>(*this, d); }

    BindGroup VKDevice::createBindGroup(const BindGroupDescriptor &descriptor)
    {
        ensureUsable("VKDevice::createBindGroup");
        BindGroup bindGroup = new VKBindGroup();
        static_cast<VKBindGroup *>(bindGroup.get())->init(this, descriptor);
        GVMLogDebug(this, DeviceLogCategory, "event=device_create_bind_group_end label={} bind_group_ptr={}",
            safeLogLabel(descriptor.label), static_cast<void *>(bindGroup.get()));
        return bindGroup;
    }

    vk::DescriptorSet VKDevice::allocateDescriptorSet(
        vk::DescriptorSetLayout layout, const eastl::vector<vk::DescriptorPoolSize> &poolSizesPerSet,
        vk::DescriptorPoolCreateFlags poolFlags, vk::DescriptorPool &owningPool)
    {
        ensureAlive("VKDevice::allocateDescriptorSet");
        ScopedLock lock(mDescriptorPoolMutex);
        const vk::DescriptorSet set = mDescriptorPoolStore.allocateDescriptorSet(layout, poolSizesPerSet, poolFlags, owningPool);
        GVMLogDebug(this, DeviceLogCategory, "event=device_allocate_descriptor_set_end descriptor_set_ptr={} owning_pool_ptr={}",
            reinterpret_cast<void *>(static_cast<VkDescriptorSet>(set)), reinterpret_cast<void *>(static_cast<VkDescriptorPool>(owningPool)));
        return set;
    }

    void VKDevice::freeDescriptorSet(vk::DescriptorPool pool, vk::DescriptorSet descriptorSet)
    {
        if (mDestroyed.load(eastl::memory_order_acquire) || !mDevice)
        {
            return;
        }
        ScopedLock lock(mDescriptorPoolMutex);
        mDescriptorPoolStore.freeDescriptorSet(pool, descriptorSet);
        GVMLogDebug(this, DeviceLogCategory, "event=device_free_descriptor_set_end pool_ptr={} descriptor_set_ptr={}",
            reinterpret_cast<void *>(static_cast<VkDescriptorPool>(pool)), reinterpret_cast<void *>(static_cast<VkDescriptorSet>(descriptorSet)));
    }

    Texture VKDevice::createTexture(const TextureDescriptor &descriptor)
    {
        ensureUsable("VKDevice::createTexture");
        auto texture = eastl::make_intrusive<VKTexture>();
        texture->init(this, descriptor);
        return texture;
    }

    Texture VKDevice::createSwapchainImageTexture(const TextureDescriptor &descriptor, vk::Image image)
    {
        ensureUsable("VKDevice::createSwapchainImageTexture");
        auto texture = eastl::make_intrusive<VKTexture>();
        texture->initExternalImage(this, descriptor, image);
        return texture;
    }
} // namespace GVM::RHI::Vulkan
