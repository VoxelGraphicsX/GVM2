#pragma once
#include "PassResourceAccess.hpp"
#include <EASTL/functional.h>
#include <EASTL/map.h>
#include <EASTL/vector.h>
#include <GVMRHI/GVMRHI.hpp>
#include <cstddef>
#include <iterator>
#include <type_traits>
#include <utility>
namespace GVM::Core
{
    namespace Private
    {
        /**
         * PassSchedule relative cost scale in logical work units ([kMinPassWeight, kMaxPassWeight]).
         * - kDefaultPassWeight (8): baseline unit representing one ordinary pass and one cross-queue synchronization handoff.
         * - kMinPassWeight (1) / kMaxPassWeight (64): clamped bounds matching PassWeightProfiler::durationToWeight().
         * - Small/large transfer weights (2 / 16) and byte thresholds (64 KiB / 1 MiB) are heuristic static fallbacks
         *   used only before PassWeightProfiler collects real GPU timing samples.
         */
        inline constexpr uint16_t kMinPassWeight = 1u;
        inline constexpr uint16_t kSmallTransferPassWeight = 2u;
        inline constexpr uint16_t kDefaultPassWeight = 8u;
        inline constexpr uint16_t kLargeTransferPassWeight = 16u;
        inline constexpr uint16_t kMaxPassWeight = 64u;
        inline constexpr uint32_t kQueueHandoffCost = kDefaultPassWeight;
        inline constexpr uint64_t kSmallTransferBytesThreshold = 64ull * 1024ull;
        inline constexpr uint64_t kLargeTransferBytesThreshold = 1024ull * 1024ull;

        /** Estimates a heuristic PassSchedule weight for a GPU copy/transfer pass from its byte footprint. */
        GVM_CORE_API uint16_t estimateTransferPassWeight(uint64_t bytes) noexcept;
    } // namespace Private

    struct ComputePassTaskDescriptor
    {
        eastl::function<void(GVM::RHI::ComputePassEncoder)> dispatchFn;
        Private::PassResourceUsage resources;
        uint16_t weight = Private::kDefaultPassWeight;
    };

    enum class RenderPassPhaseRequirement
    {
        OrdinaryOrPixelLocal,
        PixelLocalOnly,
    };

    struct RenderPassTaskDescriptor
    {
        eastl::function<void(GVM::RHI::RenderPassEncoder)> drawFn;
        RenderPassPhaseRequirement phaseRequirement = RenderPassPhaseRequirement::OrdinaryOrPixelLocal;
        Private::PassResourceUsage resources;
    };

    /// Marks a boundary between two ordered pixel-local passes inside one render pass.
    struct PixelLocalNextPassDescriptor
    {
    };

    /// Creates a pixel-local pass boundary token for pixelLocalPass argument lists.
    GVM_CORE_API PixelLocalNextPassDescriptor nextPixelLocalPass();

    /// Stores the ordered pixel-local task groups that queue->renderPass expands into render-pass phases.
    struct GVM_CORE_API PixelLocalPassTaskDescriptor
    {
        eastl::vector<eastl::vector<RenderPassTaskDescriptor>> pixelLocalPasses;

        /// Returns true when the descriptor contains no executable pixel-local tasks.
        bool empty() const;
    };

    namespace Private
    {
        template <class R>
        using TaskArrayDataValue = std::remove_cv_t<std::remove_reference_t<decltype(*std::data(std::declval<const R &>()))>>;

        template <typename R, typename T>
        concept TaskArrayRange = requires(const R &r) {
            { std::data(r) };
            { std::size(r) };
        } && std::is_convertible_v<decltype(std::size(std::declval<const R &>())), std::size_t> &&
            std::is_convertible_v<TaskArrayDataValue<R>, T>;

        template <typename T>
        concept RenderPassTask = std::is_same_v<std::remove_cvref_t<T>, RenderPassTaskDescriptor>;

        template <typename T>
        concept PixelLocalPassBoundary = std::is_same_v<std::remove_cvref_t<T>, PixelLocalNextPassDescriptor>;

        template <typename T>
        concept PixelLocalPassTaskGroup = std::is_same_v<std::remove_cvref_t<T>, PixelLocalPassTaskDescriptor>;

        template <typename T>
        concept PixelLocalPassArg = RenderPassTask<T> || TaskArrayRange<T, RenderPassTaskDescriptor> || PixelLocalPassBoundary<T>;

        template <typename T>
        concept RenderPassPhase = RenderPassTask<T> || PixelLocalPassTaskGroup<T>;

        /// Ensures that a descriptor has a current pixel-local pass before a task is appended.
        GVM_CORE_API void ensurePixelLocalPass(PixelLocalPassTaskDescriptor &descriptor);

        /// Removes one trailing empty pixel-local pass produced by a terminal boundary token.
        GVM_CORE_API void trimTrailingEmptyPixelLocalPass(PixelLocalPassTaskDescriptor &descriptor);

        /// Appends a pixel-local pass boundary while avoiding duplicate empty passes.
        GVM_CORE_API void appendPixelLocalPassArg(PixelLocalPassTaskDescriptor &descriptor, PixelLocalNextPassDescriptor);

