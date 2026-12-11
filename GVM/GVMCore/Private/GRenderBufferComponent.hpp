#pragma once
#include "GGPUVector.hpp"
#include "GRenderComponent.hpp"
#include <EASTL/unique_ptr.h>

namespace GVM::Core
{
    struct BufferComponentCreateInfo
    {
        eastl::string bufferComponentName;
        uint64_t dataElementStorageSize = 0;
        uint64_t dataElementCountInBlock = 1;
        uint64_t dataElementIncreamentCount = 10000;
        GVM::RHI::BufferUsageFlags bufferUsage = GVM::RHI::BufferUsage::None;
    };

    class GVM_CORE_API BufferComponent final : public IRenderComponent
    {
        struct BufferUseInfo
        {
            RenderComponentIndex index = RenderComponentNullIndex;
            uint64_t blockCount = 0;
            int64_t useCount = 0;
            uint64_t bufferStorageSize = 0;
        };
        struct ComponentUseInfo
        {
            eastl::string bufferName;
            RenderComponentIndex index = RenderComponentNullIndex;
            uint64_t blockCount = 0;
            uint64_t bufferStorageSize = 0;
        };

        eastl::string mBufferComponentName;
        eastl::unique_ptr<GPUVector<uint8_t>> mDataBuffer;
        eastl::unique_ptr<GPUVector<uint8_t>> mComponentIndexBuffer;
        ProgressiveData<uint32_t> mComponentIndex;
        ProgressiveData<ComponentUseInfo> mEntities;
        eastl::unordered_map<eastl::string, BufferUseInfo> mBufferUseInfos;
        xGE::Primitive::xFreeList mFreeList;
        uint64_t mElementStorageSize = 0;
        uint64_t mElementCountInBlock = 0;
        GVM::RHI::Device mDevice = nullptr;

        uint64_t getBlockCountFromDataStorageSize(uint64_t dataStorageSize) const;
        void recordEntityAllocation(RenderEntityIndex entity, const ComponentUseInfo &componentUseInfo);

    public:
        [[nodiscard]] RenderComponentType getComponentType() const noexcept override { return RenderComponentType::BufferComponent; }

        void create(GVM::RHI::Device device, const BufferComponentCreateInfo &info);

        [[nodiscard]] const eastl::string &getComponentName() const noexcept;
        RenderComponentIndex alloc(RenderEntityIndex entity, const eastl::string &bufferName, uint64_t dataStorageSize, uint32_t instanceCount);
        RenderComponentIndexCopyInfo getComponentIndexAllocInfo(RenderEntityIndex entity, StagingLinearAllocator &allocator) override;
        RenderComponentIndexCopyInfo getComponentIndexRemoveInfo(RenderEntityIndex entity, StagingLinearAllocator &allocator) override;
        uint64_t getPerEntityComponentIndexStorageBytes() const override;
        uint64_t getDataBufferCopyOffset(RenderEntityIndex entity, uint32_t instanceStartIndex) const;
        uint64_t validateAndResolveUpdateOffset(
            RenderEntityIndex entity,
            uint64_t dataStorageSize,
            uint32_t instanceStartIndex,
            uint32_t instanceCount) const;

        GVM::RHI::Buffer getDataBuffer() const override;
        GVM::RHI::Buffer getComponentIndexBuffer() const override;
        uint64_t getResourceGenerationCounter() const override;
        uint64_t getComponentIndexBufferGenerationCounter() const override;
        bool check(const eastl::string &bufferName) const override;
        bool check(RenderEntityIndex entity) const override;
        RenderComponentIndex getComponentIndexByEntity(RenderEntityIndex entity) const;
        GVM::RHI::BindGroupLayoutEntry getBindGroupLayoutEntry() const override;
        GVM::RHI::BindGroupEntry getResourceBindGroupEntry() const override;
        uint64_t getComponentIndexElementCountForRenderSetAccessBounds() const override;
        uint64_t getResourceElementCountForRenderSetAccessBounds() const override;
        uint64_t getComponentStorageByteByName(const eastl::string &bufferName) const;
        uint64_t getComponentElementStorageBytes() const;

        bool needsStorageExpansion() const override;
        void expandStorage(
            GVM::RHI::Device device,
            const GVM::RHI::Buffer &patternBuffer,
            eastl::vector<ComputePassTaskDescriptor> &computeTasks) override;
        void populateViewComponentData(Private::RenderSetViewComponentData &outData) const override;

        void remove(RenderEntityIndex entity) override;
        void destroy() override;
    };
} // namespace GVM::Core
