#include "GRenderSet.hpp"
#include <GVMRHI/GVMCpuProbe.hpp>
#include <GVMRHI/GVMLogging.hpp>
#include <EASTL/algorithm.h>
#include <EASTL/make_intrusive.h>
#include <EASTL/numeric_limits.h>
#include <cstdint>
#include <cstring>

namespace GVM::Core
{
    namespace
    {
        constexpr eastl::string_view RenderSetLogCategory = "gvmcore.render_set";
        constexpr uint64_t kDefaultRenderSetGPUStorageIncrementCount = 10000u;

        template <typename T>
        void atomicUpdateMax(std::atomic<T> &maxValue, T newValue)
        {
            T previousValue = maxValue.load(std::memory_order_relaxed);
            while (previousValue < newValue && !maxValue.compare_exchange_weak(previousValue, newValue, std::memory_order_relaxed))
            {
            }
        }

        bool isRenderEntityAlive(const RenderEntityInfo &info)
        {
            return info.instanceCount != RenderComponentNullIndex &&
                info.entityVersion != RenderComponentNullIndex &&
                info.cmdParamsOffset != RenderComponentNullIndex;
        }

        RenderEntityInfo makeGpuDeadRenderEntityInfo()
        {
            return RenderEntityInfo{
                .indexCount = 0u,
                .instanceCount = 0u,
                .firstIndex = 0u,
                .vertexOffset = 0u,
                .globalInstanceBase = 0u,
                .vertexCount = 0u,
                .entityVersion = RenderComponentNullIndex,
                .cmdParamsOffset = 0u,
            };
        }

        uint32_t getPreviousEntityVersion(const ProgressiveData<RenderEntityInfo> &entityInfos, RenderEntityIndex entity)
        {
            if (!entityInfos.contains(entity))
            {
                return 0u;
            }
            const auto info = entityInfos.read(entity);
            return info.entityVersion == RenderComponentNullIndex ? 0u : info.entityVersion;
        }

        uint32_t inferElementCountFromStorageBytes(uint64_t storageBytes, uint64_t elementStorageBytes)
        {
            GVM_REQUIRE(elementStorageBytes != 0u,
                "RenderSet cannot infer element count from a component with zero element storage size.");
            GVM_REQUIRE((storageBytes % elementStorageBytes) == 0u,
                "RenderSet cannot infer vertex/index count from a byte size that is not a multiple of the element size.");
            return static_cast<uint32_t>(storageBytes / elementStorageBytes);
        }

        uint32_t narrowCountToUint32(uint64_t value, const char *what)
        {
            GVM_REQUIRE(value <= static_cast<uint64_t>(eastl::numeric_limits<uint32_t>::max()), what);
            return static_cast<uint32_t>(value);
        }

        size_t getComponentNameIndex(RenderComponentHandle handle, size_t componentCount)
        {
            GVM_REQUIRE(handle != 0u && static_cast<size_t>(handle - 1u) < componentCount,
                "RenderSet component handle is out of range.");
            return static_cast<size_t>(handle - 1u);
        }

        template <class T, RenderComponentType ExpectedType>
        eastl::intrusive_ptr<T> castRenderComponent(const eastl::intrusive_ptr<IRenderComponent> &component, const char *msg)
        {
            GVM_REQUIRE(component != nullptr && component->getComponentType() == ExpectedType, msg);
            return eastl::intrusive_ptr<T>(static_cast<T *>(component.get()));
        }

        const eastl::intrusive_ptr<IRenderComponent> &findComponentByName(
            const eastl::unordered_map<eastl::string, eastl::intrusive_ptr<IRenderComponent>> &componentMap,
            const eastl::string &name)
        {
            const auto it = componentMap.find(name);
            GVM_REQUIRE(it != componentMap.end(), "RenderSet component name not found.");
            return it->second;
        }

        RenderComponentIndexCopyInfo stageEntityInfoCopy(
            RenderEntityIndex entity,
            const RenderEntityInfo &entityInfo,
            StagingLinearAllocator &allocator)
        {
            RenderComponentIndexCopyInfo info{};
            info.GPUBufferDstOffset = entity * sizeof(RenderEntityInfo);
            info.size = sizeof(RenderEntityInfo);
            info.CPUDataSrcOffset = allocator.appendRaw(&entityInfo, info.size, alignof(RenderEntityInfo));
            return info;
        }

        void destroyEncoders(eastl::vector<RenderSetCommandEncoder> &encoders)
        {
            for (auto &encoder : encoders)
            {
                if (encoder != nullptr)
                {
                    encoder->destroy();
                }
            }
        }
    } // namespace

    RenderSet::RenderSet() = default;
    RenderSet::~RenderSet()
    {
        if (!mDestroyed.load(std::memory_order_acquire))
        {
            destroy();
        }
        else
        {
            GVM_REQUIRE(mLiveEncoderCount.load(std::memory_order_acquire) == 0u,
                "RenderSet destroyed while unsubmitted RenderSetCommandEncoder instances are still alive.");
        }
    }

    eastl::shared_ptr<const Private::RenderSetViewData> RenderSet::buildViewDataUnlocked(uint32_t publishableCMDParamsCount) const
    {
        auto viewData = eastl::make_shared<Private::RenderSetViewData>();
        viewData->device = mDevice;
        viewData->ownerAlive = mAliveFlag;
        const uint32_t currentPublished = mMaxCMDParamsCounterThreadSafe.load(std::memory_order_relaxed);
        viewData->generation = mViewGeneration;
        viewData->cmdParamsCount = eastl::max(currentPublished, publishableCMDParamsCount);
        viewData->maxEntityCount = static_cast<int>(mMaxEntityCounter.load(std::memory_order_relaxed));
        viewData->indexFormat = mIndexFormat;
        viewData->accessBoundsBuffer = mAccessBoundDataBuffer;
        viewData->entityInfoBuffer = mRenderEntityInfoBuffer != nullptr ? mRenderEntityInfoBuffer->gpuBuffer() : GVM::RHI::Buffer{};
        viewData->cmdParamsBuffer = mRenderEntityCMDParamsBuffer != nullptr ? mRenderEntityCMDParamsBuffer->gpuBuffer() : GVM::RHI::Buffer{};

        const size_t componentCount = mComponentsByIndex.size();
        viewData->components.resize(componentCount);
        for (size_t componentIndex = 0u; componentIndex < componentCount; ++componentIndex)
        {
            mComponentsByIndex[componentIndex]->populateViewComponentData(viewData->components[componentIndex]);
            if (componentIndex == mVertexComponentIndex)
            {
                viewData->vertexBuffer = viewData->components[componentIndex].dataBuffer;
            }
            if (componentIndex == mIndexComponentIndex)
            {
                viewData->indexBuffer = viewData->components[componentIndex].dataBuffer;
            }
        }
        viewData->rebuildCachedReadAccesses();
        return viewData;
    }

