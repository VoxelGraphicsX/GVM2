#pragma once

#include "GRenderComponent.hpp"
#include "GRenderComponentBatchedCopyCommand.hpp"
#include "GRenderSetInternalCommand.hpp"
#include "GStagingLinearAllocator.hpp"
#include "GSync.hpp"
#include "RenderSetViewData.hpp"
#include <EASTL/intrusive_ptr.h>
#include <EASTL/shared_ptr.h>
#include <EASTL/unordered_map.h>
#include <EASTL/vector.h>
#include <GVMCore/Public/GAbstractRenderSetCommandEncoder.hpp>
#include <mutex>

namespace GVM::Core
{
    /** Records per-thread entity allocations, buffer mutations, texture uploads, and entity removals for a RenderSet. */
    class GVM_CORE_API RenderSetCommandEncoderImpl final : public AbstractRenderSetCommandEncoderImpl
    {
    public:
        ~RenderSetCommandEncoderImpl() override;
        RenderEntityIndex allocEntity(const RenderSetAllocInfo &info) override;
        void setBufferComponentData(
            RenderEntityIndex entity,
            RenderComponentHandle component,
            const void *value,
            uint64_t dataStorageSize,
            uint32_t instanceStartIndex,
            uint32_t instanceCount) override;
        void removeEntity(RenderEntityIndex entity) override;

        void create(GVM::RHI::Device device, RenderSet *renderSet) override;
        /** Marks this encoder as submitted to RenderSet::executeCommand(). */
        void markSubmitted();
        /** Uploads serialized CPU staging bytes into mGPUStagingBuffer and builds compute copy region descriptors. */
        void processInUserThread();
        /** Appends all staged buffer compute-copy and texture mip-upload tasks targeting live backing buffers (caller holds RenderSet::mCommandMTX). */
        void appendUpdateTasksUnlocked(
            eastl::vector<ComputePassTaskDescriptor> &computeTasks,
            eastl::vector<BlitPassTaskDescriptor> &blitTasks);
        void releaseGPUBuffers();
        void destroy();
        /** Returns the owning RenderSet, or nullptr once detached/destroyed. */
        [[nodiscard]] RenderSet *getRenderSet() const noexcept { return mRenderSet; }

        [[nodiscard]] uint32_t getPublishableCMDParamsCount() const;
        [[nodiscard]] const eastl::unordered_map<RenderEntityIndex, uint32_t> &getPendingRemoves() const noexcept;
        [[nodiscard]] size_t getPendingTextureCopyCount(RenderComponentHandle handle) const;
        [[nodiscard]] size_t getPendingComponentIndexCopyRegionCount(RenderComponentHandle handle) const;
        [[nodiscard]] size_t getPendingRemoveCount() const;

        void recordIndexCopyCommand(const RenderComponentIndexCopyInfo &allocInfo, RenderComponentBatchedCopyCommand &copyCMD);

    private:
        void detachRenderSet() noexcept;
        void appendComponentDataCopy(
            RenderComponentHandle componentHandle,
            const void *value,
            uint64_t dstOffset,
            uint64_t dataStorageSize);
        void repackUnalignedTextureMips(
            const RenderSetTextureComponentTextureInfo &srcTexture,
            const RenderSetUpdateDetail::TextureMipSpec &spec,
            RenderSetTextureComponentTextureCopyCommand &dstTexture);
        RenderSetTextureComponentTextureCopyCommand stageSingleTexturePayload(
            const RenderSetTextureComponentTextureInfo &srcTexture);
        void uploadCpuStagingToGpuBuffer(uint64_t totalSize);
        void materializePendingBatchCommands();
        void appendSingleBatchCopyTask(
            const RenderComponentBatchedCopyCommand &batchCmd,
            const GVM::RHI::Buffer &dstBuffer,
            eastl::vector<ComputePassTaskDescriptor> &computeTasks) const;

        std::mutex mMTX;
        GVM::RHI::Device mDevice = nullptr;
        GVM::RHI::Logger mLogger;
        RenderSet *mRenderSet = nullptr;

        StagingLinearAllocator mCPUStaging;
        GVM::RHI::Buffer mGPUStagingBuffer;

        eastl::unordered_map<RenderComponentHandle, RenderComponentBatchedCopyCommand> mComponentDataBufferPendingCopies;
        eastl::unordered_map<RenderComponentHandle, RenderComponentBatchedCopyCommand> mComponentIndexBufferPendingCopies;
        RenderComponentBatchedCopyCommand mRenderEntityInfoPendingCopies;
        RenderComponentBatchedCopyCommand mRenderEntityCMDParamsPendingCopies;
        eastl::unordered_map<RenderComponentHandle, RenderSetTextureComponentCopyCommand> mComponentTexturePendingCopies;

        eastl::unordered_map<RenderEntityIndex, uint32_t> mPendingRemoves;
        bool mSubmitted = false;

        uint32_t mPublishableCMDParamsCount = 0;
        static constexpr uint64_t kStagingOffsetAlignmentBytes = 64u;
    };
    using RenderSetCommandEncoder = eastl::shared_ptr<RenderSetCommandEncoderImpl>;
} // namespace GVM::Core
