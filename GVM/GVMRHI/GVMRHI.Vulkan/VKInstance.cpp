#define VOLK_IMPLEMENTATION
#define VMA_IMPLEMENTATION
#include "VKInstance.hpp"

#include "Private/LoggingCore.hpp"
#include "VKDevice.hpp"
#include "VKDiagnostics.hpp"
#include "VKSwapchain.hpp"

#include <EASTL/string.h>
#include <EASTL/unique_ptr.h>
#include <EASTL/vector.h>
#include <cstdio>
#include <cstring>
#include <string>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#if TARGET_OS_OSX
#include <dlfcn.h>
#endif
#elif defined(__OHOS__)
#include <dlfcn.h>
#include <filesystem>
#endif

VULKAN_HPP_DEFAULT_DISPATCH_LOADER_DYNAMIC_STORAGE

namespace GVM::RHI::Vulkan
{
    namespace
    {
        constexpr eastl::string_view VulkanBackendLogCategory = "gvmrhi.vulkan.instance";
        constexpr const char *DebugUtilsExtensionName = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
        constexpr const char *ValidationFeaturesExtensionName = VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME;
        constexpr const char *ValidationLayerName = "VK_LAYER_KHRONOS_validation";
        bool gSynchronizationValidationEnabled = false;

#if defined(__APPLE__) && TARGET_OS_OSX
        /** Resolves a `@loader_path/` relative library path against libGVMRHI's own image path when sanitizer interposers override `@loader_path`. */
        eastl::string resolveMacLoaderRelativePath(const char *libraryPath)
        {
            constexpr const char *kLoaderPrefix = "@loader_path/";
            constexpr size_t kLoaderPrefixLen = 13u;
            Dl_info info = {};
            if (std::strncmp(libraryPath, kLoaderPrefix, kLoaderPrefixLen) != 0 ||
                dladdr(reinterpret_cast<const void *>(&resolveMacLoaderRelativePath), &info) == 0 || info.dli_fname == nullptr)
            {
                return {};
            }
            const eastl::string_view imagePath(info.dli_fname);
            const size_t slash = imagePath.find_last_of('/');
            if (slash == eastl::string_view::npos)
            {
                return {};
            }
            eastl::string resolved(imagePath.substr(0u, slash + 1u).data(), slash + 1u);
            resolved.append(libraryPath + kLoaderPrefixLen);
            return resolved;
        }

        /** Loads a single entry point from the packaged macOS Vulkan runtime and keeps it valid for Volk's lifetime. */
        PFN_vkGetInstanceProcAddr loadMacVulkanEntryPoint(const char *libraryPath, const char *entryPoint)
        {
            void *library = dlopen(libraryPath, RTLD_NOW | RTLD_LOCAL | RTLD_FIRST);
            if (library == nullptr)
            {
                const eastl::string fallbackPath = resolveMacLoaderRelativePath(libraryPath);
                if (!fallbackPath.empty())
                {
                    library = dlopen(fallbackPath.c_str(), RTLD_NOW | RTLD_LOCAL | RTLD_FIRST);
                }
            }
            GVM_REQUIRE(library != nullptr, "GVM macOS Vulkan requires the packaged KosmicKrisp runtime.");
            auto address = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(library, entryPoint));
            GVM_REQUIRE(address != nullptr, "Packaged macOS Vulkan library does not export the requested entry point.");
            return address;
        }

