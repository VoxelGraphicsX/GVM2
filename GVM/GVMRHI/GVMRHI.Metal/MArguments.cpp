#include "MArguments.hpp"
#include "MBindGroup.hpp"
#include "MBuffer.hpp"
#include "MDevice.hpp"
#include "MEnumUtils.hpp"
#include "MTexture.hpp"
#include <GVMRHI/Private/ArgumentValidation.hpp>
#include <GVMRHI/Private/GEnumUtils.hpp>
#include <EASTL/algorithm.h>
#include <cstring>

namespace GVM::RHI::Metal
{
    namespace
    {
        MTextureView *resolveLiveMetalTextureView(MDevice &device, const ArgumentResourceLayout &field, const ArgumentResource &entry)
        {
            const auto *vh = eastl::get_if<TextureView>(&entry);
            MTextureView *view = (vh != nullptr && !vh->isNull()) ? static_cast<MTextureView *>(vh->get()) : nullptr;
            MTexture *parent = view != nullptr ? view->getParentTexture() : nullptr;
            const bool viewLive = view != nullptr && view->getNativeTextureView() != nullptr && parent != nullptr && parent->getNativeTexture() != nullptr;
            GVM_REQUIRE(!viewLive || &parent->getDevice() == &device, "Args require a texture view from the same device.");
            Private::validateArgumentTextureView(field.entry, entry, viewLive,
                view ? view->getDimension() : TextureViewDimension::Undefined,
                parent ? parent->getUsage() : TextureUsageFlags(0),
                view ? view->getFormat() : TextureFormat::Undefined);
            return view;
        }
    } // namespace

    void MArguments::init(MDevice &device, const ArgumentsDescriptor &descriptor)
    {
        auto *layout = static_cast<MPipelineLayout *>(descriptor.layout.get());
        GVM_REQUIRE(layout != nullptr && &layout->getDevice() == &device,
            "Metal Args require a pipeline layout from the same device.");
        const auto &abi = layout->getDescriptor().arguments;
        Private::validateArgumentSnapshotShape(abi, descriptor);
        mPool = device.getArgumentPagePool();
        const size_t totalBindings = descriptor.buffers.size() + descriptor.resources.size();
        const uint64_t reserved = sizeof(MArguments) + descriptor.values.size() +
            totalBindings * (sizeof(MArgumentResourceUse) + sizeof(eastl::intrusive_ptr<RefCountedObject>));
        mPool->addSnapshotBytes(reserved);
        mReserved = reserved;
        mLayout = descriptor.layout;
        mBytes.assign(descriptor.values.begin(), descriptor.values.end());
        mResources.reserve(totalBindings);
        mObjects.reserve(totalBindings);
        captureBuffers(device, abi, descriptor.buffers);
        captureResources(device, abi, descriptor.resources);
    }

    void MArguments::captureBuffers(MDevice &device, const ArgumentLayoutDescriptor &abi, eastl::span<const BufferRange> buffers)
    {
        for (size_t i = 0u; i < buffers.size(); ++i)
        {
            const auto &range = buffers[i];
            MBuffer *buffer = range.buffer.isNull() ? nullptr : static_cast<MBuffer *>(range.buffer.get());
            GVM_REQUIRE(buffer != nullptr && buffer->getNativeBuffer() != nullptr && &buffer->getDevice() == &device,
                "Args require a live buffer allocation from the same device.");
            const auto &field = abi.buffers[i];
            const uint64_t length = Private::validateArgumentBufferRange(field, buffer->getUsage(), buffer->getStorageSize(), range);
            auto &native = *buffer->getNativeBuffer();
            const uint64_t address = native.gpuAddress() + range.offset;
            std::memcpy(mBytes.data() + field.addressOffset, &address, sizeof(address));
            std::memcpy(mBytes.data() + field.lengthOffset, &length, sizeof(length));
            if (field.visibility != 0u)
            {
                const MTL::ResourceUsage usage = field.type == BufferBindingType::Storage
                    ? (MTL::ResourceUsageRead | MTL::ResourceUsageWrite)
                    : MTL::ResourceUsageRead;
                recordResourceUse(&native, usage, field.visibility);
                keepObject(range.buffer.get());
            }
        }
    }

