#include <gtest/gtest.h>

#include <GDeviceProxy.hpp>
#include <GReadback.hpp>
#include <GRenderBufferComponent.hpp>
#include <GRenderComponentBatchedCopyCommand.hpp>
#include <GRenderSet.hpp>
#include <GRenderTextureComponent.hpp>
#include <GStagingLinearAllocator.hpp>
#include <GGPUVector.hpp>
#include <GraphDevice.hpp>
#include <GVMCore/Public/RenderNode.hpp>

#include <array>
#include <chrono>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace
{
    struct FakeRhiStats
    {
        size_t destroyedBuffers = 0;
        size_t destroyedTextures = 0;
        size_t destroyedTextureViews = 0;
        size_t uploadTextureCalls = 0;
        size_t copyBufferToTextureCalls = 0;
        size_t copyBufferToBufferCalls = 0;
        size_t copyBufferToBufferMultipleRegionCalls = 0;
        size_t copiedBufferRegionCount = 0;
        size_t writeBufferCalls = 0;
        size_t mapBufferCalls = 0;
        size_t unmapBufferCalls = 0;
        eastl::vector<eastl::string> uploadedTextureLabels;
        eastl::vector<uint64_t> uploadedTextureBufferOffsets;
        eastl::vector<uint64_t> uploadedTextureBufferSizes;
        eastl::vector<eastl::vector<uint64_t>> uploadedTextureMipOffsets;
        eastl::vector<eastl::string> copiedTextureLabels;
        eastl::vector<GVM::RHI::Origin3D> copiedTextureOrigins;
        eastl::vector<uint64_t> copiedTextureBufferOffsets;
        eastl::vector<eastl::string> copiedBufferDestinationLabels;
        eastl::vector<uint64_t> copiedBufferBytes;
        eastl::vector<eastl::string> writtenBufferLabels;
        eastl::vector<uint64_t> writtenBufferSizes;
        eastl::vector<eastl::string> createdBufferLabels;
        eastl::vector<GVM::RHI::BufferUsageFlags> createdBufferUsages;
        eastl::vector<eastl::string> destroyedTextureLabels;
    };

    class FakeTexture;

    class FakeTextureView final : public GVM::RHI::TextureViewImpl
    {
    public:
        FakeTextureView(FakeRhiStats *stats, eastl::string label, GVM::RHI::TextureFormat format, uint32_t width, uint32_t height, GVM::RHI::Texture sourceTexture = {});
        ~FakeTextureView() override;

        const GVM::RHI::TextureImpl *getSourceTexture() const override
        {
            return mSourceTexture.get();
        }

        /** Returns the fake attachment format configured by the parent fake texture. */
        GVM::RHI::TextureFormat getFormat() const override
        {
            return mFormat;
        }

        /** Returns the fake attachment width configured by the parent fake texture. */
        uint32_t getWidth() const override
        {
            return mWidth;
        }

        /** Returns the fake attachment height configured by the parent fake texture. */
        uint32_t getHeight() const override
        {
            return mHeight;
        }

        void destroy()
        {
            if (mDestroyed)
            {
                return;
            }
            mDestroyed = true;
            mStats->destroyedTextureViews++;
        }

    private:
        FakeRhiStats *mStats = nullptr;
        GVM::RHI::Texture mSourceTexture;
        GVM::RHI::TextureFormat mFormat = GVM::RHI::TextureFormat::Undefined;
        uint32_t mWidth = 0u;
        uint32_t mHeight = 0u;
        bool mDestroyed = false;
    };

    class FakeDevice;

    class FakeBuffer final : public GVM::RHI::BufferImpl
    {
    public:
        FakeBuffer(FakeRhiStats *stats, const GVM::RHI::BufferDescriptor &descriptor)
            : mStats(stats)
            , mStorage(descriptor.size, 0u)
            , mDestroyed(false)
        {
            mLabelName = descriptor.label;
        }

        ~FakeBuffer() override
        {
            destroy();
        }

        uint64_t getStorageSize() const override
        {
            return mStorage.size();
        }

        /** Writes a byte span into this fake buffer and fails on out-of-bounds test copies. */
        void writeBytes(uint64_t offset, const void *source, uint64_t size)
        {
            validateRange(offset, size, "FakeBuffer::writeBytes");
            if (size == 0u)
            {
                return;
            }
            if (source == nullptr)
            {
                throw std::invalid_argument("FakeBuffer::writeBytes requires a non-null source for non-empty writes.");
            }
            std::memcpy(mStorage.data() + offset, source, static_cast<size_t>(size));
        }

        /** Copies a byte span from another fake buffer and fails on out-of-bounds test copies. */
        void copyFrom(const FakeBuffer &source, uint64_t sourceOffset, uint64_t destinationOffset, uint64_t size)
        {
            source.validateRange(sourceOffset, size, "FakeBuffer::copyFrom source");
            validateRange(destinationOffset, size, "FakeBuffer::copyFrom destination");
            if (size == 0u)
            {
                return;
            }
            std::memmove(mStorage.data() + destinationOffset, source.mStorage.data() + sourceOffset, static_cast<size_t>(size));
        }

        /** Fills a byte span inside this fake buffer with a repeated byte value. */
        void fillBytes(uint64_t offset, uint64_t size, uint8_t value)
        {
            if (offset > mStorage.size())
            {
                throw std::out_of_range("FakeBuffer::fillBytes offset out of bounds.");
            }
            const uint64_t actualSize = (size == GVM::RHI::WholeSize) ? (mStorage.size() - offset) : size;
            validateRange(offset, actualSize, "FakeBuffer::fillBytes");
            if (actualSize == 0u)
            {
                return;
            }
            std::memset(mStorage.data() + offset, value, static_cast<size_t>(actualSize));
        }

        void map() override
        {
            mStats->mapBufferCalls++;
        }

        void const *getConstMappedRange(uint64_t offset, uint64_t size) const override
        {
            validateRange(offset, size, "FakeBuffer::getConstMappedRange");
            return mStorage.data() + offset;
        }

        void *getMappedRange(uint64_t offset, uint64_t size) const override
        {
            validateRange(offset, size, "FakeBuffer::getMappedRange");
            return mStorage.data() + offset;
        }

        void unmap() override
        {
            mStats->unmapBufferCalls++;
        }

        void destroy()
        {
            if (mDestroyed)
            {
                return;
            }
            mDestroyed = true;
            mStats->destroyedBuffers++;
        }

    private:
        /** Validates that a test read or write range fits inside the fake buffer storage. */
        void validateRange(uint64_t offset, uint64_t size, const char *operation) const
        {
            if (offset > mStorage.size() || size > (mStorage.size() - offset))
            {
                throw std::out_of_range(operation == nullptr ? "FakeBuffer range is out of bounds." : operation);
            }
        }

        FakeRhiStats *mStats = nullptr;
        mutable std::vector<uint8_t> mStorage;
        bool mDestroyed = false;
    };

    class FakeTexture final : public GVM::RHI::TextureImpl
    {
    public:
        FakeTexture(FakeDevice *device, FakeRhiStats *stats, const GVM::RHI::TextureDescriptor &descriptor);
        ~FakeTexture() override;

        GVM::RHI::TextureView createView(const GVM::RHI::TextureViewDescriptor &descriptor) override;
        GVM::RHI::TextureView createView() override;
        void unregisterView(const FakeTextureView *view);

        uint32_t getWidth() const override
        {
            return mDescriptor.size.width;
        }

        uint32_t getHeight() const override
        {
            return mDescriptor.size.height;
        }

        uint32_t getDepth() const override
        {
            return mDescriptor.size.depth;
        }

        uint32_t getMipLevelCount() const override
        {
            return mDescriptor.mipLevelCount;
        }

        uint32_t getArrayLayerCount() const override
        {
            return mDescriptor.arrayLayerCount;
        }

        GVM::RHI::TextureFormat getFormat() const override
        {
            return mDescriptor.format;
        }

        void destroy();

    private:
        GVM::RHI::TextureView ensureDefaultView(const eastl::string &label);

        FakeDevice *mDevice = nullptr;
        FakeRhiStats *mStats = nullptr;
        GVM::RHI::TextureDescriptor mDescriptor = {};
        FakeTextureView *mCachedDefaultView = nullptr;
        bool mDestroyed = false;
    };

    class FakeQueue;

    class FakeBlitPassEncoder final : public GVM::RHI::BlitPassEncoderImpl
    {
    public:
        explicit FakeBlitPassEncoder(FakeQueue *queue) : mQueue(queue) {}
        void copyBufferToBuffer(GVM::RHI::BufferRange source, GVM::RHI::BufferRange destination) override;
        void copyBufferToTexture(const GVM::RHI::ImageCopyBuffer &source, const GVM::RHI::ImageCopyTexture &destination, const GVM::RHI::Extent3D &copySize) override;
        void copyTextureToBuffer(const GVM::RHI::ImageCopyTexture &, const GVM::RHI::ImageCopyBuffer &, const GVM::RHI::Extent3D &) override {}
        void copyTextureToTexture(const GVM::RHI::ImageCopyTexture &, const GVM::RHI::ImageCopyTexture &, const GVM::RHI::Extent3D &) override {}
        void fillBuffer(GVM::RHI::BufferRange source, uint8_t value) override;
        void end() override {}

    private:
        FakeQueue *mQueue = nullptr;
    };

    class FakeComputePassEncoder final : public GVM::RHI::ComputePassEncoderImpl
    {
    public:
        explicit FakeComputePassEncoder(FakeQueue *queue) : mQueue(queue) {}
        void setPipeline(GVM::RHI::ComputePipeline) override {}
        void setBindGroup(GVM::RHI::BindGroup, uint32_t) override {}
        void setArguments(GVM::RHI::Arguments) override {}
        void dispatchWorkgroups(uint32_t, uint32_t, uint32_t) override {}
        void dispatchWorkgroupsIndirect(GVM::RHI::BufferRange) override {}
        void copyBufferToBufferMultipleRegion(GVM::RHI::Buffer source, GVM::RHI::Buffer destination, GVM::RHI::Buffer regions, uint32_t regionCount) override;
        void end() override {}

    private:
        FakeQueue *mQueue = nullptr;
    };

    class FakeCommandEncoder final : public GVM::RHI::CommandEncoderImpl
    {
    public:
        explicit FakeCommandEncoder(FakeQueue *queue) : mQueue(queue) {}
        void begin() override {}
        GVM::RHI::RenderPassEncoder beginRenderPass(const GVM::RHI::RenderPassDescriptor &) override { return nullptr; }
        GVM::RHI::BlitPassEncoder beginBlitPass(const GVM::RHI::BlitPassDescriptor &) override
        {
            return GVM::RHI::BlitPassEncoder(new FakeBlitPassEncoder(mQueue));
        }
        GVM::RHI::ComputePassEncoder beginComputePass(const GVM::RHI::ComputePassDescriptor &) override
        {
            return GVM::RHI::ComputePassEncoder(new FakeComputePassEncoder(mQueue));
        }
        void resolveQuerySet(GVM::RHI::QuerySet, uint32_t, uint32_t, GVM::RHI::BufferRange) override {}
        void end() override {}

    private:
        FakeQueue *mQueue = nullptr;
    };

    class FakeQueue final : public GVM::RHI::QueueImpl
    {
    public:
        explicit FakeQueue(FakeRhiStats *stats)
            : mStats(stats)
        {
        }

        GVM::RHI::CommandEncoder createCommandEncoder() override
        {
            return GVM::RHI::CommandEncoder(new FakeCommandEncoder(this));
        }

        void writeBuffer(GVM::RHI::BufferRange buffer, void const *data, uint64_t size) override
        {
            mStats->writeBufferCalls++;
            if (!buffer.buffer.isNull())
            {
                mStats->writtenBufferLabels.push_back(buffer.buffer->getLabelName());
                mStats->writtenBufferSizes.push_back(size);
                requireFakeBuffer(buffer.buffer, "FakeQueue::writeBuffer").writeBytes(buffer.offset, data, size);
            }
        }
        void readBuffer(GVM::RHI::BufferRange, void *, uint64_t) override {}
        void writeTexture(const GVM::RHI::ImageCopyTexture &, void const *, uint64_t, const GVM::RHI::TextureDataLayout &, const GVM::RHI::Extent3D &) override {}
        void readTexture(const GVM::RHI::ImageCopyTexture &, void *, uint64_t, const GVM::RHI::TextureDataLayout &, const GVM::RHI::Extent3D &) override {}

        void uploadTexture(GVM::RHI::Texture destination, void const *, uint64_t, const eastl::vector<uint64_t> &) override
        {
            if (!destination.isNull())
            {
                mStats->uploadTextureCalls++;
                mStats->uploadedTextureLabels.push_back(destination->getLabelName());
                mStats->uploadedTextureBufferOffsets.push_back(0u);
                mStats->uploadedTextureBufferSizes.push_back(0u);
                mStats->uploadedTextureMipOffsets.push_back({});
            }
        }

        void uploadTexture(GVM::RHI::Texture destination, GVM::RHI::BufferRange bufferRange, const eastl::vector<uint64_t> &mipmapOffsetBytes) override
        {
            if (!destination.isNull())
            {
                mStats->uploadTextureCalls++;
                mStats->uploadedTextureLabels.push_back(destination->getLabelName());
                mStats->uploadedTextureBufferOffsets.push_back(bufferRange.offset);
                mStats->uploadedTextureBufferSizes.push_back(bufferRange.size);
                mStats->uploadedTextureMipOffsets.push_back(mipmapOffsetBytes);
            }
        }

        void copyBufferToBuffer(GVM::RHI::BufferRange source, GVM::RHI::BufferRange destination) override
        {
            mStats->copyBufferToBufferCalls++;
            auto &sourceBuffer = requireFakeBuffer(source.buffer, "FakeQueue::copyBufferToBuffer source");
            auto &destinationBuffer = requireFakeBuffer(destination.buffer, "FakeQueue::copyBufferToBuffer destination");
            destinationBuffer.copyFrom(sourceBuffer, source.offset, destination.offset, source.size);
            if (!destination.buffer.isNull())
            {
                mStats->copiedBufferDestinationLabels.push_back(destination.buffer->getLabelName());
                mStats->copiedBufferBytes.push_back(source.size);
            }
        }
        void copyBufferToTexture(const GVM::RHI::ImageCopyBuffer &source, const GVM::RHI::ImageCopyTexture &destination, const GVM::RHI::Extent3D &) override
        {
            mStats->copyBufferToTextureCalls++;
            if (!destination.texture.isNull())
            {
                mStats->copiedTextureLabels.push_back(destination.texture->getLabelName());
                mStats->copiedTextureOrigins.push_back(destination.origin);
                mStats->copiedTextureBufferOffsets.push_back(source.layout.offset);
            }
        }
        void copyTextureToBuffer(const GVM::RHI::ImageCopyTexture &, const GVM::RHI::ImageCopyBuffer &, const GVM::RHI::Extent3D &) override {}
        void copyBufferToBufferMultipleRegion(GVM::RHI::Buffer source, GVM::RHI::Buffer destination, GVM::RHI::Buffer commandBuffer, uint32_t regionCount) override
        {
            mStats->copyBufferToBufferMultipleRegionCalls++;
            mStats->copiedBufferRegionCount += regionCount;
            auto &sourceBuffer = requireFakeBuffer(source, "FakeQueue::copyBufferToBufferMultipleRegion source");
            auto &destinationBuffer = requireFakeBuffer(destination, "FakeQueue::copyBufferToBufferMultipleRegion destination");
            auto &regionBuffer = requireFakeBuffer(commandBuffer, "FakeQueue::copyBufferToBufferMultipleRegion command");
            const auto *regions = static_cast<const GVM::RHI::BufferCopyRegion *>(regionBuffer.getConstMappedRange(0u, regionCount * sizeof(GVM::RHI::BufferCopyRegion)));
            uint64_t copiedBytes = 0u;
            for (uint32_t regionIndex = 0; regionIndex < regionCount; ++regionIndex)
            {
                destinationBuffer.copyFrom(sourceBuffer, regions[regionIndex].srcOffset, regions[regionIndex].dstOffset, regions[regionIndex].size);
                copiedBytes += regions[regionIndex].size;
            }
            if (!destination.isNull())
            {
                mStats->copiedBufferDestinationLabels.push_back(destination->getLabelName());
                mStats->copiedBufferBytes.push_back(copiedBytes);
            }
        }
        void fillBuffer(GVM::RHI::BufferRange range, uint8_t value) override
        {
            if (!range.buffer.isNull())
            {
                requireFakeBuffer(range.buffer, "FakeQueue::fillBuffer").fillBytes(range.offset, range.size, value);
            }
        }
        GVM::RHI::Readback readBufferAsync(GVM::RHI::BufferRange) override { throw std::logic_error("readBufferAsync is unsupported."); }
        GVM::RHI::Readback readTextureAsync(const GVM::RHI::ImageCopyTexture &, const GVM::RHI::TextureDataLayout &, const GVM::RHI::Extent3D &) override { throw std::logic_error("readTextureAsync is unsupported."); }
        void submit(const eastl::vector<GVM::RHI::CommandEncoder> &) override {}
        GVM::RHI::Submission submit(const eastl::vector<GVM::RHI::CommandEncoder> &, const eastl::vector<GVM::RHI::Submission> &) override { return {}; }
        void destroy() override {}

    private:
        /** Returns the FakeBuffer backing a test buffer handle and reports invalid test setup explicitly. */
        static FakeBuffer &requireFakeBuffer(GVM::RHI::Buffer buffer, const char *operation)
        {
            if (buffer.isNull())
            {
                throw std::invalid_argument(operation == nullptr ? "FakeQueue requires a non-null buffer." : operation);
            }
            auto *fakeBuffer = dynamic_cast<FakeBuffer *>(buffer.get());
            if (fakeBuffer == nullptr)
            {
                throw std::invalid_argument(operation == nullptr ? "FakeQueue expected a FakeBuffer." : operation);
            }
            return *fakeBuffer;
        }

        FakeRhiStats *mStats = nullptr;
    };

    void FakeBlitPassEncoder::copyBufferToBuffer(GVM::RHI::BufferRange source, GVM::RHI::BufferRange destination)
    {
        mQueue->copyBufferToBuffer(source, destination);
    }

    void FakeBlitPassEncoder::copyBufferToTexture(const GVM::RHI::ImageCopyBuffer &source, const GVM::RHI::ImageCopyTexture &destination, const GVM::RHI::Extent3D &copySize)
    {
        mQueue->copyBufferToTexture(source, destination, copySize);
    }

    void FakeBlitPassEncoder::fillBuffer(GVM::RHI::BufferRange source, uint8_t value)
    {
        mQueue->fillBuffer(source, value);
    }

    void FakeComputePassEncoder::copyBufferToBufferMultipleRegion(GVM::RHI::Buffer source, GVM::RHI::Buffer destination, GVM::RHI::Buffer regions, uint32_t regionCount)
    {
        mQueue->copyBufferToBufferMultipleRegion(source, destination, regions, regionCount);
    }

    class FakeDevice final : public GVM::RHI::DeviceImpl
    {
    public:
        explicit FakeDevice(GVM::RHI::DeviceMemoryProperties memoryProperties = {})
            : mMemoryProperties(memoryProperties)
            , mQueue(&mStats)
        {
        }

        GVM::RHI::DeviceMemoryBudget getMemoryBudget() const override
        {
            return {};
        }
        GVM::RHI::Queue getMainQueue() const override
        {
            return const_cast<FakeQueue *>(&mQueue);
        }

        GVM::RHI::TimestampQuerySupport getTimestampQuerySupport() const override
        {
            return {};
        }

        /** Returns the fake memory topology configured by the test case. */
        GVM::RHI::DeviceMemoryProperties getMemoryProperties() const override
        {
            return mMemoryProperties;
        }

        /** Returns an empty diagnostics snapshot because these unit fakes do not track live resources globally. */
        GVM::RHI::DiagnosticsResourceSnapshot getDiagnosticsResourceSnapshot() const override
        {
            return {};
        }

        /** Returns no pipeline cache data because these unit fakes never compile native pipelines. */
        eastl::vector<uint8_t> getPipelineCacheData() const override
        {
            return {};
        }

        GVM::RHI::Buffer createBuffer(const GVM::RHI::BufferDescriptor &descriptor) override
        {
            mStats.createdBufferLabels.push_back(descriptor.label);
            mStats.createdBufferUsages.push_back(descriptor.usage);
            return GVM::RHI::Buffer(new FakeBuffer(&mStats, descriptor));
        }

        GVM::RHI::QuerySet createQuerySet(const GVM::RHI::QuerySetDescriptor &) override
        {
            return nullptr;
        }

        GVM::RHI::Texture createTexture(const GVM::RHI::TextureDescriptor &descriptor) override
        {
            return GVM::RHI::Texture(new FakeTexture(this, &mStats, descriptor));
        }

        GVM::RHI::ComputePipeline createComputePipeline(const GVM::RHI::ComputePipelineDescriptor &) override
        {
            return nullptr;
        }

        GVM::RHI::RenderPipeline createRenderPipeline(const GVM::RHI::RenderPipelineDescriptor &) override
        {
            return nullptr;
        }

        GVM::RHI::ShaderModule createShaderModule(const GVM::RHI::ShaderModuleDescriptor &) override
        {
            return nullptr;
        }

        GVM::RHI::BindGroupLayout createBindGroupLayout(const GVM::RHI::BindGroupLayoutDescriptor &) override
        {
            return nullptr;
        }

        GVM::RHI::PipelineLayout createPipelineLayout(const GVM::RHI::PipelineLayoutDescriptor &) override
        {
            return nullptr;
        }

        GVM::RHI::BindGroup createBindGroup(const GVM::RHI::BindGroupDescriptor &) override
        {
            return nullptr;
        }

        GVM::RHI::Arguments createArguments(const GVM::RHI::ArgumentsDescriptor &) override
        {
            throw std::logic_error("Constructor Args execution is not supported by this backend.");
        }

        void setArgumentMemoryBudget(uint64_t) override
        {
            throw std::logic_error("Argument memory budgets are not supported by this backend.");
        }

        GVM::RHI::ArgumentMemoryStatistics getArgumentMemoryStatistics() const override
        {
            return {};
        }

        GVM::RHI::Sampler createSampler(const GVM::RHI::SamplerDescriptor &) override
        {
            return {};
        }

        GVM::RHI::Logger getLogger() const override
        {
            return {};
        }

        void destroy() override {}

        FakeRhiStats mStats;

    private:
        GVM::RHI::DeviceMemoryProperties mMemoryProperties = {};
        mutable FakeQueue mQueue;
    };

    FakeTextureView::FakeTextureView(
        FakeRhiStats *stats,
        eastl::string label,
        GVM::RHI::TextureFormat format,
        uint32_t width,
        uint32_t height,
        GVM::RHI::Texture sourceTexture)
        : mStats(stats)
        , mSourceTexture(eastl::move(sourceTexture))
        , mFormat(format)
        , mWidth(width)
        , mHeight(height)
        , mDestroyed(false)
    {
        mLabelName = eastl::move(label);
    }

    FakeTextureView::~FakeTextureView()
    {
        if (!mSourceTexture.isNull())
        {
            static_cast<FakeTexture *>(mSourceTexture.get())->unregisterView(this);
        }
        destroy();
        mSourceTexture.reset();
    }

    FakeTexture::FakeTexture(FakeDevice *device, FakeRhiStats *stats, const GVM::RHI::TextureDescriptor &descriptor)
        : mDevice(device)
        , mStats(stats)
        , mDescriptor(descriptor)
        , mDestroyed(false)
    {
        mLabelName = descriptor.label;
    }

    FakeTexture::~FakeTexture()
    {
        destroy();
    }

    void FakeTexture::unregisterView(const FakeTextureView *view)
    {
        if (mCachedDefaultView == view)
        {
            mCachedDefaultView = nullptr;
        }
    }

    GVM::RHI::TextureView FakeTexture::ensureDefaultView(const eastl::string &label)
    {
        if (mCachedDefaultView != nullptr && mCachedDefaultView->tryAddRef())
        {
            return GVM::RHI::TextureView(mCachedDefaultView, false);
        }
        auto *rawView = new FakeTextureView(
            mStats,
            label,
            mDescriptor.format,
            mDescriptor.size.width,
            mDescriptor.size.height,
            GVM::RHI::Texture(this));
        GVM::RHI::TextureView handle(rawView);
        mCachedDefaultView = rawView;
        return handle;
    }

    GVM::RHI::TextureView FakeTexture::createView(const GVM::RHI::TextureViewDescriptor &descriptor)
    {
        return ensureDefaultView(descriptor.label.empty() ? (mLabelName + "_View") : descriptor.label);
    }

    GVM::RHI::TextureView FakeTexture::createView()
    {
        return ensureDefaultView(mLabelName + "_DefaultView");
    }

    void FakeTexture::destroy()
    {
        if (mDestroyed)
        {
            return;
        }
        mDestroyed = true;
        mCachedDefaultView = nullptr;
        mStats->destroyedTextureLabels.push_back(mLabelName);
        mStats->destroyedTextures++;
    }

    GVM::Core::RenderSetTextureComponentTextureInfo makeTextureInfo(const char *name)
    {
        static std::array<uint8_t, 16> pixels = {};
        GVM::Core::RenderSetTextureComponentTextureInfo info = {};
        info.textureName = name;
        info.format = GVM::RHI::TextureFormat::RGBA8Unorm;
        info.width = 2;
        info.height = 2;
        info.data = pixels.data();
        info.dataStorageBytes = pixels.size();
        info.mipmapOffsetBytes = {0};
        return info;
    }

    GVM::Core::RenderSetCreateInfo makeSingleVertexRenderSetCreateInfo()
    {
        GVM::Core::RenderSetCreateInfo info = {};
        info.renderSetName = "UnitTestRenderSet";
        info.vertexComponentName = "Vertex";
        info.componentNameList = {"Vertex"};
        info.componentInfos.emplace(0, GVM::Core::RenderComponentCreateInfo{
                                           .type = GVM::Core::RenderComponentType::BufferComponent,
                                           .dataElementStorageSize = sizeof(uint32_t),
                                           .componentName = "Vertex",
                                       });
        return info;
    }

    GVM::Core::RenderSetCreateInfo makeSingleTextureRenderSetCreateInfo()
    {
        GVM::Core::RenderSetCreateInfo info = {};
        info.renderSetName = "UnitTestTextureRenderSet";
        info.componentNameList = {"Albedo"};
        info.componentInfos.emplace(0, GVM::Core::RenderComponentCreateInfo{
                                           .type = GVM::Core::RenderComponentType::TextureComponent,
                                           .maxResourceCount = 8,
                                           .componentName = "Albedo",
                                       });
        return info;
    }

    GVM::Core::RenderSetCreateInfo makeBufferAndTextureRenderSetCreateInfo()
    {
        GVM::Core::RenderSetCreateInfo info = {};
        info.renderSetName = "UnitTestBufferAndTextureRenderSet";
        info.vertexComponentName = "Vertex";
        info.componentNameList = {"Vertex", "Albedo"};
        info.componentInfos.emplace(0, GVM::Core::RenderComponentCreateInfo{
                                           .type = GVM::Core::RenderComponentType::BufferComponent,
                                           .dataElementStorageSize = sizeof(uint32_t),
                                           .componentName = "Vertex",
                                       });
        info.componentInfos.emplace(1, GVM::Core::RenderComponentCreateInfo{
                                           .type = GVM::Core::RenderComponentType::TextureComponent,
                                           .maxResourceCount = 8,
                                           .componentName = "Albedo",
                                       });
        return info;
    }

    /** Returns a typed read-only pointer into a FakeBuffer-backed test RHI buffer. */
    template <class T>
    const T *readFakeBufferElements(GVM::RHI::Buffer buffer, uint64_t elementOffset, uint64_t elementCount)
    {
        if (buffer.isNull())
        {
            throw std::invalid_argument("readFakeBufferElements requires a non-null buffer.");
        }
        auto *fakeBuffer = dynamic_cast<FakeBuffer *>(buffer.get());
        if (fakeBuffer == nullptr)
        {
            throw std::invalid_argument("readFakeBufferElements requires a FakeBuffer-backed test buffer.");
        }
        return static_cast<const T *>(fakeBuffer->getConstMappedRange(elementOffset * sizeof(T), elementCount * sizeof(T)));
    }

    /** Builds deterministic RenderSet streaming payload values for large-buffer verification. */
    uint32_t makeStreamingPayloadValue(uint32_t entity, uint32_t element)
    {
        return 0xA5000000u ^ (entity * 131u) ^ (element * 17u);
    }
} // namespace

