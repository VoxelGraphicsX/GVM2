cmake_minimum_required(VERSION 3.22.0)
set(CMAKE_CXX_STANDARD 20)
include(GNUInstallDirs)
find_package(Threads REQUIRED)

#add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../third_party/EASTL_Helper ${CMAKE_CURRENT_BINARY_DIR}/EASTL_Helper)
add_library(GVMCore SHARED)
add_library(GVM::Core ALIAS GVMCore)
target_compile_features(GVMCore PUBLIC cxx_std_20)
target_compile_options(GVMCore PRIVATE
    "$<$<AND:$<COMPILE_LANGUAGE:CXX>,$<NOT:$<CXX_COMPILER_ID:MSVC>>>:-fno-exceptions>"
)
target_sources(
    GVMCore
    PRIVATE
        Private/GDeviceProxy.cpp
        Private/GObject.cpp
        Private/GQueue.cpp
        Private/GRenderBufferComponent.cpp
        Private/GRenderComponent.cpp
        Private/GRenderComponentBatchedCopyCommand.cpp
        Private/GRenderSet.cpp
        Private/GRenderSetCommandEncoder.cpp
        Private/GRenderTextureComponent.cpp
        Private/GResource.cpp
        Private/GShader.cpp
        Private/GStagingLinearAllocator.cpp
        Private/GSync.cpp
        Public/ExecutorTask.cpp
        Public/ITaskExecutor.cpp
        Public/ThreadExecutor.cpp
        Public/Task.cpp
        Public/TaskGraph.cpp
        Public/TaskRuntime.cpp
        Public/Execution.cpp
        Private/TaskGraphDefinition.cpp
        Private/TaskExecutionState.cpp
        Private/TaskRuntimeState.cpp
        Private/PassResourceAccess.cpp
        Private/PassSchedule.cpp
        Private/PassWeightProfiler.cpp
        Private/GraphDevice.cpp
        Private/GpuGraphExecution.cpp
        Private/RenderSetViewData.cpp
        Public/RenderNode.cpp
        Public/RenderSetView.cpp
)
set_target_properties(GVMCore PROPERTIES
    EXPORT_NAME Core
    C_VISIBILITY_PRESET hidden
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)
target_compile_definitions(GVMCore PRIVATE GVM_CORE_EXPORTS=1)
if(GVM_BUILD_TESTS)
    target_compile_definitions(GVMCore PRIVATE GVM_ENABLE_TEST_EXPORTS=1)
endif()
if(NOT ANDROID AND NOT OHOS AND NOT IOS)
    set_target_properties(GVMCore PROPERTIES
        VERSION ${PROJECT_VERSION}
        SOVERSION ${PROJECT_VERSION_MAJOR}
    )
endif()
if(APPLE)
    set_target_properties(GVMCore PROPERTIES INSTALL_RPATH "@loader_path")
elseif(WIN32)
    set_target_properties(GVMCore PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
    )
elseif(UNIX AND NOT ANDROID AND NOT OHOS)
    set_target_properties(GVMCore PROPERTIES INSTALL_RPATH "$ORIGIN")
endif()

target_include_directories(GVMCore
    PUBLIC
        "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/..>"
        "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/../third_party>"
        "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
        "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/third_party>"
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/../
)

target_link_libraries(GVMCore PRIVATE Threads::Threads)
target_link_libraries(GVMCore PUBLIC EASTL_Helper GVMLoggingSupport GVMRHI)

if(TARGET marl::marl OR TARGET marl)
    add_library(GVMMarlExecutor INTERFACE)
    add_library(GVM::MarlExecutor ALIAS GVMMarlExecutor)
    target_compile_features(GVMMarlExecutor INTERFACE cxx_std_20)
    if(TARGET marl::marl)
        target_link_libraries(GVMMarlExecutor INTERFACE GVMCore marl::marl)
    else()
        target_link_libraries(GVMMarlExecutor INTERFACE GVMCore marl)
    endif()
endif()