        /** Returns the packaged driver's ICD entry point for extension discovery and exclusive instance creation. */
        PFN_vkGetInstanceProcAddr getKosmicKrispProcAddr()
        {
            static const auto address = loadMacVulkanEntryPoint("@loader_path/KosmicKrisp/libvulkan_kosmickrisp.dylib", "vk_icdGetInstanceProcAddr");
            return address;
        }
#elif defined(__OHOS__)
        /** Pins every library_path declared in one OpenHarmony implicit Vulkan layer manifest JSON file. */
        void pinOhosLayerManifestLibraries(const std::filesystem::path &manifestPath)
        {
            std::FILE *file = std::fopen(manifestPath.c_str(), "rb");
            if (file == nullptr)
            {
                return;
            }
            char buffer[16384];
            const size_t bytesRead = std::fread(buffer, 1u, sizeof(buffer) - 1u, file);
            std::fclose(file);
            buffer[bytesRead] = '\0';
            const eastl::string content(buffer, bytesRead);
            constexpr const char *KeyToken = "\"library_path\"";
            const size_t keyLength = std::strlen(KeyToken);
            for (size_t searchPos = 0u;;)
            {
                const size_t keyPos = content.find(KeyToken, searchPos);
                const size_t colonPos = keyPos == eastl::string::npos ? eastl::string::npos : content.find(':', keyPos + keyLength);
                const size_t quoteBegin = colonPos == eastl::string::npos ? eastl::string::npos : content.find('"', colonPos + 1u);
                const size_t quoteEnd = quoteBegin == eastl::string::npos ? eastl::string::npos : content.find('"', quoteBegin + 1u);
                if (quoteEnd == eastl::string::npos)
                {
                    break;
                }
                if (quoteEnd > quoteBegin + 1u)
                {
                    const eastl::string libraryPath = content.substr(quoteBegin + 1u, quoteEnd - quoteBegin - 1u);
                    (void)dlopen(libraryPath.c_str(), RTLD_LAZY | RTLD_LOCAL | RTLD_NODELETE);
                }
                searchPos = quoteEnd + 1u;
            }
        }

        /** Loads OpenHarmony implicit Vulkan layers once with RTLD_NODELETE so repeated VkInstance teardown keeps static plugin state mapped. */
        bool loadOhosImplicitVulkanLayers()
        {
            (void)dlopen("libvulkan_swapchain.so", RTLD_LAZY | RTLD_LOCAL | RTLD_NODELETE);
            constexpr const char *ConfigRoots[] = {"/system/etc/vulkan", "/vendor/etc/vulkan", "/chip_prod/etc/vulkan"};
            for (const char *rootDir : ConfigRoots)
            {
                std::error_code errorCode;
                if (!std::filesystem::exists(rootDir, errorCode))
                {
                    continue;
                }
                std::filesystem::recursive_directory_iterator it(rootDir, std::filesystem::directory_options::skip_permission_denied, errorCode);
                for (const std::filesystem::recursive_directory_iterator end; !errorCode && it != end; it.increment(errorCode))
                {
                    std::error_code entryError;
                    const std::filesystem::path entryPath = it->path();
                    if (it->is_regular_file(entryError) && entryPath.extension() == ".json" && entryPath.parent_path().filename() == "implicit_layer.d")
                    {
                        pinOhosLayerManifestLibraries(entryPath);
                    }
                }
            }
            return true;
        }
#endif

        /** Returns true if items contains an entry whose projected C-string equals targetName. */
        template <typename Container, typename Projector>
        bool containsName(const Container &items, const char *targetName, Projector projector)
        {
            for (const auto &item : items)
            {
                if (std::strcmp(projector(item), targetName) == 0)
                {
                    return true;
                }
            }
            return false;
        }

        /** Joins a sequence of strings extracted by projector with commas. */
        template <typename Container, typename Projector>
        eastl::string joinCommaSeparated(const Container &items, Projector projector)
        {
            eastl::string text;
            for (size_t index = 0u; index < items.size(); ++index)
            {
                if (index != 0u)
                {
                    text += ",";
                }
                text += projector(items[index]);
            }
            return text;
        }

        /** Formats a Vulkan API version for diagnostics. */
        eastl::string formatVulkanApiVersion(uint32_t version)
        {
            return eastl::to_string(VK_API_VERSION_MAJOR(version)) + "." +
                eastl::to_string(VK_API_VERSION_MINOR(version)) + "." + eastl::to_string(VK_API_VERSION_PATCH(version));
        }

        /** Pairs one Vulkan debug-utils message type bit with its diagnostic name. */
        struct ValidationMessageBitName
        {
            VkDebugUtilsMessageTypeFlagsEXT bit;
            const char *name;
        };

