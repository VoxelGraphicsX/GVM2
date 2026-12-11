#include "MIndirectBufferConvertShaderExecutor.hpp"
#include "../MComputePipeline.hpp"
#include "../MDevice.hpp"
#include "MUtilShaders.hpp"
#include <xGEFoundation/xMath.hpp>
namespace GVM::RHI::Metal
{
    /** Matches the uniform layout consumed by the native indirect conversion shaders. */
    struct IndirectCommandInfo
    {
        uint32_t PrimitiveType;
        uint32_t MaxCommandCount;
        uint32_t IterationCount;
        uint32_t MaxThreadsCount;
        uint32_t CommandStride;
        uint64_t CountAddress;
    };

    MIndirectBufferConvertShaderExecutorImpl::MIndirectBufferConvertShaderExecutorImpl()
    {
    }

    MIndirectBufferConvertShaderExecutorImpl::~MIndirectBufferConvertShaderExecutorImpl()
    {
    }

    void MIndirectBufferConvertShaderExecutorImpl::init(MDevice *device, const MIndirectBufferConvertShaderExecutorDescriptor &descriptor)
    {
        mDevice = device;
        (void)descriptor;
        mDrawIndexed32Pipeline = createIndexedPipeline(MTL::IndexTypeUInt32);
        mDrawIndexed16Pipeline = createIndexedPipeline(MTL::IndexTypeUInt16);
        mDrawPipeline = createDrawPipeline();
    }

    ComputePipeline MIndirectBufferConvertShaderExecutorImpl::createIndexedPipeline(MTL::IndexType indexType)
    {
        const eastl::string indexTypeName = indexType == MTL::IndexTypeUInt16 ? "ushort" : "uint";
        auto shaderModule = mDevice->createShaderModule({
            .code = getIndirectIndexedRenderCommandConvertShader(indexTypeName),
        });
        return mDevice->createComputePipeline({
            .compute = {
                .module = shaderModule,
                .entryPoint = "convertIndirectIndexedCommands",
                .workgroupX = 64,
                .workgroupY = 1,
                .workgroupZ = 1,
            },
        });
    }

    ComputePipeline MIndirectBufferConvertShaderExecutorImpl::createDrawPipeline()
    {
        auto shaderModule = mDevice->createShaderModule({
            .code = getIndirectRenderCommandConvertShader(),
        });
        return mDevice->createComputePipeline({
            .compute = {
                .module = shaderModule,
                .entryPoint = "convertIndirectCommands",
                .workgroupX = 64,
                .workgroupY = 1,
                .workgroupZ = 1,
            },
        });
    }


    /** Encodes ordered preparation phases directly on commandBuffer using native Metal encoders. */
    void MIndirectBufferConvertShaderExecutorImpl::execute(
        MTL::CommandBuffer &commandBuffer,
        const eastl::string &renderpassLabel,
        const eastl::vector<MIndirectIndexedRenderCommandConvertOptions> &options)
    {
        const auto autoreleasePool = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());

        MTL::BlitCommandEncoder *resetBlit = commandBuffer.blitCommandEncoder();
        resetBlit->setLabel(NS::String::string((renderpassLabel + " :: icb reset").c_str(), NS::UTF8StringEncoding));
        for (const auto &opt : options)
        {
            resetBlit->resetCommandsInBuffer(opt.nativeICB, NS::Range(0, opt.indirectCommandCount));
        }
        resetBlit->endEncoding();

        MTL::ComputeCommandEncoder *compute = commandBuffer.computeCommandEncoder();
        compute->setLabel(NS::String::string((renderpassLabel + " :: ICB Convert Compute Pass").c_str(), NS::UTF8StringEncoding));
        const MComputePipeline *boundPipeline = nullptr;
        for (const auto &opt : options)
        {
            const ComputePipeline &selected = opt.commandType == MTL::IndirectCommandTypeDrawIndexed
                ? (opt.indexType == MTL::IndexTypeUInt16 ? mDrawIndexed16Pipeline : mDrawIndexed32Pipeline)
                : mDrawPipeline;
            const auto *pipeline = static_cast<const MComputePipeline *>(selected.get());
            if (pipeline != boundPipeline)
            {
                compute->setComputePipelineState(pipeline->getNativePipelineState());
                boundPipeline = pipeline;
            }

            IndirectCommandInfo info{};
            info.PrimitiveType = opt.indirectRenderCommandDrawPrimitiveType;
            const uint64_t commandSize = opt.commandType == MTL::IndirectCommandTypeDrawIndexed
                ? sizeof(IndirectIndexedRenderCommand) : sizeof(IndirectRenderCommand);
            const uint64_t availableCommands = opt.indirectBuffer.size < commandSize ? 0u
                : (1u + (opt.indirectBuffer.size - commandSize) / opt.indirectCommandStride);
            info.MaxCommandCount = static_cast<uint32_t>(eastl::min<uint64_t>(opt.indirectCommandCount, availableCommands));
            info.IterationCount = opt.indirectCommandCount / MaxThreads + (opt.indirectCommandCount % MaxThreads != 0u);
            info.MaxThreadsCount = MaxThreads;
            info.CommandStride = opt.indirectCommandStride;
            info.CountAddress = opt.countAddress;

            const uint32_t threadsCount = eastl::min(opt.indirectCommandCount, MaxThreads);
            compute->setBytes(&info, sizeof(info), 0);
            compute->setBuffer(opt.nativeIndirectBuffer, opt.indirectBuffer.offset, 1);
            compute->setBuffer(opt.nativeICBArgumentBuffer, 0, 2);
            compute->useResource(opt.nativeICB, MTL::ResourceUsageWrite);
            if (opt.nativeCountBuffer != nullptr)
            {
                compute->useResource(opt.nativeCountBuffer, MTL::ResourceUsageRead);
            }
            if (opt.commandType == MTL::IndirectCommandTypeDrawIndexed)
            {
                compute->setBuffer(opt.nativeIndexBuffer, opt.indexBuffer.offset, 3);
            }
            compute->dispatchThreadgroups(
                MTL::Size(eastl::max(xGE::Math::IntRoundUp(threadsCount, 64), uint32_t(1)), 1, 1),
                pipeline->getLocalThreadGroupSize());
        }
        compute->endEncoding();

        MTL::BlitCommandEncoder *optBlit = commandBuffer.blitCommandEncoder();
        optBlit->setLabel(NS::String::string((renderpassLabel + " :: icb optimize").c_str(), NS::UTF8StringEncoding));
        for (const auto &opt : options)
        {
            optBlit->optimizeIndirectCommandBuffer(opt.nativeICB, NS::Range(0, opt.indirectCommandCount));
        }
        optBlit->endEncoding();
    }


} // namespace GVM::RHI::Metal
