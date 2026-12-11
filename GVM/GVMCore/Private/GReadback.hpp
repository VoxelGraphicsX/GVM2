#pragma once

#include <GVMRHI/GVMAssert.hpp>
#include <GVMRHI/GVMRHI.hpp>
#include <EASTL/span.h>
#include <cstdint>
#include <type_traits>

namespace GVM::Core
{
    /// Typed view over one queued GPU readback; header-only template because the element type is erased at compile time.
    /// Wraps GVM::RHI::Readback and exposes the bytes as T or eastl::span<const T>.
    template <class T>
    class GpuReadback final
    {
    public:
        /// Constructs an empty readback view.
        GpuReadback() = default;
        /// Wraps an existing RHI readback handle.
        explicit GpuReadback(GVM::RHI::Readback readback)
            : mReadback(eastl::move(readback))
        {
        }

        /// Reports whether the readback data is available; callable from any thread.
        bool isReady() const
        {
            return mReadback != nullptr && mReadback->isReady();
        }

        /// Blocks until the executing submission completes; aborts if empty or if the queue has not submitted the read yet.
        void wait()
        {
            GVM_REQUIRE(mReadback != nullptr, "GpuReadback::wait called on an empty readback.");
            mReadback->wait();
        }

        /// Returns the readback bytes reinterpreted as a single T; aborts if empty, not ready, misaligned, or smaller than sizeof(T).
        const T &get() const
        {
            static_assert(std::is_trivially_copyable_v<T>, "GpuReadback<T> requires a trivially copyable T.");
            GVM_REQUIRE(mReadback != nullptr, "GpuReadback::get called on an empty readback.");
            const auto bytes = mReadback->getData();
            GVM_REQUIRE(bytes.size() >= sizeof(T), "GpuReadback::get requires at least sizeof(T) bytes.");
            GVM_REQUIRE((reinterpret_cast<std::uintptr_t>(bytes.data()) % alignof(T)) == 0u,
                        "GpuReadback::get backing storage does not satisfy alignof(T).");
            return *reinterpret_cast<const T *>(bytes.data());
        }

        /// Returns the readback bytes reinterpreted as a span of T; aborts if empty, not ready, or misaligned.
        eastl::span<const T> elements() const
        {
            static_assert(std::is_trivially_copyable_v<T>, "GpuReadback<T> requires a trivially copyable T.");
            GVM_REQUIRE(mReadback != nullptr, "GpuReadback::elements called on an empty readback.");
            const auto bytes = mReadback->getData();
            GVM_REQUIRE(bytes.empty() || (reinterpret_cast<std::uintptr_t>(bytes.data()) % alignof(T)) == 0u,
                        "GpuReadback::elements backing storage does not satisfy alignof(T).");
            return eastl::span<const T>(reinterpret_cast<const T *>(bytes.data()), bytes.size() / sizeof(T));
        }

        /// Reports whether the view wraps a live RHI readback handle.
        bool isValid() const
        {
            return mReadback != nullptr;
        }

    private:
        GVM::RHI::Readback mReadback = nullptr;
    };

} // namespace GVM::Core
