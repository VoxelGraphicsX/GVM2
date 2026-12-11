include_guard(GLOBAL)

include("${CMAKE_CURRENT_LIST_DIR}/../CPM.cmake")

function(uglc_configure_dependencies)
    message(STATUS "UGLC UGLIR JSON dump dependency: nlohmann/json v3.12.0")
    CPMAddPackage(
        NAME nlohmann_json
        URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
        OPTIONS
            "JSON_BuildTests OFF"
            "JSON_Install OFF"
    )

    if(TARGET nlohmann_json::nlohmann_json)
        set(_uglc_nlohmann_json_target nlohmann_json::nlohmann_json)
    elseif(TARGET nlohmann_json)
        set(_uglc_nlohmann_json_target nlohmann_json)
    else()
        message(FATAL_ERROR "UGLC expected a nlohmann_json target after resolving nlohmann/json v3.12.0 through CPM.")
    endif()

    message(STATUS "UGLC UGLIR SPIR-V dependency: SPIRV-Headers vulkan-sdk-1.4.304.0")
    CPMAddPackage(
        NAME SPIRV-Headers
        URL https://github.com/KhronosGroup/SPIRV-Headers/archive/refs/tags/vulkan-sdk-1.4.304.0.tar.gz
        OPTIONS
            "SPIRV_HEADERS_ENABLE_TESTS OFF"
            "SPIRV_HEADERS_ENABLE_INSTALL OFF"
    )

    if(TARGET SPIRV-Headers::SPIRV-Headers)
        set(_uglc_spirv_headers_target SPIRV-Headers::SPIRV-Headers)
    elseif(TARGET SPIRV-Headers)
        set(_uglc_spirv_headers_target SPIRV-Headers)
    else()
        message(FATAL_ERROR "UGLC expected a SPIRV-Headers target after resolving SPIRV-Headers vulkan-sdk-1.4.304.0 through CPM.")
    endif()

    if(NOT DEFINED SPIRV-Headers_SOURCE_DIR OR SPIRV-Headers_SOURCE_DIR STREQUAL "")
        message(FATAL_ERROR "UGLC expected CPM to expose SPIRV-Headers_SOURCE_DIR.")
    endif()
    set(SPIRV_HEADER_INCLUDE_DIR "${SPIRV-Headers_SOURCE_DIR}/include" CACHE PATH "SPIRV-Tools grammar and header include directory." FORCE)

    message(STATUS "UGLC UGLIR SPIR-V dependency: SPIRV-Tools vulkan-sdk-1.4.304.0")
    CPMAddPackage(
        NAME SPIRV-Tools
        URL https://github.com/KhronosGroup/SPIRV-Tools/archive/refs/tags/vulkan-sdk-1.4.304.0.tar.gz
        OPTIONS
            "SPIRV_SKIP_EXECUTABLES ON"
            "SPIRV_SKIP_TESTS ON"
            "SPIRV_TOOLS_BUILD_STATIC ON"
            "SKIP_SPIRV_TOOLS_INSTALL ON"
            "SPIRV_WERROR OFF"
            "SPIRV_WARN_EVERYTHING OFF"
    )

    if(TARGET SPIRV-Tools-static)
        set(_uglc_spirv_tools_target SPIRV-Tools-static)
    elseif(TARGET SPIRV-Tools)
        set(_uglc_spirv_tools_target SPIRV-Tools)
    else()
        message(FATAL_ERROR "UGLC expected a SPIRV-Tools target after resolving SPIRV-Tools vulkan-sdk-1.4.304.0 through CPM.")
    endif()

    if(TARGET SPIRV-Tools-opt)
        set(_uglc_spirv_tools_opt_target SPIRV-Tools-opt)
    else()
        message(FATAL_ERROR "UGLC expected a SPIRV-Tools-opt target after resolving SPIRV-Tools vulkan-sdk-1.4.304.0 through CPM.")
    endif()

    set(UGLC_NLOHMANN_JSON_TARGET "${_uglc_nlohmann_json_target}" PARENT_SCOPE)
    set(UGLC_SPIRV_HEADERS_TARGET "${_uglc_spirv_headers_target}" PARENT_SCOPE)
    set(UGLC_SPIRV_TOOLS_TARGET "${_uglc_spirv_tools_target}" PARENT_SCOPE)
    set(UGLC_SPIRV_TOOLS_OPT_TARGET "${_uglc_spirv_tools_opt_target}" PARENT_SCOPE)
endfunction()
