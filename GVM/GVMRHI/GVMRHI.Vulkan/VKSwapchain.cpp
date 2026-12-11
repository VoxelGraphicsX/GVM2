#include "VKSwapchain.hpp"
#include "VKCommandEncoder.hpp"

#include "VKDevice.hpp"
#include "VKDiagnostics.hpp"
#include "VKEnumUtils.hpp"
#include "VKInstance.hpp"
#include "VKQueue.hpp"
#include "VKSyncUtils.hpp"
#include "VKTaskDependencyResolver.hpp"
#include "VKTexture.hpp"
#include "Private/TimeUtils.hpp"

#include <GVMRHI/GVMCpuProbe.hpp>

#if defined(__APPLE__)
#include <vulkan/vulkan_metal.h>
#endif

#include <EASTL/algorithm.h>
#include <EASTL/numeric_limits.h>
#include <EASTL/string.h>
#include <chrono>
#include <cstdint>

namespace GVM::RHI::Vulkan
{
    namespace
    {
        constexpr eastl::string_view SwapchainLogCategory = "gvmrhi.vulkan.swapchain";
        constexpr uint64_t kHostGpuWaitTimeoutNanoseconds = 2'000'000'000ull;
        constexpr uint32_t PreferredSwapchainImageCount = 3u;
        constexpr uint32_t MaxFramesInFlight = 3u;
        constexpr uint32_t InvalidSwapchainImageIndex = eastl::numeric_limits<uint32_t>::max();
        constexpr vk::Format PreferredSurfaceFormats[] = {
            vk::Format::eB8G8R8A8Unorm, vk::Format::eB8G8R8A8Srgb, vk::Format::eR8G8B8A8Unorm, vk::Format::eR8G8B8A8Srgb,
        };

        /** Maps a Vulkan swapchain surface format to its corresponding GVM TextureFormat. */
        TextureFormat translateSurfaceFormat(vk::Format format)
        {
            switch (format)
            {
            case vk::Format::eB8G8R8A8Unorm: return TextureFormat::BGRA8Unorm;
            case vk::Format::eB8G8R8A8Srgb: return TextureFormat::BGRA8UnormSrgb;
            case vk::Format::eR8G8B8A8Unorm: return TextureFormat::RGBA8Unorm;
            case vk::Format::eR8G8B8A8Srgb: return TextureFormat::RGBA8UnormSrgb;
            default: return TextureFormat::Undefined;
            }
        }

        /** Visits all supported Vulkan surface formats in preferred sRGB-nonlinear order followed by any mappable fallback. */
        template <typename Fn>
        void forEachRankedSurfaceFormat(const eastl::vector<vk::SurfaceFormatKHR> &formats, Fn &&fn)
        {
            for (vk::Format preferred : PreferredSurfaceFormats)
            {
                for (const vk::SurfaceFormatKHR &format : formats)
                {
                    if (format.format == preferred && format.colorSpace == vk::ColorSpaceKHR::eSrgbNonlinear)
                    {
                        if (!fn(format, translateSurfaceFormat(preferred)))
                        {
                            return;
                        }
                    }
                }
            }
            for (const vk::SurfaceFormatKHR &format : formats)
            {
                const TextureFormat translated = translateSurfaceFormat(format.format);
                if (translated != TextureFormat::Undefined && !fn(format, translated))
                {
                    return;
                }
            }
        }

        /** Returns the supported GVM texture formats for a Vulkan surface ordered by preference. */
        eastl::vector<TextureFormat> collectSupportedFormats(const eastl::vector<vk::SurfaceFormatKHR> &formats)
        {
            eastl::vector<TextureFormat> result;
            result.reserve(formats.size());
            forEachRankedSurfaceFormat(formats, [&](const vk::SurfaceFormatKHR &, TextureFormat translated)
            {
                if (eastl::find(result.begin(), result.end(), translated) == result.end())
                {
                    result.push_back(translated);
                }
                return true;
            });
            return result;
        }

        /** Selects the best supported surface format for swapchain creation. */
        vk::SurfaceFormatKHR selectSurfaceFormat(const eastl::vector<vk::SurfaceFormatKHR> &formats)
        {
            GVM_REQUIRE(!formats.empty(), "VKSwapchain requires at least one supported surface format.");
            vk::SurfaceFormatKHR selected = {};
            bool found = false;
            forEachRankedSurfaceFormat(formats, [&](const vk::SurfaceFormatKHR &format, TextureFormat)
            {
                selected = format;
                found = true;
                return false;
            });
            GVM_REQUIRE(found, "VKSwapchain could not map any supported surface format to a GVM texture format.");
            return selected;
        }

        /** Selects Mailbox > Immediate > Fifo from the available present modes. */
        vk::PresentModeKHR selectPresentMode(const eastl::vector<vk::PresentModeKHR> &presentModes)
        {
            for (vk::PresentModeKHR preferred : {vk::PresentModeKHR::eMailbox, vk::PresentModeKHR::eImmediate})
            {
                if (eastl::find(presentModes.begin(), presentModes.end(), preferred) != presentModes.end())
                {
                    return preferred;
                }
            }
            return vk::PresentModeKHR::eFifo;
        }

