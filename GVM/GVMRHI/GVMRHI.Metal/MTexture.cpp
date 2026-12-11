#include "MTexture.hpp"
#include "MDevice.hpp"
#include "MEnumUtils.hpp"
#include <EASTL/make_intrusive.h>

#include <cstring>

namespace GVM::RHI::Metal
{
    namespace
    {
        TextureViewDescriptor buildDefaultTextureViewDescriptor(const TextureDescriptor &descriptor)
        {
            TextureViewDescriptor d = {};
            d.format = descriptor.format;
            d.dimension = Private::getTextureViewDimension(descriptor.dimension, descriptor.arrayLayerCount);
            d.mipLevelCount = descriptor.mipLevelCount;
            d.arrayLayerCount = descriptor.dimension == TextureDimension::e3D ? 1u : descriptor.arrayLayerCount;
            d.aspect = Private::isDepthFormat(descriptor.format) ? TextureAspect::DepthOnly : TextureAspect::All;
            return d;
        }

        void validateTextureStorageMode(MDevice *device, const TextureDescriptor &descriptor)
        {
            if (descriptor.storageMode != TextureStorageMode::TransientAttachment)
            {
                return;
            }
            GVM_REQUIRE(device != nullptr,
                "MTexture::init requires a Metal device for TextureStorageMode::TransientAttachment pixel-local textures.");
            constexpr TextureUsageFlags persistentAccess =
                TextureUsage::TextureBinding | TextureUsage::StorageBinding | TextureUsage::CopySrc | TextureUsage::CopyDst;
            GVM_REQUIRE((descriptor.usage & TextureUsage::RenderAttachment) != 0u &&
                (descriptor.usage & TextureUsage::PixelLocalAttachment) != 0u,
                "MTexture::init requires TextureStorageMode::TransientAttachment textures to use RenderAttachment|PixelLocalAttachment.");
            GVM_REQUIRE((descriptor.usage & persistentAccess) == 0u,
                "MTexture::init does not allow sampled/storage/copy usage on TextureStorageMode::TransientAttachment pixel-local textures.");
            GVM_REQUIRE(descriptor.dimension == TextureDimension::e2D && descriptor.mipLevelCount == 1u && descriptor.arrayLayerCount == 1u,
                "MTexture::init requires TextureStorageMode::TransientAttachment textures to be single-mip single-layer 2D attachments.");
        }

        MTL::StorageMode translateTextureStorageModeToMTL(TextureStorageMode storageMode)
        {
            if (storageMode == TextureStorageMode::Persistent)
            {
                return MTL::StorageMode::StorageModePrivate;
            }
            if (storageMode == TextureStorageMode::TransientAttachment)
            {
                return MTL::StorageMode::StorageModeMemoryless;
            }
            GVM_FATAL("MTexture::init received an unsupported TextureStorageMode.");
        }
    } // namespace

    namespace Detail
    {
        void copyTextureRows(
            const uint8_t *sourceBytes,
            uint8_t *destinationBytes,
            uint64_t tightRowBytes,
            uint64_t sourceBytesPerRow,
            uint64_t sourceBytesPerImage,
            uint64_t destinationBytesPerRow,
            uint64_t destinationBytesPerImage,
            uint32_t rowCount,
            uint32_t depth)
        {
            for (uint32_t slice = 0u; slice < depth; ++slice)
            {
                const uint8_t *sliceSrc = sourceBytes + static_cast<uint64_t>(slice) * sourceBytesPerImage;
                uint8_t *sliceDst = destinationBytes + static_cast<uint64_t>(slice) * destinationBytesPerImage;
                for (uint32_t row = 0u; row < rowCount; ++row)
                {
                    std::memcpy(sliceDst + static_cast<uint64_t>(row) * destinationBytesPerRow,
                        sliceSrc + static_cast<uint64_t>(row) * sourceBytesPerRow, tightRowBytes);
                }
            }
        }
    } // namespace Detail

    MTexture::~MTexture()
    {
        MTL::Texture *nativeToRelease = nullptr;
        MDevice *device = nullptr;
        bool shouldUnregister = false;
        {
            std::scoped_lock lock(mViewCacheMutex);
            mCachedViews.clear();
            nativeToRelease = mNativeTexture;
            mNativeTexture = nullptr;
            device = mDevice;
            mDevice = nullptr;
            shouldUnregister = mRegisteredResident && mDescriptor.storageMode != TextureStorageMode::TransientAttachment;
            mRegisteredResident = false;
            mOwnsNativeTexture = false;
        }
        if (device != nullptr)
        {
            device->getResourceSnapshotTracker().remove(mSnapshotSlot);
        }
        if (nativeToRelease != nullptr)
        {
            if (shouldUnregister && device != nullptr)
            {
                device->unregisterResidentAllocation(nativeToRelease);
            }
            nativeToRelease->release();
        }
    }

