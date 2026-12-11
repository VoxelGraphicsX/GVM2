#include "GRenderTextureComponent.hpp"
#include <GVMRHI/Private/GEnumUtils.hpp>
#include <GVMRHI/Private/TextureCopyFootprint.hpp>
#include <EASTL/algorithm.h>
#include <algorithm>
#include <limits>

namespace GVM::Core
{
    namespace
    {
        void buildTextureMipUploadDescriptors(
            const GVM::RHI::Texture &targetTexture,
            const RenderSetTextureComponentTextureCopyCommand &cmd,
            const RHI::BufferRange &source,
            eastl::vector<RHI::TextureDataLayout> &outLayouts,
            eastl::vector<RHI::Extent3D> &outExtents)
        {
            const uint32_t mipCount = targetTexture->getMipLevelCount();
            GVM_REQUIRE(cmd.mipmapOffsetBytes.size() >= mipCount,
                "TextureComponent mip upload requires one byte offset per destination mip level.");
            const auto blockInfo = RHI::Private::getTextureBlockInfo(targetTexture->getFormat());
            outLayouts.resize(mipCount);
            outExtents.resize(mipCount);
            for (uint32_t level = 0u; level < mipCount; ++level)
            {
                const RHI::Extent3D size = {
                    .width = eastl::max(1u, targetTexture->getWidth() >> level),
                    .height = eastl::max(1u, targetTexture->getHeight() >> level),
                    .depth = 1u,
                };
                const uint32_t blocksX = static_cast<uint32_t>((uint64_t(size.width) + blockInfo.width - 1u) / blockInfo.width);
                const uint32_t blocksY = static_cast<uint32_t>((uint64_t(size.height) + blockInfo.height - 1u) / blockInfo.height);
                const uint64_t tightRowBytes = uint64_t(blocksX) * blockInfo.bytes;
                const uint64_t relativeOffset = cmd.mipmapOffsetBytes[level];
                GVM_REQUIRE(relativeOffset <= source.size && (tightRowBytes * uint64_t(blocksY)) <= source.size - relativeOffset,
                    "TextureComponent mip upload source range is smaller than the requested mip region.");
                const RHI::TextureDataLayout layout = {
                    .offset = source.offset + relativeOffset,
                    .bytesPerRow = static_cast<uint32_t>(tightRowBytes),
                    .rowsPerImage = blocksY,
                };
                (void)RHI::Private::computeTextureCopyFootprint(
                    "TextureComponent::appendTextureCopyBlitTask", targetTexture->getFormat(), layout, size, 1u);
                outLayouts[level] = layout;
                outExtents[level] = size;
            }
        }

        uint32_t getBindlessDescriptorCount(uint64_t maxTextureCount)
        {
            GVM_REQUIRE(maxTextureCount > 0u && maxTextureCount < static_cast<uint64_t>(std::numeric_limits<uint32_t>::max()),
                "TextureComponent requires 0 < maxTextureCount < UINT32_MAX.");
            return static_cast<uint32_t>(maxTextureCount + 1u);
        }

        uint64_t getPerEntityTextureIndexBytes()
        {
            return sizeof(RenderComponentIndex) * static_cast<uint64_t>(RenderTextureMaxTextureCountPerEntity);
        }

        RenderComponentIndexCopyInfo stageTextureIndexPage(
            RenderEntityIndex entity,
            const RenderComponentIndex (&indices)[RenderTextureMaxTextureCountPerEntity],
            StagingLinearAllocator &allocator)
        {
            RenderComponentIndexCopyInfo info{};
            info.GPUBufferDstOffset = static_cast<uint32_t>(entity * getPerEntityTextureIndexBytes());
            info.size = static_cast<uint32_t>(getPerEntityTextureIndexBytes());
            info.CPUDataSrcOffset = allocator.appendRaw(indices, info.size, alignof(RenderComponentIndex));
            return info;
        }
    } // namespace

