cmake_minimum_required(VERSION 3.22.0)
if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
    if(NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET OR CMAKE_OSX_DEPLOYMENT_TARGET STREQUAL "")
        set(CMAKE_OSX_DEPLOYMENT_TARGET "18.0" CACHE STRING "Minimum iOS deployment target required by GVM Metal 3.2.")
    elseif(CMAKE_OSX_DEPLOYMENT_TARGET VERSION_LESS "18.0")
        message(FATAL_ERROR "GVM on iOS requires CMAKE_OSX_DEPLOYMENT_TARGET >= 18.0 (Metal 3.2 / MTLResidencySet), got '${CMAKE_OSX_DEPLOYMENT_TARGET}'.")
    endif()
elseif(CMAKE_SYSTEM_NAME STREQUAL "Darwin" AND DEFINED CMAKE_OSX_DEPLOYMENT_TARGET AND NOT CMAKE_OSX_DEPLOYMENT_TARGET STREQUAL "" AND CMAKE_OSX_DEPLOYMENT_TARGET VERSION_LESS "15.0")
    message(FATAL_ERROR "GVM on macOS requires CMAKE_OSX_DEPLOYMENT_TARGET >= 15.0 (Metal 3.2 / MTLResidencySet), got '${CMAKE_OSX_DEPLOYMENT_TARGET}'.")
endif()
project(GVM VERSION 1.0.0)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
include(GNUInstallDirs)

file(READ "${CMAKE_CURRENT_SOURCE_DIR}/GVM/GVMRHI/GVMVersion.hpp" _gvm_version_header)
if(NOT _gvm_version_header MATCHES "GVM_VERSION_STRING \"${PROJECT_VERSION}\"")
    message(FATAL_ERROR "GVM/GVMRHI/GVMVersion.hpp GVM_VERSION_STRING does not match CMake PROJECT_VERSION (${PROJECT_VERSION}).")
endif()
if(_gvm_version_header MATCHES "#define[ \t]+GVM_UGLC_ABI_VERSION[ \t]+([0-9]+)")
    set(GVM_UGLC_ABI_VERSION "${CMAKE_MATCH_1}")
else()
    message(FATAL_ERROR "GVM/GVMRHI/GVMVersion.hpp is missing numeric GVM_UGLC_ABI_VERSION.")
endif()
unset(_gvm_version_header)
find_package(Python3 COMPONENTS Interpreter QUIET)

if(MSVC)
    add_compile_options(/utf-8 /Zc:preprocessor /bigobj)
endif()

get_filename_component(GVM_REPOSITORY_ROOT "${CMAKE_CURRENT_SOURCE_DIR}" ABSOLUTE)

# 【关键修改】检测如果是苹果平台，开启 ObjC 支持
if(APPLE)
    enable_language(OBJC OBJCXX)
endif()

# =========================================================
# 1. 定义智能开关 (Smart Option)
# =========================================================
# 判断当前项目是否是“根项目”（即用户是直接打开的这个文件夹，而不是通过 add_subdirectory 引入的）
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    set(GVM_IS_TOP_LEVEL ON)
else()
    set(GVM_IS_TOP_LEVEL OFF)
endif()

if(IOS OR ANDROID OR OHOS)
    set(GVM_IS_MOBILE ON)
else()
    set(GVM_IS_MOBILE OFF)
endif()
if(GVM_IS_TOP_LEVEL AND NOT GVM_IS_MOBILE)
    set(GVM_IS_DESKTOP_TOP_LEVEL ON)
else()
    set(GVM_IS_DESKTOP_TOP_LEVEL OFF)
endif()
if(CMAKE_CROSSCOMPILING OR GVM_IS_MOBILE)
    set(GVM_BUILD_UGLC_DEFAULT OFF)
else()
    set(GVM_BUILD_UGLC_DEFAULT ON)
endif()
if(IOS)
    set(GVM_RHI_ENABLE_VULKAN_DEFAULT OFF)
else()
    set(GVM_RHI_ENABLE_VULKAN_DEFAULT ON)
endif()

# 定义选项：GVM_BUILD_SAMPLES
# 仅在桌面顶层项目默认开启；移动端交叉编译默认仅构建运行时库与 SDK
option(GVM_BUILD_SAMPLES "Build GVM samples and tests dependencies" ${GVM_IS_DESKTOP_TOP_LEVEL})
option(GVM_BUILD_TESTS "Build GVM automated tests" ${GVM_IS_DESKTOP_TOP_LEVEL})
option(GVM_BUILD_TESTS_UNIT "Build GVM white-box unit tests" ON)
option(GVM_BUILD_TESTS_RHI "Build GVM RHI integration tests" ON)
option(GVM_BUILD_TESTS_DSL "Build GVM DSL/codegen integration tests" ON)
option(GVM_BUILD_TESTS_RENDER "Build GVM windowed DSL render feature tests" ON)
option(GVM_BUILD_UGLC "Build the in-tree UGLC compiler used by GVM DSL codegen" ${GVM_BUILD_UGLC_DEFAULT})
if(GVM_BUILD_UGLC AND GVM_IS_MOBILE)
    message(FATAL_ERROR "GVM_BUILD_UGLC=ON is unsupported when cross-compiling for mobile targets (iOS/Android/OHOS). Build UGLC on the host and pass -DGVM_UGLC_EXECUTABLE=<host-UGLC> instead.")
endif()
if(GVM_IS_TOP_LEVEL AND MSVC AND NOT DEFINED CMAKE_MSVC_RUNTIME_LIBRARY)
    # Keep a single shared dynamic CRT (/MD) across top-level GVM DLLs, tests, and installed Debug/Release consumers while preserving Debug /Od /Zi /RTC1 flags.
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
endif()
option(GVM_INSTALL "Install the GVM runtime CMake package" ${GVM_IS_TOP_LEVEL})
option(GVM_BUILD_ADVANCED_SAMPLES "Build closed-source advanced GVM runtime samples." OFF)
if(GVM_BUILD_SAMPLES AND GVM_BUILD_ADVANCED_SAMPLES AND
   NOT EXISTS "${GVM_REPOSITORY_ROOT}/GVMRuntime_AdvancedSamples/CMakeLists.txt")
    message(FATAL_ERROR "GVM_BUILD_ADVANCED_SAMPLES requires the private GVMRuntime_AdvancedSamples/CMakeLists.txt. Use -DGVM_BUILD_ADVANCED_SAMPLES=OFF for the public source distribution.")
