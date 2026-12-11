#include "VKTexture.hpp"

#include "VKDevice.hpp"
#include "VKDiagnostics.hpp"
#include "VKEnumUtils.hpp"
#include "VKQueue.hpp"
#include <GVMRHI/Private/GEnumUtils.hpp>

#include <EASTL/algorithm.h>
#include <EASTL/make_intrusive.h>
#include <EASTL/string.h>

namespace GVM::RHI::Vulkan
{
    namespace
    {
        /** Returns the Vulkan image array layer count (1 for 3D textures). */
        uint32_t resolveImageArrayLayers(const TextureDescriptor &descriptor)
        {
            return descriptor.dimension == TextureDimension::e3D ? 1u : descriptor.arrayLayerCount;
        }

        /** Validates portable texture dimensions, layer counts, and transient attachment constraints. */
        void validatePortableTextureDescriptor(const TextureDescriptor &descriptor)
        {
            GVM_REQUIRE(!Private::hasStencilAspect(descriptor.format),
                "VKTexture::init: stencil texture formats are not supported yet.");
            GVM_REQUIRE(descriptor.size.width != 0u && descriptor.size.height != 0u && descriptor.size.depth != 0u &&
                descriptor.mipLevelCount != 0u && descriptor.arrayLayerCount != 0u,
                "VKTexture::init requires non-zero dimensions, mipLevelCount, and arrayLayerCount.");
            if (descriptor.dimension == TextureDimension::e1D)
            {
                GVM_REQUIRE(descriptor.size.height == 1u && descriptor.size.depth == 1u && descriptor.arrayLayerCount == 1u,
                    "VKTexture::init 1D texture requires height == 1, depth == 1, and arrayLayerCount == 1.");
            }
            GVM_REQUIRE(descriptor.dimension == TextureDimension::e3D || descriptor.size.depth == 1u,
                "VKTexture::init non-3D texture requires depth == 1.");
            GVM_REQUIRE(descriptor.dimension != TextureDimension::e3D || descriptor.arrayLayerCount == 1u,
                "VKTexture::init 3D texture requires arrayLayerCount == 1.");
            if (descriptor.storageMode == TextureStorageMode::TransientAttachment)
            {
                constexpr TextureUsageFlags persistentAccess =
                    TextureUsage::TextureBinding | TextureUsage::StorageBinding | TextureUsage::CopySrc | TextureUsage::CopyDst;
                GVM_REQUIRE((descriptor.usage & TextureUsage::RenderAttachment) != 0u &&
                    (descriptor.usage & TextureUsage::PixelLocalAttachment) != 0u &&
                    (descriptor.usage & persistentAccess) == 0u &&
                    descriptor.dimension == TextureDimension::e2D && descriptor.mipLevelCount == 1u && descriptor.arrayLayerCount == 1u,
                    "VKTexture::init TransientAttachment requires a single-mip single-layer 2D RenderAttachment|PixelLocalAttachment texture.");
            }
        }

        /** Verifies the physical device advertises the required optimal-tiling feature for descriptor.format. */
        void requireOptimalTilingFeature(const vk::FormatProperties &props, vk::FormatFeatureFlags required)
        {
            GVM_REQUIRE((props.optimalTilingFeatures & required) == required,
                "VKTexture::init requires a Vulkan optimal-tiling format feature unsupported by this device.");
        }

        /** Maps a TextureUsage flag to the Vulkan optimal-tiling format feature it requires. */
        struct UsageFeatureCheck
        {
            TextureUsageFlags usage;
            vk::FormatFeatureFlagBits feature;
        };

