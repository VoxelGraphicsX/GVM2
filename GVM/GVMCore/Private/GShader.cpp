#include "GShader.hpp"
#include <GVMRHI/GVMAssert.hpp>
#include <xGEFoundation/xMath.hpp>
namespace GVM::Core
{
    namespace
    {
        /** Captures the pipeline and pass-ordered Slot state bound before one task's draw or dispatch. */
        template <class TPipeline>
        struct SlotBinding
        {
            TPipeline pipeline;
            eastl::shared_ptr<SlotTaskState> state;
            eastl::intrusive_ptr<RenderSet> renderSet;
            int renderSetBindGroupIndex;

            /** Binds the pipeline, every recorded Slot group, and the reserved RenderSet group when present. */
            template <class TPass>
            void bind(TPass &pass) const
            {
                pass->setPipeline(pipeline);
                for (auto &[index, bindGroup] : state->bindGroups)
                {
                    pass->setBindGroup(bindGroup, index);
                }
                if (renderSet != nullptr)
                {
                    pass->setBindGroup(renderSet->getBindGroup(), renderSetBindGroupIndex);
                }
            }
        };

        /** Captures the RenderSet default vertex and index buffers a render task binds after its Slot state. */
        struct RenderSlotBinding
        {
            SlotBinding<GVM::RHI::RenderPipeline> slots;
            bool renderSetVertexBufferBindingEnabled;
            bool bindIndexBuffer;

            /** Binds the pipeline and Slot groups, then the RenderSet group plus its default vertex/index buffers when present. */
            void bind(GVM::RHI::RenderPassEncoder &pass) const
            {
                slots.bind(pass);
                if (slots.renderSet != nullptr)
                {
                    if (renderSetVertexBufferBindingEnabled && !slots.state->vertexBufferSet)
                    {
                        pass->setVertexBuffer(RHI::BufferRange(slots.renderSet->getVertexBuffer(), 0, GVM::RHI::WholeSize), 0);
                    }
                    if (bindIndexBuffer && !slots.state->indexBufferSet)
                    {
                        pass->setIndexBuffer(RHI::BufferRange(slots.renderSet->getIndexBuffer()), slots.renderSet->getIndexFormat());
                    }
                    slots.state->vertexBufferSet = false;
                    slots.state->indexBufferSet = false;
                }
            }
        };

        /** Builds a render pass task with the supplied draw callback and phase requirement. */
        template <class TFn>
        RenderPassTaskDescriptor makeDrawTask(
            TFn &&fn,
            RenderPassPhaseRequirement phase = RenderPassPhaseRequirement::OrdinaryOrPixelLocal)
        {
            RenderPassTaskDescriptor desp;
            desp.phaseRequirement = phase;
            desp.drawFn = eastl::forward<TFn>(fn);
            return desp;
        }

        /** Builds a pass-ordered Slot bind-group update task shared by render, pixel-local, and compute shader classes. */
        template <class TTask, class TEncoder>
        TTask makeSetBindGroupTask(
            const eastl::shared_ptr<SlotTaskState> &state,
            uint32_t slot,
            const GVM::RHI::BindGroup &bindgroup,
            int reservedSlot,
            RenderPassPhaseRequirement phase = RenderPassPhaseRequirement::OrdinaryOrPixelLocal)
        {
            TTask desp;
            auto fn = [state, slot, group = bindgroup, reservedSlot](TEncoder)
            {
                if (reservedSlot != static_cast<int>(slot))
                {
                    state->bindGroups[slot] = group;
                }
            };
            if constexpr (eastl::is_same_v<TTask, RenderPassTaskDescriptor>)
            {
                desp.phaseRequirement = phase;
                desp.drawFn = eastl::move(fn);
            }
            else
            {
                desp.dispatchFn = eastl::move(fn);
            }
            return desp;
        }
    } // namespace

    void IRenderClass::setBlendState(uint32_t index, const GVM::RHI::BlendState &state)
    {
        GVM_REQUIRE(index < pipelineDescriptor.fragment.targets.size(),
            "IRenderClass::setBlendState target index out of range.");
        pipelineDescriptor.fragment.targets[index].blend = state;
        pipelineDescriptor.fragment.targets[index].blendEnabled = true;
    }

    void IRenderClass::setPrimitiveTopology(RHI::PrimitiveTopology topology)
    {
        pipelineDescriptor.primitive.topology = topology;
    }

