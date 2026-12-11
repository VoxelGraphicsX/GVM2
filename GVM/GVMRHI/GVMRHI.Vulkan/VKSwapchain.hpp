#pragma once

#include "VKCommon.hpp"
#include "Private/GVMRHIDefines.hpp"

#include <EASTL/vector.h>

namespace GVM::RHI::Vulkan
{
    /** Tracks currently acquired direct-present swapchain textures and their acquire/render-complete semaphores. */
    class VKPresentManager final
    {
    public:
        struct DirectPresentSubmitSync
        {
            const VKTexture *texture = nullptr;
            vk::Semaphore acquireSemaphore = nullptr;
            vk::PipelineStageFlags2 acquireStageMask = {};
            vk::Semaphore renderCompleteSemaphore = nullptr;
        };

        void reset();
        void setDirectPresentAcquireState(
            const VKTexture *texture,
            vk::Semaphore acquireSemaphore,
            vk::PipelineStageFlags2 waitStageMask,
            vk::Semaphore renderCompleteSemaphore);
        [[nodiscard]] bool setDirectPresentFirstUse(const VKTexture &texture, vk::PipelineStageFlags2 stageMask);
        void setDirectPresentSubmissionArmed(const VKTexture *texture);
        void setDirectPresentPresented(const VKTexture *texture);
        [[nodiscard]] bool hasActive() const;
        [[nodiscard]] bool isDirectPresentSubmissionArmed(const VKTexture *texture) const;
        [[nodiscard]] bool tryGetDirectPresentSubmitSync(const VKTexture *texture, DirectPresentSubmitSync &outSync) const;
        [[nodiscard]] bool tryFindPendingDirectPresentSubmit(const eastl::vector<Texture> &retainedTextures, DirectPresentSubmitSync &outSync) const;
        [[nodiscard]] vk::Semaphore getDirectPresentRenderCompleteSemaphore(const VKTexture *texture) const;

    private:
        struct ActivePresentEntry
        {
            const VKTexture *texture = nullptr;
            vk::Semaphore acquireSemaphore = nullptr;
            vk::PipelineStageFlags2 acquireStageMask = {};
            vk::Semaphore renderCompleteSemaphore = nullptr;
            bool acquirePending = false;
            bool submissionArmed = false;
        };

        [[nodiscard]] ActivePresentEntry *findEntryLocked(const VKTexture *texture);
        [[nodiscard]] const ActivePresentEntry *findEntryLocked(const VKTexture *texture) const;

        mutable Mutex mMutex;
        eastl::vector<ActivePresentEntry> mActive;
    };

    class VKSwapchain final : public SwapchainImpl
    {
    public:
        VKSwapchain() = default;

        struct SwapchainImageState
        {
            vk::UniqueSemaphore renderCompleteSemaphore;
            vk::ImageLayout layout = vk::ImageLayout::eUndefined;
            vk::PipelineStageFlags2 stageMask = {};
            vk::AccessFlags2 accessMask = {};
        };

        void init(VKDevice *device, const SwapchainDescriptor &descriptor);
        MultipleElements<TextureFormat> getSupportedFormats() const override;
        TextureFormat getPreferredFormat() const override;
        SwapchainQueryResult queryNextTexture() override;
        void present() override;
        void destroy() override;
        [[nodiscard]] bool isDestroyed() const noexcept { return mDestroyed; }
        Logger getLogger() const;
        const eastl::shared_ptr<Internal::LogContext> &getLogContext() const;

    private:
        struct PresentFrame
        {
            vk::UniqueSemaphore imageAvailableSemaphore;
            VKSubmissionSerial submissionSerial = 0u;
        };

        struct SurfaceConfig
        {
            TextureFormat format = TextureFormat::Undefined;
            vk::ColorSpaceKHR colorSpace = vk::ColorSpaceKHR::eSrgbNonlinear;
            vk::PresentModeKHR presentMode = vk::PresentModeKHR::eFifo;
            eastl::vector<vk::PresentModeKHR> supportedPresentModes;
            vk::Extent2D extent = {};
            uint32_t imageCount = 0u;
            vk::SurfaceTransformFlagBitsKHR currentTransform = vk::SurfaceTransformFlagBitsKHR::eIdentity;
            vk::CompositeAlphaFlagBitsKHR compositeAlpha = vk::CompositeAlphaFlagBitsKHR::eOpaque;
            bool directImageCopySrcSupported = false;
        };

        SurfaceConfig querySurfaceConfig() const;
        void recreateSwapchain(const SurfaceConfig &config);
        void recreateDirectSwapchainTextures(TextureFormat format, const vk::Extent2D &extent, bool copySrcSupported);
        void destroyDirectSwapchainTextures();
        vk::UniqueSurfaceKHR createSurface(const SwapchainDescriptor &descriptor);
        uint32_t acquirePresentFrameSlot();
        SwapchainQueryResult queryNextTextureDirect();
        void presentDirectSwapchainImage();
        void waitForAllPresentFrames();

        VKDevice *mDevice = nullptr;
        Logger mLogger;
        eastl::shared_ptr<Internal::LogContext> mLogContext;
        VKQueue *mQueue = nullptr;
        SwapchainDescriptor mDescriptor = {};
        vk::UniqueSurfaceKHR mSurface;
        vk::UniqueSwapchainKHR mSwapchain;
        vk::Format mSwapchainFormat = vk::Format::eUndefined;
        TextureFormat mSwapchainTextureFormat = TextureFormat::Undefined;
        vk::Extent2D mSwapchainExtent = {};
        eastl::vector<vk::Image> mSwapchainImages;
        eastl::vector<Texture> mDirectSwapchainTextures;
        SwapchainQueryResult mCurrentResult = {};
        uint32_t mCurrentImageIndex = 0u;
        bool mDestroyed = false;
        bool mHasOutstandingDirectPresentImage = false;

        eastl::vector<PresentFrame> mPresentFrames;
        eastl::vector<SwapchainImageState> mSwapchainImageStates;
        uint32_t mCurrentFrameSlot = 0u;
        uint32_t mNextFrameSlotCursor = 0u;
    };
} // namespace GVM::RHI::Vulkan
