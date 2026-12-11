#include <gtest/gtest.h>

#include <GVMTestCommon.hpp>
#include <GVMCore/Private/GDeviceProxy.hpp>
#include <GVMCore/Private/GQueue.hpp>
#include <GVMRHI/GVMRHI.hpp>
#include <GVMRHI/Private/SubmissionState.hpp>
#if defined(__APPLE__)
#include "MCommandEncoder.hpp"
#include "MDevice.hpp"
#include "MQueue.hpp"
#endif
#if defined(GVM_RHI_TESTS_HAS_VULKAN)
#include <GVMRHI/GVMRHI.Vulkan/VKTesting.hpp>
#endif

#include <array>
#include <cstring>
#include <atomic>
#include <thread>
#include <functional>

namespace
{
    /// Queries backend DeviceObjectCache creation count directly without public RHI test hooks.
    uint64_t getCachedObjectCreationCountForTest(GVM::RHI::Device device)
    {
#if defined(__APPLE__)
        if (auto *metalDevice = dynamic_cast<GVM::RHI::Metal::MDevice *>(device))
        {
            return metalDevice->getObjectCache().getCreationCount();
        }
#endif
#if defined(GVM_RHI_TESTS_HAS_VULKAN)
        if (GVM::RHI::Vulkan::Testing::isVulkanDevice(device))
        {
            return GVM::RHI::Vulkan::Testing::getObjectCacheCreationCount(device);
        }
#endif
        return 0u;
    }

    /// Requests a preferred queue on a worker thread to exercise concurrent lazy queue initialization.
    void requestPreferredQueue(GVM::RHI::DeviceImpl &device, GVM::RHI::QueuePreference preference, GVM::RHI::Queue &result)
    {
        result = device.getQueue({.prefer = preference});
    }

    const char *backendName(GVM::RHI::GraphicsBackend backend)
    {
        switch (backend)
        {
        case GVM::RHI::GraphicsBackend::Metal:
            return "metal";
        case GVM::RHI::GraphicsBackend::Vulkan:
            return "vulkan";
        default:
            return "undefined";
        }
    }

