#include "MBlitPassEncoder.hpp"
#include "MBuffer.hpp"
#include "MCommandEncoder.hpp"
#include "MDevice.hpp"
#include "MEnumUtils.hpp"
#include "MQuerySet.hpp"
#include "MTexture.hpp"
#include <GVMRHI/Private/BlitPassValidation.hpp>
#include <GVMRHI/Private/TextureCopyFootprint.hpp>
#include <EASTL/algorithm.h>

namespace GVM::RHI::Metal
{
    namespace
    {
        uint64_t metalTextureBytesPerImageArgument(MTL::TextureType textureType, uint64_t bytesPerImage)
        {
            if (textureType == MTL::TextureType1D || textureType == MTL::TextureType2D || textureType == MTL::TextureType2DMultisample)
            {
                return 0u;
            }
            return bytesPerImage;
        }
    } // namespace

    MBlitPassEncoder::MBlitPassEncoder() = default;

    MBlitPassEncoder::~MBlitPassEncoder()
    {
        GVM_REQUIRE(mEnded, "MBlitPassEncoder destroyed without calling end().");
        if (mNativeCommandEncoder != nullptr)
        {
            mNativeCommandEncoder->release();
            mNativeCommandEncoder = nullptr;
        }
    }

    void MBlitPassEncoder::init(MDevice *device, MCommandEncoder *commandEncoder, const BlitPassDescriptor &descriptor)
    {
        const auto autoreleasePool = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
        mDevice = device;
        mWeakCommandEncoder = commandEncoder;

        if (!hasMetalPassQueryWrites(descriptor.timestampWrites, descriptor.counterWrites))
        {
            mNativeCommandEncoder = mWeakCommandEncoder->getNativeCommandEncoder()->blitCommandEncoder();
        }
        else
        {
            const auto blitDesc = NS::TransferPtr(MTL::BlitPassDescriptor::alloc()->init());
            configureMetalPassQueryWrites(
                "MBlitPassEncoder::init", "MBlitPassEncoder::init",
                descriptor.timestampWrites, descriptor.counterWrites,
                [&](uint32_t slot, MQuerySet *qs, uint32_t beginIdx, uint32_t endIdx, bool)
                {
                    auto *att = blitDesc->sampleBufferAttachments()->object(slot);
                    att->setSampleBuffer(qs->getNativeCounterSampleBuffer());
                    att->setStartOfEncoderSampleIndex(toMetalCounterSampleIndex(beginIdx));
                    att->setEndOfEncoderSampleIndex(toMetalCounterSampleIndex(endIdx));
                },
                [&](const QuerySet &qs) { mWeakCommandEncoder->retainQuerySet(qs); });
            mNativeCommandEncoder = mWeakCommandEncoder->getNativeCommandEncoder()->blitCommandEncoder(blitDesc.get());
        }

        mLabelName = descriptor.label;
        mNativeCommandEncoder->retain();
        if (!descriptor.label.empty())
        {
            mNativeCommandEncoder->setLabel(NS::String::string(descriptor.label.c_str(), NS::UTF8StringEncoding));
        }
    }

    void MBlitPassEncoder::copyBufferToBuffer(BufferRange source, BufferRange destination)
    {
        GVM_REQUIRE(!mEnded, "MBlitPassEncoder::copyBufferToBuffer called on an ended pass.");
        GVM_REQUIRE(!source.buffer.isNull() && !destination.buffer.isNull(),
            "Buffer copy requires source and destination resources.");
        const uint64_t copySize = eastl::min(source.size, destination.size);
        if (copySize == 0u)
        {
            return;
        }
        auto *srcBuf = static_cast<MBuffer *>(source.buffer.get());
        auto *dstBuf = static_cast<MBuffer *>(destination.buffer.get());
        Private::validateTransferBufferRange("copyBufferToBuffer", srcBuf, srcBuf->getUsage(), source.offset, copySize, Private::TransferDirection::Source);
        Private::validateTransferBufferRange("copyBufferToBuffer", dstBuf, dstBuf->getUsage(), destination.offset, copySize, Private::TransferDirection::Destination);
        if (mWeakCommandEncoder != nullptr)
        {
            mWeakCommandEncoder->retainBuffer(source.buffer);
            mWeakCommandEncoder->retainBuffer(destination.buffer);
        }
        mNativeCommandEncoder->copyFromBuffer(srcBuf->getNativeBuffer(), source.offset, dstBuf->getNativeBuffer(), destination.offset, copySize);
    }

