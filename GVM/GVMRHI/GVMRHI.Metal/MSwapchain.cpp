#include "MSwapchain.hpp"
#include "MDevice.hpp"
#include "MEnumUtils.hpp"
#include "MQueue.hpp"
#include "MTexture.hpp"
#include <GVMRHI/GVMCpuProbe.hpp>
#include <GVMRHI/GVMLogging.hpp>
#include <TargetConditionals.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <objc/message.h>
#include <objc/objc.h>
#include <objc/runtime.h>

namespace GVM::RHI::Metal
{
    namespace
    {
        constexpr eastl::string_view SwapchainProbeCategory = "gvmrhi.metal.swapchain";
        constexpr uint64_t kHostGpuWaitTimeoutMilliseconds = 2000u;
        constexpr int64_t kHostGpuWaitTimeoutNanoseconds = 2'000'000'000ll;
        constexpr TextureUsageFlags kSwapchainTextureUsage =
            TextureUsage::TextureBinding | TextureUsage::StorageBinding | TextureUsage::RenderAttachment | TextureUsage::CopyDst | TextureUsage::CopySrc;

        TextureFormat resolvePreferredFormat(CA::MetalLayer *layer)
        {
            if (layer != nullptr)
            {
                switch (layer->pixelFormat())
                {
                case MTL::PixelFormatBGRA8Unorm: return TextureFormat::BGRA8Unorm;
                case MTL::PixelFormatBGRA8Unorm_sRGB: return TextureFormat::BGRA8UnormSrgb;
                case MTL::PixelFormatRGBA8Unorm: return TextureFormat::RGBA8Unorm;
                case MTL::PixelFormatRGBA8Unorm_sRGB: return TextureFormat::RGBA8UnormSrgb;
                default: break;
                }
            }
            return TextureFormat::BGRA8Unorm;
        }

        /** Resolves the native CAMetalLayer from descriptor.nativeSurface, failing fast if invalid. */
        CA::MetalLayer *resolveMetalLayer(const SwapchainDescriptor &descriptor)
        {
            const NativeSurfaceDescriptor &surface = descriptor.nativeSurface;
            GVM_REQUIRE(surface.kind == NativeSurfaceKind::Undefined || surface.kind == NativeSurfaceKind::MetalLayer,
                "MSwapchain::init requires NativeSurfaceKind::MetalLayer when descriptor.nativeSurface is specified.");
            GVM_REQUIRE(surface.surface != nullptr,
                "MSwapchain::init requires a valid CAMetalLayer in descriptor.nativeSurface.surface.");
            return static_cast<CA::MetalLayer *>(surface.surface);
        }

        Extent3D resolveDrawableExtent(CA::MetalLayer *layer, const SwapchainDescriptor &descriptor)
        {
            const NativeSurfaceDescriptor &surface = descriptor.nativeSurface;
            uint32_t w = surface.hasExtentHint != False ? surface.extentHint.width : 0u;
            uint32_t h = surface.hasExtentHint != False ? surface.extentHint.height : 0u;
            if (w == 0u || h == 0u)
            {
                const CGSize drawableSize = layer->drawableSize();
                w = w == 0u ? static_cast<uint32_t>(drawableSize.width) : w;
                h = h == 0u ? static_cast<uint32_t>(drawableSize.height) : h;
            }
            return {std::max<uint32_t>(w, 1u), std::max<uint32_t>(h, 1u), 1u};
        }

        void setMetalLayerPropertyUInt(CA::MetalLayer *layer, const char *selector, NS::UInteger value)
        {
            using Fn = void (*)(void *, SEL, NS::UInteger);
            reinterpret_cast<Fn>(objc_msgSend)(layer, sel_registerName(selector), value);
        }

#if TARGET_OS_OSX
        void setMetalLayerPropertyBool(CA::MetalLayer *layer, const char *selector, BOOL value)
        {
            using Fn = void (*)(void *, SEL, BOOL);
            reinterpret_cast<Fn>(objc_msgSend)(layer, sel_registerName(selector), value);
        }
#endif
    } // namespace

    MSwapchain::MSwapchain() = default;

