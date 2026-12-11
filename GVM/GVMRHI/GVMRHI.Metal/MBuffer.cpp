#include "MBuffer.hpp"
#include "MDevice.hpp"
#include <GVMRHI/Private/RHIBufferContracts.hpp>
#include <cstring>

namespace GVM::RHI::Metal
{
    MBuffer &resolveBufferRange(MDevice &device, BufferRange &range, BufferUsageFlags usage, uint32_t alignment)
    {
        auto *source = static_cast<MBuffer *>(range.buffer.get());
        GVM_REQUIRE(source != nullptr && source->getNativeBuffer() != nullptr && &source->getDevice() == &device,
            "Buffer operation requires a live buffer from the same device.");
        Detail::validateEncoderBufferRange(source->getUsage(), source->getStorageSize(), range, usage, alignment);
        return *source;
    }

    namespace
    {
        /** Validates mappability, liveness, and expected mapping state for map/unmap/getMappedRange calls. */
        void validateMapPreconditions(const BufferDescriptor &desc, const MTL::Buffer *native, bool isMapped, bool expectMapped)
        {
            GVM_REQUIRE(Detail::isBufferMappable(desc.usage),
                "Buffer map operation requires MapRead or MapWrite usage.");
            GVM_REQUIRE(native != nullptr,
                "Buffer map operation called after native Metal buffer was destroyed.");
            GVM_REQUIRE(isMapped == expectMapped,
                expectMapped ? "Buffer must be mapped before accessing or unmapping." : "Buffer is already mapped.");
        }

        NS::SharedPtr<MTL::IndirectCommandBuffer> createIndirectRenderCommand(MDevice &device, MTL::IndirectCommandType type, uint32_t count)
        {
            const auto d = NS::TransferPtr(MTL::IndirectCommandBufferDescriptor::alloc()->init());
            d->setCommandTypes(type);
            d->setInheritBuffers(true);
            d->setInheritPipelineState(true);
            d->setMaxFragmentBufferBindCount(MBuffer::MaxIndirectBufferBindingCount);
            d->setMaxMeshBufferBindCount(MBuffer::MaxIndirectBufferBindingCount);
            d->setMaxObjectBufferBindCount(MBuffer::MaxIndirectBufferBindingCount);
            d->setMaxVertexBufferBindCount(MBuffer::MaxIndirectBufferBindingCount);
            auto commands = NS::TransferPtr(device.getNativeDevice()->newIndirectCommandBuffer(d.get(), count, 0));
            GVM_REQUIRE(commands.get() != nullptr, "Metal indirect command buffer allocation failed.");
            return commands;
        }

        NS::SharedPtr<MTL::Buffer> createArgumentBufferForICB(MDevice &device, MTL::IndirectCommandBuffer &icb)
        {
            const uint64_t address = icb.gpuResourceID()._impl;
            auto result = NS::TransferPtr(device.getNativeDevice()->newBuffer(
                sizeof(address) + sizeof(MTL::IndirectCommandBufferExecutionRange), MTL::ResourceStorageModeShared));
            GVM_REQUIRE(result.get() != nullptr, "Metal indirect conversion argument buffer allocation failed.");
            std::memcpy(result->contents(), &address, sizeof(address));
            return result;
        }
    } // namespace

    MBuffer::MBuffer() = default;

    MBuffer::~MBuffer()
    {
        if (mDevice != nullptr)
        {
            mDevice->getResourceSnapshotTracker().remove(mSnapshotSlot);
        }
        if (mNativeBuffer != nullptr)
        {
            mNativeBuffer->release();
            mNativeBuffer = nullptr;
        }
        {
            std::lock_guard lock(mICBMutex);
            mICBs.reset();
        }
        mIsMapped = false;
        mDevice = nullptr;
    }

    void MBuffer::init(MDevice *device, const BufferDescriptor &descriptor)
    {
        const auto autoreleasePool = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
        mDevice = device;
        mLabelName = descriptor.label;
        mDescriptor = descriptor;
        mIsMapped = false;
        if (device != nullptr)
        {
#if TARGET_OS_OSX
            const bool useShared = (descriptor.usage & (BufferUsage::MapRead | BufferUsage::MapWrite)) != 0u;
#else
            const bool useShared = (descriptor.usage & (BufferUsage::MapRead | BufferUsage::MapWrite | BufferUsage::QueryResolve)) != 0u;
#endif
            const MTL::ResourceOptions opts = useShared
                ? MTL::ResourceStorageModeShared
                : MTL::ResourceStorageModePrivate;
            GVM_ASSERT((opts & MTL::ResourceHazardTrackingModeUntracked) == 0,
                "Metal buffers must remain hazard-tracked unless explicit untracked barrier synthesis is implemented.");
            const uint64_t nativeSize = (descriptor.usage & BufferUsage::Storage) != 0u
                ? ((descriptor.size + 3u) & ~uint64_t(3u))
                : descriptor.size;
            mNativeBuffer = device->getNativeDevice()->newBuffer(nativeSize, opts);
        }
        GVM_REQUIRE(mNativeBuffer != nullptr, "MBuffer::init failed to create a native Metal buffer.");
        mNativeBuffer->setLabel(NS::String::string(descriptor.label.c_str(), NS::UTF8StringEncoding));
        if (device != nullptr)
        {
            device->getResourceSnapshotTracker().add(mSnapshotSlot, Private::makeBufferSnapshotEntry(descriptor.label, descriptor.size));
        }
    }

