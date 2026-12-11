#include "VKBindGroup.hpp"

#include "VKArguments.hpp"
#include "VKBindingUtils.hpp"
#include "VKBuffer.hpp"
#include "VKDescriptorManager.hpp"
#include "VKDevice.hpp"
#include "VKDiagnostics.hpp"
#include "VKEnumUtils.hpp"
#include "VKTexture.hpp"

#include <GVMRHI/Private/ArgumentValidation.hpp>
#include <GVMRHI/Private/TextureViewResolution.hpp>

#include <EASTL/algorithm.h>
#include <EASTL/string.h>
#include <EASTL/unordered_map.h>

#include <cstdint>

namespace GVM::RHI::Vulkan
{
    namespace
    {
        constexpr eastl::string_view BindGroupLogCategory = "gvmrhi.vulkan.bind_group";

        /** Returns true when a bind-group layout entry declares a storage texture binding. */
        bool isStorageTextureBinding(const BindGroupLayoutEntry &entry)
        {
            return entry.storageTexture.access != StorageTextureAccess::Undefined;
        }

        /** Rejects bind groups that bind the same texture as both sampled and storage resources. */
        void validateTextureRoleConflicts(const eastl::vector<VKBindGroup::ResolvedBinding> &bindings)
        {
            for (const VKBindGroup::ResolvedBinding &sampled : bindings)
            {
                if (isStorageTextureBinding(sampled.layoutEntry) || sampled.descriptorEntry.textureView.empty())
                {
                    continue;
                }
                for (const TextureView &sampledViewHandle : sampled.descriptorEntry.textureView)
                {
                    auto *sampledView = static_cast<VKTextureView *>(sampledViewHandle.get());
                    const VKTexture *sampledTexture = sampledView != nullptr ? sampledView->getTexture() : nullptr;
                    if (sampledTexture == nullptr)
                    {
                        continue;
                    }
                    for (const VKBindGroup::ResolvedBinding &storage : bindings)
                    {
                        if (!isStorageTextureBinding(storage.layoutEntry) || storage.descriptorEntry.textureView.empty())
                        {
                            continue;
                        }
                        for (const TextureView &storageViewHandle : storage.descriptorEntry.textureView)
                        {
                            auto *storageView = static_cast<VKTextureView *>(storageViewHandle.get());
                            GVM_REQUIRE(sampledTexture != (storageView != nullptr ? storageView->getTexture() : nullptr),
                                "VKBindGroup cannot bind the same texture as both sampled and storage in one descriptor set.");
                        }
                    }
                }
            }
        }
    } // namespace