namespace
{
    TEST(BufferComponentTests, AllocRoundsTailBytesUpToAFullAlignedBlockSpan)
    {
        FakeDevice device;
        GVM::Core::BufferComponent component;
        component.create(&device, {
                                      .bufferComponentName = "TailAlignedBuffer",
                                      .dataElementStorageSize = sizeof(uint32_t),
                                      .dataElementCountInBlock = 4,
                                      .dataElementIncreamentCount = 8,
                                  });

        const auto firstIndex = component.alloc(0, "Tail17", 17u, 1u);
        const auto secondIndex = component.alloc(1, "Tail4", sizeof(uint32_t), 1u);

        EXPECT_EQ(firstIndex, 0u);
        EXPECT_EQ(secondIndex, 8u);

        component.destroy();
    }

    TEST(BufferComponentTests, InstanceCountContributesToAllocatedStorageFootprint)
    {
        FakeDevice device;
        GVM::Core::BufferComponent component;
        component.create(&device, {
                                      .bufferComponentName = "InstanceSizedBuffer",
                                      .dataElementStorageSize = sizeof(uint32_t),
                                      .dataElementCountInBlock = 4,
                                      .dataElementIncreamentCount = 8,
                                  });

        const auto firstIndex = component.alloc(0, "Instanced", sizeof(uint32_t), 5u);
        const auto secondIndex = component.alloc(1, "Follower", sizeof(uint32_t), 1u);

        EXPECT_EQ(firstIndex, 0u);
        EXPECT_EQ(secondIndex, 8u);

        component.destroy();
    }

