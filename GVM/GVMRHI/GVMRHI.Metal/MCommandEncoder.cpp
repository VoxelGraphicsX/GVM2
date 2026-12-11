#include "MCommandEncoder.hpp"
#include "MBindGroup.hpp"
#include "MBlitPassEncoder.hpp"
#include "MBuffer.hpp"
#include "MComputePassEncoder.hpp"
#include "MDevice.hpp"
#include "MQuerySet.hpp"
#include "MRenderPassEncoder.hpp"
#include <EASTL/make_intrusive.h>
#include <cstring>
#if !TARGET_OS_OSX
#include <objc/message.h>
#endif

namespace GVM::RHI::Metal
{
    namespace
    {
        /** Retains all RHI handles referenced by a committed Metal command buffer until GPU completion. */
        struct RetainedCommandResources
        {
            eastl::vector<QuerySet> querySets;
            eastl::vector<Buffer> buffers;
            eastl::vector<Texture> textures;
            eastl::vector<TextureView> textureViews;
            eastl::vector<BindGroup> bindGroups;
        };

        /** Deduplicates and retains one handle using a last-seen fast path and per-encoder set. */
        template <typename HandleT>
        void retainUniqueHandle(
            const HandleT &handle,
            const void *&lastRetained,
            eastl::unordered_set<const void *> &seen,
            eastl::vector<HandleT> &storage)
        {
            const void *raw = handle.get();
            if (raw == nullptr || raw == lastRetained)
            {
                return;
            }
            lastRetained = raw;
            if (seen.insert(raw).second)
            {
                storage.push_back(handle);
            }
        }
    } // namespace

#if !TARGET_OS_OSX
    void executeDeferredQueryResolves(eastl::vector<MDeferredQueryResolve> &resolves) noexcept
    {
        const auto autoreleasePool = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
        static const SEL kBytesSelector = sel_registerName("bytes");
        for (const auto &entry : resolves)
        {
            auto *qs = static_cast<MQuerySet *>(entry.querySet.get());
            auto *dst = static_cast<MBuffer *>(entry.destination.get());
            if (qs == nullptr || dst == nullptr || qs->getNativeCounterSampleBuffer() == nullptr || dst->getNativeBuffer() == nullptr)
            {
                continue;
            }
            auto *dstBase = static_cast<uint8_t *>(dst->getNativeBuffer()->contents());
            if (dstBase == nullptr)
            {
                continue;
            }
            const uint64_t bytes = static_cast<uint64_t>(entry.queryCount) * qs->getResultStrideBytes();
            NS::Data *data = qs->getNativeCounterSampleBuffer()->resolveCounterRange(NS::Range(entry.firstQuery, entry.queryCount));
            const void *srcBytes = data != nullptr
                ? reinterpret_cast<const void *(*)(const void *, SEL)>(objc_msgSend)(data, kBytesSelector)
                : nullptr;
            if (srcBytes != nullptr && data->length() >= bytes)
            {
                std::memcpy(dstBase + entry.destinationOffset, srcBytes, bytes);
            }
            else
            {
                std::memset(dstBase + entry.destinationOffset, 0, bytes);
            }
        }
        resolves.clear();
    }
#endif

    MCommandEncoder::~MCommandEncoder()
    {
        GVM_REQUIRE(!mHasOpenPass,
            "MCommandEncoder destroyed while a pass encoder is still open; call end() on the pass encoder before releasing the command encoder.");
        if (!mCommitted && mArgumentStorage != nullptr)
        {
            mArgumentStorage->releasePagesNative();
        }
        mBindlessWriteFence.reset();
#if !TARGET_OS_OSX
        mPendingQueryResolves.clear();
#endif
        if (mNativeCommandEncoder != nullptr)
        {
            mNativeCommandEncoder->release();
            mNativeCommandEncoder = nullptr;
        }
        mDevice = nullptr;
    }

    void MCommandEncoder::init(MDevice *device, MTL::CommandBuffer *nativeCommandEncoder, const eastl::string &labelName)
    {
        const auto autoreleasePool = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
        GVM_REQUIRE(nativeCommandEncoder != nullptr, "MCommandEncoder::init failed to allocate a native Metal command buffer.");
        mDevice = device;
        mNativeCommandEncoder = nativeCommandEncoder;
        mNativeCommandEncoder->retain();
        mLabelName = labelName;
        mNativeCommandEncoder->setLabel(NS::String::string(mLabelName.c_str(), NS::UTF8StringEncoding));
    }

    void MCommandEncoder::begin() {}

    RenderPassEncoder MCommandEncoder::beginRenderPass(const RenderPassDescriptor &pass)
    {
        ensureCanBeginPass();
        auto encoder = eastl::make_intrusive<MRenderPassEncoder>();
        encoder->init(mDevice, this, pass);
        mHasOpenPass = true;
        return encoder;
    }

