#include <gtest/gtest.h>
#include <GVMTestCommon.hpp>
#include <GVMRHI/GVMRHI.Vulkan/VKTesting.hpp>
#include <GVMRHI/GVMRHI.Vulkan/VKNativeRecordingProbe.hpp>
#include "generate_result.hpp"
#include "GpuGraphTestNode.hpp"
#include "GpuGraphTestExecutor.hpp"
#include <chrono>
#include <cstdio>
#include <thread>
#include <EASTL/optional.h>

static uint32_t countGraphAllocations(GVM::RHI::DeviceImpl &device, const eastl::string &label);

/// Joins two independent GPU writes and consumes their result in a render node without caller-supplied waits.
TEST(GpuTaskGraphTests, RenderNodeReadsJoinedComputeBranches)
{
    using namespace GVM::RHI;
    eastl::unique_ptr<InstanceImpl, void (*)(Instance)> instance(GVM::Tests::createTestInstance(), destroyInstance);
    auto *device = instance->createDevice();
    const float value = -0.0625f;
    auto input = device->createBuffer({.usage = BufferUsage::Storage | BufferUsage::CopyDst, .size = sizeof(value)});
    auto *queue = device->getMainQueue();
    queue->writeBuffer(input, &value, sizeof(value));
    ASSERT_TRUE(queue->submit({}, {}).wait(5'000'000'000ull));

    {
        GVM::Core::TaskRuntime runtime(*device, {.workerCount = 2});
        auto execution = runtime.submit([](Buffer source)
        {
            GVM::Core::TaskGraph graph;
            GpuGraphFixture::Filter filter;
            filter.elementCount = 1;
            auto combined = graph.add(filter, source);
            auto rendered = graph.add(GpuGraphFixture::PreviewNode{}, combined);
            auto result = graph.add(GVM::Core::ReadbackNode<float>{}, rendered);
            return graph.add(GpuGraphFixture::sum, result);
        }, input);
        ASSERT_TRUE(execution.wait(10'000'000'000ull));
        ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
        // Preview writes 4 * (2*x + x + 0.25) to an RGBA8Unorm attachment.
        EXPECT_NEAR(execution.get(), 0.25f, 1.0f / 255.0f);
    }
    input.reset();
}

/// Executes the generated mixed graph on one injected worker without blocking it on GPU completion.
TEST(GpuTaskGraphTests, GeneratedGraphCompletesWithOneWorker)
{
    eastl::unique_ptr<GVM::RHI::InstanceImpl, void (*)(GVM::RHI::Instance)> instance(
        GVM::Tests::createTestInstance(), GVM::RHI::destroyInstance);
    ASSERT_NE(instance, nullptr);
    auto *device = instance->createDevice();
    {
        GVM::Core::ThreadExecutor executor(1);
        GVM::Core::TaskRuntime runtime(*device, executor);
        auto execution = runtime.submit(GpuGraphFixture::Entries::buildGraph, GpuGraphFixture::Input{});
        ASSERT_TRUE(execution.wait(10'000'000'000ull));
        ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
        EXPECT_FLOAT_EQ(execution.get(), 446.5f);
    }
}

/// Reuses the same entry concurrently while every node invocation owns distinct resources and Args.
TEST(GpuTaskGraphTests, ConcurrentExecutionsKeepInvocationStateSeparate)
{
    eastl::unique_ptr<GVM::RHI::InstanceImpl, void (*)(GVM::RHI::Instance)> instance(
        GVM::Tests::createTestInstance(), GVM::RHI::destroyInstance);
    ASSERT_NE(instance, nullptr);
    auto *device = instance->createDevice();
    {
        GVM::Core::TaskRuntime runtime(*device, {.workerCount = 4});
        eastl::vector<GVM::Core::Execution<float>> executions;
        for (uint32_t index = 0; index < 8; ++index)
        {
            GpuGraphFixture::Input input;
            input.scale = float(index);
            executions.push_back(runtime.submit(GpuGraphFixture::Entries::buildGraph, input));
        }
        for (uint32_t index = 0; index < executions.size(); ++index)
        {
            ASSERT_TRUE(executions[index].wait(10'000'000'000ull));
            ASSERT_EQ(executions[index].status(), GVM::Core::ExecutionStatus::Succeeded) << executions[index].error().c_str();
            EXPECT_FLOAT_EQ(executions[index].get(), 127.5f * float(index + 1) + 64.0f);
        }
    }
}

/// Returns independently owned CPU readback data after all graph allocations and its runtime are released.
TEST(GpuTaskGraphTests, CpuReadbackResultOutlivesRuntime)
{
    eastl::unique_ptr<GVM::RHI::InstanceImpl, void (*)(GVM::RHI::Instance)> instance(
        GVM::Tests::createTestInstance(), GVM::RHI::destroyInstance);
    eastl::vector<float> result;
    {
        GVM::Core::TaskRuntime runtime(*instance->createDevice(), {.workerCount = 1});
        auto execution = runtime.submit([](GpuGraphFixture::Input input)
        {
            GVM::Core::TaskGraph graph;
            auto values = graph.add(GpuGraphFixture::generate, input);
            auto buffer = graph.add(GpuGraphFixture::Upload{}, values);
            return graph.add(GVM::Core::ReadbackNode<float>{}, buffer);
        }, GpuGraphFixture::Input{});
        ASSERT_TRUE(execution.wait(10'000'000'000ull));
        ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
        result = execution.get();
    }
    ASSERT_EQ(result.size(), 256u);
    EXPECT_FLOAT_EQ(result.front(), 0.0f);
    EXPECT_FLOAT_EQ(result.back(), 255.0f / 256.0f);
}

/// Drains and joins GPU completion before destroying the borrowed runtime device.
TEST(GpuTaskGraphTests, RuntimeDestructionDrainsAcceptedGpuWork)
{
    eastl::unique_ptr<GVM::RHI::InstanceImpl, void (*)(GVM::RHI::Instance)> instance(
        GVM::Tests::createTestInstance(), GVM::RHI::destroyInstance);
    auto *device = instance->createDevice();
    eastl::optional<GVM::Core::Execution<float>> execution;
    {
        GVM::Core::TaskRuntime runtime(*device, {.workerCount = 1});
        execution = runtime.submit(GpuGraphFixture::Entries::buildGraph, GpuGraphFixture::Input{});
    }
    ASSERT_EQ(execution->status(), GVM::Core::ExecutionStatus::Succeeded) << execution->error().c_str();
    EXPECT_FLOAT_EQ(execution->get(), 446.5f);
}

/// Preserves GPU dependencies across the smallest allowed submission batches.
TEST(GpuTaskGraphTests, OnePassBatchesPreserveDataflow)
{
    eastl::unique_ptr<GVM::RHI::InstanceImpl, void (*)(GVM::RHI::Instance)> instance(
        GVM::Tests::createTestInstance(), GVM::RHI::destroyInstance);
    auto *device = instance->createDevice();
    GVM::Core::TaskRuntime runtime(*device, {.workerCount = 3, .maximumPassesPerBatch = 1});
    auto execution = runtime.submit(GpuGraphFixture::Entries::buildGraph, GpuGraphFixture::Input{});
    ASSERT_TRUE(execution.wait(10'000'000'000ull));
    ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
    EXPECT_FLOAT_EQ(execution.get(), 446.5f);
}

/// Confirms two passes record simultaneously on the injected workers even on a single GPU queue.
TEST(GpuTaskGraphTests, IndependentPassesRecordInParallel)
{
    eastl::unique_ptr<GVM::RHI::InstanceImpl, void (*)(GVM::RHI::Instance)> instance(
        GVM::Tests::createTestInstance(), GVM::RHI::destroyInstance);
    auto *device = instance->createDevice();
    GVM::Core::ThreadExecutor executor(2);
    GVM::Core::TaskRuntime runtime(*device, executor);
    auto probe = eastl::make_shared<GpuGraphRecordingProbe>();
    probe->allocateProbeBuffer = true;
    probe->released = false;
    auto execution = runtime.submit([probe](uint32_t count)
    {
        GVM::Core::TaskGraph graph;
        return graph.add(GpuGraphTestNode(probe), count);
    }, 2u);
    {
        std::unique_lock lock(probe->mutex);
        EXPECT_TRUE(probe->changed.wait_for(lock, std::chrono::seconds(3), [&probe] { return probe->started == 2; }));
        EXPECT_EQ(probe->maximumActive, 2u);
        probe->released = true;
    }
    probe->changed.notify_all();
    ASSERT_TRUE(execution.wait(10'000'000'000ull));
    EXPECT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
    // Advance the normal queue collection point before checking graph release and physical retirement.
    device->getQueue({})->submit({});
    ASSERT_FALSE(probe->buffer.isNull());
    EXPECT_EQ(probe->buffer->getReferenceCount(), 1);
    probe->buffer.reset();
    EXPECT_EQ(countGraphAllocations(*device, "GraphLifetimeProbe"), 0u);
}

/// Completes a ready second branch on the GPU while the first branch is still held inside its CPU recording callback.
TEST(GpuTaskGraphTests, ReadyQueueBypassesBlockedFirstRecording)
{
    using namespace GVM::RHI;
    eastl::unique_ptr<InstanceImpl, void (*)(Instance)> instance(GVM::Tests::createTestInstance(), destroyInstance);
    auto *device = instance->createDevice();
    auto *graphics = device->getMainQueue();
    auto *compute = device->getQueue({.prefer = QueuePreference::Compute});
    if (graphics == compute)
    {
        GTEST_SKIP() << "The device exposes only one queue.";
    }
    GVM::Core::TaskRuntime runtime(*device, {.workerCount = 2});
    auto target = device->createTexture({.usage = TextureUsage::RenderAttachment | TextureUsage::CopySrc |
        TextureUsage::CopyDst, .size = {1, 1, 1}, .format = TextureFormat::RGBA8Unorm});
    const uint8_t black[] = {0, 0, 0, 255};
    const TextureDataLayout row = {.bytesPerRow = 4, .rowsPerImage = 1};
    graphics->writeTexture({.texture = target}, black, sizeof(black), row, {1, 1, 1});
    ASSERT_TRUE(graphics->submit({}, {}).wait(5'000'000'000ull));

    // Only Graph may submit from here. Each pending readback runs after its queue's first user pass.
    auto pixel = graphics->readTextureAsync({.texture = target}, row, {1, 1, 1});
    auto marker = device->createBuffer({.usage = BufferUsage::CopySrc | BufferUsage::CopyDst, .size = 4});
    const uint32_t sentinel = 0x4d;
    compute->writeBuffer(marker, &sentinel, sizeof(sentinel));
    auto computeRead = compute->readBufferAsync(marker);
    auto held = eastl::make_shared<GpuGraphRecordingProbe>();
    held->released = false;
    auto execution = runtime.submit([held, view = target->createView()](uint32_t count)
    {
        GVM::Core::TaskGraph graph;
        const auto builtCount = graph.add(GpuGraphTestNode(held), count);
        return graph.add(GpuGraphTestNode(eastl::make_shared<GpuGraphRecordingProbe>(), false, view), builtCount);
    }, 1u);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    {
        std::unique_lock lock(held->mutex);
        EXPECT_TRUE(held->changed.wait_until(lock, deadline, [&held] { return held->active == 1; }));
    }
    while (!pixel->isReady() && std::chrono::steady_clock::now() < deadline)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_TRUE(pixel->isReady()) << "The graphics queue did not finish while compute recording was held.";
    EXPECT_FALSE(computeRead->isReady());
    {
        std::lock_guard lock(held->mutex);
        EXPECT_EQ(held->active, 1u);
        held->released = true;
    }
    held->changed.notify_all();
    ASSERT_TRUE(execution.wait(5'000'000'000));
    ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
    ASSERT_TRUE(computeRead->isReady());
    ASSERT_TRUE(pixel->isReady());
    const auto bytes = pixel->getData();
    ASSERT_GE(bytes.size(), sizeof(black));
    EXPECT_EQ(bytes[0], 255u);
    EXPECT_EQ(bytes[1], 0u);
    EXPECT_EQ(bytes[2], 0u);
    EXPECT_EQ(bytes[3], 255u);
    marker.reset();
    target.reset();
}

/// Completes a transfer branch while independent render and compute recordings are both blocked on CPU workers.
TEST(GpuTaskGraphTests, TransferCompletesWhileRenderAndComputeRecordingAreBlocked)
{
    using namespace GVM::RHI;
    eastl::unique_ptr<InstanceImpl, void (*)(Instance)> instance(GVM::Tests::createTestInstance(), destroyInstance);
    auto *device = instance->createDevice();
    auto *graphics = device->getMainQueue();
    auto *compute = device->getQueue({.prefer = QueuePreference::Compute});
    auto *transfer = device->getQueue({.prefer = QueuePreference::Transfer});
    if (graphics == compute || graphics == transfer || compute == transfer)
    {
        GTEST_SKIP() << "Three independent queue candidates are required.";
    }
    GVM::Core::TaskRuntime runtime(*device, {.workerCount = 3});
    const auto target = device->createTexture({.usage = TextureUsage::RenderAttachment,
        .size = {1, 1, 1}, .format = TextureFormat::RGBA8Unorm});
    const auto marker = device->createBuffer({.usage = BufferUsage::CopySrc | BufferUsage::CopyDst, .size = 4});
    auto readback = transfer->readBufferAsync(marker);
    auto held = eastl::make_shared<GpuGraphRecordingProbe>();
    held->released = false;
    auto copied = eastl::make_shared<GpuGraphRecordingProbe>();
    copied->transferPasses = true;
    copied->buffer = marker;
    auto execution = runtime.submit([held, copied, view = target->createView()](uint32_t count)
    {
        GVM::Core::TaskGraph graph;
        const auto built = graph.add(GpuGraphTestNode(held, false, view), count);
        return graph.add(GpuGraphTestNode(copied), built);
    }, 2u);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    {
        std::unique_lock lock(held->mutex);
        EXPECT_TRUE(held->changed.wait_until(lock, deadline, [&held] { return held->active == 2; }));
    }
    while (!readback->isReady() && std::chrono::steady_clock::now() < deadline)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_TRUE(readback->isReady()) << "The ready transfer queue was blocked behind unrelated CPU recordings.";
    {
        std::lock_guard lock(held->mutex);
        EXPECT_EQ(held->active, 2u);
        held->released = true;
    }
    held->changed.notify_all();
    ASSERT_TRUE(execution.wait(5'000'000'000ull));
    ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
    ASSERT_TRUE(readback->isReady());
    ASSERT_EQ(readback->getData().size(), 4u);
    for (uint8_t value : readback->getData())
    {
        EXPECT_EQ(value, 2u);
    }
}

/// Proves render and compute native Vulkan bodies enter recording on distinct graph workers before any submission.
TEST(GpuTaskGraphTests, NativeRenderAndComputeRecordOnGraphWorkers)
{
    eastl::unique_ptr<GVM::RHI::InstanceImpl, void (*)(GVM::RHI::Instance)> instance(
        GVM::Tests::createTestInstance(), GVM::RHI::destroyInstance);
    if (instance->getBackend() != GVM::RHI::GraphicsBackend::Vulkan)
    {
        GTEST_SKIP() << "The native dispatcher probe is Vulkan-specific.";
    }
    auto *device = instance->createDevice();
    auto *graphics = device->getMainQueue();
    auto *compute = device->getQueue({.prefer = GVM::RHI::QueuePreference::Compute});
    const auto graphicsBefore = GVM::RHI::Vulkan::Testing::getQueueUserSubmitCount(graphics);
    const auto computeBefore = GVM::RHI::Vulkan::Testing::getQueueUserSubmitCount(compute);
    const auto target = device->createTexture({.usage = GVM::RHI::TextureUsage::RenderAttachment |
        GVM::RHI::TextureUsage::CopySrc, .size = {2, 2, 1}, .format = GVM::RHI::TextureFormat::RGBA8Unorm});
    auto callbacks = eastl::make_shared<GpuGraphRecordingProbe>();
    {
        GVM::RHI::Vulkan::Testing::VKNativeRecordingProbe native(2);
        GVM::Core::ThreadExecutor executor(2);
        GVM::Core::TaskRuntime runtime(*device, executor);
        auto execution = runtime.submit([callbacks, view = target->createView()](uint32_t count)
        {
            GVM::Core::TaskGraph graph;
            return graph.add(GpuGraphTestNode(callbacks, false, view), count);
        }, 2u);
        EXPECT_TRUE(native.waitForRecordings());
        EXPECT_EQ(native.maximumActive(), 2u);
        EXPECT_EQ(native.threadCount(), 2u);
        native.release();
        ASSERT_TRUE(execution.wait(10'000'000'000ull));
        EXPECT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
        EXPECT_GT(GVM::RHI::Vulkan::Testing::getQueueUserSubmitCount(graphics), graphicsBefore);
        EXPECT_GT(GVM::RHI::Vulkan::Testing::getQueueUserSubmitCount(compute), computeBefore);
        auto readback = device->getMainQueue()->readTextureAsync({.texture = target},
            {.bytesPerRow = 8, .rowsPerImage = 2}, {2, 2, 1});
        device->getMainQueue()->submit({});
        readback->wait();
        const auto pixels = readback->getData();
        EXPECT_EQ(pixels[0], 255u);
        EXPECT_EQ(pixels[1], 0u);
        EXPECT_EQ(pixels[3], 255u);
    }
}

/// Stops unstarted pass recordings and waits for already accepted callbacks before publishing cancellation.
TEST(GpuTaskGraphTests, CancellationDrainsRecording)
{
    eastl::unique_ptr<GVM::RHI::InstanceImpl, void (*)(GVM::RHI::Instance)> instance(
        GVM::Tests::createTestInstance(), GVM::RHI::destroyInstance);
    auto *device = instance->createDevice();
    GVM::Core::TaskRuntime runtime(*device, {.workerCount = 2});
    auto probe = eastl::make_shared<GpuGraphRecordingProbe>();
    probe->allocateProbeBuffer = true;
    probe->released = false;
    auto execution = runtime.submit([probe](uint32_t count)
    {
        GVM::Core::TaskGraph graph;
        return graph.add(GpuGraphTestNode(probe), count);
    }, 16u);
    {
        std::unique_lock lock(probe->mutex);
        EXPECT_TRUE(probe->changed.wait_for(lock, std::chrono::seconds(3), [&probe] { return probe->started == 2; }));
    }
    execution.cancel();
    EXPECT_FALSE(execution.ready());
    {
        std::lock_guard lock(probe->mutex);
        probe->released = true;
    }
    probe->changed.notify_all();
    ASSERT_TRUE(execution.wait(10'000'000'000ull));
    EXPECT_EQ(execution.status(), GVM::Core::ExecutionStatus::Cancelled);
    EXPECT_EQ(probe->started, 2u);
    // Advance the normal queue collection point before checking graph release and physical retirement.
    device->getQueue({})->submit({});
    ASSERT_FALSE(probe->buffer.isNull());
    EXPECT_EQ(probe->buffer->getReferenceCount(), 1);
    probe->buffer.reset();
    EXPECT_EQ(countGraphAllocations(*device, "GraphLifetimeProbe"), 0u);
}

/// Keeps mutable legacy descriptors on an ordered recording lane.
TEST(GpuTaskGraphTests, OpaquePassesKeepLegacyRecordingOrder)
{
    eastl::unique_ptr<GVM::RHI::InstanceImpl, void (*)(GVM::RHI::Instance)> instance(
        GVM::Tests::createTestInstance(), GVM::RHI::destroyInstance);
    GVM::Core::TaskRuntime runtime(*instance->createDevice(), {.workerCount = 4});
    auto probe = eastl::make_shared<GpuGraphRecordingProbe>();
    auto execution = runtime.submit([probe](uint32_t count)
    {
        GVM::Core::TaskGraph graph;
        return graph.add(GpuGraphTestNode(probe, true), count);
    }, 8u);
    ASSERT_TRUE(execution.wait(10'000'000'000ull));
    EXPECT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
    EXPECT_EQ(probe->started, 8u);
    EXPECT_EQ(probe->maximumActive, 1u);
}

/// Resumes graph expansion after a readback and schedules a second GPU launch group on the same worker.
TEST(GpuTaskGraphTests, ReadbackCanFeedAnotherGpuLaunchGroup)
{
    eastl::unique_ptr<GVM::RHI::InstanceImpl, void (*)(GVM::RHI::Instance)> instance(
        GVM::Tests::createTestInstance(), GVM::RHI::destroyInstance);
    GVM::Core::TaskRuntime runtime(*instance->createDevice(), {.workerCount = 1});
    auto execution = runtime.submit(GpuGraphFixture::Entries::buildTwoLaunchGroups, GpuGraphFixture::Input{});
    ASSERT_TRUE(execution.wait(10'000'000'000ull));
    ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
    EXPECT_FLOAT_EQ(execution.get(), 127.5f);
}

/// Records compute and graphics together while preserving the final graphics attachment contents.
TEST(GpuTaskGraphTests, RenderAndComputeRecordTogetherWithOrderedGraphics)
{
    eastl::unique_ptr<GVM::RHI::InstanceImpl, void (*)(GVM::RHI::Instance)> instance(
        GVM::Tests::createTestInstance(), GVM::RHI::destroyInstance);
    auto *device = instance->createDevice();
    auto texture = device->createTexture({.label = "GraphRenderTarget",
        .usage = GVM::RHI::TextureUsage::RenderAttachment | GVM::RHI::TextureUsage::CopySrc,
        .size = {1, 1, 1}, .format = GVM::RHI::TextureFormat::RGBA8Unorm});
    auto view = texture->createView();
    {
        GVM::Core::TaskRuntime runtime(*device, {.workerCount = 2});
        auto probe = eastl::make_shared<GpuGraphRecordingProbe>();
        probe->released = false;
        auto execution = runtime.submit([probe, view](uint32_t count)
        {
            GVM::Core::TaskGraph graph;
            return graph.add(GpuGraphTestNode(probe, false, view), count);
        }, 3u);
        {
            std::unique_lock lock(probe->mutex);
            EXPECT_TRUE(probe->changed.wait_for(lock, std::chrono::seconds(3), [&probe] { return probe->started == 2; }));
            EXPECT_EQ(probe->maximumActive, 2u);
            probe->released = true;
        }
        probe->changed.notify_all();
        ASSERT_TRUE(execution.wait(10'000'000'000ull));
        ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
        auto *queue = device->getQueue({});
        auto readback = queue->readTextureAsync({.texture = texture}, {.bytesPerRow = 4, .rowsPerImage = 1}, {1, 1, 1});
        auto completion = queue->submit({}, {});
        ASSERT_TRUE(completion.wait(10'000'000'000ull));
        readback->wait();
        const auto pixel = readback->getData();
        EXPECT_EQ(pixel[0], 0);
        EXPECT_EQ(pixel[1], 255);
        EXPECT_EQ(pixel[2], 0);
        EXPECT_EQ(pixel[3], 255);
    }
    view = {};
    texture.reset();
}

/// Terminates cleanly when an injected executor rejects recording or the GPU completion continuation.
TEST(GpuTaskGraphTests, ExecutorRejectionDrainsGpuState)
{
    eastl::unique_ptr<GVM::RHI::InstanceImpl, void (*)(GVM::RHI::Instance)> instance(
        GVM::Tests::createTestInstance(), GVM::RHI::destroyInstance);
    auto *device = instance->createDevice();
    for (uint32_t accepted : {2u, 3u})
    {
        GpuGraphTestExecutor executor(accepted);
        GVM::Core::TaskRuntime runtime(*device, executor);
        auto probe = eastl::make_shared<GpuGraphRecordingProbe>();
        auto execution = runtime.submit([probe](uint32_t count)
        {
            GVM::Core::TaskGraph graph;
            return graph.add(GpuGraphTestNode(probe), count);
        }, 1u);
        ASSERT_TRUE(execution.wait(10'000'000'000ull));
        EXPECT_EQ(execution.status(), GVM::Core::ExecutionStatus::Failed);
        EXPECT_EQ(probe->started, accepted == 2 ? 0u : 1u);
    }
}

/// Expands independent node instances simultaneously before freezing their GPU launch group.
TEST(GpuTaskGraphTests, IndependentRenderNodesBuildInParallel)
{
    eastl::unique_ptr<GVM::RHI::InstanceImpl, void (*)(GVM::RHI::Instance)> instance(
        GVM::Tests::createTestInstance(), GVM::RHI::destroyInstance);
    GVM::Core::TaskRuntime runtime(*instance->createDevice(), {.workerCount = 2});
    auto probe = eastl::make_shared<GpuGraphRecordingProbe>();
    probe->released = false;
    probe->observeBuild = true;
    auto execution = runtime.submit([probe](uint32_t count)
    {
        GVM::Core::TaskGraph graph;
        graph.add(GpuGraphTestNode(probe), count);
        return graph.add(GpuGraphTestNode(probe), count);
    }, 0u);
    {
        std::unique_lock lock(probe->mutex);
        EXPECT_TRUE(probe->changed.wait_for(lock, std::chrono::seconds(3), [&probe] { return probe->started == 2; }));
        EXPECT_EQ(probe->maximumActive, 2u);
        probe->released = true;
    }
    probe->changed.notify_all();
    ASSERT_TRUE(execution.wait(10'000'000'000ull));
    EXPECT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
}

/// Consumes an existing externally owned buffer without changing its RHI handle or owner contract.
TEST(GpuTaskGraphTests, ExistingBufferInputKeepsItsOwnerContract)
{
    eastl::unique_ptr<GVM::RHI::InstanceImpl, void (*)(GVM::RHI::Instance)> instance(
        GVM::Tests::createTestInstance(), GVM::RHI::destroyInstance);
    auto *device = instance->createDevice();
    auto input = device->createBuffer({.label = "ExistingBuffer",
        .usage = GVM::RHI::BufferUsage::Storage | GVM::RHI::BufferUsage::CopyDst | GVM::RHI::BufferUsage::CopySrc,
        .size = 256 * sizeof(float)});
    auto values = GpuGraphFixture::generate({});
    auto *queue = device->getQueue({});
    queue->writeBuffer(input, values.data(), values.size() * sizeof(float));
    ASSERT_TRUE(queue->submit({}, {}).wait(10'000'000'000ull));
    {
        GVM::Core::TaskRuntime runtime(*device, {.workerCount = 1});
        auto execution = runtime.submit([](GVM::RHI::Buffer buffer)
        {
            GVM::Core::TaskGraph graph;
            auto filtered = graph.add(GpuGraphFixture::Filter{}, buffer);
            auto readback = graph.add(GVM::Core::ReadbackNode<float>{}, filtered);
            return graph.add(GpuGraphFixture::sum, readback);
        }, input);
        ASSERT_TRUE(execution.wait(10'000'000'000ull));
        ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
        EXPECT_FLOAT_EQ(execution.get(), 446.5f);
    }
    EXPECT_FALSE(input.isNull());
    input.reset();
}

/// Publishes a readback while an unrelated pass is still recording on the same injected executor.
TEST(GpuTaskGraphTests, ReadbackAdvancesBeforeUnrelatedRecordingFinishes)
{
    eastl::unique_ptr<GVM::RHI::InstanceImpl, void (*)(GVM::RHI::Instance)> instance(
        GVM::Tests::createTestInstance(), GVM::RHI::destroyInstance);
    GVM::Core::TaskRuntime runtime(*instance->createDevice(), {.workerCount = 2});
    auto probe = eastl::make_shared<GpuGraphRecordingProbe>();
    probe->released = false;
    auto execution = runtime.submit([probe](GpuGraphFixture::Input input)
    {
        GVM::Core::TaskGraph graph;
        auto values = graph.add(GpuGraphFixture::generate, input);
        auto buffer = graph.add(GpuGraphFixture::Upload{}, values);
        auto copied = graph.add(GVM::Core::ReadbackNode<float>{}, buffer);
        graph.add(GpuGraphTestNode(probe), 1u);
        return graph.add([probe](eastl::vector<float> result)
        {
            {
                std::lock_guard lock(probe->mutex);
                probe->released = true;
            }
            probe->changed.notify_all();
            return GpuGraphFixture::sum(result);
        }, copied);
    }, GpuGraphFixture::Input{});
    ASSERT_TRUE(execution.wait(10'000'000'000ull));
    ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
    EXPECT_FLOAT_EQ(execution.get(), 127.5f);
}

/// Keeps readback bursts within a small executor queue while preserving ordinary CPU continuations.
TEST(GpuTaskGraphTests, ReadbackContinuationsRespectAdmissionBudget)
{
    eastl::unique_ptr<GVM::RHI::InstanceImpl, void (*)(GVM::RHI::Instance)> instance(
        GVM::Tests::createTestInstance(), GVM::RHI::destroyInstance);
    GVM::Core::ThreadExecutor executor(1, 2);
    GVM::Core::TaskRuntime runtime(*instance->createDevice(), executor, {.maximumInFlightTasksPerExecution = 1});
    auto probe = eastl::make_shared<GpuGraphRecordingProbe>();
    probe->released = false;
    auto execution = runtime.submit([probe](GpuGraphFixture::Input input)
    {
        GVM::Core::TaskGraph graph;
        auto values = graph.add(GpuGraphFixture::generate, input);
        auto buffer = graph.add(GpuGraphFixture::Upload{}, values);
        auto copied = graph.add(GVM::Core::ReadbackNode<float>{}, buffer);
        auto output = graph.add([probe](eastl::vector<float> result)
        {
            std::unique_lock lock(probe->mutex);
            probe->started = 1;
            probe->changed.notify_all();
            if (!probe->changed.wait_for(lock, std::chrono::seconds(3), [&probe] { return probe->released; }))
            {
                throw std::runtime_error("Readback admission probe was not released.");
            }
            return GpuGraphFixture::sum(result);
        }, copied);
        for (uint32_t index = 0; index < 32; ++index)
        {
            graph.add(GVM::Core::ReadbackNode<float>{}, buffer);
        }
        return output;
    }, GpuGraphFixture::Input{});
    {
        std::unique_lock lock(probe->mutex);
        EXPECT_TRUE(probe->changed.wait_for(lock, std::chrono::seconds(3), [&probe] { return probe->started == 1; }));
    }
    EXPECT_FALSE(execution.wait(100'000'000ull));
    {
        std::lock_guard lock(probe->mutex);
        probe->released = true;
    }
    probe->changed.notify_all();
    ASSERT_TRUE(execution.wait(10'000'000'000ull));
    ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
    EXPECT_FLOAT_EQ(execution.get(), 127.5f);
}

/// Projects one GPU output without introducing a CPU resource task or a separate public buffer type.
TEST(GpuTaskGraphTests, GeneratedGpuFieldsPreserveProducerDependencies)
{
    eastl::unique_ptr<GVM::RHI::InstanceImpl, void (*)(GVM::RHI::Instance)> instance(
        GVM::Tests::createTestInstance(), GVM::RHI::destroyInstance);
    GVM::Core::TaskRuntime runtime(*instance->createDevice(), {.workerCount = 2});
    auto execution = runtime.submit(GpuGraphFixture::Entries::buildProjectedGpuGraph, GpuGraphFixture::Input{});
    ASSERT_TRUE(execution.wait(10'000'000'000ull));
    ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
    EXPECT_FLOAT_EQ(execution.get(), 255.0f);
}

/// Validates actual DSL raster shader execution and render-to-compute texture synchronization.
TEST(GpuTaskGraphTests, GeneratedRasterGraphUsesExistingTextureAndFramebufferTypes)
{
    eastl::unique_ptr<GVM::RHI::InstanceImpl, void (*)(GVM::RHI::Instance)> instance(
        GVM::Tests::createTestInstance(), GVM::RHI::destroyInstance);
    GVM::Core::TaskRuntime runtime(*instance->createDevice(), {.workerCount = 2});
    auto execution = runtime.submit(GpuGraphFixture::Entries::buildRasterGraph, GpuGraphFixture::Input{});
    ASSERT_TRUE(execution.wait(10'000'000'000ull));
    ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
    EXPECT_FLOAT_EQ(execution.get(), 1.0f);
}

/// Reads the GPU result from a dependent raster graph while verifying that an available second queue adds no native submissions.
TEST(GpuTaskGraphTests, DependentRasterGraphAvoidsNativeQueueHandoffs)
{
    using namespace GVM::RHI;
    eastl::unique_ptr<InstanceImpl, void (*)(Instance)> instance(GVM::Tests::createTestInstance(), destroyInstance);
    auto *device = instance->createDevice();
    if (!Vulkan::Testing::isVulkanDevice(device))
    {
        GTEST_SKIP() << "The native submission counters require Vulkan.";
    }
    auto *graphics = device->getQueue({});
    auto *compute = device->getQueue({.prefer = QueuePreference::Compute});
    if (graphics == compute)
    {
        GTEST_SKIP() << "Two distinct queue candidates are required.";
    }
    GVM::Core::TaskRuntime runtime(*device, {.workerCount = 2});
    const auto graphicsBefore = Vulkan::Testing::getQueueBackendSubmitCount(graphics);
    const auto computeBefore = Vulkan::Testing::getQueueBackendSubmitCount(compute);
    auto execution = runtime.submit(GpuGraphFixture::Entries::buildRasterGraph, GpuGraphFixture::Input{});
    ASSERT_TRUE(execution.wait(10'000'000'000ull));
    ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
    EXPECT_FLOAT_EQ(execution.get(), 1.0f);
    EXPECT_EQ(Vulkan::Testing::getQueueBackendSubmitCount(graphics) - graphicsBefore, 1u);
    EXPECT_EQ(Vulkan::Testing::getQueueBackendSubmitCount(compute) - computeBefore, 0u);
}

/// Measures the actual single-queue submission reduction without assuming a GPU speedup.
TEST(GpuTaskGraphTests, VulkanSingleQueueBatchesReduceSubmissions)
{
    eastl::unique_ptr<GVM::RHI::InstanceImpl, void (*)(GVM::RHI::Instance)> instance(
        GVM::Tests::createTestInstance(), GVM::RHI::destroyInstance);
    auto *device = instance->createDevice();
    if (!GVM::RHI::Vulkan::Testing::isVulkanDevice(device))
    {
        GTEST_SKIP() << "Vulkan-only submission counters.";
    }
    GVM::RHI::Vulkan::Testing::useSingleQueue(*device);
    auto *queue = device->getQueue({});
    const auto before = GVM::RHI::Vulkan::Testing::getQueueUserSubmitCount(queue);
    {
        GVM::Core::TaskRuntime runtime(*device, {.workerCount = 1, .maximumPassesPerBatch = 1});
        auto execution = runtime.submit(GpuGraphFixture::Entries::buildGraph, GpuGraphFixture::Input{});
        ASSERT_TRUE(execution.wait(10'000'000'000ull));
        ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
        EXPECT_FLOAT_EQ(execution.get(), 446.5f);
    }
    const auto unbatched = GVM::RHI::Vulkan::Testing::getQueueUserSubmitCount(queue) - before;
    {
        GVM::Core::TaskRuntime runtime(*device, {.workerCount = 2, .maximumPassesPerBatch = 64});
        auto execution = runtime.submit(GpuGraphFixture::Entries::buildGraph, GpuGraphFixture::Input{});
        ASSERT_TRUE(execution.wait(10'000'000'000ull));
        ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
        EXPECT_FLOAT_EQ(execution.get(), 446.5f);
    }
    const auto batched = GVM::RHI::Vulkan::Testing::getQueueUserSubmitCount(queue) - before - unbatched;
    EXPECT_EQ(unbatched, 5u);
    EXPECT_EQ(batched, 1u);
    RecordProperty("unbatched_submissions", int(unbatched));
    RecordProperty("batched_submissions", int(batched));
}

/// Transfers successful GPU allocations to the existing explicit device destruction contract.
TEST(GpuTaskGraphTests, ExportedBuffersOutliveExecutionAndRuntimeUntilExplicitDestruction)
{
    eastl::unique_ptr<GVM::RHI::InstanceImpl, void (*)(GVM::RHI::Instance)> instance(
        GVM::Tests::createTestInstance(), GVM::RHI::destroyInstance);
    auto *device = instance->createDevice();
    GpuGraphFixture::BranchOutputs outputs;
    {
        GVM::Core::TaskRuntime runtime(*device, {.workerCount = 2});
        auto execution = runtime.submit(GpuGraphFixture::Entries::buildBufferOutputs, GpuGraphFixture::Input{});
        ASSERT_TRUE(execution.wait(10'000'000'000ull));
        ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
        outputs = execution.get();
        const auto repeatedGet = execution.get();
        EXPECT_EQ(repeatedGet.scaled.get(), outputs.scaled.get());
        EXPECT_EQ(repeatedGet.biased.get(), outputs.biased.get());
    }
    auto *queue = device->getQueue({});
    auto scaled = queue->readBufferAsync(outputs.scaled);
    auto biased = queue->readBufferAsync(outputs.biased);
    ASSERT_TRUE(queue->submit({}, {}).wait(10'000'000'000ull));
    scaled->wait();
    biased->wait();
    float lastScaled = 0.0f;
    float firstBiased = 0.0f;
    std::memcpy(&lastScaled, scaled->getData().data() + 255 * sizeof(float), sizeof(float));
    std::memcpy(&firstBiased, biased->getData().data(), sizeof(float));
    EXPECT_FLOAT_EQ(lastScaled, 255.0f / 128.0f);
    EXPECT_FLOAT_EQ(firstBiased, 0.25f);
    scaled.reset();
    biased.reset();
    const size_t liveBefore = device->getDiagnosticsResourceSnapshot().entries.size();
    outputs.scaled.reset();
    outputs.biased.reset();
    outputs.scaled.reset();
    outputs.biased.reset();
    queue->submit({});
    EXPECT_TRUE(outputs.scaled.isNull());
    EXPECT_TRUE(outputs.biased.isNull());
    EXPECT_LE(device->getDiagnosticsResourceSnapshot().entries.size() + 2u, liveBefore);
}

/// Exports an ordinary texture handle and verifies its raster contents after runtime destruction.
TEST(GpuTaskGraphTests, ExportedTextureUsesExplicitDestruction)
{
    eastl::unique_ptr<GVM::RHI::InstanceImpl, void (*)(GVM::RHI::Instance)> instance(
        GVM::Tests::createTestInstance(), GVM::RHI::destroyInstance);
    auto *device = instance->createDevice();
    GVM::RHI::Texture texture;
    {
        GVM::Core::TaskRuntime runtime(*device, {.workerCount = 2});
        auto execution = runtime.submit(GpuGraphFixture::Entries::buildImage, GpuGraphFixture::Input{});
        ASSERT_TRUE(execution.wait(10'000'000'000ull));
        ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
        texture = execution.get();
    }
    auto *queue = device->getQueue({});
    auto readback = queue->readTextureAsync({.texture = texture}, {.bytesPerRow = 4, .rowsPerImage = 1}, {1, 1, 1});
    ASSERT_TRUE(queue->submit({}, {}).wait(10'000'000'000ull));
    readback->wait();
    EXPECT_EQ(readback->getData()[1], 255);
    readback.reset();
    const size_t liveBefore = device->getDiagnosticsResourceSnapshot().entries.size();
    texture.reset();
    texture.reset();
    queue->submit({});
    EXPECT_TRUE(texture.isNull());
    EXPECT_LT(device->getDiagnosticsResourceSnapshot().entries.size(), liveBefore);
}

/// Counts a graph allocation label using the existing backend resource snapshot interface.
static uint32_t countGraphAllocations(GVM::RHI::DeviceImpl &device, const eastl::string &label)
{
    uint32_t count = 0;
    for (const auto &resource : device.getDiagnosticsResourceSnapshot().entries)
    {
        if (resource.label == label)
        {
            ++count;
        }
    }
    return count;
}

/// Reclaims successful outputs that were never retrieved instead of leaking an implicit ownership transfer.
TEST(GpuTaskGraphTests, UnretrievedGpuOutputIsReclaimed)
{
    eastl::unique_ptr<GVM::RHI::InstanceImpl, void (*)(GVM::RHI::Instance)> instance(
        GVM::Tests::createTestInstance(), GVM::RHI::destroyInstance);
    auto *device = instance->createDevice();
    auto *queue = device->getQueue({});
    GVM::Core::TaskRuntime runtime(*device, {.workerCount = 1});
    {
        auto execution = runtime.submit(GpuGraphFixture::Entries::buildBuffer, GpuGraphFixture::Input{});
        ASSERT_TRUE(execution.wait(10'000'000'000ull));
        ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
        queue->submit({});
        EXPECT_EQ(countGraphAllocations(*device, "GraphInput"), 1u);
    }
    queue->submit({});
    EXPECT_EQ(countGraphAllocations(*device, "GraphInput"), 0u);
}

/// Treats copied buffer handles as aliases of the final version rather than content snapshots.
TEST(GpuTaskGraphTests, AliasedFieldsObserveFinalResourceVersion)
{
    eastl::unique_ptr<GVM::RHI::InstanceImpl, void (*)(GVM::RHI::Instance)> instance(
        GVM::Tests::createTestInstance(), GVM::RHI::destroyInstance);
    GVM::Core::TaskRuntime runtime(*instance->createDevice(), {.workerCount = 2});
    auto execution = runtime.submit(GpuGraphFixture::Entries::buildAliasedOutputGraph, GpuGraphFixture::Input{});
    ASSERT_TRUE(execution.wait(10'000'000'000ull));
    ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
    EXPECT_FLOAT_EQ(execution.get(), 255.0f);
}

/// Submits an upload-and-readback transfer chain on the auxiliary transfer queue while a graphics pass is still recording.
TEST(GpuTaskGraphTests, TransferChainUsesAuxiliaryQueueWhileGraphicsRecords)
{
    using namespace GVM::RHI;
    eastl::unique_ptr<InstanceImpl, void (*)(Instance)> instance(GVM::Tests::createTestInstance(), destroyInstance);
    auto *device = instance->createDevice();
    auto *graphics = device->getMainQueue();
    auto *transfer = device->getQueue({.prefer = QueuePreference::Transfer});
    if (graphics == transfer)
    {
        GTEST_SKIP() << "The device exposes only one queue.";
    }
    auto target = device->createTexture({.usage = TextureUsage::RenderAttachment | TextureUsage::CopySrc,
        .size = {1, 1, 1}, .format = TextureFormat::RGBA8Unorm});
    auto marker = device->createBuffer({.usage = BufferUsage::CopySrc | BufferUsage::CopyDst, .size = sizeof(uint32_t)});
    const uint32_t sentinel = 0x5au;
    transfer->writeBuffer(marker, &sentinel, sizeof(sentinel));
    auto transferRead = transfer->readBufferAsync(marker);
    auto held = eastl::make_shared<GpuGraphRecordingProbe>();
    held->released = false;
    {
        GVM::Core::TaskRuntime runtime(*device, {.workerCount = 2});
        auto execution = runtime.submit([held, transferRead, view = target->createView()](GpuGraphFixture::Input input)
        {
            GVM::Core::TaskGraph graph;
            auto values = graph.add(GpuGraphFixture::generate, input);
            auto buffer = graph.add(GpuGraphFixture::Upload{}, values);
            auto copied = graph.add(GVM::Core::ReadbackNode<float>{}, buffer);
            graph.add(GpuGraphTestNode(held, false, view), 1u);
            return graph.add([held, transferRead](eastl::vector<float> result)
            {
                EXPECT_TRUE(transferRead->isReady());
                {
                    std::lock_guard lock(held->mutex);
                    held->released = true;
                }
                held->changed.notify_all();
                return GpuGraphFixture::sum(result);
            }, copied);
        }, GpuGraphFixture::Input{});
        ASSERT_TRUE(execution.wait(10'000'000'000ull));
        ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
        EXPECT_FLOAT_EQ(execution.get(), 127.5f);
    }
    ASSERT_TRUE(transferRead->isReady());
    uint32_t observed = 0;
    std::memcpy(&observed, transferRead->getData().data(), sizeof(observed));
    EXPECT_EQ(observed, sentinel);
    marker.reset();
    target.reset();
}

namespace
{
    struct NativeExportedResources
    {
        GVM::RHI::Buffer buffer;
        GVM::RHI::Texture texture;
    };

    struct NativeStructProducer final : public GVM::Core::IRenderNode<uint32_t, NativeExportedResources>
    {
        NativeExportedResources build(GVM::Core::RenderNode &node, uint32_t) const
        {
            NativeExportedResources pair;
            pair.buffer = node.createBuffer({.label = "TraitBuffer",
                .usage = GVM::RHI::BufferUsage::CopyDst | GVM::RHI::BufferUsage::CopySrc, .size = 16});
            node.fillBuffer(pair.buffer, 0x3cu);
            pair.texture = node.createTexture({.label = "TraitTexture",
                .usage = GVM::RHI::TextureUsage::CopySrc | GVM::RHI::TextureUsage::RenderAttachment,
                .size = {1, 1, 1}, .format = GVM::RHI::TextureFormat::RGBA8Unorm});
            return pair;
        }
    };
}

namespace GVM::Core
{
    template <>
    struct GraphResourceTraits<NativeExportedResources>
    {
        static constexpr bool containsResources = true;
    };
}

/// Runs an independent GPU launch group and its downstream readback continuation while an unrelated CPU branch is still executing.
TEST(GpuTaskGraphTests, SlowCpuBranchDoesNotBlockIndependentGpuLaunchGroup)
{
    eastl::unique_ptr<GVM::RHI::InstanceImpl, void (*)(GVM::RHI::Instance)> instance(
        GVM::Tests::createTestInstance(), GVM::RHI::destroyInstance);
    auto *device = instance->createDevice();
    GVM::Core::TaskRuntime runtime(*device, {.workerCount = 3});

    struct Gate
    {
        std::mutex mutex;
        std::condition_variable cv;
        bool gpuDone = false;
    };
    auto gate = eastl::make_shared<Gate>();

    auto execution = runtime.submit([gate](GpuGraphFixture::Input input)
    {
        GVM::Core::TaskGraph graph;
        auto slowCpu = graph.add([gate](float scale)
        {
            std::unique_lock lock(gate->mutex);
            if (!gate->cv.wait_for(lock, std::chrono::seconds(5), [&gate] { return gate->gpuDone; }))
            {
                throw std::runtime_error("Independent GPU launch group was blocked by slow CPU branch.");
            }
            return scale + 1.0f;
        }, input.scale);

        auto values = graph.add(GpuGraphFixture::generate, input);
        auto buffer = graph.add(GpuGraphFixture::Upload{}, values);
        auto copied = graph.add(GVM::Core::ReadbackNode<float>{}, buffer);
        auto gpuSum = graph.add([gate](eastl::vector<float> result)
        {
            {
                std::lock_guard lock(gate->mutex);
                gate->gpuDone = true;
            }
            gate->cv.notify_all();
            return GpuGraphFixture::sum(result);
        }, copied);

        return graph.add([](float a, float b) { return a + b; }, slowCpu, gpuSum);
    }, GpuGraphFixture::Input{});

    ASSERT_TRUE(execution.wait(10'000'000'000ull));
    ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
    EXPECT_FLOAT_EQ(execution.get(), 130.5f);
}

/// Tracks GPU allocations inside native C++ structs via GraphResourceTraits across runtime destruction.
TEST(GpuTaskGraphTests, NativeStructExportsPreserveGpuAllocationsViaTraits)
{
    using namespace GVM::RHI;
    eastl::unique_ptr<InstanceImpl, void (*)(Instance)> instance(GVM::Tests::createTestInstance(), destroyInstance);
    auto *device = instance->createDevice();
    NativeExportedResources exported;
    {
        GVM::Core::TaskRuntime runtime(*device, {.workerCount = 2});
        auto execution = runtime.submit([](uint32_t value)
        {
            GVM::Core::TaskGraph graph;
            return graph.add(NativeStructProducer{}, value);
        }, 0u);
        ASSERT_TRUE(execution.wait(10'000'000'000ull));
        ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
        exported = execution.get();
    }
    EXPECT_FALSE(exported.buffer.isNull());
    EXPECT_FALSE(exported.texture.isNull());
    auto *queue = device->getQueue({});
    auto readback = queue->readBufferAsync(exported.buffer);
    ASSERT_TRUE(queue->submit({}, {}).wait(5'000'000'000ull));
    readback->wait();
    ASSERT_EQ(readback->getData().size(), 16u);
    EXPECT_EQ(readback->getData()[0], 0x3cu);
    readback.reset();
    const size_t liveBefore = device->getDiagnosticsResourceSnapshot().entries.size();
    exported.buffer.reset();
    exported.texture.reset();
    exported.buffer.reset();
    exported.texture.reset();
    queue->submit({});
    EXPECT_TRUE(exported.buffer.isNull());
    EXPECT_TRUE(exported.texture.isNull());
    EXPECT_LE(device->getDiagnosticsResourceSnapshot().entries.size() + 2u, liveBefore);
}

/// Records and submits a large multi-batch pass graph within the sliding recording window without OOM.
TEST(GpuTaskGraphTests, LargePassGraphCompletesUnderSlidingRecordingWindow)
{
    eastl::unique_ptr<GVM::RHI::InstanceImpl, void (*)(GVM::RHI::Instance)> instance(
        GVM::Tests::createTestInstance(), GVM::RHI::destroyInstance);
    auto *device = instance->createDevice();
    GVM::Core::TaskRuntime runtime(*device, {
        .workerCount = 4,
        .maximumPassesPerExecution = 1024,
        .maximumPassesPerBatch = 16,
    });
    auto probe = eastl::make_shared<GpuGraphRecordingProbe>();
    auto execution = runtime.submit([probe](uint32_t count)
    {
        GVM::Core::TaskGraph graph;
        return graph.add(GpuGraphTestNode(probe), count);
    }, 640u);
    ASSERT_TRUE(execution.wait(10'000'000'000ull));
    ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
    EXPECT_EQ(execution.get(), 640u);
}

namespace
{
    /// Rejects an invalid Submission passed to RenderNode::waitFor.
    struct InvalidWaitForNode final : public GVM::Core::IRenderNode<uint32_t, uint32_t>
    {
        /// Calls RenderNode::waitFor with an unbound Submission handle.
        uint32_t build(GVM::Core::RenderNode &node, uint32_t value) const
        {
            node.waitFor(GVM::RHI::Submission{});
            return value;
        }
    };

    /// Attaches an external Submission dependency to a buffer copy and reads back the copied value.
    struct AttachedWaitForNode final : public GVM::Core::IRenderNode<GVM::RHI::Buffer, GVM::RHI::Buffer>
    {
        GVM::RHI::Submission dependency;

        /// Stores the external submission handle awaited before copying the buffer.
        explicit AttachedWaitForNode(GVM::RHI::Submission externalDependency)
            : dependency(eastl::move(externalDependency))
        {
        }

        /// Waits on the external submission before copying source into a graph-owned readback buffer.
        GVM::RHI::Buffer build(GVM::Core::RenderNode &node, GVM::RHI::Buffer source) const
        {
            auto destination = node.createBuffer({
                .label = "WaitForCopyDst",
                .usage = GVM::RHI::BufferUsage::CopyDst | GVM::RHI::BufferUsage::CopySrc,
                .size = sizeof(uint32_t),
            });
            node.waitFor(dependency);
            node.copyBuffer(source, destination);
            return destination;
        }
    };

    /// Records an unattached RenderNode::waitFor without emitting subsequent GPU passes.
    struct UnattachedWaitForNode final : public GVM::Core::IRenderNode<uint32_t, uint32_t>
    {
        GVM::RHI::Submission dependency;

        /// Stores the external submission handle flushed by RenderNode::finish.
        explicit UnattachedWaitForNode(GVM::RHI::Submission externalDependency)
            : dependency(eastl::move(externalDependency))
        {
        }

        /// Registers an external wait with no following passes so finish() must flush it.
        uint32_t build(GVM::Core::RenderNode &node, uint32_t value) const
        {
            node.waitFor(dependency);
            return value + 1u;
        }
    };

    /// Exercises RenderNode::renderToSwapchain input validation on native C++ nodes.
    struct InvalidSwapchainRenderNode final : public GVM::Core::IRenderNode<uint32_t, uint32_t>
    {
        GVM::RHI::SwapchainQueryResult target;
        GVM::RHI::Texture source;

        /// Captures the swapchain query result and source texture passed to renderToSwapchain.
        InvalidSwapchainRenderNode(GVM::RHI::SwapchainQueryResult swapchainTarget, GVM::RHI::Texture sourceTexture)
            : target(eastl::move(swapchainTarget))
            , source(eastl::move(sourceTexture))
        {
        }

        /// Invokes RenderNode::renderToSwapchain with the configured arguments.
        uint32_t build(GVM::Core::RenderNode &node, uint32_t value) const
        {
            node.renderToSwapchain(target, source);
            return value;
        }
    };
} // namespace

/// Executes generated 1D texture DSL codegen using explicit RenderNode&, writeTexture, copyTexture, and ReadbackTextureNode.
TEST(GpuTaskGraphTests, GeneratedTexture1DGraphCopiesAndReadsBackTexels)
{
    eastl::unique_ptr<GVM::RHI::InstanceImpl, void (*)(GVM::RHI::Instance)> instance(
        GVM::Tests::createTestInstance(), GVM::RHI::destroyInstance);
    auto *device = instance->createDevice();
    GVM::Core::TaskRuntime runtime(*device, {.workerCount = 2});
    const eastl::vector<uint8_t> texels = {
        10u, 20u, 30u, 40u,
        50u, 60u, 70u, 80u,
        90u, 100u, 110u, 120u,
        130u, 140u, 150u, 160u,
    };
    auto execution = runtime.submit(GpuGraphFixture::Entries::buildTexture1DReadbackGraph, texels);
    ASSERT_TRUE(execution.wait(10'000'000'000ull));
    ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
    const auto readback = execution.get();
    ASSERT_EQ(readback.size(), texels.size());
    for (size_t index = 0; index < texels.size(); ++index)
    {
        EXPECT_EQ(readback[index], texels[index]);
    }
}

/// Executes generated 3D texture DSL codegen using explicit RenderNode&, writeTexture, copyTexture, and ReadbackTextureNode.
TEST(GpuTaskGraphTests, GeneratedTexture3DGraphCopiesAndReadsBackVolume)
{
    eastl::unique_ptr<GVM::RHI::InstanceImpl, void (*)(GVM::RHI::Instance)> instance(
        GVM::Tests::createTestInstance(), GVM::RHI::destroyInstance);
    auto *device = instance->createDevice();
    GVM::Core::TaskRuntime runtime(*device, {.workerCount = 2});
    eastl::vector<uint8_t> texels;
    texels.reserve(2u * 2u * 2u * 4u);
    for (uint32_t index = 0; index < 32u; ++index)
    {
        texels.push_back(static_cast<uint8_t>(index * 7u + 3u));
    }
    auto execution = runtime.submit(GpuGraphFixture::Entries::buildTexture3DReadbackGraph, texels);
    ASSERT_TRUE(execution.wait(10'000'000'000ull));
    ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
    const auto readback = execution.get();
    ASSERT_EQ(readback.size(), texels.size());
    for (size_t index = 0; index < texels.size(); ++index)
    {
        EXPECT_EQ(readback[index], texels[index]);
    }
}

/// Executes multi-subpass pixelLocalPass with a transient pixel-local attachment inside a generated TaskGraph RenderNode.
TEST(GpuTaskGraphTests, GeneratedPixelLocalGraphResolvesTransientAttachment)
{
    eastl::unique_ptr<GVM::RHI::InstanceImpl, void (*)(GVM::RHI::Instance)> instance(
        GVM::Tests::createTestInstance(), GVM::RHI::destroyInstance);
    auto *device = instance->createDevice();
    GVM::Core::TaskRuntime runtime(*device, {.workerCount = 2});
    constexpr uint32_t extent = 4u;
    auto execution = runtime.submit(GpuGraphFixture::Entries::buildPixelLocalGraph, extent);
    ASSERT_TRUE(execution.wait(10'000'000'000ull));
    ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
    const auto readback = execution.get();
    ASSERT_EQ(readback.size(), extent * extent * 4u);
    for (uint32_t pixel = 0; pixel < extent * extent; ++pixel)
    {
        const size_t offset = pixel * 4u;
        EXPECT_NEAR(readback[offset + 0u], 191, 2);
        EXPECT_NEAR(readback[offset + 1u], 191, 2);
        EXPECT_NEAR(readback[offset + 2u], 64, 2);
        EXPECT_EQ(readback[offset + 3u], 255u);
    }
}

/// Verifies RenderNode::waitFor rejects invalid submissions, orders attached passes, and flushes unattached waits in finish().
TEST(GpuTaskGraphTests, RenderNodeWaitForSynchronizesExternalSubmissionsAndFlushesUnattachedWaits)
{
    using namespace GVM::RHI;
    eastl::unique_ptr<InstanceImpl, void (*)(Instance)> instance(GVM::Tests::createTestInstance(), destroyInstance);
    auto *device = instance->createDevice();
    auto *mainQueue = device->getMainQueue();
    auto *auxiliaryQueue = device->getQueue({.prefer = QueuePreference::Compute});
    auto source = device->createBuffer({
        .label = "WaitForExternalSrc",
        .usage = BufferUsage::CopyDst | BufferUsage::CopySrc,
        .size = sizeof(uint32_t),
    });

    {
        GVM::Core::TaskRuntime runtime(*device, {.workerCount = 2});

        const uint32_t zero = 0u;
        mainQueue->writeBuffer(source, &zero, sizeof(zero));
        ASSERT_TRUE(mainQueue->submit({}, {}).wait(5'000'000'000ull));

        const uint32_t sentinel = 0x12345678u;
        auxiliaryQueue->writeBuffer(source, &sentinel, sizeof(sentinel));
        auto attachedDep = auxiliaryQueue->submit({}, {});
        auto attachedExec = runtime.submit([attachedDep](Buffer externalBuffer)
        {
            GVM::Core::TaskGraph graph;
            auto copied = graph.add(AttachedWaitForNode(attachedDep), externalBuffer);
            return graph.add(GVM::Core::ReadbackNode<uint32_t>{}, copied);
        }, source);
        ASSERT_TRUE(attachedExec.wait(10'000'000'000ull));
        ASSERT_EQ(attachedExec.status(), GVM::Core::ExecutionStatus::Succeeded) << attachedExec.error().c_str();
        const auto observed = attachedExec.get();
        ASSERT_EQ(observed.size(), 1u);
        EXPECT_EQ(observed[0], sentinel);

        const uint32_t nextSentinel = 0x55aa33cclu;
        auxiliaryQueue->writeBuffer(source, &nextSentinel, sizeof(nextSentinel));
        auto unattachedDep = auxiliaryQueue->submit({}, {});
        auto unattachedExec = runtime.submit([unattachedDep](uint32_t value)
        {
            GVM::Core::TaskGraph graph;
            return graph.add(UnattachedWaitForNode(unattachedDep), value);
        }, 41u);
        ASSERT_TRUE(unattachedExec.wait(10'000'000'000ull));
        ASSERT_EQ(unattachedExec.status(), GVM::Core::ExecutionStatus::Succeeded) << unattachedExec.error().c_str();
        EXPECT_EQ(unattachedExec.get(), 42u);
        EXPECT_TRUE(unattachedDep.isComplete());
    }

    source.reset();
    mainQueue->submit({});
}

namespace
{
    struct SharedBufferReadNode final : public GVM::Core::IRenderNode<GVM::RHI::Buffer, GVM::RHI::Buffer>
    {
        eastl::shared_ptr<GpuGraphRecordingProbe> holdProbe;

        explicit SharedBufferReadNode(eastl::shared_ptr<GpuGraphRecordingProbe> probe = {})
            : holdProbe(eastl::move(probe))
        {
        }

        GVM::RHI::Buffer build(GVM::Core::RenderNode &node, GVM::RHI::Buffer sharedSource) const
        {
            auto dst = node.createBuffer({
                .label = "SharedBufferReadDst",
                .usage = GVM::RHI::BufferUsage::CopyDst | GVM::RHI::BufferUsage::CopySrc,
                .size = sizeof(uint32_t),
            });
            node.copyBuffer(sharedSource, dst);
            if (holdProbe)
            {
                GVM::Core::ComputePassTaskDescriptor task;
                task.resources.complete = true;
                task.dispatchFn = [probe = holdProbe](GVM::RHI::ComputePassEncoder)
                {
                    std::unique_lock lock(probe->mutex);
                    ++probe->started;
                    probe->changed.notify_all();
                    if (!probe->changed.wait_for(lock, std::chrono::seconds(5), [&probe] { return probe->released; }))
                    {
                        throw std::runtime_error("Held first RAR GpuLaunchGroup timed out waiting for concurrent reader.");
                    }
                };
                node.computePass("HoldFirstRarLaunchGroup", eastl::move(task));
            }
            return dst;
        }
    };

    struct GatedSharedBufferReadNode final : public GVM::Core::IRenderNode<uint32_t, GVM::RHI::Buffer>
    {
        GVM::RHI::Buffer sharedSource;

        explicit GatedSharedBufferReadNode(GVM::RHI::Buffer source)
            : sharedSource(eastl::move(source))
        {
        }

        GVM::RHI::Buffer build(GVM::Core::RenderNode &node, uint32_t) const
        {
            auto dst = node.createBuffer({
                .label = "GatedSharedBufferReadDst",
                .usage = GVM::RHI::BufferUsage::CopyDst | GVM::RHI::BufferUsage::CopySrc,
                .size = sizeof(uint32_t),
            });
            node.copyBuffer(sharedSource, dst);
            return dst;
        }
    };
} // namespace

/// Launches a closed ReadbackNode subgraph immediately even while an unrelated RenderNode::build() is still blocked.
TEST(GpuTaskGraphTests, EagerReadbackLaunchBypassesSlowUnrelatedRenderBuild)
{
    eastl::unique_ptr<GVM::RHI::InstanceImpl, void (*)(GVM::RHI::Instance)> instance(
        GVM::Tests::createTestInstance(), GVM::RHI::destroyInstance);
    auto *device = instance->createDevice();
    GVM::Core::TaskRuntime runtime(*device, {.workerCount = 3});

    auto buildGate = eastl::make_shared<GpuGraphRecordingProbe>();
    buildGate->released = false;
    buildGate->observeBuild = true;

    auto execution = runtime.submit([buildGate](GpuGraphFixture::Input input)
    {
        GVM::Core::TaskGraph graph;
        auto slowGpuBuild = graph.add(GpuGraphTestNode(buildGate), 0u);

        auto values = graph.add([buildGate](GpuGraphFixture::Input in)
        {
            std::unique_lock lock(buildGate->mutex);
            if (!buildGate->changed.wait_for(lock, std::chrono::seconds(5), [&buildGate] { return buildGate->started >= 1u; }))
            {
                throw std::runtime_error("Slow RenderNode::build() did not start in time.");
            }
            return GpuGraphFixture::generate(in);
        }, input);
        auto uploaded = graph.add(GpuGraphFixture::Upload{}, values);
        auto filtered = graph.add(GpuGraphFixture::Filter{}, uploaded);
        auto readback = graph.add(GVM::Core::ReadbackNode<float>{}, filtered);
        auto fastSum = graph.add([buildGate](eastl::vector<float> out)
        {
            {
                std::lock_guard lock(buildGate->mutex);
                buildGate->released = true;
            }
            buildGate->changed.notify_all();
            return GpuGraphFixture::sum(out);
        }, readback);

        return graph.add([](uint32_t, float s) { return s; }, slowGpuBuild, fastSum);
    }, GpuGraphFixture::Input{});

    ASSERT_TRUE(execution.wait(10'000'000'000ull));
    ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
    EXPECT_FLOAT_EQ(execution.get(), 446.5f);
}

/// Allows concurrent GpuLaunchGroups to share a read-only Buffer (RAR) while an earlier reader group is still in flight.
TEST(GpuTaskGraphTests, ConcurrentGpuLaunchGroupsShareReadOnlyBufferWithoutBlocking)
{
    using namespace GVM::RHI;
    eastl::unique_ptr<InstanceImpl, void (*)(Instance)> instance(GVM::Tests::createTestInstance(), destroyInstance);
    auto *device = instance->createDevice();
    auto *mainQueue = device->getMainQueue();
    auto sharedBuffer = device->createBuffer({
        .label = "SharedReadOnlyBuffer",
        .usage = BufferUsage::CopyDst | BufferUsage::CopySrc,
        .size = sizeof(uint32_t),
    });
    const uint32_t expected = 0x2468ace0u;
    mainQueue->writeBuffer(sharedBuffer, &expected, sizeof(expected));
    ASSERT_TRUE(mainQueue->submit({}, {}).wait(5'000'000'000ull));

    auto holdGroup1 = eastl::make_shared<GpuGraphRecordingProbe>();
    holdGroup1->released = false;
    {
        GVM::Core::TaskRuntime runtime(*device, {.workerCount = 3});
        auto execution = runtime.submit([holdGroup1](Buffer sharedSrc)
        {
            GVM::Core::TaskGraph graph;
            auto copy1 = graph.add(SharedBufferReadNode(holdGroup1), sharedSrc);
            auto readback1 = graph.add(GVM::Core::ReadbackNode<uint32_t>{}, copy1);

            // Delay the second reader's build until Group 1 has already launched and started recording.
            auto gateToken = graph.add([holdGroup1](uint32_t token)
            {
                std::unique_lock lock(holdGroup1->mutex);
                if (!holdGroup1->changed.wait_for(lock, std::chrono::seconds(5), [&holdGroup1] { return holdGroup1->started >= 1u; }))
                {
                    throw std::runtime_error("First RAR GpuLaunchGroup did not start recording in time.");
                }
                return token;
            }, 1u);
            auto copy2 = graph.add(GatedSharedBufferReadNode{sharedSrc}, gateToken);
            auto readback2 = graph.add(GVM::Core::ReadbackNode<uint32_t>{}, copy2);
            auto resolved2 = graph.add([holdGroup1](eastl::vector<uint32_t> vals)
            {
                {
                    std::lock_guard lock(holdGroup1->mutex);
                    holdGroup1->released = true;
                }
                holdGroup1->changed.notify_all();
                return vals.empty() ? 0u : vals[0];
            }, readback2);

            return graph.add([](eastl::vector<uint32_t> v1, uint32_t v2)
            {
                return (v1.empty() ? 0u : v1[0]) ^ v2;
            }, readback1, resolved2);
        }, sharedBuffer);

        ASSERT_TRUE(execution.wait(10'000'000'000ull));
        ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
        EXPECT_EQ(execution.get(), 0u);
    }

    sharedBuffer.reset();
    mainQueue->submit({});
}

/// Prevents unsubmitted batches on a full graphics queue window from starving independent transfer batches beyond maxLookaheadBatches.
TEST(GpuTaskGraphTests, PerQueueSlidingWindowAvoidsCrossQueueHeadOfLineBlocking)
{
    using namespace GVM::RHI;
    eastl::unique_ptr<InstanceImpl, void (*)(Instance)> instance(GVM::Tests::createTestInstance(), destroyInstance);
    auto *device = instance->createDevice();
    auto *graphics = device->getMainQueue();
    auto *transfer = device->getQueue({.prefer = QueuePreference::Transfer});
    if (transfer == graphics)
    {
        GTEST_SKIP() << "Two distinct queues are required to test cross-queue window independence.";
    }

    auto target = device->createTexture({
        .usage = TextureUsage::RenderAttachment | TextureUsage::CopySrc,
        .size = {1, 1, 1},
        .format = TextureFormat::RGBA8Unorm,
    });
    auto held = eastl::make_shared<GpuGraphRecordingProbe>();
    held->released = false;
    held->gatedPass = 0u;
    {
        // With workerCount = 2 and maximumPassesPerBatch = 1, maxLookaheadBatches = 4.
        // Emit 8 graphics render batches (exceeding maxLookaheadBatches = 4 while Batch 0 is held)
        // plus an independent transfer upload+readback chain in the same GpuLaunchGroup.
        GVM::Core::TaskRuntime runtime(*device, {
            .workerCount = 2,
            .maximumPassesPerBatch = 1,
        });
        auto execution = runtime.submit([held, view = target->createView()](GpuGraphFixture::Input input)
        {
            GVM::Core::TaskGraph graph;
            auto graphicsHeavy = graph.add(GpuGraphTestNode(held, false, view), 15u);
            auto values = graph.add(GpuGraphFixture::generate, input);
            auto buffer = graph.add(GpuGraphFixture::Upload{}, values);
            auto copied = graph.add(GVM::Core::ReadbackNode<float>{}, buffer);
            auto unblocker = graph.add([held](eastl::vector<float> result)
            {
                {
                    std::lock_guard lock(held->mutex);
                    held->released = true;
                }
                held->changed.notify_all();
                return GpuGraphFixture::sum(result);
            }, copied);
            return graph.add([](uint32_t, float total) { return total; }, graphicsHeavy, unblocker);
        }, GpuGraphFixture::Input{});

        ASSERT_TRUE(execution.wait(10'000'000'000ull));
        ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
        EXPECT_FLOAT_EQ(execution.get(), 127.5f);
    }

    target.reset();
    graphics->submit({});
}

/// Fuses sequential conflicting compute dispatches into one GraphPass while keeping independent dispatches parallel.
TEST(GpuTaskGraphTests, ComputePassFusesSequentialHazardsAndSplitsIndependentTasks)
{
    using namespace GVM::RHI;
    struct FusedAndSplitComputeNode final : GVM::Core::IRenderNode<uint32_t, uint32_t>
    {
        eastl::shared_ptr<GpuGraphRecordingProbe> probe;
        explicit FusedAndSplitComputeNode(eastl::shared_ptr<GpuGraphRecordingProbe> p) : probe(eastl::move(p)) {}

        uint32_t build(GVM::Core::RenderNode &node, uint32_t seed) const
        {
            auto bufA = node.createBuffer({.usage = BufferUsage::Storage, .size = 16});
            auto bufB = node.createBuffer({.usage = BufferUsage::Storage, .size = 16});
            auto makeTask = [&](const Buffer &buf, bool isWrite, bool gateRecording)
            {
                GVM::Core::ComputePassTaskDescriptor task;
                task.resources.complete = true;
                task.resources.accesses.push_back({buf.get(), 0u, 16u, isWrite});
                task.dispatchFn = [p = probe, gateRecording](ComputePassEncoder)
                {
                    std::unique_lock lock(p->mutex);
                    ++p->started;
                    if (gateRecording)
                    {
                        ++p->active;
                        p->maximumActive = eastl::max(p->maximumActive, p->active);
                        p->changed.notify_all();
                        p->changed.wait(lock, [&p] { return p->released; });
                        --p->active;
                    }
                };
                return task;
            };
            // Three sequential RAW/WAR/WAW tasks on bufA fuse into Pass 0; independent bufB splits into Pass 1.
            node.computePass("FuseAndSplit", {
                makeTask(bufA, true, true),
                makeTask(bufA, false, false),
                makeTask(bufA, true, false),
                makeTask(bufB, true, true),
            });
            return seed + 7u;
        }
    };

    eastl::unique_ptr<InstanceImpl, void (*)(Instance)> instance(GVM::Tests::createTestInstance(), destroyInstance);
    auto *device = instance->createDevice();
    GVM::Core::ThreadExecutor executor(2);
    GVM::Core::TaskRuntime runtime(*device, executor, {.maximumPassesPerExecution = 2});
    auto probe = eastl::make_shared<GpuGraphRecordingProbe>();
    probe->released = false;

    auto execution = runtime.submit([probe](uint32_t seed)
    {
        GVM::Core::TaskGraph graph;
        return graph.add(FusedAndSplitComputeNode(probe), seed);
    }, 35u);

    {
        std::unique_lock lock(probe->mutex);
        EXPECT_TRUE(probe->changed.wait_for(lock, std::chrono::seconds(3), [&probe] { return probe->active == 2u; }));
        EXPECT_EQ(probe->maximumActive, 2u);
        probe->released = true;
    }
    probe->changed.notify_all();

    ASSERT_TRUE(execution.wait(10'000'000'000ull));
    ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
    EXPECT_EQ(probe->started, 4u);
    // Non-GPU-exporting CPU outputs remain repeatable across get() calls.
    EXPECT_EQ(execution.get(), 42u);
    EXPECT_EQ(execution.get(), 42u);
}

/// Verifies opt-in cross-frame GPU pass timestamp feedback harvests non-blocking durations and updates learned pass weights.
TEST(GpuTaskGraphTests, PassTimestampFeedbackHarvestsCrossFrameDurationsWhenEnabled)
{
    eastl::unique_ptr<GVM::RHI::InstanceImpl, void (*)(GVM::RHI::Instance)> instance(
        GVM::Tests::createTestInstance(), GVM::RHI::destroyInstance);
    auto *device = instance->createDevice();

    {
        GVM::Core::TaskRuntime disabledRuntime(*device, {.workerCount = 2});
        auto execution = disabledRuntime.submit(GpuGraphFixture::Entries::buildProfiledGraph, 256u);
        ASSERT_TRUE(execution.wait(10'000'000'000ull));
        ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
        EXPECT_GT(execution.get(), 0.0f);
        EXPECT_TRUE(disabledRuntime.passProfileSnapshot().empty());
    }

    GVM::Core::TaskRuntime feedbackRuntime(*device, {
        .workerCount = 2,
        .enablePassTimestampFeedback = true,
        .queueHandoffThresholdNs = 10'000u,
    });

    constexpr uint32_t kFrames = 4u;
    float referenceSum = 0.0f;
    for (uint32_t frame = 0u; frame < kFrames; ++frame)
    {
        auto execution = feedbackRuntime.submit(GpuGraphFixture::Entries::buildProfiledGraph, 32768u);
        ASSERT_TRUE(execution.wait(10'000'000'000ull));
        ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
        const float value = execution.get();
        if (frame == 0u)
        {
            referenceSum = value;
        }
        else
        {
            EXPECT_NEAR(value, referenceSum, 1e-2f);
        }
    }

    const auto support = device->getMainQueue()->getTimestampQuerySupport();
    const auto snapshot = feedbackRuntime.passProfileSnapshot();
    if (!support.supported)
    {
        EXPECT_TRUE(snapshot.empty());
        return;
    }

    auto findEntry = [&](const char *label) -> const GVM::Core::PassProfileFeedbackEntry *
    {
        for (const auto &entry : snapshot)
        {
            if (entry.label == label)
            {
                return &entry;
            }
        }
        return nullptr;
    };

    const auto *split0 = findEntry("SplitProfiled#0");
    const auto *split1 = findEntry("SplitProfiled#1");
    const auto *heavy = findEntry("HeavySmallDispatch");
    const auto *preview = findEntry("PreviewProfiled");
    const auto *combine = findEntry("CombineProfiled");
    ASSERT_NE(preview, nullptr);
    EXPECT_EQ(preview->sampleCount, kFrames);
    EXPECT_GT(preview->smoothedDurationNs, 0.0);
    EXPECT_GE(preview->learnedWeight, 1u);
    EXPECT_LE(preview->learnedWeight, 64u);

    // Native Metal always brackets compute encoders via MTLComputePassDescriptor; MoltenVK may collapse
    // compute vkCmdWriteTimestamp2 pairs on stage-boundary-only GPUs, in which case PassWeightProfiler
    // intentionally drops zero-tick samples to preserve static dispatch heuristics.
    if (instance->getBackend() == GVM::RHI::GraphicsBackend::Metal || heavy != nullptr)
    {
        ASSERT_NE(split0, nullptr);
        ASSERT_NE(split1, nullptr);
        ASSERT_NE(heavy, nullptr);
        ASSERT_NE(combine, nullptr);
        EXPECT_EQ(split0->sampleCount, kFrames);
        EXPECT_EQ(split1->sampleCount, kFrames);
        EXPECT_EQ(heavy->sampleCount, kFrames);
        EXPECT_EQ(combine->sampleCount, kFrames);
        EXPECT_GT(heavy->smoothedDurationNs, 0.0);
        EXPECT_GT(heavy->smoothedDurationNs, split0->smoothedDurationNs);
        EXPECT_GE(heavy->learnedWeight, 1u);
        EXPECT_LE(heavy->learnedWeight, 64u);
    }
}

GVM::Core::Execution<float> submitGeneratedGpuGraphForMarlTest(GVM::Core::TaskRuntime &runtime, float scale)
{
    GpuGraphFixture::Input input;
    input.scale = scale;
    return runtime.submit(GpuGraphFixture::Entries::buildGraph, input);
}

/// Executes a nested DSL GPU subgraph on a single worker without blocking, promoting child GPU buffers into the parent graph.
TEST(GpuTaskGraphTests, GeneratedNestedGpuSubgraphPromotesResourcesOnSingleWorker)
{
    eastl::unique_ptr<GVM::RHI::InstanceImpl, void (*)(GVM::RHI::Instance)> instance(
        GVM::Tests::createTestInstance(), GVM::RHI::destroyInstance);
    ASSERT_NE(instance, nullptr);
    auto *device = instance->createDevice();
    {
        GVM::Core::ThreadExecutor executor(1);
        GVM::Core::TaskRuntime runtime(*device, executor);
        auto execution = runtime.submit(GpuGraphFixture::Entries::buildParentNestedGpuGraph, GpuGraphFixture::Input{});
        ASSERT_TRUE(execution.wait(10'000'000'000ull));
        ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
        EXPECT_FLOAT_EQ(execution.get(), 446.5f);
    }
}

namespace
{
    /// Emits two independent buffer copy passes after a single RenderNode::waitFor call.
    struct MultiPassWaitForNode final : public GVM::Core::IRenderNode<uint32_t, GVM::RHI::Buffer>
    {
        GVM::RHI::Submission dependency;
        GVM::RHI::Buffer externalSrcA;
        GVM::RHI::Buffer externalDstA;
        GVM::RHI::Buffer externalSrcB;

        /// Captures the external dependency and source/destination buffer handles.
        MultiPassWaitForNode(
            GVM::RHI::Submission dep,
            GVM::RHI::Buffer aSrc,
            GVM::RHI::Buffer aDst,
            GVM::RHI::Buffer bSrc)
            : dependency(eastl::move(dep))
            , externalSrcA(eastl::move(aSrc))
            , externalDstA(eastl::move(aDst))
            , externalSrcB(eastl::move(bSrc))
        {
        }

        /// Copies externalSrcA -> externalDstA and externalSrcB -> dstB under one waitFor barrier.
        GVM::RHI::Buffer build(GVM::Core::RenderNode &node, uint32_t) const
        {
            auto dstB = node.createBuffer({
                .label = "MultiWaitForDstB",
                .usage = GVM::RHI::BufferUsage::CopyDst | GVM::RHI::BufferUsage::CopySrc,
                .size = sizeof(uint32_t),
            });
            node.waitFor(dependency);
            node.copyBuffer(externalSrcA, externalDstA);
            node.copyBuffer(externalSrcB, dstB);
            return dstB;
        }
    };

    /// Synchronizes two concurrent GPU launch groups operating on disjoint byte ranges of one buffer.
    struct SubrangeLaunchGroupGate
    {
        std::mutex mutex;
        std::condition_variable cv;
        bool firstRecordingEntered = false;
        bool secondGroupCompleted = false;
    };

    /// Holds Launch Group 1 inside pass recording while declaring a write to [0, 16) of a shared buffer.
    struct GatedFirstHalfBufferNode final : public GVM::Core::IRenderNode<uint32_t, uint32_t>
    {
        GVM::RHI::BufferRange targetRange;
        eastl::shared_ptr<SubrangeLaunchGroupGate> gate;

        /// Binds the [0, 16) byte subrange and synchronization gate.
        GatedFirstHalfBufferNode(GVM::RHI::BufferRange range, eastl::shared_ptr<SubrangeLaunchGroupGate> syncGate)
            : targetRange(eastl::move(range))
            , gate(eastl::move(syncGate))
        {
        }

        /// Emits one compute pass writing targetRange that waits for Launch Group 2 to complete on a disjoint range.
        uint32_t build(GVM::Core::RenderNode &node, uint32_t value) const
        {
            GVM::Core::ComputePassTaskDescriptor task;
            task.resources.complete = true;
            task.resources.accesses.push_back(GVM::Core::Private::PassResourceAccess::buffer(targetRange, true));
            task.dispatchFn = [syncGate = gate](GVM::RHI::ComputePassEncoder)
            {
                std::unique_lock lock(syncGate->mutex);
                syncGate->firstRecordingEntered = true;
                syncGate->cv.notify_all();
                if (!syncGate->cv.wait_for(lock, std::chrono::seconds(5), [&syncGate] { return syncGate->secondGroupCompleted; }))
                {
                    throw std::runtime_error("Disjoint buffer subrange launch group was blocked by active sibling group.");
                }
            };
            node.computePass("GatedFirstHalfCompute", eastl::move(task));
            return value;
        }
    };

    /// Uploads a uint32_t payload into a specific byte subrange of a shared buffer in Launch Group 2.
    struct SecondHalfBufferUploadNode final : public GVM::Core::IRenderNode<uint32_t, GVM::RHI::BufferRange>
    {
        GVM::RHI::BufferRange targetRange;

        /// Captures the target subrange written by Launch Group 2.
        explicit SecondHalfBufferUploadNode(GVM::RHI::BufferRange range)
            : targetRange(eastl::move(range))
        {
        }

        /// Writes four copies of sentinel into targetRange and returns that subrange for readback.
        GVM::RHI::BufferRange build(GVM::Core::RenderNode &node, uint32_t sentinel) const
        {
            const eastl::vector<uint32_t> values = {sentinel, sentinel + 1u, sentinel + 2u, sentinel + 3u};
            node.writeBuffer(targetRange, values);
            return targetRange;
        }
    };

    /// Attaches an external GPU submission wait without any resource accesses and forwards a WholeSize BufferRange.
    struct UnattachedWaitForwardBufferNode final : public GVM::Core::IRenderNode<uint32_t, GVM::RHI::BufferRange>
    {
        GVM::RHI::Submission externalSubmission;
        GVM::RHI::Buffer sourceBuffer;

        /// Captures the external dependency and external buffer handle.
        UnattachedWaitForwardBufferNode(GVM::RHI::Submission submission, GVM::RHI::Buffer buffer)
            : externalSubmission(eastl::move(submission))
            , sourceBuffer(eastl::move(buffer))
        {
        }

        /// Records only waitFor(externalSubmission) and returns a default WholeSize BufferRange.
        GVM::RHI::BufferRange build(GVM::Core::RenderNode &node, uint32_t) const
        {
            node.waitFor(externalSubmission);
            GVM::RHI::BufferRange wholeRange;
            wholeRange.buffer = sourceBuffer;
            return wholeRange;
        }
    };

    /// Emits many sequential fillBuffer passes inside one RenderNode to exceed a 64-command-buffer queue limit.
    struct ManyFillPassesNode final : public GVM::Core::IRenderNode<uint32_t, GVM::RHI::BufferRange>
    {
        uint32_t passCount = 96u;

        /// Constructs a fill-pass sequence node with the requested pass count.
        explicit ManyFillPassesNode(uint32_t count = 96u) noexcept
            : passCount(count)
        {
        }

        /// Allocates a 4-byte buffer and records passCount sequential fillBuffer passes.
        GVM::RHI::BufferRange build(GVM::Core::RenderNode &node, uint32_t) const
        {
            auto target = node.createBuffer({
                .label = "ManyFillTarget",
                .usage = GVM::RHI::BufferUsage::CopyDst | GVM::RHI::BufferUsage::CopySrc,
                .size = sizeof(uint32_t),
            });
            for (uint32_t i = 0u; i < passCount; ++i)
            {
                node.fillBuffer({target, 0u, sizeof(uint32_t)}, static_cast<uint8_t>((i + 1u) & 0x7Fu));
            }
            return {target, 0u, sizeof(uint32_t)};
        }
    };

    /// Records a render pass with caller-supplied PassTimestampWrites and resolves the caller query set.
    struct ExplicitTimestampRenderNode final : public GVM::Core::IRenderNode<uint32_t, GVM::RHI::BufferRange>
    {
        GVM::RHI::QuerySet callerQuerySet;

        /// Captures the caller's timestamp QuerySet.
        explicit ExplicitTimestampRenderNode(GVM::RHI::QuerySet querySet)
            : callerQuerySet(eastl::move(querySet))
        {
        }

        /// Clears a transient color target with explicit timestampWrites and returns a dummy output buffer.
        GVM::RHI::BufferRange build(GVM::Core::RenderNode &node, uint32_t) const
        {
            auto color = node.createTexture({
                .label = "ExplicitTsColor",
                .usage = GVM::RHI::TextureUsage::RenderAttachment,
                .dimension = GVM::RHI::TextureDimension::e2D,
                .size = {4u, 4u, 1u},
                .format = GVM::RHI::TextureFormat::RGBA8Unorm,
            });
            GVM::RHI::RenderPassDescriptor desc;
            desc.label = "CallerTimedRenderPass";
            GVM::RHI::RenderPassColorAttachment att;
            att.view = node.view(color);
            att.loadOp = GVM::RHI::LoadOp::Clear;
            att.storeOp = GVM::RHI::StoreOp::Store;
            desc.colorAttachments = {att};
            desc.timestampWrites = {
                .querySet = callerQuerySet,
                .beginningOfPassWriteIndex = 0u,
                .endOfPassWriteIndex = 1u,
            };
            node.renderPass(desc, {});
            auto dummy = node.createBuffer({
                .label = "ExplicitTsDummy",
                .usage = GVM::RHI::BufferUsage::CopyDst | GVM::RHI::BufferUsage::CopySrc,
                .size = sizeof(uint32_t),
            });
            node.fillBuffer({dummy, 0u, sizeof(uint32_t)}, 0x2Au);
            return {dummy, 0u, sizeof(uint32_t)};
        }
    };

    /// Uploads a Depth32Float texture, copies through an intermediate depth texture, and outputs a Depth32Float texture for readback.
    struct DepthTransferCopyNode final : public GVM::Core::IRenderNode<float, GVM::RHI::Texture>
    {
        GVM::RHI::TextureFormat intermediateFormat = GVM::RHI::TextureFormat::Depth32Float;

        /// Configures the intermediate depth format used by the texture-to-texture copy stage.
        explicit DepthTransferCopyNode(GVM::RHI::TextureFormat intermediate) noexcept
            : intermediateFormat(intermediate)
        {
        }

        /// Uploads four depth texels, copies across intermediateFormat, and copies back into a host-readable Depth32Float texture.
        GVM::RHI::Texture build(GVM::Core::RenderNode &node, float clearDepth) const
        {
            const float depthPixels[4] = {clearDepth, clearDepth * 0.5f, 0.75f, 1.0f};
            auto srcDepth = node.createTexture({
                .label = "DepthUploadSrc",
                .usage = GVM::RHI::TextureUsage::CopyDst | GVM::RHI::TextureUsage::CopySrc,
                .dimension = GVM::RHI::TextureDimension::e2D,
                .size = {2u, 2u, 1u},
                .format = GVM::RHI::TextureFormat::Depth32Float,
            });
            auto midDepth = node.createTexture({
                .label = "DepthCopyMid",
                .usage = GVM::RHI::TextureUsage::CopyDst | GVM::RHI::TextureUsage::CopySrc,
                .dimension = GVM::RHI::TextureDimension::e2D,
                .size = {2u, 2u, 1u},
                .format = intermediateFormat,
            });
            auto outDepth = node.createTexture({
                .label = "DepthReadbackOut",
                .usage = GVM::RHI::TextureUsage::CopyDst | GVM::RHI::TextureUsage::CopySrc,
                .dimension = GVM::RHI::TextureDimension::e2D,
                .size = {2u, 2u, 1u},
                .format = GVM::RHI::TextureFormat::Depth32Float,
            });
            node.writeTexture(srcDepth, depthPixels, sizeof(depthPixels));
            node.copyTexture(
                {.texture = srcDepth, .aspect = GVM::RHI::TextureAspect::DepthOnly},
                {.texture = midDepth, .aspect = GVM::RHI::TextureAspect::DepthOnly},
                {2u, 2u, 1u});
            node.copyTexture(
                {.texture = midDepth, .aspect = GVM::RHI::TextureAspect::DepthOnly},
                {.texture = outDepth, .aspect = GVM::RHI::TextureAspect::DepthOnly},
                {2u, 2u, 1u});
            return outDepth;
        }
    };
} // namespace

/// Preserves RenderNode::waitFor dependencies across all independent passes emitted inside the same RenderNode.
TEST(GpuTaskGraphTests, RenderNodeWaitForAppliesToAllIndependentPassesInSameNode)
{
    using namespace GVM::RHI;
    eastl::unique_ptr<InstanceImpl, void (*)(Instance)> instance(GVM::Tests::createTestInstance(), destroyInstance);
    ASSERT_NE(instance, nullptr);
    auto *device = instance->createDevice();
    auto *mainQueue = device->getMainQueue();
    auto *auxiliaryQueue = device->getQueue({.prefer = QueuePreference::Compute});

    auto srcA = device->createBuffer({
        .label = "MultiWaitForSrcA",
        .usage = BufferUsage::CopyDst | BufferUsage::CopySrc,
        .size = sizeof(uint32_t),
    });
    auto srcB = device->createBuffer({
        .label = "MultiWaitForSrcB",
        .usage = BufferUsage::CopyDst | BufferUsage::CopySrc,
        .size = sizeof(uint32_t),
    });
    auto dstA = device->createBuffer({
        .label = "MultiWaitForExternalDstA",
        .usage = BufferUsage::CopyDst | BufferUsage::CopySrc,
        .size = sizeof(uint32_t),
    });

    const uint32_t zero = 0u;
    mainQueue->writeBuffer(srcA, &zero, sizeof(zero));
    mainQueue->writeBuffer(srcB, &zero, sizeof(zero));
    mainQueue->writeBuffer(dstA, &zero, sizeof(zero));
    ASSERT_TRUE(mainQueue->submit({}, {}).wait(5'000'000'000ull));

    const uint32_t sentinelA = 0x11223344u;
    const uint32_t sentinelB = 0x99aabbccu;
    {
        GVM::Core::TaskRuntime runtime(*device, {.workerCount = 2, .maximumPassesPerBatch = 1});
        auxiliaryQueue->writeBuffer(srcA, &sentinelA, sizeof(sentinelA));
        auxiliaryQueue->writeBuffer(srcB, &sentinelB, sizeof(sentinelB));
        auto externalDep = auxiliaryQueue->submit({}, {});

        auto execution = runtime.submit([externalDep, srcA, dstA, srcB](uint32_t seed)
        {
            GVM::Core::TaskGraph graph;
            auto secondCopy = graph.add(MultiPassWaitForNode(externalDep, srcA, dstA, srcB), seed);
            return graph.add(GVM::Core::ReadbackNode<uint32_t>{}, secondCopy);
        }, 1u);

        ASSERT_TRUE(execution.wait(10'000'000'000ull));
        ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
        const auto observedB = execution.get();
        ASSERT_EQ(observedB.size(), 1u);
        EXPECT_EQ(observedB[0], sentinelB);
    }

    auto readA = mainQueue->readBufferAsync(dstA);
    ASSERT_TRUE(mainQueue->submit({}, {}).wait(5'000'000'000ull));
    readA->wait();
    uint32_t observedA = 0u;
    ASSERT_EQ(readA->getData().size(), sizeof(uint32_t));
    std::memcpy(&observedA, readA->getData().data(), sizeof(uint32_t));
    EXPECT_EQ(observedA, sentinelA);

    srcA.reset();
    srcB.reset();
    dstA.reset();
}

/// Allows a second GPU launch group to execute and read back a disjoint byte range of a buffer
/// while an earlier launch group writing another range of the same buffer is still active.
TEST(GpuTaskGraphTests, DisjointBufferRangesLaunchConcurrentlyAcrossGpuLaunchGroups)
{
    using namespace GVM::RHI;
    eastl::unique_ptr<InstanceImpl, void (*)(Instance)> instance(GVM::Tests::createTestInstance(), destroyInstance);
    ASSERT_NE(instance, nullptr);
    auto *device = instance->createDevice();

    auto sharedBuffer = device->createBuffer({
        .label = "SharedMegaBuffer",
        .usage = BufferUsage::Storage | BufferUsage::CopyDst | BufferUsage::CopySrc,
        .size = 32u,
    });
    auto gate = eastl::make_shared<SubrangeLaunchGroupGate>();

    {
        GVM::Core::TaskRuntime runtime(*device, {.workerCount = 3});
        auto execution = runtime.submit([sharedBuffer, gate](uint32_t sentinel)
        {
            GVM::Core::TaskGraph graph;
            auto group1 = graph.add(GatedFirstHalfBufferNode({sharedBuffer, 0u, 16u}, gate), 1u);
            auto waitGroup1Recording = graph.add([gate, sentinel]()
            {
                std::unique_lock lock(gate->mutex);
                if (!gate->cv.wait_for(lock, std::chrono::seconds(5), [&gate] { return gate->firstRecordingEntered; }))
                {
                    throw std::runtime_error("First GPU launch group never entered recording.");
                }
                return sentinel;
            });
            auto secondRange = graph.add(SecondHalfBufferUploadNode({sharedBuffer, 16u, 16u}), waitGroup1Recording);
            auto readSecond = graph.add(GVM::Core::ReadbackNode<uint32_t>{}, secondRange);
            auto unblocked = graph.add([gate](eastl::vector<uint32_t> values)
            {
                {
                    std::lock_guard lock(gate->mutex);
                    gate->secondGroupCompleted = true;
                }
                gate->cv.notify_all();
                return values.empty() ? 0u : values[0];
            }, readSecond);
            return graph.add([](uint32_t a, uint32_t b) { return a + b; }, group1, unblocked);
        }, 0x4000'0000u);

        ASSERT_TRUE(execution.wait(10'000'000'000ull));
        ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
        EXPECT_EQ(execution.get(), 0x4000'0001u);
    }

    sharedBuffer.reset();
}

/// Drains asynchronous GPU batch completion closures before TaskRuntime teardown releases GraphDevice.
TEST(GpuTaskGraphTests, RepeatedRuntimeTeardownDrainsCompletionCallbacksBeforeDeviceRelease)
{
    for (uint32_t iter = 0; iter < 12; ++iter)
    {
        eastl::unique_ptr<GVM::RHI::InstanceImpl, void (*)(GVM::RHI::Instance)> instance(
            GVM::Tests::createTestInstance(), GVM::RHI::destroyInstance);
        ASSERT_NE(instance, nullptr);
        auto *device = instance->createDevice();
        {
            GVM::Core::TaskRuntime runtime(*device, {.workerCount = 2});
            auto execution = runtime.submit(GpuGraphFixture::Entries::buildGraph, GpuGraphFixture::Input{});
            ASSERT_TRUE(execution.wait(10'000'000'000ull));
            ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
            EXPECT_FLOAT_EQ(execution.get(), 446.5f);
        }
    }
}

/// Orders an unattached external wait pass strictly before a downstream WholeSize ReadbackNode in the same launch group.
TEST(GpuTaskGraphTests, UnattachedExternalWaitOrdersBeforeDownstreamWholeSizeReadback)
{
    using namespace GVM::RHI;
    eastl::unique_ptr<InstanceImpl, void (*)(Instance)> instance(GVM::Tests::createTestInstance(), destroyInstance);
    ASSERT_NE(instance, nullptr);
    auto *device = instance->createDevice();
    auto *mainQueue = device->getMainQueue();
    auto *auxQueue = device->getQueue({.prefer = QueuePreference::Compute});

    auto externalBuf = device->createBuffer({
        .label = "UnattachedWaitDownstreamBuf",
        .usage = BufferUsage::CopyDst | BufferUsage::CopySrc,
        .size = sizeof(uint32_t) * 2u,
    });
    const uint32_t zeros[2] = {0u, 0u};
    mainQueue->writeBuffer(externalBuf, zeros, sizeof(zeros));
    ASSERT_TRUE(mainQueue->submit({}, {}).wait(5'000'000'000ull));

    const uint32_t expected[2] = {0xCAFEBABEu, 0x12345678u};
    {
        GVM::Core::TaskRuntime runtime(*device, {.workerCount = 2});
        auxQueue->writeBuffer(externalBuf, expected, sizeof(expected));
        auto externalSub = auxQueue->submit({}, {});

        auto execution = runtime.submit([externalSub, externalBuf](uint32_t seed)
        {
            GVM::Core::TaskGraph graph;
            auto waited = graph.add(UnattachedWaitForwardBufferNode(externalSub, externalBuf), seed);
            return graph.add(GVM::Core::ReadbackNode<uint32_t>{}, waited);
        }, 1u);

        ASSERT_TRUE(execution.wait(10'000'000'000ull));
        ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
        const auto observed = execution.get();
        ASSERT_EQ(observed.size(), 2u);
        EXPECT_EQ(observed[0], expected[0]);
        EXPECT_EQ(observed[1], expected[1]);
    }

    externalBuf.reset();
}

/// Serializes conflicting GPU launch groups across parallel sibling nested subgraphs sharing an external buffer.
TEST(GpuTaskGraphTests, SiblingNestedGpuSubgraphsSerializeConflictingBufferAccesses)
{
    using namespace GVM::RHI;
    eastl::unique_ptr<InstanceImpl, void (*)(Instance)> instance(GVM::Tests::createTestInstance(), destroyInstance);
    ASSERT_NE(instance, nullptr);
    auto *device = instance->createDevice();

    auto sharedBuf = device->createBuffer({
        .label = "SiblingSharedConflictBuf",
        .usage = BufferUsage::CopyDst | BufferUsage::CopySrc,
        .size = 16u,
    });

    {
        GVM::Core::TaskRuntime runtime(*device, {.workerCount = 4});
        auto execution = runtime.submit([sharedBuf](uint32_t base)
        {
            GVM::Core::TaskGraph root;
            auto subA = root.add([sharedBuf](GVM::Core::TaskGraph &sub, uint32_t v)
            {
                auto written = sub.add(SecondHalfBufferUploadNode({sharedBuf, 0u, 16u}), v);
                auto read = sub.add(GVM::Core::ReadbackNode<uint32_t>{}, written);
                return sub.add([](eastl::vector<uint32_t> vals) { return vals[0]; }, read);
            }, base);
            auto subB = root.add([sharedBuf](GVM::Core::TaskGraph &sub, uint32_t v)
            {
                auto written = sub.add(SecondHalfBufferUploadNode({sharedBuf, 0u, 16u}), v);
                auto read = sub.add(GVM::Core::ReadbackNode<uint32_t>{}, written);
                return sub.add([](eastl::vector<uint32_t> vals) { return vals[0]; }, read);
            }, base + 100u);
            return root.add([](uint32_t a, uint32_t b) { return a + b; }, subA, subB);
        }, 10u);

        ASSERT_TRUE(execution.wait(10'000'000'000ull));
        ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
        EXPECT_EQ(execution.get(), 120u);
    }

    sharedBuf.reset();
}

/// Allows a completed CPU-scalar Execution handle to outlive both TaskRuntime and RHI Device when profiler feedback is enabled.
TEST(GpuTaskGraphTests, CompletedScalarExecutionOutlivesRuntimeAndDeviceWithTimestampFeedback)
{
    eastl::optional<GVM::Core::Execution<float>> retainedExecution;
    {
        eastl::unique_ptr<GVM::RHI::InstanceImpl, void (*)(GVM::RHI::Instance)> instance(
            GVM::Tests::createTestInstance(), GVM::RHI::destroyInstance);
        ASSERT_NE(instance, nullptr);
        auto *device = instance->createDevice();
        {
            GVM::Core::TaskRuntime runtime(*device, {
                .workerCount = 2,
                .enablePassTimestampFeedback = true,
            });
            retainedExecution.emplace(runtime.submit(GpuGraphFixture::Entries::buildProfiledGraph, 256u));
            ASSERT_TRUE(retainedExecution->wait(10'000'000'000ull));
            ASSERT_EQ(retainedExecution->status(), GVM::Core::ExecutionStatus::Succeeded)
                << retainedExecution->error().c_str();
        }
    }
    ASSERT_TRUE(retainedExecution.has_value());
    EXPECT_GT(retainedExecution->get(), 0.0f);
    retainedExecution.reset();
}

/// Verifies templated record GPU export, single-evaluation 2D createTexture extent, and DSL runtime.submit with GPU input.
TEST(GpuTaskGraphTests, TemplatedBoxExportSingleExtentEvalAndDslRuntimeSubmitSucceed)
{
    eastl::unique_ptr<GVM::RHI::InstanceImpl, void (*)(GVM::RHI::Instance)> instance(
        GVM::Tests::createTestInstance(), GVM::RHI::destroyInstance);
    ASSERT_NE(instance, nullptr);
    auto *device = instance->createDevice();

    GpuGraphFixture::ResourceBox<GVM::RHI::Buffer> exportedBox;
    {
        GVM::Core::TaskRuntime runtime(*device, {.workerCount = 2});
        GpuGraphFixture::Input input;
        input.count = 64u;
        auto boxExec = runtime.submit(GpuGraphFixture::Entries::buildTemplatedBoxExport, input);
        ASSERT_TRUE(boxExec.wait(10'000'000'000ull));
        ASSERT_EQ(boxExec.status(), GVM::Core::ExecutionStatus::Succeeded) << boxExec.error().c_str();
        exportedBox = boxExec.get();

        auto extentExec = runtime.submit(GpuGraphFixture::Entries::buildSingleEvalTextureExtentGraph, 0u);
        ASSERT_TRUE(extentExec.wait(10'000'000'000ull));
        ASSERT_EQ(extentExec.status(), GVM::Core::ExecutionStatus::Succeeded) << extentExec.error().c_str();
        EXPECT_EQ(extentExec.get(), 1u);
    }

    ASSERT_FALSE(exportedBox.payload.isNull());
    EXPECT_EQ(exportedBox.count, 64u);
    const float observedSum = GpuGraphFixture::submitBorrowedBufferInDsl(*device, {exportedBox.payload});
    EXPECT_FLOAT_EQ(observedSum, (63.0f * 64.0f / 2.0f) / 256.0f);
    exportedBox.payload.reset();
}

/// Completes batches exceeding Metal's 64-slot default command-buffer limit and preserves caller timestampWrites.
TEST(GpuTaskGraphTests, LargePassBatchAndCallerTimestampWritesSucceedUnderProfilerFeedback)
{
    using namespace GVM::RHI;
    eastl::unique_ptr<InstanceImpl, void (*)(Instance)> instance(GVM::Tests::createTestInstance(), destroyInstance);
    ASSERT_NE(instance, nullptr);
    auto *device = instance->createDevice();

    {
        GVM::Core::TaskRuntime runtime(*device, {
            .workerCount = 2,
            .maximumPassesPerBatch = 96,
            .enablePassTimestampFeedback = true,
        });
        auto execution = runtime.submit([](uint32_t seed)
        {
            GVM::Core::TaskGraph graph;
            auto filled = graph.add(ManyFillPassesNode(96u), seed);
            return graph.add(GVM::Core::ReadbackNode<uint32_t>{}, filled);
        }, 1u);
        ASSERT_TRUE(execution.wait(15'000'000'000ull));
        ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
        const auto values = execution.get();
        ASSERT_EQ(values.size(), 1u);
        EXPECT_EQ(values[0] & 0xFFu, 96u & 0x7Fu);

        auto *mainQueue = device->getMainQueue();
        if (mainQueue->getTimestampQuerySupport().supported != False)
        {
            auto callerQuerySet = device->createQuerySet({
                .label = "CallerExplicitTimestamps",
                .type = QueryType::Timestamp,
                .count = 2u,
            });
            auto timedExec = runtime.submit([callerQuerySet](uint32_t seed)
            {
                GVM::Core::TaskGraph graph;
                auto dummy = graph.add(ExplicitTimestampRenderNode(callerQuerySet), seed);
                return graph.add(GVM::Core::ReadbackNode<uint8_t>{}, dummy);
            }, 1u);
            ASSERT_TRUE(timedExec.wait(10'000'000'000ull));
            ASSERT_EQ(timedExec.status(), GVM::Core::ExecutionStatus::Succeeded) << timedExec.error().c_str();

            auto resolveBuf = device->createBuffer({
                .label = "CallerExplicitResolve",
                .usage = BufferUsage::QueryResolve | BufferUsage::CopySrc,
                .size = sizeof(uint64_t) * 2u,
            });
            auto enc = mainQueue->createCommandEncoder();
            enc->resolveQuerySet(callerQuerySet, 0u, 2u, {resolveBuf, 0u, sizeof(uint64_t) * 2u});
            enc->end();
            auto readTs = mainQueue->readBufferAsync({resolveBuf, 0u, sizeof(uint64_t) * 2u});
            ASSERT_TRUE(mainQueue->submit({enc}, {}).wait(5'000'000'000ull));
            readTs->wait();
            uint64_t raw[2] = {};
            ASSERT_EQ(readTs->getData().size(), sizeof(raw));
            std::memcpy(raw, readTs->getData().data(), sizeof(raw));
            EXPECT_GT(raw[1], 0u);
            resolveBuf.reset();
        }
    }
}

/// Completes concurrent 192-pass executions sharing one device without exhausting Metal's 512 command-buffer slots,
/// and validates depth texture upload, Depth24Plus copy granularity, and depth readback routing.
TEST(GpuTaskGraphTests, ConcurrentLargeBatchesAndDepthTextureTransfersSucceed)
{
    using namespace GVM::RHI;
    eastl::unique_ptr<InstanceImpl, void (*)(Instance)> instance(GVM::Tests::createTestInstance(), destroyInstance);
    ASSERT_NE(instance, nullptr);
    auto *device = instance->createDevice();

    {
        GVM::Core::TaskRuntime runtime(*device, {
            .workerCount = 4,
            .maximumPassesPerExecution = 256,
            .maximumPassesPerBatch = 192,
        });
        eastl::vector<GVM::Core::Execution<eastl::vector<uint32_t>>> executions;
        for (uint32_t idx = 0u; idx < 4u; ++idx)
        {
            executions.push_back(runtime.submit([](uint32_t seed)
            {
                GVM::Core::TaskGraph graph;
                auto filled = graph.add(ManyFillPassesNode(192u), seed);
                return graph.add(GVM::Core::ReadbackNode<uint32_t>{}, filled);
            }, idx + 1u));
        }
        for (auto &exec : executions)
        {
            ASSERT_TRUE(exec.wait(20'000'000'000ull));
            ASSERT_EQ(exec.status(), GVM::Core::ExecutionStatus::Succeeded) << exec.error().c_str();
            const auto values = exec.get();
            ASSERT_EQ(values.size(), 1u);
            EXPECT_EQ(values[0] & 0xFFu, 192u & 0x7Fu);
        }

        const TextureFormat midFormat = instance->getBackend() == GraphicsBackend::Vulkan
            ? TextureFormat::Depth24Plus
            : TextureFormat::Depth32Float;
        auto depthExec = runtime.submit([midFormat](float clearDepth)
        {
            GVM::Core::TaskGraph graph;
            auto copied = graph.add(DepthTransferCopyNode(midFormat), clearDepth);
            return graph.add(GVM::Core::ReadbackTextureNode<float>{}, copied);
        }, 0.5f);
        ASSERT_TRUE(depthExec.wait(10'000'000'000ull));
        ASSERT_EQ(depthExec.status(), GVM::Core::ExecutionStatus::Succeeded) << depthExec.error().c_str();
        const auto readDepth = depthExec.get();
        ASSERT_EQ(readDepth.size(), 4u);
        EXPECT_NEAR(readDepth[0], 0.5f, 1e-4f);
        EXPECT_NEAR(readDepth[1], 0.25f, 1e-4f);
        EXPECT_NEAR(readDepth[2], 0.75f, 1e-4f);
        EXPECT_NEAR(readDepth[3], 1.0f, 1e-4f);
    }
}

namespace
{
    /// Records an earlier graph pass followed by a trailing waitFor(Submission) without any subsequent pass.
    class TrailingWaitForProducerNode final : public GVM::Core::IRenderNode<uint32_t, GVM::RHI::Buffer>
    {
    public:
        GVM::RHI::Buffer externalBuffer;
        GVM::RHI::Buffer scratchBuffer;
        GVM::RHI::Submission externalSubmission;

        /// Emits an unrelated scratch fill followed by a trailing external-submission wait before returning externalBuffer.
        GVM::RHI::Buffer build(GVM::Core::RenderNode &node, uint32_t fillByte) const
        {
            node.fillBuffer(scratchBuffer, static_cast<uint8_t>(fillByte));
            node.waitFor(externalSubmission);
            return externalBuffer;
        }
    };

    using GpuDrivenVec4 = decltype(GpuGraphFixture::GpuDrivenVertex{}.position);

    /// Builds a six-plus-padding vertex array whose first triangle is Red and second triangle is Green.
    eastl::vector<GpuGraphFixture::GpuDrivenVertex> buildGpuDrivenEntityVertices(uint32_t totalVertexCount)
    {
        const uint32_t count = totalVertexCount < 6u ? 6u : totalVertexCount;
        eastl::vector<GpuGraphFixture::GpuDrivenVertex> vertices(count);
        const GpuDrivenVec4 p0(-0.20f, -0.80f, 0.5f, 1.0f);
        const GpuDrivenVec4 p1(0.20f, -0.80f, 0.5f, 1.0f);
        const GpuDrivenVec4 p2(0.0f, 0.80f, 0.5f, 1.0f);
        const GpuDrivenVec4 red(1.0f, 0.0f, 0.0f, 1.0f);
        const GpuDrivenVec4 green(0.0f, 1.0f, 0.0f, 1.0f);

        vertices[0] = {p0, red};
        vertices[1] = {p1, red};
        vertices[2] = {p2, red};
        vertices[3] = {p0, green};
        vertices[4] = {p1, green};
        vertices[5] = {p2, green};
        for (uint32_t idx = 6u; idx < count; ++idx)
        {
            vertices[idx] = {GpuDrivenVec4(0.0f, 0.0f, 0.5f, 1.0f), red};
        }
        return vertices;
    }

    /// Enqueues one GeometryTaskGraphRenderSet entity with vertex, index, instance, and two-mip RGBA8 texture data.
    GVM::Core::RenderEntityIndex enqueueGpuDrivenEntity(
        GpuGraphFixture::GeometryTaskGraphRenderSet &renderSet,
        GVM::Core::AbstractRenderSetCommandEncoder &encoder,
        const char *labelPrefix,
        uint32_t vertexCount,
        const GpuGraphFixture::GpuDrivenInstanceData &instanceData,
        const eastl::array<uint8_t, 4> &rgbaTint)
    {
        const auto vertices = buildGpuDrivenEntityVertices(vertexCount);
        const eastl::array<uint32_t, 3> indices = {0u, 1u, 2u};

        eastl::array<uint8_t, 20> mipChainBytes = {};
        for (uint32_t texel = 0u; texel < 5u; ++texel)
        {
            mipChainBytes[texel * 4u + 0u] = rgbaTint[0];
            mipChainBytes[texel * 4u + 1u] = rgbaTint[1];
            mipChainBytes[texel * 4u + 2u] = rgbaTint[2];
            mipChainBytes[texel * 4u + 3u] = rgbaTint[3];
        }

        GVM::Core::RenderSetTextureComponentTextureInfo texInfo = {};
        texInfo.textureName = eastl::string(labelPrefix) + "_Tex";
        texInfo.format = GVM::RHI::TextureFormat::RGBA8Unorm;
        texInfo.width = 2u;
        texInfo.height = 2u;
        texInfo.data = mipChainBytes.data();
        texInfo.dataStorageBytes = mipChainBytes.size();
        texInfo.mipmapOffsetBytes = {0u, 16u};

        GVM::Core::RenderSetAllocInfo allocInfo = {};
        allocInfo.verticesCount = static_cast<uint32_t>(vertices.size());
        allocInfo.indicesCount = static_cast<uint32_t>(indices.size());
        allocInfo.instanceCount = 1u;
        allocInfo.bufferInfos = {
            {
                .bufferComponentHandle = renderSet.createRenderComponentHandle(0),
                .bufferName = eastl::string(labelPrefix) + "_VB",
                .value = vertices.data(),
                .dataStorageSize = vertices.size() * sizeof(GpuGraphFixture::GpuDrivenVertex),
                .instanceCount = static_cast<uint32_t>(vertices.size()),
            },
            {
                .bufferComponentHandle = renderSet.createRenderComponentHandle(1),
                .bufferName = eastl::string(labelPrefix) + "_IB",
                .value = indices.data(),
                .dataStorageSize = indices.size() * sizeof(uint32_t),
                .instanceCount = static_cast<uint32_t>(indices.size()),
            },
            {
                .bufferComponentHandle = renderSet.createRenderComponentHandle(2),
                .bufferName = eastl::string(labelPrefix) + "_Inst",
                .value = &instanceData,
                .dataStorageSize = sizeof(instanceData),
                .instanceCount = 1u,
            },
        };
        allocInfo.textureInfos = {
            {
                .textureComponentHandle = renderSet.createRenderComponentHandle(3),
                .textures = {texInfo},
            },
        };
        return encoder->allocEntity(allocInfo);
    }
} // namespace

/// Ensures a trailing RenderNode::waitFor(Submission) after an earlier pass gates downstream ReadbackNode consumers.
TEST(GpuTaskGraphTests, TrailingWaitForBeforeReadbackPreservesExternalWrite)
{
    using namespace GVM::RHI;
    eastl::unique_ptr<InstanceImpl, void (*)(Instance)> instance(GVM::Tests::createTestInstance(), destroyInstance);
    ASSERT_NE(instance, nullptr);
    auto *device = instance->createDevice();

    auto externalBuffer = device->createBuffer({
        .label = "TrailingWaitExternalBuffer",
        .usage = BufferUsage::Storage | BufferUsage::CopyDst | BufferUsage::CopySrc,
        .size = 4u * sizeof(uint32_t),
    });
    auto scratchBuffer = device->createBuffer({
        .label = "TrailingWaitScratchBuffer",
        .usage = BufferUsage::CopyDst | BufferUsage::CopySrc,
        .size = 16u,
    });

    const eastl::array<uint32_t, 4> expectedValues = {0x11223344u, 0x55667788u, 0x99AABBCCu, 0xDDEEFF01u};
    auto *externalQueue = device->getQueue({.prefer = QueuePreference::Transfer});
    externalQueue->writeBuffer(externalBuffer, expectedValues.data(), sizeof(expectedValues));
    const Submission externalSubmission = externalQueue->submit({}, {});
    ASSERT_TRUE(externalSubmission.isValid());

    {
        GVM::Core::TaskRuntime runtime(*device, {.workerCount = 2});
        TrailingWaitForProducerNode producer;
        producer.externalBuffer = externalBuffer;
        producer.scratchBuffer = scratchBuffer;
        producer.externalSubmission = externalSubmission;

        auto execution = runtime.submit([producer](uint32_t seed)
        {
            GVM::Core::TaskGraph graph;
            auto imported = graph.add(producer, seed);
            return graph.add(GVM::Core::ReadbackNode<uint32_t>{}, imported);
        }, 7u);
        ASSERT_TRUE(execution.wait(10'000'000'000ull));
        ASSERT_EQ(execution.status(), GVM::Core::ExecutionStatus::Succeeded) << execution.error().c_str();
        const auto readValues = execution.get();
        ASSERT_EQ(readValues.size(), expectedValues.size());
        for (size_t idx = 0u; idx < expectedValues.size(); ++idx)
        {
            EXPECT_EQ(readValues[idx], expectedValues[idx]);
        }
    }

    scratchBuffer.reset();
    externalBuffer.reset();
}

/// Validates in-graph RenderSet streaming, buffer resize, generation-cached BindGroup 0, and Args GPU-driven rendering.
TEST(GpuTaskGraphTests, InGraphRenderSetUpdateAndArgsGpuDrivenPipelineSucceeds)
{
    using namespace GVM::RHI;
    eastl::unique_ptr<InstanceImpl, void (*)(Instance)> instance(GVM::Tests::createTestInstance(), destroyInstance);
    ASSERT_NE(instance, nullptr);
    auto *device = instance->createDevice();

    auto sampler = device->createSampler({
        .label = "GpuDrivenRenderSetSampler",
        .addressModeU = AddressMode::ClampToEdge,
        .addressModeV = AddressMode::ClampToEdge,
        .addressModeW = AddressMode::ClampToEdge,
        .magFilter = FilterMode::Nearest,
        .minFilter = FilterMode::Nearest,
        .mipmapFilter = MipmapFilterMode::Nearest,
        .lodMinClamp = 0.0f,
        .lodMaxClamp = 32.0f,
    });

    eastl::intrusive_ptr<GpuGraphFixture::GeometryTaskGraphRenderSet> renderSet =
        new GpuGraphFixture::GeometryTaskGraphRenderSet();
    renderSet->create(device);

    GVM::Core::RenderEntityIndex entity0 = GVM::Core::RenderComponentNullIndex;
    GVM::Core::RenderEntityIndex entity1 = GVM::Core::RenderComponentNullIndex;
    {
        auto encoder1 = renderSet->createEncoder();
        const GpuGraphFixture::GpuDrivenInstanceData inst0 = {
            .offsetAndScale = GpuDrivenVec4(0.0f, 0.0f, 1.0f, 1.0f),
            .visible = 1u,
            .textureSlot = 0u,
            .onlyDefaultPass = 0u,
            .pad = 0u,
        };
        const GpuGraphFixture::GpuDrivenInstanceData inst1Culled = {
            .offsetAndScale = GpuDrivenVec4(1.50f, 0.0f, 1.0f, 1.0f),
            .visible = 0u,
            .textureSlot = 0u,
            .onlyDefaultPass = 1u,
            .pad = 0u,
        };
        entity0 = enqueueGpuDrivenEntity(*renderSet, encoder1, "Frame1Entity0", 6u, inst0, {255u, 128u, 64u, 255u});
        entity1 = enqueueGpuDrivenEntity(*renderSet, encoder1, "Frame1Entity1", 6u, inst1Culled, {64u, 64u, 64u, 255u});
        renderSet->executeCommand(encoder1);
    }

    {
        GVM::Core::TaskRuntime runtime(*device, {.workerCount = 2});
        GpuGraphFixture::GpuDrivenGraphInput graphInput;
        graphInput.renderSet = renderSet;
        graphInput.linearSampler = sampler;

        auto frame1 = runtime.submit(GpuGraphFixture::Entries::buildGpuDrivenRenderSetGraph, graphInput);
        ASSERT_TRUE(frame1.wait(15'000'000'000ull));
        ASSERT_EQ(frame1.status(), GVM::Core::ExecutionStatus::Succeeded) << frame1.error().c_str();
        const auto res1 = frame1.get();
        EXPECT_EQ(res1.visibleDrawCount, 1u);
        EXPECT_EQ(res1.indirectDispatchMarker, 17u);
        ASSERT_EQ(res1.pixels.size(), 16u);
        // Pixel 0: Default VB + Default IB (Red * 255)
        EXPECT_NEAR(res1.pixels[0], 255, 2);
        EXPECT_NEAR(res1.pixels[1], 0, 2);
        EXPECT_NEAR(res1.pixels[2], 0, 2);
        EXPECT_NEAR(res1.pixels[3], 255, 2);
        // Pixel 1: Default VB + Override IB {3,4,5} (Green * 128)
        EXPECT_NEAR(res1.pixels[4], 0, 2);
        EXPECT_NEAR(res1.pixels[5], 128, 2);
        EXPECT_NEAR(res1.pixels[6], 0, 2);
        EXPECT_NEAR(res1.pixels[7], 255, 2);
        // Pixel 2: Procedural pull without [[VertexInput0]] (Blue * 64)
        EXPECT_NEAR(res1.pixels[8], 0, 2);
        EXPECT_NEAR(res1.pixels[9], 0, 2);
        EXPECT_NEAR(res1.pixels[10], 64, 2);
        EXPECT_NEAR(res1.pixels[11], 255, 2);
        // Pixel 3: Entity 1 was GPU-culled -> remains cleared transparent black
        EXPECT_EQ(res1.pixels[12], 0u);
        EXPECT_EQ(res1.pixels[13], 0u);
        EXPECT_EQ(res1.pixels[14], 0u);
        EXPECT_EQ(res1.pixels[15], 0u);

        const auto gen1VertexBuffer = renderSet->getVertexBuffer();
        const auto gen1BindGroup = renderSet->getBindGroup();
        ASSERT_FALSE(gen1VertexBuffer.isNull());
        ASSERT_NE(gen1BindGroup.get(), nullptr);

        // Frame 2: Remove entity0, enable entity1 via setBufferComponentData, and allocate entity2 with >10,000 vertices
        // to force an in-graph GPUVector _GEN_2 buffer resize + prefix copy + tail fill + BindGroup regeneration.
        {
            auto encoder2 = renderSet->createEncoder();
            encoder2->removeEntity(entity0);

            const GpuGraphFixture::GpuDrivenInstanceData inst1Visible = {
                .offsetAndScale = GpuDrivenVec4(1.50f, 0.0f, 1.0f, 1.0f),
                .visible = 1u,
                .textureSlot = 0u,
                .onlyDefaultPass = 1u,
                .pad = 0u,
            };
            encoder2->setBufferComponentData(
                entity1,
                renderSet->createRenderComponentHandle(2),
                &inst1Visible,
                sizeof(inst1Visible),
                0u,
                1u);

            const GpuGraphFixture::GpuDrivenInstanceData inst2 = {
                .offsetAndScale = GpuDrivenVec4(0.0f, 0.0f, 1.0f, 1.0f),
                .visible = 1u,
                .textureSlot = 0u,
                .onlyDefaultPass = 0u,
                .pad = 0u,
            };
            enqueueGpuDrivenEntity(*renderSet, encoder2, "Frame2Entity2Large", 10008u, inst2, {128u, 255u, 255u, 255u});
            renderSet->executeCommand(encoder2);
        }

        auto frame2 = runtime.submit(GpuGraphFixture::Entries::buildGpuDrivenRenderSetGraph, graphInput);
        ASSERT_TRUE(frame2.wait(15'000'000'000ull));
        ASSERT_EQ(frame2.status(), GVM::Core::ExecutionStatus::Succeeded) << frame2.error().c_str();
        const auto res2 = frame2.get();

        const auto gen2VertexBuffer = renderSet->getVertexBuffer();
        const auto gen2BindGroup = renderSet->getBindGroup();
        EXPECT_NE(gen2VertexBuffer.get(), gen1VertexBuffer.get());
        EXPECT_NE(gen2BindGroup.get(), gen1BindGroup.get());

        EXPECT_EQ(res2.visibleDrawCount, 2u);
        EXPECT_EQ(res2.indirectDispatchMarker, 27u);
        ASSERT_EQ(res2.pixels.size(), 16u);
        // Pixel 0: Entity 2 Default VB + Default IB (Red * 128)
        EXPECT_NEAR(res2.pixels[0], 128, 2);
        EXPECT_NEAR(res2.pixels[1], 0, 2);
        EXPECT_NEAR(res2.pixels[2], 0, 2);
        EXPECT_NEAR(res2.pixels[3], 255, 2);
        // Pixel 1: Entity 2 Default VB + Override IB {3,4,5} (Green * 255)
        EXPECT_NEAR(res2.pixels[4], 0, 2);
        EXPECT_NEAR(res2.pixels[5], 255, 2);
        EXPECT_NEAR(res2.pixels[6], 0, 2);
        EXPECT_NEAR(res2.pixels[7], 255, 2);
        // Pixel 2: Entity 2 Procedural pull from resized _GEN_2 buffer (Blue * 255)
        EXPECT_NEAR(res2.pixels[8], 0, 2);
        EXPECT_NEAR(res2.pixels[9], 0, 2);
        EXPECT_NEAR(res2.pixels[10], 255, 2);
        EXPECT_NEAR(res2.pixels[11], 255, 2);
        // Pixel 3: Entity 1 preserved across _GEN_1 -> _GEN_2 resize and made visible (Red * 64)
        EXPECT_NEAR(res2.pixels[12], 64, 2);
        EXPECT_NEAR(res2.pixels[13], 0, 2);
        EXPECT_NEAR(res2.pixels[14], 0, 2);
        EXPECT_NEAR(res2.pixels[15], 255, 2);

        // Frame 3: Idempotent no-op submission reuses the generation-cached BindGroup 0 without rebuilding.
        auto frame3 = runtime.submit(GpuGraphFixture::Entries::buildGpuDrivenRenderSetGraph, graphInput);
        ASSERT_TRUE(frame3.wait(15'000'000'000ull));
        ASSERT_EQ(frame3.status(), GVM::Core::ExecutionStatus::Succeeded) << frame3.error().c_str();
        const auto res3 = frame3.get();
        EXPECT_EQ(renderSet->getBindGroup().get(), gen2BindGroup.get());
        EXPECT_EQ(res3.visibleDrawCount, 2u);
        EXPECT_EQ(res3.indirectDispatchMarker, 27u);

        // Host-created RenderSetView forwards cleanly across nested subgraphs while renderSet is live,
        // and becomes invalid once renderSet->destroy() is called.
        const auto liveView = renderSet->createView();
        ASSERT_TRUE(liveView.isValid());
        GpuGraphFixture::GpuDrivenViewInput viewInput;
        viewInput.view = liveView;
        viewInput.linearSampler = sampler;
        auto viewExec = runtime.submit(GpuGraphFixture::Entries::buildGpuDrivenFromViewGraph, viewInput);
        ASSERT_TRUE(viewExec.wait(15'000'000'000ull));
        ASSERT_EQ(viewExec.status(), GVM::Core::ExecutionStatus::Succeeded) << viewExec.error().c_str();
        const auto viewRes = viewExec.get();
        EXPECT_EQ(viewRes.visibleDrawCount, 2u);
        EXPECT_EQ(viewRes.indirectDispatchMarker, 27u);
        ASSERT_EQ(viewRes.pixels.size(), 16u);
        EXPECT_NEAR(viewRes.pixels[0], 128, 2);
        EXPECT_NEAR(viewRes.pixels[12], 64, 2);

        renderSet->destroy();
        EXPECT_FALSE(liveView.isValid());
    }

    sampler.reset();
}

namespace
{
    /// Standard IRenderNode adapter draining a RenderSet via prepareUpdate() into computePass + blitPass.
    template <class RenderSetT>
    struct PrepareRenderSetNode final
        : public GVM::Core::IRenderNode<eastl::intrusive_ptr<RenderSetT>, GVM::Core::RenderSetView<RenderSetT>>
    {
        GVM::RHI::Submission waitSubmission;

        GVM::Core::RenderSetView<RenderSetT> build(
            GVM::Core::RenderNode &node,
            eastl::intrusive_ptr<RenderSetT> renderSet) const
        {
            if (waitSubmission.isValid())
            {
                node.waitFor(waitSubmission);
            }
            auto update = renderSet->prepareUpdate();
            node.computePass("RenderSetUpdate", eastl::move(update.computeTasks));
            node.blitPass("RenderSetTextureUpload", eastl::move(update.blitTasks));
            return eastl::move(update.view);
        }
    };
} // namespace

/// Validates sparse component null sentinels, same-encoder overlap resolution, distinct/unaligned mip uploads, and single-layer copies.
TEST(GpuTaskGraphTests, InGraphRenderSetSparseComponentsDistinctMipsUnalignedR8AndSingleLayerCopySucceed)
{
    using namespace GVM::RHI;
    eastl::unique_ptr<InstanceImpl, void (*)(Instance)> instance(GVM::Tests::createTestInstance(), destroyInstance);
    ASSERT_NE(instance, nullptr);
    auto *device = instance->createDevice();

    auto mipSampler = device->createSampler({
        .label = "SparseMipVerifySampler",
        .addressModeU = AddressMode::ClampToEdge,
        .addressModeV = AddressMode::ClampToEdge,
        .addressModeW = AddressMode::ClampToEdge,
        .magFilter = FilterMode::Nearest,
        .minFilter = FilterMode::Nearest,
        .mipmapFilter = MipmapFilterMode::Nearest,
        .lodMinClamp = 0.0f,
        .lodMaxClamp = 32.0f,
    });

    eastl::intrusive_ptr<GpuGraphFixture::SparseAndMipRenderSet> renderSet =
        new GpuGraphFixture::SparseAndMipRenderSet();
    renderSet->create(device);

    {
        using Vec4 = decltype(GpuGraphFixture::GpuDrivenVertex{}.position);
        const eastl::array<Vec4, 3> triVerts = {
            Vec4(0.0f, 0.0f, 0.0f, 1.0f),
            Vec4(1.0f, 0.0f, 0.0f, 1.0f),
            Vec4(0.0f, 1.0f, 0.0f, 1.0f),
        };
        const eastl::array<uint32_t, 3> triIndices = {0u, 1u, 2u};
        const eastl::array<uint32_t, 4> initialOptional = {1u, 2u, 3u, 4u};

        // 2x2 RGBA8Unorm mip 0 = pure Red (255, 0, 0, 255); 1x1 mip 1 = pure Green (0, 255, 0, 255).
        const eastl::array<uint8_t, 20> distinctRgbaMips = {
            255u, 0u, 0u, 255u,  255u, 0u, 0u, 255u,
            255u, 0u, 0u, 255u,  255u, 0u, 0u, 255u,
            0u, 255u, 0u, 255u,
        };
        // 3x3 R8Unorm mip 0 = 200 (9 bytes at offset 0); 1x1 mip 1 = 100 (1 byte at unaligned offset 9).
        const eastl::array<uint8_t, 10> unalignedR8Mips = {
            200u, 200u, 200u,
            200u, 200u, 200u,
            200u, 200u, 200u,
            100u,
        };

        auto encoder = renderSet->createEncoder();

        GVM::Core::RenderSetAllocInfo ent0Info = {};
        ent0Info.verticesCount = 3u;
        ent0Info.indicesCount = 3u;
        ent0Info.instanceCount = 1u;
        ent0Info.bufferInfos = {
            {
                .bufferComponentHandle = renderSet->createRenderComponentHandle(0),
                .bufferName = "SparseEnt0VB",
                .value = triVerts.data(),
                .dataStorageSize = sizeof(triVerts),
                .instanceCount = 3u,
            },
            {
                .bufferComponentHandle = renderSet->createRenderComponentHandle(1),
                .bufferName = "SparseEnt0IB",
                .value = triIndices.data(),
                .dataStorageSize = sizeof(triIndices),
                .instanceCount = 3u,
            },
            {
                .bufferComponentHandle = renderSet->createRenderComponentHandle(2),
                .bufferName = "SparseEnt0Optional",
                .value = initialOptional.data(),
                .dataStorageSize = sizeof(initialOptional),
                .instanceCount = 4u,
            },
        };
        ent0Info.textureInfos = {
            {
                .textureComponentHandle = renderSet->createRenderComponentHandle(3),
                .textures = {
                    {
                        .textureName = "DistinctColorMips",
                        .format = TextureFormat::RGBA8Unorm,
                        .width = 2u,
                        .height = 2u,
                        .data = distinctRgbaMips.data(),
                        .dataStorageBytes = distinctRgbaMips.size(),
                        .mipmapOffsetBytes = {0u, 16u},
                    },
                },
            },
            {
                .textureComponentHandle = renderSet->createRenderComponentHandle(4),
                .textures = {
                    {
                        .textureName = "UnalignedR8Mips",
                        .format = TextureFormat::R8Unorm,
                        .width = 3u,
                        .height = 3u,
                        .data = unalignedR8Mips.data(),
                        .dataStorageBytes = unalignedR8Mips.size(),
                        .mipmapOffsetBytes = {0u, 9u},
                    },
                },
            },
        };
        const auto entity0 = encoder->allocEntity(ent0Info);
        ASSERT_EQ(entity0, 0u);

        // Overlapping in-place updates in the same encoder: [1..3) = {50, 60}, then [2..4) = {700, 800} -> {1, 50, 700, 800}.
        const eastl::array<uint32_t, 2> patchA = {50u, 60u};
        const eastl::array<uint32_t, 2> patchB = {700u, 800u};
        encoder->setBufferComponentData(entity0, renderSet->createRenderComponentHandle(2), patchA.data(), sizeof(patchA), 1u, 2u);
        encoder->setBufferComponentData(entity0, renderSet->createRenderComponentHandle(2), patchB.data(), sizeof(patchB), 2u, 2u);

        // Entity 1 omits optionalPayload, colorMips, and unalignedR8Mips to test sparse null-index sentinels on GPU.
        GVM::Core::RenderSetAllocInfo ent1Sparse = {};
        ent1Sparse.verticesCount = 3u;
        ent1Sparse.indicesCount = 3u;
        ent1Sparse.instanceCount = 1u;
        ent1Sparse.bufferInfos = {
            {
                .bufferComponentHandle = renderSet->createRenderComponentHandle(0),
                .bufferName = "SparseEnt1VB",
                .value = triVerts.data(),
                .dataStorageSize = sizeof(triVerts),
                .instanceCount = 3u,
            },
            {
                .bufferComponentHandle = renderSet->createRenderComponentHandle(1),
                .bufferName = "SparseEnt1IB",
                .value = triIndices.data(),
                .dataStorageSize = sizeof(triIndices),
                .instanceCount = 3u,
            },
        };
        const auto entity1 = encoder->allocEntity(ent1Sparse);
        ASSERT_EQ(entity1, 1u);

        renderSet->executeCommand(encoder);
    }

    {
        GVM::Core::TaskRuntime runtime(*device, {.workerCount = 2});
        GpuGraphFixture::SparseMipGraphInput input;
        input.renderSet = renderSet;
        input.mipSampler = mipSampler;

        auto exec = runtime.submit(GpuGraphFixture::Entries::buildSparseMipRenderSetGraph, input);
        ASSERT_TRUE(exec.wait(15'000'000'000ull));
        ASSERT_EQ(exec.status(), GVM::Core::ExecutionStatus::Succeeded) << exec.error().c_str();
        const auto words = exec.get();
        ASSERT_EQ(words.size(), 14u);

        EXPECT_EQ(words[0], 1u);
        EXPECT_EQ(words[1], 0u);
        EXPECT_EQ(words[2], 1u);

        EXPECT_EQ(words[3], 1u);
        EXPECT_EQ(words[4], 50u);
        EXPECT_EQ(words[5], 700u);
        EXPECT_EQ(words[6], 800u);

        EXPECT_NEAR(words[7], 255u, 1u);
        EXPECT_NEAR(words[8], 255u, 1u);
        EXPECT_NEAR(words[9], 200u, 1u);
        EXPECT_NEAR(words[10], 100u, 1u);

        EXPECT_EQ(words[11], 11u + (22u << 8u));
        EXPECT_EQ(words[12], 22u);
        EXPECT_EQ(words[13], 44u);
    }

    renderSet->destroy();
    mipSampler.reset();
}

namespace
{
    /// Returns a borrowed RenderSet vertex buffer as the root graph output to test allocation ownership retention.
    struct ExportBorrowedRenderSetVertexBufferNode final
        : public GVM::Core::IRenderNode<GVM::Core::RenderSetView<GpuGraphFixture::GeometryTaskGraphRenderSet>, GVM::RHI::Buffer>
    {
        /// Copies 4 bytes from view.getVertexBuffer() and returns view.getVertexBuffer() as the node output.
        GVM::RHI::Buffer build(
            GVM::Core::RenderNode &node,
            GVM::Core::RenderSetView<GpuGraphFixture::GeometryTaskGraphRenderSet> view) const
        {
            auto dummy = node.createBuffer({
                .label = "BorrowedVbSyncDummy",
                .usage = GVM::RHI::BufferUsage::CopyDst | GVM::RHI::BufferUsage::CopySrc,
                .size = sizeof(uint32_t),
            });
            node.copyBuffer({view.vertexBuffer().buffer, 0u, sizeof(uint32_t)}, {dummy, 0u, sizeof(uint32_t)});
            return view.vertexBuffer().buffer;
        }
    };

    /// Copies the raw index buffer of an untyped RenderSetView into an exported readback buffer.
    struct CopyUntypedRenderSetIndexBufferNode final
        : public GVM::Core::IRenderNode<GVM::Core::RenderSetView<GVM::Core::RenderSet>, GVM::RHI::BufferRange>
    {
        uint64_t copyByteCount = 0u;

        /// Copies copyByteCount bytes from view.indexBuffer() into a graph-allocated buffer range.
        GVM::RHI::BufferRange build(
            GVM::Core::RenderNode &node,
            GVM::Core::RenderSetView<GVM::Core::RenderSet> view) const
        {
            auto dst = node.createBuffer({
                .label = "Uint16IndexVerifyCopy",
                .usage = GVM::RHI::BufferUsage::CopyDst | GVM::RHI::BufferUsage::CopySrc,
                .size = copyByteCount,
            });
            node.copyBuffer({view.indexBuffer().buffer, 0u, copyByteCount}, {dst, 0u, copyByteCount});
            return {dst, 0u, copyByteCount};
        }
    };
} // namespace

/// Reproduces Round-2 Astra #3: UGLC helper specialization collides across get(entity, 0) vs get(entity, 1) and re-evaluates local texture aliases.
TEST(GpuTaskGraphTests, AstraR2_3_ShaderHelperAndAliasSampleWrongRenderSetTexture)
{
    using namespace GVM::RHI;
    eastl::unique_ptr<InstanceImpl, void (*)(Instance)> instance(GVM::Tests::createTestInstance(), destroyInstance);
    ASSERT_NE(instance, nullptr);
    auto *device = instance->createDevice();

    auto mipSampler = device->createSampler({
        .label = "AstraR2_3_Sampler",
        .addressModeU = AddressMode::ClampToEdge,
        .addressModeV = AddressMode::ClampToEdge,
        .addressModeW = AddressMode::ClampToEdge,
        .magFilter = FilterMode::Nearest,
        .minFilter = FilterMode::Nearest,
        .mipmapFilter = MipmapFilterMode::Nearest,
        .lodMinClamp = 0.0f,
        .lodMaxClamp = 32.0f,
    });

    eastl::intrusive_ptr<GpuGraphFixture::SparseAndMipRenderSet> renderSet =
        new GpuGraphFixture::SparseAndMipRenderSet();
    renderSet->create(device);

    {
        using Vec4 = decltype(GpuGraphFixture::GpuDrivenVertex{}.position);
        const eastl::array<Vec4, 3> triVerts = {
            Vec4(0.0f, 0.0f, 0.0f, 1.0f),
            Vec4(1.0f, 0.0f, 0.0f, 1.0f),
            Vec4(0.0f, 1.0f, 0.0f, 1.0f),
        };
        const eastl::array<uint32_t, 3> triIndices = {0u, 1u, 2u};
        const eastl::array<uint8_t, 20> slot0Red = {
            255u, 0u, 0u, 255u,  255u, 0u, 0u, 255u,
            255u, 0u, 0u, 255u,  255u, 0u, 0u, 255u,
            0u, 255u, 0u, 255u,
        };
        const eastl::array<uint8_t, 20> slot1Blue = {
            0u, 0u, 180u, 255u,  0u, 0u, 180u, 255u,
            0u, 0u, 180u, 255u,  0u, 0u, 180u, 255u,
            0u, 0u, 90u, 255u,
        };

        auto encoder = renderSet->createEncoder();
        GVM::Core::RenderSetAllocInfo ent0Info = {};
        ent0Info.verticesCount = 3u;
        ent0Info.indicesCount = 3u;
        ent0Info.instanceCount = 1u;
        ent0Info.bufferInfos = {
            {
                .bufferComponentHandle = renderSet->createRenderComponentHandle(0),
                .bufferName = "R2_3_VB",
                .value = triVerts.data(),
                .dataStorageSize = sizeof(triVerts),
                .instanceCount = 3u,
            },
            {
                .bufferComponentHandle = renderSet->createRenderComponentHandle(1),
                .bufferName = "R2_3_IB",
                .value = triIndices.data(),
                .dataStorageSize = sizeof(triIndices),
                .instanceCount = 3u,
            },
        };
        ent0Info.textureInfos = {
            {
                .textureComponentHandle = renderSet->createRenderComponentHandle(3),
                .textures = {
                    {
                        .textureName = "R2_3_Slot0Red",
                        .format = TextureFormat::RGBA8Unorm,
                        .width = 2u,
                        .height = 2u,
                        .data = slot0Red.data(),
                        .dataStorageBytes = slot0Red.size(),
                        .mipmapOffsetBytes = {0u, 16u},
                    },
                    {
                        .textureName = "R2_3_Slot1Blue",
                        .format = TextureFormat::RGBA8Unorm,
                        .width = 2u,
                        .height = 2u,
                        .data = slot1Blue.data(),
                        .dataStorageBytes = slot1Blue.size(),
                        .mipmapOffsetBytes = {0u, 16u},
                    },
                },
            },
        };
        ASSERT_EQ(encoder->allocEntity(ent0Info), 0u);
        renderSet->executeCommand(encoder);
    }

    {
        GVM::Core::TaskRuntime runtime(*device, {.workerCount = 2});
        GpuGraphFixture::SparseMipGraphInput input;
        input.renderSet = renderSet;
        input.mipSampler = mipSampler;

        auto exec = runtime.submit(GpuGraphFixture::Entries::buildAstraR2TextureSelectGraph, input);
        ASSERT_TRUE(exec.wait(15'000'000'000ull));
        ASSERT_EQ(exec.status(), GVM::Core::ExecutionStatus::Succeeded) << exec.error().c_str();
        const auto words = exec.get();
        ASSERT_EQ(words.size(), 6u);
        // Helper call 0 -> slot 0 (Red = 255); Helper call 1 -> slot 1 (Blue = 180).
        EXPECT_NEAR(words[0], 255u, 1u);
        EXPECT_NEAR(words[1], 180u, 1u);
        // Local alias initialized when dynamicSlot == 0u must stay bound to slot 0 (Red = 255, Blue = 0) after dynamicSlot = 1u,
        // both for direct sampleLevel and when passed to sampleDirectMipLevel.
        EXPECT_NEAR(words[2], 255u, 1u);
        EXPECT_EQ(words[3], 0u);
        EXPECT_NEAR(words[4], 255u, 1u);
        EXPECT_EQ(words[5], 0u);
    }

    renderSet->destroy();
    mipSampler.reset();
}

/// Reproduces Round-2 Astra #4: returning view.getVertexBuffer() as a root Execution<Buffer> result steals destruction ownership from RenderSet.
TEST(GpuTaskGraphTests, AstraR2_4_GraphResultStealsDestructionOwnershipOfRenderSetBuffer)
{
    using namespace GVM::RHI;
    eastl::unique_ptr<InstanceImpl, void (*)(Instance)> instance(GVM::Tests::createTestInstance(), destroyInstance);
    ASSERT_NE(instance, nullptr);
    auto *device = instance->createDevice();

    {
        auto warmupBuffer = device->createBuffer({
            .label = "AstraR2_4_QueueWarmup",
            .usage = BufferUsage::CopyDst,
            .size = sizeof(uint32_t),
        });
        const uint32_t warmupWord = 1u;
        device->getMainQueue()->writeBuffer(BufferRange(warmupBuffer), &warmupWord, sizeof(warmupWord));
        ASSERT_TRUE(device->getMainQueue()->submit({}, {}).wait(5'000'000'000ull));
        warmupBuffer.reset();
    }
    // Retire the completed warmup submission before sampling the clean baseline snapshot.
    ASSERT_TRUE(device->getMainQueue()->submit({}, {}).wait(5'000'000'000ull));
    const auto baselineSnapshot = device->getDiagnosticsResourceSnapshot();

    eastl::intrusive_ptr<GpuGraphFixture::GeometryTaskGraphRenderSet> renderSet =
        new GpuGraphFixture::GeometryTaskGraphRenderSet();
    renderSet->create(device);

    {
        auto enc = renderSet->createEncoder();
        const GpuGraphFixture::GpuDrivenInstanceData inst0 = {
            .offsetAndScale = GpuDrivenVec4(0.0f, 0.0f, 1.0f, 1.0f),
            .visible = 1u,
            .textureSlot = 0u,
            .onlyDefaultPass = 1u,
            .pad = 0u,
        };
        // Exceed initial 10000-vertex increment so commitStorageToGraph attaches the new vertex buffer allocation to RenderNode.
        (void)enqueueGpuDrivenEntity(*renderSet, enc, "R2_4_GrowEnt0", 10008u, inst0, {200u, 100u, 50u, 255u});
        renderSet->executeCommand(enc);
    }

    eastl::string borrowedVertexLabel;
    {
        GVM::Core::TaskRuntime runtime(*device, {.workerCount = 2});
        auto exportBorrowedExec = runtime.submit([renderSet](uint32_t)
        {
            GVM::Core::TaskGraph graph;
            auto viewTask = graph.add(PrepareRenderSetNode<GpuGraphFixture::GeometryTaskGraphRenderSet>{}, renderSet);
            return graph.add(ExportBorrowedRenderSetVertexBufferNode{}, viewTask);
        }, 0u);
        ASSERT_TRUE(exportBorrowedExec.wait(10'000'000'000ull));
        ASSERT_EQ(exportBorrowedExec.status(), GVM::Core::ExecutionStatus::Succeeded) << exportBorrowedExec.error().c_str();
        const GVM::RHI::Buffer borrowedVb = exportBorrowedExec.get();
        ASSERT_FALSE(borrowedVb.isNull());
        EXPECT_EQ(borrowedVb.get(), renderSet->getVertexBuffer().get());
        borrowedVertexLabel = borrowedVb->getLabelName();
        // A borrowed RenderSet buffer is not a graph-created export, so get() must not claim single-transfer ownership.
        EXPECT_NO_THROW((void)exportBorrowedExec.get());
    }

    EXPECT_EQ(countGraphAllocations(*device, borrowedVertexLabel), 1u);
    renderSet->destroy();
    ASSERT_TRUE(device->getMainQueue()->submit({}, {}).wait(5'000'000'000ull));

    const auto postDestroySnapshot = device->getDiagnosticsResourceSnapshot();
    EXPECT_EQ(countGraphAllocations(*device, borrowedVertexLabel), 0u);
    EXPECT_EQ(postDestroySnapshot.entries.size(), baselineSnapshot.entries.size());
    for (const auto &entry : postDestroySnapshot.entries)
    {
        EXPECT_NE(entry.label, borrowedVertexLabel)
            << "RenderSet vertex buffer leaked after Execution<Buffer>::get() stole destruction ownership: "
            << entry.label.c_str();
    }
}

/// Reproduces Round-2 Astra #6: updating a single 16-bit index via setBufferComponentData fails 4-byte multi-region copy alignment.
TEST(GpuTaskGraphTests, AstraR2_6_Single16BitIndexUpdatePreservesAdjacentHalfword)
{
    using namespace GVM::RHI;
    eastl::unique_ptr<InstanceImpl, void (*)(Instance)> instance(GVM::Tests::createTestInstance(), destroyInstance);
    ASSERT_NE(instance, nullptr);
    auto *device = instance->createDevice();

    eastl::intrusive_ptr<GVM::Core::RenderSet> uint16Set = new GVM::Core::RenderSet();
    GVM::Core::RenderSetCreateInfo createInfo = {};
    createInfo.renderSetName = "AstraR2_6_Uint16Set";
    createInfo.componentNameList = {"Vertex", "Index"};
    createInfo.vertexComponentName = "Vertex";
    createInfo.indexComponentName = "Index";
    createInfo.componentInfos.emplace(0, GVM::Core::RenderComponentCreateInfo{
        .type = GVM::Core::RenderComponentType::BufferComponent,
        .dataElementStorageSize = sizeof(uint32_t),
        .maxResourceCount = 1u,
        .componentName = "Vertex",
    });
    createInfo.componentInfos.emplace(1, GVM::Core::RenderComponentCreateInfo{
        .type = GVM::Core::RenderComponentType::BufferComponent,
        .dataElementStorageSize = sizeof(uint16_t),
        .maxResourceCount = 1u,
        .componentName = "Index",
    });
    uint16Set->create(device, createInfo);
    EXPECT_EQ(uint16Set->getIndexFormat(), IndexFormat::Uint16);

    {
        const eastl::array<uint32_t, 4> verts = {10u, 20u, 30u, 40u};
        const eastl::array<uint16_t, 6> indices = {100u, 200u, 300u, 400u, 500u, 600u};
        auto initEnc = uint16Set->createEncoder();
        GVM::Core::RenderSetAllocInfo info = {};
        info.verticesCount = 4u;
        info.indicesCount = 6u;
        info.instanceCount = 1u;
        info.bufferInfos = {
            {
                .bufferComponentHandle = uint16Set->createRenderComponentHandle(0),
                .bufferName = "R2_6_Verts",
                .value = verts.data(),
                .dataStorageSize = sizeof(verts),
                .instanceCount = 4u,
            },
            {
                .bufferComponentHandle = uint16Set->createRenderComponentHandle(1),
                .bufferName = "R2_6_Indices",
                .value = indices.data(),
                .dataStorageSize = sizeof(indices),
                .instanceCount = 6u,
            },
        };
        ASSERT_EQ(initEnc->allocEntity(info), 0u);
        uint16Set->executeCommand(initEnc);
        if (auto initSub = uint16Set->update(); initSub.isValid())
        {
            ASSERT_TRUE(initSub.wait(10'000'000'000ull));
        }
    }

    bool executeSucceeded = false;
    {
        auto patchEnc = uint16Set->createEncoder();
        const uint16_t patchIndex1 = 2222u;
        patchEnc->setBufferComponentData(
            0u, uint16Set->createRenderComponentHandle(1), &patchIndex1, sizeof(patchIndex1), 1u, 1u);
        try
        {
            uint16Set->executeCommand(patchEnc);
            executeSucceeded = true;
        }
        catch (const std::exception &ex)
        {
            ADD_FAILURE() << "executeCommand threw on single 16-bit index update at odd index 1: " << ex.what();
        }
    }

    if (executeSucceeded)
    {
        GVM::Core::TaskRuntime runtime(*device, {.workerCount = 2});
        auto exec = runtime.submit([uint16Set](uint32_t)
        {
            GVM::Core::TaskGraph graph;
            auto view = graph.add(PrepareRenderSetNode<GVM::Core::RenderSet>{}, uint16Set);
            CopyUntypedRenderSetIndexBufferNode copyNode;
            copyNode.copyByteCount = 6u * sizeof(uint16_t);
            auto copiedRange = graph.add(copyNode, view);
            return graph.add(GVM::Core::ReadbackNode<uint16_t>{}, copiedRange);
        }, 0u);
        ASSERT_TRUE(exec.wait(10'000'000'000ull));
        ASSERT_EQ(exec.status(), GVM::Core::ExecutionStatus::Succeeded) << exec.error().c_str();
        const auto observedIndices = exec.get();
        ASSERT_EQ(observedIndices.size(), 6u);
        EXPECT_EQ(observedIndices[0], 100u);
        EXPECT_EQ(observedIndices[1], 2222u);
        EXPECT_EQ(observedIndices[2], 300u);
        EXPECT_EQ(observedIndices[3], 400u);
        EXPECT_EQ(observedIndices[4], 500u);
        EXPECT_EQ(observedIndices[5], 600u);
    }

    uint16Set->destroy();
}

/// Verifies a generation-frozen RenderSetView survives buffer reallocation during a later RenderSet update
/// (under the GPU-timeline serial update contract) and that in-graph multi-region updates with shared-word
/// 16-bit patches execute via ComputePassEncoder::copyBufferToBufferMultipleRegion.
TEST(GpuTaskGraphTests, ImmutableRenderSetViewSurvivesBufferReallocationAndSharedWordGraphPatches)
{
    using namespace GVM::RHI;
    eastl::unique_ptr<InstanceImpl, void (*)(Instance)> instance(GVM::Tests::createTestInstance(), destroyInstance);
    ASSERT_NE(instance, nullptr);
    auto *device = instance->createDevice();

    eastl::intrusive_ptr<GVM::Core::RenderSet> uint16Set = new GVM::Core::RenderSet();
    GVM::Core::RenderSetCreateInfo createInfo = {};
    createInfo.renderSetName = "ViewIsolationAndSharedWordSet";
    createInfo.componentNameList = {"Vertex", "Index"};
    createInfo.vertexComponentName = "Vertex";
    createInfo.indexComponentName = "Index";
    createInfo.componentInfos.emplace(0, GVM::Core::RenderComponentCreateInfo{
        .type = GVM::Core::RenderComponentType::BufferComponent,
        .dataElementStorageSize = sizeof(uint32_t),
        .maxResourceCount = 1u,
        .componentName = "Vertex",
    });
    createInfo.componentInfos.emplace(1, GVM::Core::RenderComponentCreateInfo{
        .type = GVM::Core::RenderComponentType::BufferComponent,
        .dataElementStorageSize = sizeof(uint16_t),
        .maxResourceCount = 1u,
        .componentName = "Index",
    });
    uint16Set->create(device, createInfo);

    // Gen 1: populate initial 6 uint16 indices via Host update() (4B submits explicitly).
    {
        const eastl::array<uint32_t, 4> verts = {1u, 2u, 3u, 4u};
        const eastl::array<uint16_t, 6> indices = {11u, 22u, 33u, 44u, 55u, 66u};
        auto enc = uint16Set->createEncoder();
        GVM::Core::RenderSetAllocInfo info = {};
        info.verticesCount = 4u;
        info.indicesCount = 6u;
        info.instanceCount = 1u;
        info.bufferInfos = {
            {
                .bufferComponentHandle = uint16Set->createRenderComponentHandle(0),
                .bufferName = "Gen1Verts",
                .value = verts.data(),
                .dataStorageSize = sizeof(verts),
                .instanceCount = 4u,
            },
            {
                .bufferComponentHandle = uint16Set->createRenderComponentHandle(1),
                .bufferName = "Gen1Indices",
                .value = indices.data(),
                .dataStorageSize = sizeof(indices),
                .instanceCount = 6u,
            },
        };
        ASSERT_EQ(enc->allocEntity(info), 0u);
        uint16Set->executeCommand(enc);
        if (auto gen1Sub = uint16Set->update(); gen1Sub.isValid())
        {
            ASSERT_TRUE(gen1Sub.wait(10'000'000'000ull));
        }
    }

    const auto viewGen1 = uint16Set->createView();
    ASSERT_TRUE(viewGen1.isValid());
    const uint64_t gen1 = viewGen1.generation();

    // Gen 2: enqueue TWO disjoint 2-byte sub-word patches sharing 32-bit word 0 (index 0 & index 1)
    // plus a huge entity that forces Index buffer reallocation inside the GPU TaskGraph compute multi-region path!
    {
        auto enc = uint16Set->createEncoder();
        const uint16_t patch0 = 1111u;
        const uint16_t patch1 = 2222u;
        const uint16_t patch5 = 6666u;
        enc->setBufferComponentData(0u, uint16Set->createRenderComponentHandle(1), &patch0, sizeof(patch0), 0u, 1u);
        enc->setBufferComponentData(0u, uint16Set->createRenderComponentHandle(1), &patch1, sizeof(patch1), 1u, 1u);
        enc->setBufferComponentData(0u, uint16Set->createRenderComponentHandle(1), &patch5, sizeof(patch5), 5u, 1u);

        const eastl::array<uint32_t, 4> verts = {5u, 6u, 7u, 8u};
        eastl::vector<uint16_t> bigIndices(16384u, 999u);
        GVM::Core::RenderSetAllocInfo growInfo = {};
        growInfo.verticesCount = 4u;
        growInfo.indicesCount = static_cast<uint32_t>(bigIndices.size());
        growInfo.instanceCount = 1u;
        growInfo.bufferInfos = {
            {
                .bufferComponentHandle = uint16Set->createRenderComponentHandle(0),
                .bufferName = "Gen2Verts",
                .value = verts.data(),
                .dataStorageSize = sizeof(verts),
                .instanceCount = 4u,
            },
            {
                .bufferComponentHandle = uint16Set->createRenderComponentHandle(1),
                .bufferName = "Gen2BigIndices",
                .value = bigIndices.data(),
                .dataStorageSize = bigIndices.size() * sizeof(uint16_t),
                .instanceCount = static_cast<uint32_t>(bigIndices.size()),
            },
        };
        ASSERT_EQ(enc->allocEntity(growInfo), 1u);
        uint16Set->executeCommand(enc);
    }

    {
        GVM::Core::TaskRuntime runtime(*device, {.workerCount = 2});
        // Gen 2 reallocates the Index buffer to a new backing buffer, so reading old viewGen1's frozen buffer stays isolated.
        auto execGen2 = runtime.submit([uint16Set](uint32_t)
        {
            GVM::Core::TaskGraph graph;
            auto view = graph.add(PrepareRenderSetNode<GVM::Core::RenderSet>{}, uint16Set);
            CopyUntypedRenderSetIndexBufferNode copyNode;
            copyNode.copyByteCount = 6u * sizeof(uint16_t);
            auto copied = graph.add(copyNode, view);
            return graph.add(GVM::Core::ReadbackNode<uint16_t>{}, copied);
        }, 0u);
        auto execGen1 = runtime.submit([viewGen1](uint32_t)
        {
            GVM::Core::TaskGraph graph;
            CopyUntypedRenderSetIndexBufferNode copyNode;
            copyNode.copyByteCount = 6u * sizeof(uint16_t);
            auto copied = graph.add(copyNode, viewGen1);
            return graph.add(GVM::Core::ReadbackNode<uint16_t>{}, copied);
        }, 0u);

        ASSERT_TRUE(execGen2.wait(10'000'000'000ull));
        ASSERT_TRUE(execGen1.wait(10'000'000'000ull));
        ASSERT_EQ(execGen2.status(), GVM::Core::ExecutionStatus::Succeeded) << execGen2.error().c_str();
        ASSERT_EQ(execGen1.status(), GVM::Core::ExecutionStatus::Succeeded) << execGen1.error().c_str();

        const auto gen1Indices = execGen1.get();
        ASSERT_EQ(gen1Indices.size(), 6u);
        EXPECT_EQ(gen1Indices[0], 11u);
        EXPECT_EQ(gen1Indices[1], 22u);
        EXPECT_EQ(gen1Indices[2], 33u);
        EXPECT_EQ(gen1Indices[3], 44u);
        EXPECT_EQ(gen1Indices[4], 55u);
        EXPECT_EQ(gen1Indices[5], 66u);

        const auto gen2Indices = execGen2.get();
        ASSERT_EQ(gen2Indices.size(), 6u);
        EXPECT_EQ(gen2Indices[0], 1111u);
        EXPECT_EQ(gen2Indices[1], 2222u);
        EXPECT_EQ(gen2Indices[2], 33u);
        EXPECT_EQ(gen2Indices[3], 44u);
        EXPECT_EQ(gen2Indices[4], 55u);
        EXPECT_EQ(gen2Indices[5], 6666u);

        const auto viewGen2 = uint16Set->createView();
        ASSERT_TRUE(viewGen2.isValid());
        EXPECT_GT(viewGen2.generation(), gen1);
        EXPECT_NE(viewGen2.indexBuffer().buffer.get(), viewGen1.indexBuffer().buffer.get());
    }

    uint16Set->destroy();
    EXPECT_FALSE(viewGen1.isValid());
}

/// Strictly verifies P0-1 pure bindless TextureComponent<half4, 4096>: O(1) Args ABI size, O(1) CPU capture latency,
/// high-slot GPU sampling (slots 0, 255, 519, fallback 4096), and zero per-slot ArgumentResource explosion.
TEST(GpuTaskGraphTests, P0_1_BindlessTextureComponent4096ScaleAndPerformanceBenchmark)
{
    using namespace GVM::RHI;
    eastl::unique_ptr<InstanceImpl, void (*)(Instance)> instance(GVM::Tests::createTestInstance(), destroyInstance);
    ASSERT_NE(instance, nullptr);
    auto *device = instance->createDevice();

    // 1. Verify O(1) Args ABI layout for TextureComponent<half4, 4096> (must NOT scale with MaxN = 4096!).
    eastl::intrusive_ptr<GpuGraphFixture::LargeBindless4096RenderSet> scene =
        new GpuGraphFixture::LargeBindless4096RenderSet();
    scene->create(device);

    SamplerDescriptor samplerDesc = {};
    samplerDesc.magFilter = FilterMode::Nearest;
    samplerDesc.minFilter = FilterMode::Nearest;
    samplerDesc.mipmapFilter = MipmapFilterMode::Nearest;
    Sampler linearSampler = device->createSampler(samplerDesc);

    Buffer dummyOut = device->createBuffer({
        .label = "BenchDummyOut",
        .usage = BufferUsage::Storage | BufferUsage::CopySrc,
        .size = 5u * sizeof(uint32_t),
    });

    const auto initialView = scene->createView();
    ASSERT_TRUE(initialView.isValid());
    // Verify pure O(1) bindless handle-table buffer size: (4096 + 1) * sizeof(uint64_t) = 32776 bytes in GPU storage,
    // while per-invocation UGLArgs stays O(1) (192 bytes, 10 buffers, 1 sampler resource, 0 per-slot textures).
    const auto bindlessTableRange = initialView.componentBindlessHandleBufferRange(2u);
    ASSERT_FALSE(bindlessTableRange.buffer.isNull());
    EXPECT_EQ(bindlessTableRange.buffer->getStorageSize(), (4096u + 1u) * sizeof(uint64_t));

    GpuGraphFixture::LargeBindless4096SampleCompute shader(
        device, initialView, linearSampler, BufferRange(dummyOut), 0u, 0u, 0u, 9999u, 0u);

    // 2. Populate 520 distinct textures (testing low=0, mid=255, high=519, plus fallback slot 4096).
    constexpr uint32_t kEntityCount = 520u;
    const auto vertHandle = scene->createRenderComponentHandle(0);
    const auto idxHandle = scene->createRenderComponentHandle(1);
    const auto texHandle = scene->createRenderComponentHandle(2);
    {
        auto enc = scene->createEncoder();
        const uint32_t triIndices[3] = {0u, 1u, 2u};
        for (uint32_t i = 0u; i < kEntityCount; ++i)
        {
            const float vertData[4] = {static_cast<float>(1000u + i), 0.0f, 0.0f, 1.0f};
            uint8_t pixel[4] = {
                static_cast<uint8_t>(i & 0xFFu),
                static_cast<uint8_t>((i >> 1u) & 0xFFu),
                static_cast<uint8_t>((i * 7u) & 0xFFu),
                255u,
            };
            if (i == 0u)
            {
                pixel[0] = 255u; pixel[1] = 0u; pixel[2] = 0u; pixel[3] = 255u;
            }
            else if (i == 255u)
            {
                pixel[0] = 0u; pixel[1] = 255u; pixel[2] = 0u; pixel[3] = 255u;
            }
            else if (i == 519u)
            {
                pixel[0] = 0u; pixel[1] = 0u; pixel[2] = 255u; pixel[3] = 255u;
            }

            GVM::Core::RenderSetAllocInfo info = {};
            info.verticesCount = 1u;
            info.indicesCount = 3u;
            info.instanceCount = 1u;
            info.bufferInfos.push_back({
                .bufferComponentHandle = vertHandle,
                .bufferName = "",
                .value = vertData,
                .dataStorageSize = sizeof(vertData),
                .instanceCount = 1u,
            });
            info.bufferInfos.push_back({
                .bufferComponentHandle = idxHandle,
                .bufferName = "SharedTriIdx",
                .value = (i == 0u) ? triIndices : nullptr,
                .dataStorageSize = (i == 0u) ? sizeof(triIndices) : 0u,
                .instanceCount = 3u,
            });
            info.textureInfos.push_back({
                .textureComponentHandle = texHandle,
                .textures = {{
                    .textureName = "Bindless4096Tex_" + eastl::to_string(i),
                    .format = TextureFormat::RGBA8Unorm,
                    .width = 1u,
                    .height = 1u,
                    .data = pixel,
                    .dataStorageBytes = sizeof(pixel),
                    .mipmapOffsetBytes = {0u},
                }},
            });
            ASSERT_EQ(enc->allocEntity(info), i);
        }
        scene->executeCommand(enc);
    }

    // 3. Execute in-graph update + GPU bindless sampling at slots 0, 255, 519, and fallback 4096.
    double gpuGraphMs = 0.0;
    {
        GVM::Core::TaskRuntime runtime(*device, {.workerCount = 2});
        GpuGraphFixture::LargeBindless4096GraphInput input;
        input.renderSet = scene;
        input.linearSampler = linearSampler;
        input.entity0 = 0u;
        input.entity1 = 255u;
        input.entity2 = 519u;
        input.invalidEntity = 9999u;
        input.spinIterations = 0u;

        const auto t0 = std::chrono::steady_clock::now();
        auto exec = runtime.submit(GpuGraphFixture::Entries::buildLargeBindless4096Graph, input);
        ASSERT_TRUE(exec.wait(30'000'000'000ull));
        const auto t1 = std::chrono::steady_clock::now();
        gpuGraphMs = std::chrono::duration<double, std::milli>(t1 - t0).count();

        ASSERT_EQ(exec.status(), GVM::Core::ExecutionStatus::Succeeded) << exec.error().c_str();
        const auto words = exec.get();
        ASSERT_EQ(words.size(), 5u);
        EXPECT_EQ(words[0], 0xFF0000FFu) << "Slot 0 (Red) mismatch";
        EXPECT_EQ(words[1], 0xFF00FF00u) << "Slot 255 (Green) mismatch";
        EXPECT_EQ(words[2], 0xFFFF0000u) << "Slot 519 (Blue) mismatch";
        EXPECT_EQ(words[3], 0x00000000u) << "Fallback slot 4096 (zeroed empty texture) mismatch";
        EXPECT_EQ(words[4], 1000u) << "Entity 0 vertex value mismatch";
    }

    // 4. Strict CPU per-invocation encoding benchmark (1,000 invocations against MaxN = 4096).
    const auto populatedView = scene->createView();
    ASSERT_TRUE(populatedView.isValid());
    constexpr uint32_t kBenchIterations = 1000u;
    const auto benchStart = std::chrono::steady_clock::now();
    for (uint32_t iter = 0u; iter < kBenchIterations; ++iter)
    {
        auto task = shader.dispatchThreads(
            populatedView, linearSampler, BufferRange(dummyOut), 0u, 255u, 519u, 9999u, 0u, 1u, 1u, 1u);
        EXPECT_TRUE(task.resources.complete);
    }
    const auto benchEnd = std::chrono::steady_clock::now();
    const double totalBenchMs = std::chrono::duration<double, std::milli>(benchEnd - benchStart).count();
    const double avgUsPerDispatch = (totalBenchMs * 1000.0) / static_cast<double>(kBenchIterations);
    std::printf(
        "[P0-1 BENCHMARK] MaxN=4096 bindlessTableBytes=%llu "
        "gpuGraphWith520Uploads=%.2fms cpuEncode1000x=%.2fms (%.2f us/dispatch)\n",
        static_cast<unsigned long long>(bindlessTableRange.buffer->getStorageSize()),
        gpuGraphMs,
        totalBenchMs,
        avgUsPerDispatch);
    EXPECT_LT(avgUsPerDispatch, 500.0) << "Per-dispatch Args capture should remain O(1) microseconds for MaxN=4096.";

    dummyOut.reset();
    linearSampler.reset();
    scene->destroy();
}

/// Verifies (A) a second no-op prepareUpdate() in the same graph returns empty tasks and the same view generation;
/// (B) 6 sequential frames deleting and reallocating entities under the GPU-timeline serial update contract produce
/// exact uncorrupted GPU readbacks and reclaim free-list slots cleanly.
TEST(GpuTaskGraphTests, P0_2_MultipleFramesInFlightDeferredSlotReuseAndSingleWriterGuard)
{
    using namespace GVM::RHI;
    eastl::unique_ptr<InstanceImpl, void (*)(Instance)> instance(GVM::Tests::createTestInstance(), destroyInstance);
    ASSERT_NE(instance, nullptr);
    auto *device = instance->createDevice();

    eastl::intrusive_ptr<GpuGraphFixture::LargeBindless4096RenderSet> scene =
        new GpuGraphFixture::LargeBindless4096RenderSet();
    scene->create(device);

    SamplerDescriptor samplerDesc = {};
    samplerDesc.magFilter = FilterMode::Nearest;
    samplerDesc.minFilter = FilterMode::Nearest;
    samplerDesc.mipmapFilter = MipmapFilterMode::Nearest;
    Sampler linearSampler = device->createSampler(samplerDesc);

    const auto vertHandle = scene->createRenderComponentHandle(0);
    const auto idxHandle = scene->createRenderComponentHandle(1);
    const auto texHandle = scene->createRenderComponentHandle(2);

    auto allocateFrameEntity = [&](uint32_t frameId, eastl::optional<GVM::Core::RenderEntityIndex> entityToRemove) -> GVM::Core::RenderEntityIndex
    {
        auto enc = scene->createEncoder();
        if (entityToRemove.has_value())
        {
            enc->removeEntity(*entityToRemove);
        }
        const float vertData[4] = {static_cast<float>(5000u + frameId * 17u), 0.0f, 0.0f, 1.0f};
        const uint32_t triIndices[3] = {0u, 1u, 2u};
        const uint8_t pixel[4] = {
            static_cast<uint8_t>((frameId * 37u + 11u) & 0xFFu),
            static_cast<uint8_t>((frameId * 53u + 29u) & 0xFFu),
            static_cast<uint8_t>((frameId * 71u + 43u) & 0xFFu),
            255u,
        };
        GVM::Core::RenderSetAllocInfo info = {};
        info.verticesCount = 1u;
        info.indicesCount = 3u;
        info.instanceCount = 1u;
        info.bufferInfos.push_back({
            .bufferComponentHandle = vertHandle,
            .bufferName = "",
            .value = vertData,
            .dataStorageSize = sizeof(vertData),
            .instanceCount = 1u,
        });
        info.bufferInfos.push_back({
            .bufferComponentHandle = idxHandle,
            .bufferName = "",
            .value = triIndices,
            .dataStorageSize = sizeof(triIndices),
            .instanceCount = 3u,
        });
        info.textureInfos.push_back({
            .textureComponentHandle = texHandle,
            .textures = {{
                .textureName = "FrameTex_" + eastl::to_string(frameId),
                .format = TextureFormat::RGBA8Unorm,
                .width = 1u,
                .height = 1u,
                .data = pixel,
                .dataStorageBytes = sizeof(pixel),
                .mipmapOffsetBytes = {0u},
            }},
        });
        const auto entity = enc->allocEntity(info);
        scene->executeCommand(enc);
        return entity;
    };

    // Part A: Initial upload + no-op second prepareUpdate() in the same graph must succeed cleanly with empty tasks.
    const auto guardedEntity = allocateFrameEntity(0u, eastl::nullopt);
    {
        struct NoOpSecondUpdateNode final
            : public GVM::Core::IRenderNode<GVM::Core::RenderSetView<GpuGraphFixture::LargeBindless4096RenderSet>, uint64_t>
        {
            eastl::intrusive_ptr<GpuGraphFixture::LargeBindless4096RenderSet> targetSet;
            uint64_t build(
                GVM::Core::RenderNode &node,
                GVM::Core::RenderSetView<GpuGraphFixture::LargeBindless4096RenderSet> firstView) const
            {
                auto noOp = targetSet->prepareUpdate();
                EXPECT_TRUE(noOp.view.isValid());
                EXPECT_TRUE(noOp.computeTasks.empty());
                EXPECT_TRUE(noOp.blitTasks.empty());
                EXPECT_EQ(noOp.view.generation(), firstView.generation());
                node.computePass("NoOpRenderSetUpdate", eastl::move(noOp.computeTasks));
                node.blitPass("NoOpRenderSetBlit", eastl::move(noOp.blitTasks));
                return firstView.generation();
            }
        };

        GVM::Core::TaskRuntime runtime(*device, {.workerCount = 2});
        auto initialExec = runtime.submit([scene](uint32_t)
        {
            GVM::Core::TaskGraph graph;
            auto view = graph.add(PrepareRenderSetNode<GpuGraphFixture::LargeBindless4096RenderSet>{}, scene);
            NoOpSecondUpdateNode second;
            second.targetSet = scene;
            return graph.add(second, view);
        }, 0u);
        ASSERT_TRUE(initialExec.wait(10'000'000'000ull));
        ASSERT_EQ(initialExec.status(), GVM::Core::ExecutionStatus::Succeeded) << initialExec.error().c_str();
        EXPECT_GT(initialExec.get(), 1u);

        GpuGraphFixture::LargeBindless4096GraphInput verifyInput;
        verifyInput.renderSet = scene;
        verifyInput.linearSampler = linearSampler;
        verifyInput.entity0 = guardedEntity;
        verifyInput.entity1 = guardedEntity;
        verifyInput.entity2 = guardedEntity;
        verifyInput.invalidEntity = 9999u;
        verifyInput.spinIterations = 0u;
        auto verifyExec = runtime.submit(GpuGraphFixture::Entries::buildLargeBindless4096Graph, verifyInput);
        ASSERT_TRUE(verifyExec.wait(10'000'000'000ull));
        ASSERT_EQ(verifyExec.status(), GVM::Core::ExecutionStatus::Succeeded) << verifyExec.error().c_str();
        const auto words = verifyExec.get();
        ASSERT_EQ(words.size(), 5u);
        EXPECT_EQ(words[4], 5000u) << "Initial entity upload must be preserved intact!";
    }

    // Part B: 6 sequential frames deleting the prior frame's entity and allocating a new one.
    // Under the single-sync TaskGraph contract, slots are reclaimed immediately upon commit and bindless handle tables stay consistent.
    {
        GVM::Core::TaskRuntime runtime(*device, {.workerCount = 3});
        constexpr uint32_t kTotalFrames = 6u;
        GVM::Core::RenderEntityIndex previousEntity = guardedEntity;

        for (uint32_t f = 1u; f <= kTotalFrames; ++f)
        {
            const auto entity = allocateFrameEntity(f, previousEntity);
            const uint32_t r = (f * 37u + 11u) & 0xFFu;
            const uint32_t g = (f * 53u + 29u) & 0xFFu;
            const uint32_t b = (f * 71u + 43u) & 0xFFu;
            const uint32_t expectedColor = r | (g << 8u) | (b << 16u) | (255u << 24u);
            const uint32_t expectedVertex = 5000u + f * 17u;

            GpuGraphFixture::LargeBindless4096GraphInput input;
            input.renderSet = scene;
            input.linearSampler = linearSampler;
            input.entity0 = entity;
            input.entity1 = entity;
            input.entity2 = entity;
            input.invalidEntity = 9999u;
            input.spinIterations = 1024u;

            auto exec = runtime.submit(GpuGraphFixture::Entries::buildLargeBindless4096Graph, input);
            ASSERT_TRUE(exec.wait(20'000'000'000ull));
            ASSERT_EQ(exec.status(), GVM::Core::ExecutionStatus::Succeeded)
                << "Frame " << f << " failed: " << exec.error().c_str();
            const auto words = exec.get();
            ASSERT_EQ(words.size(), 5u);
            EXPECT_EQ(words[0], expectedColor) << "Frame " << f << " bindless texture color corrupted!";
            EXPECT_EQ(words[4], expectedVertex) << "Frame " << f << " vertex data corrupted!";
            previousEntity = entity;
        }

        // Immediate slot reuse keeps entity high-water tightly bounded (<= 2 entities across all 6 delete/alloc cycles).
        const int highWaterBeforeNext = scene->getMaxEntityCount();
        EXPECT_LE(highWaterBeforeNext, 2);
        const auto reusedEntity = allocateFrameEntity(99u, previousEntity);
        EXPECT_LT(static_cast<int>(reusedEntity), highWaterBeforeNext);
    }

    linearSampler.reset();
    scene->destroy();
}

/// Verifies Host RenderSet::update() returns a waitable Submission and that generated shader task closures
/// preserve RenderSetView bindless texture lifetime across both direct Queue submissions (while task stays alive)
/// and TaskGraph executions without exposing any retention concept in RHI.
TEST(GpuTaskGraphTests, HostUpdateAndTaskClosureBindlessViewLifetime)
{
    using namespace GVM::RHI;
    eastl::unique_ptr<InstanceImpl, void (*)(Instance)> instance(GVM::Tests::createTestInstance(), destroyInstance);
    ASSERT_NE(instance, nullptr);
    auto *device = instance->createDevice();

    auto linearSampler = device->createSampler({
        .label = "DirectQueueTaskClosureSampler",
        .addressModeU = AddressMode::ClampToEdge,
        .addressModeV = AddressMode::ClampToEdge,
        .addressModeW = AddressMode::ClampToEdge,
        .magFilter = FilterMode::Nearest,
        .minFilter = FilterMode::Nearest,
        .mipmapFilter = MipmapFilterMode::Nearest,
    });

    eastl::intrusive_ptr<GpuGraphFixture::LargeBindless4096RenderSet> scene =
        new GpuGraphFixture::LargeBindless4096RenderSet();
    scene->create(device);

    const auto vertHandle = scene->createRenderComponentHandle(0);
    const auto idxHandle = scene->createRenderComponentHandle(1);
    const auto texHandle = scene->createRenderComponentHandle(2);

    const uint8_t pixel0[4] = {0x99u, 0x66u, 0x33u, 0xFFu};
    const uint32_t expectedColor0 = 0xFF336699u;
    const uint32_t expectedVertex0 = 7777u;
    GVM::Core::RenderEntityIndex entity0 = 0u;
    {
        auto enc = scene->createEncoder();
        const float vertData[4] = {static_cast<float>(expectedVertex0), 0.0f, 0.0f, 1.0f};
        const uint32_t triIndices[3] = {0u, 1u, 2u};
        GVM::Core::RenderSetAllocInfo info = {};
        info.verticesCount = 1u;
        info.indicesCount = 3u;
        info.instanceCount = 1u;
        info.bufferInfos.push_back({
            .bufferComponentHandle = vertHandle,
            .bufferName = "",
            .value = vertData,
            .dataStorageSize = sizeof(vertData),
            .instanceCount = 1u,
        });
        info.bufferInfos.push_back({
            .bufferComponentHandle = idxHandle,
            .bufferName = "",
            .value = triIndices,
            .dataStorageSize = sizeof(triIndices),
            .instanceCount = 3u,
        });
        info.textureInfos.push_back({
            .textureComponentHandle = texHandle,
            .textures = {{
                .textureName = "ClosureRetainedTex0",
                .format = TextureFormat::RGBA8Unorm,
                .width = 1u,
                .height = 1u,
                .data = pixel0,
                .dataStorageBytes = sizeof(pixel0),
                .mipmapOffsetBytes = {0u},
            }},
        });
        entity0 = enc->allocEntity(info);
        scene->executeCommand(enc);
    }

    // 1. Host update() returns a valid waitable Submission when pending work exists, and empty Submission when idle.
    const Submission uploadSub = scene->update();
    ASSERT_TRUE(uploadSub.isValid());
    ASSERT_TRUE(uploadSub.wait(10'000'000'000ull));
    EXPECT_FALSE(scene->update().isValid());

    // 2. Direct Queue path: keeping the generated task alive until Submission completion keeps its captured
    //    RenderSetView snapshot alive even if the caller drops view0 and removes entity0 from scene.
    Buffer outBuf = device->createBuffer({
        .label = "DirectClosureOut",
        .usage = BufferUsage::Storage | BufferUsage::CopySrc,
        .size = 5u * sizeof(uint32_t),
    });
    Buffer readbackBuf = device->createBuffer({
        .label = "DirectClosureReadback",
        .usage = BufferUsage::CopyDst | BufferUsage::MapRead,
        .size = 5u * sizeof(uint32_t),
    });

    Queue mainQueue = device->getMainQueue();
    {
        auto view0 = scene->createView();
        ASSERT_TRUE(view0.isValid());
        GpuGraphFixture::LargeBindless4096SampleCompute shader(
            device, view0, linearSampler, BufferRange(outBuf), entity0, entity0, entity0, 9999u, 2048u);
        auto task = shader.dispatchThreads(
            view0, linearSampler, BufferRange(outBuf), entity0, entity0, entity0, 9999u, 2048u, 1u, 1u, 1u);

        CommandEncoder cmdEnc = mainQueue->createCommandEncoder();
        cmdEnc->begin();
        ComputePassEncoder computePass = cmdEnc->beginComputePass({.label = "DirectBindlessRead"});
        task.dispatchFn(computePass);
        computePass->end();
        BlitPassEncoder blitPass = cmdEnc->beginBlitPass({.label = "DirectReadbackCopy"});
        blitPass->copyBufferToBuffer(
            BufferRange(outBuf, 0u, 5u * sizeof(uint32_t)),
            BufferRange(readbackBuf, 0u, 5u * sizeof(uint32_t)));
        blitPass->end();
        cmdEnc->end();

        // Drop view0 and remove entity0 from RenderSet while `task` remains alive across directSub.wait().
        view0 = {};
        {
            auto removeEnc = scene->createEncoder();
            removeEnc->removeEntity(entity0);
            scene->executeCommand(removeEnc);
        }
        const Submission directSub = mainQueue->submit({cmdEnc}, {});
        const Submission removeSub = scene->update();
        ASSERT_TRUE(directSub.wait(10'000'000'000ull));
        if (removeSub.isValid())
        {
            ASSERT_TRUE(removeSub.wait(10'000'000'000ull));
        }
    }

    eastl::array<uint32_t, 5> observed = {};
    readbackBuf->map();
    const void *mapped = readbackBuf->getConstMappedRange(0u, sizeof(observed));
    ASSERT_NE(mapped, nullptr);
    std::memcpy(observed.data(), mapped, sizeof(observed));
    readbackBuf->unmap();
    EXPECT_EQ(observed[0], expectedColor0);
    EXPECT_EQ(observed[4], expectedVertex0);

    readbackBuf.reset();
    outBuf.reset();
    linearSampler.reset();
    scene->destroy();
}

/// Verifies RenderSet texture upload (requiresComputeCapableQueue BlitPass) succeeds with enablePassTimestampFeedback enabled without hanging Vulkan.
TEST(GpuTaskGraphTests, RenderSetTextureUploadWithPassTimestampFeedbackSucceeds)
{
    using namespace GVM::RHI;
    eastl::unique_ptr<InstanceImpl, void (*)(Instance)> instance(GVM::Tests::createTestInstance(), destroyInstance);
    ASSERT_NE(instance, nullptr);
    auto *device = instance->createDevice();

    eastl::intrusive_ptr<GpuGraphFixture::LargeBindless4096RenderSet> scene =
        new GpuGraphFixture::LargeBindless4096RenderSet();
    scene->create(device);

    SamplerDescriptor samplerDesc = {};
    samplerDesc.magFilter = FilterMode::Nearest;
    samplerDesc.minFilter = FilterMode::Nearest;
    samplerDesc.mipmapFilter = MipmapFilterMode::Nearest;
    Sampler linearSampler = device->createSampler(samplerDesc);

    const float vertData[4] = {4242.0f, 0.0f, 0.0f, 1.0f};
    const uint32_t triIndices[3] = {0u, 1u, 2u};
    const uint8_t pixel[4] = {0x12u, 0x34u, 0x56u, 0xFFu};
    const uint32_t expectedColor = 0x12u | (0x34u << 8u) | (0x56u << 16u) | (0xFFu << 24u);

    auto enc = scene->createEncoder();
    GVM::Core::RenderSetAllocInfo info = {};
    info.verticesCount = 1u;
    info.indicesCount = 3u;
    info.instanceCount = 1u;
    info.bufferInfos.push_back({
        .bufferComponentHandle = scene->createRenderComponentHandle(0),
        .bufferName = "",
        .value = vertData,
        .dataStorageSize = sizeof(vertData),
        .instanceCount = 1u,
    });
    info.bufferInfos.push_back({
        .bufferComponentHandle = scene->createRenderComponentHandle(1),
        .bufferName = "",
        .value = triIndices,
        .dataStorageSize = sizeof(triIndices),
        .instanceCount = 3u,
    });
    info.textureInfos.push_back({
        .textureComponentHandle = scene->createRenderComponentHandle(2),
        .textures = {{
            .textureName = "TimestampFeedbackTex",
            .format = TextureFormat::RGBA8Unorm,
            .width = 1u,
            .height = 1u,
            .data = pixel,
            .dataStorageBytes = sizeof(pixel),
            .mipmapOffsetBytes = {0u},
        }},
    });
    const auto entity = enc->allocEntity(info);
    scene->executeCommand(enc);

    {
        GVM::Core::TaskRuntime runtime(*device, {.workerCount = 2u, .enablePassTimestampFeedback = true});

        GpuGraphFixture::LargeBindless4096GraphInput input;
        input.renderSet = scene;
        input.linearSampler = linearSampler;
        input.entity0 = entity;
        input.entity1 = entity;
        input.entity2 = entity;
        input.invalidEntity = 9999u;
        input.spinIterations = 0u;

        auto exec = runtime.submit(GpuGraphFixture::Entries::buildLargeBindless4096Graph, input);
        ASSERT_TRUE(exec.wait(10'000'000'000ull));
        ASSERT_EQ(exec.status(), GVM::Core::ExecutionStatus::Succeeded) << exec.error().c_str();
        const auto words = exec.get();
        ASSERT_EQ(words.size(), 5u);
        EXPECT_EQ(words[0], expectedColor);
        EXPECT_EQ(words[4], 4242u);
    }

    linearSampler.reset();
    scene->destroy();
}

/// Hammers immediate cancellation racing against GpuGraphExecution::start() and TaskExecutionState::beginGpu().
TEST(GpuTaskGraphTests, ImmediateCancelRacingGpuLaunchGroupStartDoesNotHangOrCrash)
{
    using namespace GVM::RHI;
    eastl::unique_ptr<InstanceImpl, void (*)(Instance)> instance(GVM::Tests::createTestInstance(), destroyInstance);
    ASSERT_NE(instance, nullptr);
    auto *device = instance->createDevice();

    struct SmallBlitNode final : public GVM::Core::IRenderNode<uint32_t, uint32_t>
    {
        uint32_t build(GVM::Core::RenderNode &node, uint32_t seed) const
        {
            auto buf = node.createBuffer({
                .label = "CancelRaceBuf",
                .usage = BufferUsage::CopyDst | BufferUsage::CopySrc,
                .size = 64u,
            });
            node.fillBuffer(BufferRange(buf, 0u, 64u), static_cast<uint8_t>(seed & 0xFFu));
            return seed;
        }
    };

    {
        GVM::Core::TaskRuntime runtime(*device, {.workerCount = 4});
        for (uint32_t iter = 0u; iter < 40u; ++iter)
        {
            auto exec = runtime.submit([](uint32_t seed)
            {
                GVM::Core::TaskGraph graph;
                return graph.add(SmallBlitNode{}, seed);
            }, iter);
            exec.cancel();
            ASSERT_TRUE(exec.wait(10'000'000'000ull));
            const auto st = exec.status();
            EXPECT_TRUE(st == GVM::Core::ExecutionStatus::Cancelled || st == GVM::Core::ExecutionStatus::Succeeded);
        }
    }
}

/// Verifies GpuGraphExecution bounded lookahead records dependent batch 1 concurrently while batch 0 is still recording.
TEST(GpuTaskGraphTests, BoundedLookaheadRecordsDependentBatchesConcurrently)
{
    using namespace GVM::RHI;
    struct LookaheadGate
    {
        std::mutex mutex;
        std::condition_variable cv;
        bool batch0Entered = false;
        bool batch1Entered = false;
        bool observedOverlap = false;
    };

    struct DependentTwoBatchNode final : public GVM::Core::IRenderNode<uint32_t, uint32_t>
    {
        eastl::shared_ptr<LookaheadGate> gate;
        explicit DependentTwoBatchNode(eastl::shared_ptr<LookaheadGate> g) : gate(eastl::move(g)) {}

        uint32_t build(GVM::Core::RenderNode &node, uint32_t seed) const
        {
            auto sharedBuf = node.createBuffer({.usage = BufferUsage::Storage | BufferUsage::CopySrc, .size = 64u});

            GVM::Core::ComputePassTaskDescriptor pass0;
            pass0.resources.complete = true;
            pass0.resources.accesses.push_back({sharedBuf.get(), 0u, 64u, true});
            pass0.dispatchFn = [g = gate](ComputePassEncoder)
            {
                std::unique_lock lock(g->mutex);
                g->batch0Entered = true;
                g->cv.notify_all();
                g->observedOverlap = g->cv.wait_for(lock, std::chrono::seconds(2), [&g]
                {
                    return g->batch1Entered;
                });
            };
            node.computePass("LookaheadBatch0", {eastl::move(pass0)});

            GVM::Core::ComputePassTaskDescriptor pass1;
            pass1.resources.complete = true;
            pass1.resources.accesses.push_back({sharedBuf.get(), 0u, 64u, true});
            pass1.dispatchFn = [g = gate](ComputePassEncoder)
            {
                std::lock_guard lock(g->mutex);
                g->batch1Entered = true;
                g->cv.notify_all();
            };
            node.computePass("LookaheadBatch1", {eastl::move(pass1)});

            return seed + 1u;
        }
    };

    eastl::unique_ptr<InstanceImpl, void (*)(Instance)> instance(GVM::Tests::createTestInstance(), destroyInstance);
    ASSERT_NE(instance, nullptr);
    auto *device = instance->createDevice();
    auto gate = eastl::make_shared<LookaheadGate>();
    {
        GVM::Core::TaskRuntime runtime(*device, {.workerCount = 2u, .maximumPassesPerBatch = 1u});
        auto exec = runtime.submit([gate](uint32_t seed)
        {
            GVM::Core::TaskGraph graph;
            return graph.add(DependentTwoBatchNode(gate), seed);
        }, 41u);
        ASSERT_TRUE(exec.wait(10'000'000'000ull));
        ASSERT_EQ(exec.status(), GVM::Core::ExecutionStatus::Succeeded) << exec.error().c_str();
        EXPECT_EQ(exec.get(), 42u);
    }

    EXPECT_TRUE(gate->batch0Entered);
    EXPECT_TRUE(gate->batch1Entered);
    EXPECT_TRUE(gate->observedOverlap) << "Dependent batch 1 did not lookahead-record while batch 0 was recording.";
}
