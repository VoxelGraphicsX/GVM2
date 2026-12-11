#include "MBindGroup.hpp"
#include "MBuffer.hpp"
#include "MDevice.hpp"
#include "MEnumUtils.hpp"
#include "MTexture.hpp"
#include <EASTL/algorithm.h>
#include <EASTL/sort.h>
#include <EASTL/type_traits.h>
#include <GVMRHI/Private/ArgumentValidation.hpp>

namespace GVM::RHI::Metal
{
    namespace
    {
        /** Declares indirect resources with hazard-tracked render stages or the compute encoder's implicit stage. */
        template <class T>
        void trackUsageImpl(T *encoder, const eastl::vector<MBindGroup::ResourceUseInfo> &infos,
            const eastl::vector<NS::SharedPtr<MTL::Buffer>> &nested, MTL::RenderStages stages = 0)
        {
            for (const auto &info : infos)
            {
                if (info.resources.empty())
                {
                    continue;
                }
                if constexpr (eastl::is_same_v<T, MTL::RenderCommandEncoder>)
                {
                    encoder->useResources(info.resources.data(), info.resources.size(), info.usage, stages);
                }
                else
                {
                    encoder->useResources(info.resources.data(), info.resources.size(), info.usage);
                }
            }
            for (const auto &buffer : nested)
            {
                if (!buffer)
                {
                    continue;
                }
                if constexpr (eastl::is_same_v<T, MTL::RenderCommandEncoder>)
                {
                    encoder->useResource(buffer.get(), MTL::ResourceUsageRead, stages);
                }
                else
                {
                    encoder->useResource(buffer.get(), MTL::ResourceUsageRead);
                }
            }
        }

        /** Releases all manually retained MTL::Resource pointers in a ResourceUseInfo list. */
        void releaseResources(eastl::vector<MTL::Resource *> &resources) noexcept
        {
            for (MTL::Resource *resource : resources)
            {
                if (resource != nullptr)
                {
                    resource->release();
                }
            }
            resources.clear();
        }
    } // namespace

    void MBindGroupLayout::init(MDevice *device, const BindGroupLayoutDescriptor &descriptor)
    {
        mDevice = device;
        mDescriptor = descriptor;
        eastl::sort(mDescriptor.entries.begin(), mDescriptor.entries.end(), [](const BindGroupLayoutEntry &a, const BindGroupLayoutEntry &b)
        {
            return a.binding < b.binding;
        });
        mVisibilityMask = ShaderStage::None;
        mResourceUsages.clear();
        mResourceUsages.reserve(mDescriptor.entries.size());
        for (const auto &entry : mDescriptor.entries)
        {
            mVisibilityMask |= entry.visibility;
            if (entry.sampler.type != SamplerBindingType::Undefined || entry.texture.sampleType != TextureSampleType::Undefined)
            {
                mResourceUsages.push_back(MTL::ResourceUsageSample);
            }
            else if (entry.storageTexture.access != StorageTextureAccess::Undefined)
            {
                mResourceUsages.push_back(translateStorageTextureAccessToMTL(entry.storageTexture.access));
            }
            else if (entry.buffer.type != BufferBindingType::Undefined)
            {
                if ((entry.buffer.type == BufferBindingType::Uniform || entry.buffer.type == BufferBindingType::ReadOnlyStorage) &&
                    entry.buffer.access == StorageBufferAccess::Undefined)
                {
                    mResourceUsages.push_back(MTL::ResourceUsageRead);
                }
                else
                {
                    mResourceUsages.push_back(translateStorageBufferAccessToMTL(entry.buffer.access));
                }
            }
            else
            {
                GVM_FATAL("Unsupported bind group binding type.");
            }
        }
    }

    const BindGroupLayoutDescriptor &MBindGroupLayout::getDescriptor() const { return mDescriptor; }
    const eastl::vector<MTL::ResourceUsage> &MBindGroupLayout::getResourceUsages() const { return mResourceUsages; }
    ShaderStageFlags MBindGroupLayout::getVisibilityMask() const noexcept { return mVisibilityMask; }