        /// Appends one pixel-local task to the current pass.
        GVM_CORE_API void appendPixelLocalPassArg(PixelLocalPassTaskDescriptor &descriptor, RenderPassTaskDescriptor task);

        /// Appends a contiguous range of pixel-local tasks to the current pass.
        template <typename TTasks>
            requires TaskArrayRange<TTasks, RenderPassTaskDescriptor>
        void appendPixelLocalPassArg(PixelLocalPassTaskDescriptor &descriptor, TTasks &&tasks)
        {
            ensurePixelLocalPass(descriptor);
            descriptor.pixelLocalPasses.back().insert(
                descriptor.pixelLocalPasses.back().end(),
                std::data(tasks),
                std::data(tasks) + std::size(tasks));
        }

        /// Tracks the top-level render pass phase while expanding ordinary render tasks and pixel-local task groups.
        struct RenderPassPhaseState
        {
            bool hasEncodedPhase = false;
            bool currentPhaseIsOrdinary = false;
            uint32_t phaseCount = 0u;
        };

        /// Counts top-level render pass phases while folding adjacent ordinary render tasks into one phase.
        struct RenderPassPhaseCounter
        {
            uint32_t phaseCount = 0u;
            bool currentPhaseIsOrdinary = false;
            bool hasPixelLocalPhase = false;
        };

        /// Returns the number of non-empty pixel-local subpasses inside a phase group.
        GVM_CORE_API uint32_t getNonEmptyPixelLocalPassCount(const PixelLocalPassTaskDescriptor &tasks);

        /// Rejects pixel-local-only draw tasks used outside pixelLocalPass(...).
        GVM_CORE_API void validateOrdinaryRenderPassTask(const RenderPassTaskDescriptor &task, const char *context);

        /// Validates every task in an ordinary render-pass task range.
        template <typename TTasks>
        void validateOrdinaryRenderPassTaskRange(const TTasks &tasks, const char *context)
        {
            for (const auto &task : tasks)
            {
                validateOrdinaryRenderPassTask(task, context);
            }
        }

        /// Opens or reuses an ordinary subpass phase on the active render pass encoder.
        GVM_CORE_API void beginOrdinaryRenderPassPhase(GVM::RHI::RenderPassEncoder renderpassEncoder, RenderPassPhaseState &state);

        /// Advances the render pass encoder to the next pixel-local subpass phase.
        GVM_CORE_API void beginPixelLocalRenderPassPhase(GVM::RHI::RenderPassEncoder renderpassEncoder, RenderPassPhaseState &state);

        /// Encodes an ordinary task after phase counting has checked its phase requirement.
        GVM_CORE_API void encodeRenderPassPhase(GVM::RHI::RenderPassEncoder renderpassEncoder, RenderPassPhaseState &state, const RenderPassTaskDescriptor &task);

        /// Encodes each non-empty pixel-local subpass inside a pixel-local task group.
        GVM_CORE_API void encodeRenderPassPhase(GVM::RHI::RenderPassEncoder renderpassEncoder, RenderPassPhaseState &state, const PixelLocalPassTaskDescriptor &tasks);

        /// Updates the phase counter for one ordinary render task.
        GVM_CORE_API void countRenderPassPhase(RenderPassPhaseCounter &counter, const RenderPassTaskDescriptor &task, const char *context);

        /// Updates the phase counter for one pixel-local task group.
        GVM_CORE_API void countRenderPassPhase(RenderPassPhaseCounter &counter, const PixelLocalPassTaskDescriptor &tasks, const char *);

        /// Resolves total subpass phase count and whether pixel-local storage is enabled.
        template <class... Args>
        RenderPassPhaseCounter resolveRenderPassPhaseCounter(const char *context, const Args &...args)
        {
            RenderPassPhaseCounter counter = {};
            (countRenderPassPhase(counter, args, context), ...);
            if (counter.phaseCount == 0u)
            {
                counter.phaseCount = 1u;
            }
            return counter;
        }
    } // namespace Private

    /// Packs render tasks and nextPixelLocalPass boundaries into a pixel-local render-pass phase group.
    template <class... TArgs>
        requires(sizeof...(TArgs) > 0 && (... && Private::PixelLocalPassArg<TArgs>))
    PixelLocalPassTaskDescriptor pixelLocalPass(TArgs &&...args)
    {
        PixelLocalPassTaskDescriptor descriptor;
        (Private::appendPixelLocalPassArg(descriptor, std::forward<TArgs>(args)), ...);
        Private::trimTrailingEmptyPixelLocalPass(descriptor);
        return descriptor;
    }

    struct BlitPassTaskDescriptor
    {
        eastl::function<void(GVM::RHI::BlitPassEncoder)> blitFn;
        Private::PassResourceUsage resources;
        uint16_t weight = Private::kDefaultPassWeight;
        bool requiresMainQueue = false;
        /// Routes this blit pass onto a compute-or-graphics capable queue (required for Vulkan sampled-only read transitions).
        bool requiresComputeCapableQueue = false;
    };

} // namespace GVM::Core