    void RenderSet::ensureBindGroupLayoutUnlocked() const
    {
        if (mBindGroupLayout != nullptr || mDestroyed || mDevice == nullptr)
        {
            return;
        }
        eastl::vector<GVM::RHI::BindGroupLayoutEntry> layoutEntries;
        uint32_t bindingIndex = 0u;
        RenderSetUpdateDetail::appendReadOnlyStorageLayoutEntry(layoutEntries, bindingIndex);
        for (const auto &component : mComponentsByIndex)
        {
            component->appendBindGroupLayoutEntries(layoutEntries, bindingIndex);
        }
        RenderSetUpdateDetail::appendReadOnlyStorageLayoutEntry(layoutEntries, bindingIndex);
        RenderSetUpdateDetail::appendReadOnlyStorageLayoutEntry(layoutEntries, bindingIndex);

        GVM::RHI::BindGroupLayoutDescriptor layoutDescriptor;
        layoutDescriptor.label = "RenderSetBindGroupLayout";
        layoutDescriptor.entries = eastl::move(layoutEntries);
        mBindGroupLayout = mDevice->createBindGroupLayout(layoutDescriptor);
    }

    void RenderSet::updateBindGroup()
    {
        ensureBindGroupLayoutUnlocked();
        eastl::vector<GVM::RHI::BindGroupEntry> bindGroupEntries;
        uint32_t bindingIndex = 0u;
        RenderSetUpdateDetail::appendBufferBindGroupEntry(bindGroupEntries, bindingIndex, mAccessBoundDataBuffer);
        for (const auto &component : mComponentsByIndex)
        {
            component->appendBindGroupEntries(bindGroupEntries, bindingIndex);
        }
        RenderSetUpdateDetail::appendBufferBindGroupEntry(bindGroupEntries, bindingIndex, getRenderEntityInfoBufferUnlocked());
        RenderSetUpdateDetail::appendBufferBindGroupEntry(bindGroupEntries, bindingIndex, getRenderEntityCMDParamsBufferUnlocked());

        GVM::RHI::BindGroupDescriptor bindGroupDescriptor;
        bindGroupDescriptor.label = "RenderSetBindGroup";
        bindGroupDescriptor.layout = mBindGroupLayout;
        bindGroupDescriptor.entries = bindGroupEntries;
        mBindGroup = mDevice->createBindGroup(bindGroupDescriptor);
    }

    eastl::vector<RenderSetAccessBoundData> RenderSet::buildAccessBoundDataUnlocked() const
    {
        const size_t componentCount = mComponentsByIndex.size();
        eastl::vector<RenderSetAccessBoundData> accessBounds(componentCount + 1u);
        const uint64_t entityInfoBytes = mRenderEntityInfoBuffer != nullptr ? mRenderEntityInfoBuffer->gpuCapacityBytes() : 0u;
        const uint64_t cmdParamsBytes = mRenderEntityCMDParamsBuffer != nullptr ? mRenderEntityCMDParamsBuffer->gpuCapacityBytes() : 0u;
        accessBounds[0].componentIndexCount = narrowCountToUint32(entityInfoBytes / sizeof(RenderEntityInfo), "RenderSet entity info count overflow.");
        accessBounds[0].resourceCount = narrowCountToUint32(cmdParamsBytes / sizeof(RenderEntityCMDParam), "RenderSet cmd params count overflow.");

        for (size_t componentIndex = 0u; componentIndex < componentCount; ++componentIndex)
        {
            const auto &component = mComponentsByIndex[componentIndex];
            accessBounds[componentIndex + 1u].componentIndexCount = narrowCountToUint32(
                component->getComponentIndexElementCountForRenderSetAccessBounds(), "RenderSet component index count overflow.");
            accessBounds[componentIndex + 1u].resourceCount = narrowCountToUint32(
                component->getResourceElementCountForRenderSetAccessBounds(), "RenderSet component resource count overflow.");
        }
        return accessBounds;
    }

    void RenderSet::updateRenderSetAccessBoundData()
    {
        if (mDevice == nullptr)
        {
            return;
        }
        const eastl::vector<RenderSetAccessBoundData> accessBounds = buildAccessBoundDataUnlocked();
        if (!mAccessBoundDataBuffer.isNull() && accessBounds == mLastPublishedAccessBounds)
        {
            return;
        }
        mAccessBoundDataBuffer = RenderSetUpdateDetail::createAndUploadStorageBufferHost(
            mDevice,
            mRenderSetName + "_AccessBoundData_GEN_" + eastl::to_string(mAccessBoundGeneration + 1u),
            accessBounds.data(),
            accessBounds.size() * sizeof(RenderSetAccessBoundData),
            sizeof(RenderSetAccessBoundData));
        mLastPublishedAccessBounds = accessBounds;
        ++mAccessBoundGeneration;
    }

    bool RenderSet::hasGenerationChangesUnlocked() const
    {
        for (size_t componentIndex = 0u; componentIndex < mComponentsByIndex.size(); ++componentIndex)
        {
            const auto &prev = mComponentGenerations[componentIndex];
            const auto gen = mComponentsByIndex[componentIndex]->getBindGroupGeneration();
            if (gen.componentIndex != prev.componentIndex || gen.resource != prev.resource)
            {
                return true;
            }
        }
        const uint64_t entityGen = mRenderEntityInfoBuffer != nullptr ? mRenderEntityInfoBuffer->generation() : 0u;
        const uint64_t cmdGen = mRenderEntityCMDParamsBuffer != nullptr ? mRenderEntityCMDParamsBuffer->generation() : 0u;
        return entityGen != mRenderEntityInfoBufferGenerationCount ||
            cmdGen != mRenderEntityCMDParamsBufferGenerationCount ||
            mAccessBoundGeneration != mRecordedAccessBoundGeneration;
    }

    void RenderSet::recordGenerationSnapshotUnlocked()
    {
        mComponentGenerations.resize(mComponentsByIndex.size());
        for (size_t componentIndex = 0u; componentIndex < mComponentsByIndex.size(); ++componentIndex)
        {
            const auto gen = mComponentsByIndex[componentIndex]->getBindGroupGeneration();
            mComponentGenerations[componentIndex] = {.resource = gen.resource, .componentIndex = gen.componentIndex};
        }
        mRenderEntityInfoBufferGenerationCount = mRenderEntityInfoBuffer != nullptr ? mRenderEntityInfoBuffer->generation() : 0u;
        mRenderEntityCMDParamsBufferGenerationCount = mRenderEntityCMDParamsBuffer != nullptr ? mRenderEntityCMDParamsBuffer->generation() : 0u;
        mRecordedAccessBoundGeneration = mAccessBoundGeneration;
    }

