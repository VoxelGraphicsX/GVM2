#include "VKRenderPipeline.hpp"

#include "VKArguments.hpp"
#include "VKBindGroup.hpp"
#include "VKDevice.hpp"
#include "VKEnumUtils.hpp"
#include "VKRenderToSwapchainShaders.hpp"
#include "VKShaderReflection.hpp"
#include "Private/PixelLocalPassAccess.hpp"

#include <EASTL/algorithm.h>
#include <EASTL/string.h>

namespace GVM::RHI::Vulkan
{
    namespace
    {
        /** Returns true when a primitive topology uses strip restart semantics. */
        bool isStripTopology(PrimitiveTopology topology)
        {
            return topology == PrimitiveTopology::LineStrip || topology == PrimitiveTopology::TriangleStrip;
        }

        /** Synthesizes the internal fullscreen vertex shader used by vertex-less pixelLocal pipelines. */
        ShaderModule createPixelLocalFullscreenVertexShader(VKDevice &device, const RenderPipelineDescriptor &descriptor)
        {
            const eastl::string label = descriptor.label.empty()
                ? eastl::string("PixelLocalFullscreenVertexShader")
                : descriptor.label + ".PixelLocalFullscreenVertexShader";
            return device.createShaderModule({
                .label = label,
                .spirv = eastl::vector<uint32_t>(
                    Detail::RenderToSwapchainVertexShaderSpirv,
                    Detail::RenderToSwapchainVertexShaderSpirv + Detail::RenderToSwapchainVertexShaderSpirvWordCount),
            });
        }

        /** Owns the transient arrays and state records referenced by a Vulkan graphics pipeline create-info. */
        struct GraphicsPipelineCreateInfoStorage
        {
            eastl::vector<vk::PipelineShaderStageCreateInfo> shaderStages;
            eastl::vector<vk::VertexInputBindingDescription> bindingDescriptions;
            eastl::vector<vk::VertexInputAttributeDescription> attributeDescriptions;
            vk::PipelineVertexInputStateCreateInfo vertexInputState = {};
            vk::PipelineInputAssemblyStateCreateInfo inputAssemblyState = {};
            vk::PipelineViewportStateCreateInfo viewportState = {};
            vk::PipelineRasterizationStateCreateInfo rasterizationState = {};
            vk::PipelineMultisampleStateCreateInfo multisampleState = {};
            vk::PipelineDepthStencilStateCreateInfo depthStencilState = {};
            eastl::vector<vk::PipelineColorBlendAttachmentState> colorBlendAttachments;
            vk::PipelineColorBlendStateCreateInfo colorBlendState = {};
            vk::DynamicState dynamicStates[2] = {vk::DynamicState::eViewport, vk::DynamicState::eScissor};
            vk::PipelineDynamicStateCreateInfo dynamicState = {};
            vk::PipelineTessellationStateCreateInfo tessellationState = {};
            vk::GraphicsPipelineCreateInfo createInfo = {};
        };

        /** Appends one shader stage entry to a graphics pipeline stage list. */
        void appendShaderStage(
            eastl::vector<vk::PipelineShaderStageCreateInfo> &stages, vk::ShaderStageFlagBits stage,
            const ShaderModule &moduleHandle, const eastl::string &entryPoint)
        {
            stages.push_back(vk::PipelineShaderStageCreateInfo{
                {}, stage, static_cast<const VKShaderModule &>(*moduleHandle).getNativeShaderModule(), entryPoint.c_str()});
        }