        /** Verifies optimal-tiling format feature support for every requested TextureUsage flag. */
        void validateTextureFormatSupport(VKDevice *device, const TextureDescriptor &descriptor)
        {
            const vk::FormatProperties &props = device->getCapabilities().getTextureFormatProperties(descriptor.format);
            constexpr UsageFeatureCheck checks[] = {
                {TextureUsage::TextureBinding, vk::FormatFeatureFlagBits::eSampledImage},
                {TextureUsage::StorageBinding, vk::FormatFeatureFlagBits::eStorageImage},
                {TextureUsage::CopySrc, vk::FormatFeatureFlagBits::eTransferSrc},
                {TextureUsage::CopyDst, vk::FormatFeatureFlagBits::eTransferDst},
            };
            for (const UsageFeatureCheck &check : checks)
            {
                if ((descriptor.usage & check.usage) != 0u)
                {
                    requireOptimalTilingFeature(props, check.feature);
                }
            }
            if ((descriptor.usage & TextureUsage::RenderAttachment) != 0u)
            {
                const bool depthStencil = isDepthStencilFormat(descriptor.format);
                requireOptimalTilingFeature(
                    props, depthStencil ? vk::FormatFeatureFlags(vk::FormatFeatureFlagBits::eDepthStencilAttachment)
                                        : vk::FormatFeatureFlags(vk::FormatFeatureFlagBits::eColorAttachment));
            }
        }
    } // namespace

    vk::Image VKTexture::getNativeImage() const { return mImage; }
    TextureUsageFlags VKTexture::getUsage() const { return mDescriptor.usage; }
    TextureDimension VKTexture::getDimension() const { return mDescriptor.dimension; }
    uint32_t VKTexture::getCachedArrayLayerCount() const { return mCachedArrayLayerCount; }
    bool VKTexture::isExternalImage() const { return !mOwnsAllocation; }
    bool VKTexture::is3D() const { return mDescriptor.dimension == TextureDimension::e3D; }
    const TextureDescriptor &VKTexture::getDescriptor() const { return mDescriptor; }
    const eastl::shared_ptr<Internal::LogContext> &VKTexture::getLogContext() const { return mLogContext; }
    uint32_t VKTexture::getWidth() const { return mDescriptor.size.width; }
    uint32_t VKTexture::getHeight() const { return mDescriptor.size.height; }
    uint32_t VKTexture::getDepth() const { return mDescriptor.size.depth; }
    uint32_t VKTexture::getMipLevelCount() const { return mDescriptor.mipLevelCount; }
    uint32_t VKTexture::getArrayLayerCount() const { return mDescriptor.arrayLayerCount; }
    TextureFormat VKTexture::getFormat() const { return mDescriptor.format; }

    void VKTexture::init(VKDevice *device, const TextureDescriptor &descriptor)
    {
        GVM_REQUIRE(device != nullptr, "VKTexture::init requires a valid device.");
        validatePortableTextureDescriptor(descriptor);
        validateTextureFormatSupport(device, descriptor);

        mDevice = device;
        mLogContext = device->getLogContext();
        mDescriptor = descriptor;
        mLabelName = descriptor.label;
        mCachedArrayLayerCount = resolveImageArrayLayers(descriptor);
        mOwnsAllocation = true;

        vk::ImageCreateInfo imageInfo = {};
        if (descriptor.dimension == TextureDimension::e2D && descriptor.arrayLayerCount >= 6u && (descriptor.arrayLayerCount % 6u) == 0u)
        {
            imageInfo.flags = vk::ImageCreateFlagBits::eCubeCompatible;
        }
        imageInfo.imageType = translateTextureDimension(descriptor.dimension);
        imageInfo.format = translateTextureFormat(descriptor.format);
        imageInfo.extent = vk::Extent3D{
            descriptor.size.width,
            descriptor.dimension == TextureDimension::e1D ? 1u : descriptor.size.height,
            descriptor.dimension == TextureDimension::e3D ? descriptor.size.depth : 1u};
        imageInfo.mipLevels = descriptor.mipLevelCount;
        imageInfo.arrayLayers = mCachedArrayLayerCount;
        imageInfo.samples = vk::SampleCountFlagBits::e1;
        imageInfo.tiling = vk::ImageTiling::eOptimal;
        imageInfo.usage = translateTextureUsage(descriptor.usage, descriptor.format);
        const bool isTransient = descriptor.storageMode == TextureStorageMode::TransientAttachment;
        if (isTransient)
        {
            imageInfo.usage |= vk::ImageUsageFlagBits::eTransientAttachment;
        }
        imageInfo.sharingMode = vk::SharingMode::eExclusive;
        imageInfo.initialLayout = vk::ImageLayout::eUndefined;

        const VkImageCreateInfo nativeInfo = static_cast<VkImageCreateInfo>(imageInfo);
        VmaAllocationCreateInfo allocInfo = {};
        allocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        if (isTransient)
        {
            allocInfo.requiredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
            allocInfo.preferredFlags = VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT;
        }
        VkImage nativeImage = VK_NULL_HANDLE;
        GVM_REQUIRE(vmaCreateImage(mDevice->getAllocator(), &nativeInfo, &allocInfo, &nativeImage, &mAllocation, &mAllocationInfo) == VK_SUCCESS,
            "VKTexture::init failed to allocate image memory.");
        mImage = nativeImage;
        if (!isTransient)
        {
            mDevice->setDebugObjectName(vk::ObjectType::eImage, reinterpret_cast<uint64_t>(nativeImage), mLabelName.c_str());
        }
        mDestroyed = false;
        mDevice->getResourceSnapshotTracker().add(mSnapshotSlot, Private::makeTextureSnapshotEntry(mDescriptor));
    }

