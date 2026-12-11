#include "VKSubmissionManager.hpp"

#include "VKDevice.hpp"
#include "VKDiagnostics.hpp"
#include "Private/TimeUtils.hpp"

#include <EASTL/atomic.h>
#include <GVMRHI/GVMCpuProbe.hpp>

#include <cstring>

namespace GVM::RHI::Vulkan
{
    namespace
    {
        constexpr eastl::string_view SubmissionManagerLogCategory = "gvmrhi.vulkan.submission_manager";
        constexpr double kFrontNotReadyLogThresholdMs = 50.0;
        constexpr double kFrontNotReadyLogIntervalMs = 100.0;

        /** Creates one persistently mapped upload staging page through VMA. */
        VKUploadPage createUploadPage(VKDevice *device, uint64_t size)
        {
            GVM_REQUIRE(device != nullptr && size != 0u,
                "VKUploadAllocator requires a valid Vulkan device and non-zero page size.");
            VkBufferCreateInfo bufferInfo{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            bufferInfo.size = size;
            bufferInfo.usage = static_cast<VkBufferUsageFlags>(vk::BufferUsageFlagBits::eTransferSrc);
            bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

            VmaAllocationCreateInfo allocInfo = {};
            allocInfo.usage = VMA_MEMORY_USAGE_AUTO;
            allocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;

            VKUploadPage page = {};
            page.size = size;
            VmaAllocationInfo outInfo = {};
            VkBuffer nativeBuffer = VK_NULL_HANDLE;
            GVM_REQUIRE(vmaCreateBuffer(device->getAllocator(), &bufferInfo, &allocInfo, &nativeBuffer, &page.allocation, &outInfo) == VK_SUCCESS,
                "VKUploadAllocator failed to allocate upload staging memory.");
            page.buffer = nativeBuffer;
            device->setDebugObjectName(vk::ObjectType::eBuffer, reinterpret_cast<uint64_t>(nativeBuffer), "GVM upload page");
            page.mappedData = static_cast<uint8_t *>(outInfo.pMappedData);
            GVM_REQUIRE(page.mappedData != nullptr, "VKUploadAllocator expected persistently mapped host memory.");
            return page;
        }

        /** Destroys a list of upload staging pages through VMA. */
        void destroyUploadPages(VKDevice *device, eastl::vector<VKUploadPage> &pages)
        {
            for (VKUploadPage &page : pages)
            {
                if (device != nullptr && page.buffer && page.allocation != nullptr)
                {
                    vmaDestroyBuffer(device->getAllocator(), static_cast<VkBuffer>(page.buffer), page.allocation);
                }
                page = {};
            }
        }

        /** Queries a timeline semaphore counter value; fails fast on any Vulkan error. */
        uint64_t queryTimelineCounter(VKDevice *device, vk::Semaphore semaphore)
        {
            const auto rv = device->getNativeDevice().getSemaphoreCounterValue(semaphore);
            vkCheck(rv.result, "vkGetSemaphoreCounterValue");
            return rv.value;
        }
    } // namespace

    void VKSubmissionManager::init(VKDevice &device, const eastl::string &queueName)
    {
        destroy();
        mDevice = &device;
        mQueueName = queueName;
        mTimeline = eastl::make_shared<VKSubmissionTimeline>(device);
    }

    void VKSubmissionManager::destroy()
    {
        mInFlightSubmissions.clear();
        if (mTimeline)
        {
            mTimeline->close();
            mTimeline.reset();
        }
        mMostRecentSubmissionSerial = 0u;
        mQueueName.clear();
        mDevice = nullptr;
        mNextSubmissionId = 1u;
        mUserSubmitCount = 0u;
        mBackendSubmitCount = 0u;
        mLastRetiredSubmissionId.store(0u, eastl::memory_order_release);
        mLastFrontNotReadyLoggedSubmissionId = 0u;
        mLastFrontNotReadyLoggedAgeMs = 0.0;
    }

    void VKSubmissionManager::recordAcceptedSubmission(
        const TrackedSubmitRequest &request,
        eastl::shared_ptr<VKSubmissionState> &&acceptedCompletion,
        eastl::shared_ptr<VKSubmissionState> *outCompletion) noexcept
    {
        const VKSubmissionSerial submissionId = mInFlightSubmissions.back().submissionId;
        if (outCompletion != nullptr)
        {
            *outCompletion = eastl::move(acceptedCompletion);
        }
        mMostRecentSubmissionSerial = submissionId;
        mUserSubmitCount += request.countUserSubmit ? 1u : 0u;
        ++mBackendSubmitCount;
    }