    RenderComponentIndexCopyInfo RenderSet::getRenderEntityInfoAllocInfo(RenderEntityIndex entity, StagingLinearAllocator &allocator)
    {
        std::lock_guard<std::mutex> dataLock(mCommandMTX);
        if (!mRenderEntityInfos.contains(entity))
        {
            return {};
        }
        return stageEntityInfoCopy(entity, mRenderEntityInfos.read(entity), allocator);
    }

    RenderComponentIndexCopyInfo RenderSet::stageEntityCmdParamsCopyUnlocked(
        RenderEntityIndex entity,
        StagingLinearAllocator &allocator,
        bool zeroFill) const
    {
        if (!mRenderEntityInfos.contains(entity))
        {
            return {};
        }
        const auto entityInfo = mRenderEntityInfos.read(entity);
        if (!isRenderEntityAlive(entityInfo))
        {
            return {};
        }
        RenderComponentIndexCopyInfo info{};
        info.GPUBufferDstOffset = entityInfo.cmdParamsOffset * sizeof(RenderEntityCMDParam);
        info.size = entityInfo.instanceCount * sizeof(RenderEntityCMDParam);
        info.CPUDataSrcOffset = allocator.appendUninitialized(info.size, alignof(RenderEntityCMDParam));
        auto *dst = reinterpret_cast<RenderEntityCMDParam *>(allocator.mutableData() + info.CPUDataSrcOffset);
        if (zeroFill)
        {
            std::fill_n(dst, entityInfo.instanceCount, RenderEntityCMDParam{});
        }
        else
        {
            mRenderEntityCMDParamsInfos.copyRangeTo(entityInfo.cmdParamsOffset, dst, entityInfo.instanceCount);
        }
        return info;
    }

    RenderComponentIndexCopyInfo RenderSet::getRenderEntityCMDParamsAllocInfo(RenderEntityIndex entity, StagingLinearAllocator &allocator)
    {
        std::lock_guard<std::mutex> dataLock(mCommandMTX);
        return stageEntityCmdParamsCopyUnlocked(entity, allocator, false);
    }

    void RenderSet::initializeMetadataBuffers(GVM::RHI::Device device)
    {
        const uint64_t progressiveIncrement = ProgressiveDataCreateInfo{}.dataElementIncreamentCount;
        mRenderEntityInfos.create(
            {.dataName = "mRenderEntityInfos", .dataElementStorageSize = sizeof(RenderEntityInfo), .dataElementIncreamentCount = progressiveIncrement},
            {});
        mRenderEntityInfoBuffer = RenderSetUpdateDetail::createInitialGPUVector(
            device, "mRenderEntityInfoBuffer", GVM::RHI::BufferUsage::Indirect,
            sizeof(RenderEntityInfo) * kDefaultRenderSetGPUStorageIncrementCount, true, 0u);

        mRenderEntityCMDParamsInfos.create(
            {.dataName = "mRenderEntityCMDParamsInfos", .dataElementStorageSize = sizeof(RenderEntityCMDParam), .dataElementIncreamentCount = progressiveIncrement},
            {});
        mRenderEntityCMDParamsBuffer = RenderSetUpdateDetail::createInitialGPUVector(
            device, "mRenderEntityCMDParamsBuffer", GVM::RHI::BufferUsage::Storage,
            sizeof(RenderEntityCMDParam) * kDefaultRenderSetGPUStorageIncrementCount, true, 0xFFu);
    }

    void RenderSet::createBufferComponent(
        GVM::RHI::Device device,
        const RenderComponentCreateInfo &info,
        uint64_t incrementCount)
    {
        auto bufferComponent = eastl::make_intrusive<BufferComponent>();
        BufferComponentCreateInfo createInfo = {};
        createInfo.bufferComponentName = info.componentName;
        createInfo.dataElementStorageSize = info.dataElementStorageSize;
        createInfo.dataElementIncreamentCount = incrementCount;
        if (info.componentName == mVertexComponentName)
        {
            createInfo.dataElementCountInBlock = RenderComponentVertexBufferSizeAlign;
            createInfo.bufferUsage |= GVM::RHI::BufferUsage::Vertex;
        }
        if (info.componentName == mIndexComponentName)
        {
            GVM_REQUIRE(info.dataElementStorageSize == sizeof(uint16_t) || info.dataElementStorageSize == sizeof(uint32_t),
                "RenderSet index component must use 16-bit or 32-bit integer elements.");
            mIndexFormat = info.dataElementStorageSize == sizeof(uint16_t)
                ? GVM::RHI::IndexFormat::Uint16
                : GVM::RHI::IndexFormat::Uint32;
            createInfo.dataElementCountInBlock = RenderComponentIndexBufferSizeAlign;
            createInfo.bufferUsage |= GVM::RHI::BufferUsage::Index;
        }
        bufferComponent->create(device, createInfo);
        mComponentMap.emplace(info.componentName, bufferComponent);
    }

    void RenderSet::createTextureComponent(
        GVM::RHI::Device device,
        const RenderComponentCreateInfo &info,
        uint64_t incrementCount)
    {
        GVM_REQUIRE(info.componentName != mIndexComponentName, "RenderSet index component must be a BufferComponent.");
        auto textureComponent = eastl::make_intrusive<TextureComponent>();
        textureComponent->create(device, TextureComponentCreateInfo{
            .textureComponentName = info.componentName,
            .dataElementIncreamentCount = incrementCount,
            .maxTextureCount = info.maxResourceCount,
        });
        mComponentMap.emplace(info.componentName, textureComponent);
    }

    void RenderSet::registerComponents(GVM::RHI::Device device, const RenderSetCreateInfo &createInfo)
    {
        const uint64_t bufferIncrement = BufferComponentCreateInfo{}.dataElementIncreamentCount;
        const uint64_t textureIncrement = TextureComponentCreateInfo{}.dataElementIncreamentCount;
        for (const auto &[index, info] : createInfo.componentInfos)
        {
            (void)index;
            if (info.type == RenderComponentType::BufferComponent)
            {
                createBufferComponent(device, info, bufferIncrement);
            }
            else
            {
                GVM_REQUIRE(info.type == RenderComponentType::TextureComponent, "RenderSet received an unknown RenderComponentType.");
                createTextureComponent(device, info, textureIncrement);
            }
        }
        GVM_REQUIRE(mIndexComponentName.empty() || mComponentMap.find(mIndexComponentName) != mComponentMap.end(),
            "RenderSet indexComponentName does not match any registered component.");
        mComponentsByIndex.clear();
        mComponentsByIndex.reserve(mComponentNameList.size());
        mVertexComponentIndex = SIZE_MAX;
        mIndexComponentIndex = SIZE_MAX;
        for (size_t componentIndex = 0u; componentIndex < mComponentNameList.size(); ++componentIndex)
        {
            const eastl::string &name = mComponentNameList[componentIndex];
            mComponentsByIndex.push_back(findComponentByName(mComponentMap, name));
            if (name == mVertexComponentName)
            {
                mVertexComponentIndex = componentIndex;
            }
            if (name == mIndexComponentName)
            {
                mIndexComponentIndex = componentIndex;
            }
        }
    }