    void MBlitPassEncoder::copyBufferToTexture(const ImageCopyBuffer &source, const ImageCopyTexture &destination, const Extent3D &copySize)
    {
        GVM_REQUIRE(!mEnded, "MBlitPassEncoder::copyBufferToTexture called on an ended pass.");
        GVM_REQUIRE(!source.buffer.isNull() && !destination.texture.isNull(),
            "Texture upload requires source and destination resources.");
        auto *dstTex = static_cast<MTexture *>(destination.texture.get());
        Private::validateTextureCopyEndpoint("MBlitPassEncoder::copyBufferToTexture", *dstTex, dstTex->getUsage(), dstTex->getArrayLayerCount(), destination, copySize, true, true);
        if (copySize.width == 0u || copySize.height == 0u || copySize.depth == 0u)
        {
            return;
        }
        const auto footprint = Private::computeTextureCopyFootprint("MBlitPassEncoder::copyBufferToTexture", destination.texture->getFormat(), source.layout, copySize, 1u);
        auto *srcBuf = static_cast<MBuffer *>(source.buffer.get());
        Private::validateTransferBufferRange("copyBufferToTexture", srcBuf, srcBuf->getUsage(), 0u, footprint.minimumDataBytes, Private::TransferDirection::Source);
        if ((dstTex->getUsage() & TextureUsage::TextureBinding) != 0u)
        {
            mWroteBindlessTexture = true;
        }
        if (mWeakCommandEncoder != nullptr)
        {
            mWeakCommandEncoder->retainBuffer(source.buffer);
            mWeakCommandEncoder->retainTexture(destination.texture);
        }
        MTL::Texture *nativeDst = dstTex->getNativeTexture();
        const MTL::TextureType texType = nativeDst->textureType();
        const bool is3D = texType == MTL::TextureType3D;
        const NS::UInteger dstSlice = is3D ? 0u : static_cast<NS::UInteger>(destination.origin.z);
        const MTL::Origin origin = MTL::Origin::Make(destination.origin.x, destination.origin.y, is3D ? destination.origin.z : 0u);
        if (is3D)
        {
            mNativeCommandEncoder->copyFromBuffer(srcBuf->getNativeBuffer(), source.layout.offset, footprint.bytesPerRow, footprint.bytesPerImage,
                MTL::Size::Make(copySize.width, copySize.height, copySize.depth), nativeDst, dstSlice, destination.mipLevel, origin);
            return;
        }
        const uint64_t bpi = metalTextureBytesPerImageArgument(texType, footprint.bytesPerImage);
        const MTL::Size sliceSize = MTL::Size::Make(copySize.width, copySize.height, 1u);
        for (uint32_t slice = 0u; slice < copySize.depth; ++slice)
        {
            mNativeCommandEncoder->copyFromBuffer(srcBuf->getNativeBuffer(), source.layout.offset + slice * footprint.bytesPerImage,
                footprint.bytesPerRow, bpi, sliceSize, nativeDst, dstSlice + slice, destination.mipLevel, origin);
        }
    }

    void MBlitPassEncoder::copyTextureToBuffer(const ImageCopyTexture &source, const ImageCopyBuffer &destination, const Extent3D &copySize)
    {
        GVM_REQUIRE(!mEnded, "MBlitPassEncoder::copyTextureToBuffer called on an ended pass.");
        GVM_REQUIRE(!source.texture.isNull() && !destination.buffer.isNull(),
            "Texture readback requires source and destination resources.");
        auto *srcTex = static_cast<MTexture *>(source.texture.get());
        Private::validateTextureCopyEndpoint("MBlitPassEncoder::copyTextureToBuffer", *srcTex, srcTex->getUsage(), srcTex->getArrayLayerCount(), source, copySize, false, true);
        if (copySize.width == 0u || copySize.height == 0u || copySize.depth == 0u)
        {
            return;
        }
        const auto footprint = Private::computeTextureCopyFootprint("MBlitPassEncoder::copyTextureToBuffer", source.texture->getFormat(), destination.layout, copySize, 1u);
        auto *dstBuf = static_cast<MBuffer *>(destination.buffer.get());
        Private::validateTransferBufferRange("copyTextureToBuffer", dstBuf, dstBuf->getUsage(), 0u, footprint.minimumDataBytes, Private::TransferDirection::Destination);
        if (mWeakCommandEncoder != nullptr)
        {
            mWeakCommandEncoder->retainTexture(source.texture);
            mWeakCommandEncoder->retainBuffer(destination.buffer);
        }
        MTL::Texture *nativeSrc = srcTex->getNativeTexture();
        const MTL::TextureType texType = nativeSrc->textureType();
        const bool is3D = texType == MTL::TextureType3D;
        const NS::UInteger srcSlice = is3D ? 0u : static_cast<NS::UInteger>(source.origin.z);
        const MTL::Origin origin = MTL::Origin::Make(source.origin.x, source.origin.y, is3D ? source.origin.z : 0u);
        if (is3D)
        {
            mNativeCommandEncoder->copyFromTexture(nativeSrc, srcSlice, source.mipLevel, origin,
                MTL::Size::Make(copySize.width, copySize.height, copySize.depth),
                dstBuf->getNativeBuffer(), destination.layout.offset, footprint.bytesPerRow, footprint.bytesPerImage);
            return;
        }
        const uint64_t bpi = metalTextureBytesPerImageArgument(texType, footprint.bytesPerImage);
        const MTL::Size sliceSize = MTL::Size::Make(copySize.width, copySize.height, 1u);
        for (uint32_t slice = 0u; slice < copySize.depth; ++slice)
        {
            mNativeCommandEncoder->copyFromTexture(nativeSrc, srcSlice + slice, source.mipLevel, origin, sliceSize,
                dstBuf->getNativeBuffer(), destination.layout.offset + slice * footprint.bytesPerImage, footprint.bytesPerRow, bpi);
        }
    }

