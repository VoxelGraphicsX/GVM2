#include "VKBuffer.hpp"

#include "VKDevice.hpp"
#include "VKEnumUtils.hpp"
#include "VKQueue.hpp"

#include <GVMRHI/Private/RHIBufferContracts.hpp>

namespace GVM::RHI::Vulkan
{
    VKBuffer &resolveBufferRange(VKDevice &device, BufferRange &range, BufferUsageFlags usage, uint32_t alignment)
    {
        auto *source = static_cast<VKBuffer *>(range.buffer.get());
        GVM_REQUIRE(source != nullptr && !source->isDestroyed() && &source->getDevice() == &device,
            "Buffer operation requires a live buffer from the same device.");
        Detail::validateEncoderBufferRange(source->getUsage(), source->getStorageSize(), range, usage, alignment);
        return *source;
    }

    VKBuffer::~VKBuffer()
    {
        if (mDestroyed)
        {
            return;
        }
        mIsMapped = false;
        if (mDevice != nullptr)
        {
            mDevice->getResourceSnapshotTracker().remove(mSnapshotSlot);
            ScopedLock submitLock(mDevice->submissionMutex());
            mDevice->getResourceStateDB().discardBufferState(*this);
        }
        if (mBuffer && mAllocation != nullptr && mDevice != nullptr && mDevice->getAllocator() != nullptr)
        {
            vmaDestroyBuffer(mDevice->getAllocator(), static_cast<VkBuffer>(mBuffer), mAllocation);
        }
        mBuffer = nullptr;
        mDeviceAddress = 0;
        mAllocation = nullptr;
        mAllocationInfo = {};
        mPersistentMappedData = nullptr;
        mMemoryProperties = 0;
        mDevice = nullptr;
        mDestroyed = true;
    }

    void VKBuffer::init(VKDevice &device, const BufferDescriptor &descriptor)
    {
        GVM_REQUIRE(descriptor.size > 0u, "VKBuffer::init requires descriptor.size > 0.");
        mDevice = &device;
        mDescriptor = descriptor;
        mLabelName = descriptor.label;

        vk::BufferUsageFlags usageFlags = translateBufferUsage(descriptor.usage);
        if (descriptor.usage & (BufferUsage::Storage | BufferUsage::Uniform))
        {
            usageFlags |= vk::BufferUsageFlagBits::eShaderDeviceAddress;
        }
        mNativeUsageFlags = usageFlags;

        VkBufferCreateInfo bufferCreateInfo = {};
        bufferCreateInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        // Pad storage buffers to 4-byte multiples so 32-bit tail atomics stay valid under robustBufferAccess2.
        bufferCreateInfo.size = (descriptor.usage & BufferUsage::Storage) != 0u
            ? ((descriptor.size + 3u) & ~uint64_t(3u))
            : descriptor.size;
        bufferCreateInfo.usage = static_cast<VkBufferUsageFlags>(usageFlags);
        bufferCreateInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

        VmaAllocationCreateInfo allocationCreateInfo = {};
        allocationCreateInfo.usage = VMA_MEMORY_USAGE_AUTO;
        if ((descriptor.usage & BufferUsage::MapRead) != 0u)
        {
            allocationCreateInfo.flags |= VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        }
        else if ((descriptor.usage & BufferUsage::MapWrite) != 0u)
        {
            allocationCreateInfo.flags |= VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        }

        VkBuffer nativeBuffer = VK_NULL_HANDLE;
        GVM_REQUIRE(vmaCreateBuffer(device.getAllocator(), &bufferCreateInfo, &allocationCreateInfo, &nativeBuffer, &mAllocation, &mAllocationInfo) == VK_SUCCESS,
            "VKBuffer::init failed to allocate buffer memory.");
        mBuffer = nativeBuffer;
        mDevice->setDebugObjectName(vk::ObjectType::eBuffer, reinterpret_cast<uint64_t>(nativeBuffer), mLabelName.c_str());
        mDeviceAddress = (usageFlags & vk::BufferUsageFlagBits::eShaderDeviceAddress)
            ? device.getNativeDevice().getBufferAddress(vk::BufferDeviceAddressInfo{mBuffer}) : 0u;
        mPersistentMappedData = mAllocationInfo.pMappedData;
        vmaGetAllocationMemoryProperties(device.getAllocator(), mAllocation, &mMemoryProperties);
        mDestroyed = false;
        device.getResourceSnapshotTracker().add(mSnapshotSlot, Private::makeBufferSnapshotEntry(descriptor.label, descriptor.size));
    }

