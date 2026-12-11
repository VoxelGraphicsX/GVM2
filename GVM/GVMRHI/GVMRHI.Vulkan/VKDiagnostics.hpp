#pragma once

#include "VKCommon.hpp"

#include <GVMRHI/GVMCpuProbe.hpp>
#include <GVMRHI/GVMLogging.hpp>
#include <GVMRHI/Private/LoggingCore.hpp>

#include <EASTL/string.h>
#include <EASTL/vector.h>
#include <cstddef>
#include <cstdint>

namespace GVM::RHI::Vulkan
{
    /** Returns "<unlabeled>" when label is empty, otherwise label.c_str(). */
    inline const char *safeLogLabel(const eastl::string &label) noexcept
    {
        return label.empty() ? "<unlabeled>" : label.c_str();
    }

#if GVM_LOGGING_ENABLED
    /** Appends label to labels when not already present; empty labels log as "<unlabeled>". */
    void appendUniqueLogLabel(eastl::vector<eastl::string> &labels, const eastl::string &label);
    /** Formats up to limit labels separated by '|', returning "<none>" when empty. */
    eastl::string buildLogLabelList(const eastl::vector<eastl::string> &labels, size_t limit = 8u);

    /** Diagnostics counters collected while encoding a compute pass. */
    class VKComputePassDiagnostics final
    {
    public:
        void begin(const Logger &logger) { mCollectDiagnostics = shouldLog(logger, LogLevel::Trace); }
        void recordPipeline(const eastl::string &label)
        {
            ++mPipelineSwitchCount;
            if (mCollectDiagnostics)
            {
                appendUniqueLogLabel(mEncounteredPipelineLabels, label);
            }
        }
        void recordBindGroup(const eastl::string &label)
        {
            if (mCollectDiagnostics)
            {
                appendUniqueLogLabel(mEncounteredBindGroupLabels, label);
            }
        }
        void recordDispatch(uint32_t x, uint32_t y, uint32_t z)
        {
            ++mDispatchCount;
            mHasDispatch = true;
            mLastDispatchWasIndirect = false;
            mLastDispatchX = x;
            mLastDispatchY = y;
            mLastDispatchZ = z;
        }
        void recordIndirectDispatch()
        {
            ++mIndirectDispatchCount;
            mHasDispatch = true;
            mLastDispatchWasIndirect = true;
        }
        void emitEndOfPassLog(VKDevice *device, const void *commandEncoder, vk::CommandBuffer commandBuffer, const eastl::string &passLabel, size_t bindGroupCount) const;

    private:
        eastl::vector<eastl::string> mEncounteredPipelineLabels;
        eastl::vector<eastl::string> mEncounteredBindGroupLabels;
        uint32_t mPipelineSwitchCount = 0u;
        uint32_t mDispatchCount = 0u;
        uint32_t mIndirectDispatchCount = 0u;
        uint32_t mLastDispatchX = 0u;
        uint32_t mLastDispatchY = 0u;
        uint32_t mLastDispatchZ = 0u;
        bool mLastDispatchWasIndirect = false;
        bool mHasDispatch = false;
        bool mCollectDiagnostics = false;
    };

    /** Diagnostics counters collected while replaying a render pass. */
    class VKRenderPassReplayDiagnostics final
    {
    public:
        void begin(const Logger &logger) { mCollectDiagnostics = shouldLog(logger, LogLevel::Trace); }
        void recordPipelineSwitch(const eastl::string &label)
        {
            if (mCollectDiagnostics)
            {
                ++mPipelineSwitchCount;
                appendUniqueLogLabel(mPipelineLabels, label);
            }
        }
        void recordBindGroupSet(const eastl::string &label)
        {
            if (mCollectDiagnostics)
            {
                ++mBindGroupSetCount;
                appendUniqueLogLabel(mBindGroupLabels, label);
            }
        }
        void recordDraw() { mDrawCount += mCollectDiagnostics ? 1u : 0u; }
        void recordDrawIndexed() { mDrawIndexedCount += mCollectDiagnostics ? 1u : 0u; }
        void recordDrawIndirect(bool indexed)
        {
            if (mCollectDiagnostics)
            {
                ++(indexed ? mDrawIndexedIndirectCount : mDrawIndirectCount);
            }
        }
        void emitEndOfReplayLog(VKDevice *device, const void *commandEncoder, vk::CommandBuffer commandBuffer, const eastl::string &passLabel, vk::RenderPass renderPass, vk::Framebuffer framebuffer) const;