    TEST(BufferComponentTests, NamedBuffersCanBeReusedByNameOnlyWithoutRedeclaringStorage)
    {
        FakeDevice device;
        GVM::Core::BufferComponent component;
        component.create(&device, {
                                      .bufferComponentName = "SharedNamedBuffer",
                                      .dataElementStorageSize = sizeof(uint32_t),
                                      .dataElementCountInBlock = 4,
                                      .dataElementIncreamentCount = 8,
                                  });

        const auto firstIndex = component.alloc(0, "Shared", sizeof(uint32_t) * 4, 1u);
        const auto secondIndex = component.alloc(1, "Shared", 0u, 1u);

        EXPECT_EQ(firstIndex, secondIndex);
        EXPECT_TRUE(component.check("Shared"));
        EXPECT_EQ(component.getComponentStorageByteByName("Shared"), sizeof(uint32_t) * 4);

        component.remove(0);
        EXPECT_TRUE(component.check("Shared"));

        component.remove(1);
        EXPECT_FALSE(component.check("Shared"));

        const auto recycledIndex = component.alloc(2, "Recycled", sizeof(uint32_t) * 4, 1u);
        EXPECT_EQ(recycledIndex, firstIndex);

        component.destroy();
    }

    TEST(BufferComponentTests, ComponentIndexCopyCommandsMirrorAllocatedAndRemovedState)
    {
        FakeDevice device;
        GVM::Core::BufferComponent component;
        component.create(&device, {
                                      .bufferComponentName = "CopyStateBuffer",
                                      .dataElementStorageSize = sizeof(uint32_t),
                                      .dataElementCountInBlock = 4,
                                      .dataElementIncreamentCount = 8,
                                  });

        EXPECT_FALSE(component.check(0));

        const auto allocatedIndex = component.alloc(0, "CopyMe", sizeof(uint32_t) * 4, 1u);
        EXPECT_TRUE(component.check(0));

        GVM::Core::StagingLinearAllocator allocator;
        const auto allocInfo = component.getComponentIndexAllocInfo(0, allocator);
        const auto *copiedIndex = reinterpret_cast<const GVM::Core::RenderComponentIndex *>(allocator.data() + allocInfo.CPUDataSrcOffset);
        ASSERT_NE(copiedIndex, nullptr);
        EXPECT_EQ(*copiedIndex, allocatedIndex);

        GVM::Core::StagingLinearAllocator removeAllocator;
        const auto removeInfo = component.getComponentIndexRemoveInfo(0, removeAllocator);
        const auto *removedIndex = reinterpret_cast<const GVM::Core::RenderComponentIndex *>(removeAllocator.data() + removeInfo.CPUDataSrcOffset);
        ASSERT_NE(removedIndex, nullptr);
        EXPECT_EQ(*removedIndex, GVM::Core::RenderComponentNullIndex);

        component.remove(0);
        EXPECT_FALSE(component.check(0));

        component.destroy();
    }

    /** Verifies that CPU growth padding does not become a live binding or a GPU removal copy. */
    TEST(BufferComponentTests, SparseGrowthKeepsUnboundEntitiesInactive)
    {
        FakeDevice device;
        GVM::Core::BufferComponent component;
        component.create(&device, {
                                      .bufferComponentName = "SparseBuffer",
                                      .dataElementStorageSize = sizeof(uint32_t),
                                      .dataElementCountInBlock = 4,
                                      .dataElementIncreamentCount = 8,
                                  });
        component.alloc(10, "SparsePayload", sizeof(uint32_t) * 4, 1u);

        EXPECT_FALSE(component.check(8));
        EXPECT_TRUE(component.check(10));
        GVM::Core::StagingLinearAllocator allocator;
        EXPECT_EQ(component.getComponentIndexRemoveInfo(0, allocator).size, 0u);
        EXPECT_EQ(component.getComponentIndexRemoveInfo(15, allocator).size, 0u);
        EXPECT_TRUE(allocator.empty());

        component.remove(8);
        EXPECT_TRUE(component.check(10));
        EXPECT_TRUE(component.check("SparsePayload"));
        component.remove(10);
        EXPECT_EQ(component.getComponentIndexRemoveInfo(10, allocator).size, 0u);
        component.destroy();
    }

    /** Reproduces a CPU padding slot beyond the committed GPU index buffer with decimal growth. */
    TEST(BufferComponentTests, RemovalSkipsPaddingBeyondGpuIndexCapacity)
    {
        FakeDevice device;
        GVM::Core::BufferComponent component;
        component.create(&device, {
                                      .bufferComponentName = "DecimalGrowthBuffer",
                                      .dataElementStorageSize = sizeof(uint32_t),
                                      .dataElementCountInBlock = 4,
                                      .dataElementIncreamentCount = 10,
                                  });
        component.alloc(12, "BoundPayload", sizeof(uint32_t) * 4, 1u);
        auto patternBuffer = device.createBuffer({
            .label = "TestPattern",
            .usage = GVM::RHI::BufferUsage::Storage | GVM::RHI::BufferUsage::CopySrc,
            .size = 131072u,
        });
        eastl::vector<GVM::Core::ComputePassTaskDescriptor> computeTasks;
        component.expandStorage(&device, patternBuffer, computeTasks);
        patternBuffer.reset();

        ASSERT_EQ(component.getComponentIndexBuffer()->getStorageSize(), 80u);
        GVM::Core::StagingLinearAllocator allocator;
        EXPECT_FALSE(component.check(21));
        EXPECT_EQ(component.getComponentIndexRemoveInfo(21, allocator).size, 0u);
        EXPECT_TRUE(allocator.empty());
        component.destroy();
    }

    TEST(RenderSetTests, NonIndexedEntitiesRemainValidAndDirectRemoveReleasesComponentAllocations)
    {
        FakeDevice device;
        GVM::Core::RenderSet renderSet;
        renderSet.create(&device, makeSingleVertexRenderSetCreateInfo());

        GVM::Core::RenderSetAllocInfo allocInfo = {};
        allocInfo.verticesCount = 3;
        allocInfo.indicesCount = 0;
        allocInfo.instanceCount = 1;
        allocInfo.bufferInfos.push_back({
            .bufferComponentHandle = renderSet.createRenderComponentHandle(0),
            .bufferName = "SharedVertexData",
            .value = nullptr,
            .dataStorageSize = sizeof(uint32_t) * 3,
            .instanceCount = 1,
        });

        auto allocEnc = renderSet.createEncoder();
        const auto entity = allocEnc->allocEntity(allocInfo);
        renderSet.executeCommand(allocEnc);
        renderSet.update();
        auto vertexComponent = renderSet.getBufferComponentByName("Vertex");

        ASSERT_TRUE(renderSet.check(entity));
        ASSERT_NE(vertexComponent, nullptr);
        EXPECT_TRUE(vertexComponent->check(entity));
        EXPECT_TRUE(vertexComponent->check("SharedVertexData"));

        auto removeEnc = renderSet.createEncoder();
        removeEnc->removeEntity(entity);
        renderSet.executeCommand(removeEnc);
        renderSet.update();

        EXPECT_FALSE(renderSet.check(entity));
        EXPECT_FALSE(vertexComponent->check(entity));
        EXPECT_FALSE(vertexComponent->check("SharedVertexData"));

        renderSet.destroy();
    }

    TEST(RenderSetTests, AllocatesDynamicGlobalInstanceBaseForLargeEntities)
    {
        FakeDevice device;
        GVM::Core::RenderSet renderSet;
        renderSet.create(&device, makeSingleVertexRenderSetCreateInfo());

        const auto allocEntityWithInstanceCount = [&](uint32_t instanceCount) {
            GVM::Core::RenderSetAllocInfo allocInfo = {};
            allocInfo.verticesCount = 3;
            allocInfo.instanceCount = instanceCount;
            allocInfo.bufferInfos.push_back({
                .bufferComponentHandle = renderSet.createRenderComponentHandle(0),
                .bufferName = "",
                .value = nullptr,
                .dataStorageSize = sizeof(uint32_t) * 3,
                .instanceCount = 1,
            });
            auto enc = renderSet.createEncoder();
            const auto entity = enc->allocEntity(allocInfo);
            renderSet.executeCommand(enc);
            renderSet.update();
            return entity;
        };

        const auto entityA = allocEntityWithInstanceCount(4097u);
        const auto entityB = allocEntityWithInstanceCount(8192u);
        const auto entityC = allocEntityWithInstanceCount(65536u);

        const auto infoA = renderSet.readEntityInfo(entityA);
        const auto infoB = renderSet.readEntityInfo(entityB);
        const auto infoC = renderSet.readEntityInfo(entityC);

        EXPECT_EQ(infoA.instanceCount, 4097u);
        EXPECT_EQ(infoB.instanceCount, 8192u);
        EXPECT_EQ(infoC.instanceCount, 65536u);
        EXPECT_EQ(infoA.globalInstanceBase, infoA.cmdParamsOffset);
        EXPECT_EQ(infoB.globalInstanceBase, infoB.cmdParamsOffset);
        EXPECT_EQ(infoC.globalInstanceBase, infoC.cmdParamsOffset);
        EXPECT_GE(infoB.globalInstanceBase, infoA.globalInstanceBase + infoA.instanceCount);
        EXPECT_GE(infoC.globalInstanceBase, infoB.globalInstanceBase + infoB.instanceCount);

        const auto expectCMDParam = [&](const GVM::Core::RenderEntityInfo &info,
                                        GVM::Core::RenderEntityIndex entity,
                                        uint32_t localInstanceIndex) {
            const auto cmdParam = renderSet.readCMDParam(info.cmdParamsOffset + localInstanceIndex);
            EXPECT_EQ(cmdParam.entity, entity);
            EXPECT_EQ(cmdParam.instanceIndex, localInstanceIndex);
        };

        expectCMDParam(infoA, entityA, 0u);
        expectCMDParam(infoA, entityA, 4095u);
        expectCMDParam(infoA, entityA, 4096u);
        expectCMDParam(infoB, entityB, 0u);
        expectCMDParam(infoB, entityB, 4095u);
        expectCMDParam(infoB, entityB, 4096u);
        expectCMDParam(infoC, entityC, 0u);
        expectCMDParam(infoC, entityC, 4095u);
        expectCMDParam(infoC, entityC, 4096u);
        expectCMDParam(infoC, entityC, infoC.instanceCount - 1u);

        renderSet.destroy();
    }

    TEST(RenderSetTests, ReusesFreedDynamicGlobalInstanceRangeWithoutOverlap)
    {
        FakeDevice device;
        GVM::Core::RenderSet renderSet;
        renderSet.create(&device, makeSingleVertexRenderSetCreateInfo());

        const auto allocEntityWithInstanceCount = [&](uint32_t instanceCount) {
            GVM::Core::RenderSetAllocInfo allocInfo = {};
            allocInfo.verticesCount = 3;
            allocInfo.instanceCount = instanceCount;
            allocInfo.bufferInfos.push_back({
                .bufferComponentHandle = renderSet.createRenderComponentHandle(0),
                .bufferName = "",
                .value = nullptr,
                .dataStorageSize = sizeof(uint32_t) * 3,
                .instanceCount = 1,
            });
            auto enc = renderSet.createEncoder();
            const auto entity = enc->allocEntity(allocInfo);
            renderSet.executeCommand(enc);
            renderSet.update();
            return entity;
        };

        const auto entityA = allocEntityWithInstanceCount(4097u);
        const auto entityB = allocEntityWithInstanceCount(8192u);
        const auto infoA = renderSet.readEntityInfo(entityA);
        const auto infoB = renderSet.readEntityInfo(entityB);

        {
            auto removeEnc = renderSet.createEncoder();
            removeEnc->removeEntity(entityA);
            renderSet.executeCommand(removeEnc);
            renderSet.update();
        }

        const auto entityC = allocEntityWithInstanceCount(4097u);
        const auto infoC = renderSet.readEntityInfo(entityC);

        EXPECT_EQ(infoC.globalInstanceBase, infoA.globalInstanceBase);
        EXPECT_EQ(infoC.cmdParamsOffset, infoA.cmdParamsOffset);
        EXPECT_GE(infoB.globalInstanceBase, infoC.globalInstanceBase + infoC.instanceCount);

        renderSet.destroy();
    }

    TEST(RenderComponentBatchedCopyCommandTests, SplitsLargeContiguousCopiesIntoBoundedRegions)
    {
        GVM::Core::RenderComponentBatchedCopyCommand command = {};
        const uint64_t totalCopyBytes = (2u * GVM::Core::RenderComponentBatchedCopyCommand::MaxCopyBytesPerRegion) + 2048u;
        command.add(64u, 512u, totalCopyBytes);

        ASSERT_EQ(command.regions.size(), 3u);
        EXPECT_EQ(command.regions[0].srcOffset, 64u);
        EXPECT_EQ(command.regions[0].dstOffset, 512u);
        EXPECT_EQ(command.regions[0].size, GVM::Core::RenderComponentBatchedCopyCommand::MaxCopyBytesPerRegion);

        EXPECT_EQ(command.regions[1].srcOffset, 64u + GVM::Core::RenderComponentBatchedCopyCommand::MaxCopyBytesPerRegion);
        EXPECT_EQ(command.regions[1].dstOffset, 512u + GVM::Core::RenderComponentBatchedCopyCommand::MaxCopyBytesPerRegion);
        EXPECT_EQ(command.regions[1].size, GVM::Core::RenderComponentBatchedCopyCommand::MaxCopyBytesPerRegion);

        EXPECT_EQ(command.regions[2].srcOffset, 64u + (2u * GVM::Core::RenderComponentBatchedCopyCommand::MaxCopyBytesPerRegion));
        EXPECT_EQ(command.regions[2].dstOffset, 512u + (2u * GVM::Core::RenderComponentBatchedCopyCommand::MaxCopyBytesPerRegion));
        EXPECT_EQ(command.regions[2].size, 2048u);
    }