    void MSwapchain::init(MDevice *device, const SwapchainDescriptor &descriptor)
    {
        CA::MetalLayer *metalLayer = resolveMetalLayer(descriptor);
        GVMCpuProbeScopeDetail(device, SwapchainProbeCategory, "MSwapchain::init",
            "has_layer={} has_extent_hint={}", metalLayer != nullptr,
            descriptor.nativeSurface.hasExtentHint != False);
        mNativeSwapchain = metalLayer;
        mDevice = device;
        mPresentCompletionGroup = dispatch_group_create();
        mPreferredFormat = resolvePreferredFormat(mNativeSwapchain);
        mNativeSwapchain->setDevice(device->getNativeDevice());
        mNativeSwapchain->setPixelFormat(translateTextureFormatToMTL(mPreferredFormat));
        mNativeSwapchain->setFramebufferOnly(false);

        const Extent3D extent = resolveDrawableExtent(mNativeSwapchain, descriptor);
        mNativeSwapchain->setDrawableSize(CGSize{static_cast<CGFloat>(extent.width), static_cast<CGFloat>(extent.height)});
        setMetalLayerPropertyUInt(mNativeSwapchain, "setMaximumDrawableCount:", 3u);
#if TARGET_OS_OSX
        setMetalLayerPropertyBool(mNativeSwapchain, "setDisplaySyncEnabled:", NO);
#endif
    }

    MultipleElements<TextureFormat> MSwapchain::getSupportedFormats() const { return MultipleElements<TextureFormat>{mPreferredFormat}; }
    TextureFormat MSwapchain::getPreferredFormat() const { return mPreferredFormat; }

    SwapchainQueryResult MSwapchain::queryNextTexture()
    {
        GVM_REQUIRE(mDevice != nullptr && mNativeSwapchain != nullptr,
            "MSwapchain::queryNextTexture called on a destroyed or uninitialized swapchain.");
        mDevice->ensureUsable("MSwapchain::queryNextTexture");
        const auto autoreleasePool = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
        if (mHasOutstandingAcquire)
        {
            return mCurrentResult;
        }
        GVMCpuProbeScopeDetail(mDevice, SwapchainProbeCategory, "MSwapchain::queryNextTexture",
            "has_outstanding_acquire={}", mHasOutstandingAcquire);
        releaseDrawableTexture();
        {
            GVMCpuProbeScopeDetail(mDevice, SwapchainProbeCategory, "MSwapchain::queryNextTexture.frameSemaphoreWait",
                "has_outstanding_acquire={}", mHasOutstandingAcquire);
            if (dispatch_semaphore_wait(mDevice->getFrameSemaphore(), dispatch_time(DISPATCH_TIME_NOW, kHostGpuWaitTimeoutNanoseconds)) != 0)
            {
                GVMLogError(mDevice, SwapchainProbeCategory,
                    "event=metal_swapchain_frame_semaphore_timeout timeout_ms={} has_outstanding_acquire={}",
                    kHostGpuWaitTimeoutMilliseconds, mHasOutstandingAcquire);
                flushLogger(mDevice != nullptr ? mDevice->getLogger() : Logger{});
                return {{}, SwapchainNextTextureQueryStatus::Timeout};
            }
        }
        CA::MetalDrawable *drawable = nullptr;
        {
            GVMCpuProbeScopeDetail(mDevice, SwapchainProbeCategory, "MSwapchain::queryNextTexture.nextDrawable",
                "has_outstanding_acquire={}", mHasOutstandingAcquire);
            drawable = mNativeSwapchain->nextDrawable();
        }
        if (drawable == nullptr || drawable->texture() == nullptr)
        {
            GVMCpuProbeInstant(mDevice, SwapchainProbeCategory, "mswapchain.acquire.drawable_nil");
            dispatch_semaphore_signal(mDevice->getFrameSemaphore());
            return {{}, SwapchainNextTextureQueryStatus::Timeout};
        }
        mAcquiredDrawable = NS::RetainPtr(drawable);
        mAcquiredNativeTexture = NS::RetainPtr(drawable->texture());
        mDrawableTexture = mDevice->wrapNativeTexture(*mAcquiredNativeTexture.get(), kSwapchainTextureUsage, "SwapchainDrawableTexture");
        mCurrentResult = {mDrawableTexture, SwapchainNextTextureQueryStatus::Success};
        mHasOutstandingAcquire = true;
        return mCurrentResult;
    }

