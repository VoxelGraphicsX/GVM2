#pragma once
#include <cstdint>
#include <string_view>
namespace UGLC::CodeGen
{
    /** Selects readonly Args fields only in the isolated shader semantic frontend. */
    inline constexpr const char mUGLShaderArgsReadonlyMacro[] = "__UGLC_SHADER_ARGS_READONLY__";

    inline constexpr std::string_view mUGLCTORName = "UGLCTORFUNC";
    inline constexpr std::string_view mUGLBindGroupBaseName = "UGL::IBindGroup";
    inline constexpr std::string_view mUGLBindGroupName = "UGL::BindGroup";
    inline constexpr std::string_view mUGLFrameBufferBaseName = "UGL::IFrameBuffer";
    inline constexpr std::string_view mUGLRenderClassBaseName = "UGL::IRenderClass";
    inline constexpr std::string_view mUGLPixelLocalRenderClassBaseName = "UGL::IPixelLocalRenderClass";
    inline constexpr std::string_view mUGLComputeClassBaseName = "UGL::IComputeClass";
    inline constexpr std::string_view mUGLRenderSetBaseName = "UGL::IRenderSet";
    inline constexpr std::string_view mUGLCTORFunctionName = "create";
    inline constexpr std::string_view mUGLColorAttachmentName = "UGL::ColorAttachment";
    inline constexpr std::string_view mUGLDepthAttachmentName = "UGL::DepthStencilAttachment";
    inline constexpr std::string_view mUGLPixelLocalColorAttachmentName = "UGL::PixelLocalColorAttachment";
    inline constexpr std::string_view mUGLPixelLocalDepthAttachmentName = "UGL::PixelLocalDepthAttachment";
    inline constexpr std::string_view mUGLShaderUniformBufferName = "UGL::UniformBuffer";
    inline constexpr std::string_view mUGLShaderStructuredBufferName = "UGL::StructuredBuffer";
    inline constexpr std::string_view mUGLShaderRWStructuredBufferName = "UGL::RWStructuredBuffer";
    inline constexpr std::string_view mUGLShaderLegacyStorageBufferName = "UGL::StorageBuffer";
    inline constexpr std::string_view mUGLShaderTexture2DName = "UGL::Texture2D";
    inline constexpr std::string_view mUGLShaderRWTexture2DName = "UGL::RWTexture2D";
    inline constexpr std::string_view mUGLShaderSamplerName = "UGL::Sampler";
    inline constexpr std::string_view mUGLShaderAtomicName = "UGL::Atomic";
    inline constexpr std::string_view mUGLHostBufferName = "UGL::Buffer";
    inline constexpr std::string_view mUGLHostBufferRangeName = "UGL::BufferRange";
    inline constexpr std::string_view mUGLHostTextureName = "UGL::Texture";
    inline constexpr std::string_view mUGLHostTextureViewName = "UGL::TextureView";
    inline constexpr std::string_view mUGLHostDeviceName = "UGL::Device";
    inline constexpr std::string_view mUGLHostQueueName = "UGL::Queue";
    inline constexpr std::string_view mUGLFunctionWaveGetLaneIndexName = "UGL::WaveGetLaneIndex";
    inline constexpr std::string_view mUGLFunctionWaveGetLaneCountName = "UGL::WaveGetLaneCount";
    inline constexpr std::string_view mUGLFunctionWaveReadLaneAtName = "UGL::WaveReadLaneAt";
    inline constexpr std::string_view mUGLFunctionWaveReadLaneFirstName = "UGL::WaveReadLaneFirst";
    inline constexpr std::string_view mUGLFunctionWaveActiveBallotName = "UGL::WaveActiveBallot";
    inline constexpr std::string_view mUGLFunctionWaveActiveCountBitsName = "UGL::WaveActiveCountBits";
    inline constexpr std::string_view mUGLFunctionWavePrefixCountBitsName = "UGL::WavePrefixCountBits";
    inline constexpr std::string_view mUGLFunctionWavePrefixSumName = "UGL::WavePrefixSum";
    inline constexpr std::string_view mUGLFunctionWaveMatchName = "UGL::WaveMatch";
    inline constexpr std::string_view mUGLFunctionWaveReadAcrossXName = "UGL::WaveReadAcrossX";
    inline constexpr std::string_view mUGLFunctionWaveReadAcrossYName = "UGL::WaveReadAcrossY";
    inline constexpr std::string_view mUGLFunctionWaveReadAcrossDiagonalName = "UGL::WaveReadAcrossDiagonal";
    inline constexpr std::string_view mUGLFunctionQuadReadLaneAtName = "UGL::QuadReadLaneAt";
    inline constexpr std::string_view mUGLFunctionQuadReadAcrossXName = "UGL::QuadReadAcrossX";
    inline constexpr std::string_view mUGLFunctionQuadReadAcrossYName = "UGL::QuadReadAcrossY";
    inline constexpr std::string_view mUGLFunctionQuadReadAcrossDiagonalName = "UGL::QuadReadAcrossDiagonal";
    inline constexpr std::string_view mUGLFunctionDiscardFragmentName = "UGL::discard_fragment";
    inline constexpr std::string_view mUGLFunctionClipName = "UGL::clip";
    inline constexpr std::string_view mUGLFunctionGroupMemoryBarrierName = "UGL::GroupMemoryBarrier";
    inline constexpr std::string_view mUGLFunctionGroupMemoryBarrierWithGroupSyncName = "UGL::GroupMemoryBarrierWithGroupSync";
    inline constexpr std::string_view mUGLFunctionDeviceMemoryBarrierName = "UGL::DeviceMemoryBarrier";
    inline constexpr std::string_view mUGLFunctionDeviceMemoryBarrierWithGroupSyncName = "UGL::DeviceMemoryBarrierWithGroupSync";
    inline constexpr std::string_view mUGLFunctionAllMemoryBarrierWithGroupSyncName = "UGL::AllMemoryBarrierWithGroupSync";
    inline constexpr std::string_view mUGLAttributeSlotName = "Slot";
    inline constexpr std::string_view mUGLAttributeBindingName = "Binding";
    inline constexpr std::string_view mUGLAttributeVertexInputName = "VertexInput";
    inline constexpr std::string_view mUGLAttributeVertexIDName = "VertexID";
    inline constexpr std::string_view mUGLAttributePositionName = "Position";
    inline constexpr std::string_view mUGLAttributeClipDistanceName = "ClipDistance";
    inline constexpr std::string_view mUGLAttributeInstanceIDName = "InstanceID";
    inline constexpr std::string_view mUGLAttributePrimitiveIDName = "PrimitiveID";
    inline constexpr std::string_view mUGLAttributeRenderEntityIDName = "RenderEntityID";
    inline constexpr std::string_view mUGLAttributeRenderEntityInstanceIDName = "RenderEntityInstanceID";
    inline constexpr std::string_view mUGLAttributeAttributeName = "Attribute";
    inline constexpr std::string_view mUGLAttributeBarycentricsName = "Barycentrics";
    inline constexpr std::string_view mUGLAttributePixelLocalInputName = "PixelLocalInput";
    inline constexpr std::string_view mUGLAttributePixelCoordName = "PixelCoord";
    inline constexpr std::string_view mUGLAttributeSampleIndexName = "SampleIndex";
    inline constexpr std::string_view mUGLAttributeDispatchThreadIDName = "DispatchThreadID";
    inline constexpr std::string_view mUGLAttributeGroupThreadIDName = "GroupThreadID";
    inline constexpr std::string_view mUGLAttributeWaveLaneIndexName = "WaveLaneIndex";
    inline constexpr std::string_view mUGLAttributeWaveLaneCountName = "WaveLaneCount";
    inline constexpr std::string_view mUGLAttributeGroupIDName = "GroupID";
    inline constexpr std::string_view mUGLAttributeGroupIndexName = "GroupIndex";
    inline constexpr std::string_view mUGLAttributeINName = "IN";
    inline constexpr std::string_view mUGLAttributeOUTName = "OUT";
    inline constexpr std::string_view mUGLAttributeINOUTName = "INOUT";
    inline constexpr std::string_view mUGLAttributeExportName = "Export";
    inline constexpr std::string_view mUGLAttributeDomainLocationName = "DomainLocation";
    inline constexpr std::string_view mUGLVertexShaderFunctionName = "vertex";
    inline constexpr std::string_view mUGLHullShaderFunctionName = "hull";
    inline constexpr std::string_view mUGLDomainShaderFunctionName = "domain";
    inline constexpr std::string_view mUGLFragmentShaderFunctionName = "fragment";
    inline constexpr std::string_view mUGLPixelShaderFunctionName = "pixel";
    inline constexpr std::string_view mUGLComputeShaderFunctionName = "compute";
    inline constexpr std::string_view mUGLConstantsHullShaderFunctionName = "ConstantsHullFunc";
    inline constexpr std::string_view mUGLAbstractRendererClassName = "UGL::AbstractRenderer";
    inline constexpr std::string_view mUGLDeviceImplName = "UGL::DeviceImpl";
    inline constexpr std::string_view mUGLRenderSetName = "UGL::RenderSet";
    inline constexpr std::string_view mUGLRenderSetViewName = "UGL::RenderSetView";
    inline constexpr std::string_view mUGLRenderSetVertexBuffer = "RenderSetVertexBuffer";
    inline constexpr std::string_view mUGLRenderSetIndexBuffer = "RenderSetIndexBuffer";
    inline constexpr std::string_view mUGLRenderSetBufferComponentName = "BufferComponent";
    inline constexpr std::string_view mUGLRenderSetTextureComponentName = "TextureComponent";
    inline constexpr std::string_view mUGLTexture2DArrayName = "Texture2DArray";
    inline constexpr std::string_view mUGLRWTexture2DArrayName = "RWTexture2DArray";
    inline constexpr std::string_view mUGLTexture3DName = "Texture3D";
    inline constexpr std::string_view mUGLRWTexture3DName = "RWTexture3D";