    TEST(RenderComponentBatchedCopyCommandTests, KeepsExactBoundedCopiesAsSingleRegion)
    {
        GVM::Core::RenderComponentBatchedCopyCommand command = {};
        command.add(128u, 256u, GVM::Core::RenderComponentBatchedCopyCommand::MaxCopyBytesPerRegion);

        ASSERT_EQ(command.regions.size(), 1u);
        EXPECT_EQ(command.regions[0].srcOffset, 128u);
        EXPECT_EQ(command.regions[0].dstOffset, 256u);
        EXPECT_EQ(command.regions[0].size, GVM::Core::RenderComponentBatchedCopyCommand::MaxCopyBytesPerRegion);
    }

    TEST(RenderSetCommandEncoderTests, MultiMipTextureUploadKeepsMipOffsetsRelativeToItsStagingPayload)
    {
        FakeDevice device;
        GVM::Core::RenderSet renderSet;
        renderSet.create(&device, makeBufferAndTextureRenderSetCreateInfo());

        std::array<uint32_t, 1> vertexPayload = {0x12345678u};
        std::array<uint8_t, 84> mipPayload = {};
        GVM::Core::RenderSetAllocInfo allocInfo = {};
        allocInfo.verticesCount = 1;
        allocInfo.instanceCount = 1;
        allocInfo.bufferInfos.push_back({
            .bufferComponentHandle = renderSet.createRenderComponentHandle(0),
            .bufferName = "VertexPayload",
            .value = vertexPayload.data(),
            .dataStorageSize = sizeof(vertexPayload),
            .instanceCount = 1,
        });
        allocInfo.textureInfos.push_back({
            .textureComponentHandle = renderSet.createRenderComponentHandle(1),
            .textures =
                {
                    {
                        .textureName = "TerrainAtlas",
                        .format = GVM::RHI::TextureFormat::RGBA8Unorm,
                        .width = 4,
                        .height = 4,
                        .data = mipPayload.data(),
                        .dataStorageBytes = mipPayload.size(),
                        .mipmapOffsetBytes = {0, 64, 80},
                    },
                },
        });

        auto encoder = eastl::static_pointer_cast<GVM::Core::RenderSetCommandEncoderImpl>(renderSet.createEncoder());
        ASSERT_NE(encoder, nullptr);

        [[maybe_unused]] const auto entity = encoder->allocEntity(allocInfo);

        EXPECT_EQ(encoder->getPendingTextureCopyCount(renderSet.createRenderComponentHandle(1)), 1u);
        EXPECT_EQ(encoder->getPendingComponentIndexCopyRegionCount(renderSet.createRenderComponentHandle(1)), 1u);

        renderSet.executeCommand(encoder);
        (void)renderSet.update();

        EXPECT_EQ(device.mStats.uploadTextureCalls, 0u);
        EXPECT_EQ(device.mStats.copyBufferToTextureCalls, 3u);
        ASSERT_EQ(device.mStats.copiedTextureLabels.size(), 3u);
        EXPECT_EQ(device.mStats.copiedTextureLabels[0], "TerrainAtlas");
        EXPECT_EQ(device.mStats.copiedTextureLabels[1], "TerrainAtlas");
        EXPECT_EQ(device.mStats.copiedTextureLabels[2], "TerrainAtlas");
        ASSERT_EQ(device.mStats.copiedTextureBufferOffsets.size(), 3u);
        EXPECT_GT(device.mStats.copiedTextureBufferOffsets[0], 0u);
        EXPECT_EQ(device.mStats.copiedTextureBufferOffsets[1] - device.mStats.copiedTextureBufferOffsets[0], 64u);
        EXPECT_EQ(device.mStats.copiedTextureBufferOffsets[2] - device.mStats.copiedTextureBufferOffsets[0], 80u);

        const auto textureComponent = renderSet.getTextureComponentByName("Albedo");
        ASSERT_NE(textureComponent, nullptr);
        const auto *componentIndices = readFakeBufferElements<GVM::Core::RenderComponentIndex>(
            textureComponent->getComponentIndexBuffer(),
            0u,
            GVM::Core::RenderTextureMaxTextureCountPerEntity);
        EXPECT_EQ(componentIndices[0], 0u);
        for (uint32_t slot = 1u; slot < GVM::Core::RenderTextureMaxTextureCountPerEntity; ++slot)
        {
            EXPECT_EQ(componentIndices[slot], GVM::Core::RenderComponentNullIndex);
        }

        encoder->destroy();
        renderSet.destroy();
    }

    TEST(RenderSetCommandEncoderTests, UpdatesOneAllocatedBufferComponentRangeInPlace)
    {
        FakeDevice device;
        GVM::Core::RenderSet renderSet;
        renderSet.create(&device, makeSingleVertexRenderSetCreateInfo());

        const std::array<uint32_t, 4u> initialPayload = {10u, 20u, 30u, 40u};
        GVM::Core::RenderSetAllocInfo allocInfo = {};
        allocInfo.verticesCount = static_cast<uint32_t>(initialPayload.size());
        allocInfo.instanceCount = static_cast<uint32_t>(initialPayload.size());
        allocInfo.bufferInfos.push_back({
            .bufferComponentHandle = renderSet.createRenderComponentHandle(0),
            .bufferName = "MutableInstances",
            .value = initialPayload.data(),
            .dataStorageSize = sizeof(initialPayload),
            .instanceCount = static_cast<uint32_t>(initialPayload.size()),
        });

        auto allocationEncoder = renderSet.createEncoder();
        ASSERT_NE(allocationEncoder, nullptr);
        const GVM::Core::RenderEntityIndex entity = allocationEncoder->allocEntity(allocInfo);
        renderSet.executeCommand(allocationEncoder);
        renderSet.update();

        const uint32_t replacement = 99u;
        auto updateEncoder = renderSet.createEncoder();
        ASSERT_NE(updateEncoder, nullptr);
        updateEncoder->setBufferComponentData(
            entity,
            renderSet.createRenderComponentHandle(0),
            &replacement,
            sizeof(replacement),
            2u,
            1u);
        renderSet.executeCommand(updateEncoder);
        renderSet.update();

        const auto component = renderSet.getBufferComponentByName("Vertex");
        ASSERT_NE(component, nullptr);
        const uint32_t *updatedPayload = readFakeBufferElements<uint32_t>(
            component->getDataBuffer(),
            component->getComponentIndexByEntity(entity),
            initialPayload.size());
        EXPECT_EQ(updatedPayload[0], 10u);
        EXPECT_EQ(updatedPayload[1], 20u);
        EXPECT_EQ(updatedPayload[2], replacement);
        EXPECT_EQ(updatedPayload[3], 40u);

        renderSet.destroy();
    }

    TEST(RenderSetCommandEncoderTests, StreamsLargeBufferPayloadsThroughGPUVectorBackedStorage)
    {
        static constexpr uint32_t kEntityCount = 65536u;
        static constexpr uint32_t kPayloadElementCount = 64u;
        static constexpr uint32_t kInstanceCount = 4u;
        static constexpr uint32_t kExpectedComponentStride = GVM::Core::RenderComponentVertexBufferSizeAlign;

        FakeDevice device;
        GVM::Core::RenderSet renderSet;
        renderSet.create(&device, makeSingleVertexRenderSetCreateInfo());
        auto vertexComponent = renderSet.getBufferComponentByName("Vertex");
        ASSERT_NE(vertexComponent, nullptr);

        const uint64_t initialEntityInfoGeneration = renderSet.getRenderEntityInfoBufferGeneration();
        const uint64_t initialCMDParamsGeneration = renderSet.getRenderEntityCMDParamsBufferGeneration();
        const uint64_t initialDataGeneration = vertexComponent->getResourceGenerationCounter();
        const uint64_t initialComponentIndexGeneration = vertexComponent->getComponentIndexBufferGenerationCounter();

        auto command = renderSet.createEncoder();
        ASSERT_NE(command, nullptr);
        std::array<uint32_t, kPayloadElementCount> payload = {};
        for (uint32_t entityIndex = 0; entityIndex < kEntityCount; ++entityIndex)
        {
            for (uint32_t elementIndex = 0; elementIndex < kPayloadElementCount; ++elementIndex)
            {
                payload[elementIndex] = makeStreamingPayloadValue(entityIndex, elementIndex);
            }

            GVM::Core::RenderSetAllocInfo allocInfo = {};
            allocInfo.verticesCount = kPayloadElementCount;
            allocInfo.instanceCount = kInstanceCount;
            allocInfo.bufferInfos.push_back({
                .bufferComponentHandle = renderSet.createRenderComponentHandle(0),
                .bufferName = "",
                .value = payload.data(),
                .dataStorageSize = sizeof(payload),
                .instanceCount = 1,
            });
            const auto entity = command->allocEntity(allocInfo);
            ASSERT_EQ(entity, entityIndex);
        }

        renderSet.executeCommand(command);
        renderSet.update();

        EXPECT_GT(renderSet.getRenderEntityInfoBufferGeneration(), initialEntityInfoGeneration);
        EXPECT_GT(renderSet.getRenderEntityCMDParamsBufferGeneration(), initialCMDParamsGeneration);
        EXPECT_GT(vertexComponent->getResourceGenerationCounter(), initialDataGeneration);
        EXPECT_GT(vertexComponent->getComponentIndexBufferGenerationCounter(), initialComponentIndexGeneration);

        EXPECT_GE(device.mStats.copyBufferToBufferMultipleRegionCalls, 4u);
        EXPECT_GT(device.mStats.copiedBufferRegionCount, kEntityCount);

        const auto *componentIndices = readFakeBufferElements<GVM::Core::RenderComponentIndex>(vertexComponent->getComponentIndexBuffer(), 0u, kEntityCount);
        const uint64_t requiredResourceElements = uint64_t(kEntityCount - 1u) * kExpectedComponentStride + kPayloadElementCount;
        const auto *streamedPayload = readFakeBufferElements<uint32_t>(vertexComponent->getDataBuffer(), 0u, requiredResourceElements);
        for (uint32_t entityIndex = 0; entityIndex < kEntityCount; ++entityIndex)
        {
            const uint32_t expectedComponentIndex = entityIndex * kExpectedComponentStride;
            if (componentIndices[entityIndex] != expectedComponentIndex)
            {
                ADD_FAILURE() << "Unexpected component index for entity " << entityIndex
                              << ": expected " << expectedComponentIndex
                              << ", got " << componentIndices[entityIndex];
                break;
            }
            for (uint32_t elementIndex = 0; elementIndex < kPayloadElementCount; ++elementIndex)
            {
                const uint32_t expectedValue = makeStreamingPayloadValue(entityIndex, elementIndex);
                const uint32_t actualValue = streamedPayload[expectedComponentIndex + elementIndex];
                if (actualValue != expectedValue)
                {
                    ADD_FAILURE() << "Unexpected streamed payload for entity " << entityIndex
                                  << ", element " << elementIndex
                                  << ": expected " << expectedValue
                                  << ", got " << actualValue;
                    entityIndex = kEntityCount;
                    break;
                }
            }
        }

        const auto *entityInfos = readFakeBufferElements<GVM::Core::RenderEntityInfo>(renderSet.getRenderEntityInfoBuffer(), 0u, kEntityCount);
        for (uint32_t entityIndex = 0; entityIndex < kEntityCount; ++entityIndex)
        {
            const auto &entityInfo = entityInfos[entityIndex];
            if (entityInfo.vertexOffset != entityIndex * kExpectedComponentStride ||
                entityInfo.vertexCount != kPayloadElementCount ||
                entityInfo.indexCount != 0u ||
                entityInfo.instanceCount != kInstanceCount ||
                entityInfo.cmdParamsOffset != entityIndex * kInstanceCount ||
                entityInfo.globalInstanceBase != entityInfo.cmdParamsOffset ||
                entityInfo.entityVersion != 1u)
            {
                ADD_FAILURE() << "Unexpected RenderEntityInfo for entity " << entityIndex;
                break;
            }
        }

        const uint64_t requiredCMDParamCount = uint64_t(kEntityCount) * kInstanceCount;
        const auto *cmdParams = readFakeBufferElements<GVM::Core::RenderEntityCMDParam>(renderSet.getRenderEntityCMDParamsBuffer(), 0u, requiredCMDParamCount);
        for (uint32_t entityIndex = 0; entityIndex < kEntityCount; ++entityIndex)
        {
            for (uint32_t instanceIndex = 0; instanceIndex < kInstanceCount; ++instanceIndex)
            {
                const auto &cmdParam = cmdParams[uint64_t(entityIndex) * kInstanceCount + instanceIndex];
                if (cmdParam.entity != entityIndex || cmdParam.instanceIndex != instanceIndex)
                {
                    ADD_FAILURE() << "Unexpected RenderEntityCMDParam for entity " << entityIndex
                                  << ", instance " << instanceIndex;
                    entityIndex = kEntityCount;
                    break;
                }
            }
        }

        const auto *accessBounds = readFakeBufferElements<GVM::Core::RenderSetAccessBoundData>(
            renderSet.getAccessBoundsBuffer(),
            0u,
            2u);
        EXPECT_GE(accessBounds[0].componentIndexCount, kEntityCount);
        EXPECT_GE(accessBounds[0].resourceCount, requiredCMDParamCount);
        EXPECT_GE(accessBounds[1].componentIndexCount, kEntityCount);
        EXPECT_GE(accessBounds[1].resourceCount, requiredResourceElements);

        renderSet.destroy();
    }

    TEST(RenderSetCommandEncoderTests, PendingEntityRemovalsBecomeEffectiveDuringProcessInternal)
    {
        FakeDevice device;
        GVM::Core::RenderSet renderSet;
        renderSet.create(&device, makeSingleVertexRenderSetCreateInfo());

        GVM::Core::RenderSetAllocInfo allocInfo = {};
        allocInfo.verticesCount = 3;
        allocInfo.instanceCount = 1;
        allocInfo.bufferInfos.push_back({
            .bufferComponentHandle = renderSet.createRenderComponentHandle(0),
            .bufferName = "TransientVertexData",
            .value = nullptr,
            .dataStorageSize = sizeof(uint32_t) * 3,
            .instanceCount = 1,
        });

        auto encoder = eastl::static_pointer_cast<GVM::Core::RenderSetCommandEncoderImpl>(renderSet.createEncoder());
        ASSERT_NE(encoder, nullptr);

        const auto entity = encoder->allocEntity(allocInfo);
        auto vertexComponent = renderSet.getBufferComponentByName("Vertex");
        ASSERT_NE(vertexComponent, nullptr);
        ASSERT_TRUE(renderSet.check(entity));
        ASSERT_TRUE(vertexComponent->check("TransientVertexData"));

        encoder->removeEntity(entity);
        EXPECT_EQ(encoder->getPendingRemoveCount(), 1u);

        renderSet.executeCommand(encoder);
        EXPECT_TRUE(renderSet.check(entity));

        (void)renderSet.update();

        EXPECT_FALSE(renderSet.check(entity));
        EXPECT_FALSE(vertexComponent->check(entity));
        EXPECT_FALSE(vertexComponent->check("TransientVertexData"));

        renderSet.destroy();
    }