    void MPipelineLayout::init(MDevice *device, const PipelineLayoutDescriptor &descriptor)
    {
        const auto &args = descriptor.arguments;
        GVM_REQUIRE(args.byteSize != 0u || (args.buffers.empty() && args.resources.empty()),
            "A zero-byte Metal Args layout cannot contain shader resource fields.");
        if (args.byteSize != 0u)
        {
            GVM_REQUIRE(descriptor.bindGroupLayouts.empty() && args.byteSize <= 1024u * 1024u && args.byteSize % 8u == 0u &&
                device->getArgumentBuffersTier() == MTL::ArgumentBuffersTier2,
                "Metal Args require tier 2 argument buffers and a valid bounded root layout.");
            for (const auto &f : args.buffers)
            {
                GVM_REQUIRE(f.addressOffset <= args.byteSize && args.byteSize - f.addressOffset >= 8u &&
                    f.lengthOffset <= args.byteSize && args.byteSize - f.lengthOffset >= 8u &&
                    f.addressOffset % 8u == 0u && f.lengthOffset % 8u == 0u && f.addressOffset != f.lengthOffset &&
                    (f.type == BufferBindingType::Uniform || f.type == BufferBindingType::Storage || f.type == BufferBindingType::ReadOnlyStorage),
                    "Metal Args buffer metadata is invalid.");
            }
            for (const auto &f : args.resources)
            {
                const auto &e = f.entry;
                const uint32_t kinds = uint32_t(e.sampler.type != SamplerBindingType::Undefined) +
                    uint32_t(e.texture.sampleType != TextureSampleType::Undefined) +
                    uint32_t(e.storageTexture.access != StorageTextureAccess::Undefined);
                GVM_REQUIRE(f.offset <= args.byteSize && args.byteSize - f.offset >= 8u && f.offset % 8u == 0u &&
                    e.buffer.type == BufferBindingType::Undefined && kinds == 1u && e.maxCount == 1u,
                    "Metal Args texture or sampler metadata is invalid.");
            }
        }
        mDevice = device;
        mDescriptor = descriptor;
    }

    const PipelineLayoutDescriptor &MPipelineLayout::getDescriptor() const { return mDescriptor; }
    MDevice &MPipelineLayout::getDevice() const { return *mDevice; }

    MBindGroup::ResourceUseInfo::ResourceUseInfo(ResourceUseInfo &&other) noexcept
        : resources(eastl::move(other.resources))
        , usage(other.usage)
        , initialized(other.initialized)
    {
        other.resources.clear();
        other.initialized = false;
    }

    MBindGroup::ResourceUseInfo &MBindGroup::ResourceUseInfo::operator=(ResourceUseInfo &&other) noexcept
    {
        if (this != &other)
        {
            releaseResources(resources);
            resources = eastl::move(other.resources);
            usage = other.usage;
            initialized = other.initialized;
            other.resources.clear();
            other.initialized = false;
        }
        return *this;
    }

    MBindGroup::ResourceUseInfo::~ResourceUseInfo()
    {
        releaseResources(resources);
    }