        /** Formats a Vulkan present mode enum as a short diagnostic name. */
        const char *presentModeName(vk::PresentModeKHR presentMode)
        {
            switch (presentMode)
            {
            case vk::PresentModeKHR::eImmediate: return "Immediate";
            case vk::PresentModeKHR::eMailbox: return "Mailbox";
            case vk::PresentModeKHR::eFifo: return "Fifo";
            case vk::PresentModeKHR::eFifoRelaxed: return "FifoRelaxed";
            case vk::PresentModeKHR::eSharedDemandRefresh: return "SharedDemandRefresh";
            case vk::PresentModeKHR::eSharedContinuousRefresh: return "SharedContinuousRefresh";
            default: return "Unknown";
            }
        }

        /** Selects the first supported composite alpha mode in preference order. */
        vk::CompositeAlphaFlagBitsKHR selectCompositeAlpha(vk::CompositeAlphaFlagsKHR supported)
        {
            for (vk::CompositeAlphaFlagBitsKHR candidate : {
                     vk::CompositeAlphaFlagBitsKHR::eOpaque, vk::CompositeAlphaFlagBitsKHR::ePreMultiplied,
                     vk::CompositeAlphaFlagBitsKHR::ePostMultiplied, vk::CompositeAlphaFlagBitsKHR::eInherit})
            {
                if ((supported & candidate) == candidate)
                {
                    return candidate;
                }
            }
            return vk::CompositeAlphaFlagBitsKHR::eOpaque;
        }

        /** Resolves the swapchain extent from surface capabilities and optional extent hints. */
        vk::Extent2D resolveSwapchainExtent(const vk::SurfaceCapabilitiesKHR &caps, const SwapchainDescriptor &descriptor)
        {
            if (caps.currentExtent.width != eastl::numeric_limits<uint32_t>::max())
            {
                return caps.currentExtent;
            }
            if (caps.maxImageExtent.width == 0u || caps.maxImageExtent.height == 0u)
            {
                return {0u, 0u};
            }
            const NativeSurfaceDescriptor &nativeSurface = descriptor.nativeSurface;
            const uint32_t rawW = nativeSurface.hasExtentHint != False ? nativeSurface.extentHint.width : 1u;
            const uint32_t rawH = nativeSurface.hasExtentHint != False ? nativeSurface.extentHint.height : 1u;
            return {
                eastl::max(eastl::clamp(rawW, caps.minImageExtent.width, caps.maxImageExtent.width), 1u),
                eastl::max(eastl::clamp(rawH, caps.minImageExtent.height, caps.maxImageExtent.height), 1u)};
        }

        /** Maps vkAcquireNextImageKHR results to SwapchainNextTextureQueryStatus. */
        SwapchainNextTextureQueryStatus translateAcquireStatus(vk::Result result)
        {
            switch (result)
            {
            case vk::Result::eSuccess:
            case vk::Result::eSuboptimalKHR: return SwapchainNextTextureQueryStatus::Success;
            case vk::Result::eTimeout: return SwapchainNextTextureQueryStatus::Timeout;
            case vk::Result::eErrorOutOfDateKHR: return SwapchainNextTextureQueryStatus::Outdated;
            case vk::Result::eErrorOutOfHostMemory:
            case vk::Result::eErrorOutOfDeviceMemory: return SwapchainNextTextureQueryStatus::OutOfMemory;
            default: return SwapchainNextTextureQueryStatus::Lost;
            }
        }

        /** Records the full-image external state of a swapchain texture in the queue state database. */
        void recordSwapchainImageExternalState(
            VKQueue *queue, VKTexture &texture, vk::ImageLayout layout, vk::PipelineStageFlags2 stageMask, vk::AccessFlags2 accessMask)
        {
            if (queue != nullptr)
            {
                queue->getResourceStateDB().recordExternalTextureState(
                    texture, TextureAspect::All, 0u, texture.getMipLevelCount(), 0u, texture.getCachedArrayLayerCount(),
                    layout, stageMask, accessMask);
            }
        }
    } // namespace

    void VKPresentManager::reset() { ScopedLock lock(mMutex); mActive.clear(); }

    void VKPresentManager::setDirectPresentAcquireState(
        const VKTexture *texture, vk::Semaphore acquireSemaphore, vk::PipelineStageFlags2 waitStageMask, vk::Semaphore renderCompleteSemaphore)
    {
        GVM_REQUIRE(texture != nullptr, "VKPresentManager::setDirectPresentAcquireState requires a valid texture.");
        ScopedLock lock(mMutex);
        if (ActivePresentEntry *existing = findEntryLocked(texture))
        {
            *existing = {texture, acquireSemaphore, waitStageMask, renderCompleteSemaphore, true, false};
            return;
        }
        mActive.push_back({texture, acquireSemaphore, waitStageMask, renderCompleteSemaphore, true, false});
    }

    bool VKPresentManager::setDirectPresentFirstUse(const VKTexture &texture, vk::PipelineStageFlags2 stageMask)
    {
        ScopedLock lock(mMutex);
        if (mActive.empty())
        {
            return false;
        }
        ActivePresentEntry *entry = findEntryLocked(&texture);
        if (entry == nullptr || (!entry->acquirePending && !entry->submissionArmed) || entry->acquireStageMask != vk::PipelineStageFlags2{})
        {
            return false;
        }
        entry->acquireStageMask = stageMask;
        return entry->acquirePending;
    }