    void RenderSet::create(GVM::RHI::Device device, const RenderSetCreateInfo &createInfo)
    {
        GVMCpuProbeScopeDetail(
            device, RenderSetLogCategory, "RenderSet::create",
            "name={} component_count={}", createInfo.renderSetName.c_str(), createInfo.componentInfos.size());
        mDevice = device;
        mLogger = device != nullptr ? device->getLogger() : GVM::RHI::Logger{};
        mRenderSetName = createInfo.renderSetName;
        mComponentNameList = createInfo.componentNameList;
        mDestroyed.store(false, std::memory_order_release);
        mAliveFlag = eastl::make_shared<std::atomic<bool>>(true);
        mViewGeneration = 1u;
        mLastPublishedAccessBounds.clear();
        mAccessBoundGeneration = 0u;
        mRecordedAccessBoundGeneration = 0u;
        mPatternBuffer = RenderSetUpdateDetail::createFillPatternBuffer(mDevice, mRenderSetName + "_FillPattern");
        mVertexComponentName = createInfo.vertexComponentName;
        mIndexComponentName = createInfo.indexComponentName;
        mAccessBoundDataBuffer.reset();
        mIndexFormat = GVM::RHI::IndexFormat::Uint32;

        initializeMetadataBuffers(device);
        registerComponents(device, createInfo);
        updateRenderSetAccessBoundData();
        recordGenerationSnapshotUnlocked();

        const GVM::RHI::Submission initSubmission = mDevice->getMainQueue()->submit({}, {});
        if (initSubmission.isValid())
        {
            initSubmission.wait();
        }
        mPublishedView = buildViewDataUnlocked(0u);
    }

    void RenderSet::allocEntityBufferComponentsUnlocked(
        RenderEntityIndex entity,
        const RenderSetAllocInfo &info,
        RenderEntityInfo &entityInfo,
        uint32_t &vertexCount,
        uint32_t &indexCount)
    {
        auto inferCount = [](const eastl::intrusive_ptr<BufferComponent> &component, const RenderSetBufferComponentAllocInfo &bufferInfo)
        {
            const uint64_t storageBytes = bufferInfo.bufferName.empty()
                ? bufferInfo.dataStorageSize
                : component->getComponentStorageByteByName(bufferInfo.bufferName);
            return inferElementCountFromStorageBytes(storageBytes, component->getComponentElementStorageBytes());
        };
        for (const auto &bufferInfo : info.bufferInfos)
        {
            auto component = getBufferComponentByHandleUnlocked(bufferInfo.bufferComponentHandle);
            const RenderComponentIndex componentIndex = component->alloc(
                entity, bufferInfo.bufferName, bufferInfo.dataStorageSize, bufferInfo.instanceCount);
            if (component->getComponentName() == mVertexComponentName)
            {
                entityInfo.vertexOffset = componentIndex;
                if (vertexCount == 0u)
                {
                    vertexCount = inferCount(component, bufferInfo);
                }
            }
            else if (component->getComponentName() == mIndexComponentName)
            {
                entityInfo.firstIndex = componentIndex;
                if (indexCount == 0u)
                {
                    indexCount = inferCount(component, bufferInfo);
                }
            }
        }
    }

    void RenderSet::allocEntityCmdParamsUnlocked(
        RenderEntityIndex entity,
        uint32_t instanceCount,
        RenderEntityInfo &entityInfo)
    {
        const RenderComponentIndex cmdParamsOffset = mRenderEntityCMDParamsFreeList.allocIndex(instanceCount);
        mRenderEntityCMDParamsInfos.resize(cmdParamsOffset + instanceCount - 1u);

        entityInfo.cmdParamsOffset = cmdParamsOffset;
        entityInfo.globalInstanceBase = cmdParamsOffset;
        eastl::vector<RenderEntityCMDParam> cmdParams(instanceCount);
        for (uint32_t instanceIdx = 0u; instanceIdx < instanceCount; ++instanceIdx)
        {
            cmdParams[instanceIdx].entity = entity;
            cmdParams[instanceIdx].instanceIndex = instanceIdx;
        }
        mRenderEntityCMDParamsInfos.writeRange(cmdParamsOffset, cmdParams.data(), cmdParams.size());
        mRenderEntityCMDParamsBuffer->reserveGPUBytes((cmdParamsOffset + instanceCount) * sizeof(RenderEntityCMDParam));
        atomicUpdateMax(mMaxCMDParamsCounter, uint32_t(cmdParamsOffset + instanceCount));
    }

    RenderEntityIndex RenderSet::allocInternalUnlocked(const RenderSetAllocInfo &info)
    {
        GVM_REQUIRE(info.instanceCount != 0u, "RenderSet does not allow allocation with zero instanceCount.");
        GVM_REQUIRE(!mDestroyed.load(std::memory_order_acquire), "RenderSet has been destroyed.");

        const RenderEntityIndex entity = mEntityFreeList.allocIndex(1);
        atomicUpdateMax(mMaxEntityCounter, entity + 1u);

        RenderEntityInfo entityInfo = {};
        uint32_t vertexCount = info.verticesCount;
        uint32_t indexCount = info.indicesCount;

        allocEntityBufferComponentsUnlocked(entity, info, entityInfo, vertexCount, indexCount);
        for (const auto &textureInfo : info.textureInfos)
        {
            getTextureComponentByHandleUnlocked(textureInfo.textureComponentHandle)->alloc(entity, textureInfo);
        }
        entityInfo.indexCount = indexCount;
        entityInfo.vertexCount = vertexCount;
        entityInfo.instanceCount = info.instanceCount;
        const uint32_t nextVersion = getPreviousEntityVersion(mRenderEntityInfos, entity) + 1u;
        entityInfo.entityVersion = (nextVersion == RenderComponentNullIndex) ? 1u : nextVersion;
        mRenderEntityInfoBuffer->reserveGPUBytes((entity + 1u) * sizeof(RenderEntityInfo));
        allocEntityCmdParamsUnlocked(entity, info.instanceCount, entityInfo);
        mRenderEntityInfos.write(entity, entityInfo);
        return entity;
    }

