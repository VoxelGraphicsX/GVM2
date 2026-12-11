#include "VKDeviceCapabilities.hpp"

#include "VKDevice.hpp"
#include "VKDiagnostics.hpp"
#include "VKEnumUtils.hpp"

#include <GVMRHI/GVMLogging.hpp>
#include <cstring>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

namespace GVM::RHI::Vulkan
{
    namespace
    {
        constexpr eastl::string_view DeviceLogCategory = "gvmrhi.vulkan.device";
#if defined(__APPLE__) && TARGET_OS_OSX
        // VK_DRIVER_ID_MESA_KOSMICKRISP was assigned after the pinned Vulkan 1.3.280 headers.
        constexpr vk::DriverId KosmicKrispDriverId = static_cast<vk::DriverId>(28);
#endif

        /** Returns a preference score ordering discrete > integrated > virtual > CPU physical devices. */
        uint32_t scorePhysicalDeviceType(vk::PhysicalDeviceType type)
        {
            switch (type)
            {
            case vk::PhysicalDeviceType::eDiscreteGpu: return 500u;
            case vk::PhysicalDeviceType::eIntegratedGpu: return 400u;
            case vk::PhysicalDeviceType::eVirtualGpu: return 300u;
            case vk::PhysicalDeviceType::eCpu: return 200u;
            default: return 100u;
            }
        }

        /** Infers whether Vulkan device-local memory is also CPU-visible for the selected physical device. */
        DeviceMemoryProperties queryDeviceMemoryProperties(vk::PhysicalDevice physicalDevice)
        {
            const vk::PhysicalDeviceMemoryProperties props = physicalDevice.getMemoryProperties();
            bool hasHostVisible = false;
            bool hasHostInvisible = false;
            for (uint32_t i = 0u; i < props.memoryTypeCount; ++i)
            {
                const vk::MemoryPropertyFlags flags = props.memoryTypes[i].propertyFlags;
                if ((flags & vk::MemoryPropertyFlagBits::eDeviceLocal) == vk::MemoryPropertyFlags{})
                {
                    continue;
                }
                ((flags & vk::MemoryPropertyFlagBits::eHostVisible) != vk::MemoryPropertyFlags{} ? hasHostVisible : hasHostInvisible) = true;
            }
            return DeviceMemoryProperties{(hasHostVisible && !hasHostInvisible) ? True : False};
        }

        /** Returns true when extensions contains extensionName. */
        bool hasDeviceExtension(const eastl::vector<vk::ExtensionProperties> &extensions, const char *extensionName)
        {
            for (const vk::ExtensionProperties &ext : extensions)
            {
                if (std::strcmp(ext.extensionName, extensionName) == 0)
                {
                    return true;
                }
            }
            return false;
        }