    BlitPassEncoder MCommandEncoder::beginBlitPass(const BlitPassDescriptor &pass)
    {
        ensureCanBeginPass();
        auto encoder = eastl::make_intrusive<MBlitPassEncoder>();
        encoder->init(mDevice, this, pass);
        mHasOpenPass = true;
        return encoder;
    }

    ComputePassEncoder MCommandEncoder::beginComputePass(const ComputePassDescriptor &pass)
    {
        ensureCanBeginPass();
        auto encoder = eastl::make_intrusive<MComputePassEncoder>();
        encoder->init(mDevice, this, pass);
        mHasOpenPass = true;
        return encoder;
    }

    void MCommandEncoder::resolveQuerySet(QuerySet querySet, uint32_t firstQuery, uint32_t queryCount, BufferRange destination)
    {
        const auto autoreleasePool = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
        GVM_REQUIRE(mNativeCommandEncoder != nullptr && !mEnded,
            "MCommandEncoder::resolveQuerySet requires an open command encoder.");
        GVM_REQUIRE(!mHasOpenPass, "MCommandEncoder::resolveQuerySet cannot run while a pass encoder is open.");
        if (queryCount == 0u)
        {
            return;
        }
        auto *metalQuerySet = static_cast<MQuerySet *>(querySet.get());
        GVM_REQUIRE(metalQuerySet != nullptr, "MCommandEncoder::resolveQuerySet requires a valid Metal query set.");
        GVM_REQUIRE(firstQuery <= metalQuerySet->getCount() && queryCount <= (metalQuerySet->getCount() - firstQuery),
            "MCommandEncoder::resolveQuerySet query range exceeds the query set count.");
        const uint32_t stride = metalQuerySet->getResultStrideBytes();
        GVM_REQUIRE(stride != 0u && (destination.offset % stride) == 0u,
            "MCommandEncoder::resolveQuerySet requires destination offset alignment matching the query result stride.");
        auto *dstBuffer = static_cast<MBuffer *>(destination.buffer.get());
        GVM_REQUIRE(dstBuffer != nullptr && (dstBuffer->getUsage() & BufferUsage::QueryResolve) != 0u,
            "MCommandEncoder::resolveQuerySet requires a Metal destination buffer with BufferUsage::QueryResolve.");
        const uint64_t resolveBytes = static_cast<uint64_t>(queryCount) * stride;
        const uint64_t storageSize = dstBuffer->getStorageSize();
        GVM_REQUIRE(destination.offset <= storageSize &&
            (destination.size == WholeSize || destination.size >= resolveBytes) &&
            (storageSize - destination.offset) >= resolveBytes,
            "MCommandEncoder::resolveQuerySet destination buffer range is too small.");

#if !TARGET_OS_OSX
        const bool writtenInThisEncoder = mRetainedHandleSet.find(querySet.get()) != mRetainedHandleSet.end();
#endif
        retainQuerySet(querySet);
        retainBuffer(destination.buffer);
#if !TARGET_OS_OSX
        if (writtenInThisEncoder)
        {
            mPendingQueryResolves.push_back(MDeferredQueryResolve{
                .querySet = querySet,
                .firstQuery = firstQuery,
                .queryCount = queryCount,
                .destination = destination.buffer,
                .destinationOffset = destination.offset,
            });
            return;
        }
#endif
        auto *blit = mNativeCommandEncoder->blitCommandEncoder();
        blit->resolveCounters(metalQuerySet->getNativeCounterSampleBuffer(), NS::Range(firstQuery, queryCount), dstBuffer->getNativeBuffer(), destination.offset);
        blit->endEncoding();
    }

    void MCommandEncoder::end()
    {
        GVM_REQUIRE(!mHasOpenPass, "MCommandEncoder::end cannot close a command buffer while a pass encoder is still open.");
        mEnded = true;
    }

    void MCommandEncoder::validateSubmission(MTL::CommandQueue &queue, bool requireEnded) const
    {
        GVM_REQUIRE(mNativeCommandEncoder != nullptr && mNativeCommandEncoder->commandQueue() == &queue &&
            !mCommitted && (!requireEnded || mEnded),
            "Submission requires closed, unsubmitted encoders from this queue.");
        GVM_REQUIRE(!mHasOpenPass, "Submission requires all pass encoders to be ended first.");
    }

