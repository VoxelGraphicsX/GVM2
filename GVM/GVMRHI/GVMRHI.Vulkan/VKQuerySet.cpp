#include "VKQuerySet.hpp"

#include "VKDevice.hpp"

namespace GVM::RHI::Vulkan
{
    void VKQuerySet::init(VKDevice &device, const QuerySetDescriptor &descriptor)
    {
        GVM_REQUIRE(descriptor.type == QueryType::Timestamp,
            "VKQuerySet::init only supports QueryType::Timestamp on Vulkan.");
        GVM_REQUIRE(descriptor.count != 0u, "VKQuerySet::init requires a non-zero query count.");
        GVM_REQUIRE(device.getTimestampQuerySupport().supported != False,
            "VKQuerySet::init requires Vulkan timestamp query support on the selected queue family.");

        mLabelName = descriptor.label;
        mType = descriptor.type;
        mCount = descriptor.count;
        mResultStrideBytes = sizeof(uint64_t);

        vk::QueryPoolCreateInfo createInfo = {};
        createInfo.queryType = vk::QueryType::eTimestamp;
        createInfo.queryCount = descriptor.count;
        mQueryPool = vkUnwrap(device.getNativeDevice().createQueryPoolUnique(createInfo), "vkCreateQueryPool");
        device.setDebugObjectName(vk::ObjectType::eQueryPool, reinterpret_cast<uint64_t>(static_cast<VkQueryPool>(mQueryPool.get())), mLabelName.c_str());
    }

    QueryType VKQuerySet::getType() const { return mType; }
    uint32_t VKQuerySet::getCount() const { return mCount; }
    uint32_t VKQuerySet::getResultStrideBytes() const { return mResultStrideBytes; }
    vk::QueryPool VKQuerySet::getNativeQueryPool() const { return mQueryPool.get(); }
    uint64_t VKQuerySet::lastUse(uint32_t lane) const { return mLastUse[lane]; }
    void VKQuerySet::acceptUse(uint32_t lane, uint64_t value) { mLastUse[lane] = value; }
} // namespace GVM::RHI::Vulkan
