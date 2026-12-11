
include(GNUInstallDirs)

# Single shared allocator and EASTL compatibility boundary shared across GVMRHI, GVMCore, and consumers.
add_library(EASTL_Helper SHARED
    EastlCompat.cpp
)
add_library(GVM::EASTLHelper ALIAS EASTL_Helper)
add_library(GVM::EASTL ALIAS EASTL_Helper)
set_target_properties(EASTL_Helper PROPERTIES
    EXPORT_NAME EASTLHelper
    CXX_VISIBILITY_PRESET default
)
if(NOT ANDROID AND NOT OHOS AND NOT IOS)
    set_target_properties(EASTL_Helper PROPERTIES
        VERSION ${PROJECT_VERSION}
        SOVERSION ${PROJECT_VERSION_MAJOR}
    )
endif()
target_compile_definitions(EASTL_Helper PRIVATE GVM_EASTL_EXPORTS=1)
if(APPLE)
    set_target_properties(EASTL_Helper PROPERTIES INSTALL_RPATH "@loader_path")
elseif(WIN32)
    # EastlCompat.cpp defines upstream EASTL/allocator.h symbols which do not carry GVM_EASTL_API.
    set_target_properties(EASTL_Helper PROPERTIES
        WINDOWS_EXPORT_ALL_SYMBOLS ON
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
    )
elseif(UNIX AND NOT ANDROID AND NOT OHOS)
    set_target_properties(EASTL_Helper PROPERTIES INSTALL_RPATH "$ORIGIN")
endif()

# The provider publishes the same pinned EASTL headers and configuration everywhere.
target_link_libraries(EASTL_Helper PUBLIC GVMDeps::EASTL)
target_include_directories(EASTL_Helper
    PUBLIC
        "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>"
        "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/third_party/EASTL_Helper>"
)