    void VKTexture::initExternalImage(VKDevice *device, const TextureDescriptor &descriptor, vk::Image image)
    {
        GVM_REQUIRE(device != nullptr && static_cast<bool>(image),
            "VKTexture::initExternalImage requires a valid device and Vulkan image.");
        validatePortableTextureDescriptor(descriptor);
        mDevice = device;
        mLogContext = device->getLogContext();
        mDescriptor = descriptor;
        mLabelName = descriptor.label;
        mImage = image;
        mAllocation = nullptr;
        mAllocationInfo = {};
        mCachedArrayLayerCount = resolveImageArrayLayers(descriptor);
        mOwnsAllocation = false;
        mDestroyed = false;
        mDevice->getResourceSnapshotTracker().add(mSnapshotSlot, Private::makeTextureSnapshotEntry(mDescriptor));
    }

    TextureView VKTexture::createView(const TextureViewDescriptor &descriptor) { return createViewInternal(descriptor); }

    TextureView VKTexture::createView()
    {
        return createViewInternal({
            .format = mDescriptor.format,
            .dimension = Private::getTextureViewDimension(mDescriptor.dimension, mDescriptor.arrayLayerCount),
            .baseMipLevel = 0u, .mipLevelCount = mDescriptor.mipLevelCount,
            .baseArrayLayer = 0u, .arrayLayerCount = resolveImageArrayLayers(mDescriptor), .aspect = TextureAspect::All,
        });
    }

    void VKTexture::unregisterView(const VKTextureView *view) { ScopedLock lock(mViewCacheMutex); mCachedViews.remove(view); }

    TextureView VKTexture::createViewInternal(const TextureViewDescriptor &descriptor)
    {
        const TextureViewDescriptor resolved = Private::resolveTextureViewDescriptor(mDescriptor, descriptor);
        VKDevice *device = nullptr;
        {
            ScopedLock lock(mViewCacheMutex);
            GVM_REQUIRE(!mDestroyed && mDevice != nullptr && static_cast<bool>(mImage),
                "VKTexture::createView was called after the native Vulkan texture had been destroyed.");
            if (const TextureView cached = mCachedViews.find(resolved); !cached.isNull())
            {
                return cached;
            }
            device = mDevice;
        }

        TextureView created = eastl::make_intrusive<VKTextureView>();
        static_cast<VKTextureView *>(created.get())->init(*device, Texture(this), resolved);

        ScopedLock lock(mViewCacheMutex);
        GVM_REQUIRE(!mDestroyed && static_cast<bool>(mImage),
            "VKTexture::createView was called after the native Vulkan texture had been destroyed.");
        if (const TextureView cached = mCachedViews.find(resolved); !cached.isNull())
        {
            return cached;
        }
        mCachedViews.insert(resolved, created.get());
        return created;
    }

    vk::ImageSubresourceRange VKTexture::buildSubresourceRange(
        TextureAspectFlags aspectMask, uint32_t baseMipLevel, uint32_t mipLevelCount, uint32_t baseArrayLayer, uint32_t arrayLayerCount) const
    {
        return {resolveTextureAspect(mDescriptor.format, aspectMask), baseMipLevel, mipLevelCount,
            is3D() ? 0u : baseArrayLayer, is3D() ? 1u : arrayLayerCount};
    }

