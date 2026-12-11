#pragma once
#include "MDefines.hpp"
#include <GVMRHI/GVMRHI.hpp>
#include <Metal/Metal.hpp>

namespace GVM::RHI::Metal
{
    class MQuerySet final : public QuerySetImpl
    {
    public:
        MQuerySet() = default;
        ~MQuerySet() override = default;
        void init(MDevice *device, const QuerySetDescriptor &descriptor, MTL::CounterSet *counterSet);
        QueryType getType() const override;
        uint32_t getCount() const override;
        uint32_t getResultStrideBytes() const override;
        [[nodiscard]] MTL::CounterSampleBuffer *getNativeCounterSampleBuffer() const;

    private:
        QueryType mType = QueryType::Timestamp;
        uint32_t mCount = 0u;
        uint32_t mResultStrideBytes = sizeof(uint64_t);
        NS::SharedPtr<MTL::CounterSampleBuffer> mCounterSampleBuffer;
    };

    /** Validates one pass query-set write pair (timestamp or pass counter) and returns its native MQuerySet. */
    [[nodiscard]] MQuerySet *validateMetalQueryWrites(
        const char *apiName, QueryType expectedType, const QuerySet &querySet, uint32_t beginIndex, uint32_t endIndex);

    [[nodiscard]] NS::UInteger toMetalCounterSampleIndex(uint32_t index);

    /** Returns true when a pass descriptor requests any timestamp or pass-counter query writes. */
    [[nodiscard]] inline bool hasMetalPassQueryWrites(const PassTimestampWrites &ts, const PassCounterWrites &counters)
    {
        return ts.querySet != nullptr || counters.stageUtilizationQuerySet != nullptr || counters.statisticQuerySet != nullptr;
    }

    /** Configures sample-buffer attachments 0/1/2 on a Blit/Compute/Render pass descriptor via bindSlot(slot, querySet, begin, end). */
    template <typename BindSlotFn, typename RetainFn>
    void configureMetalPassQueryWrites(
        const char *tsApiName,
        const char *counterApiName,
        const PassTimestampWrites &ts,
        const PassCounterWrites &counters,
        BindSlotFn &&bindSlot,
        RetainFn &&retainQuerySet)
    {
        if (MQuerySet *qs = validateMetalQueryWrites(tsApiName, QueryType::Timestamp, ts.querySet, ts.beginningOfPassWriteIndex, ts.endOfPassWriteIndex))
        {
            bindSlot(0u, qs, ts.beginningOfPassWriteIndex, ts.endOfPassWriteIndex, true);
            retainQuerySet(ts.querySet);
        }
        if (MQuerySet *qs = validateMetalQueryWrites(counterApiName, QueryType::PassCounterStageUtilization,
                counters.stageUtilizationQuerySet, counters.stageUtilizationBeginIndex, counters.stageUtilizationEndIndex))
        {
            bindSlot(1u, qs, counters.stageUtilizationBeginIndex, counters.stageUtilizationEndIndex, false);
            retainQuerySet(counters.stageUtilizationQuerySet);
        }
        if (MQuerySet *qs = validateMetalQueryWrites(counterApiName, QueryType::PassCounterStatistic,
                counters.statisticQuerySet, counters.statisticBeginIndex, counters.statisticEndIndex))
        {
            bindSlot(2u, qs, counters.statisticBeginIndex, counters.statisticEndIndex, false);
            retainQuerySet(counters.statisticQuerySet);
        }
    }
} // namespace GVM::RHI::Metal