    void VKBindGroupLayout::init(VKDevice &device, const BindGroupLayoutDescriptor &descriptor)
    {
        mDevice = &device;
        mDescriptor = descriptor;
        eastl::sort(mDescriptor.entries.begin(), mDescriptor.entries.end(), [](const BindGroupLayoutEntry &lhs, const BindGroupLayoutEntry &rhs)
        {
            return lhs.binding < rhs.binding;
        });
        for (size_t index = 1u; index < mDescriptor.entries.size(); ++index)
        {
            GVM_REQUIRE(mDescriptor.entries[index - 1u].binding != mDescriptor.entries[index].binding,
                "VKBindGroupLayout::init encountered duplicate binding numbers.");
        }
        mLabelName = descriptor.label;
        mBindings.clear();
        mPoolSizesPerSet.clear();
        mBindings.reserve(mDescriptor.entries.size());

        eastl::unordered_map<vk::DescriptorType, uint32_t> descriptorCounts;
        descriptorCounts.reserve(mDescriptor.entries.size());
        eastl::vector<vk::DescriptorBindingFlags> bindingFlags;
        bindingFlags.reserve(mDescriptor.entries.size());
        mPoolFlags = {};

        for (const BindGroupLayoutEntry &entry : mDescriptor.entries)
        {
            GVM_REQUIRE(Private::getBindGroupLayoutEntryKind(entry) != Private::BindGroupEntryKind::Undefined,
                "VKBindGroupLayout::init encountered an undefined binding kind.");
            const vk::DescriptorSetLayoutBinding binding{
                entry.binding, translateDescriptorType(entry), entry.maxCount, translateShaderStages(entry.visibility)};
            GVM_REQUIRE(binding.stageFlags != vk::ShaderStageFlags{},
                "VKBindGroupLayout::init requires non-empty shader visibility.");
            mBindings.push_back(binding);

            vk::DescriptorBindingFlags flags = {};
            if (binding.descriptorType == vk::DescriptorType::eSampledImage || binding.descriptorType == vk::DescriptorType::eStorageBuffer)
            {
                flags |= vk::DescriptorBindingFlagBits::eUpdateAfterBind;
                mPoolFlags |= vk::DescriptorPoolCreateFlagBits::eUpdateAfterBind;
            }
            if (binding.descriptorCount > 1u)
            {
                flags |= vk::DescriptorBindingFlagBits::ePartiallyBound;
            }
            bindingFlags.push_back(flags);
            descriptorCounts[binding.descriptorType] += binding.descriptorCount;
        }

        for (const auto &[type, descriptorCount] : descriptorCounts)
        {
            mPoolSizesPerSet.push_back(vk::DescriptorPoolSize{type, descriptorCount});
        }
        eastl::sort(mPoolSizesPerSet.begin(), mPoolSizesPerSet.end(), [](const vk::DescriptorPoolSize &lhs, const vk::DescriptorPoolSize &rhs)
        {
            return static_cast<uint32_t>(lhs.type) < static_cast<uint32_t>(rhs.type);
        });

        vk::DescriptorSetLayoutBindingFlagsCreateInfo flagsInfo = {};
        flagsInfo.bindingCount = static_cast<uint32_t>(bindingFlags.size());
        flagsInfo.pBindingFlags = bindingFlags.data();
        vk::DescriptorSetLayoutCreateInfo createInfo = {};
        createInfo.pNext = &flagsInfo;
        if (mPoolFlags != vk::DescriptorPoolCreateFlags{})
        {
            createInfo.flags = vk::DescriptorSetLayoutCreateFlagBits::eUpdateAfterBindPool;
        }
        createInfo.bindingCount = static_cast<uint32_t>(mBindings.size());
        createInfo.pBindings = mBindings.data();

        mLayout = vkUnwrap(device.getNativeDevice().createDescriptorSetLayoutUnique(createInfo), "vkCreateDescriptorSetLayout");
        mDevice->setDebugObjectName(vk::ObjectType::eDescriptorSetLayout, reinterpret_cast<uint64_t>(static_cast<VkDescriptorSetLayout>(mLayout.get())), mLabelName.c_str());
    }

    vk::DescriptorSetLayout VKBindGroupLayout::getNativeDescriptorSetLayout() const { return mLayout.get(); }
    const BindGroupLayoutDescriptor &VKBindGroupLayout::getDescriptor() const { return mDescriptor; }
    const eastl::vector<vk::DescriptorSetLayoutBinding> &VKBindGroupLayout::getNativeBindings() const { return mBindings; }
    const eastl::vector<vk::DescriptorPoolSize> &VKBindGroupLayout::getPoolSizesPerSet() const { return mPoolSizesPerSet; }
    vk::DescriptorPoolCreateFlags VKBindGroupLayout::getDescriptorPoolFlags() const { return mPoolFlags; }

