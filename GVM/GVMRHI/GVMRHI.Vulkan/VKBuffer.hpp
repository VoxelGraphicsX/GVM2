#pragma once

#include "VKCommon.hpp"
#include <GVMRHI/Private/ResourceSnapshotTracker.hpp>

namespace GVM::RHI::Vulkan
{
    /** Resolves a live buffer interval and checks device, usage, alignment, and bounds without retaining it. */
    VKBuffer &resolveBufferRange(VKDevice &device, BufferRange &range, BufferUsageFlags usage, uint32_t alignment);

    class GVM_RHI_TEST_API VKBuffer final : public BufferImpl
    {
    public:
        VKBuffer() = default;
        ~VKBuffer() override;

        void init(VKDevice &device, const BufferDescriptor &descriptor);
        /** Returns the owning logical device for argument capture. */
        VKDevice &getDevice() const { return *mDevice; }
        /** Returns the device address cached when shader-visible storage was allocated. */
        vk::DeviceAddress getDeviceAddress() const { return mDeviceAddress; }

        uint64_t getStorageSize() const override;
        void map() override;
        void const *getConstMappedRange(uint64_t offset, uint64_t size) const override;
        void *getMappedRange(uint64_t offset, uint64_t size) const override;
        void unmap() override;

        [[nodiscard]]
        vk::Buffer getNativeBuffer() const;

        [[nodiscard]]
        VmaAllocation getNativeAllocation() const;

        [[nodiscard]]
        VkDeviceMemory getNativeDeviceMemory() const;

        [[nodiscard]]
        VkDeviceSize getNativeAllocationOffset() const;

        [[nodiscard]]
        BufferUsageFlags getUsage() const;

        [[nodiscard]]
        vk::BufferUsageFlags getNativeUsageFlags() const;

        [[nodiscard]]
        bool supportsUniformBinding() const;

        [[nodiscard]]
        bool supportsStorageBinding() const;

        [[nodiscard]]
        bool isMapped() const;

        [[nodiscard]]
        bool isDestroyed() const;

        [[nodiscard]]
        bool isHostVisible() const;

        [[nodiscard]]
        bool isHostCoherent() const;

        [[nodiscard]]
        bool supportsCpuRead() const;

        [[nodiscard]]
        bool supportsCpuWrite() const;

        [[nodiscard]]
        void *getPersistentMappedData() const;

        void recordHostWrite();
        void flushAllocation(uint64_t offset, uint64_t size) const;
        void invalidateAllocation(uint64_t offset, uint64_t size) const;

    private:
        VKDevice *mDevice = nullptr;
        uint32_t mSnapshotSlot = Private::ResourceSnapshotTracker::InvalidSlot;
        BufferDescriptor mDescriptor = {};
        vk::Buffer mBuffer;
        vk::DeviceAddress mDeviceAddress = 0;
        vk::BufferUsageFlags mNativeUsageFlags = {};
        VmaAllocation mAllocation = nullptr;
        VmaAllocationInfo mAllocationInfo = {};
        void *mPersistentMappedData = nullptr;
        VkMemoryPropertyFlags mMemoryProperties = 0;
        bool mIsMapped = false;
        bool mDestroyed = false;
    };
} // namespace GVM::RHI::Vulkan