        /** Builds one complete Vulkan graphics pipeline create-info from an RHI render pipeline descriptor. */
        void buildGraphicsPipelineCreateInfo(
            GraphicsPipelineCreateInfoStorage &s, const RenderPipelineDescriptor &descriptor,
            vk::PipelineLayout nativePipelineLayout, vk::RenderPass renderPass, uint32_t subpassIndex)
        {
            s = GraphicsPipelineCreateInfoStorage{};
            s.shaderStages.reserve(descriptor.tessellation.has_value() ? 4u : 2u);
            appendShaderStage(s.shaderStages, vk::ShaderStageFlagBits::eVertex, descriptor.vertex.module, descriptor.vertex.entryPoint);
            if (descriptor.tessellation.has_value())
            {
                appendShaderStage(s.shaderStages, vk::ShaderStageFlagBits::eTessellationControl, descriptor.tessellation->control.module, descriptor.tessellation->control.entryPoint);
                appendShaderStage(s.shaderStages, vk::ShaderStageFlagBits::eTessellationEvaluation, descriptor.tessellation->evaluation.module, descriptor.tessellation->evaluation.entryPoint);
            }
            appendShaderStage(s.shaderStages, vk::ShaderStageFlagBits::eFragment, descriptor.fragment.module, descriptor.fragment.entryPoint);

            s.bindingDescriptions.reserve(descriptor.vertex.buffers.size());
            for (uint32_t bindingIndex = 0u; bindingIndex < descriptor.vertex.buffers.size(); ++bindingIndex)
            {
                const VertexBufferLayout &bufferLayout = descriptor.vertex.buffers[bindingIndex];
                if (bufferLayout.stepMode == VertexStepMode::VertexBufferNotUsed)
                {
                    continue;
                }
                s.bindingDescriptions.push_back(vk::VertexInputBindingDescription{
                    bindingIndex, static_cast<uint32_t>(bufferLayout.arrayStride), translateVertexStepMode(bufferLayout.stepMode)});
                for (const VertexAttribute &attribute : bufferLayout.attributes)
                {
                    s.attributeDescriptions.push_back(translateVertexAttribute(attribute, bindingIndex));
                }
            }

            s.vertexInputState = {{}, static_cast<uint32_t>(s.bindingDescriptions.size()), s.bindingDescriptions.data(),
                static_cast<uint32_t>(s.attributeDescriptions.size()), s.attributeDescriptions.data()};
            s.inputAssemblyState = {{}, translatePrimitiveTopology(descriptor.primitive.topology),
                isStripTopology(descriptor.primitive.topology) && descriptor.primitive.stripIndexFormat != IndexFormat::Undefined};
            s.viewportState = {{}, 1u, nullptr, 1u, nullptr};
            s.rasterizationState.polygonMode = vk::PolygonMode::eFill;
            s.rasterizationState.cullMode = translateCullMode(descriptor.primitive.cullMode);
            s.rasterizationState.frontFace = translateFrontFace(descriptor.primitive.frontFace);
            s.rasterizationState.depthBiasEnable =
                descriptor.depthStencil.depthBias != 0 || descriptor.depthStencil.depthBiasClamp != 0.0f || descriptor.depthStencil.depthBiasSlopeScale != 0.0f;
            s.rasterizationState.depthBiasConstantFactor = static_cast<float>(descriptor.depthStencil.depthBias);
            s.rasterizationState.depthBiasClamp = descriptor.depthStencil.depthBiasClamp;
            s.rasterizationState.depthBiasSlopeFactor = descriptor.depthStencil.depthBiasSlopeScale;
            s.rasterizationState.lineWidth = 1.0f;
            s.multisampleState.rasterizationSamples = vk::SampleCountFlagBits::e1;

            if (descriptor.depthStencil.format != TextureFormat::Undefined)
            {
                s.depthStencilState.depthTestEnable = descriptor.depthStencil.depthTestEnabled ? vk::True : vk::False;
                s.depthStencilState.depthWriteEnable = descriptor.depthStencil.depthWriteEnabled ? vk::True : vk::False;
                s.depthStencilState.depthCompareOp = translateCompareFunction(descriptor.depthStencil.depthCompare);
            }

            s.colorBlendAttachments.reserve(descriptor.fragment.targets.size());
            for (const ColorTargetState &target : descriptor.fragment.targets)
            {
                s.colorBlendAttachments.push_back(vk::PipelineColorBlendAttachmentState{
                    target.blendEnabled ? vk::True : vk::False,
                    translateBlendFactor(target.blend.color.srcFactor), translateBlendFactor(target.blend.color.dstFactor),
                    translateBlendOperation(target.blend.color.operation),
                    translateBlendFactor(target.blend.alpha.srcFactor), translateBlendFactor(target.blend.alpha.dstFactor),
                    translateBlendOperation(target.blend.alpha.operation),
                    translateColorWriteMask(target.writeMask)});
            }
            s.colorBlendState.attachmentCount = static_cast<uint32_t>(s.colorBlendAttachments.size());
            s.colorBlendState.pAttachments = s.colorBlendAttachments.data();
            s.dynamicState = {{}, 2u, s.dynamicStates};
            if (descriptor.tessellation.has_value())
            {
                s.tessellationState.patchControlPoints = descriptor.tessellation->patchControlPoints;
            }
            s.createInfo = vk::GraphicsPipelineCreateInfo{
                {}, static_cast<uint32_t>(s.shaderStages.size()), s.shaderStages.data(),
                &s.vertexInputState, &s.inputAssemblyState,
                descriptor.tessellation.has_value() ? &s.tessellationState : nullptr,
                &s.viewportState, &s.rasterizationState, &s.multisampleState,
                descriptor.depthStencil.format == TextureFormat::Undefined ? nullptr : &s.depthStencilState,
                &s.colorBlendState, &s.dynamicState, nativePipelineLayout, renderPass, subpassIndex};
        }

