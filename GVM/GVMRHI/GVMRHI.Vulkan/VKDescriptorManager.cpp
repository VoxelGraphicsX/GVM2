#include "VKDescriptorManager.hpp"

#include "VKBindingUtils.hpp"
#include "VKBuffer.hpp"
#include "VKDevice.hpp"
#include "VKDiagnostics.hpp"
#include "VKEnumUtils.hpp"
#include "VKTexture.hpp"

#include <GVMRHI/Private/ArgumentValidation.hpp>
#include <GVMRHI/Private/TextureViewResolution.hpp>

#include <EASTL/algorithm.h>
#include <EASTL/string.h>

#include <chrono>
#include <cstdint>

namespace GVM::RHI::Vulkan
{
    namespace
    {
        constexpr eastl::string_view DescriptorPoolStoreLogCategory = "gvmrhi.vulkan.descriptor_pool_store";
        constexpr uint32_t TransientSetsPerPage = 16u;
        constexpr uint32_t PersistentSetsPerArena = 64u;
        using Clock = std::chrono::steady_clock;

        /** Attempts to allocate one descriptor set from pool; returns null when the pool is full or fragmented. */
        vk::DescriptorSet tryAllocateDescriptorSetFromPool(vk::Device device, vk::DescriptorPool pool, vk::DescriptorSetLayout layout)
        {
            vk::DescriptorSet set = nullptr;
            const vk::DescriptorSetAllocateInfo info{pool, 1u, &layout};
            const vk::Result result = device.allocateDescriptorSets(&info, &set);
            if (result == vk::Result::eSuccess)
            {
                return set;
            }
            if (result == vk::Result::eErrorOutOfPoolMemory || result == vk::Result::eErrorFragmentedPool)
            {
                return nullptr;
            }
            vkCheck(result, "vkAllocateDescriptorSets");
            return nullptr;
        }

        /** Creates one Vulkan descriptor pool sized for setCount sets of poolSizesPerSet. */
        vk::UniqueDescriptorPool createScaledDescriptorPool(
            vk::Device device, const eastl::vector<vk::DescriptorPoolSize> &poolSizesPerSet, uint32_t setCount, vk::DescriptorPoolCreateFlags flags)
        {
            eastl::vector<vk::DescriptorPoolSize> scaled;
            scaled.reserve(poolSizesPerSet.size() > 0u ? poolSizesPerSet.size() : 1u);
            for (const vk::DescriptorPoolSize &ps : poolSizesPerSet)
            {
                scaled.push_back({ps.type, eastl::max(ps.descriptorCount * setCount, setCount)});
            }
            if (scaled.empty())
            {
                scaled.push_back({vk::DescriptorType::eUniformBuffer, 1u});
            }
            return vkUnwrap(
                device.createDescriptorPoolUnique(vk::DescriptorPoolCreateInfo{flags, setCount, static_cast<uint32_t>(scaled.size()), scaled.data()}),
                "vkCreateDescriptorPool");
        }

        /** Sorts and merges duplicate descriptor types in a per-set pool size table. */
        eastl::vector<vk::DescriptorPoolSize> normalizePoolSizesPerSet(eastl::vector<vk::DescriptorPoolSize> normalized)
        {
            eastl::sort(normalized.begin(), normalized.end(), [](const vk::DescriptorPoolSize &lhs, const vk::DescriptorPoolSize &rhs)
            {
                return static_cast<uint32_t>(lhs.type) < static_cast<uint32_t>(rhs.type);
            });
            eastl::vector<vk::DescriptorPoolSize> merged;
            merged.reserve(normalized.size());
            for (const vk::DescriptorPoolSize &ps : normalized)
            {
                if (!merged.empty() && merged.back().type == ps.type)
                {
                    merged.back().descriptorCount += ps.descriptorCount;
                }
                else
                {
                    merged.push_back(ps);
                }
            }
            return merged;
        }

