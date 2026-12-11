#pragma once
#include "MDefines.hpp"
#include <GVMRHI/GVMRHI.hpp>
#include <EASTL/shared_ptr.h>
#include <Metal/Metal.hpp>

namespace GVM::RHI::Metal
{
    class MBindGroupLayout final : public BindGroupLayoutImpl
    {
    public:
        MBindGroupLayout() = default;
        ~MBindGroupLayout() override = default;
        void init(MDevice *device, const BindGroupLayoutDescriptor &descriptor);
        const BindGroupLayoutDescriptor &getDescriptor() const;
        const eastl::vector<MTL::ResourceUsage> &getResourceUsages() const;
        [[nodiscard]] ShaderStageFlags getVisibilityMask() const noexcept;

    private:
        MDevice *mDevice = nullptr;
        BindGroupLayoutDescriptor mDescriptor;
        eastl::vector<MTL::ResourceUsage> mResourceUsages;
        ShaderStageFlags mVisibilityMask = ShaderStage::None;
    };

    class MPipelineLayout final : public PipelineLayoutImpl
    {
    public:
        MPipelineLayout() = default;
        void init(MDevice *device, const PipelineLayoutDescriptor &descriptor);
        const PipelineLayoutDescriptor &getDescriptor() const;
        MDevice &getDevice() const;

    private:
        MDevice *mDevice = nullptr;
        PipelineLayoutDescriptor mDescriptor;
    };

    class MBindGroup final : public BindGroupImpl
    {
    public:
        struct ResourceUseInfo final
        {
            eastl::vector<MTL::Resource *> resources;
            MTL::ResourceUsage usage = MTL::ResourceUsageRead;
            bool initialized = false;

            ResourceUseInfo() = default;
            ResourceUseInfo(const ResourceUseInfo &) = delete;
            ResourceUseInfo &operator=(const ResourceUseInfo &) = delete;
            ResourceUseInfo(ResourceUseInfo &&other) noexcept;
            ResourceUseInfo &operator=(ResourceUseInfo &&other) noexcept;
            ~ResourceUseInfo();
        };

        MBindGroup() = default;
        ~MBindGroup() override = default;
        void init(MDevice *device, const BindGroupDescriptor &descriptor);
        MTL::Buffer *getNativeBuffer() const;
        const BindGroupDescriptor &getDescriptor() const;
        MDevice &getDevice() const;
        [[nodiscard]] bool writesRenderBindless() const noexcept;
        [[nodiscard]] bool writesComputeBindless() const noexcept;
        void trackUsage(MTL::RenderCommandEncoder *encoder, MTL::RenderStages stages);
        void trackUsage(MTL::ComputeCommandEncoder *encoder);

    private:
        MDevice *mDevice = nullptr;
        BindGroupDescriptor mDescriptor;
        NS::SharedPtr<MTL::Buffer> mNativeBuffer;
        bool mWritesRenderBindless = false;
        bool mWritesComputeBindless = false;
        eastl::vector<NS::SharedPtr<MTL::Buffer>> mNestedArgumentBuffers;
        eastl::vector<NS::SharedPtr<MTL::SamplerState>> mRetainedSamplers;
        eastl::vector<ResourceUseInfo> mAllResourceUseInfos;
    };
} // namespace GVM::RHI::Metal