        /** Creates and names one native Vulkan graphics pipeline for (renderPass, subpassIndex). */
        vk::UniquePipeline createGraphicsPipeline(
            VKDevice &device, const RenderPipelineDescriptor &descriptor, vk::PipelineLayout layout,
            vk::RenderPass renderPass, uint32_t subpassIndex, const eastl::string &debugLabel)
        {
            GraphicsPipelineCreateInfoStorage storage;
            buildGraphicsPipelineCreateInfo(storage, descriptor, layout, renderPass, subpassIndex);
            vk::UniquePipeline pipeline = vkUnwrap(
                device.getNativeDevice().createGraphicsPipelineUnique(device.getNativePipelineCache(), storage.createInfo),
                "vkCreateGraphicsPipelines");
            device.setDebugObjectName(vk::ObjectType::ePipeline, reinterpret_cast<uint64_t>(static_cast<VkPipeline>(pipeline.get())), debugLabel.c_str());
            return pipeline;
        }
    } // namespace

    void VKShaderModule::init(VKDevice &device, const ShaderModuleDescriptor &descriptor)
    {
        GVM_REQUIRE(!descriptor.spirv.empty(), "VKShaderModule::init requires non-empty descriptor.spirv.");
        mDevice = &device;
        mDescriptor = descriptor;
        mLabelName = descriptor.label;

        vk::ShaderModuleCreateInfo createInfo = {};
        createInfo.codeSize = descriptor.spirv.size() * sizeof(uint32_t);
        createInfo.pCode = descriptor.spirv.data();
        mShaderModule = vkUnwrap(device.getNativeDevice().createShaderModuleUnique(createInfo), "vkCreateShaderModule");
        mDevice->setDebugObjectName(vk::ObjectType::eShaderModule, reinterpret_cast<uint64_t>(static_cast<VkShaderModule>(mShaderModule.get())), mLabelName.c_str());
    }

    vk::ShaderModule VKShaderModule::getNativeShaderModule() const { return mShaderModule.get(); }
    const ShaderModuleDescriptor &VKShaderModule::getDescriptor() const { return mDescriptor; }