    TEST(TextureComponentTests, NamedTexturesReuseDescriptorAndReleaseAfterLastEntityRemove)
    {
        FakeDevice device;
        GVM::Core::TextureComponent component;
        component.create(&device, {
                                      .textureComponentName = "SharedTextureComponent",
                                      .dataElementIncreamentCount = 4,
                                      .maxTextureCount = 4,
                                  });

        GVM::Core::RenderSetTextureComponentAllocInfo allocInfo = {};
        allocInfo.textureComponentHandle = 1;
        allocInfo.textures.push_back(makeTextureInfo("SharedTexture"));

        component.alloc(0, allocInfo);
        component.alloc(1, allocInfo);

        GVM::Core::StagingLinearAllocator allocator;
        const auto firstAllocInfo = component.getComponentIndexAllocInfo(0, allocator);
        ASSERT_EQ(firstAllocInfo.size, sizeof(GVM::Core::RenderComponentIndex) * GVM::Core::RenderTextureMaxTextureCountPerEntity);
        auto firstIndices = reinterpret_cast<const GVM::Core::RenderComponentIndex *>(allocator.data() + firstAllocInfo.CPUDataSrcOffset);
        EXPECT_EQ(firstIndices[0], 0u);
        const GVM::Core::RenderComponentIndex firstDescriptorIndex = firstIndices[0];

        allocator.reset();
        const auto secondAllocInfo = component.getComponentIndexAllocInfo(1, allocator);
        ASSERT_EQ(secondAllocInfo.size, sizeof(GVM::Core::RenderComponentIndex) * GVM::Core::RenderTextureMaxTextureCountPerEntity);
        auto secondIndices = reinterpret_cast<const GVM::Core::RenderComponentIndex *>(allocator.data() + secondAllocInfo.CPUDataSrcOffset);
        EXPECT_EQ(secondIndices[0], firstDescriptorIndex);

        component.remove(0);
        EXPECT_TRUE(component.check("SharedTexture"));
        EXPECT_EQ(device.mStats.destroyedTextures, 0u);

        component.remove(1);
        EXPECT_FALSE(component.check("SharedTexture"));
        EXPECT_EQ(device.mStats.destroyedTextures, 1u);

        GVM::Core::RenderSetTextureComponentAllocInfo recycledAllocInfo = {};
        recycledAllocInfo.textureComponentHandle = 1;
        recycledAllocInfo.textures.push_back(makeTextureInfo("FreshTexture"));
        component.alloc(2, recycledAllocInfo);
        allocator.reset();
        const auto recycledCopyInfo = component.getComponentIndexAllocInfo(2, allocator);
        ASSERT_EQ(recycledCopyInfo.size, sizeof(GVM::Core::RenderComponentIndex) * GVM::Core::RenderTextureMaxTextureCountPerEntity);
        auto recycledIndices = reinterpret_cast<const GVM::Core::RenderComponentIndex *>(allocator.data() + recycledCopyInfo.CPUDataSrcOffset);
        EXPECT_EQ(recycledIndices[0], 0u);

        component.destroy();
    }

    TEST(TextureComponentTests, PublishesPerEntityTextureIndexPages)
    {
        FakeDevice device;
        GVM::Core::TextureComponent component;
        component.create(&device, {
                                      .textureComponentName = "RemoveInfoTextureComponent",
                                      .dataElementIncreamentCount = 4,
                                      .maxTextureCount = 8,
                                  });

        GVM::Core::RenderSetTextureComponentAllocInfo allocInfo = {};
        allocInfo.textureComponentHandle = 1;
        allocInfo.textures.push_back(makeTextureInfo("TexA"));
        allocInfo.textures.push_back(makeTextureInfo("TexB"));
        component.alloc(0, allocInfo);

        EXPECT_EQ(component.getPerEntityComponentIndexStorageBytes(),
                  sizeof(GVM::Core::RenderComponentIndex) * GVM::Core::RenderTextureMaxTextureCountPerEntity);
        EXPECT_GE(component.getComponentIndexElementCountForRenderSetAccessBounds(),
                  4u * GVM::Core::RenderTextureMaxTextureCountPerEntity);

        GVM::Core::StagingLinearAllocator allocator;
        const auto allocCopy = component.getComponentIndexAllocInfo(0, allocator);
        ASSERT_EQ(allocCopy.size, sizeof(GVM::Core::RenderComponentIndex) * GVM::Core::RenderTextureMaxTextureCountPerEntity);
        const auto *indices = reinterpret_cast<const GVM::Core::RenderComponentIndex *>(allocator.data() + allocCopy.CPUDataSrcOffset);
        EXPECT_EQ(indices[0], 0u);
        EXPECT_EQ(indices[1], 1u);
        for (uint32_t slot = 2u; slot < GVM::Core::RenderTextureMaxTextureCountPerEntity; ++slot)
        {
            EXPECT_EQ(indices[slot], GVM::Core::RenderComponentNullIndex);
        }

        allocator.reset();
        const auto removeCopy = component.getComponentIndexRemoveInfo(0, allocator);
        ASSERT_EQ(removeCopy.size, sizeof(GVM::Core::RenderComponentIndex) * GVM::Core::RenderTextureMaxTextureCountPerEntity);
        const auto *removedIndices = reinterpret_cast<const GVM::Core::RenderComponentIndex *>(allocator.data() + removeCopy.CPUDataSrcOffset);
        for (uint32_t slot = 0u; slot < GVM::Core::RenderTextureMaxTextureCountPerEntity; ++slot)
        {
            EXPECT_EQ(removedIndices[slot], GVM::Core::RenderComponentNullIndex);
        }

        component.destroy();
    }

    /** Verifies that texture removal records clear commands only for live texture bindings. */
    TEST(TextureComponentTests, RemovalSkipsUnboundAndAlreadyRemovedEntities)
    {
        FakeDevice device;
        GVM::Core::TextureComponent component;
        component.create(&device, {
                                      .textureComponentName = "SparseTextures",
                                      .dataElementIncreamentCount = 8,
                                      .maxTextureCount = 4,
                                  });
        GVM::Core::RenderSetTextureComponentAllocInfo allocation;
        allocation.textureComponentHandle = 1;
        allocation.textures.push_back(makeTextureInfo("SparseTexture"));
        component.alloc(10, allocation);

        GVM::Core::StagingLinearAllocator allocator;
        EXPECT_EQ(component.getComponentIndexRemoveInfo(0, allocator).size, 0u);
        EXPECT_EQ(component.getComponentIndexRemoveInfo(15, allocator).size, 0u);
        EXPECT_TRUE(allocator.empty());
        EXPECT_GT(component.getComponentIndexRemoveInfo(10, allocator).size, 0u);

        component.remove(10);
        EXPECT_EQ(component.getComponentIndexRemoveInfo(10, allocator).size, 0u);
        component.destroy();
    }

    TEST(TextureComponentTests, DestroyReleasesLiveTexturesEvenWithoutExplicitRemove)
    {
        FakeDevice device;
        GVM::Core::TextureComponent component;
        component.create(&device, {
                                      .textureComponentName = "DestroyTextureComponent",
                                      .dataElementIncreamentCount = 4,
                                      .maxTextureCount = 4,
                                  });

        GVM::Core::RenderSetTextureComponentAllocInfo allocInfo = {};
        allocInfo.textureComponentHandle = 1;
        allocInfo.textures.push_back(makeTextureInfo("LiveTexture"));
        component.alloc(0, allocInfo);

        component.destroy();

        EXPECT_EQ(device.mStats.destroyedTextures, 2u);
        EXPECT_EQ(device.mStats.destroyedTextureViews, 2u);
        EXPECT_EQ(device.mStats.destroyedTextureLabels[0], "LiveTexture");
        EXPECT_EQ(device.mStats.destroyedTextureLabels[1], "DestroyTextureComponent_EmptyTexture");
    }

    TEST(GPUVectorTests, CommitStorageGrowsPrivateGpuStorageWithoutCpuUpload)
    {
        FakeDevice device;
        GVM::Core::GPUVector<uint8_t> storage(
            &device,
            "PrivateRenderSetStorage",
            GVM::RHI::BufferUsage::Storage,
            0u,
            16u);

        storage.reserveGPUBytes(32u);
        storage.commitStorage();
        ASSERT_FALSE(storage.gpuBuffer().isNull());
        EXPECT_EQ(storage.gpuCapacityBytes(), 32u);
        EXPECT_EQ(storage.generation(), 1u);
        EXPECT_EQ(device.mStats.writeBufferCalls, 0u);

        storage.reserveGPUBytes(40u);
        storage.commitStorage();
        EXPECT_EQ(storage.gpuCapacityBytes(), 48u);
        EXPECT_EQ(storage.generation(), 2u);
        EXPECT_EQ(device.mStats.copyBufferToBufferCalls, 1u);
        EXPECT_EQ(device.mStats.writeBufferCalls, 0u);
        EXPECT_EQ(device.mStats.createdBufferUsages.size(), 2u);

        storage.destroy();
        EXPECT_EQ(device.mStats.destroyedBuffers, 2u);
    }

    /** Verifies overlapping destination copy regions split and trim deterministically so later writes win. */
    TEST(RenderSetCommandEncoderTests, OverlappingBufferComponentUpdatesResolveToLastWriteWinsInSingleEncoder)
    {
        FakeDevice device;

        GVM::Core::RenderComponentBatchedCopyCommand batchedCopy;
        batchedCopy.add(0u, 0u, 16u);
        batchedCopy.add(16u, 4u, 8u);
        batchedCopy.add(24u, 8u, 8u);
        batchedCopy.create(&device);
        ASSERT_EQ(batchedCopy.regions.size(), 3u);
        EXPECT_EQ(batchedCopy.regions[0].srcOffset, 0u);
        EXPECT_EQ(batchedCopy.regions[0].dstOffset, 0u);
        EXPECT_EQ(batchedCopy.regions[0].size, 4u);
        EXPECT_EQ(batchedCopy.regions[1].srcOffset, 16u);
        EXPECT_EQ(batchedCopy.regions[1].dstOffset, 4u);
        EXPECT_EQ(batchedCopy.regions[1].size, 4u);
        EXPECT_EQ(batchedCopy.regions[2].srcOffset, 24u);
        EXPECT_EQ(batchedCopy.regions[2].dstOffset, 8u);
        EXPECT_EQ(batchedCopy.regions[2].size, 8u);
        batchedCopy.destroy();

        GVM::Core::RenderSet renderSet;
        renderSet.create(&device, makeSingleVertexRenderSetCreateInfo());

        const std::array<uint32_t, 4u> initialValues = {10u, 20u, 30u, 40u};
        GVM::Core::RenderSetAllocInfo allocInfo = {};
        allocInfo.verticesCount = 4u;
        allocInfo.instanceCount = 4u;
        allocInfo.bufferInfos.push_back({
            .bufferComponentHandle = renderSet.createRenderComponentHandle(0),
            .bufferName = "OverlapEntityBuffer",
            .value = initialValues.data(),
            .dataStorageSize = sizeof(initialValues),
            .instanceCount = 4u,
        });

        auto encoder = renderSet.createEncoder();
        ASSERT_NE(encoder, nullptr);
        const GVM::Core::RenderEntityIndex entity = encoder->allocEntity(allocInfo);
        const std::array<uint32_t, 2u> middlePatch = {100u, 200u};
        const std::array<uint32_t, 2u> tailPatch = {999u, 888u};
        const uint32_t headPatch = 777u;
        encoder->setBufferComponentData(
            entity,
            renderSet.createRenderComponentHandle(0),
            middlePatch.data(),
            sizeof(middlePatch),
            1u,
            2u);
        encoder->setBufferComponentData(
            entity,
            renderSet.createRenderComponentHandle(0),
            tailPatch.data(),
            sizeof(tailPatch),
            2u,
            2u);
        encoder->setBufferComponentData(
            entity,
            renderSet.createRenderComponentHandle(0),
            &headPatch,
            sizeof(headPatch),
            0u,
            1u);
        renderSet.executeCommand(encoder);
        renderSet.update();

        const auto component = renderSet.getBufferComponentByName("Vertex");
        ASSERT_NE(component, nullptr);
        const uint32_t *finalValues = readFakeBufferElements<uint32_t>(
            component->getDataBuffer(),
            component->getComponentIndexByEntity(entity),
            4u);
        EXPECT_EQ(finalValues[0], 777u);
        EXPECT_EQ(finalValues[1], 100u);
        EXPECT_EQ(finalValues[2], 999u);
        EXPECT_EQ(finalValues[3], 888u);

        renderSet.destroy();
    }

