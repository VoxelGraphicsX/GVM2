#include <GVMRHI/GVMRHI.hpp>
#include "MappedBufferScope.hpp"
#include "SubmissionState.hpp"
#include <EASTL/algorithm.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <limits>
#include <mutex>

namespace GVM::RHI
{
    namespace
    {
        /** Validates common Device and scope-count arguments for frame profiler initialization. */
        void validateProfilerInit(Device device, uint32_t maxScopes)
        {
            GVM_REQUIRE(device != nullptr, "GpuFrameProfiler::init requires a valid device.");
            GVM_REQUIRE(maxScopes != 0u, "GpuFrameProfiler::init requires at least one scope.");
            GVM_REQUIRE(maxScopes <= QuerySetIndexUndefined / 2u, "GpuFrameProfiler::init maxScopes is too large.");
        }

        class HostCvTimelineState final : public Private::HostTimelineState
        {
        public:
            uint64_t signal() noexcept override
            {
                uint64_t next = 0u;
                eastl::vector<eastl::function<void()>> ready;
                {
                    std::lock_guard lock(mMutex);
                    next = mValue.fetch_add(1u, std::memory_order_acq_rel) + 1u;
                    for (size_t i = 0u; i < mListeners.size();)
                    {
                        if (mListeners[i].target <= next)
                        {
                            ready.push_back(eastl::move(mListeners[i].callback));
                            mListeners[i] = eastl::move(mListeners.back());
                            mListeners.pop_back();
                        }
                        else
                        {
                            ++i;
                        }
                    }
                }
                mCondition.notify_all();
                for (auto &cb : ready)
                {
                    if (cb)
                    {
                        cb();
                    }
                }
                return next;
            }

            uint64_t currentValue() const noexcept override
            {
                return mValue.load(std::memory_order_acquire);
            }

            bool wait(uint64_t targetValue, uint64_t timeoutNanoseconds) const override
            {
                if (currentValue() >= targetValue)
                {
                    return true;
                }
                if (timeoutNanoseconds == 0u)
                {
                    return false;
                }
                std::unique_lock lock(mMutex);
                auto done = [this, targetValue] { return currentValue() >= targetValue; };
                if (timeoutNanoseconds == std::numeric_limits<uint64_t>::max())
                {
                    mCondition.wait(lock, done);
                    return true;
                }
                const auto now = std::chrono::steady_clock::now();
                const auto maxRemaining = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::time_point::max() - now);
                const auto clamped = timeoutNanoseconds >= static_cast<uint64_t>(maxRemaining.count())
                    ? maxRemaining
                    : std::chrono::nanoseconds(timeoutNanoseconds);
                return mCondition.wait_until(lock, now + clamped, done);
            }

            uint64_t onTargetValue(uint64_t targetValue, eastl::function<void()> callback) const override
            {
                if (!callback)
                {
                    return 0u;
                }
                bool fireNow = false;
                uint64_t token = 0u;
                {
                    std::lock_guard lock(mMutex);
                    if (currentValue() >= targetValue)
                    {
                        fireNow = true;
                    }
                    else
                    {
                        token = mNextToken++;
                        mListeners.push_back({token, targetValue, eastl::move(callback)});
                    }
                }
                if (fireNow)
                {
                    callback();
                }
                return token;
            }

            void removeListener(uint64_t token) const noexcept override
            {
                if (token == 0u)
                {
                    return;
                }
                eastl::function<void()> removed;
                std::lock_guard lock(mMutex);
                for (size_t i = 0u; i < mListeners.size(); ++i)
                {
                    if (mListeners[i].token == token)
                    {
                        removed = eastl::move(mListeners[i].callback);
                        mListeners[i] = eastl::move(mListeners.back());
                        mListeners.pop_back();
                        break;
                    }
                }
            }

