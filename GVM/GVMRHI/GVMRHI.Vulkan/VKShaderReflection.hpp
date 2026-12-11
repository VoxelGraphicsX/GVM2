#pragma once

#include "VKCommon.hpp"

#include <EASTL/string.h>
#include <EASTL/vector.h>

namespace GVM::RHI::Vulkan::Detail
{
    /** Describes one SPIR-V fragment input-attachment descriptor binding needed to build a pixel-local pipeline layout. */
    struct ReflectedInputAttachment
    {
        uint32_t set = 0u;
        uint32_t binding = 0u;
        uint32_t inputAttachmentIndex = 0u;
    };

    /** Extracts sorted input-attachment bindings from the specified SPIR-V fragment entry point. */
    eastl::vector<ReflectedInputAttachment> reflectFragmentInputAttachments(
        const eastl::vector<uint32_t> &spirv,
        const eastl::string &entryPoint);
} // namespace GVM::RHI::Vulkan::Detail