        /** Queries core Vulkan 1.2/1.3 and extension feature support for one candidate physical device. */
        VulkanCapabilitySurvey queryVulkanCapabilitySurvey(
            vk::PhysicalDevice physicalDevice, const eastl::vector<vk::ExtensionProperties> &availableExtensions)
        {
            VulkanCapabilitySurvey s = {};
            vk::PhysicalDeviceVulkan12Features vk12 = {};
            vk::PhysicalDeviceVulkan13Features vk13 = {};
            vk::PhysicalDeviceFragmentShaderBarycentricFeaturesKHR barycentric = {};
            vk::PhysicalDeviceRobustness2FeaturesEXT robustness2 = {};
            vk::PhysicalDeviceFeatures2 features2 = {};
            vk12.pNext = &vk13;
            vk13.pNext = &s.storage16BitFeatures;
            s.storage16BitFeatures.pNext = &barycentric;
            barycentric.pNext = &robustness2;
            features2.pNext = &vk12;
            physicalDevice.getFeatures2(&features2);
            s.storage16BitFeatures.pNext = nullptr;

            vk::PhysicalDeviceVulkan12Properties indexingProps = {};
            vk::PhysicalDeviceProperties2 props2 = {};
            props2.pNext = &indexingProps;
            physicalDevice.getProperties2(&props2);
            s.indexingProperties = indexingProps;
            s.indexingProperties.pNext = nullptr;

            const auto &core = features2.features;
            const bool robustUab = indexingProps.robustBufferAccessUpdateAfterBind != VK_FALSE;
            s.supportsSeparateDepthStencilLayouts = vk12.separateDepthStencilLayouts != VK_FALSE;
            s.supportsRobustBufferAccess = robustUab && core.robustBufferAccess != VK_FALSE;
            s.supportsRequiredVulkan13Features =
                vk12.bufferDeviceAddress && vk13.synchronization2 && vk12.timelineSemaphore && vk12.separateDepthStencilLayouts &&
                vk12.descriptorBindingSampledImageUpdateAfterBind && vk12.descriptorBindingStorageBufferUpdateAfterBind &&
                vk12.descriptorBindingPartiallyBound;
            s.supportsRobustBufferAccess2 = robustUab && hasDeviceExtension(availableExtensions, Robustness2ExtensionName) && robustness2.robustBufferAccess2 != VK_FALSE;
            s.supportsStorageImageArrayDynamicIndexing = core.shaderStorageImageArrayDynamicIndexing;
            s.supportsStorageImageArrayNonUniformIndexing = vk12.shaderStorageImageArrayNonUniformIndexing;
            s.supportsStorageImageUpdateAfterBind = vk12.descriptorBindingStorageImageUpdateAfterBind;
            s.supportsSamplerAnisotropy = core.samplerAnisotropy != VK_FALSE;
            s.supportsIndependentBlend = core.independentBlend != VK_FALSE;
            s.supportsStorageImageExtendedFormats = core.shaderStorageImageExtendedFormats != VK_FALSE;
            s.supportsImageGatherExtended = core.shaderImageGatherExtended != VK_FALSE;
            s.supportsMultiDrawIndirect = core.multiDrawIndirect != VK_FALSE;
            s.supportsDrawIndirectCount = vk12.drawIndirectCount != VK_FALSE;
            s.supportsDrawIndirectFirstInstance = core.drawIndirectFirstInstance != VK_FALSE;
            s.supportsShaderClipDistance = core.shaderClipDistance != VK_FALSE;
            s.supportsVertexPipelineStoresAndAtomics = core.vertexPipelineStoresAndAtomics != VK_FALSE;
            s.supportsFragmentStoresAndAtomics = core.fragmentStoresAndAtomics != VK_FALSE;
            s.supportsTessellationShaderFeature = core.tessellationShader != VK_FALSE;
            s.supportsFragmentShaderBarycentric = hasDeviceExtension(availableExtensions, FragmentShaderBarycentricExtensionName) && barycentric.fragmentShaderBarycentric != VK_FALSE;
            s.maxSamplerAnisotropy = props2.properties.limits.maxSamplerAnisotropy;
            s.supportsRequiredSampledImageDescriptorIndexing =
                core.shaderSampledImageArrayDynamicIndexing != VK_FALSE && vk12.descriptorIndexing != VK_FALSE &&
                vk12.shaderSampledImageArrayNonUniformIndexing != VK_FALSE && vk12.runtimeDescriptorArray != VK_FALSE;
            if (s.supportsRequiredSampledImageDescriptorIndexing)
            {
                s.supportsShaderFloat16 = vk12.shaderFloat16 != VK_FALSE;
                s.supportsShaderSubgroupExtendedTypes = vk12.shaderSubgroupExtendedTypes != VK_FALSE;
            }
            return s;
        }
    } // namespace

    const char *physicalDeviceTypeName(vk::PhysicalDeviceType type)
    {
        switch (type)
        {
        case vk::PhysicalDeviceType::eDiscreteGpu: return "DiscreteGpu";
        case vk::PhysicalDeviceType::eIntegratedGpu: return "IntegratedGpu";
        case vk::PhysicalDeviceType::eVirtualGpu: return "VirtualGpu";
        case vk::PhysicalDeviceType::eCpu: return "Cpu";
        default: return "Other";
        }
    }

    const char *descriptorIndexingPathName(const VulkanCapabilitySurvey &survey) { return survey.supportsRequiredSampledImageDescriptorIndexing ? "core" : "unavailable"; }
    const char *shaderFloat16PathName(const VulkanCapabilitySurvey &survey) { return survey.supportsShaderFloat16 ? "core" : "unavailable"; }
    bool VKDeviceCapabilities::hasSelectedDeviceExtension(const char *extensionName) const { return hasDeviceExtension(mSelectedDeviceExtensions, extensionName); }

    eastl::string joinDeviceExtensionNames(const eastl::vector<const char *> &extensions)
    {
        eastl::string text;
        for (size_t i = 0u; i < extensions.size(); ++i)
        {
            if (i != 0u)
            {
                text += ",";
            }
            text += extensions[i];
        }
        return text;
    }

