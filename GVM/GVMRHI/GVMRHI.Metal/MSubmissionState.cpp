#include "MSubmissionState.hpp"
#include "MBuffer.hpp"
#include "MDevice.hpp"
#include "MTexture.hpp"
#include <EASTL/algorithm.h>
#include <chrono>
#include <cstring>

namespace GVM::RHI::Metal
{
    namespace
    {
        /** Shared condition gate used by MSubmissionState::waitAny to wake on first completion. */
        struct WaitAnySharedGate
        {
            std::mutex mutex;
            std::condition_variable cv;
            bool triggered = false;

            void notify()
            {
                {
                    std::lock_guard lock(mutex);
                    triggered = true;
                }
                cv.notify_all();
            }
        };

        /** RAII guard that removes all registered waitAny callbacks on scope exit. */
        struct WaitAnyListenerGuard
        {
            eastl::vector<eastl::pair<MSubmissionState *, uint64_t>> peerTokens;
            const Private::HostTimelineState *hostTimeline = nullptr;
            uint64_t hostToken = 0u;

            ~WaitAnyListenerGuard()
            {
                if (hostTimeline != nullptr && hostToken != 0u)
                {
                    hostTimeline->removeListener(hostToken);
                }
                for (const auto &entry : peerTokens)
                {
                    if (entry.first != nullptr && entry.second != 0u)
                    {
                        entry.first->removeWaiterCallback(entry.second);
                    }
                }
            }
        };
        /** Extracts the localized error string from a failed Metal command buffer, or fallback. */
        const char *commandBufferErrorText(const MTL::CommandBuffer *cb, const char *fallback)
        {
            const auto *error = cb != nullptr ? cb->error() : nullptr;
            const auto *desc = error != nullptr ? error->localizedDescription() : nullptr;
            const char *text = desc != nullptr ? desc->cString(NS::UTF8StringEncoding) : nullptr;
            return text != nullptr ? text : fallback;
        }
    } // namespace

    MSubmissionState::MSubmissionState(
        eastl::vector<NS::SharedPtr<MTL::CommandBuffer>> buffers,
        NS::SharedPtr<MTL::Event> event,
        uint64_t eventValue,
        uint64_t deviceId,
        eastl::shared_ptr<MCompletionHandlerTracker> completionTracker)
        : mBuffers(eastl::move(buffers)), mEvent(eastl::move(event)), mEventValue(eventValue)
        , mDeviceId(deviceId), mCompletionTracker(eastl::move(completionTracker))
        , mRemainingBuffers(mBuffers.size()), mCallbacksFired(mBuffers.empty()) {}

    void MSubmissionState::arm()
    {
        const eastl::weak_ptr<MSubmissionState> weak = shared_from_this();
        const auto tracker = mCompletionTracker;
        for (const auto &buffer : mBuffers)
        {
            if (tracker != nullptr)
            {
                tracker->begin();
            }
            buffer->addCompletedHandler([weak, tracker](MTL::CommandBuffer *)
            {
                if (const auto state = weak.lock())
                {
                    state->notifyCompletion();
                }
                if (tracker != nullptr)
                {
                    tracker->end();
                }
            });
        }
    }

    void MSubmissionState::setPostCompleteHook(eastl::function<void()> hook)
    {
        mPostCompleteHook = eastl::move(hook);
        mHasPostCompleteHook = static_cast<bool>(mPostCompleteHook);
    }

    void MSubmissionState::runPostCompleteIfNeeded() const noexcept
    {
        if (mHasPostCompleteHook)
        {
            std::call_once(mPostCompleteOnce, [this]()
            {
                if (mPostCompleteHook)
                {
                    mPostCompleteHook();
                    mPostCompleteHook = {};
                }
            });
        }
    }

    void MSubmissionState::notifyCompletion()
    {
        eastl::shared_ptr<MSubmissionState> releaseSelf;
        eastl::vector<CallbackEntry> callbacks;
        bool allDone = false;
        {
            std::lock_guard lock(mMutex);
            ++mNotifications;
            if (mRemainingBuffers > 0u && --mRemainingBuffers == 0u)
            {
                allDone = true;
                mCallbacksFired = true;
                callbacks.swap(mCallbacks);
                releaseSelf = eastl::move(mCallbackSelfKeepAlive);
            }
        }
        if (allDone)
        {
            runPostCompleteIfNeeded();
        }
        mCompleted.notify_all();
        for (auto &entry : callbacks)
        {
            if (entry.callback)
            {
                entry.callback();
            }
        }
    }