        private:
            struct Listener
            {
                uint64_t token = 0u;
                uint64_t target = 0u;
                eastl::function<void()> callback;
            };
            mutable std::mutex mMutex;
            mutable std::condition_variable mCondition;
            mutable eastl::vector<Listener> mListeners;
            mutable uint64_t mNextToken = 1u;
            std::atomic<uint64_t> mValue{0u};
        };
    } // namespace

    Queue DeviceImpl::getQueue(const QueueDescriptor &descriptor)
    {
        GVM_REQUIRE(descriptor.prefer == QueuePreference::Graphics ||
            descriptor.prefer == QueuePreference::Compute ||
            descriptor.prefer == QueuePreference::Transfer,
            "Device::getQueue requires a valid queue preference.");
        return getMainQueue();
    }

    PassCounterQuerySupport DeviceImpl::getPassCounterQuerySupport() const
    {
        return {False, "unknown", False, False, "Pass counter queries are not implemented by this device."};
    }

    HostTimeline DeviceImpl::createHostTimeline()
    {
        return makeHostTimeline(eastl::make_shared<HostCvTimelineState>());
    }

    HostTimeline DeviceImpl::makeHostTimeline(eastl::shared_ptr<Private::HostTimelineState> state)
    {
        return HostTimeline(eastl::move(state));
    }

    DeviceImpl::~DeviceImpl() = default;

    void GpuTimestampFrameProfiler::init(Device device, uint32_t maxScopes, const eastl::string &label)
    {
        validateProfilerInit(device, maxScopes);
        mSupport = device->getTimestampQuerySupport();
        GVM_REQUIRE(mSupport.supported != False && mSupport.passTimestampWritesSupported != False,
            "GpuTimestampFrameProfiler::init requires pass timestamp query support.");
        mMaxScopes = maxScopes;
        mNextQuery = 0u;
        mScopes.clear();
        mScopes.reserve(maxScopes);
        mQuerySet = device->createQuerySet({label + ".queries", QueryType::Timestamp, maxScopes * 2u});
        mResolveBuffer = device->createBuffer({label + ".resolve", BufferUsage::QueryResolve | BufferUsage::CopySrc, static_cast<uint64_t>(maxScopes) * 2u * sizeof(uint64_t)});
    }

    void GpuTimestampFrameProfiler::reset()
    {
        mNextQuery = 0u;
        mScopes.clear();
    }

    GpuTimestampFrameProfiler::Scope GpuTimestampFrameProfiler::writePass(const eastl::string &label)
    {
        GVM_REQUIRE(mQuerySet != nullptr, "GpuTimestampFrameProfiler::writePass was called before init.");
        GVM_REQUIRE(mScopes.size() < mMaxScopes, "GpuTimestampFrameProfiler::writePass exceeded maxScopes.");
        Scope scope = {};
        scope.label = label;
        scope.timestampWrites = {mQuerySet, mNextQuery, mNextQuery + 1u};
        mNextQuery += 2u;
        mScopes.push_back(scope);
        return scope;
    }

    void GpuTimestampFrameProfiler::resolve(CommandEncoder encoder)
    {
        GVM_REQUIRE(encoder != nullptr, "GpuTimestampFrameProfiler::resolve requires a valid command encoder.");
        GVM_REQUIRE(mQuerySet != nullptr && !mResolveBuffer.isNull(), "GpuTimestampFrameProfiler::resolve was called before init.");
        if (mNextQuery != 0u)
        {
            encoder->resolveQuerySet(mQuerySet, 0u, mNextQuery, BufferRange(mResolveBuffer, 0u, static_cast<uint64_t>(mNextQuery) * sizeof(uint64_t)));
        }
    }

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#elif defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#endif

    void GpuTimestampFrameProfiler::readbackBlocking(Queue queue, eastl::vector<TimestampRawResult> &outResults)
    {
        GVM_REQUIRE(queue != nullptr, "GpuTimestampFrameProfiler::readbackBlocking requires a valid queue.");
        GVM_REQUIRE(!mResolveBuffer.isNull(), "GpuTimestampFrameProfiler::readbackBlocking was called before init.");
        outResults.assign(mNextQuery, TimestampRawResult{});
        if (mNextQuery == 0u)
        {
            return;
        }
        static_assert(sizeof(TimestampRawResult) == sizeof(uint64_t));
        const uint64_t bytes = static_cast<uint64_t>(mNextQuery) * sizeof(TimestampRawResult);
        queue->readBuffer(BufferRange(mResolveBuffer, 0u, bytes), outResults.data(), bytes);
        queue->submit({});
    }

    eastl::vector<TimestampRangeResult> GpuTimestampFrameProfiler::buildRangeResults(const eastl::vector<TimestampRawResult> &rawResults) const
    {
        eastl::vector<TimestampRangeResult> results;
        results.reserve(mScopes.size());
        for (const Scope &scope : mScopes)
        {
            const uint32_t beginIdx = scope.timestampWrites.beginningOfPassWriteIndex;
            const uint32_t endIdx = scope.timestampWrites.endOfPassWriteIndex;
            if (beginIdx < rawResults.size() && endIdx < rawResults.size())
            {
                results.push_back({
                    scope.label, beginIdx, endIdx, rawResults[beginIdx].value, rawResults[endIdx].value,
                    calculateTimestampDurationNs(mSupport, rawResults[beginIdx].value, rawResults[endIdx].value),
                });
            }
        }
        return results;
    }

    void GpuPassCounterFrameProfiler::init(Device device, uint32_t maxScopes, const eastl::string &label)
    {
        validateProfilerInit(device, maxScopes);
        mSupport = device->getPassCounterQuerySupport();
        GVM_REQUIRE(mSupport.supported != False, "GpuPassCounterFrameProfiler::init requires pass counter query support.");
        mMaxScopes = maxScopes;
        mNextQuery = 0u;
        mScopes.clear();
        mScopes.reserve(maxScopes);
        const uint32_t count = maxScopes * 2u;
        mStageUtilizationQuerySet = device->createQuerySet({label + ".stage_utilization", QueryType::PassCounterStageUtilization, count});
        mStatisticQuerySet = device->createQuerySet({label + ".statistics", QueryType::PassCounterStatistic, count});
        mStageUtilizationResolveBuffer = device->createBuffer({label + ".stage_utilization.resolve", BufferUsage::QueryResolve | BufferUsage::CopySrc, static_cast<uint64_t>(count) * sizeof(PassCounterStageUtilizationRawResult)});
        mStatisticResolveBuffer = device->createBuffer({label + ".statistics.resolve", BufferUsage::QueryResolve | BufferUsage::CopySrc, static_cast<uint64_t>(count) * sizeof(PassCounterStatisticRawResult)});
    }

    void GpuPassCounterFrameProfiler::reset()
    {
        mNextQuery = 0u;
        mScopes.clear();
    }

    GpuPassCounterFrameProfiler::Scope GpuPassCounterFrameProfiler::writePass(const eastl::string &label)
    {
        GVM_REQUIRE(mStageUtilizationQuerySet != nullptr && mStatisticQuerySet != nullptr,
            "GpuPassCounterFrameProfiler::writePass was called before init.");
        GVM_REQUIRE(mScopes.size() < mMaxScopes, "GpuPassCounterFrameProfiler::writePass exceeded maxScopes.");
        const uint32_t beginIdx = mNextQuery++;
        const uint32_t endIdx = mNextQuery++;
        Scope scope = {label, {mStageUtilizationQuerySet, beginIdx, endIdx, mStatisticQuerySet, beginIdx, endIdx}};
        mScopes.push_back(scope);
        return scope;
    }

    void GpuPassCounterFrameProfiler::resolve(CommandEncoder encoder)
    {
        GVM_REQUIRE(encoder != nullptr, "GpuPassCounterFrameProfiler::resolve requires a valid command encoder.");
        GVM_REQUIRE(mStageUtilizationQuerySet != nullptr && mStatisticQuerySet != nullptr &&
            !mStageUtilizationResolveBuffer.isNull() && !mStatisticResolveBuffer.isNull(),
            "GpuPassCounterFrameProfiler::resolve was called before init.");
        if (mNextQuery != 0u)
        {
            encoder->resolveQuerySet(mStageUtilizationQuerySet, 0u, mNextQuery,
                BufferRange(mStageUtilizationResolveBuffer, 0u, static_cast<uint64_t>(mNextQuery) * sizeof(PassCounterStageUtilizationRawResult)));
            encoder->resolveQuerySet(mStatisticQuerySet, 0u, mNextQuery,
                BufferRange(mStatisticResolveBuffer, 0u, static_cast<uint64_t>(mNextQuery) * sizeof(PassCounterStatisticRawResult)));
        }
    }

    void GpuPassCounterFrameProfiler::readbackBlocking(
        Queue queue,
        eastl::vector<PassCounterStageUtilizationRawResult> &outStageResults,
        eastl::vector<PassCounterStatisticRawResult> &outStatisticResults)
    {
        GVM_REQUIRE(queue != nullptr, "GpuPassCounterFrameProfiler::readbackBlocking requires a valid queue.");
        GVM_REQUIRE(!mStageUtilizationResolveBuffer.isNull() && !mStatisticResolveBuffer.isNull(),
            "GpuPassCounterFrameProfiler::readbackBlocking was called before init.");
        outStageResults.assign(mNextQuery, PassCounterStageUtilizationRawResult{});
        outStatisticResults.assign(mNextQuery, PassCounterStatisticRawResult{});
        if (mNextQuery == 0u)
        {
            return;
        }
        const uint64_t stageBytes = static_cast<uint64_t>(mNextQuery) * sizeof(PassCounterStageUtilizationRawResult);
        const uint64_t statBytes = static_cast<uint64_t>(mNextQuery) * sizeof(PassCounterStatisticRawResult);
        queue->readBuffer(BufferRange(mStageUtilizationResolveBuffer, 0u, stageBytes), outStageResults.data(), stageBytes);
        queue->readBuffer(BufferRange(mStatisticResolveBuffer, 0u, statBytes), outStatisticResults.data(), statBytes);
        queue->submit({});
    }

