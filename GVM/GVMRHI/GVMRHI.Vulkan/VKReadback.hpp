#pragma once

#include "VKCommon.hpp"
#include "VKSubmissionTimeline.hpp"
#include "Private/GVMRHIDefines.hpp"
#include <GVMRHI/GVMRHI.hpp>
#include <EASTL/atomic.h>
#include <EASTL/shared_ptr.h>
#include <EASTL/span.h>
#include <EASTL/vector.h>

namespace GVM::RHI::Vulkan
{
    /// Owns one queued buffer or texture readback; becomes ready once the submission executing the copy completes.
    class VKReadbackImpl final : public ReadbackImpl
    {
    public:
        /// Captures the queue submission timeline.
        explicit VKReadbackImpl(eastl::shared_ptr<VKSubmissionTimeline> timeline);
        /// Drops the source reference or retires private staging storage on the final readback release.
        ~VKReadbackImpl() override;
        /// Reports whether the copy has completed; callable from any thread.
        virtual bool isReady() const override;
        /// Blocks until the executing submission completes; fails fast via GVM_REQUIRE if the queue has not submitted the read yet.
        virtual void wait() override;
        /// Returns the readback bytes; fails fast via GVM_REQUIRE before isReady(). Direct reads alias the source buffer's mapped memory.
        virtual eastl::span<const uint8_t> getData() const override;

        /// Initializes a direct read over a host-visible source buffer's mapped memory without copying.
        void initDirect(const Buffer &sourceBuffer, uint64_t offset, uint64_t size);
        /// Initializes a staging read: the queue copies the source into stagingBuffer during a later submission and marks this readback ready.
        void initStaging(const Buffer &stagingBuffer, uint64_t size, uint64_t offset = 0u);
        /// Assigns the submission that executes the copy; called by the queue's tracker when the read is submitted.
        void assignSubmissionSerial(VKSubmissionSerial serial);
        /// Marks the copy complete; called by the queue's tracker once the executing submission retires.
        void markReady();

    private:
        eastl::shared_ptr<VKSubmissionTimeline> mTimeline;
        Buffer mBuffer;
        uint64_t mOffset = 0u;
        uint64_t mSize = 0u;
        eastl::atomic<VKSubmissionSerial> mSubmissionSerial{UINT64_MAX};
        mutable eastl::atomic<bool> mReady{false};
    };

    using VKReadback = eastl::intrusive_ptr<VKReadbackImpl>;

    /** Tracks pending synchronous and asynchronous host readbacks until their owning submission retires. */
    class VKPendingReadbackTracker final
    {
    public:
        void init(VKQueue *queue);
        void enqueueDirect(uint64_t debugId, BufferRange source, void *destination, uint64_t size);
        void enqueueStaging(uint64_t debugId, Buffer stagingBuffer, void *destination, uint64_t size, uint64_t sourceOffset = 0u);
        void enqueueAsyncDirect(uint64_t debugId, const Readback &readback, BufferRange source);
        void enqueueAsyncStaging(uint64_t debugId, const Readback &readback, Buffer stagingBuffer);
        [[nodiscard]] bool hasUnsubmitted() const;
        [[nodiscard]] uint64_t lastDirectWriter(const VKResourceStateDB &history, uint32_t lane) const;
        [[nodiscard]] size_t pendingCount() const;
        void assignUnassignedSubmissionSerial(VKSubmissionSerial serial);
        [[nodiscard]] VKSubmissionSerial lastHostCopySerial() const;
        /** Drops synchronous raw-pointer readbacks up to serial so a timed-out wait never copies into freed caller memory. */
        void discardHostCopiesUpTo(VKSubmissionSerial serial);
        void resolveCompleted(VKDevice *device, uint64_t lastRetiredSubmissionId);
        void destroy(VKDevice *device);
        [[nodiscard]] Logger getLogger() const;

    private:
        struct PendingLinearReadback
        {
            uint64_t debugId = 0u;
            BufferRange source = {};
            Buffer stagingBuffer = {};
            void *destination = nullptr;
            Readback readback = nullptr;
            uint64_t size = 0u;
            VKSubmissionSerial submissionSerial = 0u;
            bool hasSubmissionSerial = false;
            bool usesDirectMapping = false;
        };

        eastl::vector<PendingLinearReadback> mPendingReadbacks;
        Logger mLogger;
        eastl::shared_ptr<Internal::LogContext> mLogContext;
    };
} // namespace GVM::RHI::Vulkan