    void VKSubmissionManager::validateTrackedSubmitRequest(const TrackedSubmitRequest &request) const
    {
        GVM_REQUIRE(mDevice != nullptr && request.queue != vk::Queue{} && request.commandBuffers != nullptr &&
            request.waitSemaphores != nullptr && request.signalSemaphores != nullptr &&
            request.encoders != nullptr && request.submitKind != nullptr,
            "VKSubmissionManager::executeTrackedSubmit requires valid submission request inputs.");
    }

    VKSubmissionSerial VKSubmissionManager::executeTrackedSubmit(
        const TrackedSubmitRequest &request, eastl::shared_ptr<VKSubmissionState> *completion)
    {
        validateTrackedSubmitRequest(request);
        const uint64_t submissionId = mNextSubmissionId++;
        auto acceptedCompletion = completion != nullptr ? eastl::make_shared<VKSubmissionState>(mTimeline, submissionId) : nullptr;
        eastl::vector<vk::CommandBufferSubmitInfo> commands;
        commands.reserve(request.commandBuffers->size());
        for (vk::CommandBuffer commandBuffer : *request.commandBuffers)
        {
            commands.push_back(vk::CommandBufferSubmitInfo{}.setCommandBuffer(commandBuffer));
        }
        eastl::vector<vk::SemaphoreSubmitInfo> signals = *request.signalSemaphores;
        signals.push_back(vk::SemaphoreSubmitInfo{}.setSemaphore(mTimeline->nativeSemaphore()).setValue(submissionId).setStageMask(vk::PipelineStageFlagBits2::eAllCommands));
        vk::SubmitInfo2 submitInfo = {};
        submitInfo.commandBufferInfoCount = static_cast<uint32_t>(commands.size());
        submitInfo.pCommandBufferInfos = commands.data();
        submitInfo.waitSemaphoreInfoCount = static_cast<uint32_t>(request.waitSemaphores->size());
        submitInfo.pWaitSemaphoreInfos = request.waitSemaphores->data();
        submitInfo.signalSemaphoreInfoCount = static_cast<uint32_t>(signals.size());
        submitInfo.pSignalSemaphoreInfos = signals.data();

        GVMCpuProbeScopeDetail(mDevice, SubmissionManagerLogCategory, "VKSubmissionManager::executeTrackedSubmit",
            "queue={} submission_id={} command_buffers={} encoders={} wait_semaphores={} signal_semaphores={} user_submit={} submit_kind={}",
            mQueueName.c_str(), submissionId, request.commandBuffers->size(), request.encoders->size(),
            request.waitSemaphores->size(), request.signalSemaphores->size(), request.countUserSubmit, request.submitKind);

        mInFlightSubmissions.push_back({submissionId, *request.encoders, std::chrono::steady_clock::now()});
        vk::Result submitResult = vk::Result::eSuccess;
        {
            GVMCpuProbeScopeDetail(mDevice, SubmissionManagerLogCategory, "VKSubmissionManager::executeTrackedSubmit.vkQueueSubmit2",
                "queue={} submission_id={} command_buffers={} wait_semaphores={} signal_semaphores={} submit_kind={}",
                mQueueName.c_str(), submissionId, request.commandBuffers->size(), request.waitSemaphores->size(),
                request.signalSemaphores->size(), request.submitKind);
            submitResult = request.queue.submit2(submitInfo);
        }
        if (submitResult != vk::Result::eSuccess)
        {
            mInFlightSubmissions.pop_back();
            vkCheck(submitResult, "vkQueueSubmit2");
        }
        recordAcceptedSubmission(request, eastl::move(acceptedCompletion), completion);
        return submissionId;
    }