    inline constexpr std::string_view mUGLRenderSetBufferComponentClassName = "UGL::BufferComponent";
    inline constexpr std::string_view mUGLRenderSetTextureComponentClassName = "UGL::TextureComponent";
    inline constexpr std::string_view mUGLShaderTexture2DArrayName = "UGL::Texture2DArray";
    inline constexpr std::string_view mUGLShaderRWTexture2DArrayName = "UGL::RWTexture2DArray";
    inline constexpr std::string_view mUGLShaderTexture3DName = "UGL::Texture3D";
    inline constexpr std::string_view mUGLShaderRWTexture3DName = "UGL::RWTexture3D";

    inline constexpr std::string_view mUGLDepthStencilAttachmentNoWrite = "UGL::DepthStencilAttachmentWritePattern::None";
    inline constexpr std::string_view mUGLDepthStencilAttachmentWriteLess = "UGL::DepthStencilAttachmentWritePattern::Less";
    inline constexpr std::string_view mUGLDepthStencilAttachmentWriteGreater = "UGL::DepthStencilAttachmentWritePattern::Greater";
    inline constexpr std::string_view mUGLPixelLocalLoadDontCare = "UGL::PixelLocalLoad::DontCare";
    inline constexpr std::string_view mUGLPixelLocalLoadClear = "UGL::PixelLocalLoad::Clear";
    inline constexpr std::string_view mUGLPixelLocalLoadLoad = "UGL::PixelLocalLoad::Load";
    inline constexpr std::string_view mUGLPixelLocalStoreDiscard = "UGL::PixelLocalStore::Discard";
    inline constexpr std::string_view mUGLPixelLocalStoreStore = "UGL::PixelLocalStore::Store";