    constexpr const char *kComputeShaderCode = R"(
#include <metal_stdlib>
using namespace metal;

kernel void test_main(uint3 gid [[thread_position_in_grid]])
{
}
)";

    class RhiSmokeTest : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            instance = GVM::Tests::createTestInstance();
            ASSERT_NE(instance, nullptr);

            device = instance->createDevice();
            ASSERT_NE(device, nullptr);
            ASSERT_NE(device->getMainQueue(), nullptr);
        }

        void TearDown() override
        {
            if (instance != nullptr)
            {
                GVM::RHI::destroyInstance(instance);
                instance = nullptr;
            }
            device = nullptr;
        }

        GVM::RHI::Instance instance = nullptr;
        GVM::RHI::Device device = nullptr;

        [[nodiscard]]
        bool inlineMetalShaderSupported() const
        {
            return instance != nullptr && instance->getBackend() == GVM::RHI::GraphicsBackend::Metal;
        }
    };

    struct BufferMapCase
    {
        const char *name;
        GVM::RHI::BufferUsageFlags usage;
        bool requiresWritePointer;
        bool requiresReadPointer;
    };

    /// Returns true when a diagnostics resource snapshot contains an entry with the requested label.
    bool snapshotContainsLabel(const GVM::RHI::DiagnosticsResourceSnapshot &snapshot, const char *label)
    {
        for (const GVM::RHI::DiagnosticsResourceSnapshotEntry &entry : snapshot.entries)
        {
            if (entry.label == label)
            {
                return true;
            }
        }
        return false;
    }

    /// Returns the first diagnostics resource snapshot entry matching the requested label.
    const GVM::RHI::DiagnosticsResourceSnapshotEntry *findSnapshotEntry(const GVM::RHI::DiagnosticsResourceSnapshot &snapshot, const char *label)
    {
        for (const GVM::RHI::DiagnosticsResourceSnapshotEntry &entry : snapshot.entries)
        {
            if (entry.label == label)
            {
                return &entry;
            }
        }
        return nullptr;
    }

    /// Verifies queue preferences have stable identities and unsupported indices fall back to the graphics queue.
    TEST_F(RhiSmokeTest, PreferredQueuesAreStableAndUnsupportedIndicesFallBack)
    {
        using namespace GVM::RHI;
        const auto mainQueue = device->getMainQueue();
        EXPECT_EQ(device->getQueue({.prefer = QueuePreference::Graphics}), mainQueue);
        for (QueuePreference preference : {QueuePreference::Graphics, QueuePreference::Compute, QueuePreference::Transfer})
        {
            const auto preferred = device->getQueue({.prefer = preference});
            EXPECT_NE(preferred, nullptr);
            EXPECT_EQ(device->getQueue({.prefer = preference}), preferred);
            EXPECT_EQ(device->getQueue({.prefer = preference, .index = 4096}), mainQueue);
        }
    }

    /// Creates stable queue identities concurrently and verifies Metal exposes distinct native transfer capacity.
    TEST_F(RhiSmokeTest, ConcurrentQueueRequestsExposeIndependentMetalTransfer)
    {
        using namespace GVM::RHI;
        eastl::array<Queue, 8> results{};
        eastl::array<GVM::Tests::ScopedThread, 8> workers;
        for (uint32_t index = 0; index < workers.size(); ++index)
        {
            const auto preference = index % 2 == 0 ? QueuePreference::Compute : QueuePreference::Transfer;
            workers[index] = GVM::Tests::ScopedThread(requestPreferredQueue, std::ref(*device), preference, std::ref(results[index]));
        }
        for (auto &worker : workers)
        {
            worker.join();
        }
        for (uint32_t index = 0; index < results.size(); ++index)
        {
            ASSERT_NE(results[index], nullptr);
            EXPECT_EQ(results[index], results[index % 2]);
        }
#if defined(__APPLE__)
        if (instance->getBackend() == GraphicsBackend::Metal)
        {
            const auto *graphics = dynamic_cast<Metal::MQueue *>(device->getMainQueue());
            const auto *compute = dynamic_cast<Metal::MQueue *>(results[0]);
            const auto *transfer = dynamic_cast<Metal::MQueue *>(results[1]);
            ASSERT_NE(graphics, nullptr);
            ASSERT_NE(compute, nullptr);
            ASSERT_NE(transfer, nullptr);
            EXPECT_NE(transfer->getNativeQueue(), graphics->getNativeQueue());
            EXPECT_NE(transfer->getNativeQueue(), compute->getNativeQueue());
        }
#endif
    }

    /// Carries copied bytes through transfer, compute, and graphics queues using explicit GPU dependencies.
    TEST_F(RhiSmokeTest, TransferQueueCopiesJoinComputeAndGraphics)
    {
        using namespace GVM::RHI;
        auto *graphics = device->getMainQueue();
        auto *transfer = device->getQueue({.prefer = QueuePreference::Transfer});
        auto *compute = device->getQueue({.prefer = QueuePreference::Compute});
        const auto source = device->createBuffer({.usage = BufferUsage::CopySrc | BufferUsage::CopyDst, .size = 32});
        const auto copied = device->createBuffer({.usage = BufferUsage::CopySrc | BufferUsage::CopyDst, .size = 32});
        const auto output = device->createBuffer({.usage = BufferUsage::CopySrc | BufferUsage::CopyDst, .size = 32});
        graphics->fillBuffer(source, 0x37);
        const auto uploaded = graphics->submit({}, {});
        transfer->copyBufferToBuffer(source, copied);
        const auto transferred = transfer->submit({}, {uploaded});
        compute->copyBufferToBuffer(copied, output);
        const auto computed = compute->submit({}, {transferred});
        auto readback = graphics->readBufferAsync(output);
        ASSERT_TRUE(graphics->submit({}, {computed}).wait(5'000'000'000ull));
        readback->wait();
        ASSERT_EQ(readback->getData().size(), 32u);
        for (uint8_t value : readback->getData())
        {
            EXPECT_EQ(value, 0x37u);
        }
    }

    /// Orders a subrange copy between two uploads using explicit GPU dependencies without flushing pending writes early.
    TEST_F(RhiSmokeTest, CrossQueueCopyWaitsForUploadAndPrecedesOverwrite)
    {
        using namespace GVM::RHI;
        auto *first = device->getMainQueue();
        auto *second = device->getQueue({.prefer = QueuePreference::Compute});
        if (first == second)
        {
            GTEST_SKIP() << "Only one queue is exposed by this device.";
        }
        const std::array<uint32_t, 4> initial{3, 5, 7, 11};
        const std::array<uint32_t, 4> replacement{13, 17, 19, 23};
        auto source = device->createBuffer({.usage = BufferUsage::CopySrc | BufferUsage::CopyDst, .size = sizeof(initial)});
        auto snapshot = device->createBuffer({.usage = BufferUsage::CopySrc | BufferUsage::CopyDst, .size = sizeof(initial)});
        first->writeBuffer({source, 0, sizeof(initial)}, initial.data(), sizeof(initial));
        const auto uploaded = first->submit({}, {});
        first->writeBuffer({source, 0, sizeof(initial)}, replacement.data(), sizeof(initial));
        auto encoder = second->createCommandEncoder();
        auto copy = encoder->beginBlitPass({});
        copy->copyBufferToBuffer({source, 4, 8}, {snapshot, 0, 8});
        copy->end();
        encoder->end();
        const auto copied = second->submit({encoder}, {uploaded});
        auto saved = first->readBufferAsync({snapshot, 0, 8});
        auto current = first->readBufferAsync({source, 0, sizeof(initial)});
        ASSERT_TRUE(first->submit({}, {copied}).wait(5'000'000'000ull));
        saved->wait();
        current->wait();
        const auto originalBytes = saved->getData();
        const auto updatedBytes = current->getData();
        ASSERT_EQ(originalBytes.size(), 8u);
        ASSERT_EQ(updatedBytes.size(), sizeof(initial));
        EXPECT_EQ(std::memcmp(originalBytes.data(), initial.data() + 1, 8), 0);
        EXPECT_EQ(std::memcmp(updatedBytes.data(), replacement.data(), sizeof(initial)), 0);
        snapshot.reset();
        source.reset();
    }

    /// Verifies an empty batch still produces a GPU completion and repeated waits remain valid.
    TEST_F(RhiSmokeTest, SubmissionEmptyBatchAndRepeatedDependenciesComplete)
    {
        auto *queue = device->getMainQueue();
        const auto first = queue->submit({}, {});
        const auto second = queue->submit({}, {first, first});
        const auto third = queue->submit({}, {first, second});
        ASSERT_TRUE(third.wait(5'000'000'000ull));
        EXPECT_TRUE(first.isComplete());
        EXPECT_TRUE(second.wait(0));
        EXPECT_TRUE(third.isComplete());
    }

    /// Verifies a new submission preserves upload, user-copy and readback ordering through dependencies.
    TEST_F(RhiSmokeTest, SubmissionOrdersPendingTransfersAndUserCommands)
    {
        using namespace GVM::RHI;
        auto *queue = device->getMainQueue();
        const std::array<uint32_t, 4> expected = {17, 29, 43, 71};
        const auto source = device->createBuffer({.label = "SubmissionSource",
            .usage = BufferUsage::CopySrc | BufferUsage::CopyDst, .size = sizeof(expected)});
        const auto target = device->createBuffer({.label = "SubmissionTarget",
            .usage = BufferUsage::CopySrc | BufferUsage::CopyDst, .size = sizeof(expected)});
        queue->writeBuffer(BufferRange(source, 0, sizeof(expected)), expected.data(), sizeof(expected));
        auto encoder = queue->createCommandEncoder();
        auto pass = encoder->beginBlitPass({});
        pass->copyBufferToBuffer(BufferRange(source, 0, sizeof(expected)), BufferRange(target, 0, sizeof(expected)));
        pass->end();
        encoder->end();
        auto readback = queue->readBufferAsync(BufferRange(target, 0, sizeof(expected)));
        const auto copied = queue->submit({encoder}, {});
        const auto joined = queue->submit({}, {copied, copied});
        ASSERT_TRUE(joined.wait(5'000'000'000ull));
        readback->wait();
        const auto bytes = readback->getData();
        ASSERT_EQ(bytes.size(), sizeof(expected));
        EXPECT_EQ(std::memcmp(bytes.data(), expected.data(), sizeof(expected)), 0);
    }

    /// Verifies copied completion handles allow concurrent host waits without queue access.
    TEST_F(RhiSmokeTest, SubmissionSupportsConcurrentHostWaiters)
    {
        const auto completion = device->getMainQueue()->submit({}, {});
        std::atomic<uint32_t> completed{0};
        eastl::vector<std::thread> waiters;
        for (uint32_t index = 0; index < 4; ++index)
        {
            waiters.emplace_back([completion, &completed]
            {
                if (completion.wait(5'000'000'000ull))
                {
                    completed.fetch_add(1);
                }
            });
        }
        for (auto &waiter : waiters)
        {
            waiter.join();
        }
        EXPECT_EQ(completed.load(), 4u);
    }

    /// Verifies device teardown drains accepted work and leaves retained completions queryable.
    TEST_F(RhiSmokeTest, SubmissionOutlivesDeviceAndQueueWrappers)
    {
        const auto completion = device->getMainQueue()->submit({}, {});
        GVM::RHI::destroyInstance(instance);
        instance = nullptr;
        device = nullptr;
        EXPECT_TRUE(completion.wait(0));
        EXPECT_TRUE(completion.isComplete());
    }

    /// Verifies cross-platform RHI::waitAny and HostTimeline wake host waiters without polling.
    TEST_F(RhiSmokeTest, SubmissionWaitAnyAndHostTimelineSupportZeroPollingWakeups)
    {
        using namespace GVM::RHI;
        auto hostTimeline = device->createHostTimeline();
        ASSERT_TRUE(hostTimeline.isValid());
        EXPECT_EQ(hostTimeline.currentValue(), 0u);
        EXPECT_FALSE(waitAny({}, &hostTimeline, 1u, 1'000'000ull));

        GVM::Tests::ScopedThread signaler([hostTimeline]()
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            EXPECT_EQ(hostTimeline.signal(), 1u);
        });
        EXPECT_TRUE(waitAny({}, &hostTimeline, 1u, 5'000'000'000ull));
        EXPECT_EQ(hostTimeline.currentValue(), 1u);
        signaler.join();

        auto *mainQueue = device->getMainQueue();
        auto *auxQueue = device->getQueue({.prefer = QueuePreference::Transfer});
        const auto subA = mainQueue->submit({}, {});
        const auto subB = auxQueue->submit({}, {});
        EXPECT_GT(subA.timelineValue(), 0u);
        EXPECT_GT(subB.timelineValue(), 0u);
        const std::array<Submission, 2> submissions{subA, subB};
        EXPECT_TRUE(waitAny(submissions, &hostTimeline, 2u, 5'000'000'000ull));
        EXPECT_TRUE(subA.wait(5'000'000'000ull));
        EXPECT_TRUE(subB.wait(5'000'000'000ull));
    }

    /// Lets an independent upload pass a stalled producer, then verifies an explicit GPU wait orders the consuming copy.
    TEST_F(RhiSmokeTest, SubmissionMetalCrossQueueWaitAndTimeout)
    {
#if !defined(__APPLE__)
        GTEST_SKIP() << "This test exercises native Metal queues and a host-signaled Metal event.";
#else
        if (!inlineMetalShaderSupported())
        {
            GTEST_SKIP() << "This test exercises native Metal queues and a host-signaled Metal event.";
        }
        using namespace GVM::RHI;
        auto &metalDevice = *static_cast<Metal::MDevice *>(device);
        auto *consumer = device->getQueue({.prefer = QueuePreference::Compute});
        if (consumer == device->getMainQueue())
        {
            GTEST_SKIP() << "Two distinct Metal queues are required.";
        }
        auto gate = NS::TransferPtr(metalDevice.getNativeDevice()->newSharedEvent());
        const auto source = device->createBuffer({.label = "SubmissionGatedSource",
            .usage = BufferUsage::CopySrc | BufferUsage::CopyDst, .size = 16});
        const auto target = device->createBuffer({.label = "SubmissionGatedTarget",
            .usage = BufferUsage::CopySrc | BufferUsage::CopyDst, .size = 16});
        auto producerEncoder = device->getMainQueue()->createCommandEncoder();
        static_cast<Metal::MCommandEncoder *>(producerEncoder.get())->getNativeCommandEncoder()->encodeWait(gate.get(), 1);
        auto producerPass = producerEncoder->beginBlitPass({});
        producerPass->fillBuffer(BufferRange(source, 0, 16), 0x3a);
        producerPass->end();
        producerEncoder->end();
        try
        {
            const auto produced = device->getMainQueue()->submit({producerEncoder}, {});
            const std::array<uint8_t, 16> zeros{};
            consumer->writeBuffer({target, 0, zeros.size()}, zeros.data(), zeros.size());
            EXPECT_TRUE(consumer->submit({}, {}).wait(2'000'000'000ull));
            EXPECT_FALSE(produced.isComplete());
            auto consumerEncoder = consumer->createCommandEncoder();
            auto consumerPass = consumerEncoder->beginBlitPass({});
            consumerPass->copyBufferToBuffer(BufferRange(source, 0, 16), BufferRange(target, 0, 16));
            consumerPass->end();
            consumerEncoder->end();
            auto readback = consumer->readBufferAsync(BufferRange(target, 0, 16));
            const auto consumed = consumer->submit({consumerEncoder}, {produced});
            EXPECT_FALSE(produced.wait(1'000'000));
            EXPECT_FALSE(consumed.wait(1'000'000));
            gate->setSignaledValue(1);
            EXPECT_TRUE(consumed.wait(5'000'000'000ull));
            readback->wait();
            const auto bytes = readback->getData();
            EXPECT_EQ(bytes.size(), 16u);
            for (const auto byte : bytes)
            {
                EXPECT_EQ(byte, 0x3a);
            }
        }
        catch (...)
        {
            gate->setSignaledValue(1);
            throw;
        }
#endif
    }

    /// Verifies the device reports a device-local heap budget and that heap usage follows a large allocation and its release.
    TEST_F(RhiSmokeTest, ReportsDeviceLocalMemoryHeapBudget)
    {
        const GVM::RHI::DeviceMemoryBudget initial = device->getMemoryBudget();
        ASSERT_FALSE(initial.heaps.empty());
        bool sawDeviceLocalBudget = false;
        for (const auto &heap : initial.heaps)
        {
            if (heap.deviceLocal && heap.budgetBytes > 0u)
            {
                sawDeviceLocalBudget = true;
            }
        }
        EXPECT_TRUE(sawDeviceLocalBudget);

        const auto deviceLocalUsage = [](const GVM::RHI::DeviceMemoryBudget &budget)
        {
            uint64_t usage = 0u;
            for (const auto &heap : budget.heaps)
            {
                if (heap.deviceLocal)
                {
                    usage += heap.usageBytes;
                }
            }
            return usage;
        };
        const uint64_t baselineUsage = deviceLocalUsage(initial);
        // Larger than half of VMA's 256 MiB preferred block size, so Vulkan gives the buffer a dedicated
        // allocation whose memory is returned immediately when the buffer is destroyed.
        constexpr uint64_t AllocationBytes = 192u * 1024u * 1024u;
        auto buffer = device->createBuffer({
            .label = "MemoryBudgetProbe",
            .usage = GVM::RHI::BufferUsage::Storage,
            .size = AllocationBytes,
        });
        ASSERT_FALSE(buffer.isNull());
        const uint64_t allocatedUsage = deviceLocalUsage(device->getMemoryBudget());
        EXPECT_GE(allocatedUsage, baselineUsage + AllocationBytes);
        buffer.reset();
        buffer.reset();
        // Advance queue maintenance before reading the post-release memory budget.
        device->getMainQueue()->submit({});
        const uint64_t freedUsage = deviceLocalUsage(device->getMemoryBudget());
        EXPECT_LT(freedUsage, allocatedUsage);
    }

    TEST_F(RhiSmokeTest, CreatesMappableBufferObject)
    {
        auto buffer = device->createBuffer({
            .label = "SmokeMappedBuffer",
            .usage = GVM::RHI::BufferUsage::MapRead | GVM::RHI::BufferUsage::MapWrite,
            .size = sizeof(uint32_t) * 4,
        });
        ASSERT_FALSE(buffer.isNull());
        EXPECT_EQ(buffer->getStorageSize(), sizeof(uint32_t) * 4);

        buffer.reset();
    }

    TEST_F(RhiSmokeTest, DiagnosticsResourceSnapshotTracksBufferAndTextureLabels)
    {
        auto buffer = device->createBuffer({
            .label = "DiagnosticsSnapshotBuffer",
            .usage = GVM::RHI::BufferUsage::Storage | GVM::RHI::BufferUsage::CopyDst,
            .size = 1024u,
        });
        ASSERT_FALSE(buffer.isNull());

        auto texture = device->createTexture({
            .label = "DiagnosticsSnapshotTexture",
            .usage = GVM::RHI::TextureUsage::RenderAttachment | GVM::RHI::TextureUsage::CopySrc,
            .size = {16u, 8u, 1u},
            .format = GVM::RHI::TextureFormat::RGBA8Unorm,
        });
        ASSERT_FALSE(texture.isNull());

        const GVM::RHI::DiagnosticsResourceSnapshot snapshot = device->getDiagnosticsResourceSnapshot();
        const GVM::RHI::DiagnosticsResourceSnapshotEntry *bufferEntry = findSnapshotEntry(snapshot, "DiagnosticsSnapshotBuffer");
        const GVM::RHI::DiagnosticsResourceSnapshotEntry *textureEntry = findSnapshotEntry(snapshot, "DiagnosticsSnapshotTexture");
        ASSERT_NE(bufferEntry, nullptr);
        ASSERT_NE(textureEntry, nullptr);

        EXPECT_EQ(bufferEntry->kind, GVM::RHI::DiagnosticsResourceKind::Buffer);
        EXPECT_EQ(bufferEntry->estimatedBytes, 1024u);
        EXPECT_EQ(textureEntry->kind, GVM::RHI::DiagnosticsResourceKind::Texture);
        EXPECT_EQ(textureEntry->width, 16u);
        EXPECT_EQ(textureEntry->height, 8u);
        EXPECT_EQ(textureEntry->depth, 1u);
        EXPECT_EQ(textureEntry->format, GVM::RHI::TextureFormat::RGBA8Unorm);
        EXPECT_GE(textureEntry->estimatedBytes, 16u * 8u * 4u);
        EXPECT_GE(snapshot.totalEstimatedBytes, bufferEntry->estimatedBytes + textureEntry->estimatedBytes);

        buffer.reset();
        texture.reset();
        buffer.reset();
        texture.reset();

        const GVM::RHI::DiagnosticsResourceSnapshot afterFreeSnapshot = device->getDiagnosticsResourceSnapshot();
        EXPECT_FALSE(snapshotContainsLabel(afterFreeSnapshot, "DiagnosticsSnapshotBuffer"));
        EXPECT_FALSE(snapshotContainsLabel(afterFreeSnapshot, "DiagnosticsSnapshotTexture"));
    }

    /// Verifies native intrusive refcounting across TextureView->Texture ownership and safe free* no-ops.
    TEST_F(RhiSmokeTest, IntrusiveRefcountingKeepsTextureAliveForView)
    {
        using namespace GVM::RHI;

        Texture texture = device->createTexture({
            .label = "IntrusiveRefTexture",
            .usage = TextureUsage::TextureBinding | TextureUsage::CopyDst,
            .size = {4u, 4u, 1u},
            .format = TextureFormat::RGBA8Unorm,
        });
        ASSERT_FALSE(texture.isNull());

        TextureView viewA = texture->createView();
        TextureView viewB = texture->createView();
        ASSERT_FALSE(viewA.isNull());
        EXPECT_EQ(viewA.get(), viewB.get());
        EXPECT_EQ(viewA->getSourceTexture(), texture.get());

        // Dropping the Texture handle while a TextureView remains must keep the parent Texture alive.
        texture.reset();
        EXPECT_TRUE(snapshotContainsLabel(device->getDiagnosticsResourceSnapshot(), "IntrusiveRefTexture"));
        EXPECT_NE(viewA->getSourceTexture(), nullptr);
        EXPECT_EQ(viewA->getWidth(), 4u);
        EXPECT_EQ(viewA->getHeight(), 4u);

        // Dropping the last TextureView must immediately break the cache link and destroy the parent Texture (zero cycle leak).
        viewB.reset();
        EXPECT_TRUE(snapshotContainsLabel(device->getDiagnosticsResourceSnapshot(), "IntrusiveRefTexture"));
        viewA.reset();
        EXPECT_FALSE(snapshotContainsLabel(device->getDiagnosticsResourceSnapshot(), "IntrusiveRefTexture"));
    }

    /// Verifies in-flight command buffers keep buffers, textures, and views alive after immediate handle drop on both backends.
    TEST_F(RhiSmokeTest, InFlightTextureAndBufferSurviveImmediateHandleDrop)
    {
        using namespace GVM::RHI;

        constexpr uint32_t kTexSize = 64u;
        constexpr uint32_t kRowBytes = kTexSize * 4u;
        constexpr uint32_t kTotalBytes = kRowBytes * kTexSize;
        eastl::vector<uint8_t> expectedPixels(kTotalBytes, 0u);
        for (uint32_t i = 0u; i < kTotalBytes; i += 4u)
        {
            expectedPixels[i + 0u] = static_cast<uint8_t>((i * 3u + 17u) & 0xFFu);
            expectedPixels[i + 1u] = static_cast<uint8_t>((i * 5u + 41u) & 0xFFu);
            expectedPixels[i + 2u] = static_cast<uint8_t>((i * 7u + 83u) & 0xFFu);
            expectedPixels[i + 3u] = 255u;
        }

        auto srcBuf = device->createBuffer({
            .label = "InFlightDroppedSrcBuf",
            .usage = BufferUsage::CopySrc | BufferUsage::CopyDst,
            .size = kTotalBytes,
        });
        auto dstBuf = device->createBuffer({
            .label = "InFlightKeptDstBuf",
            .usage = BufferUsage::CopyDst | BufferUsage::CopySrc,
            .size = kTotalBytes,
        });
        auto srcTex = device->createTexture({
            .label = "InFlightDroppedSrcTex",
            .usage = TextureUsage::CopyDst | TextureUsage::CopySrc | TextureUsage::TextureBinding,
            .size = {kTexSize, kTexSize, 1u},
            .format = TextureFormat::RGBA8Unorm,
        });
        auto dstTex = device->createTexture({
            .label = "InFlightKeptDstTex",
            .usage = TextureUsage::CopyDst | TextureUsage::CopySrc | TextureUsage::TextureBinding,
            .size = {kTexSize, kTexSize, 1u},
            .format = TextureFormat::RGBA8Unorm,
        });
        auto srcView = srcTex->createView();
        ASSERT_FALSE(srcView.isNull());

        auto *queue = device->getMainQueue();
        queue->writeBuffer(BufferRange(srcBuf), expectedPixels.data(), kTotalBytes);
        queue->writeTexture({.texture = srcTex}, expectedPixels.data(), kTotalBytes,
            {.bytesPerRow = kRowBytes, .rowsPerImage = kTexSize}, {kTexSize, kTexSize, 1u});

        auto encoder = queue->createCommandEncoder();
        auto blit = encoder->beginBlitPass({.label = "InFlightDropCopyPass"});
        blit->copyBufferToBuffer(BufferRange(srcBuf, 0u, kTotalBytes), BufferRange(dstBuf, 0u, kTotalBytes));
        blit->copyTextureToTexture({.texture = srcTex}, {.texture = dstTex}, {kTexSize, kTexSize, 1u});
        blit->end();
        encoder->end();

        auto submission = queue->submit({encoder}, {});
        // Immediately drop user handles and encoders before GPU completion.
        blit.reset();
        encoder.reset();
        srcView.reset();
        srcTex.reset();
        srcBuf.reset();

        ASSERT_TRUE(submission.wait(10'000'000'000ull));

        auto bufReadback = queue->readBufferAsync(BufferRange(dstBuf));
        auto texReadback = queue->readTextureAsync({.texture = dstTex},
            {.bytesPerRow = kRowBytes, .rowsPerImage = kTexSize}, {kTexSize, kTexSize, 1u});
        ASSERT_TRUE(queue->submit({}, {}).wait(10'000'000'000ull));
        bufReadback->wait();
        texReadback->wait();

        ASSERT_EQ(bufReadback->getData().size(), kTotalBytes);
        ASSERT_EQ(texReadback->getData().size(), kTotalBytes);
        for (uint32_t i = 0u; i < kTotalBytes; ++i)
        {
            ASSERT_EQ(bufReadback->getData()[i], expectedPixels[i]) << "Buffer byte mismatch at " << i;
            ASSERT_EQ(texReadback->getData()[i], expectedPixels[i]) << "Texture byte mismatch at " << i;
        }

        // Advance collection point and verify dropped sources were physically destroyed.
        ASSERT_TRUE(queue->submit({}, {}).wait(10'000'000'000ull));
        const auto snapshot = device->getDiagnosticsResourceSnapshot();
        EXPECT_FALSE(snapshotContainsLabel(snapshot, "InFlightDroppedSrcBuf"));
        EXPECT_FALSE(snapshotContainsLabel(snapshot, "InFlightDroppedSrcTex"));
    }

    /// Requires Metal snapshots taken during texture replacement to contain only complete, live metadata.
    TEST_F(RhiSmokeTest, MetalResourceSnapshotsObserveLiveTexturesDuringReplacement)
    {
        using namespace GVM::RHI;
        if (instance->getBackend() != GraphicsBackend::Metal)
        {
            GTEST_SKIP() << "Exercises the Metal live texture registry.";
        }
        const TextureDescriptor descriptor = {.label = "SnapshotReplacement", .usage = TextureUsage::TextureBinding,
            .size = {7, 5, 1}, .format = TextureFormat::RGBA8Unorm};
        auto live = device->createTexture(descriptor);
        std::atomic<uint32_t> samples{0};
        bool consistent = true;
        GVM::Tests::ScopedThread observer([&](GVM::Tests::StopToken stop)
        {
            while (!stop.stop_requested())
            {
                const auto snapshot = device->getDiagnosticsResourceSnapshot();
                uint32_t matches = 0;
                for (const auto &entry : snapshot.entries)
                {
                    if (entry.label == descriptor.label)
                    {
                        ++matches;
                        consistent = consistent && entry.kind == DiagnosticsResourceKind::Texture &&
                            entry.width == 7 && entry.height == 5 && entry.depth == 1 &&
                            entry.format == descriptor.format && entry.estimatedBytes >= 7u * 5u * 4u;
                    }
                }
                consistent = consistent && matches >= 1 && matches <= 2;
                ++samples;
                samples.notify_one();
                std::this_thread::yield();
            }
        });
        samples.wait(0);
        for (uint32_t index = 0; index < 128; ++index)
        {
            auto next = device->createTexture(descriptor);
            if (index % 32 == 0)
            {
                samples.wait(samples.load());
            }
            live.reset();
            live = next;
        }
        observer.request_stop();
        observer.join();
        live.reset();
        EXPECT_TRUE(consistent);
        EXPECT_FALSE(snapshotContainsLabel(device->getDiagnosticsResourceSnapshot(), descriptor.label.c_str()));
    }

    TEST_F(RhiSmokeTest, Sample09StyleVertexBufferExposesDirectRangesInHeadlessMode)
    {
        struct VertexLike
        {
            float pos[4];
            float color[4];
        };

        auto buffer = device->createBuffer({
            .label = "SmokeSample09StyleVertexBuffer",
            .usage = GVM::RHI::BufferUsage::Vertex | GVM::RHI::BufferUsage::MapRead | GVM::RHI::BufferUsage::MapWrite,
            .size = sizeof(VertexLike) * 3u,
        });
        ASSERT_FALSE(buffer.isNull());

        buffer->map();
        auto *writePtr = static_cast<VertexLike *>(buffer->getMappedRange(0u, sizeof(VertexLike) * 3u));
        ASSERT_NE(writePtr, nullptr);
        if (writePtr != nullptr)
        {
            std::memset(writePtr, 0, sizeof(VertexLike) * 3u);
            writePtr[0].pos[0] = 0.25f;
            writePtr[0].color[1] = 1.0f;
        }

        const auto *readPtr = static_cast<const VertexLike *>(buffer->getConstMappedRange(0u, sizeof(VertexLike) * 3u));
        ASSERT_NE(readPtr, nullptr);
        if (readPtr != nullptr)
        {
            EXPECT_FLOAT_EQ(readPtr[0].pos[0], 0.25f);
            EXPECT_FLOAT_EQ(readPtr[0].color[1], 1.0f);
        }
        buffer->unmap();

        buffer.reset();
    }

    TEST_F(RhiSmokeTest, MappableBufferExposesNonNullWriteAndReadRanges)
    {
        auto buffer = device->createBuffer({
            .label = "SmokeMappedPointerBuffer",
            .usage = GVM::RHI::BufferUsage::MapRead | GVM::RHI::BufferUsage::MapWrite,
            .size = sizeof(uint32_t) * 4,
        });
        ASSERT_FALSE(buffer.isNull());

        buffer->map();
        auto *writePtr = static_cast<uint32_t *>(buffer->getMappedRange(0u, sizeof(uint32_t) * 4));
        ASSERT_NE(writePtr, nullptr);
        if (writePtr != nullptr)
        {
            writePtr[0] = 11u;
            writePtr[1] = 22u;
            writePtr[2] = 33u;
            writePtr[3] = 44u;
        }
        buffer->unmap();

        buffer->map();
        const auto *readPtr = static_cast<const uint32_t *>(buffer->getConstMappedRange(0u, sizeof(uint32_t) * 4));
        ASSERT_NE(readPtr, nullptr);
        if (readPtr != nullptr)
        {
            EXPECT_EQ(readPtr[0], 11u);
            EXPECT_EQ(readPtr[1], 22u);
            EXPECT_EQ(readPtr[2], 33u);
            EXPECT_EQ(readPtr[3], 44u);
        }
        buffer->unmap();

        buffer.reset();
    }

    TEST_F(RhiSmokeTest, UniformUploadBufferExposesNonNullWriteRange)
    {
        auto buffer = device->createBuffer({
            .label = "SmokeUniformUploadBuffer",
            .usage = GVM::RHI::BufferUsage::Uniform | GVM::RHI::BufferUsage::MapWrite,
            .size = sizeof(uint32_t) * 4,
        });
        ASSERT_FALSE(buffer.isNull());

        buffer->map();
        auto *writePtr = static_cast<uint32_t *>(buffer->getMappedRange(0u, sizeof(uint32_t) * 4));
        ASSERT_NE(writePtr, nullptr);
        if (writePtr != nullptr)
        {
            writePtr[0] = 101u;
            writePtr[1] = 202u;
            writePtr[2] = 303u;
            writePtr[3] = 404u;
        }
        buffer->unmap();

        buffer.reset();
    }

    TEST_F(RhiSmokeTest, Sample10StyleCompletionBufferSupportsCpuPollingAndResetThroughMappedRanges)
    {
        auto buffer = device->createBuffer({
            .label = "SmokeSample10CompletionBuffer",
            .usage = GVM::RHI::BufferUsage::Storage | GVM::RHI::BufferUsage::CopyDst | GVM::RHI::BufferUsage::MapRead,
            .size = sizeof(uint32_t),
        });
        ASSERT_FALSE(buffer.isNull());

        buffer->map();
        auto *writePtr = static_cast<volatile uint32_t *>(buffer->getMappedRange(0u, sizeof(uint32_t)));
        const auto *readPtr = static_cast<const volatile uint32_t *>(buffer->getConstMappedRange(0u, sizeof(uint32_t)));
        ASSERT_NE(writePtr, nullptr);
        ASSERT_NE(readPtr, nullptr);

        if (writePtr != nullptr)
        {
            *writePtr = 0u;
        }
        if (readPtr != nullptr)
        {
            EXPECT_EQ(*readPtr, 0u);
        }

        buffer->unmap();
        buffer.reset();
    }

    TEST_F(RhiSmokeTest, ReportsRequiredMappedPointersAcrossCommonBufferUsageCombinations)
    {
        const std::array<BufferMapCase, 13> cases = {{
            {"map_read_only", GVM::RHI::BufferUsage::MapRead, false, true},
            {"map_write_only", GVM::RHI::BufferUsage::MapWrite, true, false},
            {"map_read_write", GVM::RHI::BufferUsage::MapRead | GVM::RHI::BufferUsage::MapWrite, true, true},
            {"copy_src_map_write", GVM::RHI::BufferUsage::CopySrc | GVM::RHI::BufferUsage::MapWrite, true, false},
            {"copy_dst_map_read", GVM::RHI::BufferUsage::CopyDst | GVM::RHI::BufferUsage::MapRead, false, true},
            {"copy_src_copy_dst_map_write", GVM::RHI::BufferUsage::CopySrc | GVM::RHI::BufferUsage::CopyDst | GVM::RHI::BufferUsage::MapWrite, true, false},
            {"copy_src_copy_dst_map_read_write",
                GVM::RHI::BufferUsage::CopySrc | GVM::RHI::BufferUsage::CopyDst | GVM::RHI::BufferUsage::MapRead |
                    GVM::RHI::BufferUsage::MapWrite,
                true,
                true},
            {"uniform_map_write", GVM::RHI::BufferUsage::Uniform | GVM::RHI::BufferUsage::MapWrite, true, false},
            {"storage_map_read", GVM::RHI::BufferUsage::Storage | GVM::RHI::BufferUsage::MapRead, false, true},
            {"storage_map_write", GVM::RHI::BufferUsage::Storage | GVM::RHI::BufferUsage::MapWrite, true, false},
            {"storage_copy_dst_map_read", GVM::RHI::BufferUsage::Storage | GVM::RHI::BufferUsage::CopyDst | GVM::RHI::BufferUsage::MapRead, false, true},
            {"storage_copy_src_map_write", GVM::RHI::BufferUsage::Storage | GVM::RHI::BufferUsage::CopySrc | GVM::RHI::BufferUsage::MapWrite, true, false},
            {"storage_copy_src_copy_dst_map_read_write",
                GVM::RHI::BufferUsage::Storage | GVM::RHI::BufferUsage::CopySrc | GVM::RHI::BufferUsage::CopyDst |
                    GVM::RHI::BufferUsage::MapRead | GVM::RHI::BufferUsage::MapWrite,
                true,
                true},
        }};

        for (const auto &testCase : cases)
        {
            SCOPED_TRACE(testCase.name);

            auto buffer = device->createBuffer({
                .label = testCase.name,
                .usage = testCase.usage,
                .size = sizeof(uint32_t) * 4,
            });
            ASSERT_FALSE(buffer.isNull());

            buffer->map();

            if (testCase.requiresWritePointer)
            {
                auto *writePtr = static_cast<uint32_t *>(buffer->getMappedRange(0u, sizeof(uint32_t) * 4));
                EXPECT_NE(writePtr, nullptr);
                if (writePtr != nullptr)
                {
                    writePtr[0] = 1u;
                    writePtr[1] = 2u;
                    writePtr[2] = 3u;
                    writePtr[3] = 4u;
                }
            }

            if (testCase.requiresReadPointer)
            {
                const auto *readPtr = static_cast<const uint32_t *>(buffer->getConstMappedRange(0u, sizeof(uint32_t) * 4));
                EXPECT_NE(readPtr, nullptr);
            }

            buffer->unmap();
            buffer.reset();
        }
    }

    TEST_F(RhiSmokeTest, CreatesTextureAndSamplerObjects)
    {
        auto texture = device->createTexture({
            .label = "SmokeTexture",
            .usage = GVM::RHI::TextureUsage::TextureBinding | GVM::RHI::TextureUsage::CopyDst,
            .dimension = GVM::RHI::TextureDimension::e2D,
            .size = {4, 4, 1},
            .format = GVM::RHI::TextureFormat::RGBA8Unorm,
            .mipLevelCount = 1,
            .arrayLayerCount = 1,
        });
        ASSERT_FALSE(texture.isNull());
        EXPECT_EQ(texture->getWidth(), 4u);
        EXPECT_EQ(texture->getHeight(), 4u);

        auto sampler = device->createSampler({
            .label = "SmokeSampler",
            .addressModeU = GVM::RHI::AddressMode::ClampToEdge,
            .addressModeV = GVM::RHI::AddressMode::ClampToEdge,
            .addressModeW = GVM::RHI::AddressMode::ClampToEdge,
            .magFilter = GVM::RHI::FilterMode::Nearest,
            .minFilter = GVM::RHI::FilterMode::Nearest,
            .mipmapFilter = GVM::RHI::MipmapFilterMode::Nearest,
            .lodMinClamp = 0.0f,
            .lodMaxClamp = 1.0f,
            .compare = GVM::RHI::CompareFunction::Always,
            .maxAnisotropy = 1,
        });
        ASSERT_FALSE(sampler.isNull());

        sampler.reset();
        texture.reset();
    }

    TEST_F(RhiSmokeTest, ResolvesTimestampQueriesForBlitPass)
    {
        const auto support = device->getTimestampQuerySupport();
        if (support.supported == GVM::RHI::False || support.passTimestampWritesSupported == GVM::RHI::False)
        {
            GTEST_SKIP() << "Timestamp pass writes are unsupported on backend="
                         << backendName(instance != nullptr ? instance->getBackend() : GVM::RHI::GraphicsBackend::Undefined);
        }

        constexpr uint64_t kFillSize = 4u * 1024u * 1024u;
        auto targetBuffer = device->createBuffer({
            .label = "SmokeTimestampBlitTarget",
            .usage = GVM::RHI::BufferUsage::CopyDst,
            .size = kFillSize,
        });
        ASSERT_FALSE(targetBuffer.isNull());

        GVM::RHI::GpuTimestampFrameProfiler profiler;
        profiler.init(device, 1u, "SmokeTimestampProfiler");
        const auto scope = profiler.writePass("SmokeBlitFill");

        GVM::RHI::BlitPassDescriptor blitDescriptor = {};
        blitDescriptor.label = "SmokeTimestampBlitPass";
        blitDescriptor.timestampWrites = scope.timestampWrites;

        auto queue = device->getMainQueue();
        auto commandEncoder = queue->createCommandEncoder();
        ASSERT_TRUE(static_cast<bool>(commandEncoder));

        auto blitPass = commandEncoder->beginBlitPass(blitDescriptor);
        ASSERT_TRUE(static_cast<bool>(blitPass));
        blitPass->fillBuffer(GVM::RHI::BufferRange(targetBuffer, 0u, kFillSize), 0x78u);
        blitPass->end();

        profiler.resolve(commandEncoder);
        commandEncoder->end();

        eastl::vector<GVM::RHI::CommandEncoder> encoders(1);
        encoders[0] = commandEncoder;
        queue->submit(encoders);

        eastl::vector<GVM::RHI::TimestampRawResult> rawResults;
        profiler.readbackBlocking(queue, rawResults);
        ASSERT_EQ(rawResults.size(), 2u);

        const auto ranges = profiler.buildRangeResults(rawResults);
        ASSERT_EQ(ranges.size(), 1u);
        EXPECT_EQ(ranges[0].beginIndex, 0u);
        EXPECT_EQ(ranges[0].endIndex, 1u);
        EXPECT_GT(ranges[0].durationNs, 0.0);

        targetBuffer.reset();
    }

    TEST_F(RhiSmokeTest, ResolvesTimestampQueriesThroughQueueProxyBlitPass)
    {
        const auto support = device->getTimestampQuerySupport();
        if (support.supported == GVM::RHI::False || support.passTimestampWritesSupported == GVM::RHI::False)
        {
            GTEST_SKIP() << "Timestamp pass writes are unsupported on backend="
                         << backendName(instance != nullptr ? instance->getBackend() : GVM::RHI::GraphicsBackend::Undefined);
        }

        constexpr uint64_t kFillSize = 4u * 1024u * 1024u;
        auto targetBuffer = device->createBuffer({
            .label = "SmokeQueueProxyTimestampBlitTarget",
            .usage = GVM::RHI::BufferUsage::CopyDst,
            .size = kFillSize,
        });
        ASSERT_FALSE(targetBuffer.isNull());

        GVM::Core::DeviceProxy deviceProxy(device);
        auto profiler = deviceProxy->createTimestampFrameProfiler(1u, "SmokeQueueProxyTimestampProfiler");
        const auto scope = profiler.writePass("SmokeQueueProxyBlitFill");

        auto queueProxy = deviceProxy->graphicsQueue(0);
        ASSERT_TRUE(static_cast<bool>(queueProxy));
        queueProxy->blitPass(
                      "SmokeQueueProxyTimestampBlitPass",
                      scope,
                      GVM::Core::fillBuffer(GVM::RHI::BufferRange(targetBuffer, 0u, kFillSize), 0x01u))
            ->resolveTimestampProfiler(profiler)
            ->submit();

        eastl::vector<GVM::RHI::TimestampRawResult> rawResults;
        profiler.readbackBlocking(device->getMainQueue(), rawResults);
        ASSERT_EQ(rawResults.size(), 2u);

        const auto ranges = profiler.buildRangeResults(rawResults);
        ASSERT_EQ(ranges.size(), 1u);
        EXPECT_EQ(ranges[0].beginIndex, 0u);
        EXPECT_EQ(ranges[0].endIndex, 1u);
        EXPECT_GT(ranges[0].durationNs, 0.0);

        targetBuffer.reset();
    }

    // Exercises WVM-sized layouts above the ordinary per-stage descriptor limits.
    TEST_F(RhiSmokeTest, VulkanAcceptsLargeUpdateAfterBindLayouts)
    {
        if (instance->getBackend() != GVM::RHI::GraphicsBackend::Vulkan)
            GTEST_SKIP() << "Vulkan descriptor indexing regression.";

        using namespace GVM::RHI;
        BindGroupLayoutDescriptor storage = {.label = "StorageArrayLayout"};
        storage.entries.push_back({.binding = 0u, .maxCount = 52u,
            .visibility = ShaderStage::Vertex | ShaderStage::Fragment | ShaderStage::Compute,
            .buffer = {.type = BufferBindingType::Storage, .access = StorageBufferAccess::ReadOnly}});
        BindGroupLayoutDescriptor images = {.label = "SampledArrayLayout"};
        for (uint32_t binding = 0u; binding < 5u; ++binding)
        {
            images.entries.push_back({.binding = binding, .maxCount = 257u,
                .visibility = ShaderStage::Vertex | ShaderStage::Fragment | ShaderStage::Compute,
                .texture = {.sampleType = TextureSampleType::Float, .viewDimension = TextureViewDimension::e2D}});
        }
        auto storageLayout = device->createBindGroupLayout(storage);
        auto imageLayout = device->createBindGroupLayout(images);
        auto pipeline = device->createPipelineLayout({.label = "LargeDescriptorPipeline",
            .bindGroupLayouts = {storageLayout, imageLayout}});
        ASSERT_TRUE(static_cast<bool>(pipeline));
    }

    TEST_F(RhiSmokeTest, CreatesShaderModuleAndComputePipeline)
    {
        if (!inlineMetalShaderSupported())
        {
            GTEST_SKIP() << "This smoke case currently validates inline MSL shader-module creation and is skipped on backend="
                         << backendName(instance != nullptr ? instance->getBackend() : GVM::RHI::GraphicsBackend::Undefined);
        }

        auto shaderModule = device->createShaderModule({
            .label = "SmokeComputeShader",
            .code = kComputeShaderCode,
        });
        ASSERT_TRUE(static_cast<bool>(shaderModule));

        auto pipelineLayout = device->createPipelineLayout({
            .label = "SmokePipelineLayout",
            .bindGroupLayouts = {},
        });
        ASSERT_TRUE(static_cast<bool>(pipelineLayout));

        auto computePipeline = device->createComputePipeline({
            .label = "SmokeComputePipeline",
            .layout = pipelineLayout,
            .compute = {
                .module = shaderModule,
                .entryPoint = "test_main",
                .workgroupX = 1,
                .workgroupY = 1,
                .workgroupZ = 1,
            },
        });

        ASSERT_TRUE(static_cast<bool>(computePipeline));
    }

    /// Copies subresource regions across 1D, 2D, and 3D textures via BlitPassEncoder::copyTextureToTexture and validates illegal copies.
    TEST_F(RhiSmokeTest, BlitCopyTextureToTextureCopiesSubresourcesAcrossDimensions)
    {
        using namespace GVM::RHI;
        auto *queue = device->getMainQueue();

        // 2D sub-region and layer copy
        auto src2d = device->createTexture({
            .label = "CopyTexSrc2D",
            .usage = TextureUsage::CopySrc | TextureUsage::CopyDst,
            .dimension = TextureDimension::e2D,
            .size = {2u, 2u, 1u},
            .format = TextureFormat::RGBA8Unorm,
            .mipLevelCount = 1u,
            .arrayLayerCount = 1u,
        });
        auto dst2d = device->createTexture({
            .label = "CopyTexDst2D",
            .usage = TextureUsage::CopySrc | TextureUsage::CopyDst,
            .dimension = TextureDimension::e2D,
            .size = {2u, 2u, 1u},
            .format = TextureFormat::RGBA8Unorm,
            .mipLevelCount = 1u,
            .arrayLayerCount = 2u,
        });
        const std::array<uint8_t, 16> src2dBytes = {
            11u, 22u, 33u, 255u, 44u, 55u, 66u, 255u,
            77u, 88u, 99u, 255u, 111u, 122u, 133u, 255u,
        };
        const std::array<uint8_t, 16> zero2d = {};
        queue->writeTexture({.texture = src2d}, src2dBytes.data(), src2dBytes.size(), {.bytesPerRow = 8u, .rowsPerImage = 2u}, {2u, 2u, 1u});
        queue->writeTexture({.texture = dst2d, .origin = {0u, 0u, 1u}}, zero2d.data(), zero2d.size(), {.bytesPerRow = 8u, .rowsPerImage = 2u}, {2u, 2u, 1u});

        // 1D copy
        auto src1d = device->createTexture({
            .label = "CopyTexSrc1D",
            .usage = TextureUsage::CopySrc | TextureUsage::CopyDst,
            .dimension = TextureDimension::e1D,
            .size = {4u, 1u, 1u},
            .format = TextureFormat::RGBA8Unorm,
        });
        auto dst1d = device->createTexture({
            .label = "CopyTexDst1D",
            .usage = TextureUsage::CopySrc | TextureUsage::CopyDst,
            .dimension = TextureDimension::e1D,
            .size = {4u, 1u, 1u},
            .format = TextureFormat::RGBA8Unorm,
        });
        const std::array<uint8_t, 16> src1dBytes = {
            1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u,
            9u, 10u, 11u, 12u, 13u, 14u, 15u, 16u,
        };
        queue->writeTexture({.texture = src1d}, src1dBytes.data(), src1dBytes.size(), {.bytesPerRow = 16u, .rowsPerImage = 1u}, {4u, 1u, 1u});

        // 3D copy
        auto src3d = device->createTexture({
            .label = "CopyTexSrc3D",
            .usage = TextureUsage::CopySrc | TextureUsage::CopyDst,
            .dimension = TextureDimension::e3D,
            .size = {2u, 2u, 2u},
            .format = TextureFormat::RGBA8Unorm,
        });
        auto dst3d = device->createTexture({
            .label = "CopyTexDst3D",
            .usage = TextureUsage::CopySrc | TextureUsage::CopyDst,
            .dimension = TextureDimension::e3D,
            .size = {2u, 2u, 2u},
            .format = TextureFormat::RGBA8Unorm,
        });
        std::array<uint8_t, 32> src3dBytes{};
        for (size_t index = 0; index < src3dBytes.size(); ++index)
        {
            src3dBytes[index] = static_cast<uint8_t>(index + 20u);
        }
        queue->writeTexture({.texture = src3d}, src3dBytes.data(), src3dBytes.size(), {.bytesPerRow = 8u, .rowsPerImage = 2u}, {2u, 2u, 2u});

        auto encoder = queue->createCommandEncoder();
        auto blit = encoder->beginBlitPass({.label = "SmokeCopyTextureToTexture"});
        blit->copyTextureToTexture(
            {.texture = src2d, .origin = {1u, 1u, 0u}},
            {.texture = dst2d, .origin = {0u, 0u, 1u}},
            {1u, 1u, 1u});
        blit->copyTextureToTexture({.texture = src1d}, {.texture = dst1d}, {4u, 1u, 1u});
        blit->copyTextureToTexture({.texture = src3d}, {.texture = dst3d}, {2u, 2u, 2u});
        blit->end();
        encoder->end();

        auto read2d = queue->readTextureAsync({.texture = dst2d, .origin = {0u, 0u, 1u}}, {.bytesPerRow = 4u, .rowsPerImage = 1u}, {1u, 1u, 1u});
        auto read1d = queue->readTextureAsync({.texture = dst1d}, {.bytesPerRow = 16u, .rowsPerImage = 1u}, {4u, 1u, 1u});
        auto read3d = queue->readTextureAsync({.texture = dst3d}, {.bytesPerRow = 8u, .rowsPerImage = 2u}, {2u, 2u, 2u});
        ASSERT_TRUE(queue->submit({encoder}, {}).wait(5'000'000'000ull));
        read2d->wait();
        read1d->wait();
        read3d->wait();

        const auto &out2d = read2d->getData();
        ASSERT_GE(out2d.size(), 4u);
        EXPECT_EQ(out2d[0], 111u);
        EXPECT_EQ(out2d[1], 122u);
        EXPECT_EQ(out2d[2], 133u);
        EXPECT_EQ(out2d[3], 255u);

        const auto &out1d = read1d->getData();
        ASSERT_GE(out1d.size(), src1dBytes.size());
        EXPECT_EQ(std::memcmp(out1d.data(), src1dBytes.data(), src1dBytes.size()), 0);

        const auto &out3d = read3d->getData();
        ASSERT_GE(out3d.size(), src3dBytes.size());
        EXPECT_EQ(std::memcmp(out3d.data(), src3dBytes.data(), src3dBytes.size()), 0);

        // Intra-texture 3D disjoint Z-slice copy (z = 0 -> z = 1 within the same mip level)
        const std::array<uint8_t, 16> zeroSlice = {};
        queue->writeTexture({.texture = dst3d, .origin = {0u, 0u, 1u}}, zeroSlice.data(), zeroSlice.size(),
            {.bytesPerRow = 8u, .rowsPerImage = 2u}, {2u, 2u, 1u});
        auto sliceEncoder = queue->createCommandEncoder();
        auto sliceBlit = sliceEncoder->beginBlitPass({.label = "SmokeIntra3DSliceCopy"});
        sliceBlit->copyTextureToTexture(
            {.texture = dst3d, .origin = {0u, 0u, 0u}},
            {.texture = dst3d, .origin = {0u, 0u, 1u}},
            {2u, 2u, 1u});
        sliceBlit->end();
        sliceEncoder->end();
        auto readSlice1 = queue->readTextureAsync(
            {.texture = dst3d, .origin = {0u, 0u, 1u}},
            {.bytesPerRow = 8u, .rowsPerImage = 2u},
            {2u, 2u, 1u});
        ASSERT_TRUE(queue->submit({sliceEncoder}, {}).wait(5'000'000'000ull));
        readSlice1->wait();
        ASSERT_GE(readSlice1->getData().size(), 16u);
        EXPECT_EQ(std::memcmp(readSlice1->getData().data(), src3dBytes.data(), 16u), 0);

        src2d.reset();
        dst2d.reset();
        src1d.reset();
        dst1d.reset();
        src3d.reset();
        dst3d.reset();
    }

    TEST_F(RhiSmokeTest, ConcurrentSamplerCreationQueueTransfersAndEncoderRecordingAreThreadSafe)
    {
        using namespace GVM::RHI;
        constexpr uint32_t kThreadCount = 4u;
        constexpr uint32_t kSlotsPerThread = 8u;
        constexpr uint32_t kTotalSlots = kThreadCount * kSlotsPerThread;
        constexpr uint64_t kSlotBytes = sizeof(uint32_t) * 4u;

        auto sharedBuffer = device->createBuffer({
            .label = "ConcurrentQueueTransferBuffer",
            .usage = BufferUsage::CopyDst | BufferUsage::CopySrc,
            .size = kTotalSlots * kSlotBytes,
        });
        ASSERT_FALSE(sharedBuffer.isNull());

        auto *queue = device->getMainQueue();
        eastl::vector<CommandEncoder> recordedEncoders(kThreadCount);
        eastl::vector<Readback> readbacks(kTotalSlots);
        eastl::vector<std::thread> threads;
        threads.reserve(kThreadCount);

        for (uint32_t tid = 0u; tid < kThreadCount; ++tid)
        {
            threads.emplace_back([&, tid]()
            {
                for (uint32_t iter = 0u; iter < kSlotsPerThread; ++iter)
                {
                    auto sampler = device->createSampler({.label = "ConcurrentSampler"});
                    EXPECT_FALSE(sampler.isNull());
                    const uint32_t slot = tid * kSlotsPerThread + iter;
                    const std::array<uint32_t, 4> payload = {slot + 1u, slot + 101u, slot + 201u, slot + 301u};
                    queue->writeBuffer({sharedBuffer, slot * kSlotBytes, kSlotBytes}, payload.data(), kSlotBytes);
                    readbacks[slot] = queue->readBufferAsync({sharedBuffer, slot * kSlotBytes, kSlotBytes});
                    sampler.reset();
                }
                auto encoder = queue->createCommandEncoder();
                encoder->end();
                recordedEncoders[tid] = eastl::move(encoder);
            });
        }
        for (auto &t : threads)
        {
            t.join();
        }

        ASSERT_TRUE(queue->submit(recordedEncoders, {}).wait(10'000'000'000ull));
        for (uint32_t slot = 0u; slot < kTotalSlots; ++slot)
        {
            ASSERT_NE(readbacks[slot].get(), nullptr);
            readbacks[slot]->wait();
            std::array<uint32_t, 4> observed = {};
            ASSERT_EQ(readbacks[slot]->getData().size(), kSlotBytes);
            std::memcpy(observed.data(), readbacks[slot]->getData().data(), kSlotBytes);
            EXPECT_EQ(observed[0], slot + 1u);
            EXPECT_EQ(observed[1], slot + 101u);
            EXPECT_EQ(observed[2], slot + 201u);
            EXPECT_EQ(observed[3], slot + 301u);
        }

        sharedBuffer.reset();
    }

    TEST_F(RhiSmokeTest, HighInFlightConcurrentMultiQueueSubmissionsDoNotDeadlock)
    {
        using namespace GVM::RHI;
        constexpr uint32_t kIterations = 80u;

        auto srcA = device->createBuffer({
            .label = "HighInFlightSrcA",
            .usage = BufferUsage::CopyDst | BufferUsage::CopySrc,
            .size = 64u,
        });
        auto dstA = device->createBuffer({
            .label = "HighInFlightDstA",
            .usage = BufferUsage::CopyDst | BufferUsage::CopySrc,
            .size = 64u,
        });
        auto srcB = device->createBuffer({
            .label = "HighInFlightSrcB",
            .usage = BufferUsage::CopyDst | BufferUsage::CopySrc,
            .size = 64u,
        });
        auto dstB = device->createBuffer({
            .label = "HighInFlightDstB",
            .usage = BufferUsage::CopyDst | BufferUsage::CopySrc,
            .size = 64u,
        });

        auto *graphicsQueue = device->getMainQueue();
        auto *computeQueue = device->getQueue({.prefer = QueuePreference::Compute});
        auto *transferQueue = device->getQueue({.prefer = QueuePreference::Transfer});

        Submission lastA;
        Submission lastB;
        std::thread workerA([&]()
        {
            Submission prev;
            for (uint32_t i = 0u; i < kIterations; ++i)
            {
                auto enc = graphicsQueue->createCommandEncoder();
                auto blit = enc->beginBlitPass({.label = "HighInFlightBlitA"});
                blit->copyBufferToBuffer({srcA, 0u, 64u}, {dstA, 0u, 64u});
                blit->end();
                enc->end();
                eastl::vector<Submission> waits;
                if (prev.isValid())
                {
                    waits.push_back(prev);
                }
                prev = graphicsQueue->submit({enc}, waits);
            }
            lastA = prev;
        });

        std::thread workerB([&]()
        {
            Submission prev;
            for (uint32_t i = 0u; i < kIterations; ++i)
            {
                auto *q = (i % 2u == 0u) ? computeQueue : transferQueue;
                auto enc = q->createCommandEncoder();
                auto blit = enc->beginBlitPass({.label = "HighInFlightBlitB"});
                blit->copyBufferToBuffer({srcB, 0u, 64u}, {dstB, 0u, 64u});
                blit->end();
                enc->end();
                eastl::vector<Submission> waits;
                if (prev.isValid())
                {
                    waits.push_back(prev);
                }
                prev = q->submit({enc}, waits);
            }
            lastB = prev;
        });

        workerA.join();
        workerB.join();

        ASSERT_TRUE(lastA.wait(10'000'000'000ull));
        ASSERT_TRUE(lastB.wait(10'000'000'000ull));

        srcA.reset();
        dstA.reset();
        srcB.reset();
        dstB.reset();
    }

    /// Exercises repeated waitAny calls paired with an idle HostTimeline and verifies Vulkan distant-target wakeup on close.
    TEST_F(RhiSmokeTest, HostTimelineWaitAnyListenerCleanupAndDistantCloseWakeup)
    {
        using namespace GVM::RHI;
        auto *queue = device->getMainQueue();
        auto hostTimeline = device->createHostTimeline();
        ASSERT_TRUE(hostTimeline.isValid());

        auto src = device->createBuffer({
            .label = "WaitAnyCleanupSrc",
            .usage = BufferUsage::CopySrc | BufferUsage::CopyDst,
            .size = 64u,
        });
        auto dst = device->createBuffer({
            .label = "WaitAnyCleanupDst",
            .usage = BufferUsage::CopySrc | BufferUsage::CopyDst,
            .size = 64u,
        });

        for (uint32_t iter = 0u; iter < 64u; ++iter)
        {
            auto enc = queue->createCommandEncoder();
            auto blit = enc->beginBlitPass({.label = "WaitAnyCleanupBlit"});
            blit->copyBufferToBuffer({src, 0u, 64u}, {dst, 0u, 64u});
            blit->end();
            enc->end();
            auto sub = queue->submit({enc}, {});
            const Submission subs[1] = {sub};
            EXPECT_TRUE(waitAny(
                eastl::span<const Submission>(subs, 1u),
                &hostTimeline,
                hostTimeline.currentValue() + 1000u,
                5'000'000'000ull));
            ASSERT_TRUE(sub.wait(5'000'000'000ull));
        }

        const uint64_t signaled = hostTimeline.signal();
        EXPECT_EQ(signaled, 1u);
        EXPECT_TRUE(waitAny(eastl::span<const Submission>(), &hostTimeline, 1u, 1'000'000'000ull));

        src.reset();
        dst.reset();

        if (instance->getBackend() == GraphicsBackend::Vulkan)
        {
            Instance tempInstance = GVM::Tests::createTestInstance();
            ASSERT_NE(tempInstance, nullptr);
            auto *tempDevice = tempInstance->createDevice();
            ASSERT_NE(tempDevice, nullptr);
            auto distantTimeline = tempDevice->createHostTimeline();
            ASSERT_TRUE(distantTimeline.isValid());

            std::atomic<bool> waiterEntered{false};
            std::atomic<bool> wokeUp{false};
            std::thread waiter([&]()
            {
                waiterEntered.store(true, std::memory_order_release);
                wokeUp.store(
                    waitAny(eastl::span<const Submission>(), &distantTimeline, 0x9000'0000ull, 5'000'000'000ull),
                    std::memory_order_release);
            });

            while (!waiterEntered.load(std::memory_order_acquire))
            {
                std::this_thread::yield();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
            destroyInstance(tempInstance);
            waiter.join();
            EXPECT_TRUE(wokeUp.load(std::memory_order_acquire));
        }
    }

    /// Exercises Depth32Float layout transitions and native completion callbacks after dropping Submission.
    TEST_F(RhiSmokeTest, DepthTransitionsAndDroppedSubmissionCallbackSucceed)
    {
        using namespace GVM::RHI;
        auto *queue = device->getMainQueue();
        const TextureFormat dsFormat = TextureFormat::Depth32Float;

        auto dsTexture = device->createTexture({
            .label = "SmokeCombinedDepthStencil",
            .usage = TextureUsage::RenderAttachment | TextureUsage::TextureBinding | TextureUsage::CopySrc,
            .dimension = TextureDimension::e2D,
            .size = {8u, 8u, 1u},
            .format = dsFormat,
            .mipLevelCount = 1u,
            .arrayLayerCount = 1u,
        });
        ASSERT_FALSE(dsTexture.isNull());
        auto dsView = dsTexture->createView();

        auto clearEnc = queue->createCommandEncoder();
        RenderPassDescriptor rpDesc = {};
        rpDesc.label = "CombinedDSClear1";
        rpDesc.depthStencilAttachment.view = dsView;
        rpDesc.depthStencilAttachment.depthLoadOp = LoadOp::Clear;
        rpDesc.depthStencilAttachment.depthStoreOp = StoreOp::Store;
        rpDesc.depthStencilAttachment.depthClearValue = 0.5f;
        auto rp1 = clearEnc->beginRenderPass(rpDesc);
        rp1->end();

        RenderPassDescriptor rpDesc2 = rpDesc;
        rpDesc2.label = "CombinedDSLoad2";
        rpDesc2.depthStencilAttachment.depthLoadOp = LoadOp::Load;
        auto rp2 = clearEnc->beginRenderPass(rpDesc2);
        rp2->end();
        clearEnc->end();

        std::mutex cbMutex;
        std::condition_variable cbCv;
        bool callbackFired = false;
        bool registeredNative = false;
        {
            auto sub = queue->submit({clearEnc}, {});
            const auto &state = Private::submissionStateOf(sub);
            ASSERT_NE(state, nullptr);
            if (state->hasNativeCompletionCallback())
            {
                registeredNative = state->tryAddNativeCompletionCallback([&]()
                {
                    {
                        std::lock_guard lock(cbMutex);
                        callbackFired = true;
                    }
                    cbCv.notify_all();
                });
                // Drop the caller's Submission handle before waiting for the native callback.
                sub = Submission{};
            }
            else
            {
                ASSERT_TRUE(sub.wait(5'000'000'000ull));
            }
        }
        if (registeredNative)
        {
            std::unique_lock lock(cbMutex);
            EXPECT_TRUE(cbCv.wait_for(lock, std::chrono::seconds(5), [&]() { return callbackFired; }));
        }
        queue->submit({});
        dsTexture.reset();
    }

    /// Submits rapid back-to-back command buffers with retained resources and immediately destroys the device.
    TEST_F(RhiSmokeTest, RapidSubmitsFollowedImmediatelyByDeviceDestroyDrainCleanly)
    {
        using namespace GVM::RHI;
        auto *queue = device->getMainQueue();
        for (uint32_t i = 0u; i < 24u; ++i)
        {
            auto src = device->createBuffer({
                .label = "RapidSrc",
                .usage = BufferUsage::CopySrc | BufferUsage::CopyDst,
                .size = 1024u,
            });
            auto dst = device->createBuffer({
                .label = "RapidDst",
                .usage = BufferUsage::CopySrc | BufferUsage::CopyDst,
                .size = 1024u,
            });
            const uint32_t seed = i + 1u;
            queue->writeBuffer({src, 0u, sizeof(seed)}, &seed, sizeof(seed));
            auto enc = queue->createCommandEncoder();
            auto blit = enc->beginBlitPass({.label = "RapidCopy"});
            blit->copyBufferToBuffer({src, 0u, 1024u}, {dst, 0u, 1024u});
            blit->end();
            enc->end();
            queue->submit({enc});
        }
        destroyInstance(instance);
        instance = nullptr;
        device = nullptr;
    }

    /// Verifies hot internal fullscreen-texture and multi-region-copy pipelines stay resident across 100 frames with zero recompilation.
    TEST_F(RhiSmokeTest, HotInternalPipelinesRemainCachedAcross100Frames)
    {
        using namespace GVM::RHI;
        auto sourceTex = device->createTexture({
            .label = "HotPipelineSourceTex",
            .usage = TextureUsage::TextureBinding | TextureUsage::CopyDst,
            .dimension = TextureDimension::e2D,
            .size = {4u, 4u, 1u},
            .format = TextureFormat::RGBA8Unorm,
            .mipLevelCount = 1u,
            .arrayLayerCount = 1u,
        });
        auto targetTex = device->createTexture({
            .label = "HotPipelineTargetTex",
            .usage = TextureUsage::RenderAttachment | TextureUsage::CopySrc,
            .dimension = TextureDimension::e2D,
            .size = {4u, 4u, 1u},
            .format = TextureFormat::RGBA8Unorm,
            .mipLevelCount = 1u,
            .arrayLayerCount = 1u,
        });
        auto targetView = targetTex->createView();

        auto srcBuf = device->createBuffer({
            .label = "HotPipelineMultiCopySrc",
            .usage = BufferUsage::Storage | BufferUsage::CopySrc | BufferUsage::CopyDst,
            .size = 64u,
        });
        auto dstBuf = device->createBuffer({
            .label = "HotPipelineMultiCopyDst",
            .usage = BufferUsage::Storage | BufferUsage::CopySrc | BufferUsage::CopyDst,
            .size = 64u,
        });
        auto regionBuf = device->createBuffer({
            .label = "HotPipelineMultiCopyRegions",
            .usage = BufferUsage::Storage | BufferUsage::MapRead | BufferUsage::MapWrite,
            .size = sizeof(BufferCopyRegion),
        });

        std::array<uint8_t, 64> srcBytes = {};
        for (size_t i = 0u; i < srcBytes.size(); ++i)
        {
            srcBytes[i] = static_cast<uint8_t>(0x20u + i);
        }
        const BufferCopyRegion region = {.srcOffset = 4u, .dstOffset = 8u, .size = 16u};
        regionBuf->map();
        auto *regionMapped = static_cast<BufferCopyRegion *>(regionBuf->getMappedRange(0u, sizeof(region)));
        ASSERT_NE(regionMapped, nullptr);
        *regionMapped = region;
        regionBuf->unmap();
        const std::array<uint8_t, 64> texPixels = {};

        auto *queue = device->getMainQueue();
        queue->writeBuffer(BufferRange(srcBuf, 0u, srcBytes.size()), srcBytes.data(), srcBytes.size());
        queue->writeTexture(
            ImageCopyTexture{.texture = sourceTex, .mipLevel = 0u, .origin = {0u, 0u, 0u}, .aspect = TextureAspect::All},
            texPixels.data(), texPixels.size(),
            TextureDataLayout{.offset = 0u, .bytesPerRow = 16u, .rowsPerImage = 4u},
            Extent3D{4u, 4u, 1u});

        auto encodeFrame = [&]()
        {
            auto enc = queue->createCommandEncoder();
            RenderPassDescriptor rpDesc = {};
            rpDesc.label = "HotFullscreenFrame";
            rpDesc.colorAttachments.push_back({
                .view = targetView,
                .loadOp = LoadOp::Clear,
                .storeOp = StoreOp::Store,
                .clearValue = {0.0, 0.0, 0.0, 1.0},
            });
            auto rp = enc->beginRenderPass(rpDesc);
            rp->drawFullscreenTexture(sourceTex, RenderToSwapchainDescriptor{});
            rp->end();

            auto cp = enc->beginComputePass({.label = "HotMultiCopyFrame"});
            cp->copyBufferToBufferMultipleRegion(srcBuf, dstBuf, regionBuf, 1u);
            cp->end();

            enc->end();
            return queue->submit({enc}, {});
        };

        // Warmup frame builds and retains internal pipelines in DeviceObjectCache.
        const Submission warmupSub = encodeFrame();
        ASSERT_TRUE(warmupSub.wait(10'000'000'000ull));
        const uint64_t creationCountAfterWarmup = getCachedObjectCreationCountForTest(device);
        ASSERT_GT(creationCountAfterWarmup, 0u);

        Submission lastSub;
        for (uint32_t frame = 0u; frame < 100u; ++frame)
        {
            lastSub = encodeFrame();
            if ((frame % 16u) == 15u)
            {
                ASSERT_TRUE(lastSub.wait(10'000'000'000ull));
            }
        }
        ASSERT_TRUE(lastSub.wait(10'000'000'000ull));
        EXPECT_EQ(getCachedObjectCreationCountForTest(device), creationCountAfterWarmup);

        const auto readback = queue->readBufferAsync(BufferRange(dstBuf, 8u, 16u));
        queue->submit({});
        readback->wait();
        const auto data = readback->getData();
        ASSERT_EQ(data.size(), 16u);
        for (size_t i = 0u; i < 16u; ++i)
        {
            EXPECT_EQ(data[i], srcBytes[4u + i]);
        }
    }

    TEST_F(RhiSmokeTest, BindlessTextureViewReturnsValidHandle)
    {
        using namespace GVM::RHI;

        TextureDescriptor sampledDesc = {};
        sampledDesc.label = "Stage1SampledTexture";
        sampledDesc.size = {2u, 2u, 1u};
        sampledDesc.format = TextureFormat::RGBA8Unorm;
        sampledDesc.usage = TextureUsage::TextureBinding | TextureUsage::CopyDst;
        auto sampledTex = device->createTexture(sampledDesc);
        ASSERT_FALSE(sampledTex.isNull());
        auto sampledView = sampledTex->createView();
        ASSERT_FALSE(sampledView.isNull());
        EXPECT_NE(sampledView->getBindlessHandle(), 0u);
    }

    TEST_F(RhiSmokeTest, CopyTextureToTextureAndFloat32FullscreenPreservesPrecision)
    {
        using namespace GVM::RHI;
        auto *queue = device->getMainQueue();
        ASSERT_NE(queue, nullptr);

        // Values above float16 max (65504) verify float4 precision in drawFullscreenTexture on Metal and Vulkan,
        // while copying into a TextureBinding|StorageBinding destination exercises Vulkan post-copy read-only layout transition.
        const std::array<float, 4> hdrPixel = {100000.0f, 75000.0f, -80000.0f, 1.0f};
        TextureDescriptor srcDesc = {};
        srcDesc.label = "Stage1HdrCopySrc";
        srcDesc.size = {1u, 1u, 1u};
        srcDesc.format = TextureFormat::RGBA32Float;
        srcDesc.usage = TextureUsage::CopySrc | TextureUsage::CopyDst;
        auto srcTex = device->createTexture(srcDesc);

        TextureDescriptor midDesc = {};
        midDesc.label = "Stage1HdrDualUsageMid";
        midDesc.size = {1u, 1u, 1u};
        midDesc.format = TextureFormat::RGBA32Float;
        midDesc.usage = TextureUsage::TextureBinding | TextureUsage::StorageBinding | TextureUsage::CopyDst | TextureUsage::CopySrc;
        auto midTex = device->createTexture(midDesc);

        TextureDescriptor dstDesc = {};
        dstDesc.label = "Stage1HdrRenderDst";
        dstDesc.size = {1u, 1u, 1u};
        dstDesc.format = TextureFormat::RGBA32Float;
        dstDesc.usage = TextureUsage::RenderAttachment | TextureUsage::CopySrc;
        auto dstTex = device->createTexture(dstDesc);
        auto dstView = dstTex->createView();

        queue->writeTexture(
            {.texture = srcTex, .mipLevel = 0u, .origin = {0u, 0u, 0u}},
            hdrPixel.data(),
            sizeof(hdrPixel),
            {.offset = 0u, .bytesPerRow = sizeof(hdrPixel), .rowsPerImage = 1u},
            {1u, 1u, 1u});

        auto enc = queue->createCommandEncoder();
        {
            auto blit = enc->beginBlitPass({.label = "Stage1CopyTexToTex"});
            blit->copyTextureToTexture(
                {.texture = srcTex, .mipLevel = 0u, .origin = {0u, 0u, 0u}},
                {.texture = midTex, .mipLevel = 0u, .origin = {0u, 0u, 0u}},
                {1u, 1u, 1u});
            blit->end();
        }
        {
            RenderPassDescriptor rpDesc = {};
            rpDesc.label = "Stage1FullscreenFloat32";
            rpDesc.colorAttachments.push_back({
                .view = dstView,
                .loadOp = LoadOp::Clear,
                .storeOp = StoreOp::Store,
                .clearValue = {0.0, 0.0, 0.0, 0.0},
            });
            auto rp = enc->beginRenderPass(rpDesc);
            rp->drawFullscreenTexture(midTex, RenderToSwapchainDescriptor{});
            rp->end();
        }
        enc->end();

        auto readback = queue->readTextureAsync(
            {.texture = dstTex, .mipLevel = 0u, .origin = {0u, 0u, 0u}},
            {.offset = 0u, .bytesPerRow = sizeof(hdrPixel), .rowsPerImage = 1u},
            {1u, 1u, 1u});
        const Submission sub = queue->submit({enc}, {});
        ASSERT_TRUE(sub.wait(10'000'000'000ull));
        readback->wait();
        const auto bytes = readback->getData();
        ASSERT_GE(bytes.size(), sizeof(hdrPixel));
        std::array<float, 4> actual = {};
        std::memcpy(actual.data(), bytes.data(), sizeof(actual));
        EXPECT_NEAR(actual[0], hdrPixel[0], 1.0f);
        EXPECT_NEAR(actual[1], hdrPixel[1], 1.0f);
        EXPECT_NEAR(actual[2], hdrPixel[2], 1.0f);
        EXPECT_NEAR(actual[3], hdrPixel[3], 1e-3f);
    }

    /** Verifies Depth32Float and Depth24Plus textures create cleanly on Metal/Vulkan. */
    TEST_F(RhiSmokeTest, DepthTextureFormatsCreateCleanly)
    {
        using namespace GVM::RHI;
        for (TextureFormat fmt : {TextureFormat::Depth32Float, TextureFormat::Depth24Plus})
        {
            TextureDescriptor desc = {};
            desc.label = "Stage4BDepthOnly";
            desc.size = {4u, 4u, 1u};
            desc.format = fmt;
            desc.usage = TextureUsage::RenderAttachment;
            auto tex = device->createTexture(desc);
            ASSERT_FALSE(tex.isNull());
            EXPECT_EQ(tex->getFormat(), fmt);
        }
    }

    /** Verifies BindGroupLayout with unsorted entries and default Uniform access succeeds identically on Metal and Vulkan. */
    TEST_F(RhiSmokeTest, UnsortedBindGroupLayoutAndDefaultUniformAccessSucceed)
    {
        using namespace GVM::RHI;
        Buffer ubo = device->createBuffer({
            .label = "Stage4BUnsortedUBO",
            .usage = BufferUsage::Uniform | BufferUsage::CopyDst,
            .size = 64u,
        });
        Sampler sampler = device->createSampler({
            .label = "Stage4BUnsortedSampler",
            .addressModeU = AddressMode::ClampToEdge,
            .addressModeV = AddressMode::ClampToEdge,
            .addressModeW = AddressMode::ClampToEdge,
            .magFilter = FilterMode::Linear,
            .minFilter = FilterMode::Linear,
            .mipmapFilter = MipmapFilterMode::Nearest,
            .lodMinClamp = 0.0f,
            .lodMaxClamp = 1.0f,
            .maxAnisotropy = 1u,
        });

        BindGroupLayoutDescriptor layoutDesc = {};
        layoutDesc.label = "Stage4BUnsortedLayout";
        BindGroupLayoutEntry e1 = {};
        e1.binding = 1u;
        e1.visibility = ShaderStage::Compute;
        e1.sampler.type = SamplerBindingType::Filtering;
        BindGroupLayoutEntry e0 = {};
        e0.binding = 0u;
        e0.visibility = ShaderStage::Compute;
        e0.buffer.type = BufferBindingType::Uniform;
        e0.buffer.access = StorageBufferAccess::Undefined;
        layoutDesc.entries = {e1, e0};

        auto layout = device->createBindGroupLayout(layoutDesc);
        ASSERT_NE(layout, nullptr);

        BindGroupDescriptor bgDesc = {};
        bgDesc.label = "Stage4BUnsortedBG";
        bgDesc.layout = layout;
        BindGroupEntry b1 = {};
        b1.binding = 1u;
        b1.sampler = {sampler};
        BindGroupEntry b0 = {};
        b0.binding = 0u;
        b0.buffer = {BufferRange(ubo, 0u, 64u)};
        bgDesc.entries = {b1, b0};

        auto bg = device->createBindGroup(bgDesc);
        ASSERT_NE(bg, nullptr);
    }

    /** Verifies readTexture with non-zero layout.offset preserves canary bytes outside [offset, requiredBytes). */
    TEST_F(RhiSmokeTest, ReadTextureNonZeroOffsetPreservesCanaryBytes)
    {
        using namespace GVM::RHI;
        auto *queue = device->getMainQueue();
        ASSERT_NE(queue, nullptr);

        TextureDescriptor desc = {};
        desc.label = "Stage4BOffsetReadbackTex";
        desc.size = {1u, 1u, 1u};
        desc.format = TextureFormat::RGBA8Unorm;
        desc.usage = TextureUsage::CopyDst | TextureUsage::CopySrc;
        auto tex = device->createTexture(desc);

        const std::array<uint8_t, 4> pixel = {0x11u, 0x22u, 0x33u, 0x44u};
        queue->writeTexture(
            {.texture = tex, .mipLevel = 0u, .origin = {0u, 0u, 0u}},
            pixel.data(),
            pixel.size(),
            {.offset = 0u, .bytesPerRow = 4u, .rowsPerImage = 1u},
            {1u, 1u, 1u});

        std::array<uint8_t, 32> hostBuf{};
        hostBuf.fill(0xAAu);
        constexpr uint64_t kOffset = 16u;
        queue->readTexture(
            {.texture = tex, .mipLevel = 0u, .origin = {0u, 0u, 0u}},
            hostBuf.data(),
            hostBuf.size(),
            {.offset = kOffset, .bytesPerRow = 4u, .rowsPerImage = 1u},
            {1u, 1u, 1u});
        queue->submit({});

        for (size_t i = 0u; i < kOffset; ++i)
        {
            EXPECT_EQ(hostBuf[i], 0xAAu) << "leading canary byte clobbered at " << i;
        }
        for (size_t i = 0u; i < 4u; ++i)
        {
            EXPECT_EQ(hostBuf[kOffset + i], pixel[i]);
        }
        for (size_t i = kOffset + 4u; i < hostBuf.size(); ++i)
        {
            EXPECT_EQ(hostBuf[i], 0xAAu) << "trailing canary byte clobbered at " << i;
        }

        auto asyncRb = queue->readTextureAsync(
            {.texture = tex, .mipLevel = 0u, .origin = {0u, 0u, 0u}},
            {.offset = kOffset, .bytesPerRow = 4u, .rowsPerImage = 1u},
            {1u, 1u, 1u});
        const Submission sub = queue->submit({}, {});
        ASSERT_TRUE(sub.wait(10'000'000'000ull));
        asyncRb->wait();
        const auto asyncBytes = asyncRb->getData();
        ASSERT_GE(asyncBytes.size(), 4u);
        for (size_t i = 0u; i < 4u; ++i)
        {
            EXPECT_EQ(asyncBytes[i], pixel[i]);
        }
    }

} // namespace