    void MBindGroup::init(MDevice *device, const BindGroupDescriptor &descriptor)
    {
        const auto autoreleasePool = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
        mDevice = device;
        mDescriptor = descriptor;
        mLabelName = descriptor.label;

        GVM_REQUIRE(mDescriptor.layout != nullptr, "MBindGroup::init requires a non-null BindGroupLayout.");
        auto layout = eastl::static_pointer_cast<MBindGroupLayout>(mDescriptor.layout);
        const auto &layoutDesc = layout->getDescriptor();
        GVM_REQUIRE(mDescriptor.entries.size() == layoutDesc.entries.size(),
            "MBindGroup descriptor entry count must match its layout.");
        eastl::sort(mDescriptor.entries.begin(), mDescriptor.entries.end(),
            [](const BindGroupEntry &a, const BindGroupEntry &b) { return a.binding < b.binding; });
        for (size_t i = 1u; i < mDescriptor.entries.size(); ++i)
        {
            GVM_REQUIRE(mDescriptor.entries[i - 1u].binding != mDescriptor.entries[i].binding,
                "MBindGroup descriptor contains duplicate binding numbers.");
        }

        eastl::vector<uint64_t> argumentData;
        mAllResourceUseInfos.resize(layoutDesc.entries.size());
        mNestedArgumentBuffers.resize(layoutDesc.entries.size());
        for (size_t layoutIndex = 0u; layoutIndex < layoutDesc.entries.size(); ++layoutIndex)
        {
            const auto &layoutEntry = layoutDesc.entries[layoutIndex];
            const auto found = eastl::lower_bound(mDescriptor.entries.begin(), mDescriptor.entries.end(), layoutEntry.binding,
                [](const BindGroupEntry &c, uint32_t b) { return c.binding < b; });
            GVM_REQUIRE(found != mDescriptor.entries.end() && found->binding == layoutEntry.binding,
                "MBindGroup descriptor is missing a layout binding.");
            const auto descIndex = static_cast<size_t>(found - mDescriptor.entries.begin());
            GVM_REQUIRE(!mAllResourceUseInfos[descIndex].initialized,
                "MBindGroupLayout contains duplicate binding numbers.");
            const auto &entry = *found;
            const auto kind = Private::getBindGroupEntryKind(entry);
            GVM_REQUIRE(kind != Private::BindGroupEntryKind::Undefined && kind == Private::getBindGroupLayoutEntryKind(layoutEntry),
                "MBindGroup descriptor resource kind does not match its layout.");
            const size_t count = Private::getBindGroupEntryResourceCount(entry, kind);
            GVM_REQUIRE(count != 0u && count <= layoutEntry.maxCount,
                "MBindGroup descriptor resource count is incompatible with layout.maxCount.");
            auto &resourceUse = mAllResourceUseInfos[descIndex];
            resourceUse.initialized = true;
            resourceUse.usage = layout->getResourceUsages()[layoutIndex];

            if (!entry.sampler.empty())
            {
                for (const auto &sampler : entry.sampler)
                {
                    GVM_REQUIRE(!sampler.isNull(), "MBindGroup::init received a null sampler in a bind group entry.");
                    auto *nativeSampler = static_cast<MSampler *>(sampler.get())->getNativeSampler();
                    GVM_REQUIRE(nativeSampler != nullptr, "MBindGroup::init received a destroyed or null Metal sampler.");
                    argumentData.emplace_back(nativeSampler->gpuResourceID()._impl);
                    mRetainedSamplers.emplace_back(NS::RetainPtr(nativeSampler));
                }
                for (size_t pad = entry.sampler.size(); pad < layoutEntry.maxCount; ++pad)
                {
                    argumentData.emplace_back(0ull);
                }
            }
            else if (!entry.textureView.empty())
            {
                const StorageTextureAccess access = layoutEntry.storageTexture.access;
                const bool writesStorage = access == StorageTextureAccess::WriteOnly || access == StorageTextureAccess::ReadWrite;
                constexpr ShaderStageFlags kRenderStages = ShaderStage::Vertex | ShaderStage::Fragment | ShaderStage::Hull | ShaderStage::Domain;
                const bool renderVisible = (layoutEntry.visibility & kRenderStages) != 0u;
                const bool computeVisible = (layoutEntry.visibility & ShaderStage::Compute) != 0u;
                eastl::vector<uint64_t> nestedData;
                eastl::vector<uint64_t> &targetIds = layoutEntry.maxCount > 1u ? nestedData : argumentData;
                for (const auto &viewHandle : entry.textureView)
                {
                    GVM_REQUIRE(!viewHandle.isNull(), "MBindGroup::init received a null texture view in a bind group entry.");
                    auto *view = static_cast<MTextureView *>(viewHandle.get());
                    auto *nativeTex = view->getNativeTextureView();
                    GVM_REQUIRE(nativeTex != nullptr, "MBindGroup::init received a destroyed or null Metal texture view.");
                    targetIds.emplace_back(nativeTex->gpuResourceID()._impl);
                    nativeTex->retain();
                    resourceUse.resources.emplace_back(nativeTex);
                    if (writesStorage)
                    {
                        const auto *parentTex = view->getParentTexture();
                        if (parentTex != nullptr && (parentTex->getUsage() & TextureUsage::TextureBinding) != 0u)
                        {
                            mWritesRenderBindless |= renderVisible;
                            mWritesComputeBindless |= computeVisible;
                        }
                    }
                }
                for (size_t pad = entry.textureView.size(); pad < layoutEntry.maxCount; ++pad)
                {
                    targetIds.emplace_back(0ull);
                }
                if (layoutEntry.maxCount > 1u)
                {
                    auto nested = NS::TransferPtr(mDevice->getNativeDevice()->newBuffer(
                        nestedData.data(), nestedData.size() * sizeof(uint64_t), MTL::ResourceStorageModeShared));
                    GVM_REQUIRE(nested.get() != nullptr, "MBindGroup::init failed to allocate a nested Metal argument buffer.");
                    nested->setLabel(NS::String::string((descriptor.label + "__binding__" + eastl::to_string(layoutEntry.binding)).c_str(), NS::UTF8StringEncoding));
                    argumentData.emplace_back(nested->gpuAddress());
                    mNestedArgumentBuffers[layoutIndex] = eastl::move(nested);
                }
            }
            else if (!entry.buffer.empty())
            {
                for (const auto &buffer : entry.buffer)
                {
                    GVM_REQUIRE(!buffer.buffer.isNull(), "MBindGroup::init received a null buffer in a bind group entry.");
                    auto *bufferImpl = static_cast<MBuffer *>(buffer.buffer.get());
                    Private::validateBindGroupBufferRange(bufferImpl->getStorageSize(), buffer);
                    auto *nativeBuf = bufferImpl->getNativeBuffer();
                    GVM_REQUIRE(nativeBuf != nullptr, "MBindGroup::init received a destroyed or null Metal buffer.");
                    argumentData.emplace_back(nativeBuf->gpuAddress() + buffer.offset);
                    nativeBuf->retain();
                    resourceUse.resources.emplace_back(nativeBuf);
                }
                for (size_t pad = entry.buffer.size(); pad < layoutEntry.maxCount; ++pad)
                {
                    argumentData.emplace_back(0ull);
                }
            }
            else
            {
                GVM_FATAL("Unsupported bind group binding type.");
            }
        }
        if (!argumentData.empty())
        {
            mNativeBuffer = NS::TransferPtr(mDevice->getNativeDevice()->newBuffer(
                argumentData.data(), argumentData.size() * sizeof(uint64_t), MTL::ResourceStorageModeShared));
            GVM_REQUIRE(mNativeBuffer.get() != nullptr, "MBindGroup::init failed to allocate the root Metal argument buffer.");
            mNativeBuffer->setLabel(NS::String::string(descriptor.label.c_str(), NS::UTF8StringEncoding));
        }
    }

    MTL::Buffer *MBindGroup::getNativeBuffer() const { return mNativeBuffer.get(); }
    const BindGroupDescriptor &MBindGroup::getDescriptor() const { return mDescriptor; }
    MDevice &MBindGroup::getDevice() const { return *mDevice; }
    bool MBindGroup::writesRenderBindless() const noexcept { return mWritesRenderBindless; }
    bool MBindGroup::writesComputeBindless() const noexcept { return mWritesComputeBindless; }

    void MBindGroup::trackUsage(MTL::RenderCommandEncoder *encoder, MTL::RenderStages stages)
    {
        if (stages != 0)
        {
            trackUsageImpl(encoder, mAllResourceUseInfos, mNestedArgumentBuffers, stages);
        }
    }

    void MBindGroup::trackUsage(MTL::ComputeCommandEncoder *encoder)
    {
        trackUsageImpl(encoder, mAllResourceUseInfos, mNestedArgumentBuffers);
    }
} // namespace GVM::RHI::Metal