        /** Validates texture-view dimension, layer count, and storage format against a layout entry. */
        void validateTextureViewAgainstLayoutEntry(const VKTextureView *view, const BindGroupLayoutEntry &layoutEntry)
        {
            GVM_REQUIRE(view != nullptr && view->getTexture() != nullptr,
                "VKDescriptorManager encountered a null texture view or missing parent texture.");
            const TextureViewDescriptor &actualDesc = view->getDescriptor();
            const TextureViewDimension actualDim = actualDesc.dimension;
            const TextureViewDimension expectedDim = layoutEntry.texture.sampleType != TextureSampleType::Undefined
                ? layoutEntry.texture.viewDimension
                : (layoutEntry.storageTexture.access != StorageTextureAccess::Undefined ? layoutEntry.storageTexture.viewDimension : TextureViewDimension::Undefined);
            GVM_REQUIRE(expectedDim == TextureViewDimension::Undefined || actualDim == expectedDim,
                "VKDescriptorManager texture view dimension does not match bind group layout.");
            GVM_REQUIRE(actualDim != TextureViewDimension::e2DArray || actualDesc.arrayLayerCount != 0u,
                "VKDescriptorManager 2D-array texture view requires arrayLayerCount > 0.");
            GVM_REQUIRE(actualDim != TextureViewDimension::Cube || actualDesc.arrayLayerCount == 6u,
                "VKDescriptorManager cube texture view requires arrayLayerCount == 6.");
            GVM_REQUIRE(actualDim != TextureViewDimension::CubeArray || (actualDesc.arrayLayerCount >= 6u && (actualDesc.arrayLayerCount % 6u) == 0u),
                "VKDescriptorManager cube-array texture view requires arrayLayerCount to be a positive multiple of 6.");
            GVM_REQUIRE(layoutEntry.storageTexture.access == StorageTextureAccess::Undefined || view->getResolvedFormat() == layoutEntry.storageTexture.format,
                "VKDescriptorManager storage texture view format does not match bind group layout.");
        }
    } // namespace

    VKDescriptorManager::BindGroupWriteResult VKDescriptorManager::writeBindGroupDescriptorSet(
        VKDevice *device, vk::DescriptorSet descriptorSet, const eastl::vector<VKBindGroup::ResolvedBinding> &bindings)
    {
        GVM_REQUIRE(device != nullptr && descriptorSet != vk::DescriptorSet{},
            "VKDescriptorManager::writeBindGroupDescriptorSet requires a valid device and descriptor set.");
        eastl::vector<vk::WriteDescriptorSet> writes;
        eastl::vector<eastl::vector<vk::DescriptorBufferInfo>> bufferInfos;
        eastl::vector<eastl::vector<vk::DescriptorImageInfo>> imageInfos;
        writes.reserve(bindings.size());
        bufferInfos.reserve(bindings.size());
        imageInfos.reserve(bindings.size());

        for (const VKBindGroup::ResolvedBinding &binding : bindings)
        {
            vk::WriteDescriptorSet write = {};
            write.dstSet = descriptorSet;
            write.dstBinding = binding.layoutEntry.binding;
            write.descriptorType = translateDescriptorType(binding.layoutEntry);

            switch (Private::getBindGroupLayoutEntryKind(binding.layoutEntry))
            {
            case Private::BindGroupEntryKind::Buffer:
            {
                auto &infos = bufferInfos.emplace_back();
                infos.reserve(binding.descriptorEntry.buffer.size());
                for (const BufferRange &range : binding.descriptorEntry.buffer)
                {
                    GVM_REQUIRE(!range.buffer.isNull(), "VKDescriptorManager encountered a null buffer binding.");
                    auto *buffer = static_cast<VKBuffer *>(range.buffer.get());
                    const bool ok = buffer != nullptr && (binding.layoutEntry.buffer.type == BufferBindingType::Uniform
                        ? buffer->supportsUniformBinding()
                        : ((binding.layoutEntry.buffer.type == BufferBindingType::Storage || binding.layoutEntry.buffer.type == BufferBindingType::ReadOnlyStorage) && buffer->supportsStorageBinding()));
                    GVM_REQUIRE(ok, "VKDescriptorManager received a buffer incompatible with its layout binding.");
                    Private::validateBindGroupBufferRange(buffer->getStorageSize(), range);
                    const bool whole = range.size == WholeSize || (range.offset == 0u && range.size == buffer->getStorageSize());
                    infos.push_back({buffer->getNativeBuffer(), range.offset, whole ? VK_WHOLE_SIZE : range.size});
                }
                write.descriptorCount = static_cast<uint32_t>(infos.size());
                write.pBufferInfo = infos.data();
                break;
            }
            case Private::BindGroupEntryKind::Sampler:
            {
                auto &infos = imageInfos.emplace_back();
                infos.reserve(binding.descriptorEntry.sampler.size());
                for (const Sampler &handle : binding.descriptorEntry.sampler)
                {
                    GVM_REQUIRE(!handle.isNull(), "VKDescriptorManager encountered a null sampler binding.");
                    infos.push_back({static_cast<VKSampler *>(handle.get())->getNativeSampler(), nullptr, vk::ImageLayout::eUndefined});
                }
                write.descriptorCount = static_cast<uint32_t>(infos.size());
                write.pImageInfo = infos.data();
                break;
            }
            case Private::BindGroupEntryKind::TextureView:
            {
                auto &infos = imageInfos.emplace_back();
                infos.reserve(binding.descriptorEntry.textureView.size());
                const bool isStorage = binding.layoutEntry.storageTexture.access != StorageTextureAccess::Undefined;
                const vk::ImageLayout layout = isStorage ? vk::ImageLayout::eGeneral : vk::ImageLayout::eShaderReadOnlyOptimal;
                for (const TextureView &handle : binding.descriptorEntry.textureView)
                {
                    GVM_REQUIRE(!handle.isNull(), "VKDescriptorManager encountered a null texture view binding.");
                    auto *view = static_cast<VKTextureView *>(handle.get());
                    auto *texture = view->getTexture();
                    const TextureUsageFlags requiredUsage = isStorage ? TextureUsage::StorageBinding : TextureUsage::TextureBinding;
                    GVM_REQUIRE(texture != nullptr && (texture->getUsage() & requiredUsage) != 0u,
                        "VKDescriptorManager received a texture view incompatible with its layout binding.");
                    validateTextureViewAgainstLayoutEntry(view, binding.layoutEntry);
                    infos.push_back({nullptr, view->getNativeImageView(), layout});
                }
                write.descriptorCount = static_cast<uint32_t>(infos.size());
                write.pImageInfo = infos.data();
                break;
            }
            default:
                GVM_FATAL("VKDescriptorManager encountered an unsupported binding kind.");
            }
            writes.push_back(write);
        }

        if (!writes.empty())
        {
            device->getNativeDevice().updateDescriptorSets(writes, {});
        }
        return {.writeCount = writes.size()};
    }

