#pragma once

#include <GVMRHI/GVMRHI.hpp>

#include <cstdint>

namespace GVM::RHI::Private
{
    /** Side of a blit transfer a buffer range is on; selects the usage bits the buffer must declare. */
    enum class TransferDirection
    {
        Source,
        Destination,
    };

    /** Validates one buffer range of a blit copy or fill on either backend: buffer is non-null, usage (the buffer's declared usage) permits the direction
        (CopySrc or MapWrite for sources; CopyDst, MapRead or QueryResolve for destinations), and [offset, offset + size) lies inside the buffer.
        apiName prefixes every message. */
    void validateTransferBufferRange(const char *apiName, const BufferImpl *buffer, BufferUsageFlags usage, uint64_t offset, uint64_t size, TransferDirection direction);

    /** Validates the shape of a fill on either backend: the destination buffer is non-null and its offset and size are multiples of four bytes. */
    void validateFillBufferRange(const BufferRange &destination);

    /** Validates that an ImageCopyTexture aspect matches its format and optional combined-aspect restriction. */
    void validateTextureCopyAspect(
        const char *apiName,
        TextureFormat format,
        TextureAspectFlags aspect,
        bool rejectPartialCombinedAspect);

    /** Validates one texture-to-texture copy endpoint against usage, optional aspect check, mip count, and subresource bounds. */
    void validateTextureCopyEndpoint(
        const char *apiName,
        const TextureImpl &texture,
        TextureUsageFlags usage,
        uint32_t arrayLayerCount,
        const ImageCopyTexture &endpoint,
        const Extent3D &copySize,
        bool isDestination,
        bool validateAspect);
} // namespace GVM::RHI::Private