    private:
        eastl::vector<eastl::string> mPipelineLabels;
        eastl::vector<eastl::string> mBindGroupLabels;
        uint32_t mPipelineSwitchCount = 0u;
        uint32_t mBindGroupSetCount = 0u;
        uint32_t mDrawCount = 0u;
        uint32_t mDrawIndexedCount = 0u;
        uint32_t mDrawIndirectCount = 0u;
        uint32_t mDrawIndexedIndirectCount = 0u;
        bool mCollectDiagnostics = false;
    };

    /** CPU-only barrier counters emitted by one native encoder's dependency resolution. */
    class TaskDependencyResolverDiagnostics final
    {
    public:
        void reset() { *this = TaskDependencyResolverDiagnostics{}; }
        void recordBufferPrepare() { ++mBufferPrepareCalls; }
        void recordBufferBarrier(bool writes)
        {
            ++mBufferBarrierCount;
            mBufferWriteBarrierCount += writes ? 1u : 0u;
        }
        void recordBufferPipelineBarrierCall() { ++mBufferPipelineBarrierCallCount; }
        void recordTexturePrepare() { ++mTexturePrepareCalls; }
        void recordTexturePrepareSubresource() { ++mTexturePrepareSubresourceCount; }
        void recordTextureBarrierSubresource(bool layoutChanged)
        {
            ++mTextureBarrierSubresourceCount;
            mTextureLayoutBarrierCount += layoutChanged ? 1u : 0u;
        }
        void recordTextureBarriers(size_t count) { mTextureBarrierCount += count; }
        void emitFinalize(const VKQueue &queue, size_t trackedBuffers, size_t trackedTextures);

    private:
        uint64_t mBufferPrepareCalls = 0u;
        uint64_t mBufferBarrierCount = 0u;
        uint64_t mBufferPipelineBarrierCallCount = 0u;
        uint64_t mBufferWriteBarrierCount = 0u;
        uint64_t mTexturePrepareCalls = 0u;
        uint64_t mTexturePrepareSubresourceCount = 0u;
        uint64_t mTextureBarrierCount = 0u;
        uint64_t mTextureBarrierSubresourceCount = 0u;
        uint64_t mTextureLayoutBarrierCount = 0u;
    };
#else
    /** No-op compute pass diagnostics when GVM_LOGGING_ENABLED=0. */
    class VKComputePassDiagnostics final
    {
    public:
        void begin(const Logger &) {}
        void recordPipeline(const eastl::string &) {}
        void recordBindGroup(const eastl::string &) {}
        void recordDispatch(uint32_t, uint32_t, uint32_t) {}
        void recordIndirectDispatch() {}
        void emitEndOfPassLog(VKDevice *, const void *, vk::CommandBuffer, const eastl::string &, size_t) const {}
    };

    /** No-op render pass replay diagnostics when GVM_LOGGING_ENABLED=0. */
    class VKRenderPassReplayDiagnostics final
    {
    public:
        void begin(const Logger &) {}
        void recordPipelineSwitch(const eastl::string &) {}
        void recordBindGroupSet(const eastl::string &) {}
        void recordDraw() {}
        void recordDrawIndexed() {}
        void recordDrawIndirect(bool) {}
        void emitEndOfReplayLog(VKDevice *, const void *, vk::CommandBuffer, const eastl::string &, vk::RenderPass, vk::Framebuffer) const {}
    };

    /** No-op dependency resolver diagnostics when GVM_LOGGING_ENABLED=0. */
    class TaskDependencyResolverDiagnostics final
    {
    public:
        void reset() {}
        void recordBufferPrepare() {}
        void recordBufferBarrier(bool) {}
        void recordBufferPipelineBarrierCall() {}
        void recordTexturePrepare() {}
        void recordTexturePrepareSubresource() {}
        void recordTextureBarrierSubresource(bool) {}
        void recordTextureBarriers(size_t) {}
        void emitFinalize(const VKQueue &, size_t, size_t) {}
    };
#endif
} // namespace GVM::RHI::Vulkan
