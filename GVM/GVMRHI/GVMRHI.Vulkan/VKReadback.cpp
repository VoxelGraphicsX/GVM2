#include "VKReadback.hpp"
#include "VKBuffer.hpp"
#include "VKDevice.hpp"
#include "VKDiagnostics.hpp"
#include "VKQueue.hpp"

#include <EASTL/algorithm.h>
#include <cstring>
#include <limits>

namespace GVM::RHI::Vulkan
{
    namespace
    {
        constexpr eastl::string_view PendingReadbackTrackerLogCategory = "gvmrhi.vulkan.pending_readback_tracker";
    } // namespace

    VKReadbackImpl::VKReadbackImpl(eastl::shared_ptr<VKSubmissionTimeline> timeline)
        : mTimeline(eastl::move(timeline)) {}
    VKReadbackImpl::~VKReadbackImpl() { mBuffer.reset(); }
    void VKReadbackImpl::initDirect(const Buffer &sourceBuffer, uint64_t offset, uint64_t size) { mBuffer = sourceBuffer; mOffset = offset; mSize = size; }
    void VKReadbackImpl::initStaging(const Buffer &stagingBuffer, uint64_t size, uint64_t offset) { mBuffer = stagingBuffer; mOffset = offset; mSize = size; }
    void VKReadbackImpl::assignSubmissionSerial(VKSubmissionSerial serial) { mSubmissionSerial.store(serial, eastl::memory_order_release); }
    void VKReadbackImpl::markReady() { mReady.store(true, eastl::memory_order_release); }

    bool VKReadbackImpl::isReady() const
    {
        if (mSize == 0u || mReady.load(eastl::memory_order_acquire))
        {
            return true;
        }
        GVM_REQUIRE(mTimeline != nullptr, "VKReadback::isReady called without a valid submission timeline.");
        const VKSubmissionSerial serial = mSubmissionSerial.load(eastl::memory_order_acquire);
        if (serial == UINT64_MAX)
        {
            return false;
        }
        if (mTimeline->wait(serial, 0u))
        {
            mReady.store(true, eastl::memory_order_release);
            return true;
        }
        return false;
    }

    void VKReadbackImpl::wait()
    {
        if (mSize == 0u || mReady.load(eastl::memory_order_acquire))
        {
            return;
        }
        GVM_REQUIRE(mTimeline != nullptr, "VKReadback::wait called without a valid submission timeline.");
        const VKSubmissionSerial serial = mSubmissionSerial.load(eastl::memory_order_acquire);
        GVM_REQUIRE(serial != UINT64_MAX, "VKReadback::wait called before the queue submitted the read.");
        GVM_REQUIRE(mTimeline->wait(serial, std::numeric_limits<uint64_t>::max()), "VKReadback::wait failed to complete.");
        mReady.store(true, eastl::memory_order_release);
    }

    eastl::span<const uint8_t> VKReadbackImpl::getData() const
    {
        if (mSize == 0u)
        {
            return {};
        }
        GVM_REQUIRE(isReady(), "VKReadback::getData called before the readback was ready.");
        GVM_REQUIRE(mTimeline != nullptr && !mTimeline->isClosed(),
            "VKReadback::getData called after the owning device/queue was destroyed.");
        auto *vkBuffer = static_cast<VKBuffer *>(mBuffer.get());
        GVM_REQUIRE(mReady.load(eastl::memory_order_acquire) && vkBuffer != nullptr && !vkBuffer->isDestroyed(),
            "VKReadback::getData: mapped storage is no longer available.");
        vkBuffer->invalidateAllocation(mOffset, mSize);
        return {static_cast<const uint8_t *>(vkBuffer->getPersistentMappedData()) + mOffset, mSize};
    }

    bool VKPendingReadbackTracker::hasUnsubmitted() const
    {
        return eastl::any_of(mPendingReadbacks.begin(), mPendingReadbacks.end(), [](const PendingLinearReadback &r) { return !r.hasSubmissionSerial; });
    }

    uint64_t VKPendingReadbackTracker::lastDirectWriter(const VKResourceStateDB &history, uint32_t lane) const
    {
        uint64_t writer = 0u;
        for (const auto &read : mPendingReadbacks)
        {
            if (read.usesDirectMapping && !read.hasSubmissionSerial)
            {
                const auto &buffer = *static_cast<const VKBuffer *>(read.source.buffer.get());
                writer = eastl::max(writer, history.lastBufferWriter(buffer, read.source.offset, read.size, lane));
            }
        }
        return writer;
    }

    size_t VKPendingReadbackTracker::pendingCount() const { return mPendingReadbacks.size(); }
    Logger VKPendingReadbackTracker::getLogger() const { return mLogger; }

    void VKPendingReadbackTracker::init(VKQueue *queue)
    {
        mLogger = queue != nullptr ? queue->getLogger() : Logger{};
        mLogContext = queue != nullptr ? queue->getLogContext() : eastl::shared_ptr<Internal::LogContext>{};
    }

    void VKPendingReadbackTracker::enqueueDirect(uint64_t debugId, BufferRange source, void *destination, uint64_t size)
    {
        GVM_REQUIRE(!source.buffer.isNull() && destination != nullptr && size != 0u,
            "VKPendingReadbackTracker::enqueueDirect requires a valid source buffer, destination pointer, and size.");
        mPendingReadbacks.push_back({.debugId = debugId, .source = source, .destination = destination, .size = size, .usesDirectMapping = true});
        GVMLogTrace(this, PendingReadbackTrackerLogCategory, "event=readback_enqueue readback_id={} type=direct size={} pending_after={}", debugId, size, mPendingReadbacks.size());
    }

