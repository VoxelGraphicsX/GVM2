#pragma once

#include "SPIRVInstructionBuilder.hpp"

#include <cstdint>
#include <string>
#include <unordered_set>

#include <spirv/unified1/spirv.hpp>

namespace UGLC::CodeGen::SPIRVEmitter
{
    /** Owns the OpCapability and OpExtension sections of one SPIR-V module, emitting each once with any implied prerequisites or extensions. */
    class SPIRVCapabilityTracker
    {
    public:
        /** Emits OpCapability for capability (plus any implied parent capability or required extension) once. */
        void require(spv::Capability capability);

        /** Emits OpExtension for name once. */
        void declareExtension(const char *name);

        /** Returns the encoded OpCapability section. */
        const SPIRVInstructionBuilder &getCapabilities() const { return mCapabilities; }

        /** Returns the encoded OpExtension section. */
        const SPIRVInstructionBuilder &getExtensions() const { return mExtensions; }

    private:
        SPIRVInstructionBuilder mCapabilities;
        SPIRVInstructionBuilder mExtensions;
        std::unordered_set<uint32_t> mDeclaredCapabilities;
        std::unordered_set<std::string> mDeclaredExtensions;
    };
} // namespace UGLC::CodeGen::SPIRVEmitter