endif()
option(GVM_BUILD_THREE_SAMPLES "Build the Three.js r185 DSL compatibility sample matrix." OFF)
option(GVM_RHI_ENABLE_VULKAN "Build the Vulkan backend for GVMRHI" ${GVM_RHI_ENABLE_VULKAN_DEFAULT})
option(GVM_RHI_ENABLE_LOGGING "Build instance-level RHI logging capability" OFF)
option(GVM_RHI_ENABLE_CPU_PROBES "Build CPU performance probe macros on top of the logging system" OFF)
# Sanitizer builds: GVM_SANITIZERS selects the sanitizer list for GVM libraries and test targets.
# Supported values: "address,undefined" or "thread". Empty keeps the default unsanitized build.
# Host UGLC (which links prebuilt uninstrumented libclang-cpp) is intentionally excluded so LLVM's
# BumpPtrAllocator poisoning and threading stay ABI-compatible with the prebuilt Clang runtime.
set(GVM_SANITIZERS "" CACHE STRING "Sanitizers to apply to GVM library and test targets (e.g. address,undefined or thread)")
if(GVM_SANITIZERS)
  message(STATUS "GVM Sanitizers: ${GVM_SANITIZERS}")
  if(MSVC AND NOT GVM_SANITIZERS STREQUAL "address")
    message(FATAL_ERROR "MSVC supports GVM_SANITIZERS=address only; got '${GVM_SANITIZERS}'.")
  endif()
endif()

function(gvm_apply_directory_sanitizers)
  if(NOT GVM_SANITIZERS)
    return()
  endif()
  if(MSVC)
    add_compile_options(/fsanitize=address /Zi)
  else()
    add_compile_options(-fsanitize=${GVM_SANITIZERS} -fno-omit-frame-pointer -g)
    add_link_options(-fsanitize=${GVM_SANITIZERS})
  endif()
endfunction()

function(gvm_apply_target_sanitizers target_name)
  if(NOT GVM_SANITIZERS OR NOT TARGET "${target_name}")
    return()
  endif()
  get_target_property(_gvm_target_imported "${target_name}" IMPORTED)
  get_target_property(_gvm_target_aliased "${target_name}" ALIASED_TARGET)
  if(_gvm_target_imported OR _gvm_target_aliased)
    return()
  endif()
  if(MSVC)
    target_compile_options("${target_name}" PRIVATE /fsanitize=address /Zi)
  else()
    target_compile_options("${target_name}" PRIVATE -fsanitize=${GVM_SANITIZERS} -fno-omit-frame-pointer -g)
    target_link_options("${target_name}" PRIVATE -fsanitize=${GVM_SANITIZERS})
  endif()
endfunction()
option(GVM_RHI_USE_SPDLOG_LOGGER "Build and auto-register the built-in spdlog logger provider" OFF)
option(GVM_ENABLE_UPSTREAM_MARL "Fetch or use upstream google/marl for optional GVM::MarlExecutor smoke tests and samples" ${GVM_IS_DESKTOP_TOP_LEVEL})
set(GVM_MARL_SOURCE_DIR "" CACHE PATH "Optional local checkout of google/marl used when GVM_ENABLE_UPSTREAM_MARL=ON.")
option(GVM_USE_REPOSITORY_DEPENDENCY_CACHE "Use the repository-local .cache directory for downloaded dependency sources and toolchains." ON)
if(NOT DEFINED GVM_DEPENDENCY_CACHE_ROOT)
    set(GVM_DEPENDENCY_CACHE_ROOT "${GVM_REPOSITORY_ROOT}/.cache" CACHE PATH "Repository-local cache root for downloaded dependency sources and toolchains.")
endif()

if(GVM_USE_REPOSITORY_DEPENDENCY_CACHE)
    if(NOT DEFINED CPM_SOURCE_CACHE AND NOT DEFINED ENV{CPM_SOURCE_CACHE})
        set(CPM_SOURCE_CACHE "${GVM_DEPENDENCY_CACHE_ROOT}/cpm" CACHE PATH "Directory used by CPM to cache downloaded dependency sources.")
    endif()
    if(NOT DEFINED UGLC_LLVM_CACHE_DIR)
        set(UGLC_LLVM_CACHE_DIR "${GVM_DEPENDENCY_CACHE_ROOT}/uglc/llvm" CACHE PATH "Cache directory used for downloaded UGLC LLVM bundles.")
    endif()
    set(_gvm_dependency_build_key_input "${CMAKE_BINARY_DIR}|${CMAKE_GENERATOR}|${CMAKE_SYSTEM_NAME}|${CMAKE_OSX_ARCHITECTURES}|${CMAKE_BUILD_TYPE}")
    string(SHA1 _gvm_dependency_build_key_hash "${_gvm_dependency_build_key_input}")
    string(SUBSTRING "${_gvm_dependency_build_key_hash}" 0 12 _gvm_dependency_build_key)
    set(_gvm_default_fetchcontent_base_dir "${GVM_DEPENDENCY_CACHE_ROOT}/cpm-build/${_gvm_dependency_build_key}")
    set(_gvm_legacy_fetchcontent_base_dir "${GVM_DEPENDENCY_CACHE_ROOT}/cpm-build")
    if(NOT DEFINED ENV{FETCHCONTENT_BASE_DIR})
        if(NOT DEFINED FETCHCONTENT_BASE_DIR)
            set(FETCHCONTENT_BASE_DIR "${_gvm_default_fetchcontent_base_dir}" CACHE PATH "Per-build-tree directory for CPM/FetchContent dependency build artifacts.")
        elseif(FETCHCONTENT_BASE_DIR STREQUAL "${_gvm_legacy_fetchcontent_base_dir}")
            set(FETCHCONTENT_BASE_DIR "${_gvm_default_fetchcontent_base_dir}" CACHE PATH "Per-build-tree directory for CPM/FetchContent dependency build artifacts." FORCE)
        endif()
    endif()
    unset(_gvm_legacy_fetchcontent_base_dir)
    unset(_gvm_default_fetchcontent_base_dir)
    unset(_gvm_dependency_build_key)
    unset(_gvm_dependency_build_key_hash)
    unset(_gvm_dependency_build_key_input)
endif()
if(ANDROID OR OHOS OR IOS)
    set(GVM_BUILD_SAMPLE_DESKTOP_BINARIES_DEFAULT OFF)
else()
    set(GVM_BUILD_SAMPLE_DESKTOP_BINARIES_DEFAULT ON)
endif()
option(GVM_BUILD_SAMPLE_DESKTOP_BINARIES "Build desktop executable sample binaries that own their own window." ${GVM_BUILD_SAMPLE_DESKTOP_BINARIES_DEFAULT})
option(GVM_ANDROID_BUILD_TEST01_NATIVE "Build the Android NativeActivity shared library for Test01 Triangle." OFF)

if(NOT GVM_RHI_ENABLE_LOGGING AND GVM_RHI_USE_SPDLOG_LOGGER)
    message(WARNING "GVM_RHI_USE_SPDLOG_LOGGER is ignored because GVM_RHI_ENABLE_LOGGING=OFF.")
    set(GVM_RHI_USE_SPDLOG_LOGGER OFF CACHE BOOL "Build and auto-register the built-in spdlog logger provider" FORCE)
endif()

if(NOT GVM_RHI_ENABLE_LOGGING AND GVM_RHI_ENABLE_CPU_PROBES)
    message(WARNING "GVM_RHI_ENABLE_CPU_PROBES is ignored because GVM_RHI_ENABLE_LOGGING=OFF.")
    set(GVM_RHI_ENABLE_CPU_PROBES OFF CACHE BOOL "Build CPU performance probe macros on top of the logging system" FORCE)
