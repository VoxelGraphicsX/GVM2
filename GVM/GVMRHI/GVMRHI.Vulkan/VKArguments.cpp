#include "VKArguments.hpp"
#include "VKBindingUtils.hpp"
#include "VKBuffer.hpp"
#include "VKDevice.hpp"
#include "VKEnumUtils.hpp"
#include "VKBindGroup.hpp"
#include "VKQueue.hpp"
#include "VKTexture.hpp"
#include <GVMRHI/Private/ArgumentValidation.hpp>
#include <GVMRHI/Private/GEnumUtils.hpp>
#include <EASTL/algorithm.h>
#include <EASTL/make_intrusive.h>
#include <cstring>

namespace GVM::RHI::Vulkan
{
    namespace
    {
        /** Resolves and validates a live Vulkan buffer belonging to device for BDA argument encoding. */
        VKBuffer *resolveLiveVulkanBuffer(VKDevice &device, const BufferRange &range)
        {
            VKBuffer *buffer = static_cast<VKBuffer *>(range.buffer.get());
            GVM_REQUIRE(buffer != nullptr && !buffer->isDestroyed() && &buffer->getDevice() == &device,
                "Args require a live buffer allocation from the same device.");
            GVM_REQUIRE(buffer->getDeviceAddress() != 0u,
                "Args buffer usage does not match the declared resource type.");
            return buffer;
        }

        /** Resolves and validates a live Vulkan texture view belonging to device against field's binding contract. */
        VKTextureView *resolveLiveVulkanTextureView(
            VKDevice &device, const ArgumentResourceLayout &field, const ArgumentResource &entry)
        {
            const auto *viewHandle = eastl::get_if<TextureView>(&entry);
            VKTextureView *view = (viewHandle != nullptr && !viewHandle->isNull()) ? static_cast<VKTextureView *>(viewHandle->get()) : nullptr;
            GVM_REQUIRE(view == nullptr || view->isDestroyed() || &view->getDevice() == &device,
                "Args require a texture view from the same device.");
            VKTexture *parent = view != nullptr ? view->getTexture() : nullptr;
            const bool viewLive = view != nullptr && view->getNativeImageView() && !view->isDestroyed() && parent != nullptr && !parent->isDestroyed();
            Private::validateArgumentTextureView(
                field.entry, entry, viewLive,
                view != nullptr ? view->getDescriptor().dimension : TextureViewDimension::Undefined,
                parent != nullptr ? parent->getUsage() : TextureUsageFlags(0),
                view != nullptr ? view->getFormat() : TextureFormat::Undefined);
            return view;
        }

        /** Translates a storage-texture access mode into Vulkan synchronization2 access flags. */
        vk::AccessFlags2 translateTextureAccessFlags(StorageTextureAccess access)
        {
            if (access == StorageTextureAccess::WriteOnly)
            {
                return vk::AccessFlagBits2::eShaderWrite;
            }
            if (access == StorageTextureAccess::ReadWrite)
            {
                return vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite;
            }
            return vk::AccessFlagBits2::eShaderRead;
        }
    } // namespace

    void VKArguments::init(VKDevice &device, const ArgumentsDescriptor &descriptor)
    {
        auto *layout = static_cast<VKPipelineLayout *>(descriptor.layout.get());
        GVM_REQUIRE(layout != nullptr && &layout->getDevice() == &device,
            "Vulkan Args require a pipeline layout from the same device.");
        const auto &abi = layout->getDescriptor().arguments;
        Private::validateArgumentSnapshotShape(abi, descriptor);
        mDevice = &device;
        mPool = device.getArgumentResources().getPagePool();
        const size_t totalBindings = descriptor.buffers.size() + descriptor.resources.size();
        const uint64_t reserved = sizeof(VKArguments) + descriptor.values.size() +
            descriptor.buffers.size() * sizeof(VKTaskDependencyResolver::BufferRangeSyncRequest) +
            descriptor.resources.size() * sizeof(VKTaskDependencyResolver::TextureSubresourceSyncRequest) +
            totalBindings * sizeof(eastl::intrusive_ptr<RefCountedObject>);
        mPool->addSnapshotBytes(reserved);
        mReserved = reserved;
        mLayout = descriptor.layout;
        mBytes.assign(descriptor.values.begin(), descriptor.values.end());
        mBufferUses.reserve(descriptor.buffers.size());
        mTextureUses.reserve(descriptor.resources.size());
        mObjects.reserve(totalBindings);
        captureBuffers(device, abi, descriptor.buffers);
        if (!descriptor.resources.empty())
        {
            captureResources(device, *layout->getArgumentTable(), abi, descriptor.resources);
        }
    }