    void TextureComponent::alloc(RenderEntityIndex entity, const RenderSetTextureComponentAllocInfo &allocInfo)
    {
        GVM_REQUIRE(allocInfo.textures.size() <= static_cast<size_t>(RenderTextureMaxTextureCountPerEntity),
            "TextureComponent supports at most 8 texture slots per entity.");
        eastl::vector<eastl::string> textureNames(allocInfo.textures.size());
        for (size_t textureIndex = 0u; textureIndex < allocInfo.textures.size(); ++textureIndex)
        {
            const auto &textureInfo = allocInfo.textures[textureIndex];
            GVM_REQUIRE(!textureInfo.textureName.empty(), "TextureComponent texture name cannot be empty.");
            RenderComponentIndex componentIndex = RenderComponentNullIndex;
            const auto existingIt = mTextureUseInfos.find(textureInfo.textureName);
            if (existingIt != mTextureUseInfos.end())
            {
                const auto &existingTex = mTextureSlots[existingIt->second.index].texture;
                const bool hasExplicitSpec = textureInfo.data != nullptr || textureInfo.width != 0u || textureInfo.height != 0u;
                if (hasExplicitSpec && !existingTex.isNull())
                {
                    GVM_REQUIRE(textureInfo.width == existingTex->getWidth() &&
                            textureInfo.height == existingTex->getHeight() &&
                            textureInfo.format == existingTex->getFormat(),
                        "TextureComponent received the same texture name with mismatched dimensions or format.");
                    GVM_REQUIRE(textureInfo.mipmapOffsetBytes.empty() ||
                            textureInfo.mipmapOffsetBytes.size() == existingTex->getMipLevelCount(),
                        "TextureComponent received the same texture name with a mismatched mip level count.");
                }
                existingIt->second.useCount++;
                componentIndex = existingIt->second.index;
            }
            else
            {
                componentIndex = mTextureLibFreeList.allocIndex();
                GVM_REQUIRE(componentIndex < mTextureSlots.size(),
                    "TextureComponent exhausted the configured bindless texture descriptor capacity.");
                GVM::RHI::Texture texture = createTexture(textureInfo);
                GVM::RHI::TextureView view = texture->createView();
                mTextureSlots[componentIndex] = TextureSlot{eastl::move(texture), eastl::move(view)};
                mTextureUseInfos.emplace(textureInfo.textureName, TextureUseInfo{.index = componentIndex, .useCount = 1});
                ++mTextureLibGenerationCounter;
            }
            mComponentIndex.write(
                entity * static_cast<uint64_t>(RenderTextureMaxTextureCountPerEntity) + textureIndex,
                componentIndex);
            textureNames[textureIndex] = textureInfo.textureName;
        }
        mEntities.write(entity, ComponentUseInfo{.textureNames = eastl::move(textureNames)});
        if (mComponentIndexBuffer != nullptr)
        {
            mComponentIndexBuffer->reserveGPUBytes((entity + 1u) * getPerEntityTextureIndexBytes());
        }
    }

    RenderComponentIndexCopyInfo TextureComponent::getComponentIndexAllocInfo(RenderEntityIndex entity, StagingLinearAllocator &allocator)
    {
        bool hasTextures = false;
        mEntities.withRead(entity, [&hasTextures](const ComponentUseInfo &useInfo)
        {
            hasTextures = !useInfo.textureNames.empty();
        });
        if (!hasTextures)
        {
            return {};
        }
        RenderComponentIndex componentIndices[RenderTextureMaxTextureCountPerEntity] = {};
        std::fill_n(componentIndices, RenderTextureMaxTextureCountPerEntity, RenderComponentNullIndex);
        mComponentIndex.copyRangeTo(
            entity * static_cast<uint64_t>(RenderTextureMaxTextureCountPerEntity),
            componentIndices,
            RenderTextureMaxTextureCountPerEntity);
        return stageTextureIndexPage(entity, componentIndices, allocator);
    }

    RenderComponentIndexCopyInfo TextureComponent::getComponentIndexRemoveInfo(
        RenderEntityIndex entity, StagingLinearAllocator &allocator)
    {
        if (!check(entity))
        {
            return {};
        }
        RenderComponentIndex componentIndices[RenderTextureMaxTextureCountPerEntity] = {};
        std::fill_n(componentIndices, RenderTextureMaxTextureCountPerEntity, RenderComponentNullIndex);
        return stageTextureIndexPage(entity, componentIndices, allocator);
    }

