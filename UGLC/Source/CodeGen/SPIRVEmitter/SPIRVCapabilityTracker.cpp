#include "SPIRVCapabilityTracker.hpp"

namespace UGLC::CodeGen::SPIRVEmitter
{
    void SPIRVCapabilityTracker::require(spv::Capability capability)
    {
        if (mDeclaredCapabilities.find(static_cast<uint32_t>(capability)) != mDeclaredCapabilities.end())
        {
            return;
        }
        switch (capability)
        {
        case spv::CapabilityGroupNonUniformBallot:
        case spv::CapabilityGroupNonUniformShuffle:
        case spv::CapabilityGroupNonUniformArithmetic:
        case spv::CapabilityGroupNonUniformQuad:
            require(spv::CapabilityGroupNonUniform);
            break;
        case spv::CapabilitySampledImageArrayNonUniformIndexing:
        case spv::CapabilityStorageImageArrayNonUniformIndexing:
            require(spv::CapabilityShaderNonUniform);
            declareExtension("SPV_EXT_descriptor_indexing");
            break;
        case spv::CapabilityRuntimeDescriptorArray:
            declareExtension("SPV_EXT_descriptor_indexing");
            break;
        case spv::CapabilityFragmentBarycentricKHR:
            declareExtension("SPV_KHR_fragment_shader_barycentric");
            break;
        case spv::CapabilityPhysicalStorageBufferAddresses:
            declareExtension("SPV_KHR_physical_storage_buffer");
            break;
        default:
            break;
        }
        if (mDeclaredCapabilities.insert(static_cast<uint32_t>(capability)).second)
        {
            mCapabilities.appendInstruction(spv::OpCapability, {static_cast<uint32_t>(capability)});
        }
    }

    void SPIRVCapabilityTracker::declareExtension(const char *name)
    {
        if (name != nullptr && mDeclaredExtensions.emplace(name).second)
        {
            mExtensions.appendInstructionWithString(spv::OpExtension, {}, name);
        }
    }
} // namespace UGLC::CodeGen::SPIRVEmitter