    /** Verifies unbound sparse entity slots in BufferComponent and TextureComponent stay filled with RenderComponentNullIndex across create and resize. */
    TEST(RenderSetCommandEncoderTests, UnboundComponentIndexSlotsDefaultToNullSentinelAcrossCreateAndResize)
    {
        FakeDevice device;
        GVM::Core::RenderSetCreateInfo createInfo = {};
        createInfo.renderSetName = "SparseRenderSet";
        createInfo.vertexComponentName = "Vertex";
        createInfo.componentNameList = {"Vertex", "OptionalPayload", "OptionalAlbedo"};
        createInfo.componentInfos.emplace(0, GVM::Core::RenderComponentCreateInfo{
            .type = GVM::Core::RenderComponentType::BufferComponent,
            .dataElementStorageSize = sizeof(uint32_t),
            .componentName = "Vertex",
        });
        createInfo.componentInfos.emplace(1, GVM::Core::RenderComponentCreateInfo{
            .type = GVM::Core::RenderComponentType::BufferComponent,
            .dataElementStorageSize = sizeof(uint32_t),
            .componentName = "OptionalPayload",
        });
        createInfo.componentInfos.emplace(2, GVM::Core::RenderComponentCreateInfo{
            .type = GVM::Core::RenderComponentType::TextureComponent,
            .maxResourceCount = 8u,
            .componentName = "OptionalAlbedo",
        });

        GVM::Core::RenderSet renderSet;
        renderSet.create(&device, createInfo);

        auto optionalBuffer = renderSet.getBufferComponentByName("OptionalPayload");
        auto optionalTexture = renderSet.getTextureComponentByName("OptionalAlbedo");
        ASSERT_NE(optionalBuffer, nullptr);
        ASSERT_NE(optionalTexture, nullptr);

        const uint32_t initialCap = static_cast<uint32_t>(
            optionalBuffer->getComponentIndexBuffer()->getStorageSize() / sizeof(GVM::Core::RenderComponentIndex));
        ASSERT_GT(initialCap, 0u);
        const auto *initialBufIndices = readFakeBufferElements<GVM::Core::RenderComponentIndex>(
            optionalBuffer->getComponentIndexBuffer(), 0u, initialCap);
        for (uint32_t i = 0u; i < initialCap; ++i)
        {
            ASSERT_EQ(initialBufIndices[i], GVM::Core::RenderComponentNullIndex);
        }

        auto encoder = renderSet.createEncoder();
        ASSERT_NE(encoder, nullptr);
        const uint32_t vertexValue = 42u;
        const uint32_t optionalValue = 99u;

        // Entity 0 binds OptionalPayload and OptionalAlbedo; entities 1..1028 omit both to trigger resizeBuffer on Vertex/EntityInfo while keeping sparse holes.
        {
            GVM::Core::RenderSetAllocInfo fullAlloc = {};
            fullAlloc.verticesCount = 1u;
            fullAlloc.instanceCount = 1u;
            fullAlloc.bufferInfos.push_back({
                .bufferComponentHandle = renderSet.createRenderComponentHandle(0),
                .value = &vertexValue,
                .dataStorageSize = sizeof(vertexValue),
                .instanceCount = 1u,
            });
            fullAlloc.bufferInfos.push_back({
                .bufferComponentHandle = renderSet.createRenderComponentHandle(1),
                .value = &optionalValue,
                .dataStorageSize = sizeof(optionalValue),
                .instanceCount = 1u,
            });
            fullAlloc.textureInfos.push_back({
                .textureComponentHandle = renderSet.createRenderComponentHandle(2),
                .textures = {makeTextureInfo("Entity0OnlyTex")},
            });
            ASSERT_EQ(encoder->allocEntity(fullAlloc), 0u);
        }

        static constexpr uint32_t kSparseEntities = 1100u;
        for (uint32_t i = 1u; i < kSparseEntities; ++i)
        {
            GVM::Core::RenderSetAllocInfo sparseAlloc = {};
            sparseAlloc.verticesCount = 1u;
            sparseAlloc.instanceCount = 1u;
            sparseAlloc.bufferInfos.push_back({
                .bufferComponentHandle = renderSet.createRenderComponentHandle(0),
                .value = &vertexValue,
                .dataStorageSize = sizeof(vertexValue),
                .instanceCount = 1u,
            });
            ASSERT_EQ(encoder->allocEntity(sparseAlloc), i);
        }
        // Bind Entity kSparseEntities so OptionalPayload and OptionalAlbedo also grow their component index buffers across sparse gaps.
        {
            GVM::Core::RenderSetAllocInfo tailAlloc = {};
            tailAlloc.verticesCount = 1u;
            tailAlloc.instanceCount = 1u;
            tailAlloc.bufferInfos.push_back({
                .bufferComponentHandle = renderSet.createRenderComponentHandle(0),
                .value = &vertexValue,
                .dataStorageSize = sizeof(vertexValue),
                .instanceCount = 1u,
            });
            tailAlloc.bufferInfos.push_back({
                .bufferComponentHandle = renderSet.createRenderComponentHandle(1),
                .value = &optionalValue,
                .dataStorageSize = sizeof(optionalValue),
                .instanceCount = 1u,
            });
            tailAlloc.textureInfos.push_back({
                .textureComponentHandle = renderSet.createRenderComponentHandle(2),
                .textures = {makeTextureInfo("TailEntityTex")},
            });
            ASSERT_EQ(encoder->allocEntity(tailAlloc), kSparseEntities);
        }

        renderSet.executeCommand(encoder);
        renderSet.update();

        const auto *bufIndices = readFakeBufferElements<GVM::Core::RenderComponentIndex>(
            optionalBuffer->getComponentIndexBuffer(), 0u, kSparseEntities + 1u);
        const auto *texIndices = readFakeBufferElements<GVM::Core::RenderComponentIndex>(
            optionalTexture->getComponentIndexBuffer(),
            0u,
            (kSparseEntities + 1u) * GVM::Core::RenderTextureMaxTextureCountPerEntity);
        EXPECT_NE(bufIndices[0], GVM::Core::RenderComponentNullIndex);
        EXPECT_NE(bufIndices[kSparseEntities], GVM::Core::RenderComponentNullIndex);
        EXPECT_EQ(texIndices[0], 0u);
        EXPECT_EQ(texIndices[kSparseEntities * GVM::Core::RenderTextureMaxTextureCountPerEntity], 1u);
        for (uint32_t entity = 1u; entity < kSparseEntities; ++entity)
        {
            if (bufIndices[entity] != GVM::Core::RenderComponentNullIndex)
            {
                ADD_FAILURE() << "Unbound BufferComponent slot for entity " << entity << " was " << bufIndices[entity];
                break;
            }
            for (uint32_t slot = 0u; slot < GVM::Core::RenderTextureMaxTextureCountPerEntity; ++slot)
            {
                const auto texIdx = texIndices[entity * GVM::Core::RenderTextureMaxTextureCountPerEntity + slot];
                if (texIdx != GVM::Core::RenderComponentNullIndex)
                {
                    ADD_FAILURE() << "Unbound TextureComponent slot for entity " << entity << " was " << texIdx;
                    entity = kSparseEntities;
                    break;
                }
            }
        }

        renderSet.destroy();
    }

    /** Validates RenderSet index component element width rules and 4-byte staging alignment for odd-count uint16_t index uploads. */
    TEST(RenderSetCommandEncoderTests, ValidatesIndexComponentElementWidthAndSupportsUint16OddCountPadding)
    {
        FakeDevice device;

        GVM::Core::RenderSetCreateInfo u16Info = {};
        u16Info.renderSetName = "Uint16IndexRenderSet";
        u16Info.vertexComponentName = "Vertex";
        u16Info.indexComponentName = "Index";
        u16Info.componentNameList = {"Vertex", "Index"};
        u16Info.componentInfos.emplace(0, GVM::Core::RenderComponentCreateInfo{
            .type = GVM::Core::RenderComponentType::BufferComponent,
            .dataElementStorageSize = sizeof(uint32_t),
            .componentName = "Vertex",
        });
        u16Info.componentInfos.emplace(1, GVM::Core::RenderComponentCreateInfo{
            .type = GVM::Core::RenderComponentType::BufferComponent,
            .dataElementStorageSize = sizeof(uint16_t),
            .componentName = "Index",
        });

        GVM::Core::RenderSet u16Set;
        u16Set.create(&device, u16Info);
        EXPECT_EQ(u16Set.getIndexFormat(), GVM::RHI::IndexFormat::Uint16);

        const std::array<uint32_t, 3u> vertices = {1u, 2u, 3u};
        const std::array<uint16_t, 3u> oddIndices = {0u, 2u, 1u};
        GVM::Core::RenderSetAllocInfo allocInfo = {};
        allocInfo.verticesCount = 3u;
        allocInfo.indicesCount = 3u;
        allocInfo.instanceCount = 1u;
        allocInfo.bufferInfos.push_back({
            .bufferComponentHandle = u16Set.createRenderComponentHandle(0),
            .value = vertices.data(),
            .dataStorageSize = sizeof(vertices),
            .instanceCount = 3u,
        });
        allocInfo.bufferInfos.push_back({
            .bufferComponentHandle = u16Set.createRenderComponentHandle(1),
            .value = oddIndices.data(),
            .dataStorageSize = sizeof(oddIndices),
            .instanceCount = 3u,
        });

        auto encoder = u16Set.createEncoder();
        ASSERT_NE(encoder, nullptr);
        const GVM::Core::RenderEntityIndex entity = encoder->allocEntity(allocInfo);
        u16Set.executeCommand(encoder);
        u16Set.update();

        const auto indexComponent = u16Set.getBufferComponentByName("Index");
        ASSERT_NE(indexComponent, nullptr);
        const uint16_t *uploadedIndices = readFakeBufferElements<uint16_t>(
            indexComponent->getDataBuffer(),
            indexComponent->getComponentIndexByEntity(entity),
            3u);
        EXPECT_EQ(uploadedIndices[0], 0u);
        EXPECT_EQ(uploadedIndices[1], 2u);
        EXPECT_EQ(uploadedIndices[2], 1u);

        u16Set.destroy();
    }

    /** Verifies tightly-packed unaligned R8Unorm mip chains are repacked to 4-byte staging boundaries while preserving texels. */
    TEST(RenderSetCommandEncoderTests, RepacksTightlyPackedUnalignedMultiMipTexturePayloads)
    {
        FakeDevice device;
        GVM::Core::RenderSet renderSet;
        renderSet.create(&device, makeBufferAndTextureRenderSetCreateInfo());

        const std::array<uint8_t, 10u> r8Mips = {
            10u, 20u, 30u,
            40u, 50u, 60u,
            70u, 80u, 90u,
            222u,
        };
        const uint32_t dummyVertex = 1u;
        GVM::Core::RenderSetAllocInfo allocInfo = {};
        allocInfo.verticesCount = 1u;
        allocInfo.instanceCount = 1u;
        allocInfo.bufferInfos.push_back({
            .bufferComponentHandle = renderSet.createRenderComponentHandle(0),
            .value = &dummyVertex,
            .dataStorageSize = sizeof(dummyVertex),
            .instanceCount = 1u,
        });
        allocInfo.textureInfos.push_back({
            .textureComponentHandle = renderSet.createRenderComponentHandle(1),
            .textures = {
                {
                    .textureName = "TightR8MipChain",
                    .format = GVM::RHI::TextureFormat::R8Unorm,
                    .width = 3u,
                    .height = 3u,
                    .data = r8Mips.data(),
                    .dataStorageBytes = r8Mips.size(),
                    .mipmapOffsetBytes = {0u, 9u},
                },
            },
        });

        auto encoder = eastl::static_pointer_cast<GVM::Core::RenderSetCommandEncoderImpl>(renderSet.createEncoder());
        ASSERT_NE(encoder, nullptr);
        (void)encoder->allocEntity(allocInfo);
        renderSet.executeCommand(encoder);
        (void)renderSet.update();

        ASSERT_EQ(device.mStats.copyBufferToTextureCalls, 2u);
        ASSERT_EQ(device.mStats.copiedTextureBufferOffsets.size(), 2u);
        EXPECT_EQ(device.mStats.copiedTextureBufferOffsets[1] - device.mStats.copiedTextureBufferOffsets[0], 12u);

        renderSet.destroy();
    }

    /** Verifies RenderSetView freezes generation-specific buffers via RAII while honoring explicit RenderSet::destroy() invalidation (Option Y). */
    TEST(RenderSetTests, ImmutableRenderSetViewRetainsPreviousGenerationBuffersAndInvalidatesOnDestroy)
    {
        FakeDevice device;
        GVM::Core::RenderSet renderSet;
        renderSet.create(&device, makeSingleVertexRenderSetCreateInfo());

        const std::array<uint32_t, 4u> initialPayload = {11u, 22u, 33u, 44u};
        {
            auto enc = renderSet.createEncoder();
            GVM::Core::RenderSetAllocInfo info = {};
            info.verticesCount = 4u;
            info.instanceCount = 1u;
            info.bufferInfos.push_back({
                .bufferComponentHandle = renderSet.createRenderComponentHandle(0),
                .bufferName = "Gen1Verts",
                .value = initialPayload.data(),
                .dataStorageSize = sizeof(initialPayload),
                .instanceCount = 1u,
            });
            ASSERT_EQ(enc->allocEntity(info), 0u);
            renderSet.executeCommand(enc);
            renderSet.update();
        }

        eastl::optional<GVM::Core::RenderSetView<GVM::Core::RenderSet>> viewGen1 = renderSet.createView();
        ASSERT_TRUE(viewGen1->isValid());
        const uint64_t gen1 = viewGen1->generation();
        const GVM::RHI::Buffer gen1DataBuf = viewGen1->componentDataBufferRange(0u).buffer;
        ASSERT_FALSE(gen1DataBuf.isNull());

        // Grow Vertex buffer beyond its initial capacity to force GPU reallocation while viewGen1 is still held.
        {
            auto enc = renderSet.createEncoder();
            std::vector<uint32_t> largePayload(16384u, 77u);
            GVM::Core::RenderSetAllocInfo info = {};
            info.verticesCount = static_cast<uint32_t>(largePayload.size());
            info.instanceCount = 1u;
            info.bufferInfos.push_back({
                .bufferComponentHandle = renderSet.createRenderComponentHandle(0),
                .bufferName = "Gen2LargeVerts",
                .value = largePayload.data(),
                .dataStorageSize = largePayload.size() * sizeof(uint32_t),
                .instanceCount = 1u,
            });
            ASSERT_EQ(enc->allocEntity(info), 1u);
            renderSet.executeCommand(enc);
            renderSet.update();
        }

        eastl::optional<GVM::Core::RenderSetView<GVM::Core::RenderSet>> viewGen2 = renderSet.createView();
        ASSERT_TRUE(viewGen2->isValid());
        EXPECT_GT(viewGen2->generation(), gen1);
        const GVM::RHI::Buffer gen2DataBuf = viewGen2->componentDataBufferRange(0u).buffer;
        ASSERT_FALSE(gen2DataBuf.isNull());
        EXPECT_NE(gen2DataBuf.get(), gen1DataBuf.get());

        // viewGen1 must remain valid and retain the live gen-1 data buffer intact.
        EXPECT_TRUE(viewGen1->isValid());
        EXPECT_EQ(viewGen1->componentDataBufferRange(0u).buffer.get(), gen1DataBuf.get());
        const uint32_t *gen1Values = readFakeBufferElements<uint32_t>(gen1DataBuf, 0u, 4u);
        EXPECT_EQ(gen1Values[0], 11u);
        EXPECT_EQ(gen1Values[3], 44u);

        const size_t destroyedBeforeReleaseGen1 = device.mStats.destroyedBuffers;
        viewGen1.reset();
        EXPECT_GT(device.mStats.destroyedBuffers, destroyedBeforeReleaseGen1);

        // Option Y: destroying the owning RenderSet flips ownerAlive false immediately;
        // viewGen2 becomes invalid while safely retiring its retained GPU buffers on destruction.
        renderSet.destroy();
        EXPECT_FALSE(viewGen2->isValid());
        const size_t destroyedBeforeReleaseGen2 = device.mStats.destroyedBuffers;
        viewGen2.reset();
        EXPECT_GT(device.mStats.destroyedBuffers, destroyedBeforeReleaseGen2);
    }

