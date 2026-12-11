#include "GRenderSetCommandEncoder.hpp"
#include "GRenderSet.hpp"
#include <GVMRHI/GVMCpuProbe.hpp>
#include <GVMRHI/GVMLogging.hpp>
#include <EASTL/numeric_limits.h>
#include <cstdint>
#include <cstring>

namespace GVM::Core
{
    namespace
    {
        constexpr eastl::string_view RenderSetEncoderLogCategory = "gvmcore.render_set_encoder";
        constexpr uint64_t kInitialCpuStagingReserveBytes = 64u * 1024u;

        uint32_t narrowEncoderU32(uint64_t value, const char *what)
        {
            GVM_REQUIRE(value <= eastl::numeric_limits<uint32_t>::max(), what);
            return static_cast<uint32_t>(value);
        }
    } // namespace

    RenderSetCommandEncoderImpl::~RenderSetCommandEncoderImpl()
    {
        detachRenderSet();
    }

    void RenderSetCommandEncoderImpl::detachRenderSet() noexcept
    {
        RenderSet *owner = nullptr;
        {
            std::lock_guard lock(mMTX);
            owner = mRenderSet;
            mRenderSet = nullptr;
        }
        if (owner != nullptr)
        {
            owner->releaseLiveEncoder();
        }
    }

    void RenderSetCommandEncoderImpl::create(GVM::RHI::Device device, RenderSet *renderSet)
    {
        GVMCpuProbeScopeDetail(device, RenderSetEncoderLogCategory, "RenderSetCommandEncoderImpl::create", "has_render_set={}", renderSet != nullptr);
        GVM_REQUIRE(renderSet != nullptr, "RenderSetCommandEncoder requires a non-null owning RenderSet.");
        GVM_REQUIRE(mRenderSet == nullptr, "RenderSetCommandEncoder cannot be initialized more than once.");
        mDevice = device;
        mLogger = device != nullptr ? device->getLogger() : GVM::RHI::Logger{};
        mRenderSet = renderSet;
        mRenderSet->retainLiveEncoder();
        mCPUStaging.reserve(kInitialCpuStagingReserveBytes);
    }

    void RenderSetCommandEncoderImpl::markSubmitted()
    {
        std::lock_guard lock(mMTX);
        GVM_REQUIRE(mRenderSet != nullptr && !mRenderSet->isDestroyed(),
            "RenderSetCommandEncoder cannot be used after its owning RenderSet has been destroyed.");
        GVM_REQUIRE(!mSubmitted, "RenderSetCommandEncoder cannot be submitted more than once.");
        mSubmitted = true;
    }

    uint32_t RenderSetCommandEncoderImpl::getPublishableCMDParamsCount() const
    {
        return mPublishableCMDParamsCount;
    }

    void RenderSetCommandEncoderImpl::repackUnalignedTextureMips(
        const RenderSetTextureComponentTextureInfo &srcTexture,
        const RenderSetUpdateDetail::TextureMipSpec &spec,
        RenderSetTextureComponentTextureCopyCommand &dstTexture)
    {
        const size_t mipCount = srcTexture.mipmapOffsetBytes.size();
        eastl::vector<uint64_t> repackedOffsets(mipCount, 0u);
        eastl::vector<uint64_t> mipSizes(mipCount, 0u);
        uint64_t totalRepackedBytes = 0u;
        for (size_t level = 0u; level < mipCount; ++level)
        {
            const uint64_t remainder = totalRepackedBytes % spec.requiredAlignment;
            if (remainder != 0u)
            {
                totalRepackedBytes += (spec.requiredAlignment - remainder);
            }
            repackedOffsets[level] = totalRepackedBytes;
            (void)RenderSetUpdateDetail::tryComputeMipByteSize(srcTexture.width, srcTexture.height, level, spec, mipSizes[level]);
            totalRepackedBytes += mipSizes[level];
        }
        const uint64_t stagingAlignment = eastl::max<uint64_t>(kStagingOffsetAlignmentBytes, spec.requiredAlignment);
        const uint64_t srcOffset = mCPUStaging.appendUninitialized(totalRepackedBytes, stagingAlignment);
        uint8_t *stagedBase = mCPUStaging.mutableData() + srcOffset;
        std::memset(stagedBase, 0, static_cast<size_t>(totalRepackedBytes));
        const auto *rawBase = static_cast<const uint8_t *>(srcTexture.data);
        for (size_t level = 0u; level < mipCount; ++level)
        {
            std::memcpy(
                stagedBase + repackedOffsets[level],
                rawBase + srcTexture.mipmapOffsetBytes[level],
                static_cast<size_t>(mipSizes[level]));
        }
        dstTexture.copyByteSize = narrowEncoderU32(totalRepackedBytes, "RenderSetCommandEncoder texture upload byte size overflow.");
        dstTexture.stagingBufferOffset = narrowEncoderU32(srcOffset, "RenderSetCommandEncoder texture upload staging offset overflow.");
        dstTexture.mipmapOffsetBytes = eastl::move(repackedOffsets);
    }