    void VKPresentManager::setDirectPresentSubmissionArmed(const VKTexture *texture)
    {
        ScopedLock lock(mMutex);
        ActivePresentEntry *entry = findEntryLocked(texture);
        GVM_REQUIRE(entry != nullptr, "VKPresentManager::setDirectPresentSubmissionArmed requires an active swapchain texture.");
        entry->acquireSemaphore = nullptr;
        entry->acquireStageMask = {};
        entry->acquirePending = false;
        entry->submissionArmed = true;
    }

    void VKPresentManager::setDirectPresentPresented(const VKTexture *texture)
    {
        ScopedLock lock(mMutex);
        for (size_t i = 0u; i < mActive.size(); ++i)
        {
            if (mActive[i].texture == texture)
            {
                mActive.erase(mActive.begin() + static_cast<ptrdiff_t>(i));
                return;
            }
        }
    }

    bool VKPresentManager::hasActive() const { ScopedLock lock(mMutex); return !mActive.empty(); }

    bool VKPresentManager::isDirectPresentSubmissionArmed(const VKTexture *texture) const
    {
        ScopedLock lock(mMutex);
        const ActivePresentEntry *entry = findEntryLocked(texture);
        return entry != nullptr && entry->submissionArmed;
    }

    bool VKPresentManager::tryGetDirectPresentSubmitSync(const VKTexture *texture, DirectPresentSubmitSync &outSync) const
    {
        ScopedLock lock(mMutex);
        const ActivePresentEntry *entry = findEntryLocked(texture);
        if (entry == nullptr || (!entry->acquirePending && !entry->submissionArmed) || !static_cast<bool>(entry->renderCompleteSemaphore))
        {
            outSync = {};
            return false;
        }
        outSync = {texture, entry->acquirePending ? entry->acquireSemaphore : entry->renderCompleteSemaphore,
            entry->acquireStageMask, entry->renderCompleteSemaphore};
        return true;
    }

    bool VKPresentManager::tryFindPendingDirectPresentSubmit(const eastl::vector<Texture> &retainedTextures, DirectPresentSubmitSync &outSync) const
    {
        ScopedLock lock(mMutex);
        outSync = {};
        if (mActive.empty())
        {
            return false;
        }
        for (const Texture &handle : retainedTextures)
        {
            auto *texture = static_cast<const VKTexture *>(handle.get());
            const ActivePresentEntry *entry = findEntryLocked(texture);
            if (entry == nullptr || (!entry->acquirePending && !entry->submissionArmed) || !static_cast<bool>(entry->renderCompleteSemaphore))
            {
                continue;
            }
            GVM_REQUIRE(outSync.texture == nullptr || outSync.texture == texture,
                "VKPresentManager found multiple pending direct-present swapchain textures in a single submission.");
            outSync = {texture, entry->acquirePending ? entry->acquireSemaphore : entry->renderCompleteSemaphore,
                entry->acquireStageMask, entry->renderCompleteSemaphore};
        }
        return outSync.texture != nullptr;
    }

    vk::Semaphore VKPresentManager::getDirectPresentRenderCompleteSemaphore(const VKTexture *texture) const
    {
        ScopedLock lock(mMutex);
        const ActivePresentEntry *entry = findEntryLocked(texture);
        return entry != nullptr ? entry->renderCompleteSemaphore : vk::Semaphore{};
    }

    VKPresentManager::ActivePresentEntry *VKPresentManager::findEntryLocked(const VKTexture *texture)
    {
        return const_cast<ActivePresentEntry *>(static_cast<const VKPresentManager *>(this)->findEntryLocked(texture));
    }

    const VKPresentManager::ActivePresentEntry *VKPresentManager::findEntryLocked(const VKTexture *texture) const
    {
        for (const ActivePresentEntry &entry : mActive)
        {
            if (entry.texture == texture)
            {
                return &entry;
            }
        }
        return nullptr;
    }

    void VKSwapchain::init(VKDevice *device, const SwapchainDescriptor &descriptor)
    {
        GVM_REQUIRE(device != nullptr && descriptor.nativeSurface.surface != nullptr,
            "VKSwapchain::init requires a valid Vulkan device and descriptor.nativeSurface.surface.");
        GVM_REQUIRE(device->getCapabilities().supportsSwapchain(),
            "VKSwapchain::init requires VK_KHR_swapchain support on the selected Vulkan device.");

        mDevice = device;
        mLogger = device->getLogger();
        mLogContext = device->getLogContext();
        mQueue = device->getMainQueueImpl();
        mDescriptor = descriptor;
        mSurface = createSurface(descriptor);
        GVMLogInfo(this, SwapchainLogCategory, "event=swapchain_init_begin queue_family_index={} frames_in_flight={}",
            mQueue != nullptr ? mQueue->getQueueFamilyIndex() : 0u, MaxFramesInFlight);

        GVM_REQUIRE(vkUnwrap(mDevice->getPhysicalDevice().getSurfaceSupportKHR(mQueue->getQueueFamilyIndex(), mSurface.get()),
            "vkGetPhysicalDeviceSurfaceSupportKHR") != vk::False,
            "VKSwapchain::init requires a queue family that supports presentation to the requested surface.");

        mPresentFrames.clear();
        mPresentFrames.reserve(MaxFramesInFlight);
        for (uint32_t i = 0u; i < MaxFramesInFlight; ++i)
        {
            PresentFrame frame = {};
            frame.imageAvailableSemaphore = vkUnwrap(mDevice->getNativeDevice().createSemaphoreUnique(vk::SemaphoreCreateInfo{}), "vkCreateSemaphore");
            mPresentFrames.push_back(eastl::move(frame));
        }

        recreateSwapchain(querySurfaceConfig());
        GVMLogInfo(this, SwapchainLogCategory, "event=swapchain_init_end present_frame_count={}", mPresentFrames.size());
    }