    uint64_t MSubmissionState::timelineValue() const noexcept { return mEventValue; }
    bool MSubmissionState::hasNativeCompletionCallback() const noexcept { return true; }

    uint64_t MSubmissionState::addWaiterCallback(eastl::function<void()> callback)
    {
        if (!callback)
        {
            return 0u;
        }
        bool fireInline = false;
        uint64_t token = 0u;
        {
            std::lock_guard lock(mMutex);
            if (mCallbacksFired)
            {
                fireInline = true;
            }
            else
            {
                token = mNextCallbackToken++;
                mCallbacks.push_back({token, eastl::move(callback)});
                if (!mCallbackSelfKeepAlive)
                {
                    mCallbackSelfKeepAlive = shared_from_this();
                }
            }
        }
        if (fireInline)
        {
            runPostCompleteIfNeeded();
            callback();
        }
        return token;
    }

    void MSubmissionState::removeWaiterCallback(uint64_t token) noexcept
    {
        if (token == 0u)
        {
            return;
        }
        eastl::shared_ptr<MSubmissionState> releaseSelf;
        eastl::function<void()> removed;
        std::lock_guard lock(mMutex);
        for (size_t i = 0u; i < mCallbacks.size(); ++i)
        {
            if (mCallbacks[i].token == token)
            {
                removed = eastl::move(mCallbacks[i].callback);
                mCallbacks[i] = eastl::move(mCallbacks.back());
                mCallbacks.pop_back();
                break;
            }
        }
        if (mCallbacks.empty())
        {
            releaseSelf = eastl::move(mCallbackSelfKeepAlive);
        }
    }

    bool MSubmissionState::tryAddNativeCompletionCallback(eastl::function<void()> callback)
    {
        (void)addWaiterCallback(eastl::move(callback));
        return true;
    }

    bool MSubmissionState::checkComplete() const
    {
        bool complete = true;
        for (const auto &buffer : mBuffers)
        {
            const auto status = buffer->status();
            if (status == MTL::CommandBufferStatusError)
            {
                GVM_FATAL(commandBufferErrorText(buffer.get(), "Metal submission failed."));
            }
            complete = complete && status == MTL::CommandBufferStatusCompleted;
        }
        if (complete)
        {
            runPostCompleteIfNeeded();
        }
        return complete;
    }

