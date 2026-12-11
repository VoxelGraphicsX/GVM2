#pragma once
#include "MDefines.hpp"
#include <EASTL/shared_ptr.h>
#include <EASTL/unordered_map.h>
#include <EASTL/unordered_set.h>
#include <GVMRHI/GVMRHI.hpp>
#include <Metal/Metal.hpp>
#include <mutex>

namespace GVM::RHI::Metal
{
    class MShaderModule final : public ShaderModuleImpl
    {
    public:
        MShaderModule() = default;
        ~MShaderModule() override = default;
        void init(MDevice *device, const ShaderModuleDescriptor &descriptor);
        MTL::Function *makeLibrary(const eastl::string &functionName);

    private:
        MDevice *mDevice = nullptr;
        NS::SharedPtr<MTL::Library> mNativeLibrary;
        eastl::unordered_map<eastl::string, NS::SharedPtr<MTL::Function>> mFunctions;
        std::mutex mFunctionsMutex;
    };

    class MRenderPipeline final : public RenderPipelineImpl
    {
    public:
        MRenderPipeline() = default;
        ~MRenderPipeline() override = default;
        void init(MDevice *device, const RenderPipelineDescriptor &descriptor);
        MTL::RenderPipelineState *getNativePipelineState() const;
        MTL::DepthStencilState *getNativeDepthState() const;
        MTL::CullMode getCullMode() const;
        MTL::PrimitiveType getPrimitiveType() const;
        MTL::Winding getFrontFaceWinding() const;
        PrimitiveTopology getPrimitiveTopology() const;
        IndexFormat getStripIndexFormat() const;
        float getDepthBias() const;
        float getDepthBiasSlopeScale() const;
        float getDepthBiasClamp() const;
        bool usesVertexArgumentBuffer(uint32_t index) const;
        bool usesFragmentArgumentBuffer(uint32_t index) const;
        bool isPixelLocalFramebufferFetchPipeline() const;
        const RenderPipelineDescriptor &getDescriptor() const;

    private:
        MDevice *mDevice = nullptr;
        RenderPipelineDescriptor mDescriptor;
        NS::SharedPtr<MTL::RenderPipelineState> mNativePipelineState;
        NS::SharedPtr<MTL::DepthStencilState> mNativeDepthStencilState;
        MTL::CullMode mCullMode = MTL::CullModeNone;
        MTL::PrimitiveType mPrimitiveType = MTL::PrimitiveType::PrimitiveTypeTriangle;
        MTL::Winding mFrontFaceWinding = MTL::Winding::WindingCounterClockwise;
        PrimitiveTopology mPrimitiveTopology = PrimitiveTopology::TriangleList;
        IndexFormat mStripIndexFormat = IndexFormat::Undefined;
        float mDepthBias = 0.0f;
        float mDepthBiasSlopeScale = 0.0f;
        float mDepthBiasClamp = 0.0f;
        eastl::unordered_set<uint32_t> mVertexArgumentBufferIndices;
        eastl::unordered_set<uint32_t> mFragmentArgumentBufferIndices;
        ShaderModule mInjectedFullscreenVertexShader = nullptr;
        bool mIsPixelLocalFramebufferFetchPipeline = false;
    };
} // namespace GVM::RHI::Metal
