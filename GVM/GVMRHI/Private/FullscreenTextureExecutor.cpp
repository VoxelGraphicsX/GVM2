#include "Private/FullscreenTextureExecutor.hpp"
#include <GVMRHI/GVMAssert.hpp>

namespace GVM::RHI::Private
{
    namespace
    {
        /** Maximum bind groups retained for recently sampled source views. */
        constexpr size_t kMaxCachedFullscreenTextureBindGroups = 3u;
    } // namespace

    void FullscreenTextureExecutor::init(DeviceImpl &device, const FullscreenTextureShaders &shaders)
    {
        GVM_REQUIRE(shaders.vertex != nullptr && shaders.vertexEntryPoint != nullptr &&
            shaders.fragment != nullptr && shaders.fragmentEntryPoint != nullptr &&
            shaders.flippedFragment != nullptr && shaders.flippedFragmentEntryPoint != nullptr,
            "FullscreenTextureExecutor::init requires valid vertex, fragment, and flipped fragment shader modules and entry points.");
        mDevice = &device;
        mShaders = shaders;
        mSampler = device.createSampler({
            "FullscreenTextureSampler", AddressMode::ClampToEdge, AddressMode::ClampToEdge, AddressMode::ClampToEdge,
            FilterMode::Linear, FilterMode::Linear, MipmapFilterMode::Nearest, 0.0f, 0.0f, CompareFunction::Undefined, 0,
        });
        mBindGroupLayout = device.createBindGroupLayout({
            .label = "FullscreenTextureBindGroupLayout",
            .entries = {
                {.binding = 0u, .visibility = ShaderStage::Fragment, .texture = {TextureSampleType::Float, TextureViewDimension::e2D}},
                {.binding = 1u, .visibility = ShaderStage::Fragment, .sampler = {SamplerBindingType::Filtering}},
            },
        });
        mPipelineLayout = device.createPipelineLayout({"FullscreenTexturePipelineLayout", {mBindGroupLayout}, {}});
    }

    void FullscreenTextureExecutor::reset()
    {
        eastl::vector<eastl::pair<uint32_t, RenderPipeline>> pipelines;
        eastl::vector<CachedBindGroupEntry> bindGroups;
        {
            std::lock_guard<std::mutex> lock(mCacheMutex);
            mCachedPipelines.swap(pipelines);
            mCachedBindGroups.swap(bindGroups);
        }
        mPipelineLayout = {};
        mBindGroupLayout = {};
        mSampler = {};
        mShaders = {};
        mDevice = nullptr;
    }

    RenderPipeline FullscreenTextureExecutor::getOrCreatePipeline(TextureFormat targetFormat, const RenderToSwapchainDescriptor &descriptor)
    {
        const bool flipYAxis = descriptor.flipYAxis != False;
        const uint32_t cacheKey = (static_cast<uint32_t>(targetFormat) << 1u) | (flipYAxis ? 1u : 0u);
        auto findCached = [&]() -> RenderPipeline
        {
            for (const auto &entry : mCachedPipelines)
            {
                if (entry.first == cacheKey)
                {
                    return entry.second;
                }
            }
            return {};
        };
        {
            std::lock_guard<std::mutex> lock(mCacheMutex);
            if (RenderPipeline cached = findCached())
            {
                return cached;
            }
        }

        RenderPipelineDescriptor desc = {};
        desc.label = flipYAxis ? "FullscreenTexturePipelineFlipped" : "FullscreenTexturePipeline";
        desc.layout = mPipelineLayout;
        desc.vertex = {mShaders.vertex, mShaders.vertexEntryPoint, {}};
        desc.primitive = {PrimitiveTopology::TriangleList, IndexFormat::Undefined, FrontFace::CW, CullMode::None};
        desc.fragment = {
            flipYAxis ? mShaders.flippedFragment : mShaders.fragment,
            flipYAxis ? mShaders.flippedFragmentEntryPoint : mShaders.fragmentEntryPoint,
            {{targetFormat, {}, False, ColorWriteMask::All, False}},
        };

        RenderPipeline created = mDevice->createRenderPipeline(desc);
        std::lock_guard<std::mutex> lock(mCacheMutex);
        if (RenderPipeline cached = findCached())
        {
            return cached;
        }
        mCachedPipelines.emplace_back(cacheKey, created);
        return created;
    }

    BindGroup FullscreenTextureExecutor::getOrCreateBindGroup(Texture source)
    {
        const TextureView sourceView = source->createView();
        auto findCached = [&]() -> BindGroup
        {
            for (const CachedBindGroupEntry &entry : mCachedBindGroups)
            {
                if (entry.sourceView.get() == sourceView.get())
                {
                    return entry.bindGroup;
                }
            }
            return {};
        };
        {
            std::lock_guard<std::mutex> lock(mCacheMutex);
            if (BindGroup cached = findCached())
            {
                return cached;
            }
        }

        BindGroup bindGroup = mDevice->createBindGroup({
            .label = "FullscreenTextureBindGroup",
            .layout = mBindGroupLayout,
            .entries = {
                {.binding = 0u, .textureView = {sourceView}},
                {.binding = 1u, .sampler = {mSampler}},
            },
        });
        CachedBindGroupEntry evicted;
        {
            std::lock_guard<std::mutex> lock(mCacheMutex);
            if (BindGroup cached = findCached())
            {
                return cached;
            }
            if (mCachedBindGroups.size() >= kMaxCachedFullscreenTextureBindGroups)
            {
                evicted = eastl::move(mCachedBindGroups.front());
                mCachedBindGroups.erase(mCachedBindGroups.begin());
            }
            mCachedBindGroups.push_back({sourceView, bindGroup});
        }
        return bindGroup;
    }

    void FullscreenTextureExecutor::encode(RenderPassEncoderImpl &encoder, Texture source, TextureFormat targetFormat, const RenderToSwapchainDescriptor &descriptor)
    {
        GVM_REQUIRE(!source.isNull(), "FullscreenTextureExecutor::encode requires a valid source texture.");
        encoder.setPipeline(getOrCreatePipeline(targetFormat, descriptor));
        encoder.setBindGroup(getOrCreateBindGroup(source), 0u);
        encoder.draw(3u, 1u, 0u, 0u);
    }
} // namespace GVM::RHI::Private