    bool MSubmissionState::wait(uint64_t timeoutNanoseconds) const
    {
        if (timeoutNanoseconds == 0u)
        {
            return checkComplete();
        }
        const bool infinite = timeoutNanoseconds == std::numeric_limits<uint64_t>::max();
        const auto now = std::chrono::steady_clock::now();
        const uint64_t maxNs = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::time_point::max() - now).count());
        const auto deadline = infinite ? std::chrono::steady_clock::time_point::max()
            : (now + std::chrono::nanoseconds(eastl::min(timeoutNanoseconds, maxNs)));
        for (;;)
        {
            uint64_t notifications = 0u;
            {
                std::lock_guard lock(mMutex);
                notifications = mNotifications;
            }
            if (checkComplete())
            {
                return true;
            }
            if (!infinite && std::chrono::steady_clock::now() >= deadline)
            {
                return false;
            }
            std::unique_lock lock(mMutex);
            if (mCallbacksFired)
            {
                lock.unlock();
                for (const auto &buffer : mBuffers)
                {
                    buffer->waitUntilCompleted();
                }
                return checkComplete();
            }
            if (notifications == mNotifications)
            {
                if (infinite)
                {
                    mCompleted.wait(lock);
                }
                else
                {
                    mCompleted.wait_until(lock, deadline);
                }
            }
        }
    }

    bool MSubmissionState::waitAny(
        eastl::span<const Submission> submissions,
        const Private::HostTimelineState *hostTimelineState,
        uint64_t hostTargetValue,
        uint64_t timeoutNanoseconds) const
    {
        auto checkAnySatisfied = [&]() -> bool
        {
            if (hostTimelineState != nullptr && hostTimelineState->currentValue() >= hostTargetValue)
            {
                return true;
            }
            for (const auto &sub : submissions)
            {
                const auto *metalPeer = static_cast<const MSubmissionState *>(Private::submissionStateOf(sub).get());
                if (metalPeer->checkComplete())
                {
                    return true;
                }
            }
            return false;
        };
        if (checkAnySatisfied())
        {
            return true;
        }
        if (timeoutNanoseconds == 0u)
        {
            return false;
        }

        auto gate = eastl::make_shared<WaitAnySharedGate>();
        WaitAnyListenerGuard guard;
        guard.peerTokens.reserve(submissions.size());
        guard.hostTimeline = hostTimelineState;
        for (const auto &sub : submissions)
        {
            auto *metalPeer = static_cast<MSubmissionState *>(Private::submissionStateOf(sub).get());
            if (const uint64_t token = metalPeer->addWaiterCallback([gate]() { gate->notify(); }); token != 0u)
            {
                guard.peerTokens.emplace_back(metalPeer, token);
            }
        }
        if (hostTimelineState != nullptr && hostTargetValue > 0u)
        {
            guard.hostToken = hostTimelineState->onTargetValue(hostTargetValue, [gate]() { gate->notify(); });
        }
        if (checkAnySatisfied())
        {
            return true;
        }
        std::unique_lock lock(gate->mutex);
        if (timeoutNanoseconds == std::numeric_limits<uint64_t>::max())
        {
            gate->cv.wait(lock, [&gate] { return gate->triggered; });
        }
        else
        {
            const auto now = std::chrono::steady_clock::now();
            const uint64_t maxNs = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::time_point::max() - now).count());
            const auto deadline = now + std::chrono::nanoseconds(eastl::min(timeoutNanoseconds, maxNs));
            (void)gate->cv.wait_until(lock, deadline, [&gate] { return gate->triggered; });
        }
        lock.unlock();
        return checkAnySatisfied();
    }

    MSubmissionDependency MSubmissionState::dependency(uint64_t deviceId) const
    {
        GVM_REQUIRE(deviceId == mDeviceId, "Submission dependency belongs to a different device.");
        return {mEvent.get(), mEventValue};
    }

    MReadbackImpl::MReadbackImpl(MTL::Buffer *buffer, uint64_t offset, uint64_t size)
        : mBuffer(NS::RetainPtr(buffer)), mOffset(offset), mSize(size)
    {
    }

    MReadbackImpl::~MReadbackImpl()
    {
        if (auto *command = mCommandBuffer.load(eastl::memory_order_acquire))
        {
            command->release();
        }
    }

    void MReadbackImpl::assignCommandBuffer(MTL::CommandBuffer &commandBuffer)
    {
        if (auto *previous = mCommandBuffer.exchange(commandBuffer.retain(), eastl::memory_order_acq_rel))
        {
            previous->release();
        }
    }

    bool MReadbackImpl::isReady() const
    {
        if (mSize == 0u)
        {
            return true;
        }
        const auto *command = mCommandBuffer.load(eastl::memory_order_acquire);
        if (command == nullptr)
        {
            return false;
        }
        const auto status = command->status();
        if (status == MTL::CommandBufferStatusError)
        {
            GVM_FATAL(commandBufferErrorText(command, "Metal readback failed."));
        }
        return status == MTL::CommandBufferStatusCompleted;
    }

    void MReadbackImpl::wait()
    {
        if (isReady())
        {
            return;
        }
        auto *command = mCommandBuffer.load(eastl::memory_order_acquire);
        GVM_REQUIRE(command != nullptr, "MReadback::wait called before the queue submitted the read.");
        command->waitUntilCompleted();
        (void)isReady();
    }

    eastl::span<const uint8_t> MReadbackImpl::getData() const
    {
        if (mSize == 0u)
        {
            return {};
        }
        GVM_REQUIRE(isReady(), "MReadback::getData called before the readback was ready.");
        const auto *command = mCommandBuffer.load(eastl::memory_order_acquire);
        GVM_REQUIRE(command != nullptr && command->status() == MTL::CommandBufferStatusCompleted,
            "MReadback::getData called on an incomplete Metal readback.");
        return {static_cast<const uint8_t *>(mBuffer->contents()) + mOffset, mSize};
    }

    void MUploadAllocator::init(MDevice *device, const eastl::string &queueName)
    {
        GVM_REQUIRE(device != nullptr, "MUploadAllocator::init requires a valid Metal device.");
        mDevice = device;
        mQueueName = queueName;
        destroyPages(mPages.releaseAll());
    }

    MUploadPage MUploadAllocator::createPage(uint64_t size)
    {
        MUploadPage page = {};
        page.size = size;
        const eastl::string name = mQueueName + "_UploadPage_" + eastl::to_string(mNextPageIndex++);
        page.buffer = mDevice->createBuffer({name.c_str(), BufferUsage::MapWrite | BufferUsage::CopySrc, size});
        GVM_REQUIRE(!page.buffer.isNull(), "MUploadAllocator failed to create an upload staging buffer.");
        page.mappedData = static_cast<uint8_t *>(static_cast<MBuffer *>(page.buffer.get())->getNativeBuffer()->contents());
        GVM_REQUIRE(page.mappedData != nullptr, "MUploadAllocator expected persistently mapped staging memory.");
        return page;
    }

    Private::UploadSlice<MUploadPage> MUploadAllocator::allocateSlice(uint64_t size, uint64_t alignment)
    {
        if (auto slice = mPages.tryAllocate(size, alignment); slice.has_value())
        {
            return *slice;
        }
        mPages.addPage(createPage(Private::UploadPageAllocator<MUploadPage>::pageSizeFor(size)));
        auto slice = mPages.tryAllocate(size, alignment);
        GVM_REQUIRE(slice.has_value(), "MUploadAllocator failed to sub-allocate from a new upload page.");
        return *slice;
    }

    void MUploadAllocator::writeBufferToCommand(BlitPassEncoder encoder, BufferRange buffer, void const *data, uint64_t size)
    {
        const auto slice = allocateSlice(size, 256u);
        std::memcpy(slice.mappedData, data, size);
        encoder->copyBufferToBuffer(BufferRange(slice.page.buffer, slice.offset, size), BufferRange(buffer.buffer, buffer.offset, size));
    }

    void MUploadAllocator::writeTextureToCommand(
        BlitPassEncoder encoder,
        const ImageCopyTexture &destination,
        void const *data,
        const TextureDataLayout &dataLayout,
        const Extent3D &writeSize,
        const Private::TextureCopyFootprint &footprint)
    {
        const auto slice = allocateSlice(footprint.stagingBytes, 256u);
        const auto *sourceBytes = static_cast<const uint8_t *>(data) + dataLayout.offset;
        if (footprint.bytesPerRow == footprint.stagingBytesPerRow && footprint.bytesPerImage == footprint.stagingBytesPerImage)
        {
            std::memcpy(slice.mappedData, sourceBytes, footprint.minimumDataBytes - dataLayout.offset);
        }
        else
        {
            Detail::copyTextureRows(sourceBytes, slice.mappedData, footprint.tightRowBytes,
                footprint.bytesPerRow, footprint.bytesPerImage,
                footprint.stagingBytesPerRow, footprint.stagingBytesPerImage, footprint.blocksY, writeSize.depth);
        }
        ImageCopyBuffer source = {{slice.offset, static_cast<uint32_t>(footprint.stagingBytesPerRow), static_cast<uint32_t>(footprint.rowsPerImage)}, slice.page.buffer};
        encoder->copyBufferToTexture(source, destination, writeSize);
    }

    void MUploadAllocator::markSubmitted(uint64_t serial) { mPages.markSubmitted(serial); }
    void MUploadAllocator::reclaim(uint64_t retiredSerial) { destroyPages(mPages.reclaim(retiredSerial)); }

    void MUploadAllocator::destroy()
    {
        destroyPages(mPages.releaseAll());
        mDevice = nullptr;
    }

    void MUploadAllocator::destroyPages(eastl::vector<MUploadPage> pages)
    {
        for (MUploadPage &page : pages)
        {
            page.buffer.reset();
            page.mappedData = nullptr;
            page.size = 0u;
        }
    }
} // namespace GVM::RHI::Metal