    void MTexture::init(MDevice *device, const TextureDescriptor &descriptor)
    {
        const auto autoreleasePool = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
        GVM_REQUIRE(!Private::hasStencilAspect(descriptor.format),
            "MTexture::init: stencil texture formats are not supported yet.");
        validateTextureStorageMode(device, descriptor);
        mDevice = device;
        mOwnsNativeTexture = true;
        mRegisteredResident = false;

        const auto td = NS::TransferPtr(MTL::TextureDescriptor::alloc()->init());
        td->setTextureType(translateTextureDimensionToMTL(descriptor.dimension, descriptor.arrayLayerCount));
        td->setPixelFormat(translateTextureFormatToMTL(descriptor.format));
        td->setWidth(descriptor.size.width);
        td->setHeight(descriptor.size.height);
        td->setDepth(descriptor.size.depth);
        td->setArrayLength(descriptor.arrayLayerCount);
        td->setMipmapLevelCount(descriptor.mipLevelCount);
        td->setStorageMode(translateTextureStorageModeToMTL(descriptor.storageMode));
        td->setUsage(translateTextureUsageToMTL(descriptor.usage));
        GVM_ASSERT(td->hazardTrackingMode() != MTL::HazardTrackingModeUntracked,
            "Metal textures must remain hazard-tracked unless explicit untracked barrier synthesis is implemented.");
        mNativeTexture = device->getNativeDevice()->newTexture(td.get());
        GVM_REQUIRE(mNativeTexture != nullptr,
            descriptor.storageMode == TextureStorageMode::TransientAttachment
                ? "MTexture::init failed to create a transient pixel-local attachment texture."
                : "MTexture::init failed to create Metal texture.");
        mNativeTexture->setLabel(NS::String::string(descriptor.label.c_str(), NS::UTF8StringEncoding));
        if (descriptor.storageMode != TextureStorageMode::TransientAttachment)
        {
            device->registerResidentAllocation(mNativeTexture);
            mRegisteredResident = true;
        }
        mLabelName = descriptor.label;
        mDescriptor = descriptor;
        mCachedViews.clear();
        if (device != nullptr)
        {
            device->getResourceSnapshotTracker().add(mSnapshotSlot, Private::makeTextureSnapshotEntry(mDescriptor));
        }
    }

    void MTexture::initWithNativeTexture(MDevice *device, MTL::Texture *nativeTexture, TextureUsageFlags usage, const eastl::string &labelName)
    {
        GVM_REQUIRE(nativeTexture != nullptr, "MTexture::initWithNativeTexture requires a non-null native Metal texture.");
        mDevice = device;
        mNativeTexture = nativeTexture->retain();
        mLabelName = labelName;
        mOwnsNativeTexture = false;
        mRegisteredResident = false;
        if (device != nullptr && mNativeTexture->storageMode() != MTL::StorageModeMemoryless)
        {
            device->registerResidentAllocation(mNativeTexture);
            mRegisteredResident = true;
        }
        mDescriptor = {};
        mDescriptor.label = labelName;
        const MTL::TextureType nativeType = nativeTexture->textureType();
        if (nativeType == MTL::TextureType1D || nativeType == MTL::TextureType1DArray)
        {
            mDescriptor.dimension = TextureDimension::e1D;
        }
        else if (nativeType == MTL::TextureType3D)
        {
            mDescriptor.dimension = TextureDimension::e3D;
        }
        else
        {
            mDescriptor.dimension = TextureDimension::e2D;
        }
        mDescriptor.size = {static_cast<uint32_t>(nativeTexture->width()), static_cast<uint32_t>(nativeTexture->height()), static_cast<uint32_t>(nativeTexture->depth())};
        mDescriptor.arrayLayerCount = static_cast<uint32_t>(nativeTexture->arrayLength());
        mDescriptor.mipLevelCount = static_cast<uint32_t>(nativeTexture->mipmapLevelCount());
        mDescriptor.format = translateMTLTextureFormatToGVM(nativeTexture->pixelFormat());
        mDescriptor.usage = usage;
        mDescriptor.storageMode = mNativeTexture->storageMode() == MTL::StorageModeMemoryless
            ? TextureStorageMode::TransientAttachment
            : TextureStorageMode::Persistent;
        mCachedViews.clear();
        if (device != nullptr)
        {
            device->getResourceSnapshotTracker().add(mSnapshotSlot, Private::makeTextureSnapshotEntry(mDescriptor));
        }
    }