    void VKDeviceCapabilities::init(vk::Instance instance, VKDevice *logSubject)
    {
        const auto physicalDevices = toEastlVector(vkUnwrap(instance.enumeratePhysicalDevices(), "vkEnumeratePhysicalDevices"));
        GVM_REQUIRE(!physicalDevices.empty(), "VKDevice::init could not find any Vulkan physical devices.");
        uint32_t bestScore = 0u;
        bool foundDevice = false;
        vk::PhysicalDeviceDriverProperties selectedDriver = {};
        for (const vk::PhysicalDevice &pd : physicalDevices)
        {
            const vk::PhysicalDeviceProperties props = pd.getProperties();
            if (props.apiVersion < VulkanApiVersion)
            {
                GVMLogWarn(logSubject, DeviceLogCategory, "event=device_candidate_rejected name=\"{}\" reason=vulkan_api_version_too_old api_version={} required_api_version={}",
                    props.deviceName.data(), props.apiVersion, VulkanApiVersion);
                continue;
            }
            vk::PhysicalDeviceDriverProperties driverProps = {};
            vk::PhysicalDeviceProperties2 props2 = {};
            props2.pNext = &driverProps;
            pd.getProperties2(&props2);
#if defined(__APPLE__) && TARGET_OS_OSX
            if (driverProps.driverID != KosmicKrispDriverId || props.apiVersion < VK_MAKE_API_VERSION(0, 1, 4, 0))
            {
                GVMLogInfo(logSubject, DeviceLogCategory, "event=device_candidate_rejected name=\"{}\" driver=\"{}\" api_version={} reason=macos_requires_kosmickrisp_vulkan_1_4",
                    props.deviceName.data(), driverProps.driverName.data(), props.apiVersion);
                continue;
            }
#endif
            auto availableExts = toEastlVector(vkUnwrap(pd.enumerateDeviceExtensionProperties(), "vkEnumerateDeviceExtensionProperties"));
            const VulkanCapabilitySurvey survey = queryVulkanCapabilitySurvey(pd, availableExts);
            GVMLogInfo(logSubject, DeviceLogCategory,
                "event=device_candidate name=\"{}\" type={} api_version={} required_sampled_image_descriptor_indexing={} descriptor_indexing_path={} robust_buffer_access={} robust_buffer_access2={} sampler_anisotropy={} independent_blend={} multi_draw_indirect={} barycentric={} tessellation={} shader_float16={} shader_float16_path={}",
                props.deviceName.data(), physicalDeviceTypeName(props.deviceType), props.apiVersion,
                survey.supportsRequiredSampledImageDescriptorIndexing, descriptorIndexingPathName(survey),
                survey.supportsRobustBufferAccess, survey.supportsRobustBufferAccess2, survey.supportsSamplerAnisotropy,
                survey.supportsIndependentBlend, survey.supportsMultiDrawIndirect, survey.supportsFragmentShaderBarycentric,
                survey.supportsTessellationShaderFeature, survey.supportsShaderFloat16, shaderFloat16PathName(survey));
            if (!survey.supportsRequiredSampledImageDescriptorIndexing || !survey.supportsRequiredVulkan13Features)
            {
                continue;
            }
            auto families = toEastlVector(pd.getQueueFamilyProperties());
            for (uint32_t familyIndex = 0u; familyIndex < families.size(); ++familyIndex)
            {
                if (!(families[familyIndex].queueFlags & vk::QueueFlagBits::eGraphics) || !(families[familyIndex].queueFlags & vk::QueueFlagBits::eCompute))
                {
                    continue;
                }
                const uint32_t score = scorePhysicalDeviceType(props.deviceType);
                if (!foundDevice || score > bestScore)
                {
                    bestScore = score;
                    foundDevice = true;
                    mPhysicalDevice = pd;
                    mPhysicalDeviceProperties = props;
                    selectedDriver = driverProps;
                    mQueueFamilyProperties = eastl::move(families);
                    mSurvey = survey;
                    mSelectedDeviceExtensions = eastl::move(availableExts);
                    mGraphicsQueueFamilyIndex = familyIndex;
                }
                break;
            }
        }
        GVM_REQUIRE(foundDevice,
            "VKDevice::init could not find a Vulkan device exposing the required descriptor indexing and Vulkan 1.3 features.");
        for (size_t i = 1u; i < mTextureFormatProperties.size(); ++i)
        {
            const auto fmt = static_cast<TextureFormat>(i);
            if (Private::hasStencilAspect(fmt))
            {
                continue;
            }
            mTextureFormatProperties[i] = mPhysicalDevice.getFormatProperties(translateTextureFormat(fmt));
        }
        mMemoryProperties = queryDeviceMemoryProperties(mPhysicalDevice);
        const uint32_t validBits = mGraphicsQueueFamilyIndex < mQueueFamilyProperties.size() ? mQueueFamilyProperties[mGraphicsQueueFamilyIndex].timestampValidBits : 0u;
        const Bool tsSupported = validBits != 0u ? True : False;
        mTimestampQuerySupport = {.supported = tsSupported, .validBits = validBits, .tickPeriodNs = mPhysicalDeviceProperties.limits.timestampPeriod, .passTimestampWritesSupported = tsSupported};
        GVMLogInfo(logSubject, DeviceLogCategory,
            "event=device_selected name=\"{}\" driver=\"{}\" driver_info=\"{}\" driver_id={} type={} queue_family_index={} unified_memory={} timestamp_valid_bits={} timestamp_period_ns={} max_compute_workgroup_count={}x{}x{} max_compute_workgroup_invocations={}",
            mPhysicalDeviceProperties.deviceName.data(), selectedDriver.driverName.data(), selectedDriver.driverInfo.data(),
            static_cast<uint32_t>(selectedDriver.driverID), physicalDeviceTypeName(mPhysicalDeviceProperties.deviceType),
            mGraphicsQueueFamilyIndex, mMemoryProperties.unifiedMemory != False, validBits, mPhysicalDeviceProperties.limits.timestampPeriod,
            mPhysicalDeviceProperties.limits.maxComputeWorkGroupCount[0], mPhysicalDeviceProperties.limits.maxComputeWorkGroupCount[1],
            mPhysicalDeviceProperties.limits.maxComputeWorkGroupCount[2], mPhysicalDeviceProperties.limits.maxComputeWorkGroupInvocations);
        mPassCounterQuerySupport = {.supported = False, .backendName = "vulkan"};
        if (!hasDeviceExtension(mSelectedDeviceExtensions, PerformanceQueryExtensionName))
        {
            mPassCounterQuerySupport.unsupportedReason = "VK_KHR_performance_query is not exposed by the selected Vulkan device.";
        }
        else
        {
            mPassCounterQuerySupport.requiresExclusiveProfilingLock = True;
            mPassCounterQuerySupport.supportsSingleSubmitCounterPass = False;
            mPassCounterQuerySupport.unsupportedReason =
                "VK_KHR_performance_query is available, but GVM has not selected a stable single-submit normalized counter set for this backend yet.";
        }
    }

