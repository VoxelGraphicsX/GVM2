#pragma once

#include "VKArgumentTable.hpp"
#include "VKCommon.hpp"

#include "Private/GVMRHIDefines.hpp"

#include <EASTL/shared_ptr.h>
#include <EASTL/vector.h>

namespace GVM::RHI::Vulkan
{
    /** Immutable Vulkan descriptor-set layout with precomputed descriptor pool sizes. */
    class VKBindGroupLayout final : public BindGroupLayoutImpl
    {
    public:
        VKBindGroupLayout() = default;
        ~VKBindGroupLayout() override = default;

        void init(VKDevice &device, const BindGroupLayoutDescriptor &descriptor);

        [[nodiscard]] vk::DescriptorSetLayout getNativeDescriptorSetLayout() const;
        [[nodiscard]] const BindGroupLayoutDescriptor &getDescriptor() const;
        [[nodiscard]] const eastl::vector<vk::DescriptorSetLayoutBinding> &getNativeBindings() const;
        [[nodiscard]] const eastl::vector<vk::DescriptorPoolSize> &getPoolSizesPerSet() const;
        [[nodiscard]] vk::DescriptorPoolCreateFlags getDescriptorPoolFlags() const;

    private:
        VKDevice *mDevice = nullptr;
        BindGroupLayoutDescriptor mDescriptor = {};
        eastl::vector<vk::DescriptorSetLayoutBinding> mBindings;
        eastl::vector<vk::DescriptorPoolSize> mPoolSizesPerSet;
        vk::UniqueDescriptorSetLayout mLayout;
        vk::DescriptorPoolCreateFlags mPoolFlags = {};
    };

    /** Immutable Vulkan pipeline layout combining optional Args table, push-constant root, and bind-group layouts. */
    class VKPipelineLayout final : public PipelineLayoutImpl
    {
    public:
        VKPipelineLayout() = default;
        ~VKPipelineLayout() override = default;

        void init(VKDevice &device, const PipelineLayoutDescriptor &descriptor);

        [[nodiscard]] VKDevice &getDevice() const { return *mDevice; }
        [[nodiscard]] VKArgumentTable *getArgumentTable() const { return mArgumentTable.get(); }
        [[nodiscard]] vk::PipelineLayout getNativePipelineLayout() const;
        [[nodiscard]] const PipelineLayoutDescriptor &getDescriptor() const;
        [[nodiscard]] uint32_t getBindGroupLayoutCount() const;
        [[nodiscard]] const BindGroupLayout &getBindGroupLayoutHandle(uint32_t index) const;

    private:
        VKDevice *mDevice = nullptr;
        PipelineLayoutDescriptor mDescriptor = {};
        eastl::vector<BindGroupLayout> mBindGroupLayouts;
        eastl::intrusive_ptr<VKArgumentTable> mArgumentTable;
        vk::UniquePipelineLayout mLayout;
    };

    /** Immutable Vulkan bind group owning one descriptor set. */
    class VKBindGroup final : public BindGroupImpl
    {
    public:
        struct ResolvedBinding
        {
            BindGroupLayoutEntry layoutEntry = {};
            BindGroupEntry descriptorEntry = {};
        };

        VKBindGroup() = default;
        ~VKBindGroup() override;

        void init(VKDevice *device, const BindGroupDescriptor &descriptor);

        [[nodiscard]] VKDevice &getDevice() const { return *mDevice; }
        [[nodiscard]] vk::DescriptorSet getNativeDescriptorSet() const;
        [[nodiscard]] const BindGroupLayout &getLayoutHandle() const;
        [[nodiscard]] const eastl::vector<ResolvedBinding> &getResolvedBindings() const;
        Logger getLogger() const;
        const eastl::shared_ptr<Internal::LogContext> &getLogContext() const;

    private:
        VKDevice *mDevice = nullptr;
        Logger mLogger;
        eastl::shared_ptr<Internal::LogContext> mLogContext;
        BindGroupLayout mLayout = nullptr;
        eastl::vector<ResolvedBinding> mResolvedBindings;
        vk::DescriptorPool mDescriptorPool = nullptr;
        vk::DescriptorSet mDescriptorSet;
    };
} // namespace GVM::RHI::Vulkan