    uint32_t VKSwapchain::acquirePresentFrameSlot()
    {
        GVM_REQUIRE(!mPresentFrames.empty(), "VKSwapchain::acquirePresentFrameSlot requires at least one present frame slot.");

        const uint32_t frameCount = static_cast<uint32_t>(mPresentFrames.size());
        uint32_t selectedSlot = InvalidSwapchainImageIndex;
        uint32_t oldestSlot = mNextFrameSlotCursor % frameCount;
        uint64_t oldestSubmissionId = eastl::numeric_limits<uint64_t>::max();

        for (uint32_t offset = 0u; offset < frameCount; ++offset)
        {
            const uint32_t slot = (mNextFrameSlotCursor + offset) % frameCount;
            PresentFrame &frame = mPresentFrames[slot];
            if (frame.submissionSerial == 0u)
            {
                selectedSlot = slot;
                break;
            }
            if (frame.submissionSerial < oldestSubmissionId)
            {
                oldestSubmissionId = frame.submissionSerial;
                oldestSlot = slot;
            }
            if (mQueue != nullptr && mQueue->isRetired(frame.submissionSerial))
            {
                frame.submissionSerial = 0u;
                selectedSlot = slot;
                break;
            }
            if (mQueue != nullptr && mQueue->isSubmissionSignaled(frame.submissionSerial))
            {
                mQueue->waitForSubmission(frame.submissionSerial, "swapchain_direct_completed_frame_context_reclaim");
                frame.submissionSerial = 0u;
                selectedSlot = slot;
                break;
            }
        }

        if (selectedSlot == InvalidSwapchainImageIndex)
        {
            PresentFrame &frame = mPresentFrames[oldestSlot];
            if (mQueue != nullptr)
            {
                mQueue->waitForSubmission(frame.submissionSerial, "swapchain_direct_frame_context_exhausted");
            }
            frame.submissionSerial = 0u;
            selectedSlot = oldestSlot;
        }

        mCurrentFrameSlot = selectedSlot;
        mNextFrameSlotCursor = (selectedSlot + 1u) % frameCount;
        return selectedSlot;
    }

    const eastl::shared_ptr<Internal::LogContext> &VKSwapchain::getLogContext() const { return mLogContext; }
    Logger VKSwapchain::getLogger() const { return mLogger; }

    MultipleElements<TextureFormat> VKSwapchain::getSupportedFormats() const
    {
        MultipleElements<TextureFormat> supportedFormats;
        supportedFormats = collectSupportedFormats(toEastlVector(vkUnwrap(mDevice->getPhysicalDevice().getSurfaceFormatsKHR(mSurface.get()), "vkGetPhysicalDeviceSurfaceFormatsKHR")));
        return supportedFormats;
    }

    TextureFormat VKSwapchain::getPreferredFormat() const
    {
        return mSwapchainTextureFormat != TextureFormat::Undefined ? mSwapchainTextureFormat : querySurfaceConfig().format;
    }

    SwapchainQueryResult VKSwapchain::queryNextTexture()
    {
        if (mDestroyed)
        {
            return {.texture = {}, .status = SwapchainNextTextureQueryStatus::Lost};
        }
        const SurfaceConfig config = querySurfaceConfig();
        if (config.extent.width == 0u || config.extent.height == 0u)
        {
            if (mSwapchain)
            {
                waitForAllPresentFrames();
                destroyDirectSwapchainTextures();
                mSwapchainImages.clear();
                mSwapchainImageStates.clear();
                mSwapchain.reset();
                mSwapchainExtent = vk::Extent2D{0u, 0u};
            }
            return mCurrentResult = {.texture = {}, .status = SwapchainNextTextureQueryStatus::Outdated};
        }
        if (!mSwapchain || mSwapchainExtent != config.extent || mSwapchainTextureFormat != config.format)
        {
            recreateSwapchain(config);
        }
        return queryNextTextureDirect();
    }

    void VKSwapchain::present()
    {
        if (mDestroyed || !mSwapchain || mDevice == nullptr)
        {
            return;
        }
        mDevice->ensureUsable("VKSwapchain::present");
        presentDirectSwapchainImage();
    }

    void VKSwapchain::destroy()
    {
        if (mDestroyed)
        {
            return;
        }
        GVMLogWarn(this, SwapchainLogCategory, "event=swapchain_destroy_begin");
        if (mQueue != nullptr)
        {
            mQueue->waitForSubmission(mQueue->getMostRecentSubmissionSerial(), "swapchain_destroy");
        }
        waitForAllPresentFrames();
        destroyDirectSwapchainTextures();
        mSwapchainImages.clear();
        mSwapchainImageStates.clear();
        mSwapchain.reset();
        mSurface.reset();
        mPresentFrames.clear();
        mQueue = nullptr;
        mDevice = nullptr;
        mDestroyed = true;
        GVMLogWarn(this, SwapchainLogCategory, "event=swapchain_destroy_end");
        mLogger = nullptr;
        mLogContext.reset();
    }