    void IRenderClass::setCullMode(RHI::CullMode cullMode)
    {
        pipelineDescriptor.primitive.cullMode = cullMode;
    }

    void IRenderClass::setDepthWriteEnabled(bool enabled)
    {
        pipelineDescriptor.depthStencil.depthWriteEnabled = enabled ? RHI::True : RHI::False;
    }

    void IRenderClass::setDepthCompareFunction(RHI::CompareFunction function)
    {
        pipelineDescriptor.depthStencil.depthCompare = function;
    }

    void IRenderClass::setRenderSetVertexBufferBindingEnabled(bool enabled)
    {
        mRenderSetVertexBufferBindingEnabled = enabled;
    }

    RenderPassTaskDescriptor IRenderClass::setBindGroup(uint32_t slot, const GVM::RHI::BindGroup &bindgroup)
    {
        return makeSetBindGroupTask<RenderPassTaskDescriptor, GVM::RHI::RenderPassEncoder>(
            mSlotState, slot, bindgroup, mRenderSetBindGroupIndex);
    }

    RenderPassTaskDescriptor IRenderClass::run(uint32_t vertexCount, uint32_t instanceCount, uint32_t firstVertex, uint32_t firstInstance)
    {
        RenderSlotBinding binding{{pipeline, mSlotState, mRenderSet, mRenderSetBindGroupIndex}, mRenderSetVertexBufferBindingEnabled, false};
        return makeDrawTask([binding = eastl::move(binding), vertexCount, instanceCount, firstVertex, firstInstance](GVM::RHI::RenderPassEncoder pass)
        {
            binding.bind(pass);
            pass->draw(vertexCount, instanceCount, firstVertex, firstInstance);
        });
    }

    RenderPassTaskDescriptor IRenderClass::run(uint32_t indexCount, uint32_t instanceCount, uint32_t firstIndex, int baseVertex, uint32_t firstInstance)
    {
        RenderSlotBinding binding{{pipeline, mSlotState, mRenderSet, mRenderSetBindGroupIndex}, mRenderSetVertexBufferBindingEnabled, true};
        return makeDrawTask([binding = eastl::move(binding), indexCount, instanceCount, firstIndex, baseVertex, firstInstance](GVM::RHI::RenderPassEncoder pass)
        {
            binding.bind(pass);
            pass->drawIndexed(indexCount, instanceCount, firstIndex, baseVertex, firstInstance);
        });
    }

    RenderPassTaskDescriptor IRenderClass::run(GVM::RHI::BufferRange indirectBuffer, uint32_t indirectCommandCount, uint32_t stride)
    {
        RenderSlotBinding binding{{pipeline, mSlotState, mRenderSet, mRenderSetBindGroupIndex}, mRenderSetVertexBufferBindingEnabled, true};
        return makeDrawTask([binding = eastl::move(binding), indirectBuffer, indirectCommandCount, stride](GVM::RHI::RenderPassEncoder pass)
        {
            binding.bind(pass);
            pass->drawIndexedIndirect(indirectBuffer, indirectCommandCount, stride);
        });
    }

    RenderPassTaskDescriptor IRenderClass::drawIndirectCount(
        RHI::BufferRange commands, RHI::BufferRange count, uint32_t maxDrawCount, uint32_t stride)
    {
        RenderSlotBinding binding{{pipeline, mSlotState, mRenderSet, mRenderSetBindGroupIndex}, mRenderSetVertexBufferBindingEnabled, false};
        return makeDrawTask([binding = eastl::move(binding), commands, count, maxDrawCount, stride](RHI::RenderPassEncoder pass)
        {
            binding.bind(pass);
            pass->drawIndirectCount(commands, count, maxDrawCount, stride);
        });
    }

    RenderPassTaskDescriptor IRenderClass::drawIndexedIndirectCount(
        RHI::BufferRange indices, RHI::IndexFormat format,
        RHI::BufferRange commands, RHI::BufferRange count, uint32_t maxDrawCount, uint32_t stride)
    {
        RenderSlotBinding binding{{pipeline, mSlotState, mRenderSet, mRenderSetBindGroupIndex}, mRenderSetVertexBufferBindingEnabled, false};
        return makeDrawTask([binding = eastl::move(binding), indices, format, commands, count, maxDrawCount, stride](RHI::RenderPassEncoder pass)
        {
            binding.bind(pass);
            pass->setIndexBuffer(indices, format);
            pass->drawIndexedIndirectCount(commands, count, maxDrawCount, stride);
        });
    }

