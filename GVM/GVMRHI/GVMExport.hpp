#pragma once

/** Symbol visibility and DLL import/export annotations for GVM shared libraries. */
#if defined(_WIN32) || defined(__CYGWIN__)
    #define GVM_SYMBOL_EXPORT __declspec(dllexport)
    #define GVM_SYMBOL_IMPORT __declspec(dllimport)
#elif defined(__GNUC__) || defined(__clang__)
    #define GVM_SYMBOL_EXPORT __attribute__((visibility("default")))
    #define GVM_SYMBOL_IMPORT __attribute__((visibility("default")))
#else
    #define GVM_SYMBOL_EXPORT
    #define GVM_SYMBOL_IMPORT
#endif

#if defined(GVM_RHI_EXPORTS)
    #define GVM_RHI_API GVM_SYMBOL_EXPORT
#else
    #define GVM_RHI_API GVM_SYMBOL_IMPORT
#endif

#if defined(GVM_CORE_EXPORTS)
    #define GVM_CORE_API GVM_SYMBOL_EXPORT
#else
    #define GVM_CORE_API GVM_SYMBOL_IMPORT
#endif

#if defined(GVM_EASTL_EXPORTS)
    #define GVM_EASTL_API GVM_SYMBOL_EXPORT
#else
    #define GVM_EASTL_API GVM_SYMBOL_IMPORT
#endif

#if defined(GVM_ENABLE_TEST_EXPORTS)
    #define GVM_RHI_TEST_API GVM_RHI_API
    #define GVM_CORE_TEST_API GVM_CORE_API
#else
    #define GVM_RHI_TEST_API
    #define GVM_CORE_TEST_API
#endif
