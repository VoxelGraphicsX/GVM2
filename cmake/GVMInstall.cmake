include(CMakePackageConfigHelpers)

get_filename_component(GVM_INSTALL_PROJECT_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(GVM_INSTALL_CMAKE_DIR "${CMAKE_INSTALL_LIBDIR}/cmake/GVM")

set(_gvm_install_targets
    GVM
    GVMRHI
    GVMCore
    GVMUGLHeaders
    EASTL_Helper
    GVMLoggingSupport
)
set(GVM_INSTALL_UGLC OFF)
if(GVM_BUILD_UGLC AND TARGET UGLC)
    list(APPEND _gvm_install_targets UGLC)
    set(GVM_INSTALL_UGLC ON)
endif()

install(
    TARGETS ${_gvm_install_targets}
    EXPORT GVMTargets
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
unset(_gvm_install_targets)

if(GVM_INSTALL_UGLC)
    if(DEFINED GVM_UGLC_RESOURCE_DIR AND EXISTS "${GVM_UGLC_RESOURCE_DIR}")
        install(
            DIRECTORY "${GVM_UGLC_RESOURCE_DIR}"
            DESTINATION "${CMAKE_INSTALL_LIBDIR}/clang"
        )
    endif()
    if(APPLE AND DEFINED UGLC_LLVM_CLANG_CPP_LIBRARY AND EXISTS "${UGLC_LLVM_CLANG_CPP_LIBRARY}")
        install(
            PROGRAMS "${UGLC_LLVM_CLANG_CPP_LIBRARY}"
            DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        )
    elseif(UNIX AND NOT APPLE AND DEFINED GVM_UGLC_LLVM_ROOT AND EXISTS "${GVM_UGLC_LLVM_ROOT}/lib")
        file(GLOB _gvm_uglc_linux_runtime_libs
            "${GVM_UGLC_LLVM_ROOT}/lib/libclang-cpp.so*"
            "${GVM_UGLC_LLVM_ROOT}/lib/libLLVM*.so*"
            "${GVM_UGLC_LLVM_ROOT}/lib/libc++.so.*"
            "${GVM_UGLC_LLVM_ROOT}/lib/libc++abi.so.*"
            "${GVM_UGLC_LLVM_ROOT}/lib/libunwind.so.*"
            "${GVM_UGLC_LLVM_ROOT}/lib/*/libc++.so.*"
            "${GVM_UGLC_LLVM_ROOT}/lib/*/libc++abi.so.*"
            "${GVM_UGLC_LLVM_ROOT}/lib/*/libunwind.so.*"
        )
        if(_gvm_uglc_linux_runtime_libs)
            install(
                PROGRAMS ${_gvm_uglc_linux_runtime_libs}
                DESTINATION "${CMAKE_INSTALL_LIBDIR}"
            )
        endif()
        unset(_gvm_uglc_linux_runtime_libs)
    endif()
endif()

install(
    FILES
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/GVMRHI/GVMRHI.hpp"
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/GVMRHI/GVMAssert.hpp"
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/GVMRHI/GVMExport.hpp"
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/GVMRHI/GVMVersion.hpp"
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/GVMRHI/Submission.hpp"
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/GVMRHI/GVMLogging.hpp"
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/GVMRHI/GVMCpuProbe.hpp"
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/GVMRHI"
)

install(
    FILES
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/GVMPlugin/imgui_impl_GVM.h"
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/GVMPlugin/imgui_impl_GVM.cpp"
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/GVMPlugin/imconfig_GVM.h"
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/GVMPlugin/ImGui_ImplGVM_VulkanShaders.hpp"
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/GVMPlugin"
)

install(
    FILES
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/GVMCore/GVMCore.Public.hpp"
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/GVMCore"
)

install(
    DIRECTORY "${GVM_INSTALL_PROJECT_ROOT}/GVM/GVMCore/Public/"
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/GVMCore/Public"
    FILES_MATCHING
        PATTERN "*.h"
        PATTERN "*.hpp"
)

# Generated host code depends on these runtime definitions and their header closure.
install(
    FILES
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/GVMCore/Private/GDeviceProxy.hpp"
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/GVMCore/Private/GGPUVector.hpp"
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/GVMCore/Private/GMath.hpp"
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/GVMCore/Private/GObject.hpp"
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/GVMCore/Private/GProgressiveData.hpp"
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/GVMCore/Private/GQueue.hpp"
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/GVMCore/Private/GReadback.hpp"
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/GVMCore/Private/GRenderBufferComponent.hpp"
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/GVMCore/Private/GRenderComponent.hpp"
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/GVMCore/Private/GRenderComponentBatchedCopyCommand.hpp"
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/GVMCore/Private/GRenderEntity.hpp"
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/GVMCore/Private/GRenderSet.hpp"
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/GVMCore/Private/GRenderSetCommandEncoder.hpp"
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/GVMCore/Private/GRenderSetInternalCommand.hpp"
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/GVMCore/Private/GRenderTextureComponent.hpp"
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/GVMCore/Private/GResource.hpp"
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/GVMCore/Private/GShader.hpp"
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/GVMCore/Private/GShaderHalf.hpp"
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/GVMCore/Private/GStagingLinearAllocator.hpp"
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/GVMCore/Private/GSync.hpp"
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/GVMCore/Private/GVMCore.Private.hpp"
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/GVMCore/Private/TaskGraphDefinition.hpp"
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/GVMCore/Private/PassResourceAccess.hpp"
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/GVMCore/Private/GraphPass.hpp"
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/GVMCore/Private/RenderSetViewData.hpp"
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/GVMCore/Private"
)

install(
    DIRECTORY "${GVM_INSTALL_PROJECT_ROOT}/GVM/UGLHeaders/"
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/UGLHeaders"
    FILES_MATCHING
        PATTERN "*.h"
        PATTERN "*.hpp"
)

install(
    DIRECTORY "${GVM_INSTALL_PROJECT_ROOT}/GVM/third_party/EASTL_Helper/EASTL/"
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/third_party/EASTL_Helper/EASTL"
    FILES_MATCHING
        PATTERN "*.h"
        PATTERN "*.hpp"
)

install(
    DIRECTORY
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/third_party/GVMSTL"
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/third_party/defer"
        "${GVM_INSTALL_PROJECT_ROOT}/GVM/third_party/xGEFoundation"
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/third_party"
    FILES_MATCHING
        PATTERN "*.h"
        PATTERN "*.hpp"
)

install(
    EXPORT GVMTargets
    NAMESPACE GVM::
    DESTINATION "${GVM_INSTALL_CMAKE_DIR}"
)

# Bundle pinned shared dependency headers and prebuilt archives so installed SDKs work fully offline.
if(NOT TARGET EASTL OR NOT DEFINED EABase_SOURCE_DIR OR NOT DEFINED EASTL_SOURCE_DIR OR NOT DEFINED glm_SOURCE_DIR)
    message(FATAL_ERROR "GVM_INSTALL=ON requires GVM's bundled EABase, EASTL, and GLM dependencies.")
endif()
set(GVM_BUNDLED_EASTL_LIB_NAME "${CMAKE_STATIC_LIBRARY_PREFIX}GVM_EASTL${CMAKE_STATIC_LIBRARY_SUFFIX}")
set(GVM_BUNDLED_FMT_LIB_NAME "")

install(
    DIRECTORY "${EABase_SOURCE_DIR}/include/Common/"
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/GVMDeps/EABase"
    FILES_MATCHING
        PATTERN "*.h"
        PATTERN "*.hpp"
)
install(
    DIRECTORY "${EASTL_SOURCE_DIR}/include/"
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/GVMDeps/EASTL"
    FILES_MATCHING
        PATTERN "*.h"
        PATTERN "*.hpp"
)
install(
    DIRECTORY "${glm_SOURCE_DIR}/glm/"
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/GVMDeps/glm/glm"
    FILES_MATCHING
        PATTERN "*.h"
        PATTERN "*.hpp"
        PATTERN "*.inl"
)
install(
    FILES "$<TARGET_FILE:EASTL>"
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/GVMDeps"
    RENAME "${GVM_BUNDLED_EASTL_LIB_NAME}"
)

if(GVM_RHI_ENABLE_LOGGING)
    if(NOT TARGET fmt OR NOT DEFINED fmt_SOURCE_DIR OR NOT EXISTS "${fmt_SOURCE_DIR}/include")
        message(FATAL_ERROR "GVM_INSTALL=ON with GVM_RHI_ENABLE_LOGGING=ON requires GVM's bundled fmt target so the installed SDK remains self-contained.")
    endif()
    set(GVM_BUNDLED_FMT_LIB_NAME "${CMAKE_STATIC_LIBRARY_PREFIX}GVM_fmt${CMAKE_STATIC_LIBRARY_SUFFIX}")
    install(
        DIRECTORY "${fmt_SOURCE_DIR}/include/"
        DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/GVMDeps/fmt"
        FILES_MATCHING
            PATTERN "*.h"
            PATTERN "*.hpp"
            PATTERN "*.inl"
    )
    install(
        FILES "$<TARGET_FILE:fmt>"
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/GVMDeps"
        RENAME "${GVM_BUNDLED_FMT_LIB_NAME}"
    )
endif()

configure_package_config_file(
    "${GVM_INSTALL_PROJECT_ROOT}/cmake/GVMConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/GVMConfig.cmake"
    INSTALL_DESTINATION "${GVM_INSTALL_CMAKE_DIR}"
)

configure_file(
    "${GVM_INSTALL_PROJECT_ROOT}/cmake/GVMPackageDependencies.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/GVMPackageDependencies.cmake"
    @ONLY
)

write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/GVMConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMinorVersion
)

install(
    FILES
        "${CMAKE_CURRENT_BINARY_DIR}/GVMConfig.cmake"
        "${CMAKE_CURRENT_BINARY_DIR}/GVMConfigVersion.cmake"
        "${CMAKE_CURRENT_BINARY_DIR}/GVMPackageDependencies.cmake"
        "${GVM_INSTALL_PROJECT_ROOT}/cmake/UGLC/UGLCompile.cmake"
        "${GVM_INSTALL_PROJECT_ROOT}/cmake/UGLC/UGLCMetalCompiler.cmake"
    DESTINATION "${GVM_INSTALL_CMAKE_DIR}"
)

# Ship the required attribution alongside both source and binary distributions.
install(
    FILES
        "${GVM_INSTALL_PROJECT_ROOT}/LICENSE"
        "${GVM_INSTALL_PROJECT_ROOT}/NOTICE"
        "${GVM_INSTALL_PROJECT_ROOT}/THIRD_PARTY_NOTICES.md"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/licenses/GVM"
)
install(
    DIRECTORY "${GVM_INSTALL_PROJECT_ROOT}/licenses/"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/licenses/GVM/licenses"
)

# Shared dependency configuration must travel with the installed provider.
install(DIRECTORY "${GVM_INSTALL_PROJECT_ROOT}/cmake/dependencies/"
    DESTINATION "${GVM_INSTALL_CMAKE_DIR}/dependencies")
