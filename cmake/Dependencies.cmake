# cmake/Dependencies.cmake
set(FETCHCONTENT_QUIET FALSE CACHE BOOL "Allow FetchContent output" FORCE)
# 1. 加载本地的 CPM.cmake
# CMAKE_CURRENT_LIST_DIR 指向当前文件(Dependencies.cmake)所在的目录
include(${CMAKE_CURRENT_LIST_DIR}/CPM.cmake)

include("${CMAKE_CURRENT_LIST_DIR}/GVMSharedDependencies.cmake")
gvm_provide_shared_dependencies()

if(GVM_BUILD_TESTS)
    CPMAddPackage(
        NAME googletest
        URL https://github.com/google/googletest/archive/refs/tags/v1.15.2.tar.gz
        OPTIONS
            "BUILD_GMOCK OFF"
            "INSTALL_GTEST OFF"
            "gtest_force_shared_crt ON"
    )

    if(TARGET gtest AND NOT TARGET GTest::gtest)
        add_library(GTest::gtest ALIAS gtest)
    endif()
    if(TARGET gtest_main AND NOT TARGET GTest::gtest_main)
        add_library(GTest::gtest_main ALIAS gtest_main)
    endif()
endif()

if(GVM_RHI_ENABLE_LOGGING AND NOT TARGET fmt::fmt)
    CPMAddPackage(
        NAME fmt
        URL https://github.com/fmtlib/fmt/archive/refs/tags/11.1.4.tar.gz
        OPTIONS
            "FMT_TEST OFF"
            "FMT_DOC OFF"
            "FMT_INSTALL OFF"
    )
    if(TARGET fmt)
        set_target_properties(fmt PROPERTIES
            POSITION_INDEPENDENT_CODE ON
            CXX_VISIBILITY_PRESET hidden
            VISIBILITY_INLINES_HIDDEN ON
        )
        get_target_property(_gvm_fmt_inc fmt INTERFACE_INCLUDE_DIRECTORIES)
        if(_gvm_fmt_inc)
            set_property(TARGET fmt APPEND PROPERTY INTERFACE_SYSTEM_INCLUDE_DIRECTORIES "${_gvm_fmt_inc}")
        endif()
        unset(_gvm_fmt_inc)
    endif()
endif()

if(GVM_RHI_ENABLE_LOGGING AND GVM_RHI_USE_SPDLOG_LOGGER)
    CPMAddPackage(
        NAME spdlog
        URL https://github.com/gabime/spdlog/archive/refs/tags/v1.15.3.tar.gz
        OPTIONS
            "SPDLOG_BUILD_SHARED OFF"
            "SPDLOG_BUILD_PIC ON"
            "SPDLOG_BUILD_EXAMPLE OFF"
            "SPDLOG_BUILD_EXAMPLE_HO OFF"
            "SPDLOG_BUILD_TESTS OFF"
            "SPDLOG_BUILD_TESTS_HO OFF"
            "SPDLOG_BUILD_BENCH OFF"
            "SPDLOG_BUILD_WARNINGS OFF"
            "SPDLOG_INSTALL OFF"
            "SPDLOG_FMT_EXTERNAL ON"
            "SPDLOG_NO_EXCEPTIONS ON"
    )
    if(TARGET spdlog)
        set_target_properties(spdlog PROPERTIES
            POSITION_INDEPENDENT_CODE ON
            CXX_VISIBILITY_PRESET hidden
            VISIBILITY_INLINES_HIDDEN ON
        )
    endif()
endif()