    uint64_t TextureComponent::getPerEntityComponentIndexStorageBytes() const
    {
        return getPerEntityTextureIndexBytes();
    }

    GVM::RHI::Texture TextureComponent::createTexture(const RenderSetTextureComponentTextureInfo &info) const
    {
        GVM_REQUIRE(!info.mipmapOffsetBytes.empty(),
            "TextureComponent::createTexture requires non-empty mipmapOffsetBytes.");
        GVM::RHI::TextureDescriptor desc = {};
        desc.label = info.textureName;
        desc.arrayLayerCount = 1u;
        desc.mipLevelCount = static_cast<uint32_t>(info.mipmapOffsetBytes.size());
        desc.size = {info.width, info.height, 1u};
        desc.dimension = GVM::RHI::TextureDimension::e2D;
        desc.format = info.format;
        desc.usage = GVM::RHI::TextureUsage::TextureBinding | GVM::RHI::TextureUsage::CopyDst;
        return mDevice->createTexture(desc);
    }

    void TextureComponent::appendTextureCopyBlitTask(
        const RenderSetTextureComponentTextureCopyCommand &cmd,
        eastl::vector<BlitPassTaskDescriptor> &blitTasks)
    {
        GVM_REQUIRE(!cmd.stagingBuffer.isNull() && !cmd.targetTexture.isNull(),
            "TextureComponent::appendTextureCopyBlitTask requires valid staging buffer and target texture.");
        (void)RenderSetUpdateDetail::validateTextureMipOffsets(
            cmd.format, cmd.width, cmd.height, cmd.copyByteSize, cmd.mipmapOffsetBytes);
        GVM::RHI::Texture targetTexture = cmd.targetTexture;
        const RHI::BufferRange source(cmd.stagingBuffer, cmd.stagingBufferOffset, cmd.copyByteSize);
        eastl::vector<RHI::TextureDataLayout> layouts;
        eastl::vector<RHI::Extent3D> extents;
        buildTextureMipUploadDescriptors(targetTexture, cmd, source, layouts, extents);

        BlitPassTaskDescriptor task;
        task.weight = Private::estimateTransferPassWeight(source.size);
        task.requiresMainQueue = RHI::Private::isDepthStencilFormat(targetTexture->getFormat());
        task.requiresComputeCapableQueue = true;
        task.resources.complete = true;
        task.resources.accesses = {
            Private::PassResourceAccess::buffer(source, false),
            Private::PassResourceAccess::textureRange(
                targetTexture.get(), true, 0u, static_cast<uint32_t>(layouts.size()), 0u, 1u, RHI::TextureAspect::All),
        };
        auto stagingBuffer = source.buffer;
        task.blitFn = [stagingBuffer = eastl::move(stagingBuffer),
                       destination = eastl::move(targetTexture),
                       layouts = eastl::move(layouts),
                       extents = eastl::move(extents)](GVM::RHI::BlitPassEncoder blit)
        {
            for (size_t level = 0u; level < layouts.size(); ++level)
            {
                blit->copyBufferToTexture(
                    {.layout = layouts[level], .buffer = stagingBuffer},
                    {.texture = destination, .mipLevel = static_cast<uint32_t>(level)},
                    extents[level]);
            }
        };
        blitTasks.push_back(eastl::move(task));
    }

    eastl::vector<uint64_t> TextureComponent::buildBindlessHandleTable() const
    {
        const uint32_t descriptorCount = getBindlessDescriptorCount(mMaxTextureCount);
        const uint64_t fallbackHandle = !mEmptyTexture.view.isNull() ? mEmptyTexture.view->getBindlessHandle() : 0u;
        eastl::vector<uint64_t> handles(descriptorCount, fallbackHandle);
        const size_t slotCount = eastl::min<size_t>(mTextureSlots.size(), static_cast<size_t>(mMaxTextureCount));
        for (size_t slotIndex = 0u; slotIndex < slotCount; ++slotIndex)
        {
            if (!mTextureSlots[slotIndex].view.isNull())
            {
                handles[slotIndex] = mTextureSlots[slotIndex].view->getBindlessHandle();
            }
        }
        handles[mMaxTextureCount] = fallbackHandle;
        return handles;
    }