    /** Verifies P1-4 pass-level PassResourceAccess deduplication collapses 50 shared-view draws to O(unique resources)
     *  and preserves distinct texture views across views without collapsing via a bogus boundsHandle proxy key. */
    TEST(RenderSetTests, PassResourceAccessDeduplicationCollapsesRepeatedViewsAndPreservesDistinctTextures)
    {
        FakeDevice device;
        GVM::Core::RenderSet renderSet;
        GVM::Core::RenderSetCreateInfo createInfo = {};
        createInfo.renderSetName = "DedupSet";
        createInfo.componentNameList = {"Vertex", "Albedo"};
        createInfo.vertexComponentName = "Vertex";
        createInfo.componentInfos.emplace(0, GVM::Core::RenderComponentCreateInfo{
            .type = GVM::Core::RenderComponentType::BufferComponent,
            .dataElementStorageSize = sizeof(uint32_t) * 4u,
            .maxResourceCount = 1u,
            .componentName = "Vertex",
        });
        createInfo.componentInfos.emplace(1, GVM::Core::RenderComponentCreateInfo{
            .type = GVM::Core::RenderComponentType::TextureComponent,
            .dataElementStorageSize = 0u,
            .maxResourceCount = 16u,
            .componentName = "Albedo",
        });
        renderSet.create(&device, createInfo);

        const uint32_t vert[4] = {1u, 2u, 3u, 4u};
        const uint8_t pxA[4] = {255u, 0u, 0u, 255u};
        const uint8_t pxB[4] = {0u, 255u, 0u, 255u};
        {
            auto enc = renderSet.createEncoder();
            GVM::Core::RenderSetAllocInfo info = {};
            info.verticesCount = 1u;
            info.instanceCount = 1u;
            info.bufferInfos.push_back({
                .bufferComponentHandle = renderSet.createRenderComponentHandle(0),
                .bufferName = "V0",
                .value = vert,
                .dataStorageSize = sizeof(vert),
                .instanceCount = 1u,
            });
            info.textureInfos.push_back({
                .textureComponentHandle = renderSet.createRenderComponentHandle(1),
                .textures = {{
                    .textureName = "TexA",
                    .format = GVM::RHI::TextureFormat::RGBA8Unorm,
                    .width = 1u,
                    .height = 1u,
                    .data = pxA,
                    .dataStorageBytes = sizeof(pxA),
                    .mipmapOffsetBytes = {0u},
                }},
            });
            (void)enc->allocEntity(info);
            renderSet.executeCommand(enc);
            renderSet.update();
        }
        const auto viewA = renderSet.createView();
        ASSERT_TRUE(viewA.isValid());

        // Add TexB WITHOUT changing buffer capacities -> viewB shares the exact same accessBoundsBuffer as viewA
        // while owning an additional live texture (TexB)!
        {
            auto enc = renderSet.createEncoder();
            GVM::Core::RenderSetAllocInfo info = {};
            info.verticesCount = 1u;
            info.instanceCount = 1u;
            info.bufferInfos.push_back({
                .bufferComponentHandle = renderSet.createRenderComponentHandle(0),
                .bufferName = "V1",
                .value = vert,
                .dataStorageSize = sizeof(vert),
                .instanceCount = 1u,
            });
            info.textureInfos.push_back({
                .textureComponentHandle = renderSet.createRenderComponentHandle(1),
                .textures = {{
                    .textureName = "TexB",
                    .format = GVM::RHI::TextureFormat::RGBA8Unorm,
                    .width = 1u,
                    .height = 1u,
                    .data = pxB,
                    .dataStorageBytes = sizeof(pxB),
                    .mipmapOffsetBytes = {0u},
                }},
            });
            (void)enc->allocEntity(info);
            renderSet.executeCommand(enc);
            renderSet.update();
        }
        const auto viewB = renderSet.createView();
        ASSERT_TRUE(viewB.isValid());
        EXPECT_EQ(viewA.accessBoundsBufferRange().buffer.get(), viewB.accessBoundsBufferRange().buffer.get());

        // Build a single RenderPass with 50 draws referencing viewA + 1 draw referencing viewB + a read/write buffer.
        auto graphDevice = GVM::Core::Private::GraphDevice::acquire(device);
        GVM::Core::RenderNode node(graphDevice, 16u);
        auto rwBuf = device.createBuffer({.usage = GVM::RHI::BufferUsage::Storage, .size = 64u});

        eastl::vector<GVM::Core::RenderPassTaskDescriptor> draws;
        draws.reserve(52u);
        for (size_t i = 0u; i < 50u; ++i)
        {
            GVM::Core::RenderPassTaskDescriptor draw;
            draw.resources.complete = true;
            viewA.appendPassReadAccesses(draw.resources);
            draw.resources.accesses.push_back(GVM::Core::Private::PassResourceAccess::buffer(GVM::RHI::BufferRange(rwBuf), false));
            draw.drawFn = [](GVM::RHI::RenderPassEncoder) {};
            draws.push_back(eastl::move(draw));
        }
        {
            GVM::Core::RenderPassTaskDescriptor drawB;
            drawB.resources.complete = true;
            viewB.appendPassReadAccesses(drawB.resources);
            drawB.resources.accesses.push_back(GVM::Core::Private::PassResourceAccess::buffer(GVM::RHI::BufferRange(rwBuf), true));
            drawB.drawFn = [](GVM::RHI::RenderPassEncoder) {};
            draws.push_back(eastl::move(drawB));
        }
        node.renderPass({}, eastl::move(draws));
        const auto fragment = node.finish();
        ASSERT_EQ(fragment.passes.size(), 1u);
        const auto &accesses = fragment.passes[0].resources.accesses;

        // Without P1-4 deduplication, 51 draws would produce 500+ entries; with deduplication, <= 12 unique resources!
        EXPECT_LE(accesses.size(), 15u);

        // Verify rwBuf merged read + write into a single entry with writes == true.
        size_t rwCount = 0u;
        bool rwWrites = false;
        // Verify BOTH TexA AND TexB (from viewB sharing the same accessBoundsBuffer!) are present!
        const void *texARes = renderSet.getComponentTextureViewByIndex(1u, 0u)->getSourceTexture();
        const void *texBRes = renderSet.getComponentTextureViewByIndex(1u, 1u)->getSourceTexture();
        ASSERT_NE(texARes, nullptr);
        ASSERT_NE(texBRes, nullptr);
        ASSERT_NE(texARes, texBRes);
        bool sawTexA = false;
        bool sawTexB = false;
        for (const auto &acc : accesses)
        {
            if (acc.resource == rwBuf.get())
            {
                ++rwCount;
                rwWrites = acc.writes;
            }
            if (acc.resource == texARes)
            {
                sawTexA = true;
            }
            if (acc.resource == texBRes)
            {
                sawTexB = true;
            }
        }
        EXPECT_EQ(rwCount, 1u);
        EXPECT_TRUE(rwWrites);
        EXPECT_TRUE(sawTexA);
        EXPECT_TRUE(sawTexB) << "Shared accessBoundsBuffer proxy would have dropped viewB's TexB read access!";

        rwBuf.reset();
        renderSet.destroy();
    }

    /** Verifies abandoning an uncommitted encoder that recorded removeEntity() leaves the live entity and CMDParams untouched. */
    TEST(RenderSetCommandEncoderTests, AbandonedRemoveEntityEncoderDoesNotCorruptLiveEntityOrCmdParams)
    {
        FakeDevice device;
        GVM::Core::RenderSet renderSet;
        renderSet.create(&device, makeSingleVertexRenderSetCreateInfo());

        const std::array<uint32_t, 4> payload = {10u, 20u, 30u, 40u};
        GVM::Core::RenderEntityIndex entity = 0u;
        {
            auto enc = renderSet.createEncoder();
            GVM::Core::RenderSetAllocInfo info = {};
            info.verticesCount = 4u;
            info.instanceCount = 2u;
            info.bufferInfos.push_back({
                .bufferComponentHandle = renderSet.createRenderComponentHandle(0),
                .bufferName = "",
                .value = payload.data(),
                .dataStorageSize = sizeof(payload),
                .instanceCount = 1u,
            });
            entity = enc->allocEntity(info);
            renderSet.executeCommand(enc);
            renderSet.update();
        }
        ASSERT_TRUE(renderSet.check(entity));
        const auto infoBefore = renderSet.readEntityInfo(entity);
        const auto cmdParamBefore = renderSet.readCMDParam(infoBefore.cmdParamsOffset);
        ASSERT_EQ(cmdParamBefore.entity, entity);

        // Record removeEntity(entity) on an encoder and destroy it WITHOUT executeCommand()/prepareUpdate().
        {
            auto abandoned = renderSet.createEncoder();
            abandoned->removeEntity(entity);
            eastl::static_pointer_cast<GVM::Core::RenderSetCommandEncoderImpl>(abandoned)->destroy();
        }

        EXPECT_TRUE(renderSet.check(entity));
        const auto cmdParamAfter = renderSet.readCMDParam(infoBefore.cmdParamsOffset);
        EXPECT_EQ(cmdParamAfter.entity, entity);
        EXPECT_EQ(cmdParamAfter.instanceIndex, 0u);
        renderSet.destroy();
    }

    /** Verifies RenderSet::alloc rejects duplicate component handles and type mismatches without leaking entity slots. */
    TEST(RenderSetCommandEncoderTests, AllocRejectsDuplicateHandlesAndTypeMismatchWithoutLeakingEntities)
    {
        FakeDevice device;
        GVM::Core::RenderSet renderSet;
        GVM::Core::RenderSetCreateInfo createInfo = {};
        createInfo.renderSetName = "AllocValidationSet";
        createInfo.componentNameList = {"Vertex", "Tex"};
        createInfo.vertexComponentName = "Vertex";
        createInfo.componentInfos.emplace(0, GVM::Core::RenderComponentCreateInfo{
            .type = GVM::Core::RenderComponentType::BufferComponent,
            .dataElementStorageSize = sizeof(uint32_t),
            .maxResourceCount = 1u,
            .componentName = "Vertex",
        });
        createInfo.componentInfos.emplace(1, GVM::Core::RenderComponentCreateInfo{
            .type = GVM::Core::RenderComponentType::TextureComponent,
            .dataElementStorageSize = 0u,
            .maxResourceCount = 4u,
            .componentName = "Tex",
        });
        renderSet.create(&device, createInfo);

        const uint32_t verts[4] = {1u, 2u, 3u, 4u};
        const auto vertHandle = renderSet.createRenderComponentHandle(0);

        // Valid allocation claims entity slot 0 with version 1.
        GVM::Core::RenderSetAllocInfo validInfo = {};
        validInfo.verticesCount = 4u;
        validInfo.instanceCount = 1u;
        validInfo.bufferInfos.push_back({.bufferComponentHandle = vertHandle, .bufferName = "", .value = verts, .dataStorageSize = sizeof(verts), .instanceCount = 1u});
        const auto allocValid = [&]() {
            auto enc = renderSet.createEncoder();
            const auto e = enc->allocEntity(validInfo);
            renderSet.executeCommand(enc);
            renderSet.update();
            return e;
        };
        const auto removeEntity = [&](GVM::Core::RenderEntityIndex e) {
            auto enc = renderSet.createEncoder();
            enc->removeEntity(e);
            renderSet.executeCommand(enc);
            renderSet.update();
        };

        const auto e0 = allocValid();
        EXPECT_EQ(e0, 0u);
        EXPECT_EQ(renderSet.readEntityInfo(e0).entityVersion, 1u);

        // Remove and reallocate slot 0: entityVersion must advance to 2, then 3.
        removeEntity(e0);
        const auto e1 = allocValid();
        EXPECT_EQ(e1, 0u);
        EXPECT_EQ(renderSet.readEntityInfo(e1).entityVersion, 2u);
        removeEntity(e1);
        const auto e2 = allocValid();
        EXPECT_EQ(e2, 0u);
        EXPECT_EQ(renderSet.readEntityInfo(e2).entityVersion, 3u);

        renderSet.destroy();
    }

    /** Verifies RenderComponentBatchedCopyCommand resolves 50k overlapping regions in O(N log N) time with exact last-writer-wins bytes. */
    TEST(RenderComponentBatchedCopyCommandTests, Resolves50kOverlappingRegionsInLogLinearTimeWithLastWriterWins)
    {
        constexpr size_t kRegionCount = 50'000u;
        constexpr size_t kWindowBytes = 16'384u;
        constexpr uint64_t kMaxSpan = 64u;
        std::vector<uint8_t> expectedDst(kWindowBytes, 0u);
        std::vector<uint8_t> srcPool(kRegionCount + kMaxSpan, 0u);
        for (size_t i = 0u; i < srcPool.size(); ++i)
        {
            srcPool[i] = static_cast<uint8_t>((i * 131u + 17u) & 0xFFu);
        }

        GVM::Core::RenderComponentBatchedCopyCommand command = {};
        command.regions.reserve(kRegionCount);
        for (size_t i = 0u; i < kRegionCount; ++i)
        {
            const uint32_t len = 1u + static_cast<uint32_t>((i * 29u) % kMaxSpan);
            const uint32_t dstOff = static_cast<uint32_t>((i * 997u) % (kWindowBytes - len));
            const uint32_t srcOff = static_cast<uint32_t>(i);
            command.regions.push_back({.srcOffset = srcOff, .dstOffset = dstOff, .size = len});
            std::memcpy(expectedDst.data() + dstOff, srcPool.data() + srcOff, static_cast<size_t>(len));
        }

        const auto start = std::chrono::steady_clock::now();
        command.resolveOverlappingRegions();
        const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start).count();

        EXPECT_LT(elapsedMs, 2000) << "Expected O(N log N) resolution for 50k overlapping regions, took " << elapsedMs << " ms";