    uint64_t MArguments::captureSamplerResource(MDevice &device, const ArgumentResourceLayout &field, const ArgumentResource &entry)
    {
        const auto *sh = eastl::get_if<Sampler>(&entry);
        MSampler *sampler = (sh != nullptr && !sh->isNull()) ? static_cast<MSampler *>(sh->get()) : nullptr;
        const bool live = sampler != nullptr && sampler->getNativeSampler() != nullptr;
        GVM_REQUIRE(!live || &sampler->getDevice() == &device, "Args require a sampler from the same device.");
        Private::validateArgumentSampler(field.entry, entry, live,
            sampler != nullptr && sampler->getDescriptor().compare != CompareFunction::Undefined);
        if (field.entry.visibility != 0u)
        {
            keepObject(sampler);
        }
        return sampler->getResourceId();
    }

    void MArguments::captureResources(MDevice &device, const ArgumentLayoutDescriptor &abi, eastl::span<const ArgumentResource> resources)
    {
        for (size_t i = 0u; i < resources.size(); ++i)
        {
            const auto &field = abi.resources[i];
            uint64_t handle = 0u;
            if (field.entry.sampler.type != SamplerBindingType::Undefined)
            {
                handle = captureSamplerResource(device, field, resources[i]);
            }
            else
            {
                MTextureView *view = resolveLiveMetalTextureView(device, field, resources[i]);
                handle = view->getResourceId();
                if (field.entry.visibility != 0u)
                {
                    const StorageTextureAccess access = field.entry.storageTexture.access;
                    const MTL::ResourceUsage usage = access != StorageTextureAccess::Undefined
                        ? translateStorageTextureAccessToMTL(access) : MTL::ResourceUsageRead;
                    recordResourceUse(view->getNativeTextureView(), usage, field.entry.visibility);
                    keepObject(view);
                    const bool writesStorage = access == StorageTextureAccess::WriteOnly || access == StorageTextureAccess::ReadWrite;
                    const MTexture *parent = view->getParentTexture();
                    if (writesStorage && parent != nullptr && (parent->getUsage() & TextureUsage::TextureBinding) != 0u)
                    {
                        constexpr ShaderStageFlags kRenderStages = ShaderStage::Vertex | ShaderStage::Fragment | ShaderStage::Hull | ShaderStage::Domain;
                        mWritesRenderBindless |= (field.entry.visibility & kRenderStages) != 0u;
                        mWritesComputeBindless |= (field.entry.visibility & ShaderStage::Compute) != 0u;
                    }
                }
            }
            std::memcpy(mBytes.data() + field.offset, &handle, sizeof(handle));
        }
    }

    MArguments::~MArguments()
    {
        mObjects.clear();
        if (mReserved != 0u)
        {
            mPool->removeSnapshotBytes(mReserved);
        }
    }

    const PipelineLayout &MArguments::getLayout() const { return mLayout; }
    eastl::span<const uint8_t> MArguments::getBytes() const { return mBytes; }
    bool MArguments::writesRenderBindless() const noexcept { return mWritesRenderBindless; }
    bool MArguments::writesComputeBindless() const noexcept { return mWritesComputeBindless; }

    void MArguments::recordResourceUse(MTL::Resource *resource, MTL::ResourceUsage usage, ShaderStageFlags visibility)
    {
        if (resource == nullptr)
        {
            return;
        }
        const MTL::RenderStages stages = ((visibility & ShaderStage::Vertex) ? MTL::RenderStageVertex : 0) |
            ((visibility & ShaderStage::Fragment) ? MTL::RenderStageFragment : 0);
        const bool compute = (visibility & ShaderStage::Compute) != 0u;
        for (auto &existing : mResources)
        {
            if (existing.resource == resource)
            {
                existing.usage |= usage;
                existing.stages |= stages;
                existing.compute |= compute;
                return;
            }
        }
        mResources.push_back({resource, usage, stages, compute});
    }