    void TextureComponent::uploadBindlessHandleTableHost()
    {
        if (mDevice == nullptr || mMaxTextureCount == 0u ||
            (!mBindlessHandleBuffer.isNull() && mPublishedBindlessHandleGeneration == mTextureLibGenerationCounter))
        {
            return;
        }
        const eastl::vector<uint64_t> handles = buildBindlessHandleTable();
        mBindlessHandleBuffer = RenderSetUpdateDetail::createAndUploadStorageBufferHost(
            mDevice,
            mTextureComponentName + "_BindlessHandles_GEN_" + eastl::to_string(mTextureLibGenerationCounter),
            handles.data(),
            handles.size() * sizeof(uint64_t),
            sizeof(uint64_t));
        mPublishedBindlessHandleGeneration = mTextureLibGenerationCounter;
    }

    GVM::RHI::Buffer TextureComponent::getBindlessHandleBuffer() const
    {
        return mBindlessHandleBuffer;
    }

    GVM::RHI::Texture TextureComponent::getTextureByName(const eastl::string &textureName) const
    {
        const auto it = mTextureUseInfos.find(textureName);
        if (it == mTextureUseInfos.end() || it->second.index >= mTextureSlots.size())
        {
            return {};
        }
        return mTextureSlots[it->second.index].texture;
    }

    GVM::RHI::TextureView TextureComponent::getTextureViewAtSlot(size_t slotIndex) const
    {
        if (slotIndex < mTextureSlots.size())
        {
            return mTextureSlots[slotIndex].view;
        }
        return slotIndex == mTextureSlots.size() ? mEmptyTexture.view : GVM::RHI::TextureView{};
    }

    void TextureComponent::createFallbackEmptyTexture(const eastl::string &componentName)
    {
        GVM::RHI::TextureDescriptor desc = {};
        desc.label = componentName + "_EmptyTexture";
        desc.arrayLayerCount = 1u;
        desc.mipLevelCount = 1u;
        desc.size = {1u, 1u, 1u};
        desc.dimension = GVM::RHI::TextureDimension::e2D;
        desc.format = GVM::RHI::TextureFormat::RGBA8Unorm;
        desc.usage = GVM::RHI::TextureUsage::TextureBinding | GVM::RHI::TextureUsage::CopyDst;
        GVM::RHI::Texture emptyTex = mDevice->createTexture(desc);
        const uint8_t zeroPixel[4] = {0u, 0u, 0u, 0u};
        mDevice->getMainQueue()->writeTexture(
            {.texture = emptyTex, .mipLevel = 0u, .origin = {0u, 0u, 0u}},
            zeroPixel, sizeof(zeroPixel),
            {.offset = 0u, .bytesPerRow = sizeof(zeroPixel), .rowsPerImage = 1u},
            {1u, 1u, 1u});
        GVM::RHI::TextureView emptyView = emptyTex->createView();
        mEmptyTexture = TextureSlot{eastl::move(emptyTex), eastl::move(emptyView)};
    }

    void TextureComponent::create(GVM::RHI::Device device, const TextureComponentCreateInfo &info)
    {
        (void)getBindlessDescriptorCount(info.maxTextureCount);
        mDevice = device;
        mTextureComponentName = info.textureComponentName;
        mMaxTextureCount = info.maxTextureCount;

        createFallbackEmptyTexture(info.textureComponentName);
        mTextureSlots.assign(static_cast<size_t>(mMaxTextureCount), mEmptyTexture);

        const uint64_t indexGrowthBytes = getPerEntityTextureIndexBytes() * info.dataElementIncreamentCount;
        mComponentIndexBuffer = RenderSetUpdateDetail::createInitialGPUVector(
            device, info.textureComponentName + "_Index", GVM::RHI::BufferUsage::Storage, indexGrowthBytes, true, 0xFFu);

        mComponentIndex.create(
            {.dataName = info.textureComponentName + "_IndexData",
             .dataElementStorageSize = sizeof(RenderComponentIndex),
             .dataElementIncreamentCount = info.dataElementIncreamentCount * static_cast<uint64_t>(RenderTextureMaxTextureCountPerEntity)},
            RenderComponentNullIndex);
        mEntities.create(
            {.dataName = info.textureComponentName + "_mEntities",
             .dataElementStorageSize = sizeof(ComponentUseInfo),
             .dataElementIncreamentCount = info.dataElementIncreamentCount},
            {});
        ++mTextureLibGenerationCounter;
        uploadBindlessHandleTableHost();
    }