    void VKRenderPipeline::init(VKDevice &device, const RenderPipelineDescriptor &descriptor)
    {
        GVM_REQUIRE(descriptor.layout != nullptr && descriptor.fragment.module != nullptr,
            "VKRenderPipeline::init requires a valid pipeline layout and fragment shader.");
        GVM_REQUIRE(!hasStencilAspect(descriptor.depthStencil.format),
            "VKRenderPipeline::init: stencil texture formats are not supported yet.");
        GVM_REQUIRE(isStripTopology(descriptor.primitive.topology) || descriptor.primitive.stripIndexFormat == IndexFormat::Undefined,
            "VKRenderPipeline::init received stripIndexFormat for a non-strip topology.");

        RenderPipelineDescriptor effectiveDescriptor = descriptor;
        const bool isPixelLocal = GVM::RHI::Private::isPixelLocalRenderPipelineDescriptor(effectiveDescriptor);
        if (effectiveDescriptor.vertex.module == nullptr)
        {
            GVM_REQUIRE(isPixelLocal, "VKRenderPipeline::init requires a valid vertex shader for non-pixelLocal pipelines.");
            effectiveDescriptor.vertex.module = createPixelLocalFullscreenVertexShader(device, descriptor);
            effectiveDescriptor.vertex.entryPoint = "vertexMain";
        }
        if (effectiveDescriptor.tessellation.has_value())
        {
            GVM_REQUIRE(effectiveDescriptor.tessellation->control.module != nullptr && effectiveDescriptor.tessellation->evaluation.module != nullptr,
                "VKRenderPipeline::init requires both tessellation stages when tessellation is enabled.");
        }

        const auto &pipelineLayout = static_cast<const VKPipelineLayout &>(*effectiveDescriptor.layout);
        mDevice = &device;
        mDescriptor = effectiveDescriptor;
        mLabelName = effectiveDescriptor.label;
        mPipelineLayout = effectiveDescriptor.layout;
        if (isPixelLocal)
        {
            const auto &fragmentShader = static_cast<const VKShaderModule &>(*effectiveDescriptor.fragment.module);
            initPixelLocalInputLayout(Detail::reflectFragmentInputAttachments(fragmentShader.getDescriptor().spirv, effectiveDescriptor.fragment.entryPoint));
        }
        if (!usesPixelLocalInputAttachments())
        {
            mPipeline = createGraphicsPipeline(device, effectiveDescriptor, pipelineLayout.getNativePipelineLayout(),
                device.getRenderPassFramebufferCache().getOrCreatePipelineRenderPass(effectiveDescriptor), 0u, mLabelName);
        }
    }