    uint64_t MBuffer::getStorageSize() const { return mDescriptor.size; }
    MTL::Buffer *MBuffer::getNativeBuffer() const { return mNativeBuffer; }
    BufferUsageFlags MBuffer::getUsage() const { return mDescriptor.usage; }
    bool MBuffer::isMapped() const { return mIsMapped; }

    void MBuffer::map()
    {
        validateMapPreconditions(mDescriptor, mNativeBuffer, mIsMapped, false);
        mIsMapped = true;
    }

    void const *MBuffer::getConstMappedRange(uint64_t offset, uint64_t size) const
    {
        validateMapPreconditions(mDescriptor, mNativeBuffer, mIsMapped, true);
        GVM_REQUIRE(Detail::resolveMappedRange(mDescriptor.size, offset, size).valid,
            "MBuffer::getConstMappedRange requested a range outside the buffer storage.");
        return static_cast<const uint8_t *>(mNativeBuffer->contents()) + offset;
    }

    void *MBuffer::getMappedRange(uint64_t offset, uint64_t size) const
    {
        validateMapPreconditions(mDescriptor, mNativeBuffer, mIsMapped, true);
        GVM_REQUIRE(Detail::resolveMappedRange(mDescriptor.size, offset, size).valid,
            "MBuffer::getMappedRange requested a range outside the buffer storage.");
        return static_cast<uint8_t *>(mNativeBuffer->contents()) + offset;
    }

    void MBuffer::unmap()
    {
        validateMapPreconditions(mDescriptor, mNativeBuffer, mIsMapped, true);
        mIsMapped = false;
    }

    NativeIndirectCommandBuffer MBuffer::getOrCreateNativeICB(
        MTL::IndirectCommandType type, const MTL::CommandQueue &commandQueue, uint32_t conversionSlot, uint32_t commandCount)
    {
        GVM_REQUIRE((mDescriptor.usage & BufferUsage::Indirect) != 0u,
            "MBuffer::getOrCreateNativeICB requires BufferUsage::Indirect.");
        return Metal::getOrCreateNativeICB(*mDevice, *getIndirectCommandCache(), commandCount, type, commandQueue, conversionSlot);
    }

    eastl::shared_ptr<NativeIndirectCommandBufferCache> MBuffer::getIndirectCommandCache()
    {
        std::lock_guard lock(mICBMutex);
        if (!mICBs)
        {
            mICBs = eastl::make_shared<NativeIndirectCommandBufferCache>();
        }
        return mICBs;
    }

    NativeIndirectCommandBuffer getOrCreateNativeICB(MDevice &device,
        NativeIndirectCommandBufferCache &cache, uint32_t commandCount,
        MTL::IndirectCommandType type, const MTL::CommandQueue &queue, uint32_t slot)
    {
        GVM_REQUIRE(commandCount != 0u, "Metal indirect conversion storage requires at least one command.");
        const NativeIndirectCommandBufferKey key{&queue, type, slot};
        {
            std::lock_guard lock(cache.mutex);
            if (const auto it = cache.entries.find(key); it != cache.entries.end() && it->second.commandCapacity >= commandCount)
            {
                return it->second;
            }
        }
        NativeIndirectCommandBuffer alloc;
        alloc.commands = createIndirectRenderCommand(device, type, commandCount);
        alloc.argumentBuffer = createArgumentBufferForICB(device, *alloc.commands.get());
        alloc.commandCapacity = commandCount;
        std::lock_guard lock(cache.mutex);
        if (const auto it = cache.entries.find(key); it != cache.entries.end())
        {
            if (it->second.commandCapacity < commandCount)
            {
                it->second = eastl::move(alloc);
            }
            return it->second;
        }
        return cache.entries.emplace(key, eastl::move(alloc)).first->second;
    }

} // namespace GVM::RHI::Metal