    RenderPassTaskDescriptor IRenderClass::drawIndirect(GVM::RHI::BufferRange indirectBuffer, uint32_t indirectCommandCount, uint32_t stride)
    {
        RenderSlotBinding binding{{pipeline, mSlotState, mRenderSet, mRenderSetBindGroupIndex}, mRenderSetVertexBufferBindingEnabled, false};
        return makeDrawTask([binding = eastl::move(binding), indirectBuffer, indirectCommandCount, stride](GVM::RHI::RenderPassEncoder pass)
        {
            binding.bind(pass);
            pass->drawIndirect(indirectBuffer, indirectCommandCount, stride);
        });
    }

    RenderPassTaskDescriptor IPixelLocalRenderClass::setBindGroup(uint32_t slot, const GVM::RHI::BindGroup &bindgroup)
    {
        return makeSetBindGroupTask<RenderPassTaskDescriptor, GVM::RHI::RenderPassEncoder>(
            mSlotState, slot, bindgroup, mRenderSetBindGroupIndex, RenderPassPhaseRequirement::PixelLocalOnly);
    }

    RenderPassTaskDescriptor IPixelLocalRenderClass::run()
    {
        SlotBinding<GVM::RHI::RenderPipeline> binding{pipeline, mSlotState, mRenderSet, mRenderSetBindGroupIndex};
        return makeDrawTask([binding = eastl::move(binding)](GVM::RHI::RenderPassEncoder pass)
        {
            binding.bind(pass);
            pass->drawPixels();
        }, RenderPassPhaseRequirement::PixelLocalOnly);
    }

    RenderPassTaskDescriptor IRenderClass::setVertexBuffer(GVM::RHI::BufferRange buffer, uint32_t slot)
    {
        return makeDrawTask([state = mSlotState, buffer, slot](GVM::RHI::RenderPassEncoder pass)
        {
            state->vertexBufferSet = true;
            pass->setVertexBuffer(buffer, slot);
        });
    }

    RenderPassTaskDescriptor IRenderClass::setIndexBuffer(GVM::RHI::BufferRange buffer, GVM::RHI::IndexFormat format)
    {
        return makeDrawTask([state = mSlotState, buffer, format](GVM::RHI::RenderPassEncoder pass)
        {
            state->indexBufferSet = true;
            pass->setIndexBuffer(buffer, format);
        });
    }

    ComputePassTaskDescriptor IComputeClass::setBindGroup(uint32_t slot, const GVM::RHI::BindGroup &bindgroup)
    {
        return makeSetBindGroupTask<ComputePassTaskDescriptor, GVM::RHI::ComputePassEncoder>(
            mSlotState, slot, bindgroup, mRenderSetBindGroupIndex);
    }

    ComputePassTaskDescriptor IComputeClass::run(uint32_t x, uint32_t y, uint32_t z)
    {
        ComputePassTaskDescriptor desp;
        desp.dispatchFn = [binding = SlotBinding<GVM::RHI::ComputePipeline>{pipeline, mSlotState, mRenderSet, mRenderSetBindGroupIndex},
            groupX = workGroupX, groupY = workGroupY, groupZ = workGroupZ, x, y, z](GVM::RHI::ComputePassEncoder pass)
        {
            binding.bind(pass);
            pass->dispatchWorkgroups(xGE::Math::IntRoundUp(x, groupX), xGE::Math::IntRoundUp(y, groupY), xGE::Math::IntRoundUp(z, groupZ));
        };
        return desp;
    }

    ComputePassTaskDescriptor IComputeClass::run(GVM::RHI::BufferRange indirectBuffer)
    {
        return dispatchWorkgroupsIndirect(indirectBuffer);
    }

    ComputePassTaskDescriptor IComputeClass::dispatchWorkgroupsIndirect(GVM::RHI::BufferRange indirectBuffer)
    {
        ComputePassTaskDescriptor desp;
        desp.dispatchFn = [binding = SlotBinding<GVM::RHI::ComputePipeline>{pipeline, mSlotState, mRenderSet, mRenderSetBindGroupIndex},
            indirectBuffer](GVM::RHI::ComputePassEncoder pass)
        {
            binding.bind(pass);
            pass->dispatchWorkgroupsIndirect(indirectBuffer);
        };
        return desp;
    }

} // namespace GVM::Core
