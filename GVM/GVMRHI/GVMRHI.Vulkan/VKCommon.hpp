#pragma once

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif

#ifndef VULKAN_HPP_NO_EXCEPTIONS
#define VULKAN_HPP_NO_EXCEPTIONS 1
#endif

#ifndef VULKAN_HPP_ASSERT_ON_RESULT
#define VULKAN_HPP_ASSERT_ON_RESULT(...) ((void)0)
#endif

#ifndef VULKAN_HPP_DISPATCH_LOADER_DYNAMIC
#define VULKAN_HPP_DISPATCH_LOADER_DYNAMIC 1
#endif

#ifndef VULKAN_HPP_STORAGE_SHARED
#define VULKAN_HPP_STORAGE_SHARED 1
#endif

#if defined(GVMRHI_EXPORTS) && !defined(VULKAN_HPP_STORAGE_SHARED_EXPORT)
#define VULKAN_HPP_STORAGE_SHARED_EXPORT 1
#endif

#if defined(_WIN32) && !defined(VK_USE_PLATFORM_WIN32_KHR)
#define VK_USE_PLATFORM_WIN32_KHR 1
#endif

#if defined(__APPLE__) && !defined(VK_USE_PLATFORM_METAL_EXT)
#define VK_USE_PLATFORM_METAL_EXT 1
#endif

#if defined(__ANDROID__) && !defined(VK_USE_PLATFORM_ANDROID_KHR)
#define VK_USE_PLATFORM_ANDROID_KHR 1
#endif

#if defined(__OHOS__) && !defined(VK_USE_PLATFORM_OHOS)
#define VK_USE_PLATFORM_OHOS 1
#endif

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX 1
#endif
#include <windows.h>
#endif

#if defined(__linux__) && !defined(__ANDROID__) && !defined(__OHOS__) && defined(__has_include)
#if __has_include(<wayland-client.h>) && !defined(VK_USE_PLATFORM_WAYLAND_KHR)
#define VK_USE_PLATFORM_WAYLAND_KHR 1
#include <wayland-client.h>
#endif
#if __has_include(<xcb/xcb.h>) && !defined(VK_USE_PLATFORM_XCB_KHR)
#define VK_USE_PLATFORM_XCB_KHR 1
#include <xcb/xcb.h>
#endif
#if __has_include(<X11/Xlib.h>) && !defined(VK_USE_PLATFORM_XLIB_KHR)
#define VK_USE_PLATFORM_XLIB_KHR 1
#include <X11/Xlib.h>
#undef Bool
#undef True
#undef False
#undef None
#undef Success
#undef Always
#undef Status
#endif
#endif

#ifndef VMA_STATIC_VULKAN_FUNCTIONS
#define VMA_STATIC_VULKAN_FUNCTIONS 0
#endif

#ifndef VMA_DYNAMIC_VULKAN_FUNCTIONS
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1
#endif

#include <volk.h>
#include <vulkan/vulkan.hpp>
#include <vk_mem_alloc.h>

#if defined(__OHOS__) && !defined(VK_OHOS_SURFACE_EXTENSION_NAME)
#define VK_OHOS_SURFACE_SPEC_VERSION 1
#define VK_OHOS_SURFACE_EXTENSION_NAME "VK_OHOS_surface"
#ifndef VK_STRUCTURE_TYPE_SURFACE_CREATE_INFO_OHOS
#define VK_STRUCTURE_TYPE_SURFACE_CREATE_INFO_OHOS static_cast<VkStructureType>(1000685000)
#endif
typedef struct NativeWindow OHNativeWindow;
typedef VkFlags VkSurfaceCreateFlagsOHOS;
typedef struct VkSurfaceCreateInfoOHOS
{
    VkStructureType sType;
    const void *pNext;
    VkSurfaceCreateFlagsOHOS flags;
    OHNativeWindow *window;
} VkSurfaceCreateInfoOHOS;
typedef VkResult(VKAPI_PTR *PFN_vkCreateSurfaceOHOS)(
    VkInstance instance,
    const VkSurfaceCreateInfoOHOS *pCreateInfo,
    const VkAllocationCallbacks *pAllocator,
    VkSurfaceKHR *pSurface);