    RenderSetTextureComponentTextureCopyCommand RenderSetCommandEncoderImpl::stageSingleTexturePayload(
        const RenderSetTextureComponentTextureInfo &srcTexture)
    {
        RenderSetTextureComponentTextureCopyCommand dstTexture = {};
        dstTexture.textureName = srcTexture.textureName;
        dstTexture.format = srcTexture.format;
        dstTexture.height = srcTexture.height;
        dstTexture.width = srcTexture.width;

        const auto validation = RenderSetUpdateDetail::validateTextureMipOffsets(
            srcTexture.format, srcTexture.width, srcTexture.height,
            srcTexture.dataStorageBytes, srcTexture.mipmapOffsetBytes);
        if (!validation.hasUnalignedMip)
        {
            const uint64_t stagingAlignment = eastl::max<uint64_t>(kStagingOffsetAlignmentBytes, validation.spec.requiredAlignment);
            const uint64_t srcOffset = mCPUStaging.appendRaw(srcTexture.data, srcTexture.dataStorageBytes, stagingAlignment);
            dstTexture.copyByteSize = narrowEncoderU32(srcTexture.dataStorageBytes, "RenderSetCommandEncoder texture upload byte size overflow.");
            dstTexture.stagingBufferOffset = narrowEncoderU32(srcOffset, "RenderSetCommandEncoder texture upload staging offset overflow.");
            dstTexture.mipmapOffsetBytes = srcTexture.mipmapOffsetBytes;
            return dstTexture;
        }
        repackUnalignedTextureMips(srcTexture, validation.spec, dstTexture);
        return dstTexture;
    }

    RenderEntityIndex RenderSetCommandEncoderImpl::allocEntity(const RenderSetAllocInfo &info)
    {
        GVMCpuProbeScopeDetail(
            mLogger, RenderSetEncoderLogCategory, "RenderSetCommandEncoderImpl::allocEntity",
            "instance_count={} buffer_infos={} texture_infos={}",
            info.instanceCount, info.bufferInfos.size(), info.textureInfos.size());
        std::lock_guard lock(mMTX);
        GVM_REQUIRE(mRenderSet != nullptr && !mRenderSet->isDestroyed(),
            "RenderSetCommandEncoder cannot be used after its owning RenderSet has been destroyed.");
        GVM_REQUIRE(!mSubmitted, "RenderSetCommandEncoder cannot record commands after submission.");

        RenderSetEncoderAllocResult alloc = mRenderSet->allocForEncoder(info, mCPUStaging);

        for (size_t i = 0u; i < info.bufferInfos.size(); ++i)
        {
            const auto &bufferInfo = info.bufferInfos[i];
            if (bufferInfo.value != nullptr && bufferInfo.dataStorageSize > 0u)
            {
                appendComponentDataCopy(
                    bufferInfo.bufferComponentHandle,
                    bufferInfo.value,
                    alloc.bufferCopyOffsets[i],
                    bufferInfo.dataStorageSize);
            }
        }
        size_t resolvedTexIdx = 0u;
        for (const auto &texInfo : info.textureInfos)
        {
            for (const auto &srcTexture : texInfo.textures)
            {
                if (srcTexture.data != nullptr)
                {
                    auto dstTexture = stageSingleTexturePayload(srcTexture);
                    dstTexture.targetTexture = eastl::move(alloc.resolvedUploadTextures[resolvedTexIdx++]);
                    mComponentTexturePendingCopies[texInfo.textureComponentHandle].textureComponentHandle = texInfo.textureComponentHandle;
                    mComponentTexturePendingCopies[texInfo.textureComponentHandle].textures.push_back(eastl::move(dstTexture));
                }
            }
        }
        for (const auto &[handle, indexCopy] : alloc.componentIndexCopies)
        {
            mComponentIndexBufferPendingCopies[handle].targetComponent = handle;
            recordIndexCopyCommand(indexCopy, mComponentIndexBufferPendingCopies[handle]);
        }
        recordIndexCopyCommand(alloc.entityInfoCopy, mRenderEntityInfoPendingCopies);
        recordIndexCopyCommand(alloc.cmdParamsCopy, mRenderEntityCMDParamsPendingCopies);
        if (alloc.cmdParamsCopy.size != 0u)
        {
            const uint32_t cmdParamsEnd = narrowEncoderU32(
                (uint64_t(alloc.cmdParamsCopy.GPUBufferDstOffset) + alloc.cmdParamsCopy.size) / sizeof(RenderEntityCMDParam),
                "RenderSetCommandEncoder publishable cmd params count overflow.");
            mPublishableCMDParamsCount = eastl::max(mPublishableCMDParamsCount, cmdParamsEnd);
        }
        return alloc.entity;
    }