    uint64_t VKSubmissionManager::nextValue() const { return mNextSubmissionId; }
    vk::SemaphoreSubmitInfo VKSubmissionManager::timelineWait(uint64_t value) const
    {
        return vk::SemaphoreSubmitInfo{}.setSemaphore(mTimeline->nativeSemaphore()).setValue(value).setStageMask(vk::PipelineStageFlagBits2::eAllCommands);
    }
    const eastl::shared_ptr<VKSubmissionTimeline> &VKSubmissionManager::timeline() const { return mTimeline; }
    size_t VKSubmissionManager::getInFlightCount() const { return mInFlightSubmissions.size(); }
    uint64_t VKSubmissionManager::getUserSubmitCount() const { return mUserSubmitCount; }
    uint64_t VKSubmissionManager::getBackendSubmitCount() const { return mBackendSubmitCount; }
    VKSubmissionSerial VKSubmissionManager::getMostRecentSubmissionSerial() const { return mMostRecentSubmissionSerial; }
    VKSubmissionSerial VKSubmissionManager::getOldestSubmissionSerial() const { return !mInFlightSubmissions.empty() ? mInFlightSubmissions.front().submissionId : 0u; }
    uint64_t VKSubmissionManager::getLastRetiredSubmissionId() const { return mLastRetiredSubmissionId.load(eastl::memory_order_acquire); }
    bool VKSubmissionManager::isRetired(VKSubmissionSerial serial) const { return serial <= mLastRetiredSubmissionId.load(eastl::memory_order_acquire); }

    bool VKSubmissionManager::isSubmissionSignaled(VKSubmissionSerial serial) const
    {
        if (isRetired(serial))
        {
            return true;
        }
        if (mDevice == nullptr || !mTimeline)
        {
            return false;
        }
        const uint64_t completedValue = queryTimelineCounter(mDevice, mTimeline->nativeSemaphore());
        return completedValue >= serial;
    }

    size_t VKSubmissionManager::pollCompletedSubmissions(
        const eastl::function<void(InFlightSubmission &submission)> &onRetired)
    {
        if (mInFlightSubmissions.empty())
        {
            return 0u;
        }
        const uint64_t completedValue = queryTimelineCounter(mDevice, mTimeline->nativeSemaphore());
        size_t retiredCount = 0u;
        while (!mInFlightSubmissions.empty())
        {
            InFlightSubmission &submission = mInFlightSubmissions.front();
            if (submission.submissionId > completedValue)
            {
                const double ageMs = Internal::elapsedMilliseconds(submission.submittedAt);
                if (ageMs >= kFrontNotReadyLogThresholdMs &&
                    (submission.submissionId != mLastFrontNotReadyLoggedSubmissionId || ageMs >= mLastFrontNotReadyLoggedAgeMs + kFrontNotReadyLogIntervalMs))
                {
                    GVMLogTrace(mDevice, SubmissionManagerLogCategory,
                        "event=submission_front_not_ready queue={} front_submission_id={} in_flight={} age_ms={:.3f} encoders={}",
                        mQueueName.c_str(), submission.submissionId, mInFlightSubmissions.size(), ageMs, submission.encoders.size());
                    mLastFrontNotReadyLoggedSubmissionId = submission.submissionId;
                    mLastFrontNotReadyLoggedAgeMs = ageMs;
                }
                break;
            }
            if (onRetired)
            {
                onRetired(submission);
            }
            mLastRetiredSubmissionId.store(submission.submissionId, eastl::memory_order_release);
            if (submission.submissionId == mLastFrontNotReadyLoggedSubmissionId)
            {
                mLastFrontNotReadyLoggedSubmissionId = 0u;
                mLastFrontNotReadyLoggedAgeMs = 0.0;
            }
            mInFlightSubmissions.pop_front();
            ++retiredCount;
        }
        return retiredCount;
    }

    void VKQueueCommandContextPool::init(vk::Device device, uint32_t queueFamilyIndex)
    {
        std::lock_guard lock(mMutex);
        mDevice = device;
        mQueueFamilyIndex = queueFamilyIndex;
        mAvailableCommandContexts.clear();
    }

    void VKQueueCommandContextPool::destroy()
    {
        eastl::vector<eastl::shared_ptr<VKCommandBufferContext>> toDestroy;
        {
            std::lock_guard lock(mMutex);
            toDestroy.swap(mAvailableCommandContexts);
            mQueueFamilyIndex = 0u;
            mDevice = nullptr;
        }
        toDestroy.clear();
    }

    eastl::shared_ptr<VKCommandBufferContext> VKQueueCommandContextPool::tryAcquire()
    {
        vk::Device device = nullptr;
        eastl::shared_ptr<VKCommandBufferContext> context;
        {
            std::lock_guard lock(mMutex);
            GVM_REQUIRE(static_cast<bool>(mDevice), "VKQueueCommandContextPool::tryAcquire was called before init.");
            if (mAvailableCommandContexts.empty())
            {
                return nullptr;
            }
            device = mDevice;
            context = eastl::move(mAvailableCommandContexts.back());
            mAvailableCommandContexts.pop_back();
        }
        if (context && context->commandPool)
        {
            vkCheck(device.resetCommandPool(context->commandPool.get()), "vkResetCommandPool");
        }
        return context;
    }