    void VKPendingReadbackTracker::enqueueStaging(uint64_t debugId, Buffer stagingBuffer, void *destination, uint64_t size, uint64_t sourceOffset)
    {
        GVM_REQUIRE(!stagingBuffer.isNull() && destination != nullptr && size != 0u,
            "VKPendingReadbackTracker::enqueueStaging requires a valid staging buffer, destination pointer, and size.");
        PendingLinearReadback entry = {};
        entry.debugId = debugId;
        entry.source.offset = sourceOffset;
        entry.source.size = size;
        entry.stagingBuffer = stagingBuffer;
        entry.destination = destination;
        entry.size = size;
        entry.usesDirectMapping = false;
        mPendingReadbacks.push_back(eastl::move(entry));
        GVMLogTrace(this, PendingReadbackTrackerLogCategory, "event=readback_enqueue readback_id={} type=staging size={} pending_after={}", debugId, size, mPendingReadbacks.size());
    }

    void VKPendingReadbackTracker::enqueueAsyncDirect(uint64_t debugId, const Readback &readback, BufferRange source)
    {
        GVM_REQUIRE(readback != nullptr && !source.buffer.isNull(),
            "VKPendingReadbackTracker::enqueueAsyncDirect requires a readback and a valid source buffer.");
        mPendingReadbacks.push_back({.debugId = debugId, .source = source, .readback = readback, .size = source.size, .usesDirectMapping = true});
    }

    void VKPendingReadbackTracker::enqueueAsyncStaging(uint64_t debugId, const Readback &readback, Buffer stagingBuffer)
    {
        GVM_REQUIRE(readback != nullptr && !stagingBuffer.isNull(),
            "VKPendingReadbackTracker::enqueueAsyncStaging requires a readback and a staging buffer.");
        mPendingReadbacks.push_back({.debugId = debugId, .stagingBuffer = stagingBuffer, .readback = readback, .size = stagingBuffer->getStorageSize(), .usesDirectMapping = false});
    }

    void VKPendingReadbackTracker::assignUnassignedSubmissionSerial(VKSubmissionSerial serial)
    {
        size_t assigned = 0u;
        for (PendingLinearReadback &pending : mPendingReadbacks)
        {
            if (!pending.hasSubmissionSerial)
            {
                pending.submissionSerial = serial;
                pending.hasSubmissionSerial = true;
                if (pending.readback != nullptr)
                {
                    static_cast<VKReadbackImpl *>(pending.readback.get())->assignSubmissionSerial(serial);
                }
                ++assigned;
            }
        }
        if (assigned != 0u)
        {
            GVMLogDebug(this, PendingReadbackTrackerLogCategory, "event=readback_assign_completion_batch assigned={} submission_id={} pending_total={}", assigned, serial, mPendingReadbacks.size());
        }
    }

    VKSubmissionSerial VKPendingReadbackTracker::lastHostCopySerial() const
    {
        VKSubmissionSerial serial = 0u;
        for (const PendingLinearReadback &pending : mPendingReadbacks)
        {
            if (pending.hasSubmissionSerial && pending.destination != nullptr)
            {
                serial = pending.submissionSerial;
            }
        }
        return serial;
    }

    void VKPendingReadbackTracker::discardHostCopiesUpTo(VKSubmissionSerial serial)
    {
        for (size_t i = 0u; i < mPendingReadbacks.size();)
        {
            const PendingLinearReadback &pending = mPendingReadbacks[i];
            if (pending.hasSubmissionSerial && pending.submissionSerial <= serial &&
                pending.readback == nullptr && pending.destination != nullptr)
            {
                mPendingReadbacks.erase(mPendingReadbacks.begin() + i);
                continue;
            }
            ++i;
        }
    }

    void VKPendingReadbackTracker::resolveCompleted(VKDevice *, uint64_t lastRetiredSubmissionId)
    {
        for (size_t i = 0u; i < mPendingReadbacks.size();)
        {
            PendingLinearReadback &pending = mPendingReadbacks[i];
            if (!pending.hasSubmissionSerial || pending.submissionSerial > lastRetiredSubmissionId)
            {
                ++i;
                continue;
            }
            Buffer sourceBuffer = pending.usesDirectMapping ? pending.source.buffer : pending.stagingBuffer;
            auto &buffer = *static_cast<VKBuffer *>(sourceBuffer.get());
            const auto *mapped = static_cast<const uint8_t *>(buffer.getPersistentMappedData());
            GVM_REQUIRE(mapped != nullptr, "Vulkan readback requires host-visible persistent storage.");
            buffer.invalidateAllocation(pending.source.offset, pending.size);
            if (pending.readback != nullptr)
            {
                static_cast<VKReadbackImpl *>(pending.readback.get())->markReady();
            }
            else
            {
                std::memcpy(pending.destination, mapped + pending.source.offset, pending.size);
            }
            mPendingReadbacks.erase(mPendingReadbacks.begin() + i);
        }
    }

    void VKPendingReadbackTracker::destroy(VKDevice *)
    {
        GVMLogInfo(this, PendingReadbackTrackerLogCategory, "event=readback_destroy pending_count={}", mPendingReadbacks.size());
        mPendingReadbacks.clear();
        mLogger = nullptr;
        mLogContext.reset();
    }
} // namespace GVM::RHI::Vulkan