    void VKArguments::captureBuffers(VKDevice &device, const ArgumentLayoutDescriptor &abi, eastl::span<const BufferRange> buffers)
    {
        for (size_t index = 0; index < buffers.size(); ++index)
        {
            const auto &range = buffers[index];
            VKBuffer *buffer = resolveLiveVulkanBuffer(device, range);
            const auto &field = abi.buffers[index];
            const auto length = Private::validateArgumentBufferRange(field, buffer->getUsage(), buffer->getStorageSize(), range);
            const uint64_t address = buffer->getDeviceAddress() + range.offset;
            std::memcpy(mBytes.data() + field.addressOffset, &address, sizeof(address));
            std::memcpy(mBytes.data() + field.lengthOffset, &length, sizeof(length));
            if (field.visibility != 0)
            {
                const vk::AccessFlags2 access = field.type == BufferBindingType::Storage
                    ? (vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite)
                    : vk::AccessFlagBits2::eShaderRead;
                captureBufferUse({buffer, range.offset, length, translateShaderStagesToPipelineStages(field.visibility), access}, range.buffer.get());
            }
        }
    }

    uint64_t VKArguments::captureSamplerResource(
        VKDevice &device, VKArgumentTable &table, const ArgumentResourceLayout &field, const ArgumentResource &entry)
    {
        const auto *samplerHandle = eastl::get_if<Sampler>(&entry);
        VKSampler *sampler = (samplerHandle != nullptr && !samplerHandle->isNull()) ? static_cast<VKSampler *>(samplerHandle->get()) : nullptr;
        GVM_REQUIRE(sampler == nullptr || sampler->isDestroyed() || &sampler->getDevice() == &device,
            "Args require a sampler from the same device.");
        Private::validateArgumentSampler(
            field.entry, entry,
            sampler != nullptr && sampler->getNativeSampler() && !sampler->isDestroyed(),
            sampler != nullptr && sampler->getDescriptor().compare != CompareFunction::Undefined);
        const uint64_t handle = sampler->getArgumentSlots().get(table, field.entry.binding, {sampler->getNativeSampler(), {}, vk::ImageLayout::eUndefined});
        if (field.entry.visibility != 0)
        {
            keepObject(sampler);
        }
        return handle;
    }

    uint64_t VKArguments::captureTextureResource(
        VKDevice &device, VKArgumentTable &table, const ArgumentResourceLayout &field, const ArgumentResource &entry)
    {
        VKTextureView *view = resolveLiveVulkanTextureView(device, field, entry);
        const StorageTextureAccess access = field.entry.storageTexture.access;
        const vk::ImageLayout imageLayout = access != StorageTextureAccess::Undefined
            ? vk::ImageLayout::eGeneral
            : vk::ImageLayout::eShaderReadOnlyOptimal;
        const uint64_t handle = view->getArgumentSlots().get(table, field.entry.binding, {{}, view->getNativeImageView(), imageLayout});
        if (field.entry.visibility != 0)
        {
            recordTextureUse(view, access, imageLayout, field.entry.visibility);
        }
        return handle;
    }

    void VKArguments::recordTextureUse(
        VKTextureView *view, StorageTextureAccess access, vk::ImageLayout imageLayout, ShaderStageFlags visibility)
    {
        const VKTaskDependencyResolver::TextureSubresourceSyncRequest incoming = {
            view, imageLayout, translateShaderStagesToPipelineStages(visibility), translateTextureAccessFlags(access)};
        for (size_t index = 0u; index < mTextureUses.size(); ++index)
        {
            if (mTextureUses[index].view == view && mTextureUses[index].layout == imageLayout)
            {
                mergeTextureSyncRequest(mTextureUses[index], incoming);
                return;
            }
        }
        mTextureUses.push_back(incoming);
        keepObject(view);
    }