    RenderSetEncoderAllocResult RenderSet::allocForEncoder(const RenderSetAllocInfo &info, StagingLinearAllocator &staging)
    {
        std::lock_guard dataLock(mCommandMTX);
        RenderSetEncoderAllocResult result;
        result.entity = allocInternalUnlocked(info);
        result.bufferCopyOffsets.resize(info.bufferInfos.size(), 0u);
        result.componentIndexCopies.reserve(info.bufferInfos.size() + info.textureInfos.size());

        for (size_t i = 0u; i < info.bufferInfos.size(); ++i)
        {
            const auto &bufferInfo = info.bufferInfos[i];
            auto component = getBufferComponentByHandleUnlocked(bufferInfo.bufferComponentHandle);
            if (bufferInfo.value != nullptr && bufferInfo.dataStorageSize > 0u)
            {
                result.bufferCopyOffsets[i] = component->getDataBufferCopyOffset(result.entity, 0u);
            }
            result.componentIndexCopies.emplace_back(
                bufferInfo.bufferComponentHandle,
                component->getComponentIndexAllocInfo(result.entity, staging));
        }
        for (const auto &texInfo : info.textureInfos)
        {
            auto component = getTextureComponentByHandleUnlocked(texInfo.textureComponentHandle);
            for (const auto &srcTexture : texInfo.textures)
            {
                if (srcTexture.data != nullptr)
                {
                    result.resolvedUploadTextures.push_back(component->getTextureByName(srcTexture.textureName));
                }
            }
            result.componentIndexCopies.emplace_back(
                texInfo.textureComponentHandle,
                component->getComponentIndexAllocInfo(result.entity, staging));
        }
        if (mRenderEntityInfos.contains(result.entity))
        {
            result.entityInfoCopy = stageEntityInfoCopy(result.entity, mRenderEntityInfos.read(result.entity), staging);
        }
        result.cmdParamsCopy = stageEntityCmdParamsCopyUnlocked(result.entity, staging, false);
        return result;
    }

    uint64_t RenderSet::resolveBufferUpdateOffset(
        RenderEntityIndex entity,
        RenderComponentHandle componentHandle,
        uint64_t dataStorageSize,
        uint32_t instanceStartIndex,
        uint32_t instanceCount) const
    {
        std::lock_guard dataLock(mCommandMTX);
        GVM_REQUIRE(!mDestroyed.load(std::memory_order_acquire), "RenderSet has been destroyed.");
        GVM_REQUIRE(checkUnlocked(entity), "RenderSet BufferComponent update requires a live entity.");
        auto component = getBufferComponentByHandleUnlocked(componentHandle);
        return component->validateAndResolveUpdateOffset(entity, dataStorageSize, instanceStartIndex, instanceCount);
    }

    bool RenderSet::checkUnlocked(RenderEntityIndex entity) const
    {
        return mRenderEntityInfos.contains(entity) && isRenderEntityAlive(mRenderEntityInfos.read(entity));
    }

    bool RenderSet::isEntityLiveAtVersionUnlocked(RenderEntityIndex entity, uint32_t expectedVersion) const
    {
        if (!mRenderEntityInfos.contains(entity))
        {
            return false;
        }
        const RenderEntityInfo info = mRenderEntityInfos.read(entity);
        return isRenderEntityAlive(info) && info.entityVersion == expectedVersion;
    }

    bool RenderSet::tryGetLiveEntityVersion(RenderEntityIndex entity, uint32_t &outVersion) const
    {
        std::lock_guard dataLock(mCommandMTX);
        if (!mRenderEntityInfos.contains(entity))
        {
            return false;
        }
        const RenderEntityInfo info = mRenderEntityInfos.read(entity);
        if (!isRenderEntityAlive(info))
        {
            return false;
        }
        outVersion = info.entityVersion;
        return true;
    }

    bool RenderSet::check(RenderEntityIndex entity)
    {
        std::lock_guard dataLock(mCommandMTX);
        return checkUnlocked(entity);
    }

    void RenderSet::removeUnlocked(RenderEntityIndex entity, bool removeComponentAllocations)
    {
        if (!mRenderEntityInfos.contains(entity))
        {
            return;
        }
        const auto entityInfo = mRenderEntityInfos.read(entity);
        if (!isRenderEntityAlive(entityInfo))
        {
            return;
        }
        if (removeComponentAllocations)
        {
            for (auto &component : mComponentsByIndex)
            {
                component->remove(entity);
            }
        }
        mRenderEntityCMDParamsInfos.fillRange({}, entityInfo.cmdParamsOffset, entityInfo.instanceCount);
        RenderEntityInfo deadInfo{};
        deadInfo.entityVersion = entityInfo.entityVersion;
        mRenderEntityInfos.write(entity, deadInfo);
        mRenderEntityCMDParamsFreeList.collectIndex(entityInfo.cmdParamsOffset, entityInfo.instanceCount);
        mEntityFreeList.collectIndex(entity, 1);
    }

    void RenderSet::removeLiveEntityUnlocked(RenderEntityIndex entity)
    {
        if (checkUnlocked(entity))
        {
            removeUnlocked(entity, true);
        }
    }

    void RenderSet::executeCommand(const AbstractRenderSetCommandEncoder &command)
    {
        GVM_REQUIRE(command != nullptr, "RenderSet::executeCommand requires a non-null encoder.");
        GVM_REQUIRE(!mDestroyed.load(std::memory_order_acquire), "RenderSet has been destroyed.");
        auto realCommand = eastl::static_pointer_cast<RenderSetCommandEncoderImpl>(command);
        GVM_REQUIRE(realCommand->getRenderSet() == this,
            "RenderSet::executeCommand received an encoder belonging to a different RenderSet.");
        realCommand->markSubmitted();
        realCommand->processInUserThread();
        std::lock_guard<std::mutex> lock(mQueueMTX);
        GVM_REQUIRE(!mDestroyed.load(std::memory_order_acquire), "RenderSet has been destroyed.");
        mCMDQueue.push_back(realCommand);
    }

    AbstractRenderSetCommandEncoder RenderSet::createEncoder()
    {
        GVM_REQUIRE(!mDestroyed.load(std::memory_order_acquire), "RenderSet has been destroyed.");
        auto cmd = eastl::make_shared<RenderSetCommandEncoderImpl>();
        cmd->create(mDevice, this);
        return cmd;
    }

    void RenderSet::retainLiveEncoder() noexcept
    {
        mLiveEncoderCount.fetch_add(1u, std::memory_order_relaxed);
    }

    void RenderSet::releaseLiveEncoder() noexcept
    {
        const uint32_t previous = mLiveEncoderCount.fetch_sub(1u, std::memory_order_acq_rel);
        GVM_REQUIRE(previous > 0u, "RenderSet live encoder counter underflow.");
    }