    void MArguments::keepObject(RefCountedObject *object)
    {
        if (object == nullptr)
        {
            return;
        }
        for (const auto &existing : mObjects)
        {
            if (existing.get() == object)
            {
                return;
            }
        }
        mObjects.emplace_back(object);
    }

    void MArguments::trackUsage(MTL::RenderCommandEncoder &encoder) const
    {
        for (const auto &use : mResources)
        {
            if (use.resource != nullptr && use.stages != 0)
            {
                encoder.useResource(use.resource, use.usage, use.stages);
            }
        }
    }

    void MArguments::trackUsage(MTL::ComputeCommandEncoder &encoder) const
    {
        for (const auto &use : mResources)
        {
            if (use.resource != nullptr && use.compute)
            {
                encoder.useResource(use.resource, use.usage);
            }
        }
    }

    MArgumentPagePool::MArgumentPagePool(MDevice &device)
        : mDevice(device)
    {
    }

    MArgumentPagePool::~MArgumentPagePool()
    {
        destroyFreePages();
    }

    bool MArgumentPagePool::waitForSubmittedWork() { waitForInFlightDecrease(); return true; }

    MArgumentPage MArgumentPagePool::createPage(uint64_t size)
    {
        auto buffer = NS::TransferPtr(mDevice.getNativeDevice()->newBuffer(size, MTL::ResourceStorageModeShared));
        GVM_REQUIRE(buffer.get() != nullptr, "Metal argument page allocation failed.");
        return {eastl::move(buffer), size};
    }

    void MArgumentPagePool::destroyPage(MArgumentPage &page)
    {
        page.buffer.reset();
        page.size = 0u;
    }

    MArgumentStorage::MArgumentStorage(eastl::intrusive_ptr<MArgumentPagePool> pool)
        : mPool(eastl::move(pool))
    {
    }

    MArgumentStorage::~MArgumentStorage() { complete(); }

    MArgumentAllocation MArgumentStorage::allocate(MDevice &device, Arguments arguments)
    {
        auto *snapshot = static_cast<MArguments *>(arguments.get());
        GVM_REQUIRE(snapshot != nullptr && &static_cast<MPipelineLayout *>(snapshot->getLayout().get())->getDevice() == &device,
            "Metal encoders require an Args snapshot from the same device.");
        const auto &bytes = snapshot->getBytes();
        if (bytes.empty())
        {
            mArguments.push_back(arguments);
            return {nullptr, 0u, eastl::move(arguments)};
        }
        constexpr uint64_t kAlignMask = Private::kArgumentPageOffsetAlignmentBytes - 1u;
        uint64_t offset = (mCursor + kAlignMask) & ~kAlignMask;
        if (mPages.empty() || offset > mPages.back().size || bytes.size() > mPages.back().size - offset)
        {
            mPages.reserve(mPages.size() + 1u);
            mPages.push_back(mPool->acquire(bytes.size()));
            mReserved += mPages.back().size;
            offset = 0u;
        }
        mArguments.push_back(arguments);
        auto *page = mPages.back().buffer.get();
        std::memcpy(static_cast<uint8_t *>(page->contents()) + offset, bytes.data(), bytes.size());
        mCursor = offset + bytes.size();
        return {page, offset, eastl::move(arguments)};
    }

    void MArgumentStorage::markSubmitted()
    {
        if (!mSubmitted)
        {
            mSubmitted = true;
            mPool->markSubmitted(mReserved);
        }
    }

    void MArgumentStorage::releasePagesNative() noexcept
    {
        if (!mPages.empty())
        {
            mPool->release(mPages, mSubmitted);
            mPages.clear();
        }
        mReserved = 0u;
        mCursor = 0u;
    }

    void MArgumentStorage::complete()
    {
        mArguments.clear();
        releasePagesNative();
    }
} // namespace GVM::RHI::Metal
