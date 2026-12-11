#pragma once

namespace GVM::Core
{
    /// Specialize this trait for native C++ structs containing RHI resource handles
    /// (Buffer, BufferRange, Texture, TextureView, Sampler) or non-exportable graph carriers
    /// so TaskGraph and TaskRuntime compile-time ownership checks classify them accurately.
    template <class T>
    struct GraphResourceTraits
    {
        static constexpr bool containsResources = false;
        static constexpr bool allowsRootExport = true;
    };

    template <>
    struct GraphResourceTraits<void>
    {
        static constexpr bool containsResources = false;
        static constexpr bool allowsRootExport = true;
    };
}