    VKSwapchain::SurfaceConfig VKSwapchain::querySurfaceConfig() const
    {
        const vk::SurfaceCapabilitiesKHR caps = vkUnwrap(mDevice->getPhysicalDevice().getSurfaceCapabilitiesKHR(mSurface.get()), "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
        GVM_REQUIRE((caps.supportedUsageFlags & vk::ImageUsageFlagBits::eColorAttachment) == vk::ImageUsageFlagBits::eColorAttachment,
            "Vulkan surface must support color-attachment swapchain images.");
        const auto formats = toEastlVector(vkUnwrap(mDevice->getPhysicalDevice().getSurfaceFormatsKHR(mSurface.get()), "vkGetPhysicalDeviceSurfaceFormatsKHR"));
        const auto presentModes = toEastlVector(vkUnwrap(mDevice->getPhysicalDevice().getSurfacePresentModesKHR(mSurface.get()), "vkGetPhysicalDeviceSurfacePresentModesKHR"));
        const vk::SurfaceFormatKHR surfaceFormat = selectSurfaceFormat(formats);
        uint32_t imageCount = eastl::max(caps.minImageCount, PreferredSwapchainImageCount);
        if (caps.maxImageCount != 0u)
        {
            imageCount = eastl::min(imageCount, caps.maxImageCount);
        }
        return {
            .format = translateSurfaceFormat(surfaceFormat.format),
            .colorSpace = surfaceFormat.colorSpace,
            .presentMode = selectPresentMode(presentModes),
            .supportedPresentModes = presentModes,
            .extent = resolveSwapchainExtent(caps, mDescriptor),
            .imageCount = imageCount,
            .currentTransform = caps.currentTransform,
            .compositeAlpha = selectCompositeAlpha(caps.supportedCompositeAlpha),
            .directImageCopySrcSupported = (caps.supportedUsageFlags & vk::ImageUsageFlagBits::eTransferSrc) == vk::ImageUsageFlagBits::eTransferSrc,
        };
    }

    void VKSwapchain::recreateSwapchain(const SurfaceConfig &config)
    {
        if (config.extent.width == 0u || config.extent.height == 0u)
        {
            return;
        }
        GVMLogWarn(this, SwapchainLogCategory,
            "event=swapchain_recreate_begin extent={}x{} format={} present_mode={} image_count={}",
            config.extent.width, config.extent.height, static_cast<uint32_t>(config.format),
            presentModeName(config.presentMode), config.imageCount);
        if (mQueue != nullptr)
        {
            mQueue->waitForSubmission(mQueue->getMostRecentSubmissionSerial(), "swapchain_recreate");
        }
        waitForAllPresentFrames();

        vk::SwapchainCreateInfoKHR createInfo = {};
        createInfo.surface = mSurface.get();
        createInfo.minImageCount = config.imageCount;
        createInfo.imageFormat = translateTextureFormat(config.format);
        createInfo.imageColorSpace = config.colorSpace;
        createInfo.imageExtent = config.extent;
        createInfo.imageArrayLayers = 1u;
        createInfo.imageUsage = vk::ImageUsageFlags(vk::ImageUsageFlagBits::eColorAttachment) |
            (config.directImageCopySrcSupported ? vk::ImageUsageFlags(vk::ImageUsageFlagBits::eTransferSrc) : vk::ImageUsageFlags{});
        createInfo.imageSharingMode = vk::SharingMode::eExclusive;
        createInfo.preTransform = config.currentTransform;
        createInfo.compositeAlpha = config.compositeAlpha;
        createInfo.presentMode = config.presentMode;
        createInfo.clipped = vk::True;
        createInfo.oldSwapchain = mSwapchain ? mSwapchain.get() : vk::SwapchainKHR{};

        vk::UniqueSwapchainKHR newSwapchain = vkUnwrap(mDevice->getNativeDevice().createSwapchainKHRUnique(createInfo), "vkCreateSwapchainKHR");
        mDevice->setDebugObjectName(vk::ObjectType::eSwapchainKHR, reinterpret_cast<uint64_t>(static_cast<VkSwapchainKHR>(newSwapchain.get())), "VulkanSwapchain");
        const eastl::vector<vk::Image> images = toEastlVector(vkUnwrap(mDevice->getNativeDevice().getSwapchainImagesKHR(newSwapchain.get()), "vkGetSwapchainImagesKHR"));

        destroyDirectSwapchainTextures();
        mSwapchain = eastl::move(newSwapchain);
        mSwapchainImages = images;
        for (size_t i = 0u; i < mSwapchainImages.size(); ++i)
        {
            const eastl::string imageLabel = "VulkanSwapchain image " + eastl::to_string(i);
            mDevice->setDebugObjectName(vk::ObjectType::eImage, reinterpret_cast<uint64_t>(static_cast<VkImage>(mSwapchainImages[i])), imageLabel.c_str());
        }
        mSwapchainFormat = createInfo.imageFormat;
        mSwapchainTextureFormat = config.format;
        mSwapchainExtent = config.extent;
        mSwapchainImageStates.clear();
        mSwapchainImageStates.reserve(mSwapchainImages.size());
        for (size_t i = 0u; i < mSwapchainImages.size(); ++i)
        {
            SwapchainImageState state = {};
            state.renderCompleteSemaphore = vkUnwrap(mDevice->getNativeDevice().createSemaphoreUnique(vk::SemaphoreCreateInfo{}), "vkCreateSemaphore");
            mSwapchainImageStates.push_back(eastl::move(state));
        }
        mCurrentImageIndex = 0u;
        mCurrentFrameSlot = 0u;
        mNextFrameSlotCursor = 0u;
        mHasOutstandingDirectPresentImage = false;
        for (PresentFrame &frame : mPresentFrames)
        {
            frame.imageAvailableSemaphore = vkUnwrap(mDevice->getNativeDevice().createSemaphoreUnique(vk::SemaphoreCreateInfo{}), "vkCreateSemaphore");
            frame.submissionSerial = 0u;
        }

        recreateDirectSwapchainTextures(config.format, config.extent, config.directImageCopySrcSupported);
        mCurrentResult = {.texture = {}, .status = SwapchainNextTextureQueryStatus::Success};
        GVMLogWarn(this, SwapchainLogCategory, "event=swapchain_recreate_end image_count={} extent={}x{}",
            mSwapchainImages.size(), mSwapchainExtent.width, mSwapchainExtent.height);
    }

    void VKSwapchain::recreateDirectSwapchainTextures(TextureFormat format, const vk::Extent2D &extent, bool copySrcSupported)
    {
        destroyDirectSwapchainTextures();
        mDirectSwapchainTextures.reserve(mSwapchainImages.size());
        const TextureUsageFlags usage = TextureUsage::RenderAttachment | (copySrcSupported ? TextureUsage::CopySrc : TextureUsageFlags(0));
        for (size_t i = 0u; i < mSwapchainImages.size(); ++i)
        {
            Texture texture = mDevice->createSwapchainImageTexture({
                .label = "VulkanSwapchainImage_" + eastl::to_string(i),
                .usage = usage, .dimension = TextureDimension::e2D,
                .size = {extent.width, extent.height, 1u}, .format = format, .mipLevelCount = 1u, .arrayLayerCount = 1u,
            }, mSwapchainImages[i]);
            auto *textureImpl = static_cast<VKTexture *>(texture.get());
            const SwapchainImageState &state = mSwapchainImageStates[i];
            recordSwapchainImageExternalState(mQueue, *textureImpl, state.layout, state.stageMask, state.accessMask);
            mDirectSwapchainTextures.push_back(eastl::move(texture));
        }
    }

    void VKSwapchain::destroyDirectSwapchainTextures()
    {
        mCurrentResult.texture.reset();
        for (Texture &texture : mDirectSwapchainTextures)
        {
            if (!texture.isNull())
            {
                if (mDevice != nullptr)
                {
                    mDevice->getPresentManager().setDirectPresentPresented(static_cast<VKTexture *>(texture.get()));
                }
                texture.reset();
            }
        }
        mDirectSwapchainTextures.clear();
        mHasOutstandingDirectPresentImage = false;
    }

    vk::UniqueSurfaceKHR VKSwapchain::createSurface(const SwapchainDescriptor &descriptor)
    {
        const NativeSurfaceDescriptor &nativeSurface = descriptor.nativeSurface;
        const vk::Instance nativeInstance = mDevice->getInstance()->getNativeInstance();
#if defined(__APPLE__)
        GVM_REQUIRE(nativeSurface.surface != nullptr &&
            (nativeSurface.kind == NativeSurfaceKind::Undefined || nativeSurface.kind == NativeSurfaceKind::MetalLayer),
            "VKSwapchain::createSurface on Apple requires NativeSurfaceKind::MetalLayer.");
        return vkUnwrap(nativeInstance.createMetalSurfaceEXTUnique(vk::MetalSurfaceCreateInfoEXT{{}, static_cast<const CAMetalLayer *>(nativeSurface.surface)}), "vkCreateMetalSurfaceEXT");
#elif defined(_WIN32)
        GVM_REQUIRE(nativeSurface.kind == NativeSurfaceKind::Win32Window && nativeSurface.surface != nullptr,
            "VKSwapchain::createSurface on Win32 requires NativeSurfaceKind::Win32Window.");
        return vkUnwrap(nativeInstance.createWin32SurfaceKHRUnique(vk::Win32SurfaceCreateInfoKHR{
            {}, static_cast<HINSTANCE>(nativeSurface.displayOrInstance != nullptr ? nativeSurface.displayOrInstance : GetModuleHandleW(nullptr)),
            static_cast<HWND>(nativeSurface.surface)}), "vkCreateWin32SurfaceKHR");
#elif defined(__ANDROID__)
        GVM_REQUIRE(nativeSurface.kind == NativeSurfaceKind::AndroidWindow && nativeSurface.surface != nullptr,
            "VKSwapchain::createSurface on Android requires NativeSurfaceKind::AndroidWindow.");
        return vkUnwrap(nativeInstance.createAndroidSurfaceKHRUnique(vk::AndroidSurfaceCreateInfoKHR{{}, static_cast<ANativeWindow *>(nativeSurface.surface)}), "vkCreateAndroidSurfaceKHR");
#elif defined(__OHOS__)
        GVM_REQUIRE(nativeSurface.kind == NativeSurfaceKind::OhosWindow && nativeSurface.surface != nullptr,
            "VKSwapchain::createSurface on OHOS requires NativeSurfaceKind::OhosWindow.");
        const VkSurfaceCreateInfoOHOS createInfo{VK_STRUCTURE_TYPE_SURFACE_CREATE_INFO_OHOS, nullptr, 0, static_cast<OHNativeWindow *>(nativeSurface.surface)};
        const VkInstance rawInstance = static_cast<VkInstance>(nativeInstance);
        const auto createSurfaceOHOS = reinterpret_cast<PFN_vkCreateSurfaceOHOS>(vkGetInstanceProcAddr(rawInstance, "vkCreateSurfaceOHOS"));
        VkSurfaceKHR rawSurface = VK_NULL_HANDLE;
        GVM_REQUIRE(createSurfaceOHOS != nullptr && createSurfaceOHOS(rawInstance, &createInfo, nullptr, &rawSurface) == VK_SUCCESS,
            "VKSwapchain::createSurface on OHOS failed to create VK_OHOS_surface.");
        return vk::UniqueSurfaceKHR(vk::SurfaceKHR(rawSurface), vk::ObjectDestroy<vk::Instance, VULKAN_HPP_DEFAULT_DISPATCHER_TYPE>(nativeInstance));
#else
#if defined(VK_USE_PLATFORM_WAYLAND_KHR)
        if (nativeSurface.kind == NativeSurfaceKind::WaylandSurface)
        {
            GVM_REQUIRE(nativeSurface.displayOrInstance != nullptr && nativeSurface.surface != nullptr,
                "VKSwapchain::createSurface WaylandSurface requires non-null displayOrInstance and surface.");
            return vkUnwrap(nativeInstance.createWaylandSurfaceKHRUnique(vk::WaylandSurfaceCreateInfoKHR{
                {}, static_cast<wl_display *>(nativeSurface.displayOrInstance), static_cast<wl_surface *>(nativeSurface.surface)}), "vkCreateWaylandSurfaceKHR");
        }
#endif
#if defined(VK_USE_PLATFORM_XCB_KHR)
        if (nativeSurface.kind == NativeSurfaceKind::XcbWindow)
        {
            GVM_REQUIRE(nativeSurface.displayOrInstance != nullptr && nativeSurface.surface != nullptr,
                "VKSwapchain::createSurface XcbWindow requires non-null displayOrInstance and surface.");
            return vkUnwrap(nativeInstance.createXcbSurfaceKHRUnique(vk::XcbSurfaceCreateInfoKHR{
                {}, static_cast<xcb_connection_t *>(nativeSurface.displayOrInstance), static_cast<xcb_window_t>(reinterpret_cast<uintptr_t>(nativeSurface.surface))}), "vkCreateXcbSurfaceKHR");
        }
#endif
#if defined(VK_USE_PLATFORM_XLIB_KHR)
        if (nativeSurface.kind == NativeSurfaceKind::XlibWindow)
        {
            GVM_REQUIRE(nativeSurface.displayOrInstance != nullptr && nativeSurface.surface != nullptr,
                "VKSwapchain::createSurface XlibWindow requires non-null displayOrInstance and surface.");
            return vkUnwrap(nativeInstance.createXlibSurfaceKHRUnique(vk::XlibSurfaceCreateInfoKHR{
                {}, static_cast<Display *>(nativeSurface.displayOrInstance), static_cast<Window>(reinterpret_cast<uintptr_t>(nativeSurface.surface))}), "vkCreateXlibSurfaceKHR");
        }
#endif
        GVM_FATAL("VKSwapchain::createSurface received an unsupported native surface kind for this platform/build.");
#endif
    }

    SwapchainQueryResult VKSwapchain::queryNextTextureDirect()
    {
        if (mHasOutstandingDirectPresentImage && !mCurrentResult.texture.isNull())
        {
            return mCurrentResult;
        }
        GVM_REQUIRE(!mPresentFrames.empty(), "VKSwapchain::queryNextTextureDirect requires at least one present frame slot.");

        mCurrentFrameSlot = acquirePresentFrameSlot();
        PresentFrame &frame = mPresentFrames[mCurrentFrameSlot];
        uint32_t acquiredImageIndex = 0u;
        const vk::Result acquireResult = static_cast<vk::Result>(VULKAN_HPP_DEFAULT_DISPATCHER.vkAcquireNextImageKHR(
            static_cast<VkDevice>(mDevice->getNativeDevice()), static_cast<VkSwapchainKHR>(mSwapchain.get()),
            kHostGpuWaitTimeoutNanoseconds, static_cast<VkSemaphore>(frame.imageAvailableSemaphore.get()), VK_NULL_HANDLE, &acquiredImageIndex));

        if (acquireResult == vk::Result::eErrorOutOfDateKHR)
        {
            recreateSwapchain(querySurfaceConfig());
            return mCurrentResult = {.texture = {}, .status = SwapchainNextTextureQueryStatus::Outdated};
        }
        if (acquireResult == vk::Result::eErrorDeviceLost || acquireResult == vk::Result::eErrorSurfaceLostKHR)
        {
            vkFailFast(acquireResult, "vkAcquireNextImageKHR");
        }
        if (acquireResult != vk::Result::eSuccess && acquireResult != vk::Result::eSuboptimalKHR)
        {
            mCurrentResult = {.texture = {}, .status = translateAcquireStatus(acquireResult)};
            return mCurrentResult;
        }

        mCurrentImageIndex = acquiredImageIndex;
        GVM_REQUIRE(mCurrentImageIndex < mSwapchainImageStates.size() && mCurrentImageIndex < mDirectSwapchainTextures.size(),
            "VKSwapchain::queryNextTextureDirect acquired an out-of-range swapchain image index.");

        SwapchainImageState &imageState = mSwapchainImageStates[mCurrentImageIndex];
        Texture directTextureHandle = mDirectSwapchainTextures[mCurrentImageIndex];
        auto *directTexture = static_cast<VKTexture *>(directTextureHandle.get());
        recordSwapchainImageExternalState(mQueue, *directTexture, imageState.layout, imageState.stageMask, imageState.accessMask);
        mDevice->getPresentManager().setDirectPresentAcquireState(
            directTexture, frame.imageAvailableSemaphore.get(), {}, imageState.renderCompleteSemaphore.get());

        mHasOutstandingDirectPresentImage = true;
        mCurrentResult = {.texture = directTextureHandle, .status = SwapchainNextTextureQueryStatus::Success};
        return mCurrentResult;
    }

    void VKSwapchain::presentDirectSwapchainImage()
    {
        if (!mHasOutstandingDirectPresentImage || mCurrentResult.texture.isNull())
        {
            return;
        }
        GVM_REQUIRE(!mPresentFrames.empty(), "VKSwapchain::presentDirectSwapchainImage requires at least one present frame slot.");

        auto *directTexture = static_cast<VKTexture *>(mCurrentResult.texture.get());
        VKPresentManager &presentManager = mDevice->getPresentManager();
        if (!presentManager.isDirectPresentSubmissionArmed(directTexture))
        {
            CommandEncoder encoder = mQueue->createCommandEncoder();
            static_cast<VKCommandEncoder *>(encoder.get())->retainTexture(mCurrentResult.texture);
            encoder->end();
            mQueue->submit({encoder});
            mPresentFrames[mCurrentFrameSlot].submissionSerial = mQueue->getMostRecentSubmissionSerial();
        }

        std::unique_lock queueLock(mDevice->submissionMutex());
        PresentFrame &frame = mPresentFrames[mCurrentFrameSlot];
        if (frame.submissionSerial == 0u)
        {
            frame.submissionSerial = mQueue->getMostRecentSubmissionSerial();
        }

        SwapchainImageState &imageState = mSwapchainImageStates[mCurrentImageIndex];
        const vk::Semaphore renderCompleteSemaphore = presentManager.getDirectPresentRenderCompleteSemaphore(directTexture);
        const vk::SwapchainKHR swapchainHandle = mSwapchain.get();
        const vk::PresentInfoKHR presentInfo{1u, &renderCompleteSemaphore, 1u, &swapchainHandle, &mCurrentImageIndex};

        const vk::Result presentResult = static_cast<vk::Result>(VULKAN_HPP_DEFAULT_DISPATCHER.vkQueuePresentKHR(
            static_cast<VkQueue>(mQueue->getNativeQueue()), reinterpret_cast<const VkPresentInfoKHR *>(&presentInfo)));
        mHasOutstandingDirectPresentImage = false;
        presentManager.setDirectPresentPresented(directTexture);

        if (presentResult == vk::Result::eErrorOutOfDateKHR || presentResult == vk::Result::eSuboptimalKHR)
        {
            queueLock.unlock();
            recreateSwapchain(querySurfaceConfig());
            mCurrentResult = {.texture = {}, .status = SwapchainNextTextureQueryStatus::Outdated};
            return;
        }
        vkCheck(presentResult, "vkQueuePresentKHR");

        imageState.layout = vk::ImageLayout::ePresentSrcKHR;
        imageState.stageMask = vk::PipelineStageFlagBits2::eBottomOfPipe;
        imageState.accessMask = {};
        recordSwapchainImageExternalState(mQueue, *directTexture, imageState.layout, imageState.stageMask, imageState.accessMask);
        mCurrentResult = {.texture = {}, .status = SwapchainNextTextureQueryStatus::Success};
    }

    void VKSwapchain::waitForAllPresentFrames()
    {
        if (mDevice == nullptr)
        {
            return;
        }
        const bool hasPending = eastl::any_of(mPresentFrames.begin(), mPresentFrames.end(), [](const PresentFrame &frame) { return frame.submissionSerial != 0u; });
        if (hasPending && mQueue != nullptr)
        {
            mQueue->waitForSubmission(mQueue->getMostRecentSubmissionSerial(), "swapchain_wait_all_present_frames");
        }
        if (mQueue != nullptr)
        {
            ScopedLock queueLock(mDevice->submissionMutex());
            vkCheck(mQueue->getNativeQueue().waitIdle(), "vkQueueWaitIdle");
        }
        for (PresentFrame &frame : mPresentFrames)
        {
            frame.imageAvailableSemaphore = vkUnwrap(mDevice->getNativeDevice().createSemaphoreUnique(vk::SemaphoreCreateInfo{}), "vkCreateSemaphore");
            frame.submissionSerial = 0u;
        }
    }
} // namespace GVM::RHI::Vulkan