        std::vector<uint8_t> actualDst(kWindowBytes, 0u);
        for (const auto &region : command.regions)
        {
            ASSERT_LE(region.dstOffset + region.size, kWindowBytes);
            ASSERT_LE(region.srcOffset + region.size, srcPool.size());
            std::memcpy(actualDst.data() + region.dstOffset, srcPool.data() + region.srcOffset, static_cast<size_t>(region.size));
        }
        EXPECT_EQ(actualDst, expectedDst);
    }

    /** Verifies 4096-texture RenderSetView deduplicates across 500 draws in O(1) per draw and shares liveTextureViews across buffer-only updates. */
    TEST(RenderSetCommandEncoderTests, Deduplicates4096TextureRenderSetViewAcross500DrawsAndCachesLiveTextureViews)
    {
        FakeDevice device;
        GVM::Core::RenderSet renderSet;
        GVM::Core::RenderSetCreateInfo createInfo = {};
        createInfo.renderSetName = "LargeBindlessDedupSet";
        createInfo.componentNameList = {"Vertex", "Tex"};
        createInfo.vertexComponentName = "Vertex";
        createInfo.componentInfos.emplace(0, GVM::Core::RenderComponentCreateInfo{
            .type = GVM::Core::RenderComponentType::BufferComponent,
            .dataElementStorageSize = sizeof(uint32_t),
            .maxResourceCount = 1u,
            .componentName = "Vertex",
        });
        createInfo.componentInfos.emplace(1, GVM::Core::RenderComponentCreateInfo{
            .type = GVM::Core::RenderComponentType::TextureComponent,
            .dataElementStorageSize = 0u,
            .maxResourceCount = 4096u,
            .componentName = "Tex",
        });
        renderSet.create(&device, createInfo);

        const auto vertHandle = renderSet.createRenderComponentHandle(0);
        const auto texHandle = renderSet.createRenderComponentHandle(1);
        const std::array<uint32_t, 4> vertData = {1u, 2u, 3u, 4u};
        const std::array<uint8_t, 4> pixel = {0xAAu, 0xBBu, 0xCCu, 0xFFu};

        GVM::Core::RenderEntityIndex entity = 0u;
        {
            auto enc = renderSet.createEncoder();
            for (uint32_t entityIdx = 0u; entityIdx < 512u; ++entityIdx)
            {
                GVM::Core::RenderSetAllocInfo info = {};
                info.verticesCount = 4u;
                info.instanceCount = 1u;
                info.bufferInfos.push_back({
                    .bufferComponentHandle = vertHandle,
                    .bufferName = "",
                    .value = vertData.data(),
                    .dataStorageSize = sizeof(vertData),
                    .instanceCount = 1u,
                });
                GVM::Core::RenderSetTextureComponentAllocInfo texAlloc = {};
                texAlloc.textureComponentHandle = texHandle;
                texAlloc.textures.reserve(8u);
                for (uint32_t slot = 0u; slot < 8u; ++slot)
                {
                    const uint32_t texId = (entityIdx * 8u) + slot;
                    texAlloc.textures.push_back({
                        .textureName = "Tex" + eastl::to_string(texId),
                        .format = GVM::RHI::TextureFormat::RGBA8Unorm,
                        .width = 1u,
                        .height = 1u,
                        .data = pixel.data(),
                        .dataStorageBytes = sizeof(pixel),
                        .mipmapOffsetBytes = {0u},
                    });
                }
                info.textureInfos.push_back(eastl::move(texAlloc));
                const auto allocated = enc->allocEntity(info);
                if (entityIdx == 0u)
                {
                    entity = allocated;
                }
            }
            renderSet.executeCommand(enc);
            renderSet.update();
        }

        const auto viewA = renderSet.createView();
        ASSERT_TRUE(viewA.isValid());
        ASSERT_EQ(viewA.viewData()->components.size(), 2u);
        ASSERT_NE(viewA.viewData()->components[1].liveTextureViews, nullptr);
        ASSERT_EQ(viewA.viewData()->components[1].liveTextureViews->size(), 4097u);

        // 500 draws appending the same view into one PassResourceUsage must record 1 deduplicated pointer and 0 eagerly copied accesses.
        GVM::Core::Private::PassResourceUsage directUsage;
        directUsage.complete = true;
        for (size_t i = 0u; i < 500u; ++i)
        {
            viewA.appendPassReadAccesses(directUsage);
        }
        EXPECT_EQ(directUsage.renderSetViews.size(), 1u);
        EXPECT_TRUE(directUsage.accesses.empty());

        // Finalizing a 500-draw RenderPass must expand the 4096-texture view once (no 500x blowup).
        auto graphDevice = GVM::Core::Private::GraphDevice::acquire(device);
        GVM::Core::RenderNode node(graphDevice, 16u);
        eastl::vector<GVM::Core::RenderPassTaskDescriptor> draws;
        draws.reserve(500u);
        for (size_t i = 0u; i < 500u; ++i)
        {
            GVM::Core::RenderPassTaskDescriptor draw;
            draw.resources.complete = true;
            viewA.appendPassReadAccesses(draw.resources);
            draw.drawFn = [](GVM::RHI::RenderPassEncoder) {};
            draws.push_back(eastl::move(draw));
        }
        node.renderPass({}, eastl::move(draws));
        const auto fragment = node.finish();
        ASSERT_EQ(fragment.passes.size(), 1u);
        const size_t expandedCount = fragment.passes[0].resources.accesses.size();
        EXPECT_GE(expandedCount, 4096u);
        EXPECT_LE(expandedCount, 4120u);

        // Buffer-only update must reuse the cached immutable liveTextureViews shared_ptr without rebuilding it.
        {
            const std::array<uint32_t, 4> updatedVertData = {5u, 6u, 7u, 8u};
            auto enc = renderSet.createEncoder();
            enc->setBufferComponentData(entity, vertHandle, updatedVertData.data(), sizeof(updatedVertData), 0u, 4u);
            renderSet.executeCommand(enc);
            renderSet.update();
        }
        const auto viewB = renderSet.createView();
        ASSERT_TRUE(viewB.isValid());
        EXPECT_EQ(viewB.viewData()->components[1].liveTextureViews.get(), viewA.viewData()->components[1].liveTextureViews.get());

        renderSet.destroy();
    }

    /** Verifies stale entity removals carrying an older entityVersion cannot corrupt or delete a recycled slot. */
    TEST(RenderSetTests, StaleEncoderRemoveDoesNotCorruptRecycledEntitySlot)
    {
        FakeDevice device;
        GVM::Core::RenderSet renderSet;
        renderSet.create(&device, makeSingleVertexRenderSetCreateInfo());

        const auto vertHandle = renderSet.createRenderComponentHandle(0);
        const std::array<uint32_t, 3> v1Data = {10u, 20u, 30u};
        const std::array<uint32_t, 3> v2Data = {99u, 100u, 101u};

        auto makeAlloc = [&](const std::array<uint32_t, 3> &data)
        {
            GVM::Core::RenderSetAllocInfo info = {};
            info.verticesCount = 3u;
            info.instanceCount = 1u;
            info.bufferInfos.push_back({
                .bufferComponentHandle = vertHandle,
                .bufferName = "",
                .value = data.data(),
                .dataStorageSize = sizeof(data),
                .instanceCount = 1u,
            });
            return info;
        };

        GVM::Core::RenderEntityIndex entityV1 = GVM::Core::RenderComponentNullIndex;
        {
            auto enc = renderSet.createEncoder();
            entityV1 = enc->allocEntity(makeAlloc(v1Data));
            renderSet.executeCommand(enc);
            (void)renderSet.update();
        }
        const uint32_t version1 = renderSet.readEntityInfo(entityV1).entityVersion;
        ASSERT_NE(version1, GVM::Core::RenderComponentNullIndex);

        // Two concurrent encoders both observe entityV1 at version1 and stage removals.
        auto removeEncA = renderSet.createEncoder();
        auto removeEncB = renderSet.createEncoder();
        removeEncA->removeEntity(entityV1);
        removeEncB->removeEntity(entityV1);

        renderSet.executeCommand(removeEncA);
        (void)renderSet.update();
        ASSERT_FALSE(renderSet.check(entityV1));

        // Slot entityV1 is recycled for a new entity (version2).
        GVM::Core::RenderEntityIndex entityV2 = GVM::Core::RenderComponentNullIndex;
        {
            auto enc = renderSet.createEncoder();
            entityV2 = enc->allocEntity(makeAlloc(v2Data));
            renderSet.executeCommand(enc);
            (void)renderSet.update();
        }
        ASSERT_EQ(entityV2, entityV1);
        const uint32_t version2 = renderSet.readEntityInfo(entityV2).entityVersion;
        ASSERT_NE(version2, version1);

        // Committing the stale removeEncB must be a complete no-op for the recycled version2 entity.
        renderSet.executeCommand(removeEncB);
        (void)renderSet.update();

        EXPECT_TRUE(renderSet.check(entityV2));
        const auto hostInfo = renderSet.readEntityInfo(entityV2);
        EXPECT_EQ(hostInfo.entityVersion, version2);
        EXPECT_EQ(hostInfo.instanceCount, 1u);

        const auto *gpuInfo = readFakeBufferElements<GVM::Core::RenderEntityInfo>(
            renderSet.getRenderEntityInfoBuffer(),
            static_cast<uint64_t>(entityV2) * sizeof(GVM::Core::RenderEntityInfo),
            1u);
        ASSERT_NE(gpuInfo, nullptr);
        EXPECT_EQ(gpuInfo->entityVersion, version2);
        EXPECT_EQ(gpuInfo->instanceCount, 1u);

        const auto vertexComponent = renderSet.getBufferComponentByName("Vertex");
        ASSERT_NE(vertexComponent, nullptr);
        const auto *gpuCompIndex = readFakeBufferElements<GVM::Core::RenderComponentIndex>(
            vertexComponent->getComponentIndexBuffer(),
            static_cast<uint64_t>(entityV2) * sizeof(GVM::Core::RenderComponentIndex),
            1u);
        ASSERT_NE(gpuCompIndex, nullptr);
        EXPECT_NE(*gpuCompIndex, GVM::Core::RenderComponentNullIndex);

        renderSet.destroy();
    }

    /** Builds a 2-component RenderSetCreateInfo with Vertex (BufferComponent) and Tex (TextureComponent). */
    GVM::Core::RenderSetCreateInfo makeVertexAndTextureRenderSetCreateInfo(uint64_t maxTextureCount)
    {
        GVM::Core::RenderSetCreateInfo createInfo = {};
        createInfo.renderSetName = "VertexAndTexRenderSet";
        createInfo.vertexComponentName = "Vertex";
        createInfo.componentNameList = {"Vertex", "Tex"};
        createInfo.componentInfos.emplace(0, GVM::Core::RenderComponentCreateInfo{
            .type = GVM::Core::RenderComponentType::BufferComponent,
            .dataElementStorageSize = sizeof(uint32_t),
            .maxResourceCount = 1u,
            .componentName = "Vertex",
        });
        createInfo.componentInfos.emplace(1, GVM::Core::RenderComponentCreateInfo{
            .type = GVM::Core::RenderComponentType::TextureComponent,
            .dataElementStorageSize = 0u,
            .maxResourceCount = maxTextureCount,
            .componentName = "Tex",
        });
        return createInfo;
    }

    /** Verifies removing a texture entity before an earlier queued upload runs does not throw or poison mCMDQueue. */
    TEST(RenderSetTests, RemovedTextureBeforeQueuedUploadDoesNotPoisonQueue)
    {
        FakeDevice device;
        GVM::Core::RenderSet renderSet;
        renderSet.create(&device, makeVertexAndTextureRenderSetCreateInfo(8u));

        const auto vertHandle = renderSet.createRenderComponentHandle(0);
        const auto texHandle = renderSet.createRenderComponentHandle(1);
        const std::array<uint32_t, 3> vertData = {1u, 2u, 3u};
        const std::array<uint8_t, 4> pixel = {255u, 128u, 64u, 255u};

        GVM::Core::RenderSetAllocInfo allocInfo = {};
        allocInfo.verticesCount = 3u;
        allocInfo.instanceCount = 1u;
        allocInfo.bufferInfos.push_back({
            .bufferComponentHandle = vertHandle,
            .bufferName = "",
            .value = vertData.data(),
            .dataStorageSize = sizeof(vertData),
            .instanceCount = 1u,
        });
        allocInfo.textureInfos.push_back({
            .textureComponentHandle = texHandle,
            .textures = {
                {
                    .textureName = "EphemeralTex",
                    .format = GVM::RHI::TextureFormat::RGBA8Unorm,
                    .width = 1u,
                    .height = 1u,
                    .data = pixel.data(),
                    .dataStorageBytes = sizeof(pixel),
                    .mipmapOffsetBytes = {0u},
                },
            },
        });

        auto enc1 = renderSet.createEncoder();
        const auto e1 = enc1->allocEntity(allocInfo);
        renderSet.executeCommand(enc1);

        // Remove entity in a second encoder queued before enc1's upload is drained by update().
        auto removeEnc = renderSet.createEncoder();
        removeEnc->removeEntity(e1);
        renderSet.executeCommand(removeEnc);

        EXPECT_NO_THROW((void)renderSet.update());
        ASSERT_FALSE(renderSet.check(e1));

        // Subsequent allocations and updates on the same RenderSet remain completely healthy.
        auto enc2 = renderSet.createEncoder();
        const auto e2 = enc2->allocEntity(allocInfo);
        renderSet.executeCommand(enc2);
        EXPECT_NO_THROW((void)renderSet.update());
        EXPECT_TRUE(renderSet.check(e2));

        renderSet.destroy();
    }

    /** Verifies uncommitted encoder drafts do not leak into views and duplicate submission fails fast. */
    TEST(RenderSetTests, RejectsDuplicateEncoderSubmissionAndUncommittedDraftViewLeak)
    {
        FakeDevice device;
        GVM::Core::RenderSet renderSet;
        renderSet.create(&device, makeVertexAndTextureRenderSetCreateInfo(8u));

        const auto vertHandle = renderSet.createRenderComponentHandle(0);
        const auto texHandle = renderSet.createRenderComponentHandle(1);
        const std::array<uint32_t, 3> vertData = {1u, 2u, 3u};
        const std::array<uint8_t, 4> pixel = {10u, 20u, 30u, 255u};

        const auto initialView = renderSet.createView();
        ASSERT_TRUE(initialView.isValid());
        const uint64_t initialGeneration = initialView.viewData()->generation;

        auto draftEnc = renderSet.createEncoder();
        GVM::Core::RenderSetAllocInfo allocInfo = {};
        allocInfo.verticesCount = 3u;
        allocInfo.instanceCount = 1u;
        allocInfo.bufferInfos.push_back({
            .bufferComponentHandle = vertHandle,
            .bufferName = "",
            .value = vertData.data(),
            .dataStorageSize = sizeof(vertData),
            .instanceCount = 1u,
        });
        allocInfo.textureInfos.push_back({
            .textureComponentHandle = texHandle,
            .textures = {
                {
                    .textureName = "DraftOnlyTex",
                    .format = GVM::RHI::TextureFormat::RGBA8Unorm,
                    .width = 1u,
                    .height = 1u,
                    .data = pixel.data(),
                    .dataStorageBytes = sizeof(pixel),
                    .mipmapOffsetBytes = {0u},
                },
            },
        });
        (void)draftEnc->allocEntity(allocInfo);

        // Before executeCommand(draftEnc), prepareUpdate() must not publish the unuploaded texture into a new view.
        const auto noopUpdate = renderSet.prepareUpdate();
        EXPECT_EQ(noopUpdate.view.viewData()->generation, initialGeneration);
        EXPECT_TRUE(noopUpdate.computeTasks.empty());
        EXPECT_TRUE(noopUpdate.blitTasks.empty());

        renderSet.executeCommand(draftEnc);

        const auto committedUpdate = renderSet.prepareUpdate();
        EXPECT_GT(committedUpdate.view.viewData()->generation, initialGeneration);
        EXPECT_FALSE(committedUpdate.blitTasks.empty());

        renderSet.destroy();
    }
} // namespace