    VKTexture::~VKTexture()
    {
        VKDevice *device = nullptr;
        vk::Image image;
        VmaAllocation allocation = nullptr;
        bool ownsAllocation = false;
        {
            ScopedLock lock(mViewCacheMutex);
            if (mDestroyed)
            {
                return;
            }
            mCachedViews.clear();
            device = mDevice;
            image = mImage;
            allocation = mAllocation;
            ownsAllocation = mOwnsAllocation;
            mImage = nullptr;
            mAllocation = nullptr;
            mAllocationInfo = {};
            mOwnsAllocation = true;
            mDevice = nullptr;
            mDestroyed = true;
            mLogContext.reset();
        }
        if (device != nullptr)
        {
            device->getResourceSnapshotTracker().remove(mSnapshotSlot);
            {
                ScopedLock submitLock(device->submissionMutex());
                device->getResourceStateDB().discardTextureState(*this);
            }
            device->getPresentManager().setDirectPresentPresented(this);
        }
        if (ownsAllocation && image && allocation != nullptr && device != nullptr && device->getAllocator() != nullptr)
        {
            vmaDestroyImage(device->getAllocator(), static_cast<VkImage>(image), allocation);
        }
        else if (ownsAllocation && image && device != nullptr && device->getNativeDevice())
        {
            device->getNativeDevice().destroyImage(image);
        }
    }

    VKTextureView::~VKTextureView()
    {
        VKDevice *device = nullptr;
        vk::UniqueImageView ownedImageView;
        bool invalidateFbo = false;
        {
            ScopedLock lock(mStateMutex);
            if (!mDestroyed)
            {
                mDestroyed = true;
                device = mDevice;
                mDevice = nullptr;
                mArgumentSlots.clear();
                ownedImageView = eastl::move(mImageView);
                const VKTexture *texture = getTexture();
                invalidateFbo = texture != nullptr &&
                    (texture->getUsage() & (TextureUsage::RenderAttachment | TextureUsage::PixelLocalAttachment)) != 0u;
            }
        }
        if (invalidateFbo && device != nullptr && ownedImageView)
        {
            device->getRenderPassFramebufferCache().invalidateFramebufferCacheForImageView(ownedImageView.get());
        }
        ownedImageView.reset();
        if (!mParentTexture.isNull())
        {
            static_cast<VKTexture *>(mParentTexture.get())->unregisterView(this);
        }
        mParentTexture.reset();
    }

    const TextureImpl *VKTextureView::getSourceTexture() const { return mParentTexture.get(); }
    TextureViewDescriptor VKTextureView::getViewDescriptor() const { return mDescriptor; }
    bool VKTextureView::isDestroyed() const { return mDestroyed; }
    VKDevice &VKTextureView::getDevice() const { return *mDevice; }
    VKArgumentSlotCache &VKTextureView::getArgumentSlots() { return mArgumentSlots; }
    vk::ImageView VKTextureView::getNativeImageView() const { return mImageView.get(); }
    const TextureViewDescriptor &VKTextureView::getDescriptor() const { return mDescriptor; }
    VKTexture *VKTextureView::getTexture() const { return static_cast<VKTexture *>(mParentTexture.get()); }
    TextureFormat VKTextureView::getResolvedFormat() const { return mDescriptor.format; }
    TextureFormat VKTextureView::getFormat() const { return mDescriptor.format; }

    void VKTextureView::init(VKDevice &device, Texture parentTexture, const TextureViewDescriptor &descriptor)
    {
        mDevice = &device;
        mParentTexture = eastl::move(parentTexture);
        mDescriptor = descriptor;
        mLabelName = descriptor.label;
        auto &texture = *static_cast<VKTexture *>(mParentTexture.get());
        vk::ImageViewCreateInfo viewInfo = {};
        viewInfo.image = texture.getNativeImage();
        viewInfo.viewType = translateTextureViewDimension(descriptor.dimension);
        viewInfo.format = translateTextureFormat(descriptor.format);
        viewInfo.subresourceRange = texture.buildSubresourceRange(
            descriptor.aspect, descriptor.baseMipLevel, descriptor.mipLevelCount, descriptor.baseArrayLayer, descriptor.arrayLayerCount);
        mImageView = vkUnwrap(device.getNativeDevice().createImageViewUnique(viewInfo), "vkCreateImageView");
        mDevice->setDebugObjectName(vk::ObjectType::eImageView, reinterpret_cast<uint64_t>(static_cast<VkImageView>(mImageView.get())), mLabelName.c_str());
        mDestroyed = false;
    }