    void VKDescriptorPoolStore::init(VKDevice *device)
    {
        mDeviceOwner = device;
        mLogger = device != nullptr ? device->getLogger() : Logger{};
        mLogContext = device != nullptr ? device->getLogContext() : eastl::shared_ptr<Internal::LogContext>{};
        mDevice = device != nullptr ? device->getNativeDevice() : vk::Device{};
        mDescriptorPools.clear();
        mNextPoolSequence = 1u;
        GVMLogInfo(this, DescriptorPoolStoreLogCategory, "event=descriptor_pool_store_config pool_reuse_policy=immediate");
    }

    void VKDescriptorPoolStore::destroy()
    {
        mDescriptorPools.clear();
        mDeviceOwner = nullptr;
        mDevice = nullptr;
        mLogger = nullptr;
        mLogContext.reset();
    }

    Logger VKDescriptorPoolStore::getLogger() const { return mLogger; }
    const eastl::shared_ptr<Internal::LogContext> &VKDescriptorPoolStore::getLogContext() const { return mLogContext; }

    vk::DescriptorSet VKDescriptorPoolStore::allocateDescriptorSet(
        vk::DescriptorSetLayout layout, const eastl::vector<vk::DescriptorPoolSize> &poolSizesPerSet,
        vk::DescriptorPoolCreateFlags poolFlags, vk::DescriptorPool &owningPool)
    {
        const eastl::vector<vk::DescriptorPoolSize> normalized = normalizePoolSizesPerSet(poolSizesPerSet);
        for (DescriptorPoolArena &arena : mDescriptorPools)
        {
            if (arena.flags != poolFlags || arena.exhausted ||
                arena.allocationCount - arena.freeCount >= PersistentSetsPerArena || arena.poolSizesPerSet != normalized)
            {
                continue;
            }
            if (vk::DescriptorSet set = tryAllocateDescriptorSetFromPool(mDevice, arena.pool.get(), layout))
            {
                owningPool = arena.pool.get();
                arena.allocationCount += 1u;
                GVMLogDebug(this, DescriptorPoolStoreLogCategory,
                    "event=descriptor_pool_allocate_from_arena descriptor_pool_ptr={} pool_sequence={} descriptor_set_ptr={} allocation_count={} free_count={} reused_existing_pool=true pool_signature={}",
                    reinterpret_cast<void *>(static_cast<VkDescriptorPool>(owningPool)), arena.sequence,
                    reinterpret_cast<void *>(static_cast<VkDescriptorSet>(set)), arena.allocationCount, arena.freeCount, normalized.size());
                return set;
            }
            arena.exhausted = true;
        }

        DescriptorPoolArena arena = {};
        arena.pool = createScaledDescriptorPool(mDevice, normalized, PersistentSetsPerArena, vk::DescriptorPoolCreateFlagBits::eFreeDescriptorSet | poolFlags);
        arena.poolSizesPerSet = normalized;
        arena.flags = poolFlags;
        arena.sequence = mNextPoolSequence++;
        mDescriptorPools.push_back(eastl::move(arena));
        owningPool = mDescriptorPools.back().pool.get();

        vk::DescriptorSet set = tryAllocateDescriptorSetFromPool(mDevice, owningPool, layout);
        GVM_REQUIRE(static_cast<bool>(set), "VKDescriptorPoolStore::allocateDescriptorSet failed to allocate from a fresh pool.");
        mDescriptorPools.back().allocationCount = 1u;
        GVMLogInfo(this, DescriptorPoolStoreLogCategory,
            "event=descriptor_pool_arena_created descriptor_pool_ptr={} pool_sequence={} max_sets={} descriptor_set_ptr={} pool_signature={}",
            reinterpret_cast<void *>(static_cast<VkDescriptorPool>(owningPool)), mDescriptorPools.back().sequence,
            PersistentSetsPerArena, reinterpret_cast<void *>(static_cast<VkDescriptorSet>(set)), normalized.size());
        return set;
    }

