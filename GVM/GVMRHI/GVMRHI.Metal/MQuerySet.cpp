#include "MQuerySet.hpp"
#include "MDevice.hpp"
#include <string>

namespace GVM::RHI::Metal
{
    namespace
    {
        uint32_t queryResultStrideBytes(QueryType type)
        {
            if (type == QueryType::Timestamp)
            {
                return sizeof(uint64_t);
            }
            if (type == QueryType::PassCounterStageUtilization)
            {
                return sizeof(PassCounterStageUtilizationRawResult);
            }
            if (type == QueryType::PassCounterStatistic)
            {
                return sizeof(PassCounterStatisticRawResult);
            }
            return 0u;
        }
    } // namespace

    void MQuerySet::init(MDevice *device, const QuerySetDescriptor &descriptor, MTL::CounterSet *counterSet)
    {
        GVM_REQUIRE(device != nullptr && descriptor.count != 0u,
            "MQuerySet::init requires a valid device and non-zero query count.");
        const uint32_t stride = queryResultStrideBytes(descriptor.type);
        GVM_REQUIRE(stride != 0u, "MQuerySet::init received an unsupported query type.");
        GVM_REQUIRE(counterSet != nullptr, "MQuerySet::init requires the requested Metal counter set support.");
        if (descriptor.type == QueryType::Timestamp)
        {
            const auto support = device->getTimestampQuerySupport();
            GVM_REQUIRE(support.supported != False && support.passTimestampWritesSupported != False,
                "MQuerySet::init requires Metal pass timestamp query support.");
        }
        else
        {
            const auto support = device->getPassCounterQuerySupport();
            GVM_REQUIRE(support.supported != False, "MQuerySet::init requires Metal pass counter query support.");
        }

        mLabelName = descriptor.label;
        mType = descriptor.type;
        mCount = descriptor.count;
        mResultStrideBytes = stride;

        const auto desc = NS::TransferPtr(MTL::CounterSampleBufferDescriptor::alloc()->init());
        desc->setCounterSet(counterSet);
        desc->setSampleCount(descriptor.count);
#if TARGET_OS_OSX
        desc->setStorageMode(MTL::StorageModePrivate);
#else
        // On iOS, GPU blit resolveCounters does not wait for same-command-buffer pass counter writes;
        // Shared storage enables exact post-completion resolution via resolveCounterRange on unified memory.
        desc->setStorageMode(MTL::StorageModeShared);
#endif
        if (!descriptor.label.empty())
        {
            desc->setLabel(NS::String::string(descriptor.label.c_str(), NS::UTF8StringEncoding));
        }

        NS::Error *error = nullptr;
        mCounterSampleBuffer = NS::TransferPtr(device->getNativeDevice()->newCounterSampleBuffer(desc.get(), &error));
        if (!mCounterSampleBuffer)
        {
            std::string msg = "MQuerySet::init failed to create a Metal counter sample buffer.";
            if (error != nullptr && error->localizedDescription() != nullptr)
            {
                msg += " ";
                msg += error->localizedDescription()->utf8String();
            }
            GVM_FATAL(msg.c_str());
        }
    }

    QueryType MQuerySet::getType() const { return mType; }
    uint32_t MQuerySet::getCount() const { return mCount; }
    uint32_t MQuerySet::getResultStrideBytes() const { return mResultStrideBytes; }
    MTL::CounterSampleBuffer *MQuerySet::getNativeCounterSampleBuffer() const { return mCounterSampleBuffer.get(); }

    MQuerySet *validateMetalQueryWrites(
        const char *, QueryType expectedType, const QuerySet &querySet, uint32_t beginIndex, uint32_t endIndex)
    {
        if (querySet == nullptr)
        {
            return nullptr;
        }
        GVM_REQUIRE(beginIndex == QuerySetIndexUndefined || endIndex == QuerySetIndexUndefined || beginIndex != endIndex,
            "Metal pass query writes require distinct begin and end query indices.");
        auto *metalQuerySet = static_cast<MQuerySet *>(querySet.get());
        GVM_REQUIRE(metalQuerySet->getType() == expectedType, "Metal pass query writes received a query set with the wrong type.");
        GVM_REQUIRE((beginIndex == QuerySetIndexUndefined || beginIndex < metalQuerySet->getCount()) &&
            (endIndex == QuerySetIndexUndefined || endIndex < metalQuerySet->getCount()),
            "Metal pass query writes index exceeds the query set count.");
        return metalQuerySet;
    }

    NS::UInteger toMetalCounterSampleIndex(uint32_t index)
    {
        return index == QuerySetIndexUndefined ? MTL::CounterDontSample : static_cast<NS::UInteger>(index);
    }
} // namespace GVM::RHI::Metal