    void RenderSetCommandEncoderImpl::setBufferComponentData(
        RenderEntityIndex entity,
        RenderComponentHandle componentHandle,
        const void *value,
        uint64_t dataStorageSize,
        uint32_t instanceStartIndex,
        uint32_t instanceCount)
    {
        GVMCpuProbeScopeDetail(
            mLogger, RenderSetEncoderLogCategory, "RenderSetCommandEncoderImpl::setBufferComponentData",
            "entity={} component={} instance_start={} instance_count={} storage_bytes={}",
            entity, componentHandle, instanceStartIndex, instanceCount, dataStorageSize);
        std::lock_guard lock(mMTX);
        GVM_REQUIRE(mRenderSet != nullptr && !mRenderSet->isDestroyed(),
            "RenderSetCommandEncoder cannot be used after its owning RenderSet has been destroyed.");
        GVM_REQUIRE(!mSubmitted, "RenderSetCommandEncoder cannot record commands after submission.");
        GVM_REQUIRE(value != nullptr, "RenderSet BufferComponent update requires non-null data.");
        GVM_REQUIRE(instanceCount != 0u, "RenderSet BufferComponent update requires a positive instance count.");
        GVM_REQUIRE(mPendingRemoves.find(entity) == mPendingRemoves.end(),
            "RenderSet BufferComponent update requires a live entity.");
        const uint64_t dstOffset = mRenderSet->resolveBufferUpdateOffset(
            entity, componentHandle, dataStorageSize, instanceStartIndex, instanceCount);
        appendComponentDataCopy(componentHandle, value, dstOffset, dataStorageSize);
    }

    void RenderSetCommandEncoderImpl::appendComponentDataCopy(
        RenderComponentHandle componentHandle,
        const void *value,
        uint64_t dstOffset,
        uint64_t dataStorageSize)
    {
        if (dataStorageSize == 0u)
        {
            return;
        }
        const uint64_t misalign = dstOffset % sizeof(uint32_t);
        const uint64_t baseSrcOffset = mCPUStaging.appendUninitialized(misalign + dataStorageSize, kStagingOffsetAlignmentBytes);
        uint8_t *stagedBytes = mCPUStaging.mutableData() + baseSrcOffset;
        if (misalign > 0u)
        {
            std::memset(stagedBytes, 0, static_cast<size_t>(misalign));
        }
        std::memcpy(stagedBytes + misalign, value, static_cast<size_t>(dataStorageSize));
        mComponentDataBufferPendingCopies[componentHandle].targetComponent = componentHandle;
        mComponentDataBufferPendingCopies[componentHandle].add(
            narrowEncoderU32(baseSrcOffset + misalign, "RenderSetCommandEncoder buffer upload staging offset overflow."),
            narrowEncoderU32(dstOffset, "RenderSetCommandEncoder buffer upload destination offset overflow."),
            narrowEncoderU32(dataStorageSize, "RenderSetCommandEncoder buffer upload byte size overflow."));
    }