    void MBlitPassEncoder::copyTextureToTexture(const ImageCopyTexture &source, const ImageCopyTexture &destination, const Extent3D &copySize)
    {
        GVM_REQUIRE(!mEnded, "MBlitPassEncoder::copyTextureToTexture called on an ended pass.");
        GVM_REQUIRE(!source.texture.isNull() && !destination.texture.isNull(),
            "MBlitPassEncoder::copyTextureToTexture requires source and destination textures.");
        auto *srcTex = static_cast<MTexture *>(source.texture.get());
        auto *dstTex = static_cast<MTexture *>(destination.texture.get());
        Private::validateTextureCopyEndpoint("MBlitPassEncoder::copyTextureToTexture", *srcTex, srcTex->getUsage(), srcTex->getArrayLayerCount(), source, copySize, false, true);
        Private::validateTextureCopyEndpoint("MBlitPassEncoder::copyTextureToTexture", *dstTex, dstTex->getUsage(), dstTex->getArrayLayerCount(), destination, copySize, true, true);
        if (copySize.width == 0u || copySize.height == 0u || copySize.depth == 0u)
        {
            return;
        }
        GVM_REQUIRE(!(srcTex == dstTex && source.mipLevel == destination.mipLevel &&
            source.origin.z < destination.origin.z + copySize.depth && destination.origin.z < source.origin.z + copySize.depth),
            "MBlitPassEncoder::copyTextureToTexture cannot copy overlapping subresources within the same texture.");
        if ((dstTex->getUsage() & TextureUsage::TextureBinding) != 0u)
        {
            mWroteBindlessTexture = true;
        }
        if (mWeakCommandEncoder != nullptr)
        {
            mWeakCommandEncoder->retainTexture(source.texture);
            mWeakCommandEncoder->retainTexture(destination.texture);
        }
        MTL::Texture *nativeSrc = srcTex->getNativeTexture();
        MTL::Texture *nativeDst = dstTex->getNativeTexture();
        const bool src3D = nativeSrc->textureType() == MTL::TextureType3D;
        const bool dst3D = nativeDst->textureType() == MTL::TextureType3D;
        if (src3D && dst3D)
        {
            mNativeCommandEncoder->copyFromTexture(
                nativeSrc, 0u, source.mipLevel, MTL::Origin::Make(source.origin.x, source.origin.y, source.origin.z),
                MTL::Size::Make(copySize.width, copySize.height, copySize.depth),
                nativeDst, 0u, destination.mipLevel, MTL::Origin::Make(destination.origin.x, destination.origin.y, destination.origin.z));
            return;
        }
        const MTL::Size sliceSize = MTL::Size::Make(copySize.width, copySize.height, 1u);
        for (uint32_t slice = 0u; slice < copySize.depth; ++slice)
        {
            mNativeCommandEncoder->copyFromTexture(
                nativeSrc, src3D ? 0u : static_cast<NS::UInteger>(source.origin.z + slice), source.mipLevel,
                MTL::Origin::Make(source.origin.x, source.origin.y, src3D ? static_cast<NS::UInteger>(source.origin.z + slice) : 0u),
                sliceSize,
                nativeDst, dst3D ? 0u : static_cast<NS::UInteger>(destination.origin.z + slice), destination.mipLevel,
                MTL::Origin::Make(destination.origin.x, destination.origin.y, dst3D ? static_cast<NS::UInteger>(destination.origin.z + slice) : 0u));
        }
    }

    void MBlitPassEncoder::fillBuffer(BufferRange source, uint8_t value)
    {
        GVM_REQUIRE(!mEnded, "MBlitPassEncoder::fillBuffer called on an ended pass.");
        Private::validateFillBufferRange(source);
        auto *dstBuf = static_cast<MBuffer *>(source.buffer.get());
        Private::validateTransferBufferRange("fillBuffer", dstBuf, dstBuf->getUsage(), source.offset, source.size, Private::TransferDirection::Destination);
        if (source.size == 0u)
        {
            return;
        }
        if (mWeakCommandEncoder != nullptr)
        {
            mWeakCommandEncoder->retainBuffer(source.buffer);
        }
        mNativeCommandEncoder->fillBuffer(dstBuf->getNativeBuffer(), NS::Range(source.offset, source.size), value);
    }

    void MBlitPassEncoder::end()
    {
        if (mEnded)
        {
            return;
        }
        if (mWroteBindlessTexture && mWeakCommandEncoder != nullptr)
        {
            if (MTL::Fence *fence = mWeakCommandEncoder->acquireBindlessWriteFence())
            {
                mNativeCommandEncoder->updateFence(fence);
            }
        }
        mNativeCommandEncoder->endEncoding();
        if (mWeakCommandEncoder != nullptr)
        {
            mWeakCommandEncoder->notifyPassEnded();
        }
        mEnded = true;
    }
} // namespace GVM::RHI::Metal
