#include "GRenderBufferComponent.hpp"
#include <EASTL/algorithm.h>
#include <EASTL/numeric_limits.h>
#include <xGEFoundation/xMath.hpp>

namespace GVM::Core
{
    namespace
    {
        uint64_t checkedMulU64(uint64_t lhs, uint64_t rhs, const char *what)
        {
            GVM_REQUIRE(rhs == 0u || lhs <= (eastl::numeric_limits<uint64_t>::max() / rhs), what);
            return lhs * rhs;
        }

        uint64_t getRequiredBufferStorageSize(uint64_t elementStorageSize, uint64_t dataStorageSize, uint32_t instanceCount)
        {
            const uint64_t instanceStorageSize = checkedMulU64(
                elementStorageSize, uint64_t(instanceCount), "BufferComponent storage size overflowed uint64_t.");
            return eastl::max(dataStorageSize, instanceStorageSize);
        }

        RenderComponentIndexCopyInfo stageComponentIndexCopy(
            RenderEntityIndex entity,
            RenderComponentIndex value,
            StagingLinearAllocator &allocator)
        {
            RenderComponentIndexCopyInfo info{};
            info.GPUBufferDstOffset = entity * sizeof(RenderComponentIndex);
            info.size = sizeof(RenderComponentIndex);
            info.CPUDataSrcOffset = allocator.appendRaw(&value, info.size, alignof(RenderComponentIndex));
            return info;
        }
    } // namespace

    uint64_t BufferComponent::getBlockCountFromDataStorageSize(uint64_t dataStorageSize) const
    {
        GVM_REQUIRE(mElementStorageSize != 0u && mElementCountInBlock != 0u,
            "BufferComponent is not initialized with a valid element size and block size.");
        const uint64_t elementCount = xGE::Math::IntRoundUp(dataStorageSize, mElementStorageSize);
        return xGE::Math::IntAlign(elementCount, mElementCountInBlock);
    }

    void BufferComponent::create(GVM::RHI::Device device, const BufferComponentCreateInfo &info)
    {
        mDevice = device;
        mElementStorageSize = info.dataElementStorageSize;
        mElementCountInBlock = info.dataElementCountInBlock;
        mBufferComponentName = info.bufferComponentName;

        const uint64_t dataGrowthBytes = info.dataElementStorageSize * info.dataElementIncreamentCount;
        mDataBuffer = RenderSetUpdateDetail::createInitialGPUVector(
            device, info.bufferComponentName, info.bufferUsage, dataGrowthBytes, false, 0u);

        const uint64_t indexGrowthBytes = sizeof(RenderComponentIndex) * info.dataElementIncreamentCount;
        mComponentIndexBuffer = RenderSetUpdateDetail::createInitialGPUVector(
            device, info.bufferComponentName + "_Index", GVM::RHI::BufferUsage::Storage, indexGrowthBytes, true, 0xFFu);

        mComponentIndex.create({.dataName = info.bufferComponentName + "_IndexData", .dataElementStorageSize = sizeof(RenderComponentIndex), .dataElementIncreamentCount = info.dataElementIncreamentCount}, RenderComponentNullIndex);
        mEntities.create({.dataName = info.bufferComponentName + "_mEntities", .dataElementStorageSize = sizeof(ComponentUseInfo), .dataElementIncreamentCount = info.dataElementIncreamentCount}, {});
    }

    void BufferComponent::recordEntityAllocation(RenderEntityIndex entity, const ComponentUseInfo &componentUseInfo)
    {
        mEntities.write(entity, componentUseInfo);
        mComponentIndex.write(entity, componentUseInfo.index);
        mComponentIndexBuffer->reserveGPUBytes((entity + 1u) * sizeof(RenderComponentIndex));
        mDataBuffer->reserveGPUBytes((uint64_t(componentUseInfo.index) * mElementStorageSize) + componentUseInfo.bufferStorageSize);
    }

    RenderComponentIndex BufferComponent::alloc(RenderEntityIndex entity, const eastl::string &bufferName, uint64_t dataStorageSize, uint32_t instanceCount)
    {
        GVM_REQUIRE(mElementStorageSize != 0u && mElementCountInBlock != 0u,
            "BufferComponent is not initialized with a valid element size and block size.");
        if (!bufferName.empty())
        {
            const auto existingIt = mBufferUseInfos.find(bufferName);
            if (existingIt != mBufferUseInfos.end())
            {
                if (dataStorageSize != 0u)
                {
                    const uint64_t requiredSize = getRequiredBufferStorageSize(mElementStorageSize, dataStorageSize, instanceCount);
                    GVM_REQUIRE(existingIt->second.bufferStorageSize == requiredSize,
                        "BufferComponent received the same buffer name with a different explicit storage size.");
                }
                existingIt->second.useCount++;
                recordEntityAllocation(entity, ComponentUseInfo{
                    .bufferName = bufferName,
                    .index = existingIt->second.index,
                    .blockCount = existingIt->second.blockCount,
                    .bufferStorageSize = existingIt->second.bufferStorageSize,
                });
                return existingIt->second.index;
            }
        }

        const uint64_t requiredStorageSize = getRequiredBufferStorageSize(mElementStorageSize, dataStorageSize, instanceCount);
        GVM_REQUIRE(requiredStorageSize != 0u, "BufferComponent cannot allocate a new buffer with zero storage size.");
        const uint64_t blockCount = eastl::max<uint64_t>(1u, getBlockCountFromDataStorageSize(requiredStorageSize));
        const RenderComponentIndex index = mFreeList.allocIndex(blockCount);
        if (!bufferName.empty())
        {
            mBufferUseInfos.emplace(bufferName, BufferUseInfo{
                .index = index,
                .blockCount = blockCount,
                .useCount = 1,
                .bufferStorageSize = requiredStorageSize,
            });
        }
        recordEntityAllocation(entity, ComponentUseInfo{
            .bufferName = bufferName,
            .index = index,
            .blockCount = blockCount,
            .bufferStorageSize = requiredStorageSize,
        });
        return index;
    }