    TextureView MTexture::createView(const TextureViewDescriptor &descriptor)
    {
        TextureViewDescriptor resolved = Private::resolveTextureViewDescriptor(mDescriptor, descriptor);
        resolved.aspect = Private::isDepthFormat(resolved.format) ? TextureAspect::DepthOnly : TextureAspect::All;

        NS::SharedPtr<MTL::Texture> sourceNative;
        MDevice *device = nullptr;
        {
            std::scoped_lock lock(mViewCacheMutex);
            if (const TextureView cached = mCachedViews.find(resolved); !cached.isNull())
            {
                return cached;
            }
            GVM_REQUIRE(mNativeTexture != nullptr, "MTexture::createView was called after the native Metal texture had been destroyed.");
            sourceNative = NS::RetainPtr(mNativeTexture);
            device = mDevice;
        }

        MTL::Texture *rawView = nullptr;
        if (mDescriptor.storageMode == TextureStorageMode::TransientAttachment)
        {
            GVM_REQUIRE(Private::equalTextureViewDescriptors(buildDefaultTextureViewDescriptor(mDescriptor), resolved),
                "MTexture::createView does not support reinterpretation or subresource views for Metal memoryless pixel-local attachments.");
            rawView = sourceNative->retain();
        }
        else
        {
            rawView = sourceNative->newTextureView(
                translateTextureFormatToMTL(resolved.format),
                translateTextureViewDimensionToMTL(resolved.dimension),
                NS::Range(resolved.baseMipLevel, resolved.mipLevelCount),
                NS::Range(resolved.baseArrayLayer, resolved.arrayLayerCount));
        }
        auto nativeView = NS::TransferPtr(rawView);
        GVM_REQUIRE(nativeView.get() != nullptr, "MTexture::createView failed to create a Metal texture view.");

        auto createdView = eastl::make_intrusive<MTextureView>();
        createdView->init(device, Texture(this), eastl::move(nativeView), resolved);

        std::scoped_lock lock(mViewCacheMutex);
        GVM_REQUIRE(mNativeTexture != nullptr, "MTexture::createView was called after the native Metal texture had been destroyed.");
        if (const TextureView cached = mCachedViews.find(resolved); !cached.isNull())
        {
            return cached;
        }
        mCachedViews.insert(resolved, createdView.get());
        return createdView;
    }

    TextureView MTexture::createView()
    {
        TextureViewDescriptor d = buildDefaultTextureViewDescriptor(mDescriptor);
        d.label = mOwnsNativeTexture ? mLabelName : (mLabelName + "__DefaultView__");
        return createView(d);
    }

    void MTexture::unregisterView(const MTextureView *view)
    {
        std::scoped_lock lock(mViewCacheMutex);
        mCachedViews.remove(view);
    }

    MTL::Texture *MTexture::getNativeTexture() const { return mNativeTexture; }
    MDevice &MTexture::getDevice() const { return *mDevice; }
    uint32_t MTexture::getWidth() const { return mDescriptor.size.width; }
    uint32_t MTexture::getHeight() const { return mDescriptor.size.height; }
    uint32_t MTexture::getDepth() const { return mDescriptor.size.depth; }
    uint32_t MTexture::getMipLevelCount() const { return mDescriptor.mipLevelCount; }
    uint32_t MTexture::getArrayLayerCount() const { return mDescriptor.arrayLayerCount; }
    TextureFormat MTexture::getFormat() const { return mDescriptor.format; }
    TextureDimension MTexture::getDimension() const { return mDescriptor.dimension; }
    TextureStorageMode MTexture::getStorageMode() const { return mDescriptor.storageMode; }
    TextureUsageFlags MTexture::getUsage() const { return mDescriptor.usage; }

    MTextureView::~MTextureView()
    {
        if (mRegisteredResident && mDevice != nullptr && mNativeTextureView)
        {
            mDevice->unregisterResidentAllocation(mNativeTextureView.get());
            mRegisteredResident = false;
        }
        mNativeTextureView.reset();
        mDevice = nullptr;
        mResourceId = 0u;
        if (!mParentTexture.isNull())
        {
            static_cast<MTexture *>(mParentTexture.get())->unregisterView(this);
        }
        mParentTexture.reset();
    }

