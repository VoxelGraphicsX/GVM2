#pragma once

#include "VKCommon.hpp"
#include "VKArgumentTable.hpp"

#include "Private/GVMRHIDefines.hpp"
#include <GVMRHI/Private/ResourceSnapshotTracker.hpp>
#include <GVMRHI/Private/TextureViewResolution.hpp>

#include <EASTL/shared_ptr.h>
#include <EASTL/vector.h>


namespace GVM::RHI::Vulkan
{
    class VKTextureView;

    class GVM_RHI_TEST_API VKTexture final : public TextureImpl
    {
    public:
        VKTexture() = default;
        ~VKTexture() override;

        void init(VKDevice *device, const TextureDescriptor &descriptor);
        void initExternalImage(VKDevice *device, const TextureDescriptor &descriptor, vk::Image image);
        const eastl::shared_ptr<Internal::LogContext> &getLogContext() const;

        TextureView createView(const TextureViewDescriptor &descriptor) override;
        TextureView createView() override;
        /** Unregisters a destroyed view from this texture's weak view cache. */
        void unregisterView(const VKTextureView *view);
        uint32_t getWidth() const override;
        uint32_t getHeight() const override;
        uint32_t getDepth() const override;
        uint32_t getMipLevelCount() const override;
        uint32_t getArrayLayerCount() const override;
        TextureFormat getFormat() const override;

        /** Returns the logical device that owns this image allocation. */
        VKDevice &getDevice() const { return *mDevice; }
        [[nodiscard]] vk::Image getNativeImage() const;
        [[nodiscard]] TextureUsageFlags getUsage() const;
        [[nodiscard]] TextureDimension getDimension() const override;
        [[nodiscard]] TextureStorageMode getStorageMode() const override { return mDescriptor.storageMode; }

        [[nodiscard]]
        vk::ImageSubresourceRange buildSubresourceRange(TextureAspectFlags aspectMask, uint32_t baseMipLevel, uint32_t mipLevelCount, uint32_t baseArrayLayer, uint32_t arrayLayerCount) const;

        [[nodiscard]] uint32_t getCachedArrayLayerCount() const;

        /// Identifies externally owned swapchain images, which must use the presentation queue.
        bool isExternalImage() const;
        [[nodiscard]] bool is3D() const;
        [[nodiscard]] const TextureDescriptor &getDescriptor() const;

        [[nodiscard]] bool isDestroyed() const { return mDestroyed; }

    private:
        TextureView createViewInternal(const TextureViewDescriptor &descriptor);

        VKDevice *mDevice = nullptr;
        uint32_t mSnapshotSlot = Private::ResourceSnapshotTracker::InvalidSlot;
        eastl::shared_ptr<Internal::LogContext> mLogContext;
        TextureDescriptor mDescriptor = {};
        vk::Image mImage;
        VmaAllocation mAllocation = nullptr;
        VmaAllocationInfo mAllocationInfo = {};
        uint32_t mCachedArrayLayerCount = 0u;
        Mutex mViewCacheMutex;
        Private::TextureViewCache mCachedViews;
        bool mOwnsAllocation = true;
        bool mDestroyed = false;
    };

    /** Vulkan image view with lazy bindless argument-table slot allocation. */
    class GVM_RHI_TEST_API VKTextureView final : public TextureViewImpl
    {
    public:
        VKTextureView() = default;
        ~VKTextureView() override;
        const TextureImpl *getSourceTexture() const override;
        TextureViewDescriptor getViewDescriptor() const override;
        void init(VKDevice &device, Texture parentTexture, const TextureViewDescriptor &descriptor);
        [[nodiscard]] bool isDestroyed() const;
        VKDevice &getDevice() const;
        VKArgumentSlotCache &getArgumentSlots();
        [[nodiscard]] vk::ImageView getNativeImageView() const;
        [[nodiscard]] const TextureViewDescriptor &getDescriptor() const;
        [[nodiscard]] VKTexture *getTexture() const;
        [[nodiscard]] TextureFormat getResolvedFormat() const;
        [[nodiscard]] TextureFormat getFormat() const override;
        [[nodiscard]] uint32_t getWidth() const override;
        [[nodiscard]] uint32_t getHeight() const override;
        [[nodiscard]] uint64_t getBindlessHandle() const override;
        [[nodiscard]] uint32_t getLayerCount() const;

    private:
        VKDevice *mDevice = nullptr;
        Texture mParentTexture;
        TextureViewDescriptor mDescriptor = {};
        vk::UniqueImageView mImageView;
        mutable Mutex mStateMutex;
        mutable VKArgumentSlotCache mArgumentSlots;
        bool mDestroyed = false;
    };

    /** Vulkan sampler with argument-table slot caching and registry-managed teardown. */
    class GVM_RHI_TEST_API VKSampler final : public SamplerImpl
    {
    public:
        VKSampler() = default;
        ~VKSampler() override;
        void init(VKDevice &device, const SamplerDescriptor &descriptor);
        [[nodiscard]] vk::Sampler getNativeSampler() const;
        VKDevice &getDevice() const;
        const SamplerDescriptor &getDescriptor() const;
        VKArgumentSlotCache &getArgumentSlots();
        [[nodiscard]] bool isDestroyed() const;

    private:
        VKDevice *mDevice = nullptr;
        SamplerDescriptor mDescriptor = {};
        vk::UniqueSampler mSampler;
        VKArgumentSlotCache mArgumentSlots;
        bool mDestroyed = false;
    };
} // namespace GVM::RHI::Vulkan
