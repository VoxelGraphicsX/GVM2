#pragma once

#include "GraphResourceTraits.hpp"
#include "../Private/GSync.hpp"
#include <EASTL/shared_ptr.h>
#include <EASTL/type_traits.h>
#include <EASTL/utility.h>
#include <EASTL/vector.h>
#include <GVMRHI/GVMRHI.hpp>
#include <cstddef>
#include <cstdint>

namespace GVM::Core
{
    namespace Private
    {
        struct PassResourceUsage;
        struct RenderSetViewData;
    } // namespace Private

    namespace Detail
    {
        /** Checks whether a generated RenderSet type statically enables a vertex buffer component, defaulting to true for untyped RenderSet. */
        template <class T>
        constexpr bool allowsVertexBufferQuery() noexcept
        {
            if constexpr (requires { T::UGLHasVertexBuffer; })
            {
                return T::UGLHasVertexBuffer;
            }
            else
            {
                return true;
            }
        }

        /** Checks whether a generated RenderSet type statically enables an index buffer component, defaulting to true for untyped RenderSet. */
        template <class T>
        constexpr bool allowsIndexBufferQuery() noexcept
        {
            if constexpr (requires { T::UGLHasIndexBuffer; })
            {
                return T::UGLHasIndexBuffer;
            }
            else
            {
                return true;
            }
        }
    } // namespace Detail

    /**
     * Type-erased, immutable, generation-frozen read-only view of a RenderSet's GPU resources.
     * Self-contained via an opaque shared Pimpl; never borrows a mutable RenderSet* or exposes Private/ headers.
     */
    class GVM_CORE_API RenderSetViewBase
    {
    public:
        /** Creates an empty unbound RenderSetView. */
        RenderSetViewBase() noexcept = default;

        /** Binds this view to an immutable generation-frozen RenderSetViewData payload. */
        explicit RenderSetViewBase(eastl::shared_ptr<const Private::RenderSetViewData> data);

        /** Reports whether this view references a live, non-destroyed RenderSet generation with valid bounds metadata. */
        [[nodiscard]] bool isValid() const noexcept;

        /** Returns the RHI device owning the GPU resources exposed by this view. */
        [[nodiscard]] RHI::Device device() const noexcept;

        /** Returns the monotonic RenderSet view generation counter captured by this view. */
        [[nodiscard]] uint64_t generation() const noexcept;

        /** Returns the published command-parameter count frozen in this view generation. */
        [[nodiscard]] uint64_t getCMDParamsCount() const noexcept;

        /** Returns the entity high-water count frozen in this view generation. */
        [[nodiscard]] int getMaxEntityCount() const noexcept;

        /** Returns the internal access-bounds storage buffer range for generated Args shader encoding. */
        [[nodiscard]] RHI::BufferRange accessBoundsBufferRange() const noexcept;

        /** Returns the internal entity-info storage buffer range for generated Args shader encoding. */
        [[nodiscard]] RHI::BufferRange entityInfoBufferRange() const noexcept;

        /** Returns the internal command-parameter storage buffer range for generated Args shader encoding. */
        [[nodiscard]] RHI::BufferRange commandParamsBufferRange() const noexcept;

        /** Returns the component-index storage buffer range for componentIndex in generated Args shader encoding. */
        [[nodiscard]] RHI::BufferRange componentIndexBufferRange(size_t componentIndex) const noexcept;

        /** Returns the component data storage buffer range for componentIndex in generated Args shader encoding. */
        [[nodiscard]] RHI::BufferRange componentDataBufferRange(size_t componentIndex) const noexcept;

        /** Returns the bindless texture-handle storage buffer range for componentIndex in generated Args shader encoding. */
        [[nodiscard]] RHI::BufferRange componentBindlessHandleBufferRange(size_t componentIndex) const noexcept;

        /** Appends deduplicated read-only pass resource accesses for TaskGraph hazard scheduling. */
        void appendPassReadAccesses(Private::PassResourceUsage &usage) const;

        /** Returns the retained opaque view-data handle for internal Core consumers. */
        [[nodiscard]] const eastl::shared_ptr<const Private::RenderSetViewData> &viewData() const noexcept;

    protected:
        [[nodiscard]] RHI::BufferRange rawVertexBuffer() const noexcept;
        [[nodiscard]] RHI::BufferRange rawIndexBuffer() const noexcept;
        [[nodiscard]] RHI::IndexFormat rawIndexFormat() const noexcept;

    private:
        eastl::shared_ptr<const Private::RenderSetViewData> mData;
    };

    /**
     * Typed immutable read-only view of a RenderSet for Args shaders and RenderNode consumers.
     */
    template <class T>
    class RenderSetView final : public RenderSetViewBase
    {
    public:
        using RenderSetViewBase::RenderSetViewBase;

        /** Returns the full-range vertex buffer bound to [[RenderSetVertexBuffer]], rejected at compile time if T declares none. */
        [[nodiscard]] RHI::BufferRange vertexBuffer() const noexcept
            requires(Detail::allowsVertexBufferQuery<T>())
        {
            return rawVertexBuffer();
        }

        /** Returns the full-range index buffer bound to [[RenderSetIndexBuffer]], rejected at compile time if T declares none. */
        [[nodiscard]] RHI::BufferRange indexBuffer() const noexcept
            requires(Detail::allowsIndexBufferQuery<T>())
        {
            return rawIndexBuffer();
        }

        /** Returns the index element format of [[RenderSetIndexBuffer]], rejected at compile time if T declares none. */
        [[nodiscard]] RHI::IndexFormat indexFormat() const noexcept
            requires(Detail::allowsIndexBufferQuery<T>())
        {
            return rawIndexFormat();
        }
    };

    /**
     * Unified GPU update package produced by RenderSet::prepareUpdate().
     * Buffer updates run through standard computeTasks (node.computePass); optional texture mip uploads
     * run through blitTasks (node.blitPass); downstream passes consume view.
     */
    template <class T>
    struct RenderSetUpdate final
    {
        RenderSetView<T> view;
        eastl::vector<ComputePassTaskDescriptor> computeTasks;
        eastl::vector<BlitPassTaskDescriptor> blitTasks;
    };

    /** Marks RenderSetView<T> as a non-exportable GPU-resource carrier so CPU leaf tasks cannot consume or return it. */
    template <class T>
    struct GraphResourceTraits<RenderSetView<T>>
    {
        static constexpr bool containsResources = true;
        static constexpr bool allowsRootExport = false;
    };

    /** Marks RenderSetUpdate<T> as a non-exportable GPU-resource carrier so CPU leaf tasks cannot consume or return it. */
    template <class T>
    struct GraphResourceTraits<RenderSetUpdate<T>>
    {
        static constexpr bool containsResources = true;
        static constexpr bool allowsRootExport = false;
    };
} // namespace GVM::Core
