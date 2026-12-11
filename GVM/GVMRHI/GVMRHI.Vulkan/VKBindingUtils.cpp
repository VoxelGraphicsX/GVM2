#include "VKBindingUtils.hpp"

#include "VKBindGroup.hpp"
#include "VKBuffer.hpp"
#include "VKEnumUtils.hpp"
#include "VKTaskDependencyResolver.hpp"
#include "VKTexture.hpp"

#include <GVMRHI/Private/TextureViewResolution.hpp>

namespace GVM::RHI::Vulkan
{
    namespace
    {
        /** Compares already resolved view ranges after their parent texture and layout have matched. */
        bool haveSameTextureSubresources(const VKTextureView &left, const VKTextureView &right)
        {
            const auto &a = left.getDescriptor();
            const auto &b = right.getDescriptor();
            return a.aspect == b.aspect && a.baseMipLevel == b.baseMipLevel && a.mipLevelCount == b.mipLevelCount &&
                a.baseArrayLayer == b.baseArrayLayer && a.arrayLayerCount == b.arrayLayerCount;
        }

        /** Translates a storage read/write access mode into Vulkan synchronization2 access flags. */
        vk::AccessFlags2 translateStorageAccess(bool readOnly, bool writeOnly)
        {
            if (readOnly)
            {
                return vk::AccessFlagBits2::eShaderRead;
            }
            return writeOnly ? vk::AccessFlags2(vk::AccessFlagBits2::eShaderWrite) : (vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite);
        }

        /** Resolves the Vulkan synchronization2 access mask for a buffer binding layout. */
        vk::AccessFlags2 resolveBufferBindingAccess(const BufferBindingLayout &layout)
        {
            if (layout.type == BufferBindingType::Uniform)
            {
                return vk::AccessFlagBits2::eUniformRead;
            }
            if (layout.type == BufferBindingType::ReadOnlyStorage)
            {
                return vk::AccessFlagBits2::eShaderRead;
            }
            if (layout.type == BufferBindingType::Storage)
            {
                return translateStorageAccess(layout.access == StorageBufferAccess::ReadOnly, layout.access == StorageBufferAccess::WriteOnly);
            }
            GVM_FATAL("prepareBindGroupBindings encountered an unsupported buffer binding layout.");
        }

        /** Resolves the Vulkan synchronization2 access mask for a sampled or storage texture layout entry. */
        vk::AccessFlags2 resolveTextureBindingAccess(const BindGroupLayoutEntry &entry)
        {
            return entry.storageTexture.access == StorageTextureAccess::Undefined
                ? vk::AccessFlags2(vk::AccessFlagBits2::eShaderRead)
                : translateStorageAccess(entry.storageTexture.access == StorageTextureAccess::ReadOnly, entry.storageTexture.access == StorageTextureAccess::WriteOnly);
        }

        /** Returns a diagnostic label for a bind group pointer. */
        eastl::string describeBindGroupLabel(const VKBindGroup *bg)
        {
            return bg == nullptr ? eastl::string("<null>") : (bg->getLabelName().empty() ? eastl::string("<unnamed>") : eastl::string(bg->getLabelName().c_str()));
        }

        /** Inserts or merges one texture subresource sync request into the deduplicated batch list. */
        void appendOrMergeTextureSyncRequest(
            eastl::unordered_multimap<VKTexture *, size_t> &indexMap,
            eastl::vector<VKTaskDependencyResolver::TextureSubresourceSyncRequest> &requests,
            VKTexture *texture, const VKTaskDependencyResolver::TextureSubresourceSyncRequest &incoming)
        {
            const auto [beginIt, endIt] = indexMap.equal_range(texture);
            for (auto it = beginIt; it != endIt; ++it)
            {
                auto &existing = requests[it->second];
                if (haveSameTextureSubresources(*existing.view, *incoming.view) && existing.layout == incoming.layout)
                {
                    mergeTextureSyncRequest(existing, incoming);
                    return;
                }
            }
            indexMap.emplace(texture, requests.size());
            requests.push_back(incoming);
        }
    } // namespace