    GVM::RHI::Buffer TextureComponent::getComponentIndexBuffer() const
    {
        return mComponentIndexBuffer != nullptr ? mComponentIndexBuffer->gpuBuffer() : GVM::RHI::Buffer{};
    }

    uint64_t TextureComponent::getResourceGenerationCounter() const
    {
        return mTextureLibGenerationCounter;
    }

    uint64_t TextureComponent::getComponentIndexBufferGenerationCounter() const
    {
        return mComponentIndexBuffer != nullptr ? mComponentIndexBuffer->generation() : 0u;
    }

    GVM::RHI::BindGroupLayoutEntry TextureComponent::getBindGroupLayoutEntry() const
    {
        GVM::RHI::BindGroupLayoutEntry entry = {};
        entry.visibility = GVM::RHI::ShaderStage::Compute | GVM::RHI::ShaderStage::Vertex | GVM::RHI::ShaderStage::Fragment;
        entry.texture.sampleType = GVM::RHI::TextureSampleType::Float;
        entry.texture.viewDimension = GVM::RHI::TextureViewDimension::e2D;
        entry.maxCount = getBindlessDescriptorCount(mMaxTextureCount);
        return entry;
    }

    GVM::RHI::BindGroupEntry TextureComponent::getResourceBindGroupEntry() const
    {
        GVM::RHI::BindGroupEntry entry = {};
        eastl::vector<GVM::RHI::TextureView> textureViews;
        textureViews.reserve(mTextureSlots.size() + 1u);
        for (const auto &slot : mTextureSlots)
        {
            textureViews.push_back(slot.view);
        }
        textureViews.push_back(mEmptyTexture.view);
        entry.textureView = eastl::move(textureViews);
        return entry;
    }

    bool TextureComponent::needsStorageExpansion() const
    {
        return (mComponentIndexBuffer != nullptr && mComponentIndexBuffer->needsExpansion()) ||
            mBindlessHandleBuffer.isNull() ||
            mPublishedBindlessHandleGeneration != mTextureLibGenerationCounter;
    }

    eastl::shared_ptr<const eastl::vector<GVM::RHI::TextureView>> TextureComponent::getCachedLiveTextureViews() const
    {
        if (mCachedLiveTextureViews != nullptr && mCachedLiveTextureViewsGeneration == mTextureLibGenerationCounter)
        {
            return mCachedLiveTextureViews;
        }
        auto views = eastl::make_shared<eastl::vector<GVM::RHI::TextureView>>();
        views->reserve(mTextureUseInfos.size() + 1u);
        if (!mEmptyTexture.view.isNull())
        {
            views->push_back(mEmptyTexture.view);
        }
        for (const auto &[name, info] : mTextureUseInfos)
        {
            (void)name;
            if (info.index < mTextureSlots.size() && !mTextureSlots[info.index].view.isNull())
            {
                views->push_back(mTextureSlots[info.index].view);
            }
        }
        mCachedLiveTextureViews = eastl::move(views);
        mCachedLiveTextureViewsGeneration = mTextureLibGenerationCounter;
        return mCachedLiveTextureViews;
    }

    void TextureComponent::expandStorage(
        GVM::RHI::Device device,
        const GVM::RHI::Buffer &patternBuffer,
        eastl::vector<ComputePassTaskDescriptor> &computeTasks)
    {
        RenderSetUpdateDetail::expandGPUVectorForCompute(device, patternBuffer, mComponentIndexBuffer.get(), true, 0xFFu, computeTasks);
    }