#endif

#include <GVMRHI/GVMAssert.hpp>
#include <GVMRHI/GVMRHI.hpp>

#include <EASTL/shared_ptr.h>
#include <EASTL/string.h>
#include <EASTL/sort.h>
#include <EASTL/vector.h>

#include <EASTL/atomic.h>
#include <mutex>

namespace GVM::RHI::Vulkan
{
    inline constexpr uint32_t VulkanApiVersion = VK_API_VERSION_1_3;
    using Mutex = std::mutex;

    /// Wraps std::scoped_lock with an explicit deduction guide for Android NDK toolchains.
    template <typename... Mutexes>
    class ScopedLock : public std::scoped_lock<Mutexes...>
    {
    public:
        /// Locks all supplied mutexes for the lifetime of this scoped guard.
        explicit ScopedLock(Mutexes &...mutexes)
            : std::scoped_lock<Mutexes...>(mutexes...)
        {
        }
    };

    template <typename... Mutexes>
    ScopedLock(Mutexes &...) -> ScopedLock<Mutexes...>;

    template <typename Container>
    auto toEastlVector(const Container &container)
    {
        using ValueType = typename Container::value_type;
        eastl::vector<ValueType> result;
        result.reserve(container.size());
        for (const ValueType &value : container)
        {
            result.push_back(value);
        }
        return result;
    }

    /** Logs a failed Vulkan result and aborts immediately without exception unwinding. */
    [[noreturn]] inline void vkFailFast(vk::Result result, const char *operation) noexcept
    {
        const std::string detail = std::string(operation != nullptr ? operation : "Vulkan call") +
            " failed with VkResult " + std::to_string(static_cast<int>(result)) +
            " (" + vk::to_string(result) + ").";
        GVM_FATAL(detail.c_str());
    }

    /** Unwraps a vulkan.hpp ResultValue after verifying vk::Result::eSuccess. */
    template <typename T>
    [[nodiscard]] T vkUnwrap(vk::ResultValue<T> &&resultValue, const char *operation)
    {
        if (resultValue.result != vk::Result::eSuccess) [[unlikely]]
        {
            vkFailFast(resultValue.result, operation);
        }
        return std::move(resultValue.value);
    }

    /** Verifies a vulkan.hpp vk::Result is eSuccess, terminating with diagnostics otherwise. */
    inline void vkCheck(vk::Result result, const char *operation) noexcept
    {
        if (result != vk::Result::eSuccess) [[unlikely]]
        {
            vkFailFast(result, operation);
        }
    }

    /** Queue timeline value signaled by a submission; 0 means no submission and is already retired. */
    using VKSubmissionSerial = uint64_t;

    /** Bounds backend timeline storage for the main, compute, and transfer queue selections. */
    inline constexpr uint32_t MaxDeviceQueues = 3u;

    /** Color pixel-local reads stay in GENERAL across color, input attachment, and descriptor views for Vulkan/MoltenVK compatibility. */
    [[nodiscard]] inline constexpr vk::ImageLayout resolvePixelLocalColorInputLayout() noexcept
    {
        return vk::ImageLayout::eGeneral;
    }

    class VKInstance;
    class VKDevice;
    class VKQueue;
    class VKQuerySet;
    class VKSwapchain;
    class VKCommandEncoder;
    struct VKCommandBufferContext;
    class VKTaskDependencyResolver;
    class VKBlitPassEncoder;
    class VKComputePassEncoder;
    class VKRenderPassEncoder;
    class VKBuffer;
    class VKTexture;
    class VKTextureView;
    class VKSampler;
    class VKShaderModule;
    class VKBindGroupLayout;
    class VKBindGroup;
    class VKResourceStateDB;
    class VKPresentManager;
    class VKPipelineLayout;
    class VKComputePipeline;
    class VKRenderPipeline;
    class VKTransientDescriptorAllocator;
} // namespace GVM::RHI::Vulkan