    void RenderSetCommandEncoderImpl::removeEntity(RenderEntityIndex entity)
    {
        GVMCpuProbeScopeDetail(mLogger, RenderSetEncoderLogCategory, "RenderSetCommandEncoderImpl::removeEntity", "entity={}", entity);
        std::lock_guard lock(mMTX);
        GVM_REQUIRE(mRenderSet != nullptr && !mRenderSet->isDestroyed(),
            "RenderSetCommandEncoder cannot be used after its owning RenderSet has been destroyed.");
        GVM_REQUIRE(!mSubmitted, "RenderSetCommandEncoder cannot record commands after submission.");
        uint32_t entityVersion = RenderComponentNullIndex;
        if (!mRenderSet->tryGetLiveEntityVersion(entity, entityVersion) ||
            mPendingRemoves.find(entity) != mPendingRemoves.end())
        {
            return;
        }
        mPendingRemoves.emplace(entity, entityVersion);
    }

    void RenderSetCommandEncoderImpl::uploadCpuStagingToGpuBuffer(uint64_t totalSize)
    {
        if (mGPUStagingBuffer.isNull() || mGPUStagingBuffer->getStorageSize() < totalSize)
        {
            mGPUStagingBuffer = mDevice->createBuffer({
                .label = "RenderSet Staging Buffer",
                .usage = GVM::RHI::BufferUsage::CopySrc | GVM::RHI::BufferUsage::MapWrite | GVM::RHI::BufferUsage::Storage,
                .size = totalSize,
            });
        }
        RenderSetUpdateDetail::writeMappedStorageBuffer(
            mGPUStagingBuffer, mCPUStaging.data(), totalSize,
            "RenderSetCommandEncoderImpl failed to map the GPU staging buffer.");
    }

    void RenderSetCommandEncoderImpl::materializePendingBatchCommands()
    {
        auto materialize = [this](RenderComponentBatchedCopyCommand &batchCmd)
        {
            if (!batchCmd.isEmpty())
            {
                batchCmd.create(mDevice);
            }
        };
        for (auto &[handle, batchCmd] : mComponentDataBufferPendingCopies)
        {
            (void)handle;
            materialize(batchCmd);
        }
        for (auto &[handle, batchCmd] : mComponentIndexBufferPendingCopies)
        {
            (void)handle;
            materialize(batchCmd);
        }
        materialize(mRenderEntityInfoPendingCopies);
        materialize(mRenderEntityCMDParamsPendingCopies);
    }

    void RenderSetCommandEncoderImpl::processInUserThread()
    {
        if (mCPUStaging.empty())
        {
            return;
        }
        const uint64_t totalSize = mCPUStaging.size();
        GVMCpuProbeScopeDetail(
            mLogger, RenderSetEncoderLogCategory, "RenderSetCommandEncoderImpl::processInUserThread",
            "cpu_staging_bytes={} pending_remove_count={}", totalSize, mPendingRemoves.size());
        GVMCpuProbeValueU64(mLogger, RenderSetEncoderLogCategory, "render_set_encoder.cpu_staging_bytes", totalSize);
        uploadCpuStagingToGpuBuffer(totalSize);
        materializePendingBatchCommands();
    }

    void RenderSetCommandEncoderImpl::appendSingleBatchCopyTask(
        const RenderComponentBatchedCopyCommand &batchCmd,
        const GVM::RHI::Buffer &dstBuffer,
        eastl::vector<ComputePassTaskDescriptor> &computeTasks) const
    {
        if (batchCmd.isEmpty() || mGPUStagingBuffer.isNull() || dstBuffer.isNull())
        {
            return;
        }
        computeTasks.push_back(RenderSetUpdateDetail::makeMultiRegionCopyComputeTask(
            mGPUStagingBuffer, dstBuffer, batchCmd.gpuBuffer(), batchCmd.regionCount(), batchCmd.totalBytes));
    }

