#include "Private/DeviceObjectCache.hpp"

#include "Private/RHIHashXXH64.hpp"

#include <EASTL/sort.h>
#include <EASTL/string_view.h>

#include <type_traits>

namespace GVM::RHI::Private
{
    namespace
    {
        /** Appends the bytes of one or more scalar/enum/flags fields without struct padding. */
        template <typename... Ts>
        void appendPods(DeviceObjectKey &key, const Ts &...values)
        {
            auto appendOne = [&](const auto &v)
            {
                using T = std::decay_t<decltype(v)>;
                static_assert(std::is_trivially_copyable_v<T> && sizeof(T) <= 8,
                    "appendPods only encodes scalar, enum, bool, float and small flags fields");
                const auto *data = reinterpret_cast<const uint8_t *>(&v);
                key.bytes.insert(key.bytes.end(), data, data + sizeof(T));
            };
            (appendOne(values), ...);
        }

        /** Appends raw bytes to the key when non-empty. */
        void appendBytes(DeviceObjectKey &key, const void *data, size_t size)
        {
            if (data != nullptr && size != 0u)
            {
                const auto *bytes = static_cast<const uint8_t *>(data);
                key.bytes.insert(key.bytes.end(), bytes, bytes + size);
            }
        }

        /** Appends a length-prefixed string to the key. */
        void appendString(DeviceObjectKey &key, eastl::string_view value)
        {
            appendPods(key, static_cast<uint64_t>(value.size()));
            appendBytes(key, value.data(), value.size());
        }

        /** Appends a child handle's identity to the key and retains the canonical child object. */
        template <typename Handle>
        void appendChild(DeviceObjectKey &key, const Handle &handle)
        {
            appendPods(key, reinterpret_cast<uintptr_t>(handle.get()));
            key.children.emplace_back(handle.get());
        }

        /** Appends a length-prefixed sequence using a per-element callback. */
        template <typename Container, typename Fn>
        void appendSequence(DeviceObjectKey &key, const Container &items, Fn &&fn)
        {
            appendPods(key, static_cast<uint64_t>(items.size()));
            for (const auto &item : items)
            {
                fn(item);
            }
        }

        void appendKey(DeviceObjectKey &key, const BindGroupLayoutEntry &e)
        {
            appendPods(key, e.binding, e.maxCount, e.visibility,
                e.buffer.type, e.buffer.access, e.sampler.type,
                e.texture.sampleType, e.texture.viewDimension,
                e.storageTexture.access, e.storageTexture.format, e.storageTexture.viewDimension);
        }

        void appendKey(DeviceObjectKey &key, const ArgumentLayoutDescriptor &l)
        {
            appendPods(key, l.byteSize, l.usesBindlessResourceTable);
            appendSequence(key, l.buffers, [&](const ArgumentBufferLayout &b)
            {
                appendPods(key, b.addressOffset, b.lengthOffset, b.type, b.visibility);
            });
            appendSequence(key, l.resources, [&](const ArgumentResourceLayout &r)
            {
                appendPods(key, r.offset);
                appendKey(key, r.entry);
            });
        }

        void appendKey(DeviceObjectKey &key, const ShaderModuleDescriptor &d)
        {
            appendString(key, d.code);
            appendPods(key, static_cast<uint64_t>(d.spirv.size()));
            appendBytes(key, d.spirv.data(), d.spirv.size() * sizeof(uint32_t));
            appendPods(key, static_cast<uint64_t>(d.metallib.size()));
            appendBytes(key, d.metallib.data(), d.metallib.size());
        }

        void appendKey(DeviceObjectKey &key, const BindGroupLayoutDescriptor &d)
        {
            eastl::vector<BindGroupLayoutEntry> entries = d.entries;
            eastl::sort(entries.begin(), entries.end(), [](const BindGroupLayoutEntry &a, const BindGroupLayoutEntry &b)
            {
                return a.binding < b.binding;
            });
            appendSequence(key, entries, [&](const BindGroupLayoutEntry &e) { appendKey(key, e); });
        }

        void appendKey(DeviceObjectKey &key, const PipelineLayoutDescriptor &d)
        {
            appendSequence(key, d.bindGroupLayouts, [&](const BindGroupLayout &layout) { appendChild(key, layout); });
            appendKey(key, d.arguments);
        }

        void appendKey(DeviceObjectKey &key, const ComputePipelineDescriptor &d)
        {
            appendChild(key, d.layout);
            appendChild(key, d.compute.module);
            appendString(key, d.compute.entryPoint);
            appendPods(key, d.compute.workgroupX, d.compute.workgroupY, d.compute.workgroupZ);
        }

