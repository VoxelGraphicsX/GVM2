#include "MComputePipeline.hpp"
#include "MBindGroup.hpp"
#include "MDevice.hpp"
#include "MRenderPipeline.hpp"
#include <string>

namespace GVM::RHI::Metal
{
    MComputePipeline::MComputePipeline() = default;

    void MComputePipeline::init(MDevice *device, const ComputePipelineDescriptor &descriptor)
    {
        const auto autoreleasePool = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
        GVM_REQUIRE(descriptor.compute.module != nullptr, "MComputePipeline::init requires a non-null compute shader module.");
        mDevice = device;
        mDescriptor = descriptor;
        auto *computeLibrary = eastl::static_pointer_cast<MShaderModule>(descriptor.compute.module)->makeLibrary(descriptor.compute.entryPoint);
        GVM_REQUIRE(computeLibrary != nullptr, "MComputePipeline::init could not find the requested compute shader entry point.");
        NS::Error *error = nullptr;
        mNativePipelineState = NS::TransferPtr(device->getNativeDevice()->newComputePipelineState(computeLibrary, &error));
        if (!mNativePipelineState)
        {
            const std::string detail = (error != nullptr && error->localizedDescription() != nullptr)
                ? error->localizedDescription()->utf8String() : "unknown Metal error";
            const std::string msg = "Failed to create compute pipeline state: " + detail;
            GVM_FATAL(msg.c_str());
        }
        mLocalThreadGroupSize = MTL::Size(descriptor.compute.workgroupX, descriptor.compute.workgroupY, descriptor.compute.workgroupZ);
    }

    MTL::ComputePipelineState *MComputePipeline::getNativePipelineState() const { return mNativePipelineState.get(); }
    MTL::Size MComputePipeline::getLocalThreadGroupSize() const { return mLocalThreadGroupSize; }
} // namespace GVM::RHI::Metal