    void mergeTextureSyncRequest(
        VKTaskDependencyResolver::TextureSubresourceSyncRequest &target,
        const VKTaskDependencyResolver::TextureSubresourceSyncRequest &incoming) noexcept
    {
        target.stages |= incoming.stages;
        target.accesses |= incoming.accesses;
    }

    PreparedBindGroupBindings prepareBindGroupBindings(
        vk::CommandBuffer commandBuffer, VKTaskDependencyResolver &stateTracker,
        const eastl::vector<const VKBindGroup *> &bindGroups, vk::PipelineStageFlags2 allowedStages,
        BindGroupPrepareCache *prepareCache,
        eastl::span<const VKTaskDependencyResolver::TextureSubresourceSyncRequest> argumentTextures,
        eastl::span<const VKTaskDependencyResolver::BufferRangeSyncRequest> bufferSyncRequests)
    {
        eastl::vector<VKTaskDependencyResolver::BufferRangeSyncRequest> mergedBuffers(bufferSyncRequests.begin(), bufferSyncRequests.end());
        PreparedBindGroupBindings prepared;
        prepared.reserve(bindGroups.size());
        eastl::unordered_multimap<VKTexture *, size_t> textureIndices;
        eastl::vector<VKTaskDependencyResolver::TextureSubresourceSyncRequest> textureRequests;
        vk::PipelineStageFlags2 allowed = allowedStages;
        if ((allowedStages & vk::PipelineStageFlagBits2::eAllGraphics) != vk::PipelineStageFlags2{})
        {
            allowed |= vk::PipelineStageFlagBits2::eVertexShader | vk::PipelineStageFlagBits2::eTessellationControlShader |
                vk::PipelineStageFlagBits2::eTessellationEvaluationShader | vk::PipelineStageFlagBits2::eGeometryShader |
                vk::PipelineStageFlagBits2::eFragmentShader;
        }

        for (const VKBindGroup *bg : bindGroups)
        {
            if (bg == nullptr || prepared.find(bg) != prepared.end())
            {
                continue;
            }
            for (const VKBindGroup::ResolvedBinding &binding : bg->getResolvedBindings())
            {
                const vk::PipelineStageFlags2 stages = translateShaderStagesToPipelineStages(binding.layoutEntry.visibility) & allowed;
                if (stages == vk::PipelineStageFlags2{})
                {
                    continue;
                }
                if (!binding.descriptorEntry.buffer.empty())
                {
                    const vk::AccessFlags2 access = resolveBufferBindingAccess(binding.layoutEntry.buffer);
                    for (const BufferRange &range : binding.descriptorEntry.buffer)
                    {
                        auto *buffer = static_cast<VKBuffer *>(range.buffer.get());
                        GVM_REQUIRE(buffer != nullptr && !buffer->isDestroyed() && buffer->getNativeBuffer() != vk::Buffer{},
                            "prepareBindGroupBindings encountered a null or destroyed Vulkan buffer.");
                        mergedBuffers.push_back({buffer, range.offset, range.size, stages, access});
                    }
                    continue;
                }
                const vk::ImageLayout layout = binding.layoutEntry.storageTexture.access != StorageTextureAccess::Undefined
                    ? vk::ImageLayout::eGeneral : vk::ImageLayout::eShaderReadOnlyOptimal;
                const vk::AccessFlags2 access = resolveTextureBindingAccess(binding.layoutEntry);
                for (const TextureView &viewHandle : binding.descriptorEntry.textureView)
                {
                    auto *view = static_cast<VKTextureView *>(viewHandle.get());
                    if (view != nullptr && view->getTexture() != nullptr)
                    {
                        appendOrMergeTextureSyncRequest(textureIndices, textureRequests, view->getTexture(), {view, layout, stages, access});
                    }
                }
            }
            prepared.emplace(bg, PreparedBindGroupBinding{.prepared = true});
        }

        for (const auto &use : argumentTextures)
        {
            if (const auto stages = use.stages & allowed)
            {
                appendOrMergeTextureSyncRequest(textureIndices, textureRequests, use.view->getTexture(), {use.view, use.layout, stages, use.accesses});
            }
        }
        if (prepareCache != nullptr)
        {
            prepareCache->bufferCount = mergedBuffers.size();
            prepareCache->textureCount = textureRequests.size();
        }
        stateTracker.synchronizeBufferRanges(commandBuffer, {mergedBuffers.data(), mergedBuffers.size()});
        stateTracker.synchronizeTextureViews(commandBuffer, eastl::move(textureRequests));
        return prepared;
    }