    void VKPipelineLayout::init(VKDevice &device, const PipelineLayoutDescriptor &descriptor)
    {
        mDevice = &device;
        mDescriptor = descriptor;
        mLabelName = descriptor.label;
        mBindGroupLayouts = descriptor.bindGroupLayouts;

        if (!descriptor.arguments.resources.empty() || descriptor.arguments.usesBindlessResourceTable)
        {
            for (const auto &resource : descriptor.arguments.resources)
            {
                const auto &entry = resource.entry;
                GVM_REQUIRE(entry.storageTexture.access == StorageTextureAccess::Undefined || device.getCapabilities().supportsStorageImageUpdateAfterBind(),
                    "Vulkan Args storage-image tables require descriptorBindingStorageImageUpdateAfterBind.");
                const uint32_t expected = entry.sampler.type != SamplerBindingType::Undefined ? VKArgumentTable::SamplerBinding :
                    entry.storageTexture.access != StorageTextureAccess::Undefined ? VKArgumentTable::StorageImageBinding :
                    VKArgumentTable::SampledImageBinding;
                GVM_REQUIRE(entry.binding == expected,
                    "Vulkan Args resource binding does not match the device-wide table binding for its descriptor kind.");
            }
            mArgumentTable = eastl::intrusive_ptr<VKArgumentTable>(&device.getArgumentResources().getOrCreateTable());
        }

        eastl::vector<vk::DescriptorSetLayout> setLayouts;
        setLayouts.reserve(mBindGroupLayouts.size() + (mArgumentTable ? 1u : 0u));
        if (mArgumentTable)
        {
            setLayouts.push_back(mArgumentTable->getLayout());
        }
        for (const BindGroupLayout &layout : mBindGroupLayouts)
        {
            setLayouts.push_back(layout == nullptr
                ? device.getEmptyDescriptorSetLayout()
                : static_cast<VKBindGroupLayout *>(layout.get())->getNativeDescriptorSetLayout());
        }

        vk::PipelineLayoutCreateInfo createInfo = {};
        createInfo.setLayoutCount = static_cast<uint32_t>(setLayouts.size());
        createInfo.pSetLayouts = setLayouts.data();
        const vk::PushConstantRange argumentRoot{ArgumentShaderStages, 0u, 8u};
        if (descriptor.arguments.byteSize != 0u)
        {
            createInfo.pushConstantRangeCount = 1u;
            createInfo.pPushConstantRanges = &argumentRoot;
        }
        mLayout = vkUnwrap(device.getNativeDevice().createPipelineLayoutUnique(createInfo), "vkCreatePipelineLayout");
        mDevice->setDebugObjectName(vk::ObjectType::ePipelineLayout, reinterpret_cast<uint64_t>(static_cast<VkPipelineLayout>(mLayout.get())), mLabelName.c_str());
    }

    vk::PipelineLayout VKPipelineLayout::getNativePipelineLayout() const { return mLayout.get(); }
    const PipelineLayoutDescriptor &VKPipelineLayout::getDescriptor() const { return mDescriptor; }
    uint32_t VKPipelineLayout::getBindGroupLayoutCount() const { return static_cast<uint32_t>(mBindGroupLayouts.size()); }
    const BindGroupLayout &VKPipelineLayout::getBindGroupLayoutHandle(uint32_t index) const { return mBindGroupLayouts[index]; }

    vk::DescriptorSet VKBindGroup::getNativeDescriptorSet() const { return mDescriptorSet; }
    const BindGroupLayout &VKBindGroup::getLayoutHandle() const { return mLayout; }
    const eastl::vector<VKBindGroup::ResolvedBinding> &VKBindGroup::getResolvedBindings() const { return mResolvedBindings; }
    const eastl::shared_ptr<Internal::LogContext> &VKBindGroup::getLogContext() const { return mLogContext; }
    Logger VKBindGroup::getLogger() const { return mLogger; }
    VKBindGroup::~VKBindGroup()
    {
        if (mDevice == nullptr)
        {
            return;
        }
        if (mDescriptorPool && mDescriptorSet)
        {
            GVMLogDebug(this, BindGroupLogCategory,
                "event=bind_group_destroy_free_descriptor_set label={} descriptor_pool_ptr={} descriptor_set_ptr={}",
                safeLogLabel(mLabelName), reinterpret_cast<void *>(static_cast<VkDescriptorPool>(mDescriptorPool)),
                reinterpret_cast<void *>(static_cast<VkDescriptorSet>(mDescriptorSet)));
            mDevice->freeDescriptorSet(mDescriptorPool, mDescriptorSet);
        }
        mDescriptorSet = nullptr;
        mDescriptorPool = nullptr;
        mDevice = nullptr;
    }