endif()

if(NOT DEFINED GVM_UGLC_EXECUTABLE)
    set(GVM_UGLC_EXECUTABLE "" CACHE FILEPATH "Optional external UGLC executable override used only when GVM_BUILD_UGLC is OFF.")
endif()

set(GVM_TEST_OUTPUT_ROOT "${CMAKE_BINARY_DIR}/gvm_tests" CACHE PATH "Root directory for all generated GVM test outputs")
if(NOT DEFINED GVM_TEST_RUNS_ROOT)
    set(GVM_TEST_RUNS_ROOT "${GVM_TEST_OUTPUT_ROOT}/runs" CACHE PATH "Root directory for per-run timestamped test data")
endif()

if(NOT DEFINED GVM_TEST_BINARY_ROOT)
    set(GVM_TEST_BINARY_ROOT "${GVM_TEST_OUTPUT_ROOT}/bin" CACHE PATH "Directory for built GVM test executables")
endif()
if(NOT DEFINED GVM_TEST_GENERATED_ROOT)
    set(GVM_TEST_GENERATED_ROOT "${GVM_TEST_OUTPUT_ROOT}/generated" CACHE PATH "Root directory for generated DSL code used by tests")
endif()
set(GVM_SAMPLE_GENERATED_ROOT "${CMAKE_BINARY_DIR}/gvm_samples/generated" CACHE PATH "Root directory for generated DSL code used by samples")
set(GVM_THREE_SAMPLE_GENERATED_ROOT "${CMAKE_BINARY_DIR}/generated/three-r185" CACHE PATH "Root directory for dual-pipeline Three.js sample DSL output")
set(GVM_THREE_SAMPLE_BINARY_ROOT "${CMAKE_BINARY_DIR}/gvm_three_samples/bin" CACHE PATH "Directory for Three.js compatibility sample hosts")
set(GVM_THREE_ORACLE_ROOT "" CACHE PATH "Explicit immutable Three.js r185 Oracle pack used by optional sample fixtures")
set(GVM_THREE_ASSET_ROOT "" CACHE PATH "Explicit immutable Three.js r185 asset pack used by optional sample fixtures")

