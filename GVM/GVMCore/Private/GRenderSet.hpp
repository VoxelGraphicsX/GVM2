#pragma once
#include <atomic>
#include <EASTL/intrusive_ptr.h>
#include <EASTL/map.h>
#include <EASTL/shared_ptr.h>
#include <EASTL/unique_ptr.h>
#include <EASTL/unordered_map.h>
#include <EASTL/utility.h>
#include <EASTL/vector.h>
#include <GVMRHI/GVMRHI.hpp>
#include <mutex>

#include "../Public/GraphResourceTraits.hpp"
#include "../Public/RenderSetView.hpp"
#include "GRenderBufferComponent.hpp"
#include "GRenderSetCommandEncoder.hpp"
#include "GRenderTextureComponent.hpp"
#include "RenderSetViewData.hpp"

namespace GVM::Core
{
    struct RenderComponentCreateInfo
    {
        RenderComponentType type;
        uint64_t dataElementStorageSize = 0;
        uint64_t maxResourceCount = 1;
        eastl::string componentName;
    };

    struct RenderSetCreateInfo
    {
        eastl::string renderSetName;
        eastl::map<int, RenderComponentCreateInfo> componentInfos;
        eastl::vector<eastl::string> componentNameList;
        eastl::string vertexComponentName;
        eastl::string indexComponentName;
    };

    struct RenderEntityInfo
    {
        uint32_t indexCount = RenderComponentNullIndex;
        uint32_t instanceCount = RenderComponentNullIndex;
        uint32_t firstIndex = RenderComponentNullIndex;
        uint32_t vertexOffset = RenderComponentNullIndex;
        uint32_t globalInstanceBase = RenderComponentNullIndex;
        uint32_t vertexCount = RenderComponentNullIndex;
        uint32_t entityVersion = RenderComponentNullIndex;
        uint32_t cmdParamsOffset = RenderComponentNullIndex;
    };

    struct RenderEntityCMDParam
    {
        uint32_t entity = RenderComponentNullIndex;
        uint32_t instanceIndex = RenderComponentNullIndex;
    };

    struct RenderSetAccessBoundData
    {
        uint32_t componentIndexCount = 0u;
        uint32_t resourceCount = 0u;

        bool operator==(const RenderSetAccessBoundData &) const noexcept = default;
    };

    /** Tracks generation counters of one component's resource and index buffers for BindGroup invalidation. */
    struct RenderComponentResourceGenerationInfo
    {
        uint64_t resource = 0;
        uint64_t componentIndex = 0;
    };

    /** Type-erased update payload returned by RenderSet::prepareUpdateData(). */
    struct RenderSetUpdateData final
    {
        eastl::shared_ptr<const Private::RenderSetViewData> viewData;
        eastl::vector<ComputePassTaskDescriptor> computeTasks;
        eastl::vector<BlitPassTaskDescriptor> blitTasks;
    };

    /** Metadata and staging copy records returned by RenderSet::allocForEncoder() under a single lock. */
    struct RenderSetEncoderAllocResult
    {
        RenderEntityIndex entity = RenderComponentNullIndex;
        eastl::vector<uint64_t> bufferCopyOffsets;
        eastl::vector<GVM::RHI::Texture> resolvedUploadTextures;
        eastl::vector<eastl::pair<RenderComponentHandle, RenderComponentIndexCopyInfo>> componentIndexCopies;
        RenderComponentIndexCopyInfo entityInfoCopy{};
        RenderComponentIndexCopyInfo cmdParamsCopy{};
    };

    class GVM_CORE_API RenderSet : public GVM::RHI::RefCountedObject
    {
    private:
        eastl::unordered_map<eastl::string, eastl::intrusive_ptr<IRenderComponent>> mComponentMap;
        eastl::vector<eastl::intrusive_ptr<IRenderComponent>> mComponentsByIndex;
        eastl::vector<RenderComponentResourceGenerationInfo> mComponentGenerations;
        eastl::vector<eastl::string> mComponentNameList;

        eastl::string mRenderSetName;
        eastl::string mVertexComponentName;
        eastl::string mIndexComponentName;
        size_t mVertexComponentIndex = SIZE_MAX;
        size_t mIndexComponentIndex = SIZE_MAX;
        GVM::RHI::IndexFormat mIndexFormat = GVM::RHI::IndexFormat::Uint32;

