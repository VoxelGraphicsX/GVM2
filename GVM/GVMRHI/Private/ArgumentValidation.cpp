#include "ArgumentValidation.hpp"

#include <GVMRHI/Private/GEnumUtils.hpp>

namespace GVM::RHI::Private
{
    namespace
    {
        /** Validates four-byte alignment and storage bounds for one buffer range, returning its resolved byte length. */
        uint64_t validateAlignedBufferRange(uint64_t storageSize, const BufferRange &range)
        {
            GVM_REQUIRE(range.offset <= storageSize, "Buffer offset exceeds allocation.");
            const uint64_t length = range.size == WholeSize ? storageSize - range.offset : range.size;
            GVM_REQUIRE(length != 0u && length <= storageSize - range.offset, "Buffer range is empty or exceeds allocation.");
            GVM_REQUIRE(range.offset % 4u == 0u, "Buffer offset must be 4-byte aligned.");
            return length;
        }
    } // namespace

    BindGroupEntryKind getBindGroupLayoutEntryKind(const BindGroupLayoutEntry &entry) noexcept
    {
        if (entry.sampler.type != SamplerBindingType::Undefined)
        {
            return BindGroupEntryKind::Sampler;
        }
        if (entry.texture.sampleType != TextureSampleType::Undefined || entry.storageTexture.access != StorageTextureAccess::Undefined)
        {
            return BindGroupEntryKind::TextureView;
        }
        if (entry.buffer.type != BufferBindingType::Undefined)
        {
            return BindGroupEntryKind::Buffer;
        }
        return BindGroupEntryKind::Undefined;
    }

    BindGroupEntryKind getBindGroupEntryKind(const BindGroupEntry &entry) noexcept
    {
        const bool hasBuffers = !entry.buffer.empty();
        const bool hasSamplers = !entry.sampler.empty();
        const bool hasTextureViews = !entry.textureView.empty();
        if (static_cast<uint32_t>(hasBuffers) + static_cast<uint32_t>(hasSamplers) + static_cast<uint32_t>(hasTextureViews) != 1u)
        {
            return BindGroupEntryKind::Undefined;
        }
        if (hasBuffers)
        {
            return BindGroupEntryKind::Buffer;
        }
        return hasSamplers ? BindGroupEntryKind::Sampler : BindGroupEntryKind::TextureView;
    }

    size_t getBindGroupEntryResourceCount(const BindGroupEntry &entry, BindGroupEntryKind kind) noexcept
    {
        switch (kind)
        {
        case BindGroupEntryKind::Buffer: return entry.buffer.size();
        case BindGroupEntryKind::Sampler: return entry.sampler.size();
        case BindGroupEntryKind::TextureView: return entry.textureView.size();
        default: return 0u;
        }
    }

    void validateArgumentSnapshotShape(const ArgumentLayoutDescriptor &layout, const ArgumentsDescriptor &descriptor)
    {
        GVM_REQUIRE(descriptor.values.size() == layout.byteSize &&
            descriptor.buffers.size() == layout.buffers.size() &&
            descriptor.resources.size() == layout.resources.size(),
            "Args snapshot does not match its pipeline argument layout.");
    }

    uint64_t validateArgumentBufferRange(const ArgumentBufferLayout &field, BufferUsageFlags bufferUsage, uint64_t storageSize, const BufferRange &range)
    {
        const auto requiredUsage = field.type == BufferBindingType::Uniform ? BufferUsage::Uniform : BufferUsage::Storage;
        GVM_REQUIRE((bufferUsage & requiredUsage) != 0u, "Args buffer usage does not match declared resource type.");
        return validateAlignedBufferRange(storageSize, range);
    }

    void validateArgumentSampler(const BindGroupLayoutEntry &entry, const ArgumentResource &resource, bool samplerLive, bool comparisonSampler)
    {
        const auto *textureView = eastl::get_if<TextureView>(&resource);
        GVM_REQUIRE(textureView == nullptr || textureView->isNull(), "Args sampler field cannot contain a texture view.");
        GVM_REQUIRE(samplerLive, "Args require a live sampler from the same device.");
        GVM_REQUIRE((entry.sampler.type == SamplerBindingType::Comparison) == comparisonSampler,
            "Args sampler comparison mode does not match its declared type.");
    }

    void validateArgumentTextureView(const BindGroupLayoutEntry &entry, const ArgumentResource &resource,
        bool viewLive, TextureViewDimension viewDimension, TextureUsageFlags textureUsage, TextureFormat viewFormat)
    {
        const auto *sampler = eastl::get_if<Sampler>(&resource);
        GVM_REQUIRE(sampler == nullptr || sampler->isNull(), "Args texture field cannot contain a sampler.");
        GVM_REQUIRE(viewLive, "Args require a live texture view from the same device.");
        const bool storage = entry.storageTexture.access != StorageTextureAccess::Undefined;
        const auto dimension = storage ? entry.storageTexture.viewDimension : entry.texture.viewDimension;
        const auto usage = storage ? TextureUsage::StorageBinding : TextureUsage::TextureBinding;
        GVM_REQUIRE(viewDimension == dimension && (textureUsage & usage) != 0u,
            "Args texture usage or view dimension does not match its declared type.");
        const TextureSampleType actualSampleType = getTextureSampleType(viewFormat);
        const bool sampleTypeMatches = entry.texture.sampleType == TextureSampleType::UnfilterableFloat
            ? actualSampleType == TextureSampleType::Float
            : actualSampleType == entry.texture.sampleType;
        GVM_REQUIRE(storage ? viewFormat == entry.storageTexture.format : sampleTypeMatches,
            "Args texture format does not match its declared type.");
    }

    uint64_t validateBindGroupBufferRange(uint64_t storageSize, const BufferRange &range)
    {
        return validateAlignedBufferRange(storageSize, range);
    }

    void requireArgumentSnapshot(bool pipelineDeclaresArguments, bool snapshotBound)
    {
        GVM_REQUIRE(!pipelineDeclaresArguments || snapshotBound, "Args pipelines require a snapshot before drawing or dispatching.");
    }
} // namespace GVM::RHI::Private