    void TextureComponent::syncBindlessTable(
        GVM::RHI::Device device,
        eastl::vector<ComputePassTaskDescriptor> &computeTasks)
    {
        if (device == nullptr || mMaxTextureCount == 0u ||
            (!mBindlessHandleBuffer.isNull() && mPublishedBindlessHandleGeneration == mTextureLibGenerationCounter))
        {
            return;
        }
        const eastl::vector<uint64_t> handles = buildBindlessHandleTable();
        mBindlessHandleBuffer = RenderSetUpdateDetail::createStorageTableBuffer(
            device,
            mTextureComponentName + "_BindlessHandles_GEN_" + eastl::to_string(mTextureLibGenerationCounter),
            handles.size() * sizeof(uint64_t),
            sizeof(uint64_t));
        mPublishedBindlessHandleGeneration = mTextureLibGenerationCounter;
        RenderSetUpdateDetail::appendComputeUploadBytesTask(
            device,
            mTextureComponentName + "_BindlessHandlesStaging",
            handles.data(),
            handles.size() * sizeof(uint64_t),
            mBindlessHandleBuffer,
            computeTasks);
    }

    void TextureComponent::populateViewComponentData(Private::RenderSetViewComponentData &outData) const
    {
        outData.indexBuffer = mComponentIndexBuffer != nullptr ? mComponentIndexBuffer->gpuBuffer() : GVM::RHI::Buffer{};
        outData.bindlessHandleBuffer = mBindlessHandleBuffer;
        outData.liveTextureViews = getCachedLiveTextureViews();
    }

    uint64_t TextureComponent::getResourceElementCountForRenderSetAccessBounds() const
    {
        return getBindlessDescriptorCount(mMaxTextureCount);
    }

    uint64_t TextureComponent::getComponentIndexElementCountForRenderSetAccessBounds() const
    {
        return mComponentIndexBuffer != nullptr ? (mComponentIndexBuffer->gpuCapacityBytes() / sizeof(RenderComponentIndex)) : 0u;
    }

    bool TextureComponent::check(const eastl::string &textureName) const
    {
        return !textureName.empty() && mTextureUseInfos.find(textureName) != mTextureUseInfos.end();
    }

    bool TextureComponent::check(RenderEntityIndex entity) const
    {
        bool hasTextures = false;
        mEntities.withRead(entity, [&hasTextures](const ComponentUseInfo &info)
        {
            hasTextures = !info.textureNames.empty();
        });
        return hasTextures;
    }

    void TextureComponent::remove(RenderEntityIndex entity)
    {
        if (!mEntities.contains(entity))
        {
            return;
        }
        const auto componentInfo = mEntities.read(entity);
        for (size_t textureIndex = 0u; textureIndex < componentInfo.textureNames.size(); ++textureIndex)
        {
            auto textureUseInfoIt = mTextureUseInfos.find(componentInfo.textureNames[textureIndex]);
            if (textureUseInfoIt == mTextureUseInfos.end())
            {
                continue;
            }
            if (--textureUseInfoIt->second.useCount == 0)
            {
                const RenderComponentIndex freedSlot = textureUseInfoIt->second.index;
                if (freedSlot < mTextureSlots.size())
                {
                    mTextureSlots[freedSlot] = mEmptyTexture;
                }
                mTextureLibFreeList.collectIndex(freedSlot);
                mTextureUseInfos.erase(textureUseInfoIt);
                ++mTextureLibGenerationCounter;
            }
            mComponentIndex.write(
                entity * static_cast<uint64_t>(RenderTextureMaxTextureCountPerEntity) + textureIndex,
                RenderComponentNullIndex);
        }
        mEntities.write(entity, {});
    }

    void TextureComponent::destroy()
    {
        mBindlessHandleBuffer.reset();
        mPublishedBindlessHandleGeneration = 0u;
        mCachedLiveTextureViews.reset();
        mCachedLiveTextureViewsGeneration = 0u;
        mTextureSlots.clear();
        mEmptyTexture = {};
        mTextureUseInfos.clear();
        if (mComponentIndexBuffer != nullptr)
        {
            mComponentIndexBuffer->destroy();
            mComponentIndexBuffer.reset();
        }
        mComponentIndex.clear();
        mEntities.clear();
        mTextureLibFreeList.reset();
    }
} // namespace GVM::Core
