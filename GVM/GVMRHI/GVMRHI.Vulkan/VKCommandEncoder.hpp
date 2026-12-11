#pragma once

#include "VKCommon.hpp"
#include "VKArguments.hpp"
#include "VKTaskDependencyResolver.hpp"
#include "VKDescriptorManager.hpp"

#include <EASTL/shared_ptr.h>
#include <EASTL/unique_ptr.h>
#include <EASTL/unordered_set.h>
#include <EASTL/vector.h>

namespace GVM::RHI::Vulkan
{
    struct VKOwnershipRelease;

    class VKQuerySet;
    class VKQueueCommandContextPool;

    class VKCommandEncoder final : public CommandEncoderImpl
    {
    public:
        VKCommandEncoder() = default;
        ~VKCommandEncoder() override;

        void init(VKQueue &queue, eastl::shared_ptr<VKCommandBufferContext> commandContext);

        void begin() override;
        RenderPassEncoder beginRenderPass(const RenderPassDescriptor &pass) override;
        BlitPassEncoder beginBlitPass(const BlitPassDescriptor &pass) override;
        ComputePassEncoder beginComputePass(const ComputePassDescriptor &pass) override;
        void resolveQuerySet(QuerySet querySet, uint32_t firstQuery, uint32_t queryCount, BufferRange destination) override;
        /// Finalizes and closes the native Vulkan command buffer on the calling thread.
        void end() override;
        /** Copies validated Args to an interval retained until timeline completion. */
        VKArgumentAllocation allocateArguments(Arguments arguments);

        void retainBindGroup(BindGroup bindGroup);
        void retainRenderPipeline(RenderPipeline pipeline);
        void retainComputePipeline(ComputePipeline pipeline);
        void retainQuerySet(QuerySet querySet);
        /** Clears the encoder's retained buffer, texture, and texture-view handles. */
        void releaseRetainedResourceReferences();

        void retainBuffer(Buffer buffer);
        void retainTexture(Texture texture);
        void retainTextureView(TextureView view);
        void retainNativeResource(eastl::shared_ptr<void> resource);
        /** Records pass completion for nested-pass and open-pass teardown checking. */
        void notifyPassEnded() noexcept;
        /** Validates that the pass end-of-pass timestamp query index is not already written in this encoder. */
        void validateEndPassTimestamp(const PassTimestampWrites &timestampWrites) const;
        /** Records a timestamp directly into the command buffer; call beginning first to reset both indices. */
        void writePassTimestamp(const PassTimestampWrites &timestampWrites, bool beginning, vk::PipelineStageFlagBits2 stage);
        void onSubmitted();
        void onExecutionCompleted();
        /// Appends entry synchronization followed by the body, updating resource history in place.
        void appendSubmissionCommands(VKResourceStateDB &state, eastl::vector<vk::CommandBuffer> &commands);
        /// Records a release-only native command buffer retaining consumer captures until the release retires.
        void recordOwnershipRelease(const VKOwnershipRelease &release);
        /// Appends presentation synchronization after the last body using the submission's complete resource history.
        void appendPresentTransition(VKResourceStateDB &state, const VKTexture &texture, eastl::vector<vk::CommandBuffer> &commands);
        eastl::shared_ptr<VKCommandBufferContext> takeCommandBufferContext();

        [[nodiscard]] VKTaskDependencyResolver &getTaskDependencyResolver();
        [[nodiscard]] VKTransientDescriptorAllocator &getTransientDescriptorAllocator();
        [[nodiscard]] vk::CommandBuffer getNativeCommandBuffer() const;
        [[nodiscard]] bool isEnded() const;
        [[nodiscard]] bool isSubmitted() const;
        [[nodiscard]] VKQueue *getQueue() const;
        [[nodiscard]] size_t getRetainedBufferCount() const;
        [[nodiscard]] size_t getRetainedTextureCount() const;
        [[nodiscard]] const eastl::vector<Texture> &getRetainedTextures() const;
        [[nodiscard]] const eastl::vector<QuerySet> &getRetainedQuerySets() const;

    private:
        /** Borrows the identity of a query set retained by its timestamp command. */
        struct WrittenTimestampQuery
        {
            const QuerySetImpl *querySet = nullptr;
            uint32_t index = QuerySetIndexUndefined;
        };

        struct ResetTimestampQueryRange
        {
            QuerySet querySet = nullptr;
            uint32_t firstIndex = QuerySetIndexUndefined;
            uint32_t count = 0u;
        };

        /** Begins native Vulkan command buffer recording lazily before the first native command. */
        void ensureNativeBegun();
        /// Records submission-only barriers in a cached command buffer after body recording has finished.
        void recordSubmissionBarriers(vk::CommandBuffer &commandBuffer,
            const eastl::vector<vk::BufferMemoryBarrier2> &buffers, const eastl::vector<vk::ImageMemoryBarrier2> &images);
        void ensureRecordable(const char *apiName) const;
        void ensureCanBeginPass(const char *apiName) const;
        void resetPassTimestampQueriesIfNeeded(VKQuerySet &vkQuerySet, QuerySet querySet, const PassTimestampWrites &timestampWrites);
        bool hasResetTimestampQuery(const QuerySet &querySet, uint32_t index) const;
        bool hasWrittenTimestampQuery(const QuerySet &querySet, uint32_t index) const;

        eastl::unique_ptr<VKArgumentStorage> mArgumentStorage;
        VKQueue *mQueue = nullptr;
        VKDevice *mDevice = nullptr;
        eastl::weak_ptr<VKQueueCommandContextPool> mCommandContextPool;
        eastl::shared_ptr<VKCommandBufferContext> mCommandContext;
        vk::CommandBuffer mCommandBuffer;
        eastl::vector<BindGroup> mRetainedBindGroups;
        eastl::vector<RenderPipeline> mRetainedRenderPipelines;
        eastl::vector<ComputePipeline> mRetainedComputePipelines;
        eastl::vector<QuerySet> mRetainedQuerySets;
        eastl::vector<Buffer> mRetainedBuffers;
        eastl::vector<Texture> mRetainedTextures;
        eastl::vector<TextureView> mRetainedTextureViews;
        eastl::vector<eastl::shared_ptr<void>> mRetainedNativeResources;
        eastl::unordered_set<const void *> mRetainedHandleSet;
        const void *mLastRetainedBuffer = nullptr;
        const void *mLastRetainedTexture = nullptr;
        const void *mLastRetainedTextureView = nullptr;
        const void *mLastRetainedBindGroup = nullptr;
        eastl::vector<ResetTimestampQueryRange> mResetTimestampQueryRanges;
        eastl::vector<WrittenTimestampQuery> mWrittenTimestampQueries;
        VKTaskDependencyResolver mTaskDependencyResolver;
        VKTransientDescriptorAllocator mTransientDescriptorAllocator;
        bool mHasOpenPass = false;
        bool mNativeBegun = false;
        bool mBegan = false;
        bool mEnded = false;
        bool mSubmitted = false;
        bool mExecutionCompleted = false;
    };
} // namespace GVM::RHI::Vulkan