    bool areDescriptorBindingStatesEquivalent(const DescriptorBindingState &lhs, const DescriptorBindingState &rhs) noexcept
    {
        return lhs.group == rhs.group && lhs.layout == rhs.layout &&
            lhs.descriptorSet == rhs.descriptorSet && lhs.descriptorSetOverride == rhs.descriptorSetOverride;
    }

    bool isDescriptorBindingStateCompatibleWithPipelineLayout(
        const DescriptorBindingState &state, const VKPipelineLayout *pipelineLayout, uint32_t groupIndex) noexcept
    {
        if (pipelineLayout == nullptr || groupIndex >= pipelineLayout->getBindGroupLayoutCount() ||
            (!state.descriptorSetOverride && state.group == nullptr))
        {
            return false;
        }
        const BindGroupLayout &layoutHandle = state.descriptorSetOverride
            ? state.layout
            : (state.group != nullptr ? static_cast<const VKBindGroup &>(*state.group).getLayoutHandle() : state.layout);
        return layoutHandle != nullptr && pipelineLayout->getBindGroupLayoutHandle(groupIndex).get() == layoutHandle.get();
    }

    void bindDescriptorBindingStateIfNeeded(
        vk::CommandBuffer commandBuffer, vk::PipelineBindPoint bindPoint, vk::PipelineLayout nativePipelineLayout,
        const VKPipelineLayout *pipelineLayout, uint32_t groupIndex,
        const DescriptorBindingState &desiredState, DescriptorBindingTable &nativeBoundDescriptorBindings)
    {
        if (!isDescriptorBindingStateCompatibleWithPipelineLayout(desiredState, pipelineLayout, groupIndex))
        {
            clearDescriptorBinding(nativeBoundDescriptorBindings, groupIndex);
            return;
        }
        bindCompatibleDescriptorBindingStateIfNeeded(
            commandBuffer, bindPoint, nativePipelineLayout, groupIndex, desiredState, nativeBoundDescriptorBindings);
    }

    void bindCompatibleDescriptorBindingStateIfNeeded(
        vk::CommandBuffer commandBuffer, vk::PipelineBindPoint bindPoint, vk::PipelineLayout nativePipelineLayout,
        uint32_t groupIndex, const DescriptorBindingState &desiredState, DescriptorBindingTable &nativeBoundDescriptorBindings)
    {
        const DescriptorBindingState *bound = getDescriptorBinding(nativeBoundDescriptorBindings, groupIndex);
        if (bound != nullptr && areDescriptorBindingStatesEquivalent(*bound, desiredState))
        {
            return;
        }
        const vk::DescriptorSet set = desiredState.descriptorSetOverride
            ? desiredState.descriptorSet : static_cast<const VKBindGroup &>(*desiredState.group).getNativeDescriptorSet();
        bindDescriptorSet(commandBuffer, bindPoint, nativePipelineLayout, set, groupIndex);
        setDescriptorBinding(nativeBoundDescriptorBindings, groupIndex, desiredState);
    }

    void bindDescriptorSet(vk::CommandBuffer commandBuffer, vk::PipelineBindPoint bindPoint, vk::PipelineLayout pipelineLayout, vk::DescriptorSet descriptorSet, uint32_t groupIndex)
    {
        commandBuffer.bindDescriptorSets(bindPoint, pipelineLayout, groupIndex, descriptorSet, {});
    }
} // namespace GVM::RHI::Vulkan