    void VKRenderPipeline::initPixelLocalInputLayout(const eastl::vector<Detail::ReflectedInputAttachment> &inputAttachments)
    {
        mPixelLocalInputBindings.clear();
        mPixelLocalInputDescriptorPoolSizes.clear();
        mPixelLocalInputDescriptorSetIndex = 0u;
        mPixelLocalInputDescriptorSetLayout.reset();
        mPixelLocalPipelineLayout.reset();
        if (inputAttachments.empty())
        {
            return;
        }

        const uint32_t inputDescriptorSet = inputAttachments.front().set;
        for (const Detail::ReflectedInputAttachment &binding : inputAttachments)
        {
            GVM_REQUIRE(binding.set == inputDescriptorSet,
                "VKRenderPipeline::initPixelLocalInputLayout requires all pixelLocal input attachments to use one descriptor set.");
            mPixelLocalInputBindings.push_back(PixelLocalInputBinding{binding.binding, binding.inputAttachmentIndex});
        }

        const auto &pipelineLayout = static_cast<const VKPipelineLayout &>(*mPipelineLayout);
        const uint32_t expectedSet = pipelineLayout.getBindGroupLayoutCount() + (pipelineLayout.getArgumentTable() != nullptr ? 1u : 0u);
        GVM_REQUIRE(inputDescriptorSet == expectedSet,
            "VKRenderPipeline::initPixelLocalInputLayout expected pixelLocal input attachments in the set immediately after user bind groups.");
        mPixelLocalInputDescriptorSetIndex = inputDescriptorSet;

        eastl::vector<vk::DescriptorSetLayoutBinding> nativeBindings;
        nativeBindings.reserve(mPixelLocalInputBindings.size());
        for (const PixelLocalInputBinding &binding : mPixelLocalInputBindings)
        {
            nativeBindings.push_back(vk::DescriptorSetLayoutBinding{binding.binding, vk::DescriptorType::eInputAttachment, 1u, vk::ShaderStageFlagBits::eFragment, nullptr});
        }
        mPixelLocalInputDescriptorSetLayout = vkUnwrap(
            mDevice->getNativeDevice().createDescriptorSetLayoutUnique(
                vk::DescriptorSetLayoutCreateInfo{{}, static_cast<uint32_t>(nativeBindings.size()), nativeBindings.data()}),
            "vkCreateDescriptorSetLayout");
        mPixelLocalInputDescriptorPoolSizes.push_back(vk::DescriptorPoolSize{vk::DescriptorType::eInputAttachment, static_cast<uint32_t>(mPixelLocalInputBindings.size())});

        eastl::vector<vk::DescriptorSetLayout> setLayouts;
        setLayouts.reserve(expectedSet + 1u);
        if (pipelineLayout.getArgumentTable() != nullptr)
        {
            setLayouts.push_back(pipelineLayout.getArgumentTable()->getLayout());
        }
        for (uint32_t index = 0u; index < pipelineLayout.getBindGroupLayoutCount(); ++index)
        {
            const BindGroupLayout &layoutHandle = pipelineLayout.getBindGroupLayoutHandle(index);
            setLayouts.push_back(layoutHandle == nullptr
                ? mDevice->getEmptyDescriptorSetLayout()
                : static_cast<const VKBindGroupLayout &>(*layoutHandle).getNativeDescriptorSetLayout());
        }
        setLayouts.push_back(mPixelLocalInputDescriptorSetLayout.get());

        vk::PipelineLayoutCreateInfo pipelineLayoutCreateInfo = {};
        pipelineLayoutCreateInfo.setLayoutCount = static_cast<uint32_t>(setLayouts.size());
        pipelineLayoutCreateInfo.pSetLayouts = setLayouts.data();
        const vk::PushConstantRange argumentRoot{ArgumentShaderStages, 0u, 8u};
        if (pipelineLayout.getDescriptor().arguments.byteSize != 0u)
        {
            pipelineLayoutCreateInfo.pushConstantRangeCount = 1u;
            pipelineLayoutCreateInfo.pPushConstantRanges = &argumentRoot;
        }
        mPixelLocalPipelineLayout = vkUnwrap(
            mDevice->getNativeDevice().createPipelineLayoutUnique(pipelineLayoutCreateInfo),
            "vkCreatePipelineLayout");
    }

    vk::UniquePipeline VKRenderPipeline::createNativePipelineForRenderPassSubpass(vk::RenderPass renderPass, uint32_t subpassIndex)
    {
        GVM_REQUIRE(mDevice != nullptr && renderPass != vk::RenderPass{},
            "VKRenderPipeline::createNativePipelineForRenderPassSubpass requires a valid device and render pass.");
        return createGraphicsPipeline(*mDevice, mDescriptor, getNativePipelineLayout(), renderPass, subpassIndex,
            mLabelName + " __subpass_" + eastl::to_string(subpassIndex));
    }

    vk::Pipeline VKRenderPipeline::getNativePipelineForRenderPassSubpass(vk::RenderPass renderPass, uint32_t subpassIndex)
    {
        ScopedLock lock(mNativePipelineMutex);
        GVM_REQUIRE(renderPass != vk::RenderPass{},
            "VKRenderPipeline::getNativePipelineForRenderPassSubpass requires a valid render pass.");
        for (NativePipelineCacheEntry &cached : mNativePipelineCacheByRenderPassSubpass)
        {
            if (cached.renderPass == renderPass && cached.subpassIndex == subpassIndex)
            {
                return cached.nativePipeline;
            }
        }
        NativePipelineCacheEntry cached = {renderPass, subpassIndex, {}, nullptr};
        if (mPipeline && subpassIndex == 0u && mDevice->getRenderPassFramebufferCache().isPipelineRenderPassCompatible(renderPass, mDescriptor))
        {
            cached.nativePipeline = mPipeline.get();
        }
        else
        {
            cached.pipeline = createNativePipelineForRenderPassSubpass(renderPass, subpassIndex);
            cached.nativePipeline = cached.pipeline.get();
        }
        mNativePipelineCacheByRenderPassSubpass.push_back(eastl::move(cached));
        return mNativePipelineCacheByRenderPassSubpass.back().nativePipeline;
    }