    void VKArguments::captureResources(
        VKDevice &device, VKArgumentTable &table, const ArgumentLayoutDescriptor &abi, eastl::span<const ArgumentResource> resources)
    {
        for (size_t index = 0; index < resources.size(); ++index)
        {
            const auto &field = abi.resources[index];
            const uint64_t handle = field.entry.sampler.type != SamplerBindingType::Undefined
                ? captureSamplerResource(device, table, field, resources[index])
                : captureTextureResource(device, table, field, resources[index]);
            std::memcpy(mBytes.data() + field.offset, &handle, sizeof(handle));
        }
    }

    void VKArguments::captureBufferUse(VKTaskDependencyResolver::BufferRangeSyncRequest use, BufferImpl *bufferHandle)
    {
        const auto position = eastl::find_if(mBufferUses.begin(), mBufferUses.end(), [buffer = use.buffer](const auto &existing)
        {
            return existing.buffer == buffer;
        });
        const bool firstUse = position == mBufferUses.end();
        mBufferUses.insert(position, use);
        if (firstUse)
        {
            keepObject(bufferHandle);
        }
    }

    void VKArguments::keepObject(RefCountedObject *object)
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

    VKArguments::~VKArguments()
    {
        mObjects.clear();
        if (mReserved != 0)
        {
            mPool->removeSnapshotBytes(mReserved);
        }
    }

    VKDevice &VKArguments::getDevice() const { return *mDevice; }
    const PipelineLayout &VKArguments::getLayout() const { return mLayout; }
    eastl::span<const uint8_t> VKArguments::getBytes() const { return mBytes; }
    eastl::span<const VKTaskDependencyResolver::TextureSubresourceSyncRequest> VKArguments::getTextureUses() const { return mTextureUses; }
    eastl::span<const VKTaskDependencyResolver::BufferRangeSyncRequest> VKArguments::getBufferUses() const { return mBufferUses; }

    vk::DescriptorSet VKArguments::getResourceTable() const
    {
        const auto *table = static_cast<const VKPipelineLayout *>(mLayout.get())->getArgumentTable();
        return table != nullptr ? table->getSet() : vk::DescriptorSet{};
    }

    VKArgumentPagePool::VKArgumentPagePool(VKDevice &device) : mDevice(device) {}

    VKArgumentPagePool::~VKArgumentPagePool()
    {
        destroyFreePages();
    }

