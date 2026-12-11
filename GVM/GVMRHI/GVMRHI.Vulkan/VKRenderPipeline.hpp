#pragma once

#include "VKCommon.hpp"
#include "VKShaderReflection.hpp"

#include <EASTL/vector.h>

namespace GVM::RHI::Vulkan
{
    /** SPIR-V shader module wrapper validating device shader capabilities at creation time. */
    class VKShaderModule final : public ShaderModuleImpl
    {
    public:
        VKShaderModule() = default;
        ~VKShaderModule() override = default;

        void init(VKDevice &device, const ShaderModuleDescriptor &descriptor);

        [[nodiscard]] vk::ShaderModule getNativeShaderModule() const;
        [[nodiscard]] const ShaderModuleDescriptor &getDescriptor() const;

    private:
        VKDevice *mDevice = nullptr;
        ShaderModuleDescriptor mDescriptor = {};
        vk::UniqueShaderModule mShaderModule;
    };

    /** Vulkan graphics pipeline with render-pass/subpass specialization cache and pixel-local input attachment support. */
    class GVM_RHI_TEST_API VKRenderPipeline final : public RenderPipelineImpl
    {
    public:
        /// Maps one generated pixel-local input attachment descriptor binding to its render pass input index.
        struct PixelLocalInputBinding
        {
            uint32_t binding = 0u;
            uint32_t inputAttachmentIndex = 0u;
        };

        VKRenderPipeline() = default;
        ~VKRenderPipeline() override = default;

        void init(VKDevice &device, const RenderPipelineDescriptor &descriptor);

        [[nodiscard]] vk::Pipeline getNativePipeline() const;
        [[nodiscard]] vk::Pipeline getNativePipelineForRenderPassSubpass(vk::RenderPass renderPass, uint32_t subpassIndex);
        [[nodiscard]] vk::PipelineLayout getNativePipelineLayout() const;
        [[nodiscard]] bool usesPixelLocalInputAttachments() const;
        [[nodiscard]] vk::DescriptorSetLayout getPixelLocalInputDescriptorSetLayout() const;
        [[nodiscard]] uint32_t getPixelLocalInputDescriptorSetIndex() const;
        [[nodiscard]] const eastl::vector<vk::DescriptorPoolSize> &getPixelLocalInputDescriptorPoolSizes() const;
        [[nodiscard]] const eastl::vector<PixelLocalInputBinding> &getPixelLocalInputBindings() const;
        [[nodiscard]] const PipelineLayout &getPipelineLayoutHandle() const;
        [[nodiscard]] const RenderPipelineDescriptor &getDescriptor() const;
        [[nodiscard]] size_t getNativePipelineCacheSizeForTesting() const;
        /** Counts owned native pipelines, excluding render-pass aliases. */
        size_t getNativePipelineCountForTesting() const;

    private:
        /// Caches a native pipeline compiled for one Vulkan render pass/subpass pair.
        struct NativePipelineCacheEntry
        {
            vk::RenderPass renderPass = nullptr;
            uint32_t subpassIndex = 0u;
            vk::UniquePipeline pipeline;
            vk::Pipeline nativePipeline = nullptr;
        };

        vk::UniquePipeline createNativePipelineForRenderPassSubpass(vk::RenderPass renderPass, uint32_t subpassIndex);
        void initPixelLocalInputLayout(const eastl::vector<Detail::ReflectedInputAttachment> &inputAttachments);

        VKDevice *mDevice = nullptr;
        RenderPipelineDescriptor mDescriptor = {};
        PipelineLayout mPipelineLayout = nullptr;
        vk::UniquePipeline mPipeline;
        eastl::vector<PixelLocalInputBinding> mPixelLocalInputBindings;
        eastl::vector<vk::DescriptorPoolSize> mPixelLocalInputDescriptorPoolSizes;
        uint32_t mPixelLocalInputDescriptorSetIndex = 0u;
        vk::UniqueDescriptorSetLayout mPixelLocalInputDescriptorSetLayout;
        vk::UniquePipelineLayout mPixelLocalPipelineLayout;
        eastl::vector<NativePipelineCacheEntry> mNativePipelineCacheByRenderPassSubpass;
        mutable Mutex mNativePipelineMutex;
    };

    /** Vulkan compute pipeline backed by a reflected SPIR-V compute entry point. */
    class VKComputePipeline final : public ComputePipelineImpl
    {
    public:
        VKComputePipeline() = default;
        ~VKComputePipeline() override = default;

        void init(VKDevice &device, const ComputePipelineDescriptor &descriptor);

        [[nodiscard]] vk::Pipeline getNativePipeline() const;
        [[nodiscard]] vk::PipelineLayout getNativePipelineLayout() const;
        [[nodiscard]] const PipelineLayout &getPipelineLayoutHandle() const;
        [[nodiscard]] const ComputePipelineDescriptor &getDescriptor() const;

    private:
        VKDevice *mDevice = nullptr;
        ComputePipelineDescriptor mDescriptor = {};
        PipelineLayout mPipelineLayout = nullptr;
        ShaderModule mComputeShader = nullptr;
        vk::UniquePipeline mPipeline;
    };
} // namespace GVM::RHI::Vulkan