    void VKDeviceCapabilities::noteLogicalDeviceCreated(const vk::PhysicalDeviceFeatures &enabledCoreFeatures)
    {
        mSupportsSamplerAnisotropy = mSurvey.supportsSamplerAnisotropy;
        mSupportsFragmentShaderBarycentric = mSurvey.supportsFragmentShaderBarycentric;
        mSupportsTessellationShaderFeature = mSurvey.supportsTessellationShaderFeature;
        mSupportsShaderFloat16 = mSurvey.supportsShaderFloat16;
        mSupportsShaderSubgroupExtendedTypes = mSurvey.supportsShaderSubgroupExtendedTypes;
        mSupportsDrawIndirectCount = mSurvey.supportsDrawIndirectCount;
        mSupportsMemoryBudget = hasSelectedDeviceExtension(MemoryBudgetExtensionName);
        mDescriptorIndexingProperties = mSurvey.indexingProperties;
        mStorageImageArrayNonUniformIndexing = mSurvey.supportsStorageImageArrayNonUniformIndexing;
        mStorageImageUpdateAfterBind = mSurvey.supportsStorageImageUpdateAfterBind;
        mEnabled16BitStorageFeatures = mSurvey.storage16BitFeatures;
        mEnabledShaderFeatures = enabledCoreFeatures;
        vk::PhysicalDeviceProperties2 subgroupProps2 = {};
        subgroupProps2.pNext = &mSubgroupProperties;
        mPhysicalDevice.getProperties2(&subgroupProps2);
        mMaxSamplerAnisotropy = mSurvey.maxSamplerAnisotropy;
    }

    const vk::FormatProperties &VKDeviceCapabilities::getTextureFormatProperties(TextureFormat format) const
    {
        const size_t index = static_cast<size_t>(format);
        GVM_REQUIRE(index != 0u && index < mTextureFormatProperties.size(),
            "Vulkan texture format is outside the supported format table.");
        return mTextureFormatProperties[index];
    }
} // namespace GVM::RHI::Vulkan