    void RenderSetCommandEncoderImpl::appendUpdateTasksUnlocked(
        eastl::vector<ComputePassTaskDescriptor> &computeTasks,
        eastl::vector<BlitPassTaskDescriptor> &blitTasks)
    {
        GVM_REQUIRE(mRenderSet != nullptr && !mRenderSet->isDestroyed(), "RenderSetCommandEncoderImpl requires a live RenderSet.");
        for (const auto &[handle, batchCmd] : mComponentDataBufferPendingCopies)
        {
            if (!batchCmd.isEmpty())
            {
                appendSingleBatchCopyTask(batchCmd, mRenderSet->getComponentByHandleUnlocked(handle)->getDataBuffer(), computeTasks);
            }
        }
        for (const auto &[handle, batchCmd] : mComponentIndexBufferPendingCopies)
        {
            if (!batchCmd.isEmpty())
            {
                appendSingleBatchCopyTask(batchCmd, mRenderSet->getComponentByHandleUnlocked(handle)->getComponentIndexBuffer(), computeTasks);
            }
        }
        for (const auto &[handle, batchCmd] : mComponentTexturePendingCopies)
        {
            if (batchCmd.textures.empty())
            {
                continue;
            }
            auto thisTextureComponent = mRenderSet->getTextureComponentByHandleUnlocked(handle);
            for (auto textureCopy : batchCmd.textures)
            {
                textureCopy.stagingBuffer = mGPUStagingBuffer;
                thisTextureComponent->appendTextureCopyBlitTask(textureCopy, blitTasks);
            }
        }
        appendSingleBatchCopyTask(mRenderEntityInfoPendingCopies, mRenderSet->getRenderEntityInfoBufferUnlocked(), computeTasks);
        appendSingleBatchCopyTask(mRenderEntityCMDParamsPendingCopies, mRenderSet->getRenderEntityCMDParamsBufferUnlocked(), computeTasks);
    }

    void RenderSetCommandEncoderImpl::releaseGPUBuffers()
    {
        mCPUStaging.reset();
        mGPUStagingBuffer.reset();
        for (auto &[handle, batchCmd] : mComponentDataBufferPendingCopies)
        {
            (void)handle;
            batchCmd.destroy();
        }
        for (auto &[handle, batchCmd] : mComponentIndexBufferPendingCopies)
        {
            (void)handle;
            batchCmd.destroy();
        }
        mRenderEntityInfoPendingCopies.destroy();
        mRenderEntityCMDParamsPendingCopies.destroy();
        mComponentTexturePendingCopies.clear();
        mPendingRemoves.clear();
    }

    void RenderSetCommandEncoderImpl::destroy()
    {
        releaseGPUBuffers();
        detachRenderSet();
        mLogger = nullptr;
    }

    const eastl::unordered_map<RenderEntityIndex, uint32_t> &RenderSetCommandEncoderImpl::getPendingRemoves() const noexcept
    {
        return mPendingRemoves;
    }

    size_t RenderSetCommandEncoderImpl::getPendingTextureCopyCount(RenderComponentHandle handle) const
    {
        const auto it = mComponentTexturePendingCopies.find(handle);
        return it == mComponentTexturePendingCopies.end() ? 0u : it->second.textures.size();
    }

    size_t RenderSetCommandEncoderImpl::getPendingComponentIndexCopyRegionCount(RenderComponentHandle handle) const
    {
        const auto it = mComponentIndexBufferPendingCopies.find(handle);
        return it == mComponentIndexBufferPendingCopies.end() ? 0u : it->second.regions.size();
    }

    size_t RenderSetCommandEncoderImpl::getPendingRemoveCount() const
    {
        return mPendingRemoves.size();
    }

    void RenderSetCommandEncoderImpl::recordIndexCopyCommand(const RenderComponentIndexCopyInfo &allocInfo, RenderComponentBatchedCopyCommand &copyCMD)
    {
        if (allocInfo.size != 0u)
        {
            copyCMD.add(allocInfo.CPUDataSrcOffset, allocInfo.GPUBufferDstOffset, allocInfo.size);
        }
    }
} // namespace GVM::Core