    void MSwapchain::present()
    {
        GVM_REQUIRE(mDevice != nullptr && mNativeSwapchain != nullptr,
            "MSwapchain::present called on a destroyed or uninitialized swapchain.");
        mDevice->ensureUsable("MSwapchain::present");
        const auto autoreleasePool = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
        if (!mHasOutstandingAcquire)
        {
            return;
        }
        mHasOutstandingAcquire = false;
        if (mAcquiredDrawable.get() == nullptr)
        {
            return;
        }
        auto *presentCMD = mDevice->getMainQueueImpl()->getNativeQueue()->commandBuffer();
        auto frameSemaphore = mDevice->getFrameSemaphore();
        auto presentGroup = mPresentCompletionGroup;
        GVM_REQUIRE(presentCMD != nullptr, "MSwapchain::present failed to allocate a Metal present command buffer.");
        {
            GVMCpuProbeScopeDetail(mDevice, SwapchainProbeCategory, "MSwapchain::present.encodePresent", "has_drawable={}", true);
            presentCMD->presentDrawable(mAcquiredDrawable.get());
        }
        auto completionTracker = mDevice->getCompletionHandlerTracker();
        if (completionTracker != nullptr)
        {
            completionTracker->begin();
        }
        dispatch_retain(frameSemaphore);
        dispatch_retain(presentGroup);
        dispatch_group_enter(presentGroup);
        presentCMD->addCompletedHandler([frameSemaphore, presentGroup, completionTracker](MTL::CommandBuffer *cb)
        {
            if (auto *error = cb->error())
            {
                const char *msg = error->localizedDescription() != nullptr
                    ? error->localizedDescription()->cString(NS::UTF8StringEncoding)
                    : "Metal present command buffer failed.";
                GVM_FATAL(msg);
            }
            dispatch_semaphore_signal(frameSemaphore);
            dispatch_group_leave(presentGroup);
            dispatch_release(frameSemaphore);
            dispatch_release(presentGroup);
            if (completionTracker != nullptr)
            {
                completionTracker->end();
            }
        });
        {
            GVMCpuProbeScopeDetail(mDevice, SwapchainProbeCategory, "MSwapchain::present.commitPresentCommandBuffer", "has_drawable={}", true);
            presentCMD->commit();
        }
        mAcquiredDrawable.reset();
    }

    void MSwapchain::destroy()
    {
        GVMCpuProbeScopeDetail(mDevice, SwapchainProbeCategory, "MSwapchain::destroy",
            "has_outstanding_acquire={} has_present_completion_group={}", mHasOutstandingAcquire, mPresentCompletionGroup != nullptr);
        if (mPresentCompletionGroup != nullptr)
        {
            if (dispatch_group_wait(mPresentCompletionGroup, dispatch_time(DISPATCH_TIME_NOW, kHostGpuWaitTimeoutNanoseconds)) != 0)
            {
                GVMLogError(mDevice, SwapchainProbeCategory,
                    "event=metal_swapchain_present_completion_timeout timeout_ms={} has_outstanding_acquire={}",
                    kHostGpuWaitTimeoutMilliseconds, mHasOutstandingAcquire);
                flushLogger(mDevice != nullptr ? mDevice->getLogger() : Logger{});
                GVM_FATAL("MSwapchain::destroy timed out while waiting for pending Metal present completion.");
            }
            dispatch_release(mPresentCompletionGroup);
            mPresentCompletionGroup = nullptr;
        }
        if (mHasOutstandingAcquire && mAcquiredDrawable.get() != nullptr && mDevice != nullptr && mDevice->getFrameSemaphore() != nullptr)
        {
            dispatch_semaphore_signal(mDevice->getFrameSemaphore());
        }
        mAcquiredDrawable.reset();
        mHasOutstandingAcquire = false;
        releaseDrawableTexture();
        mNativeSwapchain = nullptr;
        mDevice = nullptr;
    }

    void MSwapchain::releaseDrawableTexture()
    {
        mCurrentResult.texture.reset();
        mDrawableTexture.reset();
        mAcquiredNativeTexture.reset();
    }
} // namespace GVM::RHI::Metal