    inline constexpr std::string_view mUGLShaderUniformBufferDataPacker = "UGL::Private::UniformBufferDataPacker";
    inline constexpr std::string_view mUGLShaderBaseTexture2DAccessPacker = "UGL::Private::BaseTexture2DAccessPacker";
    inline constexpr std::string_view mUGLShaderTexture2DAccessPacker = "UGL::Private::Texture2DAccessPacker";
    inline constexpr std::string_view mUGLShaderRWTexture2DAccessPacker = "UGL::Private::RWTexture2DAccessPacker";

    inline constexpr std::string_view mUGLShaderBaseTexture2DArrayAccessPacker = "UGL::Private::BaseTexture2DArrayAccessPacker";
    inline constexpr std::string_view mUGLShaderTexture2DArrayAccessPacker = "UGL::Private::Texture2DArrayAccessPacker";
    inline constexpr std::string_view mUGLShaderRWTexture2DArrayAccessPacker = "UGL::Private::RWTexture2DArrayAccessPacker";
    inline constexpr std::string_view mUGLShaderTexture3DAccessPacker = "UGL::Private::Texture3DAccessPacker";
    inline constexpr std::string_view mUGLShaderRWTexture3DAccessPacker = "UGL::Private::RWTexture3DAccessPacker";

    inline constexpr std::string_view VertexShaderEntryName = "vertexMain";
    inline constexpr std::string_view VertexFuncNameInRenderClass = "vertex";
    inline constexpr std::string_view FragmentShaderEntryName = "fragmentMain";
    inline constexpr std::string_view FragmentFuncNameInRenderClass = "fragment";
    inline constexpr std::string_view PixelFuncNameInPixelLocalRenderClass = "pixel";
    inline constexpr std::string_view ComputeShaderEntryName = "computeMain";
    inline constexpr std::string_view ComputeFuncNameInRenderClass = "compute";

    inline constexpr std::string_view mUGLExportFileMacro = "__UGL_EXPORTS_HPP";

    static constexpr int MaxBindGroupCount = 8;
    /** Fixed Metal buffer index of the Args root; must match GVMRHI.Metal MetalArgumentRootBufferIndex while bind groups use buffer(0..MaxBindGroupCount-1). */
    static constexpr int MetalArgumentRootBufferIndex = MaxBindGroupCount;
    static constexpr int MaxBindGroupResourceBindingCount = 32;
    static constexpr std::uint32_t RenderTextureMaxTextureCountPerEntity = 8u;
} // namespace UGLC::CodeGen