    bool RenderSet::checkComponentResourceName(RenderComponentHandle handle, const eastl::string &name)
    {
        std::lock_guard<std::mutex> dataLock(mCommandMTX);
        return getComponentByHandleUnlocked(handle)->check(name);
    }

    eastl::intrusive_ptr<BufferComponent> RenderSet::getBufferComponentByName(const eastl::string &name) const
    {
        std::lock_guard<std::mutex> dataLock(mCommandMTX);
        return castRenderComponent<BufferComponent, RenderComponentType::BufferComponent>(
            findComponentByName(mComponentMap, name), "RenderSet component is not a BufferComponent.");
    }

    eastl::intrusive_ptr<BufferComponent> RenderSet::getBufferComponentByHandle(RenderComponentHandle handle) const
    {
        std::lock_guard<std::mutex> dataLock(mCommandMTX);
        return getBufferComponentByHandleUnlocked(handle);
    }

    eastl::intrusive_ptr<TextureComponent> RenderSet::getTextureComponentByName(const eastl::string &name) const
    {
        std::lock_guard<std::mutex> dataLock(mCommandMTX);
        return castRenderComponent<TextureComponent, RenderComponentType::TextureComponent>(
            findComponentByName(mComponentMap, name), "RenderSet component is not a TextureComponent.");
    }

    eastl::intrusive_ptr<TextureComponent> RenderSet::getTextureComponentByHandle(RenderComponentHandle handle) const
    {
        std::lock_guard<std::mutex> dataLock(mCommandMTX);
        return getTextureComponentByHandleUnlocked(handle);
    }

    eastl::intrusive_ptr<IRenderComponent> RenderSet::getComponentByHandleUnlocked(RenderComponentHandle handle) const
    {
        return mComponentsByIndex[getComponentNameIndex(handle, mComponentsByIndex.size())];
    }

    eastl::intrusive_ptr<BufferComponent> RenderSet::getBufferComponentByHandleUnlocked(RenderComponentHandle handle) const
    {
        return castRenderComponent<BufferComponent, RenderComponentType::BufferComponent>(
            getComponentByHandleUnlocked(handle), "RenderSet component is not a BufferComponent.");
    }

    eastl::intrusive_ptr<TextureComponent> RenderSet::getTextureComponentByHandleUnlocked(RenderComponentHandle handle) const
    {
        return castRenderComponent<TextureComponent, RenderComponentType::TextureComponent>(
            getComponentByHandleUnlocked(handle), "RenderSet component is not a TextureComponent.");
    }

    eastl::intrusive_ptr<IRenderComponent> RenderSet::getComponentByHandle(RenderComponentHandle handle) const
    {
        std::lock_guard<std::mutex> dataLock(mCommandMTX);
        return getComponentByHandleUnlocked(handle);
    }

    GVM::RHI::BindGroup RenderSet::getBindGroup()
    {
        std::lock_guard dataLock(mCommandMTX);
        if (!mDestroyed && mDevice != nullptr && (mBindGroup == nullptr || hasGenerationChangesUnlocked()))
        {
            updateBindGroup();
            recordGenerationSnapshotUnlocked();
        }
        return mBindGroup;
    }

    GVM::RHI::BindGroupLayout RenderSet::getBindGroupLayout() const
    {
        std::lock_guard dataLock(mCommandMTX);
        ensureBindGroupLayoutUnlocked();
        return mBindGroupLayout;
    }

    GVM::RHI::Buffer RenderSet::getVertexBuffer() const
    {
        std::lock_guard<std::mutex> dataLock(mCommandMTX);
        if (mDestroyed || mVertexComponentIndex >= mComponentsByIndex.size())
        {
            return {};
        }
        return mComponentsByIndex[mVertexComponentIndex]->getDataBuffer();
    }

    GVM::RHI::Buffer RenderSet::getIndexBuffer() const
    {
        std::lock_guard<std::mutex> dataLock(mCommandMTX);
        if (mDestroyed || mIndexComponentIndex >= mComponentsByIndex.size())
        {
            return {};
        }
        return mComponentsByIndex[mIndexComponentIndex]->getDataBuffer();
    }

    GVM::RHI::Buffer RenderSet::getAccessBoundsBuffer() const
    {
        std::lock_guard<std::mutex> dataLock(mCommandMTX);
        return !mDestroyed ? mAccessBoundDataBuffer : GVM::RHI::Buffer{};
    }

    GVM::RHI::Buffer RenderSet::getRenderEntityInfoBufferUnlocked() const
    {
        return (!mDestroyed && mRenderEntityInfoBuffer != nullptr) ? mRenderEntityInfoBuffer->gpuBuffer() : GVM::RHI::Buffer{};
    }

    GVM::RHI::Buffer RenderSet::getRenderEntityCMDParamsBufferUnlocked() const
    {
        return (!mDestroyed && mRenderEntityCMDParamsBuffer != nullptr) ? mRenderEntityCMDParamsBuffer->gpuBuffer() : GVM::RHI::Buffer{};
    }

    GVM::RHI::Buffer RenderSet::getRenderEntityInfoBuffer() const
    {
        std::lock_guard<std::mutex> dataLock(mCommandMTX);
        return getRenderEntityInfoBufferUnlocked();
    }

    GVM::RHI::Buffer RenderSet::getRenderEntityCMDParamsBuffer() const
    {
        std::lock_guard<std::mutex> dataLock(mCommandMTX);
        return getRenderEntityCMDParamsBufferUnlocked();
    }

    GVM::RHI::TextureView RenderSet::getComponentTextureViewByIndex(size_t componentIndex, size_t slotIndex) const
    {
        std::lock_guard<std::mutex> dataLock(mCommandMTX);
        if (mDestroyed || componentIndex >= mComponentsByIndex.size())
        {
            return {};
        }
        return mComponentsByIndex[componentIndex]->getTextureViewAtSlot(slotIndex);
    }

    eastl::shared_ptr<const Private::RenderSetViewData> RenderSet::createViewData() const
    {
        std::lock_guard<std::mutex> dataLock(mCommandMTX);
        if (mDestroyed)
        {
            auto invalidView = eastl::make_shared<Private::RenderSetViewData>();
            invalidView->device = mDevice;
            invalidView->ownerAlive = mAliveFlag;
            return invalidView;
        }
        return mPublishedView != nullptr ? mPublishedView : buildViewDataUnlocked(0u);
    }

    RenderEntityInfo RenderSet::readEntityInfo(RenderEntityIndex entity) const
    {
        std::lock_guard<std::mutex> dataLock(mCommandMTX);
        return mRenderEntityInfos.read(entity);
    }

    RenderEntityCMDParam RenderSet::readCMDParam(uint32_t cmdParamIndex) const
    {
        std::lock_guard<std::mutex> dataLock(mCommandMTX);
        return mRenderEntityCMDParamsInfos.read(cmdParamIndex);
    }