    VKArgumentPage VKArgumentPagePool::createPage(uint64_t size)
    {
        VKArgumentPage page;
        page.size = size;
        VkBufferCreateInfo bufferInfo{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bufferInfo.size = page.size;
        bufferInfo.usage = VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
        const auto families = mDevice.queueFamilyIndices();
        if (families.size() > 1)
        {
            bufferInfo.sharingMode = VK_SHARING_MODE_CONCURRENT;
            bufferInfo.queueFamilyIndexCount = static_cast<uint32_t>(families.size());
            bufferInfo.pQueueFamilyIndices = families.data();
        }
        VmaAllocationCreateInfo allocationInfo = {};
        allocationInfo.usage = VMA_MEMORY_USAGE_AUTO;
        allocationInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VmaAllocationInfo allocation = {};
        GVM_REQUIRE(vmaCreateBuffer(mDevice.getAllocator(), &bufferInfo, &allocationInfo, &page.buffer, &page.allocation, &allocation) == VK_SUCCESS,
            "Vulkan argument page allocation failed.");
        page.data = allocation.pMappedData;
        page.address = mDevice.getNativeDevice().getBufferAddress(vk::BufferDeviceAddressInfo{vk::Buffer(page.buffer)});
        VkMemoryPropertyFlags properties = 0;
        vmaGetAllocationMemoryProperties(mDevice.getAllocator(), page.allocation, &properties);
        page.coherent = (properties & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
        return page;
    }

    void VKArgumentPagePool::destroyPage(VKArgumentPage &page)
    {
        if (page.buffer != VK_NULL_HANDLE)
        {
            vmaDestroyBuffer(mDevice.getAllocator(), page.buffer, page.allocation);
            page = {};
        }
    }

    bool VKArgumentPagePool::waitForSubmittedWork()
    {
        for (uint32_t index = 0; index < mDevice.queueCount(); ++index)
        {
            if (mDevice.queue(index).waitForOldestPendingSubmission())
            {
                return true;
            }
        }
        return false;
    }

    VKArgumentStorage::VKArgumentStorage(VKDevice &device)
        : mDevice(device), mPool(device.getArgumentResources().getPagePool()) {}

    VKArgumentStorage::~VKArgumentStorage() { complete(); }

    VKArgumentAllocation VKArgumentStorage::allocate(Arguments arguments)
    {
        const auto &bytes = static_cast<VKArguments *>(arguments.get())->getBytes();
        if (bytes.empty())
        {
            auto *snapshot = static_cast<VKArguments *>(arguments.get());
            mArguments.push_back(eastl::move(arguments));
            return {0, snapshot};
        }
        constexpr uint64_t kAlignMask = Private::kArgumentPageOffsetAlignmentBytes - 1u;
        uint64_t offset = (mCursor + kAlignMask) & ~kAlignMask;
        if (mPages.empty() || offset > mPages.back().size || bytes.size() > mPages.back().size - offset)
        {
            mPages.reserve(mPages.size() + 1u);
            const VKArgumentPage page = mPool->acquire(bytes.size());
            mPages.push_back(page);
            mReserved += page.size;
            offset = 0;
        }
        const auto &page = mPages.back();
        std::memcpy(static_cast<uint8_t *>(page.data) + offset, bytes.data(), bytes.size());
        GVM_REQUIRE(page.coherent || vmaFlushAllocation(mDevice.getAllocator(), page.allocation, offset, bytes.size()) == VK_SUCCESS,
            "Vulkan argument page flush failed.");
        mArguments.push_back(eastl::move(arguments));
        mCursor = offset + bytes.size();
        return {page.address + offset, static_cast<VKArguments *>(mArguments.back().get())};
    }

    void VKArgumentStorage::markSubmitted()
    {
        if (!mSubmitted)
        {
            mSubmitted = true;
            mPool->markSubmitted(mReserved);
        }
    }

    void VKArgumentStorage::releasePagesNative() noexcept
    {
        if (!mPages.empty() && mPool != nullptr)
        {
            mPool->release(mPages, mSubmitted);
            mPages.clear();
        }
        mReserved = 0;
        mCursor = 0;
    }

    void VKArgumentStorage::complete()
    {
        mArguments.clear();
        releasePagesNative();
    }

    VKArgumentResources::VKArgumentResources(VKDevice &device) : mDevice(device) {}
    void VKArgumentResources::createPagePool() { mPagePool = eastl::make_intrusive<VKArgumentPagePool>(mDevice); }
    const eastl::intrusive_ptr<VKArgumentPagePool> &VKArgumentResources::getPagePool() const { return mPagePool; }
    const VKArgumentTableCapacities &VKArgumentResources::getTableCapacities() const { return mTableCapacities; }
    void VKArgumentResources::setBudget(uint64_t bytes) { mPagePool->setLimit(bytes); }
    ArgumentMemoryStatistics VKArgumentResources::statistics() const { return mPagePool->statistics(); }

    VKArgumentTable &VKArgumentResources::getOrCreateTable()
    {
        mDevice.ensureAlive("VKDevice::getOrCreateArgumentTable");
        ScopedLock lock(mTableMutex);
        if (mTable == nullptr)
        {
            mTable = eastl::intrusive_ptr<VKArgumentTable>(new VKArgumentTable());
            mTable->init(mDevice);
        }
        return *mTable;
    }

    void VKArgumentResources::setTableCapacitiesForTesting(uint32_t sampledImages, uint32_t storageImages, uint32_t samplers)
    {
        mDevice.ensureAlive("VKDevice::setArgumentTableCapacitiesForTesting");
        ScopedLock lock(mTableMutex);
        GVM_REQUIRE(mTable == nullptr,
            "VKDevice::setArgumentTableCapacitiesForTesting must run before the shared Args descriptor table exists.");
        mTableCapacities = {sampledImages, storageImages, samplers, true};
    }

    void VKArgumentResources::destroyFreePages()
    {
        if (mPagePool != nullptr)
        {
            mPagePool->destroyFreePages();
            mPagePool = nullptr;
        }
    }

    void VKArgumentResources::destroyTable()
    {
        ScopedLock lock(mTableMutex);
        if (mTable != nullptr)
        {
            mTable->destroyNative();
            mTable = nullptr;
        }
    }
} // namespace GVM::RHI::Vulkan