        GVM::RHI::Device mDevice = nullptr;
        GVM::RHI::Logger mLogger;
        GVM::RHI::BindGroup mBindGroup;
        mutable GVM::RHI::BindGroupLayout mBindGroupLayout;
        GVM::RHI::Buffer mAccessBoundDataBuffer;
        GVM::RHI::Buffer mPatternBuffer;
        eastl::vector<RenderSetAccessBoundData> mLastPublishedAccessBounds;
        uint64_t mAccessBoundGeneration = 0u;
        uint64_t mRecordedAccessBoundGeneration = 0u;
        std::atomic<bool> mDestroyed{false};
        eastl::shared_ptr<std::atomic<bool>> mAliveFlag;
        eastl::shared_ptr<const Private::RenderSetViewData> mPublishedView;
        uint64_t mViewGeneration = 0u;
        std::atomic<uint32_t> mLiveEncoderCount{0};

        eastl::unique_ptr<GPUVector<uint8_t>> mRenderEntityInfoBuffer;
        ProgressiveData<RenderEntityInfo> mRenderEntityInfos;

        eastl::unique_ptr<GPUVector<uint8_t>> mRenderEntityCMDParamsBuffer;
        ProgressiveData<RenderEntityCMDParam> mRenderEntityCMDParamsInfos;
        uint64_t mRenderEntityInfoBufferGenerationCount = 0;
        uint64_t mRenderEntityCMDParamsBufferGenerationCount = 0;

        xGE::Primitive::xFreeList mRenderEntityCMDParamsFreeList;
        xGE::Primitive::xFreeList mEntityFreeList;

        std::atomic<uint32_t> mMaxEntityCounter = 0;
        std::atomic<uint32_t> mMaxCMDParamsCounter = 0;
        std::atomic<uint32_t> mMaxCMDParamsCounterThreadSafe = 0;
        eastl::vector<RenderSetCommandEncoder> mCMDQueue;
        mutable std::mutex mCommandMTX;
        std::mutex mQueueMTX;

        void ensureBindGroupLayoutUnlocked() const;
        void updateBindGroup();
        void initializeMetadataBuffers(GVM::RHI::Device device);
        void createBufferComponent(GVM::RHI::Device device, const RenderComponentCreateInfo &info, uint64_t incrementCount);
        void createTextureComponent(GVM::RHI::Device device, const RenderComponentCreateInfo &info, uint64_t incrementCount);
        void registerComponents(GVM::RHI::Device device, const RenderSetCreateInfo &createInfo);
        RenderEntityIndex allocInternalUnlocked(const RenderSetAllocInfo &info);
        void allocEntityBufferComponentsUnlocked(
            RenderEntityIndex entity,
            const RenderSetAllocInfo &info,
            RenderEntityInfo &entityInfo,
            uint32_t &vertexCount,
            uint32_t &indexCount);
        void allocEntityCmdParamsUnlocked(
            RenderEntityIndex entity,
            uint32_t instanceCount,
            RenderEntityInfo &entityInfo);
        eastl::vector<RenderSetAccessBoundData> buildAccessBoundDataUnlocked() const;
        void appendValidatedRemoveTasksUnlocked(
            const eastl::unordered_set<RenderEntityIndex> &validatedRemoves,
            eastl::vector<ComputePassTaskDescriptor> &computeTasks);
        eastl::shared_ptr<const Private::RenderSetViewData> buildViewDataUnlocked(uint32_t publishableCMDParamsCount) const;
        void resetStateUnlocked();
        bool hasGenerationChangesUnlocked() const;
        void recordGenerationSnapshotUnlocked();
        bool checkUnlocked(RenderEntityIndex entity) const;
        bool isEntityLiveAtVersionUnlocked(RenderEntityIndex entity, uint32_t expectedVersion) const;
        RenderComponentIndexCopyInfo stageEntityCmdParamsCopyUnlocked(
            RenderEntityIndex entity,
            StagingLinearAllocator &allocator,
            bool zeroFill) const;
        void updateRenderSetAccessBoundData();
        void removeUnlocked(RenderEntityIndex entity, bool removeComponentAllocations);

    public:
        RenderSet();
        ~RenderSet() override;
        void create(GVM::RHI::Device device, const RenderSetCreateInfo &createInfo);
        bool check(RenderEntityIndex entity);

        void executeCommand(const AbstractRenderSetCommandEncoder &command);
        AbstractRenderSetCommandEncoder createEncoder();
        /** Tracks a live unsubmitted command encoder bound to this RenderSet. */
        void retainLiveEncoder() noexcept;
        /** Releases a tracked command encoder when it is destroyed or detached. */
        void releaseLiveEncoder() noexcept;
        bool checkComponentResourceName(RenderComponentHandle handle, const eastl::string &name);
        template <class T>
        RenderComponentHandle createRenderComponentHandle(T t) const
        {
            return t + 1;
        }