    void VKBindGroup::init(VKDevice *device, const BindGroupDescriptor &descriptor)
    {
        GVM_REQUIRE(device != nullptr && descriptor.layout != nullptr,
            "VKBindGroup::init requires a valid device and bind group layout.");
        mLogger = device->getLogger();
        mLogContext = device->getLogContext();
        mDevice = device;
        mLayout = descriptor.layout;
        mLabelName = descriptor.label;

        eastl::vector<BindGroupEntry> sortedEntries = descriptor.entries;
        eastl::sort(sortedEntries.begin(), sortedEntries.end(), [](const BindGroupEntry &lhs, const BindGroupEntry &rhs)
        {
            return lhs.binding < rhs.binding;
        });
        auto *layoutImpl = static_cast<VKBindGroupLayout *>(mLayout.get());
        const BindGroupLayoutDescriptor &layoutDescriptor = layoutImpl->getDescriptor();
        GVM_REQUIRE(sortedEntries.size() == layoutDescriptor.entries.size(),
            "VKBindGroup descriptor entry count must match its layout.");

        mResolvedBindings.clear();
        mResolvedBindings.reserve(layoutDescriptor.entries.size());
        bool hasSampledTextures = false;
        bool hasStorageTextures = false;
        for (size_t layoutIndex = 0u; layoutIndex < layoutDescriptor.entries.size(); ++layoutIndex)
        {
            const auto &layoutEntry = layoutDescriptor.entries[layoutIndex];
            const auto &entry = sortedEntries[layoutIndex];
            GVM_REQUIRE(entry.binding == layoutEntry.binding,
                "VKBindGroup descriptor bindings must match the layout without duplicates or omissions.");
            const auto kind = Private::getBindGroupEntryKind(entry);
            GVM_REQUIRE(kind != Private::BindGroupEntryKind::Undefined && kind == Private::getBindGroupLayoutEntryKind(layoutEntry),
                "VKBindGroup descriptor resource kind does not match its layout.");
            const size_t count = Private::getBindGroupEntryResourceCount(entry, kind);
            GVM_REQUIRE(count != 0u && count <= layoutEntry.maxCount,
                "VKBindGroup descriptor resource count is incompatible with layout.maxCount.");
            for (const BufferRange &bufferRange : entry.buffer)
            {
                auto *buffer = static_cast<VKBuffer *>(bufferRange.buffer.get());
                GVM_REQUIRE(buffer == nullptr || (bufferRange.size != 0u && (bufferRange.size != WholeSize || bufferRange.offset != buffer->getStorageSize())),
                    "VKBindGroup::init cannot bind an empty buffer range.");
            }
            if (!entry.textureView.empty())
            {
                hasStorageTextures |= isStorageTextureBinding(layoutEntry);
                hasSampledTextures |= !isStorageTextureBinding(layoutEntry);
            }
            mResolvedBindings.push_back(ResolvedBinding{layoutEntry, entry});
        }
        if (hasSampledTextures && hasStorageTextures)
        {
            validateTextureRoleConflicts(mResolvedBindings);
        }

        mDescriptorSet = mDevice->allocateDescriptorSet(
            layoutImpl->getNativeDescriptorSetLayout(), layoutImpl->getPoolSizesPerSet(), layoutImpl->getDescriptorPoolFlags(), mDescriptorPool);
        mDevice->setDebugObjectName(vk::ObjectType::eDescriptorSet, reinterpret_cast<uint64_t>(static_cast<VkDescriptorSet>(mDescriptorSet)), mLabelName.c_str());
        const VKDescriptorManager::BindGroupWriteResult defaultWrite =
            VKDescriptorManager::writeBindGroupDescriptorSet(mDevice, mDescriptorSet, mResolvedBindings);
        GVMLogDebug(this, BindGroupLogCategory,
            "event=bind_group_init_end label={} descriptor_pool_ptr={} descriptor_set_ptr={} resolved_bindings={} writes={}",
            safeLogLabel(mLabelName), reinterpret_cast<void *>(static_cast<VkDescriptorPool>(mDescriptorPool)),
            reinterpret_cast<void *>(static_cast<VkDescriptorSet>(mDescriptorSet)), mResolvedBindings.size(), defaultWrite.writeCount);
    }
} // namespace GVM::RHI::Vulkan
