include("${CMAKE_CURRENT_LIST_DIR}/UGLCMetalCompiler.cmake")

function(UGLCOMPILE_LINTER TARGET_NAME SRC_FILE OUTPUT_PATH)
    file(TO_CMAKE_PATH "${SRC_FILE}" _UGL_LINTER_SRC_FILE)
    set(UGLTempMainPath "${OUTPUT_PATH}/UGLTemp/${TARGET_NAME}.cpp")
    file(MAKE_DIRECTORY "${OUTPUT_PATH}/UGLTemp")
    file(WRITE "${UGLTempMainPath}" "#include \"${_UGL_LINTER_SRC_FILE}\"\n")
    add_library(${TARGET_NAME} OBJECT ${UGLTempMainPath})
endfunction()

function(UGLCOMPILE_GENERATED_HEADERS GENERATED_TARGET SRC_FILE OUTPUT_PATH UGL_COMPILER)
    set(options)
    set(oneValueArgs)
    set(multiValueArgs INCLUDE_DIRS DSL_DIRS UGLC_ARGS)
    cmake_parse_arguments(UGLC "${options}" "${oneValueArgs}" "${multiValueArgs}" ${ARGN})

    # `INCLUDE_DIRS` drives Clang parsing and dependency tracking.
    # `DSL_DIRS` precisely controls which headers UGLC may flatten into the
    # generated single-header output.
    get_filename_component(_UGLC_SOURCE_DIR "${SRC_FILE}" DIRECTORY)
    set(_UGLC_INCLUDE_DIRS ${UGLC_COMMON_INCLUDE_DIRS} ${UGLC_INCLUDE_DIRS} ${UGLC_UNPARSED_ARGUMENTS})
    set(_UGLC_DSL_DIRS ${UGLC_DSL_DIRS} "${_UGLC_SOURCE_DIR}")
    list(REMOVE_DUPLICATES _UGLC_INCLUDE_DIRS)
    list(REMOVE_DUPLICATES _UGLC_DSL_DIRS)
    set(_INCLUDE_DIRS_CMD "")
    set(_DSL_DIRS_CMD "")
    foreach(_dir IN LISTS _UGLC_INCLUDE_DIRS)
        list(APPEND _INCLUDE_DIRS_CMD  "-I${_dir}")
    endforeach()
    foreach(_dir IN LISTS _UGLC_DSL_DIRS)
        list(APPEND _DSL_DIRS_CMD "--dsl-dir" "${_dir}")
    endforeach()

    # Track only project DSL roots and user-supplied include dirs; skip immutable SDK/third-party trees (EASTL/EABase).
    set(_UGLC_WATCH_DIRS ${UGLC_INCLUDE_DIRS} ${UGLC_UNPARSED_ARGUMENTS} ${_UGLC_DSL_DIRS})
    list(REMOVE_DUPLICATES _UGLC_WATCH_DIRS)
    set(UGL_DEP_HEADERS "")
    foreach(dir IN LISTS _UGLC_WATCH_DIRS)
        if(IS_DIRECTORY "${dir}")
            file(GLOB_RECURSE _one_dir_headers
                CONFIGURE_DEPENDS
                "${dir}/*.h"
                "${dir}/*.hpp"
            )
            list(APPEND UGL_DEP_HEADERS ${_one_dir_headers})
        endif()
    endforeach()

    list(REMOVE_DUPLICATES UGL_DEP_HEADERS)

    file(MAKE_DIRECTORY "${OUTPUT_PATH}")
    set(_UGLC_PRIMARY_OUTPUT "${OUTPUT_PATH}/generate_result.hpp")
    set(_UGLC_EXPORTS_OUTPUT "${OUTPUT_PATH}/exports.hpp")

    set(UGL_COMPILER_COMMAND "${UGL_COMPILER}")
    set(UGL_COMPILER_DEPENDS "")
    if(TARGET "${UGL_COMPILER}")
        set(UGL_COMPILER_COMMAND "$<TARGET_FILE:${UGL_COMPILER}>")
        set(UGL_COMPILER_DEPENDS "${UGL_COMPILER}")
    elseif(UGL_COMPILER AND EXISTS "${UGL_COMPILER}")
        set(UGL_COMPILER_DEPENDS "${UGL_COMPILER}")
    else()
        message(FATAL_ERROR "UGLCOMPILE_GENERATED_HEADERS(${GENERATED_TARGET}) requires a valid UGLC target or executable path, got: ${UGL_COMPILER}")
    endif()

    set(_UGLC_RESOURCE_DIR_CMD "")
    if(DEFINED GVM_UGLC_RESOURCE_DIR AND NOT GVM_UGLC_RESOURCE_DIR STREQUAL "")
        list(APPEND _UGLC_RESOURCE_DIR_CMD "--resource-dir" "${GVM_UGLC_RESOURCE_DIR}")
    elseif(NOT TARGET "${UGL_COMPILER}" AND EXISTS "${UGL_COMPILER}")
        get_filename_component(_UGLC_EXEC_DIR "${UGL_COMPILER}" DIRECTORY)
        file(GLOB _UGLC_SIBLING_RES_DIRS LIST_DIRECTORIES true "${_UGLC_EXEC_DIR}/../lib/clang/*")
        foreach(_UGLC_RES_CANDIDATE IN LISTS _UGLC_SIBLING_RES_DIRS)
            if(EXISTS "${_UGLC_RES_CANDIDATE}/include")
                list(APPEND _UGLC_RESOURCE_DIR_CMD "--resource-dir" "${_UGLC_RES_CANDIDATE}")
                break()
            endif()
        endforeach()
    endif()

    if(GVM_UGLC_EMBED_METALLIB)
        if(GVM_METAL_COMPILER AND EXISTS "${GVM_METAL_COMPILER}")
            set(_UGLC_METAL_CMD --emit-metallib on --metal-compiler "${GVM_METAL_COMPILER}" --metal-target "${GVM_METAL_TARGET}")
            list(APPEND UGL_COMPILER_DEPENDS "${GVM_METAL_COMPILER}")
        elseif(CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin")
            if(DEFINED _GVM_DARWIN_METAL_TOOLCHAIN_OK AND NOT _GVM_DARWIN_METAL_TOOLCHAIN_OK)
                message(FATAL_ERROR "Embedded metallib generation cannot run: ${_GVM_DARWIN_METAL_TOOLCHAIN_ERROR}")
            endif()
            set(_UGLC_METAL_CMD --emit-metallib on --metal-target "${GVM_METAL_TARGET}")
        else()
            message(FATAL_ERROR "Embedded metallib requires Apple Metal tools. Set GVM_METAL_COMPILER or explicitly disable GVM_UGLC_EMBED_METALLIB for source-only tooling.")
        endif()
    else()
        set(_UGLC_METAL_CMD --emit-metallib off)
    endif()

    add_custom_command(
        OUTPUT
            "${_UGLC_PRIMARY_OUTPUT}"
            "${_UGLC_EXPORTS_OUTPUT}"
        BYPRODUCTS
            "${OUTPUT_PATH}/dsl_single_header.hpp"
            "${OUTPUT_PATH}/shader-compilation.json"
        COMMAND "${UGL_COMPILER_COMMAND}"
            -s "${SRC_FILE}"
            -o "${OUTPUT_PATH}"
            ${_UGLC_RESOURCE_DIR_CMD}
            ${_UGLC_METAL_CMD}
            ${_DSL_DIRS_CMD}
            ${UGLC_UGLC_ARGS}
            ${_INCLUDE_DIRS_CMD}
        DEPENDS
            ${UGL_COMPILER_DEPENDS}
            "${SRC_FILE}"
            ${UGL_DEP_HEADERS}
        COMMENT "Running UGLC compiler on ${SRC_FILE}"
        VERBATIM
    )

    add_custom_target("${GENERATED_TARGET}" DEPENDS "${_UGLC_PRIMARY_OUTPUT}" "${_UGLC_EXPORTS_OUTPUT}")
endfunction()

function(UGLCOMPILE TARGET_NAME SRC_FILE OUTPUT_PATH UGL_COMPILER)
    target_compile_definitions(${TARGET_NAME} PRIVATE DISABLE_UGL GLM_ENABLE_EXPERIMENTAL)
    target_include_directories(${TARGET_NAME} PRIVATE "${OUTPUT_PATH}")
    get_filename_component(_UGLC_OUTPUT_PARENT_DIR "${OUTPUT_PATH}" DIRECTORY)
    target_include_directories(${TARGET_NAME} PRIVATE "${_UGLC_OUTPUT_PARENT_DIR}")

    set(GENERATED_TARGET "${TARGET_NAME}_UGLCodeGen")
    UGLCOMPILE_GENERATED_HEADERS("${GENERATED_TARGET}" "${SRC_FILE}" "${OUTPUT_PATH}" "${UGL_COMPILER}" ${ARGN})
    # 让 ${TARGET_NAME} 依赖这个自定义目标
    add_dependencies("${TARGET_NAME}" "${GENERATED_TARGET}")
endfunction()