    RenderComponentIndexCopyInfo BufferComponent::getComponentIndexAllocInfo(RenderEntityIndex entity, StagingLinearAllocator &allocator)
    {
        if (!mComponentIndex.contains(entity))
        {
            return {};
        }
        return stageComponentIndexCopy(entity, mComponentIndex.read(entity), allocator);
    }

    RenderComponentIndexCopyInfo BufferComponent::getComponentIndexRemoveInfo(
        RenderEntityIndex entity, StagingLinearAllocator &allocator)
    {
        if (!check(entity))
        {
            return {};
        }
        return stageComponentIndexCopy(entity, RenderComponentNullIndex, allocator);
    }

    uint64_t BufferComponent::getPerEntityComponentIndexStorageBytes() const
    {
        return sizeof(RenderComponentIndex);
    }

    GVM::RHI::Buffer BufferComponent::getDataBuffer() const
    {
        return mDataBuffer != nullptr ? mDataBuffer->gpuBuffer() : GVM::RHI::Buffer{};
    }

    GVM::RHI::Buffer BufferComponent::getComponentIndexBuffer() const
    {
        return mComponentIndexBuffer != nullptr ? mComponentIndexBuffer->gpuBuffer() : GVM::RHI::Buffer{};
    }

    uint64_t BufferComponent::getResourceGenerationCounter() const
    {
        return mDataBuffer != nullptr ? mDataBuffer->generation() : 0u;
    }

    uint64_t BufferComponent::getComponentIndexBufferGenerationCounter() const
    {
        return mComponentIndexBuffer != nullptr ? mComponentIndexBuffer->generation() : 0u;
    }

    bool BufferComponent::check(const eastl::string &bufferName) const
    {
        return !bufferName.empty() && mBufferUseInfos.find(bufferName) != mBufferUseInfos.end();
    }

    bool BufferComponent::check(RenderEntityIndex entity) const
    {
        return getComponentIndexByEntity(entity) != RenderComponentNullIndex;
    }

    RenderComponentIndex BufferComponent::getComponentIndexByEntity(RenderEntityIndex entity) const
    {
        RenderComponentIndex result = RenderComponentNullIndex;
        mEntities.withRead(entity, [&result](const ComponentUseInfo &info)
        {
            if (info.bufferStorageSize != 0u)
            {
                result = info.index;
            }
        });
        return result;
    }

    GVM::RHI::BindGroupLayoutEntry BufferComponent::getBindGroupLayoutEntry() const
    {
        GVM::RHI::BindGroupLayoutEntry entry = {};
        entry.visibility = GVM::RHI::ShaderStage::Compute | GVM::RHI::ShaderStage::Vertex | GVM::RHI::ShaderStage::Fragment;
        entry.buffer.type = GVM::RHI::BufferBindingType::Storage;
        entry.buffer.access = GVM::RHI::StorageBufferAccess::ReadWrite;
        entry.maxCount = 1;
        return entry;
    }

    GVM::RHI::BindGroupEntry BufferComponent::getResourceBindGroupEntry() const
    {
        GVM::RHI::BindGroupEntry entry = {};
        entry.buffer = GVM::RHI::BufferRange(getDataBuffer());
        return entry;
    }

    uint64_t BufferComponent::getResourceElementCountForRenderSetAccessBounds() const
    {
        return (mElementStorageSize != 0u && mDataBuffer != nullptr) ? (mDataBuffer->gpuCapacityBytes() / mElementStorageSize) : 0u;
    }

    uint64_t BufferComponent::getComponentIndexElementCountForRenderSetAccessBounds() const
    {
        return mComponentIndexBuffer != nullptr ? (mComponentIndexBuffer->gpuCapacityBytes() / sizeof(RenderComponentIndex)) : 0u;
    }

    uint64_t BufferComponent::getComponentStorageByteByName(const eastl::string &bufferName) const
    {
        const auto res = mBufferUseInfos.find(bufferName);
        GVM_REQUIRE(res != mBufferUseInfos.end(), "BufferComponent::getComponentStorageByteByName failed to find named buffer.");
        return res->second.bufferStorageSize;
    }

    uint64_t BufferComponent::getComponentElementStorageBytes() const
    {
        return mElementStorageSize;
    }