        eastl::intrusive_ptr<BufferComponent> getBufferComponentByName(const eastl::string &name) const;
        eastl::intrusive_ptr<BufferComponent> getBufferComponentByHandle(RenderComponentHandle handle) const;
        eastl::intrusive_ptr<TextureComponent> getTextureComponentByName(const eastl::string &name) const;
        eastl::intrusive_ptr<TextureComponent> getTextureComponentByHandle(RenderComponentHandle handle) const;

        eastl::intrusive_ptr<IRenderComponent> getComponentByHandle(RenderComponentHandle handle) const;
        eastl::intrusive_ptr<IRenderComponent> getComponentByHandleUnlocked(RenderComponentHandle handle) const;
        eastl::intrusive_ptr<BufferComponent> getBufferComponentByHandleUnlocked(RenderComponentHandle handle) const;
        eastl::intrusive_ptr<TextureComponent> getTextureComponentByHandleUnlocked(RenderComponentHandle handle) const;
        [[nodiscard]] size_t getComponentCount() const;

        [[nodiscard]] bool isDestroyed() const noexcept;
        [[nodiscard]] GVM::RHI::Device getDevice() const noexcept;

        GVM::RHI::BindGroup getBindGroup();
        GVM::RHI::BindGroupLayout getBindGroupLayout() const;
        GVM::RHI::Buffer getVertexBuffer() const;
        GVM::RHI::Buffer getIndexBuffer() const;
        GVM::RHI::Buffer getAccessBoundsBuffer() const;
        GVM::RHI::Buffer getRenderEntityInfoBuffer() const;
        GVM::RHI::Buffer getRenderEntityCMDParamsBuffer() const;
        GVM::RHI::Buffer getRenderEntityInfoBufferUnlocked() const;
        GVM::RHI::Buffer getRenderEntityCMDParamsBufferUnlocked() const;
        [[nodiscard]] GVM::RHI::TextureView getComponentTextureViewByIndex(size_t componentIndex, size_t slotIndex) const;

        [[nodiscard]] eastl::shared_ptr<const Private::RenderSetViewData> createViewData() const;
        [[nodiscard]] RenderSetView<RenderSet> createView() const;

        [[nodiscard]] RenderSetUpdateData prepareUpdateData();

        template <class T>
        [[nodiscard]] RenderSetUpdate<T> prepareUpdateTyped()
        {
            RenderSetUpdateData data = prepareUpdateData();
            return RenderSetUpdate<T>{
                .view = RenderSetView<T>(eastl::move(data.viewData)),
                .computeTasks = eastl::move(data.computeTasks),
                .blitTasks = eastl::move(data.blitTasks),
            };
        }

        [[nodiscard]] RenderSetUpdate<RenderSet> prepareUpdate();

        /** Command-encoder collaboration helpers (each acquires mCommandMTX at most once). */
        RenderSetEncoderAllocResult allocForEncoder(const RenderSetAllocInfo &info, StagingLinearAllocator &staging);
        uint64_t resolveBufferUpdateOffset(
            RenderEntityIndex entity,
            RenderComponentHandle componentHandle,
            uint64_t dataStorageSize,
            uint32_t instanceStartIndex,
            uint32_t instanceCount) const;
        [[nodiscard]] bool tryGetLiveEntityVersion(RenderEntityIndex entity, uint32_t &outVersion) const;
        void removeLiveEntityUnlocked(RenderEntityIndex entity);
        RenderComponentIndexCopyInfo getRenderEntityInfoAllocInfo(RenderEntityIndex entity, StagingLinearAllocator &allocator);
        RenderComponentIndexCopyInfo getRenderEntityCMDParamsAllocInfo(RenderEntityIndex entity, StagingLinearAllocator &allocator);

        /** Read-only inspection getters. */
        [[nodiscard]] RenderEntityInfo readEntityInfo(RenderEntityIndex entity) const;
        [[nodiscard]] RenderEntityCMDParam readCMDParam(uint32_t cmdParamIndex) const;
        [[nodiscard]] uint64_t getRenderEntityInfoBufferGeneration() const;
        [[nodiscard]] uint64_t getRenderEntityCMDParamsBufferGeneration() const;

        uint64_t getCMDParamsCount() const;
        GVM::RHI::IndexFormat getIndexFormat() const;
        int getMaxEntityCount() const;
        GVM::RHI::Submission update();
        void destroy();
    };

    /** Marks intrusive RenderSet handles as non-exportable GPU-resource carriers so CPU leaf tasks cannot capture or export them. */
    template <class T>
        requires(eastl::is_base_of_v<RenderSet, T>)
    struct GraphResourceTraits<eastl::intrusive_ptr<T>>
    {
        static constexpr bool containsResources = true;
        static constexpr bool allowsRootExport = false;
    };
} // namespace GVM::Core
