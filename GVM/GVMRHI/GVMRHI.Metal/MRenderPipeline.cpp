#include "MRenderPipeline.hpp"
#include "MBindGroup.hpp"
#include "MDevice.hpp"
#include "MEnumUtils.hpp"
#include "Private/PixelLocalPassAccess.hpp"
#include <dispatch/dispatch.h>
#include <string>

namespace GVM::RHI::Metal
{
    namespace
    {
        const char *PixelLocalFullscreenVertexShaderSource = R"(
#include <metal_stdlib>
using namespace metal;
struct GVMPixelLocalFullscreenVertexOutput { float4 position [[position]]; };
vertex GVMPixelLocalFullscreenVertexOutput gvmPixelLocalFullscreenVertex(uint vertexID [[vertex_id]])
{
    float2 p = vertexID == 0u ? float2(-1.0, -1.0) : (vertexID == 1u ? float2(3.0, -1.0) : float2(-1.0, 3.0));
    return GVMPixelLocalFullscreenVertexOutput{float4(p, 0.0, 1.0)};
}
)";

        void collectArgumentBufferIndices(NS::Array *arguments, eastl::unordered_set<uint32_t> &indices)
        {
            indices.clear();
            if (arguments == nullptr)
            {
                return;
            }
            for (NS::UInteger i = 0u; i < arguments->count(); ++i)
            {
                auto *arg = arguments->object<MTL::Argument>(i);
                if (arg != nullptr && arg->active() && arg->type() == MTL::ArgumentTypeBuffer)
                {
                    indices.emplace(static_cast<uint32_t>(arg->index()));
                }
            }
        }
    } // namespace

    void MShaderModule::init(MDevice *device, const ShaderModuleDescriptor &descriptor)
    {
        const auto autoreleasePool = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
        mLabelName = descriptor.label;
        mDevice = device;
        NS::Error *error = nullptr;
        if (!descriptor.metallib.empty())
        {
            dispatch_data_t data = dispatch_data_create(descriptor.metallib.data(), descriptor.metallib.size(), nullptr, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
            GVM_REQUIRE(data != nullptr, "Failed to allocate Metal library data.");
            mNativeLibrary = NS::TransferPtr(device->getNativeDevice()->newLibrary(data, &error));
            dispatch_release(data);
        }
        else
        {
            const auto opts = NS::TransferPtr(MTL::CompileOptions::alloc()->init());
            opts->setLanguageVersion(MTL::LanguageVersion::LanguageVersion3_2);
            opts->setFastMathEnabled(true);
            mNativeLibrary = NS::TransferPtr(device->getNativeDevice()->newLibrary(
                NS::String::string(descriptor.code.c_str(), NS::UTF8StringEncoding), opts.get(), &error));
        }
        if (!mNativeLibrary)
        {
            const std::string errStr = (error != nullptr && error->localizedDescription() != nullptr)
                ? error->localizedDescription()->utf8String() : "unknown Metal error";
            const std::string msg = "Failed to create shader module '" + std::string(descriptor.label.c_str()) + "': " + errStr;
            GVM_FATAL(msg.c_str());
        }
    }

    MTL::Function *MShaderModule::makeLibrary(const eastl::string &functionName)
    {
        const auto autoreleasePool = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
        std::lock_guard<std::mutex> lock(mFunctionsMutex);
        if (const auto found = mFunctions.find(functionName); found != mFunctions.end())
        {
            return found->second.get();
        }
        if (!mNativeLibrary)
        {
            return nullptr;
        }
        auto fn = NS::TransferPtr(mNativeLibrary->newFunction(NS::String::string(functionName.data(), NS::UTF8StringEncoding)));
        MTL::Function *raw = fn.get();
        mFunctions.emplace(functionName, eastl::move(fn));
        return raw;
    }

    void MRenderPipeline::init(MDevice *device, const RenderPipelineDescriptor &inputDescriptor)
    {
        const auto autoreleasePool = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
        GVM_REQUIRE(inputDescriptor.vertex.buffers.size() <= MetalMaxVertexBufferCount,
            "Metal render pipelines support at most 22 vertex buffers within the per-stage buffer table.");
        GVM_REQUIRE(inputDescriptor.fragment.targets.size() <= 8u,
            "Metal render pipelines support at most 8 color attachments.");
        RenderPipelineDescriptor descriptor = inputDescriptor;
        GVM_REQUIRE(descriptor.fragment.module != nullptr, "MRenderPipeline::init requires a fragment shader.");
        const bool pixelLocalFetch = Private::isPixelLocalRenderPipelineDescriptor(descriptor) && descriptor.vertex.module == nullptr;
        GVM_REQUIRE(descriptor.vertex.module != nullptr || pixelLocalFetch,
            "MRenderPipeline::init requires a vertex shader for non-pixelLocal pipelines.");
        if (pixelLocalFetch)
        {
            const eastl::string label = descriptor.label.empty()
                ? eastl::string("PixelLocalFullscreenVertexShader")
                : (descriptor.label + ".PixelLocalFullscreenVertexShader");
            mInjectedFullscreenVertexShader = device->createShaderModule({label, PixelLocalFullscreenVertexShaderSource, {}, {}});
            descriptor.vertex.module = mInjectedFullscreenVertexShader;
            descriptor.vertex.entryPoint = "gvmPixelLocalFullscreenVertex";
            descriptor.vertex.buffers.clear();
        }
        const bool isStrip = descriptor.primitive.topology == PrimitiveTopology::LineStrip || descriptor.primitive.topology == PrimitiveTopology::TriangleStrip;
        GVM_REQUIRE(isStrip || descriptor.primitive.stripIndexFormat == IndexFormat::Undefined,
            "stripIndexFormat is only valid for line-strip or triangle-strip pipelines.");

        mDevice = device;
        mDescriptor = descriptor;
        mLabelName = descriptor.label;
        mIsPixelLocalFramebufferFetchPipeline = pixelLocalFetch;
        mPrimitiveTopology = descriptor.primitive.topology;
        mStripIndexFormat = descriptor.primitive.stripIndexFormat;
        mPrimitiveType = translatePrimitiveTopologyToMTL(descriptor.primitive.topology);
        mFrontFaceWinding = translateFrontFaceToMTL(descriptor.primitive.frontFace);
        mCullMode = translateCullMode(descriptor.primitive.cullMode);
        mDepthBias = static_cast<float>(descriptor.depthStencil.depthBias);
        mDepthBiasSlopeScale = descriptor.depthStencil.depthBiasSlopeScale;
        mDepthBiasClamp = descriptor.depthStencil.depthBiasClamp;

        const auto pd = NS::TransferPtr(MTL::RenderPipelineDescriptor::alloc()->init());
        pd->setLabel(NS::String::string(descriptor.label.c_str(), NS::UTF8StringEncoding));
        pd->setVertexFunction(eastl::static_pointer_cast<MShaderModule>(descriptor.vertex.module)->makeLibrary(descriptor.vertex.entryPoint));
        pd->setFragmentFunction(eastl::static_pointer_cast<MShaderModule>(descriptor.fragment.module)->makeLibrary(descriptor.fragment.entryPoint));

        for (size_t i = 0u; i < descriptor.fragment.targets.size(); ++i)
        {
            const auto &c = descriptor.fragment.targets[i];
            auto *cad = pd->colorAttachments()->object(i);
            cad->setPixelFormat(translateTextureFormatToMTL(c.format));
            cad->setBlendingEnabled(c.blendEnabled > 0u);
            cad->setSourceRGBBlendFactor(translateBlendFactorToMTL(c.blend.color.srcFactor));
            cad->setDestinationRGBBlendFactor(translateBlendFactorToMTL(c.blend.color.dstFactor));
            cad->setRgbBlendOperation(translateBlendOperationToMTL(c.blend.color.operation));
            cad->setSourceAlphaBlendFactor(translateBlendFactorToMTL(c.blend.alpha.srcFactor));
            cad->setDestinationAlphaBlendFactor(translateBlendFactorToMTL(c.blend.alpha.dstFactor));
            cad->setAlphaBlendOperation(translateBlendOperationToMTL(c.blend.alpha.operation));
            cad->setWriteMask(translateColorWriteMaskToMTL(c.writeMask));
        }
        if (descriptor.depthStencil.format != TextureFormat::Undefined)
        {
            GVM_REQUIRE(!Private::hasStencilAspect(descriptor.depthStencil.format),
                "MRenderPipeline::init: stencil texture formats are not supported yet.");
            pd->setDepthAttachmentPixelFormat(translateTextureFormatToMTL(descriptor.depthStencil.format));
        }
        const auto depthDesc = NS::TransferPtr(MTL::DepthStencilDescriptor::alloc()->init());
        if (descriptor.depthStencil.depthTestEnabled || descriptor.depthStencil.depthWriteEnabled)
        {
            depthDesc->setDepthCompareFunction(
                descriptor.depthStencil.depthTestEnabled
                    ? translateCompareFunctionToMTL(descriptor.depthStencil.depthCompare)
                    : MTL::CompareFunctionAlways);
            depthDesc->setDepthWriteEnabled(descriptor.depthStencil.depthWriteEnabled);
        }
        mNativeDepthStencilState = NS::TransferPtr(device->getNativeDevice()->newDepthStencilState(depthDesc.get()));

        const auto vd = NS::TransferPtr(MTL::VertexDescriptor::alloc()->init());
        for (uint32_t i = 0u; i < descriptor.vertex.buffers.size(); ++i)
        {
            const auto &buf = descriptor.vertex.buffers[i];
            auto *layoutDesc = vd->layouts()->object(metalVertexBufferIndex(i));
            layoutDesc->setStride(buf.arrayStride);
            layoutDesc->setStepFunction(descriptor.tessellation
                ? MTL::VertexStepFunction::VertexStepFunctionPerPatchControlPoint
                : translateVertexStepModeToMTL(buf.stepMode));
            for (const auto &attr : buf.attributes)
            {
                GVM_REQUIRE(attr.shaderLocation < 31u,
                    "MRenderPipeline::init vertex attribute shaderLocation exceeds Metal limit (31).");
                auto *ad = vd->attributes()->object(attr.shaderLocation);
                ad->setFormat(translateVertexFormatToMTL(attr.format));
                ad->setOffset(attr.offset);
                ad->setBufferIndex(metalVertexBufferIndex(i));
            }
        }
        pd->setVertexDescriptor(vd.get());
        pd->setSupportIndirectCommandBuffers(true);

        NS::Error *err = nullptr;
        MTL::AutoreleasedRenderPipelineReflection reflection = nullptr;
        const auto *layout = static_cast<const MPipelineLayout *>(descriptor.layout.get());
        const bool needsReflection = layout == nullptr || layout->getDescriptor().arguments.byteSize == 0u;
        mNativePipelineState = NS::TransferPtr(device->getNativeDevice()->newRenderPipelineState(
            pd.get(), needsReflection ? MTL::PipelineOptionArgumentInfo : MTL::PipelineOptionNone,
            needsReflection ? &reflection : nullptr, &err));
        if (!mNativePipelineState)
        {
            const std::string detail = (err != nullptr && err->localizedDescription() != nullptr)
                ? err->localizedDescription()->cString(NS::UTF8StringEncoding) : "unknown Metal error";
            const std::string msg = "Failed to create Metal render pipeline: " + detail;
            GVM_FATAL(msg.c_str());
        }
        if (reflection != nullptr)
        {
            collectArgumentBufferIndices(reflection->vertexArguments(), mVertexArgumentBufferIndices);
            collectArgumentBufferIndices(reflection->fragmentArguments(), mFragmentArgumentBufferIndices);
        }
    }

    MTL::RenderPipelineState *MRenderPipeline::getNativePipelineState() const { return mNativePipelineState.get(); }
    MTL::DepthStencilState *MRenderPipeline::getNativeDepthState() const { return mNativeDepthStencilState.get(); }
    MTL::CullMode MRenderPipeline::getCullMode() const { return mCullMode; }
    MTL::PrimitiveType MRenderPipeline::getPrimitiveType() const { return mPrimitiveType; }
    MTL::Winding MRenderPipeline::getFrontFaceWinding() const { return mFrontFaceWinding; }
    PrimitiveTopology MRenderPipeline::getPrimitiveTopology() const { return mPrimitiveTopology; }
    IndexFormat MRenderPipeline::getStripIndexFormat() const { return mStripIndexFormat; }
    float MRenderPipeline::getDepthBias() const { return mDepthBias; }
    float MRenderPipeline::getDepthBiasSlopeScale() const { return mDepthBiasSlopeScale; }
    float MRenderPipeline::getDepthBiasClamp() const { return mDepthBiasClamp; }
    bool MRenderPipeline::usesVertexArgumentBuffer(uint32_t index) const { return mVertexArgumentBufferIndices.find(index) != mVertexArgumentBufferIndices.end(); }
    bool MRenderPipeline::usesFragmentArgumentBuffer(uint32_t index) const { return mFragmentArgumentBufferIndices.find(index) != mFragmentArgumentBufferIndices.end(); }
    bool MRenderPipeline::isPixelLocalFramebufferFetchPipeline() const { return mIsPixelLocalFramebufferFetchPipeline; }
    const RenderPipelineDescriptor &MRenderPipeline::getDescriptor() const { return mDescriptor; }
} // namespace GVM::RHI::Metal