        /** Formats Vulkan debug-utils message type flags into a pipe-delimited label. */
        eastl::string describeValidationMessageType(VkDebugUtilsMessageTypeFlagsEXT messageTypes)
        {
            constexpr ValidationMessageBitName table[] = {
                {VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT, "general"},
                {VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT, "validation"},
                {VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT, "performance"},
#ifdef VK_DEBUG_UTILS_MESSAGE_TYPE_DEVICE_ADDRESS_BINDING_BIT_EXT
                {VK_DEBUG_UTILS_MESSAGE_TYPE_DEVICE_ADDRESS_BINDING_BIT_EXT, "device_address_binding"},
#endif
            };
            eastl::string text;
            for (const ValidationMessageBitName &entry : table)
            {
                if ((messageTypes & entry.bit) != 0)
                {
                    if (!text.empty())
                    {
                        text += "|";
                    }
                    text += entry.name;
                }
            }
            return text.empty() ? eastl::string("unknown") : text;
        }

        VKAPI_ATTR VkBool32 VKAPI_CALL handleValidationMessage(
            VkDebugUtilsMessageSeverityFlagBitsEXT messageSeverity, VkDebugUtilsMessageTypeFlagsEXT messageTypes,
            const VkDebugUtilsMessengerCallbackDataEXT *callbackData, void *userData)
        {
            auto *instance = static_cast<VKInstance *>(userData);
            if (instance == nullptr || callbackData == nullptr)
            {
                return VK_FALSE;
            }
            if ((messageSeverity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0)
            {
                instance->recordValidationError();
            }
            const char *messageIdName = callbackData->pMessageIdName != nullptr ? callbackData->pMessageIdName : "";
            const char *message = callbackData->pMessage != nullptr ? callbackData->pMessage : "";
            const LogLevel level = (messageSeverity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0 ? LogLevel::Error
                : (messageSeverity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) != 0 ? LogLevel::Warn
                : (messageSeverity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT) != 0 ? LogLevel::Info : LogLevel::Debug;
            const char *severity = level == LogLevel::Error ? "error" : level == LogLevel::Warn ? "warning"
                : level == LogLevel::Info ? "info" : "verbose";
#if GVM_LOGGING_ENABLED
            const Logger logger = instance->getLogger();
            if (shouldLog(logger, level))
            {
                logMessage(logger, level, VulkanBackendLogCategory, Logging::formatLogMessage(
                    "event=vulkan_validation severity={} type={} id_name={} id={} message=\"{}\"",
                    severity, describeValidationMessageType(messageTypes).c_str(), messageIdName, callbackData->messageIdNumber, message));
                return VK_FALSE;
            }
#endif
            std::fprintf(stderr, "[gvm] event=vulkan_validation severity=%s type=%s id_name=%s id=%d message=\"%s\"\n",
                severity, describeValidationMessageType(messageTypes).c_str(), messageIdName, callbackData->messageIdNumber, message);
            return VK_FALSE;
        }
    } // namespace

    VKInstance::VKInstance() = default;
    void VKInstance::enableSynchronizationValidationForTesting() { gSynchronizationValidationEnabled = true; }
    GraphicsBackend VKInstance::getBackend() const { return GraphicsBackend::Vulkan; }
    vk::Instance VKInstance::getNativeInstance() const { return mInstance.get(); }
    const eastl::shared_ptr<Internal::LogContext> &VKInstance::getLogContext() const { return mLogContext; }
    const InstanceDescriptor &VKInstance::getDescriptor() const { return mDescriptor; }
    LoggingConfig VKInstance::getLoggingConfig() const { return mLogContext ? mLogContext->getConfig() : LoggingConfig{}; }
    Logger VKInstance::getLogger() const { return mLogger; }

    void VKInstance::init(const InstanceDescriptor &descriptor)
    {
        if (mInstance)
        {
            return;
        }
        mDescriptor = descriptor;
        mLogContext = eastl::make_shared<Internal::LogContext>(GraphicsBackend::Vulkan);
        mLogger = Internal::createPublicLogger(mLogContext);
        if (descriptor.hasLoggingConfig != False)
        {
            mLogContext->configure(descriptor.logging);
        }
        GVMLogInfo(this, VulkanBackendLogCategory, "event=instance_init_begin");

#if defined(__APPLE__) && TARGET_OS_OSX
        static const auto loader = loadMacVulkanEntryPoint("@loader_path/KosmicKrisp/libvulkan.1.dylib", "vkGetInstanceProcAddr");
        volkInitializeCustom(loader);
#else
#if defined(__OHOS__)
        static const bool pinned = loadOhosImplicitVulkanLayers();
        (void)pinned;
#endif
        GVM_REQUIRE(volkInitialize() == VK_SUCCESS, "VKInstance::init failed to initialize volk.");
#endif

        uint32_t supportedInstanceVersion = VK_API_VERSION_1_0;
        if (vkEnumerateInstanceVersion != nullptr)
        {
            vkEnumerateInstanceVersion(&supportedInstanceVersion);
        }
        GVM_REQUIRE(supportedInstanceVersion >= VulkanApiVersion,
            "VKInstance::init requires a newer Vulkan loader API version.");

        VULKAN_HPP_DEFAULT_DISPATCHER.init(vkGetInstanceProcAddr);
        InstanceSelection selection = {};
        selectInstanceLayersAndExtensions(selection);
        createVulkanInstance(selection);
        createDebugMessenger(selection);
        GVMLogInfo(this, VulkanBackendLogCategory, "event=instance_init_end");
    }

    void VKInstance::selectInstanceLayersAndExtensions(InstanceSelection &selection) const
    {
#if defined(__APPLE__) && TARGET_OS_OSX
        const vk::DispatchLoaderDynamic driver(getKosmicKrispProcAddr());
        const auto availableExtensions = toEastlVector(vkUnwrap(vk::enumerateInstanceExtensionProperties(nullptr, driver), "vkEnumerateInstanceExtensionProperties"));
        selection.enabledExtensions.push_back(VK_LUNARG_DIRECT_DRIVER_LOADING_EXTENSION_NAME);
#else
        const auto availableExtensions = toEastlVector(vkUnwrap(vk::enumerateInstanceExtensionProperties(), "vkEnumerateInstanceExtensionProperties"));
#endif
        const eastl::vector<vk::LayerProperties> availableLayers = toEastlVector(vkUnwrap(vk::enumerateInstanceLayerProperties(), "vkEnumerateInstanceLayerProperties"));
        auto extName = [](const vk::ExtensionProperties &ext) { return ext.extensionName.data(); };
        auto layerName = [](const vk::LayerProperties &layer) { return layer.layerName.data(); };
        selection.validationEnabled = gSynchronizationValidationEnabled;

        constexpr const char *OptionalExtensions[] = {
            "VK_KHR_surface",
            VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME,
#if defined(__APPLE__)
            "VK_EXT_metal_surface",
#endif
#if defined(_WIN32)
            "VK_KHR_win32_surface",
#endif
#if defined(__ANDROID__)
            "VK_KHR_android_surface",
#endif
#if defined(__OHOS__)
            "VK_OHOS_surface",
#endif
#if defined(VK_USE_PLATFORM_WAYLAND_KHR)
            "VK_KHR_wayland_surface",
#endif
#if defined(VK_USE_PLATFORM_XCB_KHR)
            "VK_KHR_xcb_surface",
#endif
#if defined(VK_USE_PLATFORM_XLIB_KHR)
            "VK_KHR_xlib_surface",
#endif
        };
        for (const char *ext : OptionalExtensions)
        {
            if (containsName(availableExtensions, ext, extName))
            {
                selection.enabledExtensions.push_back(ext);
            }
        }
        if (containsName(availableExtensions, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME, extName))
        {
            selection.enabledExtensions.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
            selection.instanceFlags |= vk::InstanceCreateFlagBits::eEnumeratePortabilityKHR;
        }
        selection.debugUtilsEnabled = containsName(availableExtensions, DebugUtilsExtensionName, extName);
        if (selection.debugUtilsEnabled)
        {
            selection.enabledExtensions.push_back(DebugUtilsExtensionName);
        }

        if (selection.validationEnabled)
        {
            GVM_REQUIRE(containsName(availableLayers, ValidationLayerName, layerName),
                "VKInstance::init requested Vulkan validation, but VK_LAYER_KHRONOS_validation is unavailable.");
            GVM_REQUIRE(selection.debugUtilsEnabled,
                "VKInstance::init requested Vulkan validation, but VK_EXT_debug_utils is unavailable.");
            selection.enabledLayers.push_back(ValidationLayerName);
            const auto layerExtensions = toEastlVector(vkUnwrap(vk::enumerateInstanceExtensionProperties(std::string{ValidationLayerName}), "vkEnumerateInstanceExtensionProperties"));
            GVM_REQUIRE(containsName(availableExtensions, ValidationFeaturesExtensionName, extName) ||
                containsName(layerExtensions, ValidationFeaturesExtensionName, extName),
                "Synchronization validation requires VK_EXT_validation_features.");
            selection.enabledExtensions.push_back(ValidationFeaturesExtensionName);
            selection.debugMessengerCreateInfo.messageSeverity =
                vk::DebugUtilsMessageSeverityFlagBitsEXT::eWarning | vk::DebugUtilsMessageSeverityFlagBitsEXT::eError;
            selection.debugMessengerCreateInfo.messageType =
                vk::DebugUtilsMessageTypeFlagBitsEXT::eGeneral | vk::DebugUtilsMessageTypeFlagBitsEXT::eValidation | vk::DebugUtilsMessageTypeFlagBitsEXT::ePerformance;
            selection.debugMessengerCreateInfo.pfnUserCallback = handleValidationMessage;
        }
    }

    void VKInstance::createVulkanInstance(InstanceSelection &selection)
    {
        const vk::ApplicationInfo appInfo{"GVMRHI", VK_MAKE_VERSION(1, 0, 0), "GVM", VK_MAKE_VERSION(1, 0, 0), VulkanApiVersion};
        vk::InstanceCreateInfo createInfo = {};
        createInfo.flags = selection.instanceFlags;
        createInfo.pApplicationInfo = &appInfo;
        createInfo.enabledExtensionCount = static_cast<uint32_t>(selection.enabledExtensions.size());
        createInfo.ppEnabledExtensionNames = selection.enabledExtensions.data();
        createInfo.enabledLayerCount = static_cast<uint32_t>(selection.enabledLayers.size());
        createInfo.ppEnabledLayerNames = selection.enabledLayers.data();
        if (selection.validationEnabled)
        {
            selection.validationFeatures.enabledValidationFeatureCount = 1u;
            selection.validationFeatures.pEnabledValidationFeatures = &selection.validationFeature;
            selection.debugMessengerCreateInfo.pNext = &selection.validationFeatures;
            createInfo.pNext = &selection.debugMessengerCreateInfo;
        }
        auto identity = [](const char *name) { return name; };
        GVMLogInfo(this, VulkanBackendLogCategory,
            "event=instance_create enabled_extension_count={} enabled_extensions=[{}] enabled_layer_count={} enabled_layers=[{}]",
            selection.enabledExtensions.size(), joinCommaSeparated(selection.enabledExtensions, identity).c_str(),
            selection.enabledLayers.size(), joinCommaSeparated(selection.enabledLayers, identity).c_str());

#if defined(__APPLE__) && TARGET_OS_OSX
        VkDirectDriverLoadingInfoLUNARG driverInfo = {VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_INFO_LUNARG};
        driverInfo.pfnGetInstanceProcAddr = getKosmicKrispProcAddr();
        VkDirectDriverLoadingListLUNARG drivers = {VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_LIST_LUNARG};
        drivers.pNext = createInfo.pNext;
        drivers.mode = VK_DIRECT_DRIVER_LOADING_MODE_EXCLUSIVE_LUNARG;
        drivers.driverCount = 1u;
        drivers.pDrivers = &driverInfo;
        createInfo.pNext = &drivers;
#endif
        mInstance = vkUnwrap(vk::createInstanceUnique(createInfo), "vkCreateInstance");
        mDebugUtilsEnabled = selection.debugUtilsEnabled;
        volkLoadInstance(static_cast<VkInstance>(mInstance.get()));
        VULKAN_HPP_DEFAULT_DISPATCHER.init(mInstance.get());
    }

    void VKInstance::createDebugMessenger(InstanceSelection &selection)
    {
        if (selection.validationEnabled)
        {
            selection.debugMessengerCreateInfo.pUserData = this;
            mDebugMessenger = vkUnwrap(mInstance->createDebugUtilsMessengerEXTUnique(selection.debugMessengerCreateInfo), "vkCreateDebugUtilsMessengerEXT");
            GVMLogInfo(this, VulkanBackendLogCategory, "event=instance_validation_enabled enabled_features=[synchronization_validation]");
        }
    }

    Device VKInstance::createDevice()
    {
        GVM_REQUIRE(!mDestroyed, "VKInstance::createDevice was called after the instance was destroyed.");
        if (!mInstance)
        {
            init();
        }
        GVM_REQUIRE(mDevice == nullptr || !static_cast<VKDevice *>(mDevice)->isDestroyed(),
            "VKInstance::createDevice cannot recreate a destroyed Vulkan device.");
        if (mDevice == nullptr)
        {
            auto device = eastl::make_unique<VKDevice>();
            device->init(this);
            mDevice = device.release();
        }
        return mDevice;
    }

    Swapchain VKInstance::createSwapchain(const SwapchainDescriptor &descriptor)
    {
        GVM_REQUIRE(!mDestroyed, "VKInstance::createSwapchain was called after the instance was destroyed.");
        auto *device = static_cast<VKDevice *>(createDevice());
        GVM_REQUIRE(mSwapchain == nullptr || !static_cast<VKSwapchain *>(mSwapchain)->isDestroyed(),
            "VKInstance::createSwapchain cannot recreate a destroyed Vulkan swapchain.");
        if (mSwapchain == nullptr)
        {
            auto swapchain = eastl::make_unique<VKSwapchain>();
            swapchain->init(device, descriptor);
            mSwapchain = swapchain.release();
        }
        return mSwapchain;
    }

    void VKInstance::setLoggingConfig(const LoggingConfig &config)
    {
        GVM_REQUIRE(!mDestroyed, "VKInstance::setLoggingConfig was called after the instance was destroyed.");
        if (!mLogContext)
        {
            mLogContext = eastl::make_shared<Internal::LogContext>(GraphicsBackend::Vulkan);
        }
        if (!mLogger)
        {
            mLogger = Internal::createPublicLogger(mLogContext);
        }
        mLogContext->configure(config);
        mDescriptor.hasLoggingConfig = True;
        mDescriptor.logging = config;
    }

    void VKInstance::destroy()
    {
        if (mDestroyed)
        {
            return;
        }
        GVMLogInfo(this, VulkanBackendLogCategory, "event=instance_destroy_begin has_swapchain={} has_device={}",
            mSwapchain != nullptr, mDevice != nullptr);
        if (mSwapchain != nullptr)
        {
            mSwapchain->destroy();
            delete mSwapchain;
            mSwapchain = nullptr;
        }
        if (mDevice != nullptr)
        {
            mDevice->destroy();
            delete mDevice;
            mDevice = nullptr;
        }
        mDebugMessenger.reset();
        mInstance.reset();
        mDestroyed = true;
        GVMLogInfo(this, VulkanBackendLogCategory, "event=instance_destroy_end");
        if (mLogger != nullptr)
        {
            mLogger->flush();
        }
        mLogger = nullptr;
        mLogContext.reset();
    }
} // namespace GVM::RHI::Vulkan

namespace GVM::RHI
{
    Instance GVM_RHI_VULKAN_INTERNAL_createInstance(const InstanceDescriptor &descriptor)
    {
        auto instance = eastl::make_unique<Vulkan::VKInstance>();
        instance->init(descriptor);
        return instance.release();
    }
} // namespace GVM::RHI
