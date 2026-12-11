#pragma once
#include <GVMRHI/GVMRHI.hpp>
#include <GVMRHI/Private/ResourceSnapshotTracker.hpp>
#include <GVMRHI/Private/TextureViewResolution.hpp>
#include <EASTL/shared_ptr.h>
#include <Metal/Metal.hpp>
#include "MDefines.hpp"
#include <mutex>

namespace GVM::RHI::Metal
{
    namespace Detail
    {
        constexpr uint32_t TextureDataLayoutOffsetAlignment = 4u;
        constexpr uint32_t MetalTextureBytesPerRowAlignment = 256u;

        /** Copies tightly packed texel-block rows between two differently strided transfer layouts. */
        void copyTextureRows(
            const uint8_t *sourceBytes,
            uint8_t *destinationBytes,
            uint64_t tightRowBytes,
            uint64_t sourceBytesPerRow,
            uint64_t sourceBytesPerImage,
            uint64_t destinationBytesPerRow,
            uint64_t destinationBytesPerImage,
            uint32_t rowCount,
            uint32_t depth);
    } // namespace Detail

    class MTexture final : public TextureImpl
    {
    public:
        MTexture() = default;
        ~MTexture() override;
        void init(MDevice *device, const TextureDescriptor &descriptor);
        void initWithNativeTexture(MDevice *device, MTL::Texture *nativeTexture, TextureUsageFlags usage, const eastl::string &labelName);
        MTL::Texture *getNativeTexture() const;
        MDevice &getDevice() const;
        TextureView createView(const TextureViewDescriptor &descriptor) override;
        TextureView createView() override;
        void unregisterView(const MTextureView *view);
        [[nodiscard]] uint32_t getWidth() const override;
        [[nodiscard]] uint32_t getHeight() const override;
        [[nodiscard]] uint32_t getDepth() const override;
        [[nodiscard]] uint32_t getMipLevelCount() const override;
        [[nodiscard]] uint32_t getArrayLayerCount() const override;
        [[nodiscard]] TextureFormat getFormat() const override;
        [[nodiscard]] TextureDimension getDimension() const override;
        [[nodiscard]] TextureStorageMode getStorageMode() const override;
        [[nodiscard]] TextureUsageFlags getUsage() const;

    private:
        MDevice *mDevice = nullptr;
        uint32_t mSnapshotSlot = Private::ResourceSnapshotTracker::InvalidSlot;
        MTL::Texture *mNativeTexture = nullptr;
        std::mutex mViewCacheMutex;
        Private::TextureViewCache mCachedViews;
        TextureDescriptor mDescriptor;
        bool mOwnsNativeTexture = false;
        bool mRegisteredResident = false;
    };

    class MTextureView final : public TextureViewImpl
    {
    public:
        MTextureView() = default;
        ~MTextureView() override;
        const TextureImpl *getSourceTexture() const override;
        TextureViewDescriptor getViewDescriptor() const override;
        void init(MDevice *device, Texture parentTexture, NS::SharedPtr<MTL::Texture> nativeTextureView, const TextureViewDescriptor &descriptor);
        TextureFormat getFormat() const override;
        uint32_t getWidth() const override;
        uint32_t getHeight() const override;
        MTL::Texture *getNativeTextureView() const;
        MTexture *getParentTexture() const;
        uint64_t getResourceId() const;
        uint64_t getBindlessHandle() const override;
        TextureViewDimension getDimension() const;
        const TextureViewDescriptor &getDescriptor() const;

    private:
        MDevice *mDevice = nullptr;
        NS::SharedPtr<MTL::Texture> mNativeTextureView;
        Texture mParentTexture;
        uint64_t mResourceId = 0;
        bool mRegisteredResident = false;
        TextureFormat mFormat = TextureFormat::Undefined;
        TextureViewDimension mDimension = TextureViewDimension::Undefined;
        TextureViewDescriptor mDescriptor = {};
    };

    class MSampler final : public SamplerImpl
    {
    public:
        MSampler() = default;
        ~MSampler() override = default;
        void init(MDevice *device, const SamplerDescriptor &descriptor);
        MTL::SamplerState *getNativeSampler() const;
        MDevice &getDevice() const;
        uint64_t getResourceId() const;
        const SamplerDescriptor &getDescriptor() const;

    private:
        MDevice *mDevice = nullptr;
        NS::SharedPtr<MTL::SamplerState> mNativeSampler;
        uint64_t mResourceId = 0;
        SamplerDescriptor mDescriptor{};
    };
} // namespace GVM::RHI::Metal
