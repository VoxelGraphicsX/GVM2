#pragma once
#include "MDefines.hpp"
#include "MArguments.hpp"
#include <EASTL/shared_ptr.h>
#include <EASTL/unordered_set.h>
#include <EASTL/vector.h>
#include <GVMRHI/GVMRHI.hpp>
#include <Metal/Metal.hpp>

namespace GVM::RHI::Metal
{
#if !TARGET_OS_OSX
    struct MDeferredQueryResolve
    {
        QuerySet querySet;
        uint32_t firstQuery = 0u;
        uint32_t queryCount = 0u;
        Buffer destination;
        uint64_t destinationOffset = 0u;
    };

    void executeDeferredQueryResolves(eastl::vector<MDeferredQueryResolve> &resolves) noexcept;
#endif

    class GVM_RHI_TEST_API MCommandEncoder final : public CommandEncoderImpl
    {
    public:
        MCommandEncoder() = default;
        ~MCommandEncoder() override;
        void init(MDevice *device, MTL::CommandBuffer *nativeCommandEncoder, const eastl::string &labelName);
        void begin() override;
        RenderPassEncoder beginRenderPass(const RenderPassDescriptor &pass) override;
        BlitPassEncoder beginBlitPass(const BlitPassDescriptor &pass) override;
        ComputePassEncoder beginComputePass(const ComputePassDescriptor &pass) override;
        void resolveQuerySet(QuerySet querySet, uint32_t firstQuery, uint32_t queryCount, BufferRange destination) override;
        void end() override;
        void commit();
        void validateSubmission(MTL::CommandQueue &queue, bool requireEnded) const;
        void waitUntilCompleted();
        MTL::CommandBuffer *getNativeCommandEncoder() const;
        void notifyPassEnded() noexcept;
        void retainQuerySet(const QuerySet &querySet);
        void retainBuffer(const Buffer &buffer);
        void retainTexture(const Texture &texture);
        void retainTextureView(const TextureView &textureView);
        void retainBindGroup(const BindGroup &bindGroup);
        MArgumentAllocation allocateArguments(Arguments arguments);
        MTL::Fence *acquireBindlessWriteFence();
        MTL::Fence *getBindlessWriteFence() const;
        bool wroteBindlessTexture() const;
#if !TARGET_OS_OSX
        eastl::vector<MDeferredQueryResolve> takePendingQueryResolves();
#endif

    private:
        void ensureCanBeginPass() const;

        MTL::CommandBuffer *mNativeCommandEncoder = nullptr;
        MDevice *mDevice = nullptr;
        eastl::vector<QuerySet> mRetainedQuerySets;
        eastl::vector<Buffer> mRetainedBuffers;
        eastl::vector<Texture> mRetainedTextures;
        eastl::vector<TextureView> mRetainedTextureViews;
        eastl::vector<BindGroup> mRetainedBindGroups;
        eastl::unordered_set<const void *> mRetainedHandleSet;
        const void *mLastRetainedBuffer = nullptr;
        const void *mLastRetainedTexture = nullptr;
        const void *mLastRetainedTextureView = nullptr;
        const void *mLastRetainedBindGroup = nullptr;
        bool mHasOpenPass = false;
        bool mEnded = false;
        bool mCommitted = false;
        bool mWroteBindlessTexture = false;
        NS::SharedPtr<MTL::Fence> mBindlessWriteFence;
#if !TARGET_OS_OSX
        eastl::vector<MDeferredQueryResolve> mPendingQueryResolves;
#endif
        eastl::intrusive_ptr<MArgumentStorage> mArgumentStorage;
    };
} // namespace GVM::RHI::Metal
