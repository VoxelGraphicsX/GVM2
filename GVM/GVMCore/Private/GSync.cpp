#include "GSync.hpp"
#include <GVMRHI/GVMAssert.hpp>

namespace GVM::Core
{
    PixelLocalNextPassDescriptor nextPixelLocalPass()
    {
        return {};
    }

    bool PixelLocalPassTaskDescriptor::empty() const
    {
        for (const auto &pass : pixelLocalPasses)
        {
            if (!pass.empty())
            {
                return false;
            }
        }
        return true;
    }

    namespace Private
    {
        uint16_t estimateTransferPassWeight(uint64_t bytes) noexcept
        {
            if (bytes < kSmallTransferBytesThreshold)
            {
                return kSmallTransferPassWeight;
            }
            if (bytes <= kLargeTransferBytesThreshold)
            {
                return kDefaultPassWeight;
            }
            return kLargeTransferPassWeight;
        }

        void ensurePixelLocalPass(PixelLocalPassTaskDescriptor &descriptor)
        {
            if (descriptor.pixelLocalPasses.empty())
            {
                descriptor.pixelLocalPasses.emplace_back();
            }
        }

        void trimTrailingEmptyPixelLocalPass(PixelLocalPassTaskDescriptor &descriptor)
        {
            if (!descriptor.pixelLocalPasses.empty() && descriptor.pixelLocalPasses.back().empty())
            {
                descriptor.pixelLocalPasses.pop_back();
            }
        }

        void appendPixelLocalPassArg(PixelLocalPassTaskDescriptor &descriptor, PixelLocalNextPassDescriptor)
        {
            if (!descriptor.pixelLocalPasses.empty() && !descriptor.pixelLocalPasses.back().empty())
            {
                descriptor.pixelLocalPasses.emplace_back();
            }
        }

        void appendPixelLocalPassArg(PixelLocalPassTaskDescriptor &descriptor, RenderPassTaskDescriptor task)
        {
            ensurePixelLocalPass(descriptor);
            descriptor.pixelLocalPasses.back().emplace_back(std::move(task));
        }

        uint32_t getNonEmptyPixelLocalPassCount(const PixelLocalPassTaskDescriptor &tasks)
        {
            uint32_t nonEmptyPassCount = 0u;
            for (const auto &pass : tasks.pixelLocalPasses)
            {
                if (!pass.empty())
                {
                    ++nonEmptyPassCount;
                }
            }
            return nonEmptyPassCount;
        }

        void validateOrdinaryRenderPassTask(const RenderPassTaskDescriptor &task, const char *context)
        {
            if (task.phaseRequirement == RenderPassPhaseRequirement::PixelLocalOnly)
            {
                GVM_FATAL((eastl::string(context) + " cannot execute a pixel-local-only RenderPassTaskDescriptor outside pixelLocalPass(...).").c_str());
            }
        }

        void beginOrdinaryRenderPassPhase(GVM::RHI::RenderPassEncoder renderpassEncoder, RenderPassPhaseState &state)
        {
            if (state.hasEncodedPhase && state.currentPhaseIsOrdinary)
            {
                return;
            }
            if (state.hasEncodedPhase)
            {
                renderpassEncoder->nextPixelLocalPass();
            }
            state.hasEncodedPhase = true;
            state.currentPhaseIsOrdinary = true;
            ++state.phaseCount;
        }

        void beginPixelLocalRenderPassPhase(GVM::RHI::RenderPassEncoder renderpassEncoder, RenderPassPhaseState &state)
        {
            if (state.hasEncodedPhase)
            {
                renderpassEncoder->nextPixelLocalPass();
            }
            state.hasEncodedPhase = true;
            state.currentPhaseIsOrdinary = false;
            ++state.phaseCount;
        }

        void encodeRenderPassPhase(GVM::RHI::RenderPassEncoder renderpassEncoder, RenderPassPhaseState &state, const RenderPassTaskDescriptor &task)
        {
            beginOrdinaryRenderPassPhase(renderpassEncoder, state);
            task.drawFn(renderpassEncoder);
        }

        void encodeRenderPassPhase(GVM::RHI::RenderPassEncoder renderpassEncoder, RenderPassPhaseState &state, const PixelLocalPassTaskDescriptor &tasks)
        {
            for (const auto &pass : tasks.pixelLocalPasses)
            {
                if (pass.empty())
                {
                    continue;
                }
                beginPixelLocalRenderPassPhase(renderpassEncoder, state);
                for (const auto &task : pass)
                {
                    task.drawFn(renderpassEncoder);
                }
            }
        }

        void countRenderPassPhase(RenderPassPhaseCounter &counter, const RenderPassTaskDescriptor &task, const char *context)
        {
            validateOrdinaryRenderPassTask(task, context);
            if (!counter.currentPhaseIsOrdinary)
            {
                ++counter.phaseCount;
                counter.currentPhaseIsOrdinary = true;
            }
        }

        void countRenderPassPhase(RenderPassPhaseCounter &counter, const PixelLocalPassTaskDescriptor &tasks, const char *)
        {
            const uint32_t nonEmptyPassCount = getNonEmptyPixelLocalPassCount(tasks);
            if (nonEmptyPassCount == 0u)
            {
                return;
            }
            counter.phaseCount += nonEmptyPassCount;
            counter.currentPhaseIsOrdinary = false;
            counter.hasPixelLocalPhase = true;
        }
    } // namespace Private
} // namespace GVM::Core
