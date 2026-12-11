#include "VKShaderReflection.hpp"

#include <spirv_reflect.h>

#include <EASTL/algorithm.h>

namespace GVM::RHI::Vulkan::Detail
{
    namespace
    {
        /** RAII guard destroying a SPIRV-Reflect shader module handle on scope exit. */
        struct ShaderModuleGuard
        {
            SpvReflectShaderModule module = {};
            bool valid = false;

            ~ShaderModuleGuard()
            {
                if (valid)
                {
                    spvReflectDestroyShaderModule(&module);
                }
            }
        };
    } // namespace

    eastl::vector<ReflectedInputAttachment> reflectFragmentInputAttachments(
        const eastl::vector<uint32_t> &spirv,
        const eastl::string &entryPoint)
    {
        GVM_REQUIRE(!spirv.empty(), "SPIR-V reflection requires non-empty SPIR-V bytecode.");
        GVM_REQUIRE(!entryPoint.empty(), "SPIR-V reflection requires a non-empty fragment entry point.");

        ShaderModuleGuard guard;
        const SpvReflectResult result = spvReflectCreateShaderModule(spirv.size() * sizeof(uint32_t), spirv.data(), &guard.module);
        GVM_REQUIRE(result == SPV_REFLECT_RESULT_SUCCESS, "spvReflectCreateShaderModule failed.");
        guard.valid = true;

        eastl::vector<ReflectedInputAttachment> bindings;
        for (uint32_t epIndex = 0u; epIndex < guard.module.entry_point_count; ++epIndex)
        {
            const SpvReflectEntryPoint &ep = guard.module.entry_points[epIndex];
            if (ep.name == nullptr || entryPoint != ep.name)
            {
                continue;
            }
            GVM_REQUIRE(ep.shader_stage == SPV_REFLECT_SHADER_STAGE_FRAGMENT_BIT,
                "Pixel-local input attachment reflection requires a fragment shader entry point.");
            for (uint32_t setIndex = 0u; setIndex < ep.descriptor_set_count; ++setIndex)
            {
                const SpvReflectDescriptorSet &set = ep.descriptor_sets[setIndex];
                for (uint32_t bindingIndex = 0u; bindingIndex < set.binding_count; ++bindingIndex)
                {
                    const SpvReflectDescriptorBinding *binding = set.bindings[bindingIndex];
                    if (binding != nullptr && binding->descriptor_type == SPV_REFLECT_DESCRIPTOR_TYPE_INPUT_ATTACHMENT)
                    {
                        bindings.push_back({binding->set, binding->binding, binding->input_attachment_index});
                    }
                }
            }
            eastl::sort(bindings.begin(), bindings.end(), [](const ReflectedInputAttachment &lhs, const ReflectedInputAttachment &rhs)
            {
                return lhs.set != rhs.set ? lhs.set < rhs.set : lhs.binding < rhs.binding;
            });
            return bindings;
        }
        GVM_FATAL("Fragment shader entry point was not found in SPIR-V module.");
    }
} // namespace GVM::RHI::Vulkan::Detail