    void VKDescriptorPoolStore::freeDescriptorSet(vk::DescriptorPool pool, vk::DescriptorSet descriptorSet) const
    {
        if (!mDevice || pool == vk::DescriptorPool{} || descriptorSet == vk::DescriptorSet{})
        {
            return;
        }
        if (DescriptorPoolArena *arena = const_cast<VKDescriptorPoolStore *>(this)->findArena(pool))
        {
            arena->freeCount += 1u;
            arena->exhausted = false;
            GVMLogDebug(this, DescriptorPoolStoreLogCategory,
                "event=descriptor_pool_arena_free descriptor_pool_ptr={} pool_sequence={} descriptor_set_ptr={} allocation_count={} free_count={}",
                reinterpret_cast<void *>(static_cast<VkDescriptorPool>(pool)), arena->sequence,
                reinterpret_cast<void *>(static_cast<VkDescriptorSet>(descriptorSet)), arena->allocationCount, arena->freeCount);
        }
        (void)mDevice.freeDescriptorSets(pool, descriptorSet);
    }

    VKDescriptorPoolStore::DescriptorPoolArena *VKDescriptorPoolStore::findArena(vk::DescriptorPool pool)
    {
        for (DescriptorPoolArena &arena : mDescriptorPools)
        {
            if (arena.pool.get() == pool)
            {
                return &arena;
            }
        }
        return nullptr;
    }

    void VKTransientDescriptorAllocator::init(VKDevice *device)
    {
        GVM_REQUIRE(device != nullptr, "VKTransientDescriptorAllocator::init requires a valid device.");
        mDevice = device;
    }

    void VKTransientDescriptorAllocator::clear() { mPoolPages.clear(); }

    VKTransientDescriptorAllocator::AllocationResult VKTransientDescriptorAllocator::allocate(
        vk::DescriptorSetLayout layout, const eastl::vector<vk::DescriptorPoolSize> &poolSizesPerSet)
    {
        GVM_REQUIRE(mDevice != nullptr && layout != vk::DescriptorSetLayout{},
            "VKTransientDescriptorAllocator::allocate requires an initialized device and valid descriptor set layout.");
        const vk::Device nativeDevice = mDevice->getNativeDevice();
        for (PoolPage &page : mPoolPages)
        {
            if (page.allocatedSets >= TransientSetsPerPage || page.poolSizes != poolSizesPerSet)
            {
                continue;
            }
            if (vk::DescriptorSet set = tryAllocateDescriptorSetFromPool(nativeDevice, page.pool.get(), layout))
            {
                ++page.allocatedSets;
                return {.descriptorSet = set, .createdPoolPage = false, .poolCreateNs = 0u};
            }
            page.allocatedSets = TransientSetsPerPage;
        }

        PoolPage page = {};
        const Clock::time_point begin = Clock::now();
        page.pool = createScaledDescriptorPool(nativeDevice, poolSizesPerSet, TransientSetsPerPage, {});
        const uint64_t poolCreateNs = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - begin).count());
        page.poolSizes = poolSizesPerSet;
        vk::DescriptorSet set = tryAllocateDescriptorSetFromPool(nativeDevice, page.pool.get(), layout);
        GVM_REQUIRE(set != vk::DescriptorSet{},
            "VKTransientDescriptorAllocator::allocate failed to allocate from a fresh transient pool.");
        page.allocatedSets = 1u;
        mPoolPages.push_back(eastl::move(page));
        return {.descriptorSet = set, .createdPoolPage = true, .poolCreateNs = poolCreateNs};
    }
} // namespace GVM::RHI::Vulkan
