#pragma once

#include "VKBindGroup.hpp"
#include "VKCommon.hpp"
#include "Private/GVMRHIDefines.hpp"

#include <EASTL/vector.h>

namespace GVM::RHI::Vulkan
{
    /** Writes validated Vulkan descriptors into a bind group's native VkDescriptorSet. */
    class VKDescriptorManager final
    {
    public:
        struct BindGroupWriteResult
        {
            size_t writeCount = 0u;
        };

        [[nodiscard]]
        static BindGroupWriteResult writeBindGroupDescriptorSet(
            VKDevice *device,
            vk::DescriptorSet descriptorSet,
            const eastl::vector<VKBindGroup::ResolvedBinding> &bindings);
    };

    /** Manages long-lived descriptor pool arenas supporting individual descriptor set freeing. */
    class VKDescriptorPoolStore final
    {
    public:
        void init(VKDevice *device);
        void destroy();

        [[nodiscard]]
        vk::DescriptorSet allocateDescriptorSet(
            vk::DescriptorSetLayout layout,
            const eastl::vector<vk::DescriptorPoolSize> &poolSizesPerSet,
            vk::DescriptorPoolCreateFlags poolFlags,
            vk::DescriptorPool &owningPool);

        void freeDescriptorSet(vk::DescriptorPool pool, vk::DescriptorSet descriptorSet) const;
        Logger getLogger() const;
        const eastl::shared_ptr<Internal::LogContext> &getLogContext() const;

    private:
        struct DescriptorPoolArena
        {
            vk::UniqueDescriptorPool pool;
            eastl::vector<vk::DescriptorPoolSize> poolSizesPerSet;
            vk::DescriptorPoolCreateFlags flags = {};
            bool exhausted = false;
            uint64_t sequence = 0u;
            uint64_t allocationCount = 0u;
            uint64_t freeCount = 0u;
        };

        DescriptorPoolArena *findArena(vk::DescriptorPool pool);

        VKDevice *mDeviceOwner = nullptr;
        Logger mLogger;
        eastl::shared_ptr<Internal::LogContext> mLogContext;
        vk::Device mDevice = nullptr;
        eastl::vector<DescriptorPoolArena> mDescriptorPools;
        uint64_t mNextPoolSequence = 1u;
    };

    /** Per-encoder linear descriptor allocator for transient pixel-local input descriptor sets. */
    class VKTransientDescriptorAllocator final
    {
    public:
        struct AllocationResult
        {
            vk::DescriptorSet descriptorSet = nullptr;
            bool createdPoolPage = false;
            uint64_t poolCreateNs = 0u;
        };

        void init(VKDevice *device);
        void clear();

        [[nodiscard]]
        AllocationResult allocate(
            vk::DescriptorSetLayout layout,
            const eastl::vector<vk::DescriptorPoolSize> &poolSizesPerSet);

    private:
        struct PoolPage
        {
            vk::UniqueDescriptorPool pool;
            eastl::vector<vk::DescriptorPoolSize> poolSizes;
            uint32_t allocatedSets = 0u;
        };

        VKDevice *mDevice = nullptr;
        eastl::vector<PoolPage> mPoolPages;
    };
} // namespace GVM::RHI::Vulkan