    uint64_t RenderSet::getRenderEntityInfoBufferGeneration() const
    {
        std::lock_guard<std::mutex> dataLock(mCommandMTX);
        return mRenderEntityInfoBuffer != nullptr ? mRenderEntityInfoBuffer->generation() : 0u;
    }

    uint64_t RenderSet::getRenderEntityCMDParamsBufferGeneration() const
    {
        std::lock_guard<std::mutex> dataLock(mCommandMTX);
        return mRenderEntityCMDParamsBuffer != nullptr ? mRenderEntityCMDParamsBuffer->generation() : 0u;
    }

    uint64_t RenderSet::getCMDParamsCount() const
    {
        return mMaxCMDParamsCounterThreadSafe.load(std::memory_order_relaxed);
    }

    GVM::RHI::IndexFormat RenderSet::getIndexFormat() const
    {
        return mIndexFormat;
    }

    int RenderSet::getMaxEntityCount() const
    {
        return static_cast<int>(mMaxEntityCounter.load(std::memory_order_relaxed));
    }

    void RenderSet::appendValidatedRemoveTasksUnlocked(
        const eastl::unordered_set<RenderEntityIndex> &validatedRemoves,
        eastl::vector<ComputePassTaskDescriptor> &computeTasks)
    {
        if (validatedRemoves.empty())
        {
            return;
        }
        StagingLinearAllocator removeStaging;
        RenderComponentBatchedCopyCommand entityInfoRemoves;
        RenderComponentBatchedCopyCommand cmdParamsRemoves;
        const size_t componentCount = mComponentsByIndex.size();
        eastl::vector<RenderComponentBatchedCopyCommand> componentIndexRemoves(componentCount);

        auto recordCopy = [](const RenderComponentIndexCopyInfo &copyInfo, RenderComponentBatchedCopyCommand &batch)
        {
            if (copyInfo.size != 0u)
            {
                batch.add(copyInfo.CPUDataSrcOffset, copyInfo.GPUBufferDstOffset, copyInfo.size);
            }
        };

        const RenderEntityInfo deadEntityInfo = makeGpuDeadRenderEntityInfo();
        for (RenderEntityIndex entity : validatedRemoves)
        {
            recordCopy(stageEntityInfoCopy(entity, deadEntityInfo, removeStaging), entityInfoRemoves);
            recordCopy(stageEntityCmdParamsCopyUnlocked(entity, removeStaging, true), cmdParamsRemoves);
            for (size_t componentIndex = 0u; componentIndex < componentCount; ++componentIndex)
            {
                recordCopy(
                    mComponentsByIndex[componentIndex]->getComponentIndexRemoveInfo(entity, removeStaging),
                    componentIndexRemoves[componentIndex]);
            }
        }
        if (removeStaging.empty())
        {
            return;
        }
        const GVM::RHI::Buffer stagingBuffer = RenderSetUpdateDetail::createMappedStorageBuffer(
            mDevice, mRenderSetName + "_RemoveStaging", removeStaging.data(), removeStaging.size());

        auto appendBatch = [&](RenderComponentBatchedCopyCommand &batch, const GVM::RHI::Buffer &dstBuffer)
        {
            if (batch.isEmpty() || dstBuffer.isNull())
            {
                return;
            }
            batch.create(mDevice);
            computeTasks.push_back(RenderSetUpdateDetail::makeMultiRegionCopyComputeTask(
                stagingBuffer, dstBuffer, batch.gpuBuffer(), batch.regionCount(), batch.totalBytes));
        };

        for (size_t componentIndex = 0u; componentIndex < componentCount; ++componentIndex)
        {
            appendBatch(componentIndexRemoves[componentIndex], mComponentsByIndex[componentIndex]->getComponentIndexBuffer());
        }
        appendBatch(entityInfoRemoves, getRenderEntityInfoBufferUnlocked());
        appendBatch(cmdParamsRemoves, getRenderEntityCMDParamsBufferUnlocked());
    }

    RenderSetUpdateData RenderSet::prepareUpdateData()
    {
        GVM_REQUIRE(!mDestroyed.load(std::memory_order_acquire) && mDevice != nullptr, "RenderSet has been destroyed.");

        RenderSetUpdateData out;
        eastl::vector<RenderSetCommandEncoder> stagedEncoders;
        {
            std::lock_guard<std::mutex> dataLock(mCommandMTX);
            GVM_REQUIRE(!mDestroyed.load(std::memory_order_acquire), "RenderSet has been destroyed.");
            {
                std::lock_guard<std::mutex> queueLock(mQueueMTX);
                stagedEncoders.swap(mCMDQueue);
            }
            GVMCpuProbeScopeDetail(
                mLogger, RenderSetLogCategory, "RenderSet::prepareUpdateData",
                "queued_commands={} component_count={}", stagedEncoders.size(), mComponentMap.size());

            if (stagedEncoders.empty() && !mAccessBoundDataBuffer.isNull())
            {
                if (mPublishedView == nullptr)
                {
                    mPublishedView = buildViewDataUnlocked(0u);
                }
                out.viewData = mPublishedView;
                return out;
            }

            eastl::unordered_set<RenderEntityIndex> validatedRemoves;
            for (const RenderSetCommandEncoder &encoder : stagedEncoders)
            {
                if (encoder == nullptr)
                {
                    continue;
                }
                for (const auto &[entity, expectedVersion] : encoder->getPendingRemoves())
                {
                    if (isEntityLiveAtVersionUnlocked(entity, expectedVersion))
                    {
                        validatedRemoves.insert(entity);
                    }
                }
            }

            // Expand backing GPU buffers in place before staging encoder and remove copy tasks.
            const uint32_t requiredCMDParamsCount = mMaxCMDParamsCounter.load(std::memory_order_relaxed);
            mRenderEntityCMDParamsBuffer->reserveGPUBytes(uint64_t(requiredCMDParamsCount) * sizeof(RenderEntityCMDParam));
            for (auto &component : mComponentsByIndex)
            {
                component->expandStorage(mDevice, mPatternBuffer, out.computeTasks);
            }
            RenderSetUpdateDetail::expandGPUVectorForCompute(mDevice, mPatternBuffer, mRenderEntityInfoBuffer.get(), true, 0u, out.computeTasks);
            RenderSetUpdateDetail::expandGPUVectorForCompute(mDevice, mPatternBuffer, mRenderEntityCMDParamsBuffer.get(), true, 0xFFu, out.computeTasks);

            // Append staged encoder buffer/texture tasks and zero-fill tasks for validated removals.
            uint32_t publishableCMDParamsCount = mMaxCMDParamsCounterThreadSafe.load(std::memory_order_relaxed);
            for (const RenderSetCommandEncoder &encoder : stagedEncoders)
            {
                if (encoder != nullptr)
                {
                    encoder->appendUpdateTasksUnlocked(out.computeTasks, out.blitTasks);
                    publishableCMDParamsCount = eastl::max(publishableCMDParamsCount, encoder->getPublishableCMDParamsCount());
                }
            }
            appendValidatedRemoveTasksUnlocked(validatedRemoves, out.computeTasks);

            // Apply CPU removals, then sync bindless handle tables and access bounds to match final state.
            for (RenderEntityIndex entity : validatedRemoves)
            {
                removeLiveEntityUnlocked(entity);
            }
            for (auto &component : mComponentsByIndex)
            {
                component->syncBindlessTable(mDevice, out.computeTasks);
            }
            const eastl::vector<RenderSetAccessBoundData> accessBounds = buildAccessBoundDataUnlocked();
            if (mAccessBoundDataBuffer.isNull() || accessBounds != mLastPublishedAccessBounds)
            {
                mAccessBoundDataBuffer = RenderSetUpdateDetail::createStorageTableBuffer(
                    mDevice,
                    mRenderSetName + "_AccessBoundData_GEN_" + eastl::to_string(mAccessBoundGeneration + 1u),
                    accessBounds.size() * sizeof(RenderSetAccessBoundData),
                    sizeof(RenderSetAccessBoundData));
                mLastPublishedAccessBounds = accessBounds;
                ++mAccessBoundGeneration;
                RenderSetUpdateDetail::appendComputeUploadBytesTask(
                    mDevice,
                    mRenderSetName + "_AccessBoundDataStaging",
                    mLastPublishedAccessBounds.data(),
                    mLastPublishedAccessBounds.size() * sizeof(RenderSetAccessBoundData),
                    mAccessBoundDataBuffer,
                    out.computeTasks);
            }
            if (mMaxCMDParamsCounterThreadSafe.load(std::memory_order_relaxed) < publishableCMDParamsCount)
            {
                mMaxCMDParamsCounterThreadSafe.store(publishableCMDParamsCount, std::memory_order_relaxed);
            }
            ++mViewGeneration;
            mPublishedView = buildViewDataUnlocked(publishableCMDParamsCount);
            out.viewData = mPublishedView;
        }

        destroyEncoders(stagedEncoders);
        return out;
    }