    void MCommandEncoder::commit()
    {
        GVM_REQUIRE(!mCommitted, "Metal command encoder was already submitted.");
        GVM_REQUIRE(!mHasOpenPass, "Close all passes before submitting a Metal command encoder.");
        eastl::shared_ptr<RetainedCommandResources> retained;
        if (!mRetainedQuerySets.empty() || !mRetainedBuffers.empty() || !mRetainedTextures.empty() ||
            !mRetainedTextureViews.empty() || !mRetainedBindGroups.empty())
        {
            retained = eastl::make_shared<RetainedCommandResources>();
            retained->querySets = eastl::move(mRetainedQuerySets);
            retained->buffers = eastl::move(mRetainedBuffers);
            retained->textures = eastl::move(mRetainedTextures);
            retained->textureViews = eastl::move(mRetainedTextureViews);
            retained->bindGroups = eastl::move(mRetainedBindGroups);
        }
        mRetainedHandleSet.clear();
        mLastRetainedBuffer = mLastRetainedTexture = mLastRetainedTextureView = mLastRetainedBindGroup = nullptr;

        auto storage = mArgumentStorage;
#if !TARGET_OS_OSX
        eastl::shared_ptr<eastl::vector<MDeferredQueryResolve>> deferredQueries;
        if (!mPendingQueryResolves.empty())
        {
            deferredQueries = eastl::make_shared<eastl::vector<MDeferredQueryResolve>>(eastl::move(mPendingQueryResolves));
        }
#endif
        const auto tracker = mDevice != nullptr ? mDevice->getCompletionHandlerTracker() : nullptr;
#if !TARGET_OS_OSX
        const bool needsHandler = (storage != nullptr || retained != nullptr || deferredQueries != nullptr);
#else
        const bool needsHandler = (storage != nullptr || retained != nullptr);
#endif
        if (needsHandler)
        {
#if !TARGET_OS_OSX
            mNativeCommandEncoder->addCompletedHandler([storage, retained, deferredQueries, tracker](MTL::CommandBuffer *) mutable
            {
                if (deferredQueries != nullptr)
                {
                    executeDeferredQueryResolves(*deferredQueries);
                    deferredQueries.reset();
                }
#else
            mNativeCommandEncoder->addCompletedHandler([storage, retained, tracker](MTL::CommandBuffer *) mutable
            {
#endif
                if (storage != nullptr)
                {
                    storage->complete();
                    storage.reset();
                }
                retained.reset();
                if (tracker != nullptr)
                {
                    tracker->end();
                }
            });
        }
        if (mDevice != nullptr)
        {
            mDevice->flushResidencySetIfNeeded();
        }
        if (storage != nullptr)
        {
            storage->markSubmitted();
        }
        if (needsHandler && tracker != nullptr)
        {
            tracker->begin();
        }
        mCommitted = true;
        mNativeCommandEncoder->commit();
    }

    void MCommandEncoder::waitUntilCompleted() { mNativeCommandEncoder->waitUntilCompleted(); }
    MTL::CommandBuffer *MCommandEncoder::getNativeCommandEncoder() const { return mNativeCommandEncoder; }
    void MCommandEncoder::notifyPassEnded() noexcept
    {
        mHasOpenPass = false;
    }
#if !TARGET_OS_OSX
    eastl::vector<MDeferredQueryResolve> MCommandEncoder::takePendingQueryResolves()
    {
        return eastl::move(mPendingQueryResolves);
    }
#endif
    MTL::Fence *MCommandEncoder::getBindlessWriteFence() const { return mBindlessWriteFence.get(); }
    bool MCommandEncoder::wroteBindlessTexture() const { return mWroteBindlessTexture; }

    MTL::Fence *MCommandEncoder::acquireBindlessWriteFence()
    {
        mWroteBindlessTexture = true;
        if (!mBindlessWriteFence && mDevice != nullptr && mDevice->getNativeDevice() != nullptr)
        {
            mBindlessWriteFence = NS::TransferPtr(mDevice->getNativeDevice()->newFence());
        }
        return mBindlessWriteFence.get();
    }

    void MCommandEncoder::ensureCanBeginPass() const
    {
        GVM_REQUIRE(!mEnded && !mCommitted, "Cannot begin a pass after the command encoder has ended.");
        GVM_REQUIRE(!mHasOpenPass, "Cannot nest pass encoders on a Metal command encoder.");
    }

    void MCommandEncoder::retainQuerySet(const QuerySet &q)
    {
        const void *unused = nullptr;
        retainUniqueHandle(q, unused, mRetainedHandleSet, mRetainedQuerySets);
    }

    void MCommandEncoder::retainBuffer(const Buffer &b) { retainUniqueHandle(b, mLastRetainedBuffer, mRetainedHandleSet, mRetainedBuffers); }
    void MCommandEncoder::retainTexture(const Texture &t) { retainUniqueHandle(t, mLastRetainedTexture, mRetainedHandleSet, mRetainedTextures); }
    void MCommandEncoder::retainTextureView(const TextureView &v) { retainUniqueHandle(v, mLastRetainedTextureView, mRetainedHandleSet, mRetainedTextureViews); }
    void MCommandEncoder::retainBindGroup(const BindGroup &g) { retainUniqueHandle(g, mLastRetainedBindGroup, mRetainedHandleSet, mRetainedBindGroups); }

    MArgumentAllocation MCommandEncoder::allocateArguments(Arguments arguments)
    {
        GVM_REQUIRE(!mEnded && !mCommitted, "Cannot record Args after the Metal command encoder has ended.");
        if (mArgumentStorage == nullptr)
        {
            mArgumentStorage = eastl::make_intrusive<MArgumentStorage>(mDevice->getArgumentPagePool());
        }
        return mArgumentStorage->allocate(*mDevice, eastl::move(arguments));
    }
} // namespace GVM::RHI::Metal
