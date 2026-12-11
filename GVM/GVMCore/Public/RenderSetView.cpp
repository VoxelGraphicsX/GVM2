#include "RenderSetView.hpp"
#include "../Private/PassResourceAccess.hpp"
#include "../Private/RenderSetViewData.hpp"
#include <GVMRHI/GVMAssert.hpp>

namespace GVM::Core
{
    namespace
    {
        [[nodiscard]] RHI::BufferRange toWholeRange(const RHI::Buffer &buffer) noexcept
        {
            return buffer.isNull() ? RHI::BufferRange{} : RHI::BufferRange(buffer, 0u, RHI::WholeSize);
        }

        /** Resolves a component buffer field from viewData as a full-size BufferRange, or empty when out of range. */
        [[nodiscard]] RHI::BufferRange resolveComponentBufferRange(
            const eastl::shared_ptr<const Private::RenderSetViewData> &data,
            size_t componentIndex,
            RHI::Buffer Private::RenderSetViewComponentData::*member) noexcept
        {
            if (data == nullptr || componentIndex >= data->components.size())
            {
                return {};
            }
            return toWholeRange(data->components[componentIndex].*member);
        }
    } // namespace

    RenderSetViewBase::RenderSetViewBase(eastl::shared_ptr<const Private::RenderSetViewData> data)
        : mData(eastl::move(data))
    {
        GVM_REQUIRE(mData != nullptr, "RenderSetView requires non-null view data.");
    }

    bool RenderSetViewBase::isValid() const noexcept
    {
        return mData != nullptr &&
            mData->isOwnerAlive() &&
            !mData->accessBoundsBuffer.isNull();
    }

    RHI::Device RenderSetViewBase::device() const noexcept
    {
        return mData != nullptr ? mData->device : nullptr;
    }

    uint64_t RenderSetViewBase::generation() const noexcept
    {
        return mData != nullptr ? mData->generation : 0u;
    }

    uint64_t RenderSetViewBase::getCMDParamsCount() const noexcept
    {
        return mData != nullptr ? mData->cmdParamsCount : 0u;
    }

    int RenderSetViewBase::getMaxEntityCount() const noexcept
    {
        return mData != nullptr ? mData->maxEntityCount : 0;
    }

    RHI::BufferRange RenderSetViewBase::rawVertexBuffer() const noexcept
    {
        return mData != nullptr ? toWholeRange(mData->vertexBuffer) : RHI::BufferRange{};
    }

    RHI::BufferRange RenderSetViewBase::rawIndexBuffer() const noexcept
    {
        return mData != nullptr ? toWholeRange(mData->indexBuffer) : RHI::BufferRange{};
    }

    RHI::IndexFormat RenderSetViewBase::rawIndexFormat() const noexcept
    {
        return mData != nullptr ? mData->indexFormat : RHI::IndexFormat::Uint32;
    }

    RHI::BufferRange RenderSetViewBase::accessBoundsBufferRange() const noexcept
    {
        return mData != nullptr ? toWholeRange(mData->accessBoundsBuffer) : RHI::BufferRange{};
    }

    RHI::BufferRange RenderSetViewBase::entityInfoBufferRange() const noexcept
    {
        return mData != nullptr ? toWholeRange(mData->entityInfoBuffer) : RHI::BufferRange{};
    }

    RHI::BufferRange RenderSetViewBase::commandParamsBufferRange() const noexcept
    {
        return mData != nullptr ? toWholeRange(mData->cmdParamsBuffer) : RHI::BufferRange{};
    }

    RHI::BufferRange RenderSetViewBase::componentIndexBufferRange(size_t componentIndex) const noexcept
    {
        return resolveComponentBufferRange(mData, componentIndex, &Private::RenderSetViewComponentData::indexBuffer);
    }

    RHI::BufferRange RenderSetViewBase::componentDataBufferRange(size_t componentIndex) const noexcept
    {
        return resolveComponentBufferRange(mData, componentIndex, &Private::RenderSetViewComponentData::dataBuffer);
    }

    RHI::BufferRange RenderSetViewBase::componentBindlessHandleBufferRange(size_t componentIndex) const noexcept
    {
        return resolveComponentBufferRange(mData, componentIndex, &Private::RenderSetViewComponentData::bindlessHandleBuffer);
    }

    void RenderSetViewBase::appendPassReadAccesses(Private::PassResourceUsage &usage) const
    {
        if (mData == nullptr || mData->accessBoundsBuffer.isNull())
        {
            return;
        }
        for (const auto &existing : usage.renderSetViews)
        {
            if (existing.get() == mData.get())
            {
                return;
            }
        }
        usage.renderSetViews.push_back(mData);
    }

    const eastl::shared_ptr<const Private::RenderSetViewData> &RenderSetViewBase::viewData() const noexcept
    {
        return mData;
    }
} // namespace GVM::Core