    eastl::shared_ptr<VKCommandBufferContext> VKQueueCommandContextPool::acquire()
    {
        if (auto reused = tryAcquire())
        {
            return reused;
        }
        vk::Device device = nullptr;
        uint32_t queueFamilyIndex = 0u;
        {
            std::lock_guard lock(mMutex);
            GVM_REQUIRE(static_cast<bool>(mDevice), "VKQueueCommandContextPool::acquire was called before init.");
            device = mDevice;
            queueFamilyIndex = mQueueFamilyIndex;
        }
        auto context = eastl::make_shared<VKCommandBufferContext>();
        context->commandPool = vkUnwrap(
            device.createCommandPoolUnique(
                vk::CommandPoolCreateInfo{vk::CommandPoolCreateFlagBits::eTransient | vk::CommandPoolCreateFlagBits::eResetCommandBuffer, queueFamilyIndex}),
            "vkCreateCommandPool");
        const vk::CommandBufferAllocateInfo allocInfo{context->commandPool.get(), vk::CommandBufferLevel::ePrimary, 1u};
        vkCheck(device.allocateCommandBuffers(&allocInfo, &context->commandBuffer), "vkAllocateCommandBuffers");
        return context;
    }

    void VKQueueCommandContextPool::recycle(eastl::shared_ptr<VKCommandBufferContext> context)
    {
        if (!context)
        {
            return;
        }
        std::lock_guard lock(mMutex);
        if (mDevice)
        {
            mAvailableCommandContexts.push_back(eastl::move(context));
        }
    }

    void VKUploadAllocator::init(VKDevice *device)
    {
        GVM_REQUIRE(device != nullptr, "VKUploadAllocator::init requires a valid Vulkan device.");
        mDevice = device;
        eastl::vector<VKUploadPage> pages = mPages.releaseAll();
        destroyUploadPages(mDevice, pages);
    }

    eastl::optional<VKUploadSlice> VKUploadAllocator::tryAllocateAndWrite(const void *data, uint64_t size, uint64_t alignment)
    {
        GVM_REQUIRE(mDevice != nullptr, "VKUploadAllocator::allocateAndWrite was called before init.");
        GVM_REQUIRE(data != nullptr && size != 0u,
            "VKUploadAllocator::allocateAndWrite requires non-null source data and non-zero size.");
        const auto slice = mPages.tryAllocate(size, alignment);
        if (!slice.has_value())
        {
            return eastl::nullopt;
        }
        std::memcpy(slice->mappedData, data, size);
        GVM_REQUIRE(vmaFlushAllocation(mDevice->getAllocator(), slice->page.allocation, slice->offset, size) == VK_SUCCESS,
            "VKUploadAllocator failed to flush upload memory.");
        return VKUploadSlice{slice->page.buffer, slice->offset, slice->mappedData};
    }

    VKUploadSlice VKUploadAllocator::allocateAndWrite(const void *data, uint64_t size, uint64_t alignment)
    {
        if (auto existing = tryAllocateAndWrite(data, size, alignment))
        {
            return *existing;
        }
        mPages.addPage(createUploadPage(mDevice, Private::UploadPageAllocator<VKUploadPage>::pageSizeFor(size)));
        auto created = tryAllocateAndWrite(data, size, alignment);
        GVM_REQUIRE(created.has_value(), "VKUploadAllocator failed to sub-allocate from a new upload page.");
        return *created;
    }

    void VKUploadAllocator::onSubmission(VKSubmissionSerial serial) { mPages.markSubmitted(serial); }

    void VKUploadAllocator::onCompleted(uint64_t lastRetiredSubmissionId)
    {
        eastl::vector<VKUploadPage> evicted = mPages.reclaim(lastRetiredSubmissionId);
        destroyUploadPages(mDevice, evicted);
    }

    void VKUploadAllocator::destroy()
    {
        eastl::vector<VKUploadPage> pages = mPages.releaseAll();
        destroyUploadPages(mDevice, pages);
        mDevice = nullptr;
    }
} // namespace GVM::RHI::Vulkan