    void MTextureView::init(MDevice *device, Texture parentTexture, NS::SharedPtr<MTL::Texture> nativeTextureView, const TextureViewDescriptor &descriptor)
    {
        const auto autoreleasePool = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
        mDevice = device;
        mParentTexture = eastl::move(parentTexture);
        mNativeTextureView = eastl::move(nativeTextureView);
        mResourceId = mNativeTextureView ? mNativeTextureView->gpuResourceID()._impl : 0u;
        mFormat = descriptor.format;
        mDimension = descriptor.dimension;
        mDescriptor = descriptor;
        mLabelName = descriptor.label;
        if (mNativeTextureView)
        {
            mNativeTextureView->setLabel(NS::String::string(descriptor.label.c_str(), NS::UTF8StringEncoding));
            const MTL::Texture *parentNative = !mParentTexture.isNull() ? static_cast<const MTexture *>(mParentTexture.get())->getNativeTexture() : nullptr;
            if (device != nullptr && mNativeTextureView.get() != parentNative && mNativeTextureView->storageMode() != MTL::StorageModeMemoryless)
            {
                device->registerResidentAllocation(mNativeTextureView.get());
                mRegisteredResident = true;
            }
        }
    }

    const TextureImpl *MTextureView::getSourceTexture() const { return mParentTexture.get(); }
    TextureViewDescriptor MTextureView::getViewDescriptor() const { return mDescriptor; }
    TextureFormat MTextureView::getFormat() const { return mFormat; }
    uint32_t MTextureView::getWidth() const { return mNativeTextureView ? static_cast<uint32_t>(mNativeTextureView->width()) : 0u; }
    uint32_t MTextureView::getHeight() const { return mNativeTextureView ? static_cast<uint32_t>(mNativeTextureView->height()) : 0u; }
    MTL::Texture *MTextureView::getNativeTextureView() const { return mNativeTextureView.get(); }
    MTexture *MTextureView::getParentTexture() const { return static_cast<MTexture *>(mParentTexture.get()); }
    uint64_t MTextureView::getResourceId() const { return mResourceId; }
    uint64_t MTextureView::getBindlessHandle() const { return mResourceId; }
    TextureViewDimension MTextureView::getDimension() const { return mDimension; }
    const TextureViewDescriptor &MTextureView::getDescriptor() const { return mDescriptor; }

    void MSampler::init(MDevice *device, const SamplerDescriptor &descriptor)
    {
        const auto autoreleasePool = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
        mDevice = device;
        const auto sd = NS::TransferPtr(MTL::SamplerDescriptor::alloc()->init());
        if (!descriptor.label.empty())
        {
            sd->setLabel(NS::String::string(descriptor.label.c_str(), NS::UTF8StringEncoding));
        }
        sd->setMinFilter(translateSamplerFilterToMTL(descriptor.minFilter));
        sd->setMagFilter(translateSamplerFilterToMTL(descriptor.magFilter));
        sd->setMipFilter(translateSamplerMipFilterToMTL(descriptor.mipmapFilter));
        sd->setSAddressMode(translateAddressModeToMTL(descriptor.addressModeU));
        sd->setTAddressMode(translateAddressModeToMTL(descriptor.addressModeV));
        sd->setRAddressMode(translateAddressModeToMTL(descriptor.addressModeW));
        sd->setLodMinClamp(descriptor.lodMinClamp);
        sd->setLodMaxClamp(descriptor.lodMaxClamp);
        if (descriptor.maxAnisotropy > 0)
        {
            sd->setMaxAnisotropy(descriptor.maxAnisotropy);
        }
        sd->setSupportArgumentBuffers(true);
        if (descriptor.compare != CompareFunction::Undefined)
        {
            sd->setCompareFunction(translateCompareFunctionToMTL(descriptor.compare));
        }
        mNativeSampler = NS::TransferPtr(device->getNativeDevice()->newSamplerState(sd.get()));
        GVM_REQUIRE(mNativeSampler.get() != nullptr, "MSampler::init failed to create a native Metal sampler state.");
        mDescriptor = descriptor;
        mResourceId = mNativeSampler->gpuResourceID()._impl;
    }

    MTL::SamplerState *MSampler::getNativeSampler() const { return mNativeSampler.get(); }
    MDevice &MSampler::getDevice() const { return *mDevice; }
    uint64_t MSampler::getResourceId() const { return mResourceId; }
    const SamplerDescriptor &MSampler::getDescriptor() const { return mDescriptor; }
} // namespace GVM::RHI::Metal