if(GVM_RHI_ENABLE_VULKAN)
    CPMAddPackage(
        NAME VulkanHeaders
        URL https://github.com/KhronosGroup/Vulkan-Headers/archive/refs/tags/vulkan-sdk-1.3.280.0.tar.gz
        FORCE YES
        OPTIONS
            "BUILD_TESTS OFF"
            "UPDATE_DEPS OFF"
    )

    CPMAddPackage(
        NAME volk
        URL https://github.com/zeux/volk/archive/refs/tags/1.4.304.tar.gz
        FORCE YES
        OPTIONS
            "VOLK_PULL_IN_VULKAN ON"
            "VOLK_INSTALL OFF"
            "VULKAN_HEADERS_INSTALL_DIR ${VulkanHeaders_SOURCE_DIR}"
    )

    CPMAddPackage(
        NAME VulkanMemoryAllocator
        URL https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator/archive/refs/tags/v3.1.0.tar.gz
        FORCE YES
        OPTIONS
            "VMA_BUILD_SAMPLES OFF"
            "VMA_BUILD_DOCUMENTATION OFF"
            "VMA_BUILD_HLSL OFF"
    )

    CPMAddPackage(
        NAME SPIRVReflect
        URL https://github.com/KhronosGroup/SPIRV-Reflect/archive/10b4f09a24d7ac1603071e767c089551dc6a3949.tar.gz
        FORCE YES
        OPTIONS
            "SPIRV_REFLECT_EXECUTABLE OFF"
            "SPIRV_REFLECT_STATIC_LIB ON"
            "SPIRV_REFLECT_BUILD_TESTS OFF"
            "SPIRV_REFLECT_INSTALL OFF"
    )
    if(TARGET volk)
        set_target_properties(volk PROPERTIES C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
    endif()
    if(TARGET spirv-reflect-static)
        set_target_properties(spirv-reflect-static PROPERTIES C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
    endif()
endif()

if((GVM_BUILD_SAMPLES OR (GVM_BUILD_TESTS AND GVM_BUILD_TESTS_RENDER)) AND NOT ANDROID AND NOT OHOS)

    # =========================================================
    # 4. SDL2 (窗口与输入)
    # =========================================================
    CPMAddPackage(
        NAME SDL2
        URL https://github.com/libsdl-org/SDL/archive/refs/tags/release-2.32.10.tar.gz
        OPTIONS
            "SDL_SHARED OFF"      # 【推荐】构建为静态库，避免处理 DLL 拷贝问题
            "SDL_STATIC ON"       # 强制开启静态库
            "SDL_TEST OFF"        # 关闭测试代码
            "SDL2_DISABLE_INSTALL ON" # 不安装到系统目录
            "BUILD_TESTING OFF"
    )

endif()

if(GVM_BUILD_SAMPLES)
    CPMAddPackage(
        NAME imgui
        URL https://github.com/ocornut/imgui/archive/refs/tags/v1.92.4.tar.gz
        DOWNLOAD_ONLY YES
    )
endif()

if(GVM_BUILD_SAMPLES AND GVM_BUILD_ADVANCED_SAMPLES)
    CPMAddPackage(
        NAME meshoptimizer
        URL https://github.com/zeux/meshoptimizer/archive/refs/tags/v1.1.1.tar.gz
        OPTIONS
            "MESHOPT_BUILD_DEMO OFF"
            "MESHOPT_BUILD_GLTFPACK OFF"
    )
    CPMAddPackage(
        NAME tinyobjloader
        URL https://github.com/tinyobjloader/tinyobjloader/archive/refs/tags/v1.0.7.tar.gz
        DOWNLOAD_ONLY YES
    )
endif()

if(GVM_ENABLE_UPSTREAM_MARL AND NOT TARGET marl::marl AND NOT TARGET marl)
    if(GVM_MARL_SOURCE_DIR AND EXISTS "${GVM_MARL_SOURCE_DIR}/CMakeLists.txt")
        set(MARL_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
        set(MARL_BUILD_TESTS OFF CACHE BOOL "" FORCE)
        set(MARL_BUILD_BENCHMARKS OFF CACHE BOOL "" FORCE)
        set(MARL_INSTALL OFF CACHE BOOL "" FORCE)
        add_subdirectory("${GVM_MARL_SOURCE_DIR}" "${CMAKE_BINARY_DIR}/_deps/marl-local-build" EXCLUDE_FROM_ALL)
    else()
        CPMAddPackage(
            NAME marl
            URL https://github.com/google/marl/archive/b8406ab0a82524170ead6dd6c371b579bbc28b3e.tar.gz
            FORCE YES
            OPTIONS
                "MARL_BUILD_EXAMPLES OFF"
                "MARL_BUILD_TESTS OFF"
                "MARL_BUILD_BENCHMARKS OFF"
                "MARL_INSTALL OFF"
                "MARL_IS_SUBPROJECT ON"
        )
    endif()
    if(OHOS AND TARGET marl)
        target_compile_options(marl PRIVATE
            "$<$<COMPILE_LANGUAGE:CXX>:-include>"
            "$<$<COMPILE_LANGUAGE:CXX>:${CMAKE_CURRENT_LIST_DIR}/ohos/MarlOhosCompat.h>"
        )
    endif()
    if(TARGET marl AND NOT TARGET marl::marl)
        add_library(marl::marl ALIAS marl)
    endif()
endif()

if(COMMAND gvm_apply_target_sanitizers)
    foreach(_gvm_sanitized_dep IN ITEMS EASTL fmt spdlog gtest gtest_main volk spirv-reflect-static marl SDL2-static SDL2main)
        gvm_apply_target_sanitizers("${_gvm_sanitized_dep}")
    endforeach()
    unset(_gvm_sanitized_dep)
endif()