    vk::Buffer VKBuffer::getNativeBuffer() const { return mBuffer; }
    VmaAllocation VKBuffer::getNativeAllocation() const { return mAllocation; }
    VkDeviceMemory VKBuffer::getNativeDeviceMemory() const { return mAllocationInfo.deviceMemory; }
    VkDeviceSize VKBuffer::getNativeAllocationOffset() const { return mAllocationInfo.offset; }
    BufferUsageFlags VKBuffer::getUsage() const { return mDescriptor.usage; }
    vk::BufferUsageFlags VKBuffer::getNativeUsageFlags() const { return mNativeUsageFlags; }
    bool VKBuffer::supportsUniformBinding() const { return (mNativeUsageFlags & vk::BufferUsageFlagBits::eUniformBuffer) != vk::BufferUsageFlags{}; }
    bool VKBuffer::supportsStorageBinding() const { return (mNativeUsageFlags & vk::BufferUsageFlagBits::eStorageBuffer) != vk::BufferUsageFlags{}; }
    bool VKBuffer::isMapped() const { return mIsMapped; }
    bool VKBuffer::isDestroyed() const { return mDestroyed; }
    bool VKBuffer::isHostVisible() const { return (mMemoryProperties & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0; }
    bool VKBuffer::isHostCoherent() const { return (mMemoryProperties & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0; }
    bool VKBuffer::supportsCpuRead() const { return (mDescriptor.usage & BufferUsage::MapRead) != 0u; }
    bool VKBuffer::supportsCpuWrite() const { return (mDescriptor.usage & BufferUsage::MapWrite) != 0u; }
    void *VKBuffer::getPersistentMappedData() const { return mPersistentMappedData; }
    uint64_t VKBuffer::getStorageSize() const { return mDescriptor.size; }

    void VKBuffer::map()
    {
        GVM_REQUIRE(Detail::isBufferMappable(mDescriptor.usage), "VKBuffer::map was called on a non-mappable buffer.");
        GVM_REQUIRE(!mDestroyed, "VKBuffer::map was called after the native Vulkan buffer had been destroyed.");
        GVM_REQUIRE(!mIsMapped, "VKBuffer::map was called while the buffer was already mapped.");
        GVM_REQUIRE(isHostVisible() && mPersistentMappedData != nullptr,
            "VKBuffer::map could not expose host-visible memory for this buffer.");
        if (supportsCpuRead())
        {
            invalidateAllocation(0, WholeMapSize);
        }
        mIsMapped = true;
    }

    void const *VKBuffer::getConstMappedRange(uint64_t offset, uint64_t size) const
    {
        return getMappedRange(offset, size);
    }

    void *VKBuffer::getMappedRange(uint64_t offset, uint64_t size) const
    {
        GVM_REQUIRE(mIsMapped && mPersistentMappedData != nullptr, "VKBuffer::getMappedRange requires the buffer to be mapped.");
        GVM_REQUIRE(Detail::resolveMappedRange(mDescriptor.size, offset, size).valid,
            "VKBuffer::getMappedRange received an invalid mapped range.");
        return static_cast<uint8_t *>(mPersistentMappedData) + offset;
    }

    void VKBuffer::unmap()
    {
        if (!mIsMapped)
        {
            return;
        }
        if (supportsCpuWrite())
        {
            flushAllocation(0, WholeMapSize);
            recordHostWrite();
        }
        mIsMapped = false;
    }

    void VKBuffer::recordHostWrite()
    {
        GVM_REQUIRE(mDevice != nullptr && mDevice->getMainQueueImpl() != nullptr,
            "VKBuffer::recordHostWrite requires a live owning Vulkan device and queue.");
        mDevice->getMainQueueImpl()->recordHostWrite(*this);
    }

    void VKBuffer::flushAllocation(uint64_t offset, uint64_t size) const
    {
        if (mAllocation == nullptr || isHostCoherent())
        {
            return;
        }
        const VkDeviceSize flushSize = size == WholeMapSize ? VK_WHOLE_SIZE : size;
        GVM_REQUIRE(vmaFlushAllocation(mDevice->getAllocator(), mAllocation, offset, flushSize) == VK_SUCCESS,
            "VKBuffer::flushAllocation failed.");
    }

    void VKBuffer::invalidateAllocation(uint64_t offset, uint64_t size) const
    {
        if (mAllocation == nullptr || isHostCoherent())
        {
            return;
        }
        const VkDeviceSize invalidateSize = size == WholeMapSize ? VK_WHOLE_SIZE : size;
        GVM_REQUIRE(vmaInvalidateAllocation(mDevice->getAllocator(), mAllocation, offset, invalidateSize) == VK_SUCCESS,
            "VKBuffer::invalidateAllocation failed.");
    }

} // namespace GVM::RHI::Vulkan