    vk::Pipeline VKRenderPipeline::getNativePipeline() const { return mPipeline.get(); }
    vk::PipelineLayout VKRenderPipeline::getNativePipelineLayout() const
    {
        return usesPixelLocalInputAttachments() ? mPixelLocalPipelineLayout.get() : static_cast<const VKPipelineLayout &>(*mPipelineLayout).getNativePipelineLayout();
    }
    bool VKRenderPipeline::usesPixelLocalInputAttachments() const { return !mPixelLocalInputBindings.empty(); }
    vk::DescriptorSetLayout VKRenderPipeline::getPixelLocalInputDescriptorSetLayout() const { return mPixelLocalInputDescriptorSetLayout.get(); }
    uint32_t VKRenderPipeline::getPixelLocalInputDescriptorSetIndex() const { return mPixelLocalInputDescriptorSetIndex; }
    const eastl::vector<vk::DescriptorPoolSize> &VKRenderPipeline::getPixelLocalInputDescriptorPoolSizes() const { return mPixelLocalInputDescriptorPoolSizes; }
    const eastl::vector<VKRenderPipeline::PixelLocalInputBinding> &VKRenderPipeline::getPixelLocalInputBindings() const { return mPixelLocalInputBindings; }
    const PipelineLayout &VKRenderPipeline::getPipelineLayoutHandle() const { return mPipelineLayout; }
    const RenderPipelineDescriptor &VKRenderPipeline::getDescriptor() const { return mDescriptor; }
    size_t VKRenderPipeline::getNativePipelineCacheSizeForTesting() const { ScopedLock lock(mNativePipelineMutex); return mNativePipelineCacheByRenderPassSubpass.size(); }

    size_t VKRenderPipeline::getNativePipelineCountForTesting() const
    {
        ScopedLock lock(mNativePipelineMutex);
        size_t count = mPipeline ? 1u : 0u;
        for (const auto &entry : mNativePipelineCacheByRenderPassSubpass)
        {
            count += entry.pipeline ? 1u : 0u;
        }
        return count;
    }

    void VKComputePipeline::init(VKDevice &device, const ComputePipelineDescriptor &descriptor)
    {
        GVM_REQUIRE(descriptor.layout != nullptr && descriptor.compute.module != nullptr,
            "VKComputePipeline::init requires a valid pipeline layout and compute shader.");
        const auto &pipelineLayout = static_cast<const VKPipelineLayout &>(*descriptor.layout);

        mDevice = &device;
        mDescriptor = descriptor;
        mLabelName = descriptor.label;
        mPipelineLayout = descriptor.layout;
        mComputeShader = descriptor.compute.module;

        const vk::PipelineShaderStageCreateInfo shaderStage{
            {}, vk::ShaderStageFlagBits::eCompute,
            static_cast<const VKShaderModule &>(*descriptor.compute.module).getNativeShaderModule(),
            descriptor.compute.entryPoint.c_str()};
        mPipeline = vkUnwrap(
            device.getNativeDevice().createComputePipelineUnique(
                device.getNativePipelineCache(), vk::ComputePipelineCreateInfo{{}, shaderStage, pipelineLayout.getNativePipelineLayout()}),
            "vkCreateComputePipelines");
        mDevice->setDebugObjectName(vk::ObjectType::ePipeline, reinterpret_cast<uint64_t>(static_cast<VkPipeline>(mPipeline.get())), mLabelName.c_str());
    }

    vk::Pipeline VKComputePipeline::getNativePipeline() const { return mPipeline.get(); }
    vk::PipelineLayout VKComputePipeline::getNativePipelineLayout() const { return static_cast<const VKPipelineLayout *>(mPipelineLayout.get())->getNativePipelineLayout(); }
    const PipelineLayout &VKComputePipeline::getPipelineLayoutHandle() const { return mPipelineLayout; }
    const ComputePipelineDescriptor &VKComputePipeline::getDescriptor() const { return mDescriptor; }
} // namespace GVM::RHI::Vulkan
