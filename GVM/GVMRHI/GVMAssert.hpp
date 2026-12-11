#pragma once

#include <cstdio>
#include <cstdlib>

namespace GVM
{
    /** Logs a fatal contract or runtime violation to stderr and aborts immediately without unwinding. */
    [[noreturn]] inline void failFast(const char *file, int line, const char *function, const char *message) noexcept
    {
        std::fprintf(stderr, "[GVM FATAL] %s:%d (%s): %s\n", file, line, function, message != nullptr ? message : "contract violation");
        std::fflush(stderr);
        std::abort();
    }
} // namespace GVM

/** Always-on Fail-Fast termination for unrecoverable runtime or contract violations. */
#define GVM_FATAL(message) ::GVM::failFast(__FILE__, __LINE__, __func__, (message))

/** Always-on Fail-Fast precondition check for public/boundary contracts (zero C++ exception overhead). */
#define GVM_REQUIRE(condition, message)                     \
    do                                                      \
    {                                                       \
        if (!(condition)) [[unlikely]]                      \
        {                                                   \
            GVM_FATAL(message);                             \
        }                                                   \
    } while (false)

/** Debug/assert-build Fail-Fast invariant check (compiles to zero instructions in Release hot paths). */
#if !defined(NDEBUG) || defined(GVM_ENABLE_ASSERTS)
#define GVM_ASSERT(condition, message) GVM_REQUIRE(condition, message)
#else
#define GVM_ASSERT(condition, message) ((void)0)
#endif