    uint32_t VKTextureView::getWidth() const
    {
        const auto *texture = getTexture();
        return texture != nullptr ? eastl::max(1u, texture->getWidth() >> mDescriptor.baseMipLevel) : 0u;
    }

    uint32_t VKTextureView::getHeight() const
    {
        const auto *texture = getTexture();
        return texture == nullptr ? 0u
            : (texture->getDimension() == TextureDimension::e1D ? 1u : eastl::max(1u, texture->getHeight() >> mDescriptor.baseMipLevel));
    }

    uint32_t VKTextureView::getLayerCount() const
    {
        const auto *texture = getTexture();
        return (texture != nullptr && texture->is3D()) ? 1u : mDescriptor.arrayLayerCount;
    }

    uint64_t VKTextureView::getBindlessHandle() const
    {
        VKDevice *device = nullptr;
        {
            ScopedLock lock(mStateMutex);
            if (mDevice == nullptr || mDevice->isDestroyed() || !mImageView || mDestroyed)
            {
                return 0u;
            }
            const auto *texture = getTexture();
            GVM_REQUIRE(texture != nullptr && (texture->getUsage() & TextureUsage::TextureBinding) != 0u,
                "VKTextureView::getBindlessHandle requires a texture created with TextureUsage::TextureBinding.");
            device = mDevice;
        }
        auto &table = device->getArgumentResources().getOrCreateTable();
        ScopedLock lock(mStateMutex);
        if (mDevice == nullptr || mDevice->isDestroyed() || !mImageView || mDestroyed)
        {
            return 0u;
        }
        return static_cast<uint64_t>(mArgumentSlots.get(
            table, VKArgumentTable::SampledImageBinding, {{}, mImageView.get(), vk::ImageLayout::eShaderReadOnlyOptimal}));
    }

    VKSampler::~VKSampler()
    {
        if (!mDestroyed)
        {
            mArgumentSlots.clear();
            mSampler.reset();
            mDevice = nullptr;
            mDestroyed = true;
        }
    }
    vk::Sampler VKSampler::getNativeSampler() const { return mSampler.get(); }
    VKDevice &VKSampler::getDevice() const { return *mDevice; }
    const SamplerDescriptor &VKSampler::getDescriptor() const { return mDescriptor; }
    VKArgumentSlotCache &VKSampler::getArgumentSlots() { return mArgumentSlots; }
    bool VKSampler::isDestroyed() const { return mDestroyed; }

    void VKSampler::init(VKDevice &device, const SamplerDescriptor &descriptor)
    {
        mDevice = &device;
        mDescriptor = descriptor;
        mLabelName = descriptor.label;

        const bool enableAniso = descriptor.maxAnisotropy > 1 && device.getCapabilities().supportsSamplerAnisotropy();
        vk::SamplerCreateInfo info = {};
        info.magFilter = translateFilter(descriptor.magFilter);
        info.minFilter = translateFilter(descriptor.minFilter);
        info.mipmapMode = translateMipmapFilter(descriptor.mipmapFilter);
        info.addressModeU = translateAddressMode(descriptor.addressModeU);
        info.addressModeV = translateAddressMode(descriptor.addressModeV);
        info.addressModeW = translateAddressMode(descriptor.addressModeW);
        info.anisotropyEnable = enableAniso ? vk::True : vk::False;
        info.maxAnisotropy = enableAniso ? eastl::min(static_cast<float>(descriptor.maxAnisotropy), device.getCapabilities().getMaxSamplerAnisotropy()) : 1.0f;
        info.compareEnable = descriptor.compare != CompareFunction::Undefined ? vk::True : vk::False;
        info.compareOp = translateCompareFunction(descriptor.compare);
        info.minLod = descriptor.lodMinClamp;
        info.maxLod = descriptor.lodMaxClamp;
        info.borderColor = vk::BorderColor::eFloatTransparentBlack;

        mSampler = vkUnwrap(device.getNativeDevice().createSamplerUnique(info), "vkCreateSampler");
        mDevice->setDebugObjectName(vk::ObjectType::eSampler, reinterpret_cast<uint64_t>(static_cast<VkSampler>(mSampler.get())), mLabelName.c_str());
        mDestroyed = false;
    }
} // namespace GVM::RHI::Vulkan