set(GVM_UGL_HEADERS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/GVM/UGLHeaders")

message(STATUS "GVM Build Samples: ${GVM_BUILD_SAMPLES}")
message(STATUS "GVM Build Tests: ${GVM_BUILD_TESTS}")
message(STATUS "GVM Build UGLC: ${GVM_BUILD_UGLC}")
message(STATUS "GVM Install Runtime Package: ${GVM_INSTALL}")
message(STATUS "GVM Vulkan Backend: ${GVM_RHI_ENABLE_VULKAN}")
message(STATUS "GVM RHI Logging: ${GVM_RHI_ENABLE_LOGGING}")
message(STATUS "GVM RHI CPU Probes: ${GVM_RHI_ENABLE_CPU_PROBES}")
message(STATUS "GVM RHI Built-in spdlog Provider: ${GVM_RHI_USE_SPDLOG_LOGGER}")
message(STATUS "GVM Build Desktop Sample Binaries: ${GVM_BUILD_SAMPLE_DESKTOP_BINARIES}")
message(STATUS "GVM Build Advanced Samples: ${GVM_BUILD_ADVANCED_SAMPLES}")
message(STATUS "GVM Build Three.js r185 Samples: ${GVM_BUILD_THREE_SAMPLES}")
message(STATUS "GVM Android Test01 Native: ${GVM_ANDROID_BUILD_TEST01_NATIVE}")
message(STATUS "GVM Repository Dependency Cache: ${GVM_USE_REPOSITORY_DEPENDENCY_CACHE}")
message(STATUS "GVM Dependency Cache Root: ${GVM_DEPENDENCY_CACHE_ROOT}")
if(DEFINED CPM_SOURCE_CACHE)
    message(STATUS "GVM CPM Source Cache: ${CPM_SOURCE_CACHE}")
elseif(DEFINED ENV{CPM_SOURCE_CACHE})
    message(STATUS "GVM CPM Source Cache: $ENV{CPM_SOURCE_CACHE} (environment)")
else()
    message(STATUS "GVM CPM Source Cache: OFF")
endif()
if(DEFINED UGLC_LLVM_CACHE_DIR)
    message(STATUS "GVM UGLC LLVM Cache: ${UGLC_LLVM_CACHE_DIR}")
endif()
if(GVM_BUILD_UGLC AND GVM_UGLC_EXECUTABLE)
    message(STATUS "GVM External UGLC Executable Override: ${GVM_UGLC_EXECUTABLE} (ignored because GVM_BUILD_UGLC=ON)")
else()
    message(STATUS "GVM External UGLC Executable Override: ${GVM_UGLC_EXECUTABLE}")
endif()

# =========================================================
# 2. 引入依赖 (传递开关状态)
# =========================================================
# 将 cmake 目录加入路径 (可选，用于 include 其他工具脚本)
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

# 执行依赖配置
include(cmake/Dependencies.cmake)
include(cmake/GVMMobileHostTemplates.cmake)
include(cmake/UGLC/UGLCTargets.cmake)

set(UGLC_COMMON_INCLUDE_DIRS
    "${GVM_UGL_HEADERS_DIR}"
    "${EASTL_SOURCE_DIR}/include"
    "${EABase_SOURCE_DIR}/include/Common"
)

set(GVM_UGLC_COMPILER_AVAILABLE OFF)
if(GVM_UGLC_COMPILER)
  if(TARGET "${GVM_UGLC_COMPILER}" OR EXISTS "${GVM_UGLC_COMPILER}")
    set(GVM_UGLC_COMPILER_AVAILABLE ON)
  endif()
endif()
message(STATUS "GVM UGLC Compiler: ${GVM_UGLC_COMPILER}")


#set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wall -Wextra -Werror")

# =========================================================
# 3. 添加核心库 (Core/LibA/LibB) - 这些总是需要编译的
# =========================================================

add_subdirectory(GVM)

if(GVM_INSTALL)
  include(cmake/GVMInstall.cmake)
endif()

if(GVM_BUILD_TESTS)
  add_subdirectory(tests)
endif()

if(GVM_BUILD_SAMPLES)

  add_compile_definitions(GLM_ENABLE_EXPERIMENTAL)

  set(GVM_INCLUDE_DIRS ${GVM_REPOSITORY_ROOT}/GVM ${GVM_REPOSITORY_ROOT}/GVM/third_party)

  if(GVM_BUILD_SAMPLE_DESKTOP_BINARIES)
    set(GVM_LINK_LIBS SDL2::SDL2main SDL2::SDL2-static GVM)
    if(APPLE)
      set(APP_NAME MetalTest)
      add_executable(${APP_NAME} main.cpp)
      target_link_libraries(${APP_NAME} ${GVM_LINK_LIBS})
      target_include_directories(${APP_NAME} PRIVATE ${GVM_INCLUDE_DIRS})
    endif()
  else()
    set(GVM_LINK_LIBS GVM)
  endif()

	  include(cmake/UGLC/UGLCompile.cmake)
	  set(UGL_COMPILER "${GVM_UGLC_COMPILER}")
	  if(NOT GVM_UGLC_COMPILER_AVAILABLE)
	    message(FATAL_ERROR "GVM samples require a valid in-tree UGLC target or explicit GVM_UGLC_EXECUTABLE because UGLBin headers are generated into the build tree.")
	  endif()
	  if(NOT DEFINED imgui_SOURCE_DIR OR NOT EXISTS "${imgui_SOURCE_DIR}/imgui.cpp")
	    message(FATAL_ERROR "GVM samples require Dear ImGui when GVM_BUILD_SAMPLES=ON.")
	  endif()
	  add_library(GVMImGuiSampleSupport STATIC
	    ${imgui_SOURCE_DIR}/imgui.cpp
	    ${imgui_SOURCE_DIR}/imgui_draw.cpp
	    ${imgui_SOURCE_DIR}/imgui_tables.cpp
	    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
	    ${GVM_REPOSITORY_ROOT}/GVM/GVMPlugin/imgui_impl_GVM.cpp)
	  target_link_libraries(GVMImGuiSampleSupport PUBLIC GVM)
	  target_include_directories(GVMImGuiSampleSupport PUBLIC
	    ${imgui_SOURCE_DIR}
	    ${GVM_REPOSITORY_ROOT}/GVM/GVMPlugin
	    ${GVM_REPOSITORY_ROOT}/GVM
	    ${GVM_REPOSITORY_ROOT}/GVM/third_party)
	  target_compile_definitions(GVMImGuiSampleSupport PUBLIC
	    IMGUI_IMPL_WEBGPU_BACKEND_GVM
	    IMGUI_USER_CONFIG=\"imconfig_GVM.h\")

	  add_library(GVMSampleWindowManager STATIC
	    GVMRuntime_Samples/SampleWindowManager/SampleApplication.cpp
	    GVMRuntime_Samples/SampleWindowManager/SampleWindowManager.cpp)
	  target_link_libraries(GVMSampleWindowManager PUBLIC GVM GVMImGuiSampleSupport)
	  if(TARGET SDL2::SDL2-static)
	    target_link_libraries(GVMSampleWindowManager PUBLIC SDL2::SDL2-static)
	  endif()
	  target_include_directories(GVMSampleWindowManager PUBLIC
	    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/SampleWindowManager
	    ${GVM_REPOSITORY_ROOT}/GVM
	    ${GVM_REPOSITORY_ROOT}/GVM/third_party)

      if(GVM_BUILD_THREE_SAMPLES)
        add_subdirectory(GVMRuntime_ThreeSamples)
      endif()

	  if(GVM_BUILD_SAMPLE_DESKTOP_BINARIES AND APPLE)
	    set(GVMRHI_SAMPLES Test_Triangle Test_TriangleWithBuffer Test_TriangleWithTexture Test_WriteBuffer)
	    foreach(SAMPLE IN LISTS GVMRHI_SAMPLES)
	      set(SAMPLE_NAME GVMRHI_SAMPLES_${SAMPLE})
	      add_executable(${SAMPLE_NAME} GVMRHI_Samples/${SAMPLE}.cpp)
	      target_sources(${SAMPLE_NAME} PRIVATE ${GVM_REPOSITORY_ROOT}/GVM/third_party/ddsktx/ddsktx.cpp)
	      target_link_libraries(${SAMPLE_NAME} ${GVM_LINK_LIBS})
	      target_include_directories(${SAMPLE_NAME} PRIVATE ${GVM_INCLUDE_DIRS})
	    endforeach()
	  endif()


  set(GVMRUNTIMES_SAMPLES
    Test_01_Triangle
    Test_02_TriangleWithBuffer
    Test_03_TriangleWithTexture
    Test_04_Cube
    Test_05_3DGS_PLY_Compute
    Test_06_3DGS_PLY_ComputeSort_Graphics
    Test_07_TaskGraphSwapchain
    Test_08_PCGForestTaskGraph
    ReplayAttachmentHazard
    Test_09_SparseVoxelWorld
    Test_10_ProceduralCityWorld)
  set(GVM_3DGS_RUNTIME_SAMPLES Test_05_3DGS_PLY_Compute Test_06_3DGS_PLY_ComputeSort_Graphics)
  #set(GVMRUNTIMES_SAMPLES  Test_TriangleWithTexture)
  add_library(GVMRuntimeSampleTest01TriangleApp STATIC
    GVMRuntime_Samples/Test_01_Triangle/Test01TriangleApp.cpp)
  target_link_libraries(GVMRuntimeSampleTest01TriangleApp PUBLIC GVMSampleWindowManager glm::glm)
  target_include_directories(GVMRuntimeSampleTest01TriangleApp PUBLIC
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/SampleWindowManager
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_01_Triangle
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/TestUtils
    ${GVM_REPOSITORY_ROOT}/GVM
    ${GVM_REPOSITORY_ROOT}/GVM/UGLHeaders
    ${GVM_REPOSITORY_ROOT}/GVM/third_party)
  UGLCOMPILE(GVMRuntimeSampleTest01TriangleApp
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_01_Triangle/Test_01_Triangle.hpp
    ${GVM_SAMPLE_GENERATED_ROOT}/Test_01_Triangle/UGLBin
    ${UGL_COMPILER}
    INCLUDE_DIRS
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/TestUtils
      ${GVM_REPOSITORY_ROOT}/GVM/third_party
      ${EASTL_SOURCE_DIR}/include
      ${EABase_SOURCE_DIR}/include/Common
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_01_Triangle
    DSL_DIRS
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/TestUtils
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_01_Triangle)
  set(GVM_RUNTIME_SAMPLE_APP_TARGET_Test_01_Triangle GVMRuntimeSampleTest01TriangleApp)

  add_library(GVMRuntimeSampleTest02TriangleWithBufferApp STATIC
    GVMRuntime_Samples/Test_02_TriangleWithBuffer/Test02TriangleWithBufferApp.cpp)
  target_link_libraries(GVMRuntimeSampleTest02TriangleWithBufferApp PUBLIC GVMSampleWindowManager glm::glm)
  target_include_directories(GVMRuntimeSampleTest02TriangleWithBufferApp PUBLIC
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/SampleWindowManager
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_02_TriangleWithBuffer
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/TestUtils
    ${GVM_REPOSITORY_ROOT}/GVM
    ${GVM_REPOSITORY_ROOT}/GVM/UGLHeaders
    ${GVM_REPOSITORY_ROOT}/GVM/third_party)
  UGLCOMPILE(GVMRuntimeSampleTest02TriangleWithBufferApp
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_02_TriangleWithBuffer/Test_02_TriangleWithBuffer.hpp
    ${GVM_SAMPLE_GENERATED_ROOT}/Test_02_TriangleWithBuffer/UGLBin
    ${UGL_COMPILER}
    INCLUDE_DIRS
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/TestUtils
      ${GVM_REPOSITORY_ROOT}/GVM/third_party
      ${EASTL_SOURCE_DIR}/include
      ${EABase_SOURCE_DIR}/include/Common
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_02_TriangleWithBuffer
    DSL_DIRS
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/TestUtils
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_02_TriangleWithBuffer)
  set(GVM_RUNTIME_SAMPLE_APP_TARGET_Test_02_TriangleWithBuffer GVMRuntimeSampleTest02TriangleWithBufferApp)

  add_library(GVMRuntimeSampleTest03TriangleWithTextureApp STATIC
    GVMRuntime_Samples/Test_03_TriangleWithTexture/Test03TriangleWithTextureApp.cpp)
  target_link_libraries(GVMRuntimeSampleTest03TriangleWithTextureApp PUBLIC GVMSampleWindowManager glm::glm)
  target_include_directories(GVMRuntimeSampleTest03TriangleWithTextureApp PUBLIC
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/SampleWindowManager
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_03_TriangleWithTexture
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/TestUtils
    ${GVM_REPOSITORY_ROOT}/GVM
    ${GVM_REPOSITORY_ROOT}/GVM/UGLHeaders
    ${GVM_REPOSITORY_ROOT}/GVM/third_party)
  UGLCOMPILE(GVMRuntimeSampleTest03TriangleWithTextureApp
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_03_TriangleWithTexture/Test_03_TriangleWithTexture.hpp
    ${GVM_SAMPLE_GENERATED_ROOT}/Test_03_TriangleWithTexture/UGLBin
    ${UGL_COMPILER}
    INCLUDE_DIRS
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/TestUtils
      ${GVM_REPOSITORY_ROOT}/GVM/third_party
      ${EASTL_SOURCE_DIR}/include
      ${EABase_SOURCE_DIR}/include/Common
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_03_TriangleWithTexture
    DSL_DIRS
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/TestUtils
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_03_TriangleWithTexture)
  set(GVM_RUNTIME_SAMPLE_APP_TARGET_Test_03_TriangleWithTexture GVMRuntimeSampleTest03TriangleWithTextureApp)

  add_library(GVMRuntimeSampleTest04CubeApp STATIC
    GVMRuntime_Samples/Test_04_Cube/Test04CubeApp.cpp)
  target_link_libraries(GVMRuntimeSampleTest04CubeApp PUBLIC GVMSampleWindowManager glm::glm)
  target_include_directories(GVMRuntimeSampleTest04CubeApp PUBLIC
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/SampleWindowManager
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_04_Cube
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/TestUtils
    ${GVM_REPOSITORY_ROOT}/GVM
    ${GVM_REPOSITORY_ROOT}/GVM/UGLHeaders
    ${GVM_REPOSITORY_ROOT}/GVM/third_party)
  UGLCOMPILE(GVMRuntimeSampleTest04CubeApp
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_04_Cube/Test_04_Cube.hpp
    ${GVM_SAMPLE_GENERATED_ROOT}/Test_04_Cube/UGLBin
    ${UGL_COMPILER}
    INCLUDE_DIRS
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/TestUtils
      ${GVM_REPOSITORY_ROOT}/GVM/third_party
      ${EASTL_SOURCE_DIR}/include
      ${EABase_SOURCE_DIR}/include/Common
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_04_Cube
    DSL_DIRS
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/TestUtils
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_04_Cube
    UGLC_ARGS
      --shader-pipeline=uglir)
  set(GVM_RUNTIME_SAMPLE_APP_TARGET_Test_04_Cube GVMRuntimeSampleTest04CubeApp)

  add_library(GVMRuntimeSampleTest05GaussianPlyComputeApp STATIC
    GVMRuntime_Samples/Test_05_3DGS_PLY_Compute/Test05GaussianPlyComputeApp.cpp)
  target_link_libraries(GVMRuntimeSampleTest05GaussianPlyComputeApp PUBLIC GVMSampleWindowManager glm::glm)
  target_include_directories(GVMRuntimeSampleTest05GaussianPlyComputeApp PUBLIC
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/SampleWindowManager
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_05_3DGS_PLY_Compute
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/GaussianSplattingShared
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/TestUtils
    ${GVM_REPOSITORY_ROOT}/GVM
    ${GVM_REPOSITORY_ROOT}/GVM/UGLHeaders
    ${GVM_REPOSITORY_ROOT}/GVM/third_party)
  UGLCOMPILE(GVMRuntimeSampleTest05GaussianPlyComputeApp
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_05_3DGS_PLY_Compute/Test_05_3DGS_PLY_Compute.hpp
    ${GVM_SAMPLE_GENERATED_ROOT}/Test_05_3DGS_PLY_Compute/UGLBin
    ${UGL_COMPILER}
    INCLUDE_DIRS
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/TestUtils
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/GaussianSplattingShared
      ${GVM_REPOSITORY_ROOT}/GVM/third_party
      ${EASTL_SOURCE_DIR}/include
      ${EABase_SOURCE_DIR}/include/Common
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_05_3DGS_PLY_Compute
    DSL_DIRS
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/TestUtils
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/GaussianSplattingShared
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_05_3DGS_PLY_Compute
    UGLC_ARGS
      --shader-pipeline=uglir)
  set(GVM_RUNTIME_SAMPLE_APP_TARGET_Test_05_3DGS_PLY_Compute GVMRuntimeSampleTest05GaussianPlyComputeApp)

  add_library(GVMRuntimeSampleTest06GaussianComputeSortGraphicsApp STATIC
    GVMRuntime_Samples/Test_06_3DGS_PLY_ComputeSort_Graphics/Test06GaussianComputeSortGraphicsApp.cpp)
  target_link_libraries(GVMRuntimeSampleTest06GaussianComputeSortGraphicsApp PUBLIC GVMSampleWindowManager glm::glm)
  target_include_directories(GVMRuntimeSampleTest06GaussianComputeSortGraphicsApp PUBLIC
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/SampleWindowManager
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_06_3DGS_PLY_ComputeSort_Graphics
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/GaussianSplattingShared
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/TestUtils
    ${GVM_REPOSITORY_ROOT}/GVM
    ${GVM_REPOSITORY_ROOT}/GVM/UGLHeaders
    ${GVM_REPOSITORY_ROOT}/GVM/third_party)
  UGLCOMPILE(GVMRuntimeSampleTest06GaussianComputeSortGraphicsApp
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_06_3DGS_PLY_ComputeSort_Graphics/Test_06_3DGS_PLY_ComputeSort_Graphics.hpp
    ${GVM_SAMPLE_GENERATED_ROOT}/Test_06_3DGS_PLY_ComputeSort_Graphics/UGLBin
    ${UGL_COMPILER}
    INCLUDE_DIRS
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/TestUtils
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/GaussianSplattingShared
      ${GVM_REPOSITORY_ROOT}/GVM/third_party
      ${EASTL_SOURCE_DIR}/include
      ${EABase_SOURCE_DIR}/include/Common
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_06_3DGS_PLY_ComputeSort_Graphics
    DSL_DIRS
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/TestUtils
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/GaussianSplattingShared
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_06_3DGS_PLY_ComputeSort_Graphics
    UGLC_ARGS
      --shader-pipeline=uglir)
  set(GVM_RUNTIME_SAMPLE_APP_TARGET_Test_06_3DGS_PLY_ComputeSort_Graphics GVMRuntimeSampleTest06GaussianComputeSortGraphicsApp)

  add_library(GVMRuntimeSampleReplayAttachmentHazardApp STATIC
    GVMRuntime_Samples/ReplayAttachmentHazard/ReplayAttachmentHazardApp.cpp)
  target_link_libraries(GVMRuntimeSampleReplayAttachmentHazardApp PUBLIC GVMSampleWindowManager glm::glm)
  target_include_directories(GVMRuntimeSampleReplayAttachmentHazardApp PUBLIC
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/SampleWindowManager
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/ReplayAttachmentHazard
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/TestUtils
    ${GVM_REPOSITORY_ROOT}/GVM
    ${GVM_REPOSITORY_ROOT}/GVM/UGLHeaders
    ${GVM_REPOSITORY_ROOT}/GVM/third_party)
  UGLCOMPILE(GVMRuntimeSampleReplayAttachmentHazardApp
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/ReplayAttachmentHazard/ReplayAttachmentHazard.hpp
    ${GVM_SAMPLE_GENERATED_ROOT}/ReplayAttachmentHazard/UGLBin
    ${UGL_COMPILER}
    INCLUDE_DIRS
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/TestUtils
      ${GVM_REPOSITORY_ROOT}/GVM/third_party
      ${EASTL_SOURCE_DIR}/include
      ${EABase_SOURCE_DIR}/include/Common
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/ReplayAttachmentHazard
    DSL_DIRS
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/TestUtils
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/ReplayAttachmentHazard
    UGLC_ARGS
      --shader-pipeline=uglir)
  set(GVM_RUNTIME_SAMPLE_APP_TARGET_ReplayAttachmentHazard GVMRuntimeSampleReplayAttachmentHazardApp)

  add_library(GVMRuntimeSampleTest07TaskGraphSwapchainApp STATIC
    GVMRuntime_Samples/Test_07_TaskGraphSwapchain/Test07TaskGraphSwapchainApp.cpp)
  target_link_libraries(GVMRuntimeSampleTest07TaskGraphSwapchainApp PUBLIC GVMSampleWindowManager glm::glm)
  target_include_directories(GVMRuntimeSampleTest07TaskGraphSwapchainApp PUBLIC
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/SampleWindowManager
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_07_TaskGraphSwapchain
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/TestUtils
    ${GVM_REPOSITORY_ROOT}/GVM
    ${GVM_REPOSITORY_ROOT}/GVM/UGLHeaders
    ${GVM_REPOSITORY_ROOT}/GVM/third_party)
  UGLCOMPILE(GVMRuntimeSampleTest07TaskGraphSwapchainApp
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_07_TaskGraphSwapchain/Test_07_TaskGraphSwapchain.hpp
    ${GVM_SAMPLE_GENERATED_ROOT}/Test_07_TaskGraphSwapchain/UGLBin
    ${UGL_COMPILER}
    INCLUDE_DIRS
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/TestUtils
      ${GVM_REPOSITORY_ROOT}/GVM/third_party
      ${EASTL_SOURCE_DIR}/include
      ${EABase_SOURCE_DIR}/include/Common
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_07_TaskGraphSwapchain
    DSL_DIRS
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/TestUtils
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_07_TaskGraphSwapchain
    UGLC_ARGS
      --shader-pipeline=uglir)
  set(GVM_RUNTIME_SAMPLE_APP_TARGET_Test_07_TaskGraphSwapchain GVMRuntimeSampleTest07TaskGraphSwapchainApp)

  add_library(GVMRuntimeSampleTest08PCGForestTaskGraphApp STATIC
    GVMRuntime_Samples/Test_08_PCGForestTaskGraph/Test08PCGForestTaskGraphApp.cpp)
  target_link_libraries(GVMRuntimeSampleTest08PCGForestTaskGraphApp PUBLIC GVMSampleWindowManager glm::glm)
  if(TARGET GVM::MarlExecutor)
    target_link_libraries(GVMRuntimeSampleTest08PCGForestTaskGraphApp PUBLIC GVM::MarlExecutor)
    target_compile_definitions(GVMRuntimeSampleTest08PCGForestTaskGraphApp PUBLIC GVM_SAMPLE_HAS_UPSTREAM_MARL=1)
  endif()
  target_include_directories(GVMRuntimeSampleTest08PCGForestTaskGraphApp PUBLIC
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/SampleWindowManager
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_08_PCGForestTaskGraph
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/TestUtils
    ${GVM_REPOSITORY_ROOT}/GVM
    ${GVM_REPOSITORY_ROOT}/GVM/UGLHeaders
    ${GVM_REPOSITORY_ROOT}/GVM/third_party)
  UGLCOMPILE(GVMRuntimeSampleTest08PCGForestTaskGraphApp
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_08_PCGForestTaskGraph/Test_08_PCGForestTaskGraph.hpp
    ${GVM_SAMPLE_GENERATED_ROOT}/Test_08_PCGForestTaskGraph/UGLBin
    ${UGL_COMPILER}
    INCLUDE_DIRS
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/TestUtils
      ${GVM_REPOSITORY_ROOT}/GVM/third_party
      ${EASTL_SOURCE_DIR}/include
      ${EABase_SOURCE_DIR}/include/Common
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_08_PCGForestTaskGraph
    DSL_DIRS
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/TestUtils
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_08_PCGForestTaskGraph
    UGLC_ARGS
      --shader-pipeline=uglir)
  set(GVM_RUNTIME_SAMPLE_APP_TARGET_Test_08_PCGForestTaskGraph GVMRuntimeSampleTest08PCGForestTaskGraphApp)

  add_library(GVMRuntimeSampleTest09SparseVoxelWorldApp STATIC
    GVMRuntime_Samples/Test_09_SparseVoxelWorld/Test09SparseVoxelWorldApp.cpp)
  target_link_libraries(GVMRuntimeSampleTest09SparseVoxelWorldApp PUBLIC GVMSampleWindowManager glm::glm)
  if(TARGET GVM::MarlExecutor)
    target_link_libraries(GVMRuntimeSampleTest09SparseVoxelWorldApp PUBLIC GVM::MarlExecutor)
    target_compile_definitions(GVMRuntimeSampleTest09SparseVoxelWorldApp PUBLIC GVM_SAMPLE_HAS_UPSTREAM_MARL=1)
  endif()
  target_include_directories(GVMRuntimeSampleTest09SparseVoxelWorldApp PUBLIC
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/SampleWindowManager
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_09_SparseVoxelWorld
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/TestUtils
    ${GVM_REPOSITORY_ROOT}/GVM
    ${GVM_REPOSITORY_ROOT}/GVM/UGLHeaders
    ${GVM_REPOSITORY_ROOT}/GVM/third_party)
  UGLCOMPILE(GVMRuntimeSampleTest09SparseVoxelWorldApp
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_09_SparseVoxelWorld/Test_09_SparseVoxelWorld.hpp
    ${GVM_SAMPLE_GENERATED_ROOT}/Test_09_SparseVoxelWorld/UGLBin
    ${UGL_COMPILER}
    INCLUDE_DIRS
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/TestUtils
      ${GVM_REPOSITORY_ROOT}/GVM/third_party
      ${EASTL_SOURCE_DIR}/include
      ${EABase_SOURCE_DIR}/include/Common
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_09_SparseVoxelWorld
    DSL_DIRS
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/TestUtils
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_09_SparseVoxelWorld
    UGLC_ARGS
      --shader-pipeline=uglir)
  set(GVM_RUNTIME_SAMPLE_APP_TARGET_Test_09_SparseVoxelWorld GVMRuntimeSampleTest09SparseVoxelWorldApp)

  add_library(GVMRuntimeSampleTest10ProceduralCityWorldApp STATIC
    GVMRuntime_Samples/Test_10_ProceduralCityWorld/Test10ProceduralCityWorldApp.cpp)
  target_link_libraries(GVMRuntimeSampleTest10ProceduralCityWorldApp PUBLIC GVMSampleWindowManager glm::glm)
  if(TARGET GVM::MarlExecutor)
    target_link_libraries(GVMRuntimeSampleTest10ProceduralCityWorldApp PUBLIC GVM::MarlExecutor)
    target_compile_definitions(GVMRuntimeSampleTest10ProceduralCityWorldApp PUBLIC GVM_SAMPLE_HAS_UPSTREAM_MARL=1)
  endif()
  target_include_directories(GVMRuntimeSampleTest10ProceduralCityWorldApp PUBLIC
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/SampleWindowManager
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_10_ProceduralCityWorld
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/TestUtils
    ${GVM_REPOSITORY_ROOT}/GVM
    ${GVM_REPOSITORY_ROOT}/GVM/UGLHeaders
    ${GVM_REPOSITORY_ROOT}/GVM/third_party)
  UGLCOMPILE(GVMRuntimeSampleTest10ProceduralCityWorldApp
    ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_10_ProceduralCityWorld/Test_10_ProceduralCityWorld.hpp
    ${GVM_SAMPLE_GENERATED_ROOT}/Test_10_ProceduralCityWorld/UGLBin
    ${UGL_COMPILER}
    INCLUDE_DIRS
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/TestUtils
      ${GVM_REPOSITORY_ROOT}/GVM/third_party
      ${EASTL_SOURCE_DIR}/include
      ${EABase_SOURCE_DIR}/include/Common
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_10_ProceduralCityWorld
    DSL_DIRS
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/TestUtils
      ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_10_ProceduralCityWorld
    UGLC_ARGS
      --shader-pipeline=uglir)
  set(GVM_RUNTIME_SAMPLE_APP_TARGET_Test_10_ProceduralCityWorld GVMRuntimeSampleTest10ProceduralCityWorldApp)

  if(GVM_BUILD_SAMPLE_DESKTOP_BINARIES)
    foreach(SAMPLE IN LISTS GVMRUNTIMES_SAMPLES)
      set(SAMPLE_NAME GVMRUNTIMES_SAMPLES_${SAMPLE})
      UGLCOMPILE_LINTER(${SAMPLE_NAME} ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/${SAMPLE}/${SAMPLE}.hpp ${GVM_SAMPLE_GENERATED_ROOT}/${SAMPLE}/UGLBin)
      target_link_libraries(${SAMPLE_NAME} PRIVATE ${GVM_LINK_LIBS} glm::glm)
      target_include_directories(${SAMPLE_NAME} PRIVATE ${GVM_INCLUDE_DIRS})
      target_include_directories(${SAMPLE_NAME} PRIVATE ${GVM_REPOSITORY_ROOT}/GVM/UGLHeaders)
      target_include_directories(${SAMPLE_NAME} PRIVATE ${EASTL_SOURCE_DIR}/include)
      target_include_directories(${SAMPLE_NAME} PRIVATE ${EABase_SOURCE_DIR}/include/Common)
      target_include_directories(${SAMPLE_NAME} PRIVATE ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/TestUtils)
      target_include_directories(${SAMPLE_NAME} PRIVATE ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/${SAMPLE}/)
      list(FIND GVM_3DGS_RUNTIME_SAMPLES "${SAMPLE}" GVM_3DGS_SAMPLE_INDEX)
      if(GVM_3DGS_SAMPLE_INDEX GREATER -1)
        target_include_directories(${SAMPLE_NAME} PRIVATE ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/GaussianSplattingShared)
      endif()
    endforeach()

    if(GVM_BUILD_ADVANCED_SAMPLES)
      add_subdirectory(GVMRuntime_AdvancedSamples)
    endif()
  endif()

  if(GVM_BUILD_SAMPLE_DESKTOP_BINARIES AND GVM_UGLC_COMPILER_AVAILABLE)
    foreach(SAMPLE IN LISTS GVMRUNTIMES_SAMPLES)
      set(SAMPLE_NAME GVMRUNTIMES_SAMPLES_${SAMPLE}_bin)

      add_executable(${SAMPLE_NAME} GVMRuntime_Samples/${SAMPLE}/main.cpp)

      set(GVM_RUNTIME_SAMPLE_UGL_INCLUDE_DIRS
          ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/TestUtils
          ${GVM_REPOSITORY_ROOT}/GVM/third_party
          ${EASTL_SOURCE_DIR}/include
          ${EABase_SOURCE_DIR}/include/Common
          ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/${SAMPLE})
      set(GVM_RUNTIME_SAMPLE_UGL_DSL_DIRS
          ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/TestUtils
          ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/${SAMPLE})
      list(FIND GVM_3DGS_RUNTIME_SAMPLES "${SAMPLE}" GVM_3DGS_SAMPLE_INDEX)
      if(GVM_3DGS_SAMPLE_INDEX GREATER -1)
        list(APPEND GVM_RUNTIME_SAMPLE_UGL_INCLUDE_DIRS
             ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/GaussianSplattingShared)
        list(APPEND GVM_RUNTIME_SAMPLE_UGL_DSL_DIRS
             ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/GaussianSplattingShared)
      endif()

        set(GVM_RUNTIME_SAMPLE_APP_TARGET_VAR "GVM_RUNTIME_SAMPLE_APP_TARGET_${SAMPLE}")
	      if(NOT DEFINED ${GVM_RUNTIME_SAMPLE_APP_TARGET_VAR})
	        UGLCOMPILE(${SAMPLE_NAME} ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/${SAMPLE}/${SAMPLE}.hpp ${GVM_SAMPLE_GENERATED_ROOT}/${SAMPLE}/UGLBin ${UGL_COMPILER}
	          INCLUDE_DIRS
	            ${GVM_RUNTIME_SAMPLE_UGL_INCLUDE_DIRS}
	          DSL_DIRS
	            ${GVM_RUNTIME_SAMPLE_UGL_DSL_DIRS}
	        )
	      endif()

	      target_link_libraries(${SAMPLE_NAME} PRIVATE ${GVM_LINK_LIBS} glm::glm)
	      if(DEFINED ${GVM_RUNTIME_SAMPLE_APP_TARGET_VAR})
	        target_link_libraries(${SAMPLE_NAME} PRIVATE ${${GVM_RUNTIME_SAMPLE_APP_TARGET_VAR}})
	      endif()
        if(WIN32)
          set_target_properties(${SAMPLE_NAME} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
        endif()
	      target_include_directories(${SAMPLE_NAME} PRIVATE ${GVM_REPOSITORY_ROOT}/GVM/third_party)
      target_include_directories(${SAMPLE_NAME} PRIVATE ${GVM_INCLUDE_DIRS})
      target_include_directories(${SAMPLE_NAME} PRIVATE ${GVM_REPOSITORY_ROOT}/GVM/UGLHeaders)
      target_include_directories(${SAMPLE_NAME} PRIVATE ${GVM_INCLUDE_DIRS} GVMRuntime_Samples/TestUtils)
      target_include_directories(${SAMPLE_NAME} PRIVATE ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/${SAMPLE}/)
      if(GVM_3DGS_SAMPLE_INDEX GREATER -1)
        target_include_directories(${SAMPLE_NAME} PRIVATE ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/GaussianSplattingShared)
      endif()
    endforeach()


    set(GVM_RENDER_DEBUG_SAMPLE_NAME GVM_RENDER_FEATURE_DEBUG_bin)
    add_executable(${GVM_RENDER_DEBUG_SAMPLE_NAME} tests/render_cases/RenderFeatureDebugHost/main.cpp)
    UGLCOMPILE(
      ${GVM_RENDER_DEBUG_SAMPLE_NAME}
      ${GVM_REPOSITORY_ROOT}/tests/render_cases/RenderFeatureSuite.hpp
      ${GVM_SAMPLE_GENERATED_ROOT}/RenderFeatureDebugHost/UGLBin
      ${UGL_COMPILER}
      INCLUDE_DIRS
        ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_04_Cube
        ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/TestUtils
        ${GVM_REPOSITORY_ROOT}/GVM/third_party
        ${GVM_REPOSITORY_ROOT}/tests/render_cases
      DSL_DIRS
        ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_04_Cube
        ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/TestUtils
        ${GVM_REPOSITORY_ROOT}/tests/render_cases
    )
    target_link_libraries(${GVM_RENDER_DEBUG_SAMPLE_NAME} ${GVM_LINK_LIBS} glm::glm)
    target_include_directories(${GVM_RENDER_DEBUG_SAMPLE_NAME} PRIVATE ${GVM_REPOSITORY_ROOT}/GVM/third_party)
    target_include_directories(${GVM_RENDER_DEBUG_SAMPLE_NAME} PRIVATE ${GVM_INCLUDE_DIRS})
    target_include_directories(${GVM_RENDER_DEBUG_SAMPLE_NAME} PRIVATE ${GVM_REPOSITORY_ROOT}/GVM/UGLHeaders)
    target_include_directories(${GVM_RENDER_DEBUG_SAMPLE_NAME} PRIVATE ${GVM_REPOSITORY_ROOT}/tests/render_cases/RenderFeatureDebugHost)
    target_include_directories(${GVM_RENDER_DEBUG_SAMPLE_NAME} PRIVATE ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/Test_04_Cube)
    target_include_directories(${GVM_RENDER_DEBUG_SAMPLE_NAME} PRIVATE ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/TestUtils)
    if(WIN32)
      set_target_properties(${GVM_RENDER_DEBUG_SAMPLE_NAME} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
    endif()
  elseif(GVM_BUILD_SAMPLE_DESKTOP_BINARIES)
    message(WARNING "UGLC executable was not found, skipping DSL runtime sample binaries.")
  endif()

  if(ANDROID AND GVM_ANDROID_BUILD_TEST01_NATIVE)
    add_library(GVMRuntimeSampleTest01TriangleAndroid SHARED
      GVMRuntime_Samples/SampleWindowManager/AndroidNativeActivity.cpp
      ${ANDROID_NDK}/sources/android/native_app_glue/android_native_app_glue.c)
    target_link_libraries(GVMRuntimeSampleTest01TriangleAndroid
      PRIVATE
        GVMRuntimeSampleTest01TriangleApp
        android
        log)
    target_include_directories(GVMRuntimeSampleTest01TriangleAndroid
      PRIVATE
        ${ANDROID_NDK}/sources/android/native_app_glue
        ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/SampleWindowManager)
    set_target_properties(GVMRuntimeSampleTest01TriangleAndroid
      PROPERTIES
        OUTPUT_NAME gvm_test01_triangle)
  endif()

  if(OHOS)
    foreach(SAMPLE IN LISTS GVMRUNTIMES_SAMPLES)
      set(_gvm_sample_app_var "GVM_RUNTIME_SAMPLE_APP_TARGET_${SAMPLE}")
      if(DEFINED ${_gvm_sample_app_var})
        if(SAMPLE STREQUAL "Test_01_Triangle")
          set(_gvm_ohos_module_name "gvm_test01_triangle")
        else()
          string(TOLOWER "${SAMPLE}" _gvm_sample_lower)
          set(_gvm_ohos_module_name "gvm_${_gvm_sample_lower}")
        endif()

        add_library(GVMRuntimeSample_${SAMPLE}_Ohos SHARED
          GVMRuntime_Samples/SampleWindowManager/OhosXComponentHost.cpp)
        target_compile_definitions(GVMRuntimeSample_${SAMPLE}_Ohos
          PRIVATE
            GVM_OHOS_NAPI_MODULE_NAME="${_gvm_ohos_module_name}")
        target_link_libraries(GVMRuntimeSample_${SAMPLE}_Ohos
          PRIVATE
            ${${_gvm_sample_app_var}}
            libace_napi.z.so
            libace_ndk.z.so
            libhilog_ndk.z.so
            libnative_window.so)
        target_include_directories(GVMRuntimeSample_${SAMPLE}_Ohos
          PRIVATE
            ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/SampleWindowManager)
        set_target_properties(GVMRuntimeSample_${SAMPLE}_Ohos
          PROPERTIES
            OUTPUT_NAME "${_gvm_ohos_module_name}")

        add_executable(${SAMPLE}_ohos_bin
          GVMRuntime_Samples/SampleWindowManager/OhosConsumerSampleMain.cpp)
        target_link_libraries(${SAMPLE}_ohos_bin
          PRIVATE
            ${${_gvm_sample_app_var}}
            libnative_image.so
            libnative_window.so)
        target_include_directories(${SAMPLE}_ohos_bin
          PRIVATE
            ${GVM_REPOSITORY_ROOT}/GVMRuntime_Samples/SampleWindowManager)
        set_target_properties(${SAMPLE}_ohos_bin
          PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/gvm_samples/bin")
      endif()
    endforeach()
  endif()

  gvm_configure_mobile_sample_hosts()

  #add_executable(GVMTest GVMRuntime_Samples/Test_Triangle.cpp)

endif()