    uint64_t BufferComponent::getDataBufferCopyOffset(RenderEntityIndex entity, uint32_t instanceStartIndex) const
    {
        ComponentUseInfo useInfo = {};
        const bool found = mEntities.withRead(entity, [&useInfo](const ComponentUseInfo &info) { useInfo = info; });
        GVM_REQUIRE(found && useInfo.bufferStorageSize != 0u && useInfo.index != RenderComponentNullIndex,
            "BufferComponent::getDataBufferCopyOffset requires an allocated entity component.");
        return checkedMulU64(
            uint64_t(useInfo.index) + uint64_t(instanceStartIndex),
            mElementStorageSize,
            "BufferComponent::getDataBufferCopyOffset overflowed uint64_t.");
    }

    uint64_t BufferComponent::validateAndResolveUpdateOffset(
        RenderEntityIndex entity,
        uint64_t dataStorageSize,
        uint32_t instanceStartIndex,
        uint32_t instanceCount) const
    {
        ComponentUseInfo useInfo = {};
        const bool found = mEntities.withRead(entity, [&useInfo](const ComponentUseInfo &info) { useInfo = info; });
        GVM_REQUIRE(found && useInfo.bufferStorageSize != 0u && useInfo.index != RenderComponentNullIndex,
            "RenderSet BufferComponent update requires an allocated entity component.");
        GVM_REQUIRE(mElementStorageSize != 0u, "BufferComponent has zero element storage size.");
        const uint64_t requiredStorageSize = checkedMulU64(
            uint64_t(instanceCount), mElementStorageSize, "RenderSet BufferComponent update size overflowed uint64_t.");
        GVM_REQUIRE(dataStorageSize == requiredStorageSize,
            "RenderSet BufferComponent update payload must exactly match its element range.");
        const uint64_t updateByteOffset = checkedMulU64(
            uint64_t(instanceStartIndex), mElementStorageSize, "RenderSet BufferComponent update offset overflowed uint64_t.");
        GVM_REQUIRE(updateByteOffset <= useInfo.bufferStorageSize && dataStorageSize <= useInfo.bufferStorageSize - updateByteOffset,
            "RenderSet BufferComponent update exceeds the entity allocation.");
        return checkedMulU64(
            uint64_t(useInfo.index) + uint64_t(instanceStartIndex),
            mElementStorageSize,
            "RenderSet BufferComponent update destination offset overflowed uint64_t.");
    }

    bool BufferComponent::needsStorageExpansion() const
    {
        return (mComponentIndexBuffer != nullptr && mComponentIndexBuffer->needsExpansion()) ||
            (mDataBuffer != nullptr && mDataBuffer->needsExpansion());
    }

    void BufferComponent::expandStorage(
        GVM::RHI::Device device,
        const GVM::RHI::Buffer &patternBuffer,
        eastl::vector<ComputePassTaskDescriptor> &computeTasks)
    {
        RenderSetUpdateDetail::expandGPUVectorForCompute(device, patternBuffer, mComponentIndexBuffer.get(), true, 0xFFu, computeTasks);
        RenderSetUpdateDetail::expandGPUVectorForCompute(device, patternBuffer, mDataBuffer.get(), false, 0u, computeTasks);
    }

    void BufferComponent::populateViewComponentData(Private::RenderSetViewComponentData &outData) const
    {
        outData.indexBuffer = mComponentIndexBuffer != nullptr ? mComponentIndexBuffer->gpuBuffer() : GVM::RHI::Buffer{};
        outData.dataBuffer = mDataBuffer != nullptr ? mDataBuffer->gpuBuffer() : GVM::RHI::Buffer{};
    }

    void BufferComponent::remove(RenderEntityIndex entity)
    {
        if (!mEntities.contains(entity))
        {
            return;
        }
        const auto componentInfo = mEntities.read(entity);
        if (componentInfo.bufferStorageSize == 0u)
        {
            return;
        }
        auto namedIt = mBufferUseInfos.find(componentInfo.bufferName);
        if (namedIt != mBufferUseInfos.end())
        {
            if (--namedIt->second.useCount == 0)
            {
                mFreeList.collectIndex(namedIt->second.index, namedIt->second.blockCount);
                mBufferUseInfos.erase(namedIt);
            }
        }
        else
        {
            mFreeList.collectIndex(mComponentIndex.read(entity), componentInfo.blockCount);
        }
        mEntities.write(entity, {});
        mComponentIndex.write(entity, RenderComponentNullIndex);
    }

    void BufferComponent::destroy()
    {
        if (mDataBuffer != nullptr)
        {
            mDataBuffer->destroy();
            mDataBuffer.reset();
        }
        if (mComponentIndexBuffer != nullptr)
        {
            mComponentIndexBuffer->destroy();
            mComponentIndexBuffer.reset();
        }
        mComponentIndex.clear();
        mEntities.clear();
        mBufferUseInfos.clear();
        mFreeList.reset();
    }

    const eastl::string &BufferComponent::getComponentName() const noexcept
    {
        return mBufferComponentName;
    }
} // namespace GVM::Core