#if defined(_MSC_VER)
#pragma warning(pop)
#elif defined(__clang__)
#pragma clang diagnostic pop
#endif

    eastl::vector<PassCounterRangeResult> GpuPassCounterFrameProfiler::buildRangeResults(
        const eastl::vector<PassCounterStageUtilizationRawResult> &stageRaw,
        const eastl::vector<PassCounterStatisticRawResult> &statRaw) const
    {
        eastl::vector<PassCounterRangeResult> results;
        results.reserve(mScopes.size());
        for (const Scope &scope : mScopes)
        {
            const uint32_t sb = scope.counterWrites.stageUtilizationBeginIndex;
            const uint32_t se = scope.counterWrites.stageUtilizationEndIndex;
            const uint32_t tb = scope.counterWrites.statisticBeginIndex;
            const uint32_t te = scope.counterWrites.statisticEndIndex;
            if (sb >= stageRaw.size() || se >= stageRaw.size() || tb >= statRaw.size() || te >= statRaw.size())
            {
                continue;
            }
            PassCounterRangeResult r = {};
            r.label = scope.label;
            r.stageBeginIndex = sb;
            r.stageEndIndex = se;
            r.statisticBeginIndex = tb;
            r.statisticEndIndex = te;
            r.stage = {
                stageRaw[se].totalCycles - stageRaw[sb].totalCycles,
                stageRaw[se].vertexCycles - stageRaw[sb].vertexCycles,
                stageRaw[se].tessellationCycles - stageRaw[sb].tessellationCycles,
                stageRaw[se].postTessellationVertexCycles - stageRaw[sb].postTessellationVertexCycles,
                stageRaw[se].fragmentCycles - stageRaw[sb].fragmentCycles,
                stageRaw[se].renderTargetCycles - stageRaw[sb].renderTargetCycles,
            };
            r.statistic = {
                statRaw[te].tessellationInputPatches - statRaw[tb].tessellationInputPatches,
                statRaw[te].vertexInvocations - statRaw[tb].vertexInvocations,
                statRaw[te].postTessellationVertexInvocations - statRaw[tb].postTessellationVertexInvocations,
                statRaw[te].clipperInvocations - statRaw[tb].clipperInvocations,
                statRaw[te].clipperPrimitivesOut - statRaw[tb].clipperPrimitivesOut,
                statRaw[te].fragmentInvocations - statRaw[tb].fragmentInvocations,
                statRaw[te].fragmentsPassed - statRaw[tb].fragmentsPassed,
                statRaw[te].computeKernelInvocations - statRaw[tb].computeKernelInvocations,
            };
            results.push_back(r);
        }
        return results;
    }

    QueueImpl::~QueueImpl() = default;

    Submission QueueImpl::submit(const eastl::vector<CommandEncoder> &, const eastl::vector<Submission> &)
    {
        GVM_FATAL("This queue does not implement completion-aware submission.");
    }

    Submission QueueImpl::makeSubmission(eastl::shared_ptr<Private::SubmissionState> state) { return Submission(eastl::move(state)); }

    const eastl::shared_ptr<Private::SubmissionState> &QueueImpl::getSubmissionState(const Submission &submission)
    {
        GVM_REQUIRE(submission.mState != nullptr, "Queue dependency is an unbound Submission.");
        return submission.mState;
    }

    const TextureImpl *TextureViewImpl::getSourceTexture() const { return nullptr; }

    TextureViewDescriptor TextureViewImpl::getViewDescriptor() const
    {
        return {.baseMipLevel = 0u, .mipLevelCount = UINT32_MAX, .baseArrayLayer = 0u, .arrayLayerCount = UINT32_MAX, .aspect = TextureAspect::All};
    }

    namespace Private
    {
        HostTimelineState::~HostTimelineState() = default;
        SubmissionState::~SubmissionState() = default;

        MappedBufferScope::MappedBufferScope(const Buffer &buffer) : mBuffer(buffer)
        {
            GVM_REQUIRE(!mBuffer.isNull(), "MappedBufferScope requires a live RHI buffer.");
            mBuffer->map();
        }

        MappedBufferScope::~MappedBufferScope()
        {
            if (!mBuffer.isNull())
            {
                mBuffer->unmap();
            }
        }

        void *MappedBufferScope::getMappedRange(uint64_t offset, uint64_t size) const { return mBuffer->getMappedRange(offset, size); }
        const void *MappedBufferScope::getConstMappedRange(uint64_t offset, uint64_t size) const { return mBuffer->getConstMappedRange(offset, size); }
    } // namespace Private
} // namespace GVM::RHI