    GVM::RHI::Submission RenderSet::update()
    {
        if (mDestroyed || mDevice == nullptr)
        {
            return {};
        }
        RenderSetUpdateData data = prepareUpdateData();
        if (data.computeTasks.empty() && data.blitTasks.empty())
        {
            return {};
        }
        GVM::RHI::Queue queue = mDevice->getMainQueue();
        GVM::RHI::CommandEncoder encoder = queue->createCommandEncoder();
        if (!data.computeTasks.empty())
        {
            GVM::RHI::ComputePassEncoder compute = encoder->beginComputePass({.label = "RenderSetUpdate"});
            for (const auto &task : data.computeTasks)
            {
                task.dispatchFn(compute);
            }
            compute->end();
        }
        if (!data.blitTasks.empty())
        {
            GVM::RHI::BlitPassEncoder blit = encoder->beginBlitPass({.label = "RenderSetTextureUpload"});
            for (const auto &task : data.blitTasks)
            {
                task.blitFn(blit);
            }
            blit->end();
        }
        encoder->end();
        return queue->submit({encoder}, {});
    }

    void RenderSet::resetStateUnlocked()
    {
        mDestroyed.store(true, std::memory_order_release);
        if (mAliveFlag != nullptr)
        {
            mAliveFlag->store(false, std::memory_order_release);
        }
        mPublishedView.reset();
        for (auto &[name, component] : mComponentMap)
        {
            (void)name;
            component->destroy();
        }
        mComponentMap.clear();
        mComponentsByIndex.clear();
        mComponentGenerations.clear();
        mComponentNameList.clear();
        mVertexComponentIndex = SIZE_MAX;
        mIndexComponentIndex = SIZE_MAX;
        mBindGroup = nullptr;
        mBindGroupLayout = nullptr;
        mAccessBoundDataBuffer.reset();
        mPatternBuffer.reset();
        mLastPublishedAccessBounds.clear();
        mAccessBoundGeneration = 0u;
        mRecordedAccessBoundGeneration = 0u;
        if (mRenderEntityCMDParamsBuffer != nullptr)
        {
            mRenderEntityCMDParamsBuffer->destroy();
            mRenderEntityCMDParamsBuffer.reset();
        }
        if (mRenderEntityInfoBuffer != nullptr)
        {
            mRenderEntityInfoBuffer->destroy();
            mRenderEntityInfoBuffer.reset();
        }
        mRenderEntityInfos.clear();
        mRenderEntityCMDParamsInfos.clear();
        mRenderEntityCMDParamsFreeList.reset();
        mEntityFreeList.reset();
        mMaxEntityCounter.store(0, std::memory_order_relaxed);
        mMaxCMDParamsCounter.store(0, std::memory_order_relaxed);
        mMaxCMDParamsCounterThreadSafe.store(0, std::memory_order_relaxed);
        mRenderEntityInfoBufferGenerationCount = 0;
        mRenderEntityCMDParamsBufferGenerationCount = 0;
    }

    void RenderSet::destroy()
    {
        eastl::vector<RenderSetCommandEncoder> pendingEncoders;
        {
            std::lock_guard<std::mutex> dataLock(mCommandMTX);
            mDestroyed.store(true, std::memory_order_release);
            {
                std::lock_guard<std::mutex> queueLock(mQueueMTX);
                pendingEncoders.swap(mCMDQueue);
            }
            resetStateUnlocked();
            mLogger = nullptr;
        }
        destroyEncoders(pendingEncoders);
        GVM_REQUIRE(mLiveEncoderCount.load(std::memory_order_acquire) == 0u,
            "RenderSet::destroy called while unsubmitted RenderSetCommandEncoder instances are still alive.");
    }

    size_t RenderSet::getComponentCount() const
    {
        std::lock_guard<std::mutex> dataLock(mCommandMTX);
        return mComponentNameList.size();
    }

    bool RenderSet::isDestroyed() const noexcept
    {
        return mDestroyed.load(std::memory_order_acquire);
    }

    GVM::RHI::Device RenderSet::getDevice() const noexcept
    {
        return mDevice;
    }

    RenderSetView<RenderSet> RenderSet::createView() const
    {
        return RenderSetView<RenderSet>(createViewData());
    }

    RenderSetUpdate<RenderSet> RenderSet::prepareUpdate()
    {
        return prepareUpdateTyped<RenderSet>();
    }
} // namespace GVM::Core
