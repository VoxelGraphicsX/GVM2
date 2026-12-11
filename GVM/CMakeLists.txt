cmake_minimum_required(VERSION 3.22.0)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(GVM VERSION 1.0.0)
endif()

set(CMAKE_CXX_STANDARD 20)
include(GNUInstallDirs)
if(COMMAND gvm_apply_directory_sanitizers)
    gvm_apply_directory_sanitizers()
endif()

add_library(GVMUGLHeaders INTERFACE)
add_library(GVM::UGLHeaders ALIAS GVMUGLHeaders)
target_compile_features(GVMUGLHeaders INTERFACE cxx_std_20)
target_compile_options(GVMUGLHeaders
    INTERFACE
        "$<$<AND:$<CXX_COMPILER_ID:MSVC>,$<COMPILE_LANGUAGE:CXX>>:/utf-8>"
        "$<$<AND:$<CXX_COMPILER_ID:MSVC>,$<COMPILE_LANGUAGE:CXX>>:/Zc:preprocessor>"
)
target_include_directories(GVMUGLHeaders
    INTERFACE
        "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/UGLHeaders>"
        "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/UGLHeaders>"
)
target_link_libraries(GVMUGLHeaders INTERFACE GVMDeps::glm EASTL_Helper)
set_target_properties(GVMUGLHeaders PROPERTIES EXPORT_NAME UGLHeaders)

add_subdirectory(GVMRHI)
add_subdirectory(GVMCore)

add_library(GVM INTERFACE)
add_library(GVM::GVM ALIAS GVM)
set_target_properties(GVM PROPERTIES EXPORT_NAME GVM)
target_link_libraries(GVM INTERFACE GVMRHI GVMCore GVMUGLHeaders EASTL_Helper)