        void appendKey(DeviceObjectKey &key, const RenderPipelineDescriptor &d)
        {
            appendChild(key, d.layout);
            appendChild(key, d.vertex.module);
            appendString(key, d.vertex.entryPoint);
            appendSequence(key, d.vertex.buffers, [&](const VertexBufferLayout &vb)
            {
                appendPods(key, vb.arrayStride, vb.stepMode);
                appendSequence(key, vb.attributes, [&](const VertexAttribute &a)
                {
                    appendPods(key, a.format, a.offset, a.shaderLocation);
                });
            });
            appendPods(key, d.tessellation.has_value());
            if (d.tessellation.has_value())
            {
                const TessellationState &t = d.tessellation.value();
                appendChild(key, t.control.module);
                appendString(key, t.control.entryPoint);
                appendChild(key, t.evaluation.module);
                appendString(key, t.evaluation.entryPoint);
                appendPods(key, t.patchControlPoints, t.partitionMode, t.outputTopology, t.maxTessellationFactor);
            }
            appendPods(key, d.primitive.topology, d.primitive.stripIndexFormat, d.primitive.frontFace, d.primitive.cullMode,
                d.depthStencil.format, d.depthStencil.depthTestEnabled, d.depthStencil.depthWriteEnabled,
                d.depthStencil.depthCompare, d.depthStencil.depthBias, d.depthStencil.depthBiasSlopeScale,
                d.depthStencil.depthBiasClamp, d.depthStencil.pixelLocal);
            appendChild(key, d.fragment.module);
            appendString(key, d.fragment.entryPoint);
            appendSequence(key, d.fragment.targets, [&](const ColorTargetState &c)
            {
                appendPods(key, c.format, c.blend.color.operation, c.blend.color.srcFactor, c.blend.color.dstFactor,
                    c.blend.alpha.operation, c.blend.alpha.srcFactor, c.blend.alpha.dstFactor,
                    c.blendEnabled, c.writeMask, c.pixelLocal);
            });
            appendPods(key, d.pixelLocalAttachmentAccess.colorReadMask,
                d.pixelLocalAttachmentAccess.colorWriteMask, d.pixelLocalAttachmentAccess.depthWrite,
                d.pixelLocalAttachmentAccess.depthRead);
        }

        /** Builds the canonical key for a descriptor and finalizes its hash. */
        template <typename Descriptor>
        DeviceObjectKey buildKey(const Descriptor &descriptor)
        {
            DeviceObjectKey key;
            appendKey(key, descriptor);
            Detail::XXH64State state;
            state.update(key.bytes.data(), key.bytes.size());
            key.hash = state.digest();
            return key;
        }
    } // namespace

    DeviceObjectKey DeviceObjectCache::makeKey(const ShaderModuleDescriptor &d) { return buildKey(d); }
    DeviceObjectKey DeviceObjectCache::makeKey(const BindGroupLayoutDescriptor &d) { return buildKey(d); }
    DeviceObjectKey DeviceObjectCache::makeKey(const PipelineLayoutDescriptor &d) { return buildKey(d); }
    DeviceObjectKey DeviceObjectCache::makeKey(const ComputePipelineDescriptor &d) { return buildKey(d); }
    DeviceObjectKey DeviceObjectCache::makeKey(const RenderPipelineDescriptor &d) { return buildKey(d); }

    uint64_t DeviceObjectCache::getCreationCount() const noexcept
    {
        std::lock_guard<std::mutex> lock(mMutex);
        return mCreationCount;
    }

    void DeviceObjectCache::releaseUnreferenced()
    {
        // Declare children before parents so C++ reverse-order destruction tears down pipelines before layouts and shaders.
        eastl::vector<Entry<ShaderModule>> shaderModules;
        eastl::vector<Entry<BindGroupLayout>> bindGroupLayouts;
        eastl::vector<Entry<PipelineLayout>> pipelineLayouts;
        eastl::vector<Entry<ComputePipeline>> computePipelines;
        eastl::vector<Entry<RenderPipeline>> renderPipelines;
        {
            std::lock_guard<std::mutex> lock(mMutex);
            collectUnreferenced(mRenderPipelines, renderPipelines);
            collectUnreferenced(mComputePipelines, computePipelines);
            collectUnreferenced(mPipelineLayouts, pipelineLayouts);
            collectUnreferenced(mBindGroupLayouts, bindGroupLayouts);
            collectUnreferenced(mShaderModules, shaderModules);
        }
    }

    void DeviceObjectCache::clear()
    {
        Table<ShaderModule> shaderModules;
        Table<BindGroupLayout> bindGroupLayouts;
        Table<PipelineLayout> pipelineLayouts;
        Table<ComputePipeline> computePipelines;
        Table<RenderPipeline> renderPipelines;
        {
            std::lock_guard<std::mutex> lock(mMutex);
            mRenderPipelines.swap(renderPipelines);
            mComputePipelines.swap(computePipelines);
            mPipelineLayouts.swap(pipelineLayouts);
            mBindGroupLayouts.swap(bindGroupLayouts);
            mShaderModules.swap(shaderModules);
        }
    }
} // namespace GVM::RHI::Private
