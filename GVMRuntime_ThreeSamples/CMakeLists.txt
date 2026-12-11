if(NOT GVM_BUILD_SAMPLES)
    message(FATAL_ERROR "GVM_BUILD_THREE_SAMPLES requires GVM_BUILD_SAMPLES=ON.")
endif()
if(NOT GVM_BUILD_SAMPLE_DESKTOP_BINARIES)
    message(FATAL_ERROR
        "GVM_BUILD_THREE_SAMPLES currently requires GVM_BUILD_SAMPLE_DESKTOP_BINARIES=ON "
        "because Phase 1 validates windowed Metal and Vulkan hosts.")
endif()
if(NOT GVM_RHI_ENABLE_VULKAN)
    message(FATAL_ERROR
        "GVM_BUILD_THREE_SAMPLES requires GVM_RHI_ENABLE_VULKAN=ON for the Phase 1 backend matrix.")
endif()

CPMAddPackage(
    NAME nlohmann_json
    URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
    OPTIONS
        "JSON_BuildTests OFF"
        "JSON_Install OFF")

CPMAddPackage(
    NAME draco
    URL https://github.com/google/draco/archive/refs/tags/1.5.7.tar.gz
    EXCLUDE_FROM_ALL YES
    OPTIONS
        "DRACO_BUILD_TESTS OFF"
        "DRACO_BUILD_TOOLS OFF"
        "DRACO_JS_GLUE OFF"
        "DRACO_UNITY_PLUGIN OFF")

CPMAddPackage(
    NAME pugixml
    URL https://github.com/zeux/pugixml/releases/download/v1.15/pugixml-1.15.tar.gz
    EXCLUDE_FROM_ALL YES
    OPTIONS
        "PUGIXML_BUILD_TESTS OFF"
        "PUGIXML_INSTALL OFF")

set(GVM_THREE_SAMPLE_SOURCE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")

add_library(GVMThreeCompat STATIC
    ThreeCompat/Math.cpp
    ThreeCompat/Object3D.cpp
        ThreeCompat/Camera.cpp
        ThreeCompat/CurveExtras.cpp
    ThreeCompat/DeterministicRandom.cpp
    ThreeCompat/InstanceSampleGeometry.cpp
    ThreeCompat/EdgeSplitGeometry.cpp
    ThreeCompat/Nurbs.cpp
        ThreeCompat/ParametricMesh.cpp
        ThreeCompat/TubeMesh.cpp
    ThreeCompat/SceneRenderPlan.cpp
    ThreeCompat/SampleAssetDecoders.cpp)
target_link_libraries(GVMThreeCompat
    PRIVATE EASTL
    PUBLIC glm::glm EASTL_Helper nlohmann_json::nlohmann_json)
if(APPLE)
    # GifImageDecoder uses Apple's libcompression for PNG inflate.  Keep the
    # dependency on the shared ThreeCompat interface so every sample that
    # embeds the decoder links consistently in both generated pipelines.
    target_link_libraries(GVMThreeCompat PUBLIC compression)
endif()
target_include_directories(GVMThreeCompat
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/ThreeCompat")

add_library(GVMThreeColladaAsset STATIC
    Fixtures/ColladaAsset/ColladaAsset.cpp)
target_link_libraries(GVMThreeColladaAsset
    PRIVATE EASTL
    PUBLIC glm::glm EASTL_Helper pugixml::pugixml)
target_include_directories(GVMThreeColladaAsset PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/ColladaAsset")

add_executable(GVMThreeColladaAssetTests EXCLUDE_FROM_ALL
    Fixtures/ColladaAsset/ColladaAssetTests.cpp)
target_link_libraries(GVMThreeColladaAssetTests PRIVATE
    GVMThreeColladaAsset)
target_compile_definitions(GVMThreeColladaAssetTests PRIVATE
    GVM_THREE_COLLADA_ASSET_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/../build/three-r185-lock-upstream/examples")

add_executable(GVMThreeSampleAssetDecoderTests EXCLUDE_FROM_ALL
    ThreeCompat/SampleAssetDecodersTests.cpp
    Fixtures/WebglGeometries/WebglGeometriesBundle.cpp)
target_link_libraries(GVMThreeSampleAssetDecoderTests PRIVATE GVMThreeCompat)
target_include_directories(GVMThreeSampleAssetDecoderTests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGeometries")
target_compile_definitions(GVMThreeSampleAssetDecoderTests PRIVATE
    GVM_THREE_SAMPLE_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}")

add_executable(GVMThreeKtx1DecoderTests EXCLUDE_FROM_ALL
    Fixtures/Phase1TextureCases/GifImageDecoder.cpp
    Fixtures/Phase1TextureCases/Ktx1ImageDecoder.cpp
    Fixtures/Phase1TextureCases/ThirdParty/PowerVr/PvrTextureDecompressor.cpp
    Fixtures/Phase1TextureCases/Ktx1ImageDecoderTests.cpp)
target_link_libraries(GVMThreeKtx1DecoderTests PRIVATE
    GVMThreeCompat
    "-framework CoreFoundation"
    "-framework ImageIO"
    "-framework CoreGraphics"
    "-lcompression")
target_include_directories(GVMThreeKtx1DecoderTests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases")
target_compile_definitions(GVMThreeKtx1DecoderTests PRIVATE
    GVM_THREE_KTX1_ASSET_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/../build/three-r185-lock-upstream/examples")

add_executable(GVMThreePvrDecoderTests EXCLUDE_FROM_ALL
    Fixtures/Phase1TextureCases/PvrImageDecoder.cpp
    Fixtures/Phase1TextureCases/ThirdParty/PowerVr/PvrTextureDecompressor.cpp
    Fixtures/Phase1TextureCases/PvrImageDecoderTests.cpp)
target_link_libraries(GVMThreePvrDecoderTests PRIVATE GVMThreeCompat)
target_include_directories(GVMThreePvrDecoderTests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases")
target_compile_definitions(GVMThreePvrDecoderTests PRIVATE
    GVM_THREE_PVR_ASSET_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/../build/three-r185-lock-upstream/examples")

add_executable(GVMThreeDdsDecoderTests EXCLUDE_FROM_ALL
    Fixtures/Phase1TextureCases/DdsImageDecoder.cpp
    Fixtures/Phase1TextureCases/DdsImageDecoderTests.cpp
    Fixtures/Phase1TextureCases/GifImageDecoder.cpp
    Fixtures/Phase1TextureCases/Ktx1ImageDecoder.cpp
    Fixtures/Phase1TextureCases/ThirdParty/PowerVr/PvrTextureDecompressor.cpp)
target_link_libraries(GVMThreeDdsDecoderTests PRIVATE
    GVMThreeCompat
    "-framework CoreFoundation"
    "-framework ImageIO"
    "-framework CoreGraphics"
    "-lcompression")
target_include_directories(GVMThreeDdsDecoderTests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases")
target_compile_definitions(GVMThreeDdsDecoderTests PRIVATE
    GVM_THREE_DDS_ASSET_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/../build/three-r185-lock-upstream/examples")

add_executable(GVMThreeHorseGlbAssetTests EXCLUDE_FROM_ALL
    Fixtures/HorseGlb/HorseGlbAsset.cpp
    Fixtures/HorseGlb/HorseGlbAssetTests.cpp)
target_link_libraries(GVMThreeHorseGlbAssetTests PRIVATE GVMThreeCompat)
target_include_directories(GVMThreeHorseGlbAssetTests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/HorseGlb")
target_compile_definitions(GVMThreeHorseGlbAssetTests PRIVATE
    GVM_THREE_HORSE_ASSET_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/../build/three-r185-lock-upstream/examples")

add_executable(GVMThreeMichelleGlbAssetTests EXCLUDE_FROM_ALL
    Fixtures/MichelleGlb/MichelleGlbAsset.cpp
    Fixtures/MichelleGlb/MichelleGlbAssetTests.cpp
    Fixtures/Phase1TextureCases/GifImageDecoder.cpp)
target_link_libraries(GVMThreeMichelleGlbAssetTests PRIVATE
    GVMThreeCompat
    "-framework CoreFoundation"
    "-framework ImageIO"
    "-framework CoreGraphics"
    "-lcompression")
target_include_directories(GVMThreeMichelleGlbAssetTests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MichelleGlb"
    "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases")
target_compile_definitions(GVMThreeMichelleGlbAssetTests PRIVATE
    GVM_THREE_MICHELLE_ASSET_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/../build/three-r185-lock-upstream/examples")

add_executable(GVMThreeStlAssetTests EXCLUDE_FROM_ALL
    Fixtures/StlAsset/StlAsset.cpp
    Fixtures/StlAsset/StlAssetTests.cpp)
target_link_libraries(GVMThreeStlAssetTests PRIVATE
    GVMThreeCompat
    "-framework CoreFoundation")
target_include_directories(GVMThreeStlAssetTests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/StlAsset")
target_compile_definitions(GVMThreeStlAssetTests PRIVATE
    GVM_THREE_STL_ASSET_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/../build/three-r185-lock-upstream/examples")

add_library(GVMThreeDracoAsset STATIC EXCLUDE_FROM_ALL
    Fixtures/DracoAsset/DracoAsset.cpp)
target_link_libraries(GVMThreeDracoAsset
    PUBLIC
    GVMThreeCompat
    EASTL
    PRIVATE
    draco_static)
target_include_directories(GVMThreeDracoAsset
    PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/DracoAsset")
target_include_directories(GVMThreeDracoAsset PRIVATE
    "${draco_SOURCE_DIR}/src"
    "${draco_BINARY_DIR}"
    "${CMAKE_BINARY_DIR}")

add_executable(GVMThreeDracoAssetTests EXCLUDE_FROM_ALL
    Fixtures/DracoAsset/DracoAssetTests.cpp)
target_link_libraries(GVMThreeDracoAssetTests PRIVATE GVMThreeDracoAsset)
target_compile_definitions(GVMThreeDracoAssetTests PRIVATE
    GVM_THREE_DRACO_ASSET_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/../build/three-r185-lock-upstream/examples")

add_library(GVMThreeHostSupport STATIC
    Host/ThreeSampleHostOptions.cpp)
target_link_libraries(GVMThreeHostSupport PUBLIC GVM GVMThreeCompat)
target_include_directories(GVMThreeHostSupport
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/Host"
        "${CMAKE_SOURCE_DIR}/GVM")

add_custom_target(GVMThreeSamplesExperimental)
add_custom_target(GVMThreeSamplesAll)

include(ThreeSamples)

gvm_add_three_sample_shard(
    NAME RenderSetPhase0
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/RenderSetPhase0/RenderSetPhase0.hpp"
    RENDERER_TYPE RenderSetPhase0Renderer
    RENDERER_FACTORY makeRenderSetPhase0Renderer
    RUNTIME_ADAPTER_HEADER RenderSetPhase0RuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::RenderSetPhase0RuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/RenderSetPhase0/RenderSetPhase0FixtureController.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/RenderSetPhase0/RenderSetPhase0RuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/RenderSetPhase0"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/RenderSetPhase0")

gvm_add_three_sample_shard(
    NAME SimpleRenderClass
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/SimpleRenderClass/SimpleRenderClass.hpp"
    RENDERER_TYPE SimpleRenderClassRenderer
    RENDERER_FACTORY makeSimpleRenderClassRenderer
    RUNTIME_ADAPTER_HEADER VerticalSliceRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::VerticalSliceRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/VerticalSlices/VerticalSliceRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/VerticalSlices"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/SimpleRenderClass")

gvm_add_three_sample_shard(
    NAME Phase1LoaderTextureHdrSimple
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1LoaderTextureHdrSimple/Phase1LoaderTextureHdrSimple.hpp"
    RENDERER_TYPE Phase1LoaderTextureHdrSimpleRenderer
    RENDERER_FACTORY makePhase1LoaderTextureHdrSimpleRenderer
    RUNTIME_ADAPTER_HEADER WebglLoaderTextureHdrRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglLoaderTextureHdrRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLoaderTextureHdr/WebglLoaderTextureHdrRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLoaderTextureHdr"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1LoaderTextureHdrSimple")

gvm_add_three_sample_shard(
    NAME Phase1LoaderTextureExrSimple
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1LoaderTextureExrSimple/Phase1LoaderTextureExrSimple.hpp"
    RENDERER_TYPE Phase1LoaderTextureExrSimpleRenderer
    RENDERER_FACTORY makePhase1LoaderTextureExrSimpleRenderer
    RUNTIME_ADAPTER_HEADER WebglLoaderTextureExrRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglLoaderTextureExrRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1ExrShared/ExrImageDecoder.mm"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLoaderTextureExr/WebglLoaderTextureExrRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1ExrShared"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLoaderTextureExr"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1LoaderTextureExrSimple")

target_link_libraries(GVMThree_Phase1LoaderTextureExrSimple_LegacyApp
    PRIVATE "-framework CoreImage" "-framework Foundation")
target_link_libraries(GVMThree_Phase1LoaderTextureExrSimple_ExperimentalApp
    PRIVATE "-framework CoreImage" "-framework Foundation")

gvm_add_three_sample_shard(
    NAME Phase1LoaderVoxSimple
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1LoaderVoxSimple/Phase1LoaderVoxSimple.hpp"
    RENDERER_TYPE Phase1LoaderVoxSimpleRenderer
    RENDERER_FACTORY makePhase1LoaderVoxSimpleRenderer
    RUNTIME_ADAPTER_HEADER WebglLoaderVoxRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglLoaderVoxRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLoaderVox/WebglLoaderVoxRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLoaderVox"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1LoaderVoxSimple")

gvm_add_three_sample_shard(
    NAME Phase1ModifierEdgeSplitSimple
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1ModifierEdgeSplitSimple/Phase1ModifierEdgeSplitSimple.hpp"
    RENDERER_TYPE Phase1ModifierEdgeSplitSimpleRenderer
    RENDERER_FACTORY makePhase1ModifierEdgeSplitSimpleRenderer
    RUNTIME_ADAPTER_HEADER WebglModifierEdgeSplitRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglModifierEdgeSplitRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglModifierEdgeSplit/WebglModifierEdgeSplitRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglModifierEdgeSplit"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1ModifierEdgeSplitSimple")

target_link_libraries(GVMThree_Phase1ModifierEdgeSplitSimple_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(GVMThree_Phase1ModifierEdgeSplitSimple_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")

gvm_add_three_sample_shard(
    NAME WebglMaterialsNormalmapObjectSpace
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMaterialsNormalmapObjectSpace/WebglMaterialsNormalmapObjectSpace.hpp"
    RENDERER_TYPE WebglMaterialsNormalmapObjectSpaceRenderer
    RENDERER_FACTORY makeWebglMaterialsNormalmapObjectSpaceRenderer
    RUNTIME_ADAPTER_HEADER WebglMaterialsNormalmapObjectSpaceRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglMaterialsNormalmapObjectSpaceRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMaterialsNormalmapObjectSpace/WebglMaterialsNormalmapObjectSpaceRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMaterialsNormalmapObjectSpace"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMaterialsNormalmapObjectSpace")

target_link_libraries(GVMThree_WebglMaterialsNormalmapObjectSpace_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(GVMThree_WebglMaterialsNormalmapObjectSpace_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")

gvm_add_three_sample_shard(
    NAME WebglMaterialsNormalmap
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMaterialsNormalmap/WebglMaterialsNormalmap.hpp"
    RENDERER_TYPE WebglMaterialsNormalmapRenderer
    RENDERER_FACTORY makeWebglMaterialsNormalmapRenderer
    RUNTIME_ADAPTER_HEADER WebglMaterialsNormalmapRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglMaterialsNormalmapRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMaterialsNormalmap/WebglMaterialsNormalmapRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMaterialsNormalmap"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMaterialsNormalmap")

target_link_libraries(GVMThree_WebglMaterialsNormalmap_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(GVMThree_WebglMaterialsNormalmap_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")

gvm_add_three_sample_shard(
    NAME WebglMaterialsMatcap
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMaterialsMatcap/WebglMaterialsMatcap.hpp"
    RENDERER_TYPE WebglMaterialsMatcapRenderer
    RENDERER_FACTORY makeWebglMaterialsMatcapRenderer
    RUNTIME_ADAPTER_HEADER WebglMaterialsMatcapRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglMaterialsMatcapRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1ExrShared/ExrImageDecoder.mm"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMaterialsMatcap/WebglMaterialsMatcapRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1ExrShared"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMaterialsMatcap"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMaterialsMatcap")

find_package(JPEG REQUIRED)
target_link_libraries(GVMThree_WebglMaterialsMatcap_LegacyApp
    PRIVATE
        JPEG::JPEG
        "-framework CoreImage"
        "-framework Foundation"
        "-framework ImageIO"
        "-framework CoreGraphics"
        "-lcompression")
target_link_libraries(GVMThree_WebglMaterialsMatcap_ExperimentalApp
    PRIVATE
        JPEG::JPEG
        "-framework CoreImage"
        "-framework Foundation"
        "-framework ImageIO"
        "-framework CoreGraphics"
        "-lcompression")

gvm_add_three_sample_shard(
    NAME WebglMaterialsModified
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMaterialsModified/WebglMaterialsModified.hpp"
    RENDERER_TYPE WebglMaterialsModifiedRenderer
    RENDERER_FACTORY makeWebglMaterialsModifiedRenderer
    RUNTIME_ADAPTER_HEADER WebglMaterialsModifiedRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglMaterialsModifiedRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMaterialsModified/WebglMaterialsModifiedRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMaterialsModified"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMaterialsModified")

gvm_add_three_sample_shard(
    NAME FullscreenPostprocess
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/FullscreenPostprocess/FullscreenPostprocess.hpp"
    RENDERER_TYPE FullscreenPostprocessRenderer
    RENDERER_FACTORY makeFullscreenPostprocessRenderer
    RUNTIME_ADAPTER_HEADER VerticalSliceRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::VerticalSliceRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/VerticalSlices/VerticalSliceRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/VerticalSlices"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/FullscreenPostprocess")

gvm_add_three_sample_shard(
    NAME WebglShader
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglShader/WebglShader.hpp"
    RENDERER_TYPE WebglShaderRenderer
    RENDERER_FACTORY makeWebglShaderRenderer
    RUNTIME_ADAPTER_HEADER Phase1ShaderCasesRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::Phase1ShaderCasesRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1ShaderCases/Phase1ShaderCasesRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1ShaderCases"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglShader")

gvm_add_three_sample_shard(
    NAME MiscAnimationKeys
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/MiscAnimationKeys/MiscAnimationKeys.hpp"
    RENDERER_TYPE MiscAnimationKeysRenderer
    RENDERER_FACTORY makeMiscAnimationKeysRenderer
    RUNTIME_ADAPTER_HEADER MiscAnimationKeysRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::MiscAnimationKeysRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MiscAnimationKeys/MiscAnimationKeysRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MiscAnimationKeys"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/MiscAnimationKeys")

gvm_add_three_sample_shard(
    NAME MiscAnimationGroups
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/MiscAnimationGroups/MiscAnimationGroups.hpp"
    RENDERER_TYPE MiscAnimationGroupsRenderer
    RENDERER_FACTORY makeMiscAnimationGroupsRenderer
    RUNTIME_ADAPTER_HEADER MiscAnimationGroupsRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::MiscAnimationGroupsRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MiscAnimationGroups/MiscAnimationGroupsRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MiscAnimationGroups"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/MiscAnimationGroups")

gvm_add_three_sample_shard(
    NAME WebgpuSprites
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuSprites/WebgpuSprites.hpp"
    RENDERER_TYPE WebgpuSpritesRenderer
    RENDERER_FACTORY makeWebgpuSpritesRenderer
    RUNTIME_ADAPTER_HEADER WebgpuSpritesRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuSpritesRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuSprites/WebgpuSpritesRuntimeAdapter.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuSprites"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuSprites")

target_link_libraries(
    GVMThree_WebgpuSprites_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(
    GVMThree_WebgpuSprites_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")

gvm_add_three_sample_shard(
    NAME WebglSprites
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglSprites/WebglSprites.hpp"
    RENDERER_TYPE WebglSpritesRenderer
    RENDERER_FACTORY makeWebglSpritesRenderer
    RUNTIME_ADAPTER_HEADER WebglSpritesRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglSpritesRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglSprites/WebglSpritesRuntimeAdapter.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglSprites"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglSprites")

target_link_libraries(
    GVMThree_WebglSprites_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(
    GVMThree_WebglSprites_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")

gvm_add_three_sample_shard(
    NAME WebglTestMemory
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglTestMemory/WebglTestMemory.hpp"
    RENDERER_TYPE WebglTestMemoryRenderer
    RENDERER_FACTORY makeWebglTestMemoryRenderer
    RUNTIME_ADAPTER_HEADER WebglTestMemoryRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglTestMemoryRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglTestMemory/WebglTestMemoryRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglTestMemory"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglTestMemory")

gvm_add_three_sample_shard(
    NAME WebglPostprocessingMasking
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglPostprocessingMasking/WebglPostprocessingMasking.hpp"
    RENDERER_TYPE WebglPostprocessingMaskingRenderer
    RENDERER_FACTORY makeWebglPostprocessingMaskingRenderer
    RUNTIME_ADAPTER_HEADER WebglPostprocessingMaskingRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglPostprocessingMaskingRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPostprocessingMasking/WebglPostprocessingMaskingRuntimeAdapter.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPostprocessingMasking"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglPostprocessingMasking")

target_link_libraries(
    GVMThree_WebglPostprocessingMasking_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(
    GVMThree_WebglPostprocessingMasking_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")

gvm_add_three_sample_shard(
    NAME WebgpuPostprocessingMasking
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuPostprocessingMasking/WebgpuPostprocessingMasking.hpp"
    RENDERER_TYPE WebgpuPostprocessingMaskingRenderer
    RENDERER_FACTORY makeWebgpuPostprocessingMaskingRenderer
    RUNTIME_ADAPTER_HEADER WebgpuPostprocessingMaskingRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuPostprocessingMaskingRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuPostprocessingMasking/WebgpuPostprocessingMaskingRuntimeAdapter.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuPostprocessingMasking"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuPostprocessingMasking")

target_link_libraries(
    GVMThree_WebgpuPostprocessingMasking_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(
    GVMThree_WebgpuPostprocessingMasking_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")

gvm_add_three_sample_shard(
    NAME WebglPostprocessing
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglPostprocessing/WebglPostprocessing.hpp"
    RENDERER_TYPE WebglPostprocessingRenderer
    RENDERER_FACTORY makeWebglPostprocessingRenderer
    RUNTIME_ADAPTER_HEADER WebglPostprocessingRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglPostprocessingRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPostprocessing/WebglPostprocessingRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPostprocessing"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglPostprocessing")

gvm_add_three_sample_shard(
    NAME WebgpuPostprocessing
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuPostprocessing/WebgpuPostprocessing.hpp"
    RENDERER_TYPE WebgpuPostprocessingRenderer
    RENDERER_FACTORY makeWebgpuPostprocessingRenderer
    RUNTIME_ADAPTER_HEADER WebgpuPostprocessingRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuPostprocessingRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuPostprocessing/WebgpuPostprocessingRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuPostprocessing"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuPostprocessing")

gvm_add_three_sample_shard(
    NAME WebglLightprobeCubecamera
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglLightprobeCubecamera/WebglLightprobeCubecamera.hpp"
    RENDERER_TYPE WebglLightprobeCubecameraRenderer
    RENDERER_FACTORY makeWebglLightprobeCubecameraRenderer
    RUNTIME_ADAPTER_HEADER WebglLightprobeCubecameraRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglLightprobeCubecameraRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLightprobeCubecamera/WebglLightprobeCubecameraRuntimeAdapter.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLightprobeCubecamera"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglLightprobeCubecamera")

target_link_libraries(
    GVMThree_WebglLightprobeCubecamera_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(
    GVMThree_WebglLightprobeCubecamera_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")

gvm_add_three_sample_shard(
    NAME WebglLightprobe
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglLightprobe/WebglLightprobe.hpp"
    RENDERER_TYPE WebglLightprobeRenderer
    RENDERER_FACTORY makeWebglLightprobeRenderer
    RUNTIME_ADAPTER_HEADER WebglLightprobeRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglLightprobeRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLightprobe/WebglLightprobeRuntimeAdapter.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLightprobe"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuMaterialsDisplacementmap"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglLightprobe"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuMaterialsDisplacementmap")

target_link_libraries(
    GVMThree_WebglLightprobe_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(
    GVMThree_WebglLightprobe_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")

gvm_add_three_sample_shard(
    NAME WebgpuLightprobe
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuLightprobe/WebgpuLightprobe.hpp"
    RENDERER_TYPE WebgpuLightprobeRenderer
    RENDERER_FACTORY makeWebgpuLightprobeRenderer
    RUNTIME_ADAPTER_HEADER WebgpuLightprobeRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuLightprobeRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuLightprobe/WebgpuLightprobeRuntimeAdapter.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuLightprobe"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuLightprobe")

target_link_libraries(
    GVMThree_WebgpuLightprobe_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(
    GVMThree_WebgpuLightprobe_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")

gvm_add_three_sample_shard(
    NAME WebgpuLightprobeCubecamera
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuLightprobeCubecamera/WebgpuLightprobeCubecamera.hpp"
    RENDERER_TYPE WebgpuLightprobeCubecameraRenderer
    RENDERER_FACTORY makeWebgpuLightprobeCubecameraRenderer
    RUNTIME_ADAPTER_HEADER WebgpuLightprobeCubecameraRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuLightprobeCubecameraRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuLightprobeCubecamera/WebgpuLightprobeCubecameraRuntimeAdapter.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuLightprobeCubecamera"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuLightprobeCubecamera")

target_link_libraries(
    GVMThree_WebgpuLightprobeCubecamera_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(
    GVMThree_WebgpuLightprobeCubecamera_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")

gvm_add_three_sample_shard(
    NAME WebglCamera
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglCamera/WebglCamera.hpp"
    RENDERER_TYPE WebglCameraRenderer
    RENDERER_FACTORY makeWebglCameraRenderer
    RUNTIME_ADAPTER_HEADER WebglCameraRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglCameraRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglCamera/WebglCameraRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglCamera"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglCamera")

gvm_add_three_sample_shard(
    NAME WebgpuCamera
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuCamera/WebgpuCamera.hpp"
    RENDERER_TYPE WebgpuCameraRenderer
    RENDERER_FACTORY makeWebgpuCameraRenderer
    RUNTIME_ADAPTER_HEADER WebgpuCameraRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuCameraRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuCamera/WebgpuCameraRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuCamera"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuCamera")

gvm_add_three_sample_shard(
    NAME WebglBuffergeometryAttributesNone
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglBuffergeometryAttributesNone/WebglBuffergeometryAttributesNone.hpp"
    RENDERER_TYPE WebglBuffergeometryAttributesNoneRenderer
    RENDERER_FACTORY makeWebglBuffergeometryAttributesNoneRenderer
    RUNTIME_ADAPTER_HEADER Phase1ShaderCasesRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::Phase1ShaderCasesRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1ShaderCases/Phase1ShaderCasesRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1ShaderCases"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglBuffergeometryAttributesNone")

gvm_add_three_sample_shard(
    NAME WebglBuffergeometryRawshader
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglBuffergeometryRawshader/WebglBuffergeometryRawshader.hpp"
    RENDERER_TYPE WebglBuffergeometryRawshaderRenderer
    RENDERER_FACTORY makeWebglBuffergeometryRawshaderRenderer
    RUNTIME_ADAPTER_HEADER WebglBuffergeometryRawshaderRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglBuffergeometryRawshaderRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglBuffergeometryRawshader/WebglBuffergeometryRawshaderRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglBuffergeometryRawshader"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglBuffergeometryRawshader")

gvm_add_three_sample_shard(
    NAME WebglBuffergeometryAttributesInteger
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglBuffergeometryAttributesInteger/WebglBuffergeometryAttributesInteger.hpp"
    RENDERER_TYPE WebglBuffergeometryAttributesIntegerRenderer
    RENDERER_FACTORY makeWebglBuffergeometryAttributesIntegerRenderer
    RUNTIME_ADAPTER_HEADER WebglBuffergeometryAttributesIntegerRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglBuffergeometryAttributesIntegerRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/TexturedBoxSampleData.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglBuffergeometryAttributesInteger/WebglBuffergeometryAttributesIntegerRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglBuffergeometryAttributesInteger"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglBuffergeometryAttributesInteger")

target_link_libraries(GVMThree_WebglBuffergeometryAttributesInteger_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" compression)
target_link_libraries(GVMThree_WebglBuffergeometryAttributesInteger_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" compression)

gvm_add_three_sample_shard(
    NAME WebglMaterialsTexturePartialupdate
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMaterialsTexturePartialupdate/WebglMaterialsTexturePartialupdate.hpp"
    RENDERER_TYPE WebglMaterialsTexturePartialupdateRenderer
    RENDERER_FACTORY makeWebglMaterialsTexturePartialupdateRenderer
    RUNTIME_ADAPTER_HEADER WebglMaterialsTexturePartialupdateRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglMaterialsTexturePartialupdateRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMaterialsTexturePartialupdate/WebglMaterialsTexturePartialupdateRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMaterialsTexturePartialupdate"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMaterialsTexturePartialupdate")

target_link_libraries(GVMThree_WebglMaterialsTexturePartialupdate_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" compression)
target_link_libraries(GVMThree_WebglMaterialsTexturePartialupdate_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" compression)

gvm_add_three_sample_shard(
    NAME Phase1WebglPostprocessingProcedural
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebglPostprocessingProcedural/Phase1WebglPostprocessingProcedural.hpp"
    RENDERER_TYPE WebglPostprocessingProceduralRenderer
    RENDERER_FACTORY makeWebglPostprocessingProceduralRenderer
    RUNTIME_ADAPTER_HEADER WebglPostprocessingProceduralRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglPostprocessingProceduralRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPostprocessingProcedural/WebglPostprocessingProceduralRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPostprocessingProcedural"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebglPostprocessingProcedural")

gvm_add_three_sample_shard(
    NAME WebglBuffergeometryLines
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglBuffergeometryLines/WebglBuffergeometryLines.hpp"
    RENDERER_TYPE WebglBuffergeometryLinesRenderer
    RENDERER_FACTORY makeWebglBuffergeometryLinesRenderer
    RUNTIME_ADAPTER_HEADER WebglBuffergeometryLinesRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglBuffergeometryLinesRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglBuffergeometryLines/WebglBuffergeometryLinesRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglBuffergeometryLines"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglBuffergeometryLines")

gvm_add_three_sample_shard(
    NAME WebglBuffergeometryIndexed
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglBuffergeometryIndexed/WebglBuffergeometryIndexed.hpp"
    RENDERER_TYPE WebglBuffergeometryIndexedRenderer
    RENDERER_FACTORY makeWebglBuffergeometryIndexedRenderer
    RUNTIME_ADAPTER_HEADER WebglBuffergeometryIndexedRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglBuffergeometryIndexedRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglBuffergeometryIndexed/WebglBuffergeometryIndexedRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglBuffergeometryIndexed"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglBuffergeometryIndexed")

gvm_add_three_sample_shard(
    NAME WebglCustomAttributes
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglCustomAttributes/WebglCustomAttributes.hpp"
    RENDERER_TYPE WebglCustomAttributesRenderer
    RENDERER_FACTORY makeWebglCustomAttributesRenderer
    RUNTIME_ADAPTER_HEADER WebglCustomAttributesRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglCustomAttributesRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglCustomAttributes/WebglCustomAttributesRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglCustomAttributes"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglCustomAttributes")

target_link_libraries(GVMThree_WebglCustomAttributes_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" compression)
target_link_libraries(GVMThree_WebglCustomAttributes_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" compression)

gvm_add_three_sample_shard(
    NAME WebglCustomAttributesPoints
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglCustomAttributesPoints/WebglCustomAttributesPoints.hpp"
    RENDERER_TYPE WebglCustomAttributesPointsRenderer
    RENDERER_FACTORY makeWebglCustomAttributesPointsRenderer
    RUNTIME_ADAPTER_HEADER WebglCustomAttributesPointsRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglCustomAttributesPointsRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglCustomAttributesPoints/WebglCustomAttributesPointsRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglCustomAttributesPoints"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglCustomAttributesPoints")

target_link_libraries(GVMThree_WebglCustomAttributesPoints_LegacyApp
    PRIVATE compression)
target_link_libraries(GVMThree_WebglCustomAttributesPoints_ExperimentalApp
    PRIVATE compression)

gvm_add_three_sample_shard(
    NAME WebglCustomAttributesPoints2
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglCustomAttributesPoints2/WebglCustomAttributesPoints2.hpp"
    RENDERER_TYPE WebglCustomAttributesPoints2Renderer
    RENDERER_FACTORY makeWebglCustomAttributesPoints2Renderer
    RUNTIME_ADAPTER_HEADER WebglCustomAttributesPoints2RuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglCustomAttributesPoints2RuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglCustomAttributesPoints2/WebglCustomAttributesPoints2RuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglCustomAttributesPoints2"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglCustomAttributesPoints2")

target_link_libraries(GVMThree_WebglCustomAttributesPoints2_LegacyApp
    PRIVATE compression)
target_link_libraries(GVMThree_WebglCustomAttributesPoints2_ExperimentalApp
    PRIVATE compression)

gvm_add_three_sample_shard(
    NAME WebglCustomAttributesPoints3
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglCustomAttributesPoints3/WebglCustomAttributesPoints3.hpp"
    RENDERER_TYPE WebglCustomAttributesPoints3Renderer
    RENDERER_FACTORY makeWebglCustomAttributesPoints3Renderer
    RUNTIME_ADAPTER_HEADER WebglCustomAttributesPoints3RuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglCustomAttributesPoints3RuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglCustomAttributesPoints3/WebglCustomAttributesPoints3RuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglCustomAttributesPoints3"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglCustomAttributesPoints3")

target_link_libraries(GVMThree_WebglCustomAttributesPoints3_LegacyApp
    PRIVATE compression)
target_link_libraries(GVMThree_WebglCustomAttributesPoints3_ExperimentalApp
    PRIVATE compression)

gvm_add_three_sample_shard(
    NAME WebglPointsWaves
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglPointsWaves/WebglPointsWaves.hpp"
    RENDERER_TYPE WebglPointsWavesRenderer
    RENDERER_FACTORY makeWebglPointsWavesRenderer
    RUNTIME_ADAPTER_HEADER WebglPointsWavesRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglPointsWavesRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPointsWaves/WebglPointsWavesRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPointsWaves"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglPointsWaves")

gvm_add_three_sample_shard(
    NAME WebglGpgpuBirds
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglGpgpuBirds/WebglGpgpuBirds.hpp"
    RENDERER_TYPE WebglGpgpuBirdsRenderer
    RENDERER_FACTORY makeWebglGpgpuBirdsRenderer
    RUNTIME_ADAPTER_HEADER WebglGpgpuBirdsRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglGpgpuBirdsRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGpgpuBirds/WebglGpgpuBirdsRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGpgpuBirds"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglGpgpuBirds")

gvm_add_three_sample_shard(
    NAME WebglGpgpuBirdsGltf
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglGpgpuBirdsGltf/WebglGpgpuBirdsGltf.hpp"
    RENDERER_TYPE WebglGpgpuBirdsGltfRenderer
    RENDERER_FACTORY makeWebglGpgpuBirdsGltfRenderer
    RUNTIME_ADAPTER_HEADER WebglGpgpuBirdsGltfRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglGpgpuBirdsGltfRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGpgpuBirdsGltf/WebglGpgpuBirdsGltfRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGpgpuBirdsGltf"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglGpgpuBirdsGltf")

target_link_libraries(GVMThree_WebglGpgpuBirdsGltf_LegacyApp
    PRIVATE nlohmann_json::nlohmann_json)
target_link_libraries(GVMThree_WebglGpgpuBirdsGltf_ExperimentalApp
    PRIVATE nlohmann_json::nlohmann_json)

gvm_add_three_sample_shard(
    NAME WebglGpgpuWater
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglGpgpuWater/WebglGpgpuWater.hpp"
    RENDERER_TYPE WebglGpgpuWaterRenderer
    RENDERER_FACTORY makeWebglGpgpuWaterRenderer
    RUNTIME_ADAPTER_HEADER WebglGpgpuWaterRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglGpgpuWaterRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGpgpuWater/WebglGpgpuWaterRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGpgpuWater"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglGpgpuWater")

target_link_libraries(GVMThree_WebglGpgpuWater_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" compression)
target_link_libraries(GVMThree_WebglGpgpuWater_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" compression)

gvm_add_three_sample_shard(
    NAME WebglGpgpuProtoplanet
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglGpgpuProtoplanet/WebglGpgpuProtoplanet.hpp"
    RENDERER_TYPE WebglGpgpuProtoplanetRenderer
    RENDERER_FACTORY makeWebglGpgpuProtoplanetRenderer
    RUNTIME_ADAPTER_HEADER WebglGpgpuProtoplanetRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglGpgpuProtoplanetRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGpgpuProtoplanet/WebglGpgpuProtoplanetRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGpgpuProtoplanet"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglGpgpuProtoplanet")

gvm_add_three_sample_shard(
    NAME WebglGeometryMinecraft
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglGeometryMinecraft/WebglGeometryMinecraft.hpp"
    RENDERER_TYPE WebglGeometryMinecraftRenderer
    RENDERER_FACTORY makeWebglGeometryMinecraftRenderer
    RUNTIME_ADAPTER_HEADER WebglGeometryMinecraftRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglGeometryMinecraftRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGeometryMinecraft/WebglGeometryMinecraftRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGeometryMinecraft"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglGeometryMinecraft")

target_link_libraries(GVMThree_WebglGeometryMinecraft_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" compression)
target_link_libraries(GVMThree_WebglGeometryMinecraft_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" compression)

gvm_add_three_sample_shard(
    NAME WebglBuffergeometry
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglBuffergeometry/WebglBuffergeometry.hpp"
    RENDERER_TYPE WebglBuffergeometryRenderer
    RENDERER_FACTORY makeWebglBuffergeometryRenderer
    RUNTIME_ADAPTER_HEADER WebglBuffergeometryRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglBuffergeometryRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglBuffergeometry/WebglBuffergeometryRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglBuffergeometry"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglBuffergeometry")

gvm_add_three_sample_shard(
    NAME WebglBuffergeometryUint
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglBuffergeometryUint/WebglBuffergeometryUint.hpp"
    RENDERER_TYPE WebglBuffergeometryUintRenderer
    RENDERER_FACTORY makeWebglBuffergeometryUintRenderer
    RUNTIME_ADAPTER_HEADER WebglBuffergeometryUintRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglBuffergeometryUintRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglBuffergeometryUint/WebglBuffergeometryUintRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglBuffergeometryUint"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglBuffergeometryUint")

gvm_add_three_sample_shard(
    NAME WebglBuffergeometrySelectiveDraw
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglBuffergeometrySelectiveDraw/WebglBuffergeometrySelectiveDraw.hpp"
    RENDERER_TYPE WebglBuffergeometrySelectiveDrawRenderer
    RENDERER_FACTORY makeWebglBuffergeometrySelectiveDrawRenderer
    RUNTIME_ADAPTER_HEADER WebglBuffergeometrySelectiveDrawRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglBuffergeometrySelectiveDrawRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglBuffergeometrySelectiveDraw/WebglBuffergeometrySelectiveDrawRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglBuffergeometrySelectiveDraw"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglBuffergeometrySelectiveDraw")

gvm_add_three_sample_shard(
    NAME Phase1LoaderXyzSimple
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1LoaderXyzSimple/Phase1LoaderXyzSimple.hpp"
    RENDERER_TYPE Phase1LoaderXyzSimpleRenderer
    RENDERER_FACTORY makePhase1LoaderXyzSimpleRenderer
    RUNTIME_ADAPTER_HEADER WebglLoaderXyzRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglLoaderXyzRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1LoaderXyzSimple/WebglLoaderXyzRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1LoaderXyzSimple"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1LoaderXyzSimple")

gvm_add_three_sample_shard(
    NAME WebgpuComputeTexture
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuComputeTexture/WebgpuComputeTexture.hpp"
    RENDERER_TYPE WebgpuComputeTextureRenderer
    RENDERER_FACTORY makeWebgpuComputeTextureRenderer
    RUNTIME_ADAPTER_HEADER WebgpuComputeTextureRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuComputeTextureRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuComputeTexture/WebgpuComputeTextureRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuComputeTexture"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuComputeTexture")

gvm_add_three_sample_shard(
    NAME WebglGeometryCube
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglGeometryCube/WebglGeometryCube.hpp"
    RENDERER_TYPE WebglGeometryCubeRenderer
    RENDERER_FACTORY makeWebglGeometryCubeRenderer
    RUNTIME_ADAPTER_HEADER WebglGeometryCubeRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglGeometryCubeRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/TexturedBoxSampleData.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/WebglGeometryCubeRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglGeometryCube"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/TexturedBoxCommon")

target_link_libraries(GVMThree_WebglGeometryCube_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" compression)
target_link_libraries(GVMThree_WebglGeometryCube_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" compression)

gvm_add_three_sample_shard(
    NAME WebglLoaderTextureTiff
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglLoaderTextureTiff/WebglLoaderTextureTiff.hpp"
    RENDERER_TYPE WebglLoaderTextureTiffRenderer
    RENDERER_FACTORY makeWebglLoaderTextureTiffRenderer
    RUNTIME_ADAPTER_HEADER WebglLoaderTextureTiffRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglLoaderTextureTiffRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/TexturedBoxSampleData.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLoaderTextureTiff/WebglLoaderTextureTiffRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLoaderTextureTiff"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglLoaderTextureTiff"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/TexturedBoxCommon")

target_link_libraries(GVMThree_WebglLoaderTextureTiff_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" compression)
target_link_libraries(GVMThree_WebglLoaderTextureTiff_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" compression)

gvm_add_three_sample_shard(
    NAME WebglLoaderTextureKtx
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglLoaderTextureKtx/WebglLoaderTextureKtx.hpp"
    RENDERER_TYPE WebglLoaderTextureKtxRenderer
    RENDERER_FACTORY makeWebglLoaderTextureKtxRenderer
    RUNTIME_ADAPTER_HEADER WebglLoaderTextureKtxRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglLoaderTextureKtxRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/Ktx1ImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/ThirdParty/PowerVr/PvrTextureDecompressor.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/TexturedBoxSampleData.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLoaderTextureKtx/WebglLoaderTextureKtxRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLoaderTextureKtx"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglLoaderTextureKtx")

target_link_libraries(GVMThree_WebglLoaderTextureKtx_LegacyApp
    PRIVATE "-framework CoreFoundation" "-framework ImageIO" "-framework CoreGraphics" compression)
target_link_libraries(GVMThree_WebglLoaderTextureKtx_ExperimentalApp
    PRIVATE "-framework CoreFoundation" "-framework ImageIO" "-framework CoreGraphics" compression)

gvm_add_three_sample_shard(
    NAME WebglLoaderTextureDds
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglLoaderTextureDds/WebglLoaderTextureDds.hpp"
    RENDERER_TYPE WebglLoaderTextureDdsRenderer
    RENDERER_FACTORY makeWebglLoaderTextureDdsRenderer
    RUNTIME_ADAPTER_HEADER WebglLoaderTextureDdsRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglLoaderTextureDdsRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/DdsImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/Ktx1ImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/ThirdParty/PowerVr/PvrTextureDecompressor.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/TexturedBoxSampleData.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLoaderTextureDds/WebglLoaderTextureDdsRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLoaderTextureDds"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglLoaderTextureDds")

target_link_libraries(GVMThree_WebglLoaderTextureDds_LegacyApp
    PRIVATE "-framework CoreFoundation" "-framework ImageIO" "-framework CoreGraphics" compression)
target_link_libraries(GVMThree_WebglLoaderTextureDds_ExperimentalApp
    PRIVATE "-framework CoreFoundation" "-framework ImageIO" "-framework CoreGraphics" compression)

gvm_add_three_sample_shard(
    NAME WebglLoaderTexturePvrtc
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglLoaderTexturePvrtc/WebglLoaderTexturePvrtc.hpp"
    RENDERER_TYPE WebglLoaderTexturePvrtcRenderer
    RENDERER_FACTORY makeWebglLoaderTexturePvrtcRenderer
    RUNTIME_ADAPTER_HEADER WebglLoaderTexturePvrtcRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglLoaderTexturePvrtcRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/PvrImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/ThirdParty/PowerVr/PvrTextureDecompressor.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/TexturedBoxSampleData.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLoaderTexturePvrtc/WebglLoaderTexturePvrtcRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLoaderTexturePvrtc"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglLoaderTexturePvrtc")

gvm_add_three_sample_shard(
    NAME WebglLoaderStl
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglLoaderStl/WebglLoaderStl.hpp"
    RENDERER_TYPE WebglLoaderStlRenderer
    RENDERER_FACTORY makeWebglLoaderStlRenderer
    RUNTIME_ADAPTER_HEADER WebglLoaderStlRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglLoaderStlRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/StlAsset/StlAsset.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLoaderStl/WebglLoaderStlRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/StlAsset"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLoaderStl"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglLoaderStl")

target_link_libraries(GVMThree_WebglLoaderStl_LegacyApp
    PRIVATE "-framework CoreFoundation")
target_link_libraries(GVMThree_WebglLoaderStl_ExperimentalApp
    PRIVATE "-framework CoreFoundation")

gvm_add_three_sample_shard(
    NAME WebglLoaderDraco
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglLoaderDraco/WebglLoaderDraco.hpp"
    RENDERER_TYPE WebglLoaderDracoRenderer
    RENDERER_FACTORY makeWebglLoaderDracoRenderer
    RUNTIME_ADAPTER_HEADER WebglLoaderDracoRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglLoaderDracoRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLoaderDraco/WebglLoaderDracoRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/DracoAsset"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLoaderDraco"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglLoaderDraco")

target_link_libraries(GVMThree_WebglLoaderDraco_LegacyApp
    PRIVATE GVMThreeDracoAsset)
target_link_libraries(GVMThree_WebglLoaderDraco_ExperimentalApp
    PRIVATE GVMThreeDracoAsset)

gvm_add_three_sample_shard(
    NAME WebglLoaderCollada
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglLoaderCollada/WebglLoaderCollada.hpp"
    RENDERER_TYPE WebglLoaderColladaRenderer
    RENDERER_FACTORY makeWebglLoaderColladaRenderer
    RUNTIME_ADAPTER_HEADER WebglLoaderColladaRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglLoaderColladaRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLoaderCollada/WebglLoaderColladaRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/ColladaAsset"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLoaderCollada"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglLoaderCollada")

target_link_libraries(GVMThree_WebglLoaderCollada_LegacyApp
    PRIVATE GVMThreeColladaAsset "-framework CoreFoundation" "-framework ImageIO" "-framework CoreGraphics" compression)
target_link_libraries(GVMThree_WebglLoaderCollada_ExperimentalApp
    PRIVATE GVMThreeColladaAsset "-framework CoreFoundation" "-framework ImageIO" "-framework CoreGraphics" compression)

gvm_add_three_sample_shard(
    NAME WebglLoaderColladaKinematics
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglLoaderColladaKinematics/WebglLoaderColladaKinematics.hpp"
    RENDERER_TYPE WebglLoaderColladaKinematicsRenderer
    RENDERER_FACTORY makeWebglLoaderColladaKinematicsRenderer
    RUNTIME_ADAPTER_HEADER WebglLoaderColladaKinematicsRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglLoaderColladaKinematicsRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLoaderColladaKinematics/WebglLoaderColladaKinematicsRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/ColladaAsset"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLoaderColladaKinematics"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglLoaderColladaKinematics")

target_link_libraries(GVMThree_WebglLoaderColladaKinematics_LegacyApp
    PRIVATE GVMThreeColladaAsset)
target_link_libraries(GVMThree_WebglLoaderColladaKinematics_ExperimentalApp
    PRIVATE GVMThreeColladaAsset)

gvm_add_three_sample_shard(
    NAME WebglUbo
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglUbo/WebglUbo.hpp"
    RENDERER_TYPE WebglUboRenderer
    RENDERER_FACTORY makeWebglUboRenderer
    RUNTIME_ADAPTER_HEADER WebglUboRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglUboRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/TexturedBoxSampleData.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglUbo/WebglUboRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglUbo"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglUbo")

target_link_libraries(GVMThree_WebglUbo_LegacyApp
    PRIVATE "-framework CoreFoundation" "-framework ImageIO" "-framework CoreGraphics" compression)
target_link_libraries(GVMThree_WebglUbo_ExperimentalApp
    PRIVATE "-framework CoreFoundation" "-framework ImageIO" "-framework CoreGraphics" compression)

gvm_add_three_sample_shard(
    NAME WebglUboArrays
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglUboArrays/WebglUboArrays.hpp"
    RENDERER_TYPE WebglUboArraysRenderer
    RENDERER_FACTORY makeWebglUboArraysRenderer
    RUNTIME_ADAPTER_HEADER WebglUboArraysRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglUboArraysRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/TexturedBoxSampleData.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglUboArrays/WebglUboArraysRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglUboArrays"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglUboArrays")

target_link_libraries(GVMThree_WebglUboArrays_LegacyApp
    PRIVATE "-framework CoreFoundation" "-framework ImageIO" "-framework CoreGraphics" compression)
target_link_libraries(GVMThree_WebglUboArrays_ExperimentalApp
    PRIVATE "-framework CoreFoundation" "-framework ImageIO" "-framework CoreGraphics" compression)

gvm_add_three_sample_shard(
    NAME SvgLines
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/SvgLines/SvgLines.hpp"
    RENDERER_TYPE SvgLinesRenderer
    RENDERER_FACTORY makeSvgLinesRenderer
    RUNTIME_ADAPTER_HEADER SvgLinesRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::SvgLinesRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/SvgLines/SvgLinesRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/SvgLines"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/SvgLines")

gvm_add_three_sample_shard(
    NAME WebglMaterialsTextureCanvas
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMaterialsTextureCanvas/WebglMaterialsTextureCanvas.hpp"
    RENDERER_TYPE WebglMaterialsTextureCanvasRenderer
    RENDERER_FACTORY makeWebglMaterialsTextureCanvasRenderer
    RUNTIME_ADAPTER_HEADER WebglMaterialsTextureCanvasRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglMaterialsTextureCanvasRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/CanvasTextureData.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/TexturedBoxSampleData.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/WebglMaterialsTextureCanvasRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMaterialsTextureCanvas"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/TexturedBoxCommon")

target_link_libraries(GVMThree_WebglMaterialsTextureCanvas_LegacyApp
    PRIVATE "-framework CoreGraphics")
target_link_libraries(GVMThree_WebglMaterialsTextureCanvas_ExperimentalApp
    PRIVATE "-framework CoreGraphics")

gvm_add_three_sample_shard(
    NAME WebglMaterialsTextureRotation
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMaterialsTextureRotation/WebglMaterialsTextureRotation.hpp"
    RENDERER_TYPE WebglMaterialsTextureRotationRenderer
    RENDERER_FACTORY makeWebglMaterialsTextureRotationRenderer
    RUNTIME_ADAPTER_HEADER WebglMaterialsTextureRotationRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglMaterialsTextureRotationRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/TexturedBoxSampleData.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/WebglMaterialsTextureRotationRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMaterialsTextureRotation"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/TexturedBoxCommon")

target_link_libraries(GVMThree_WebglMaterialsTextureRotation_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" compression)
target_link_libraries(GVMThree_WebglMaterialsTextureRotation_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" compression)

gvm_add_three_sample_shard(
    NAME WebglInstancingRaycast
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglInstancingRaycast/WebglInstancingRaycast.hpp"
    RENDERER_TYPE WebglInstancingRaycastRenderer
    RENDERER_FACTORY makeWebglInstancingRaycastRenderer
    RUNTIME_ADAPTER_HEADER WebglInstancingRaycastRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglInstancingRaycastRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1InstancingRaycast/WebglInstancingRaycastRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1InstancingRaycast"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglInstancingRaycast")

gvm_add_three_sample_shard(
    NAME WebglBuffergeometryInstancing
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglBuffergeometryInstancing/WebglBuffergeometryInstancing.hpp"
    RENDERER_TYPE WebglBuffergeometryInstancingRenderer
    RENDERER_FACTORY makeWebglBuffergeometryInstancingRenderer
    RUNTIME_ADAPTER_HEADER WebglBuffergeometryInstancingRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglBuffergeometryInstancingRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglBuffergeometryInstancing/WebglBuffergeometryInstancingRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglBuffergeometryInstancing"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglBuffergeometryInstancing")

gvm_add_three_sample_shard(
    NAME Phase1LoaderPlyRenderSet
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1LoaderPlyRenderSet/Phase1LoaderPlyRenderSet.hpp"
    RENDERER_TYPE Phase1LoaderPlyRenderSetRenderer
    RENDERER_FACTORY makePhase1LoaderPlyRenderSetRenderer
    RUNTIME_ADAPTER_HEADER WebglLoaderPlyRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglLoaderPlyRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1LoaderPlyRenderSet/PlyGeometry.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1LoaderPlyRenderSet/WebglLoaderPlyRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1LoaderPlyRenderSet"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1LoaderPlyRenderSet")

gvm_add_three_sample_shard(
    NAME Phase1LinesPointsRenderSet
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1LinesPointsRenderSet/Phase1LinesPointsRenderSet.hpp"
    RENDERER_TYPE Phase1LinesPointsRenderSetRenderer
    RENDERER_FACTORY makePhase1LinesPointsRenderSetRenderer
    RUNTIME_ADAPTER_HEADER Phase1LinesPointsRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::Phase1LinesPointsRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1LinesPointsRenderSet/Phase1LinesPointsRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1LinesPointsRenderSet"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1LinesPointsRenderSet")

target_link_libraries(GVMThree_Phase1LinesPointsRenderSet_LegacyApp
    PRIVATE nlohmann_json::nlohmann_json)
target_link_libraries(GVMThree_Phase1LinesPointsRenderSet_ExperimentalApp
    PRIVATE nlohmann_json::nlohmann_json)

gvm_add_three_sample_shard(
    NAME Phase1LoaderLineRenderSet
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglLoaderGcode/WebglLoaderGcode.hpp"
    RENDERER_TYPE WebglLoaderGcodeRenderer
    RENDERER_FACTORY makeWebglLoaderGcodeRenderer
    RUNTIME_ADAPTER_HEADER WebglLoaderGcodeRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglLoaderGcodeRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLoaderGcode/WebglLoaderGcodeRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLoaderGcode"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglLoaderGcode")

gvm_add_three_sample_shard(
    NAME WebglMultipleScenesComparison
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMultipleScenesComparison/WebglMultipleScenesComparison.hpp"
    RENDERER_TYPE WebglMultipleScenesComparisonRenderer
    RENDERER_FACTORY makeWebglMultipleScenesComparisonRenderer
    RUNTIME_ADAPTER_HEADER WebglMultipleScenesComparisonRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglMultipleScenesComparisonRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMultipleScenesComparison/WebglMultipleScenesComparisonRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMultipleScenesComparison"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMultipleScenesComparison")

gvm_add_three_sample_shard(
    NAME Phase1ModifierTessellationSimple
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1ModifierTessellationSimple/Phase1ModifierTessellationSimple.hpp"
    RENDERER_TYPE Phase1ModifierTessellationSimpleRenderer
    RENDERER_FACTORY makePhase1ModifierTessellationSimpleRenderer
    RUNTIME_ADAPTER_HEADER WebglModifierTessellationRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglModifierTessellationRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglModifierTessellation/WebglModifierTessellationRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglModifierTessellation"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1ModifierTessellationSimple")

gvm_add_three_sample_shard(
    NAME Phase1LinesPointsSimple
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1LinesPointsSimple/Phase1LinesPointsSimple.hpp"
    RENDERER_TYPE Phase1LinesPointsSimpleRenderer
    RENDERER_FACTORY makePhase1LinesPointsSimpleRenderer
    RUNTIME_ADAPTER_HEADER WebglPointsBillboardsRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglPointsBillboardsRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPointsBillboards/WebglPointsBillboardsRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPointsBillboards"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1LinesPointsSimple")

gvm_add_three_sample_shard(
    NAME WebglReadFloatBuffer
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglReadFloatBuffer/WebglReadFloatBuffer.hpp"
    RENDERER_TYPE WebglReadFloatBufferRenderer
    RENDERER_FACTORY makeWebglReadFloatBufferRenderer
    RUNTIME_ADAPTER_HEADER WebglReadFloatBufferRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglReadFloatBufferRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglReadFloatBuffer/WebglReadFloatBufferRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglReadFloatBuffer"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglReadFloatBuffer")

gvm_add_three_sample_shard(
    NAME WebglInstancingPerformance
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglInstancingPerformance/WebglInstancingPerformance.hpp"
    RENDERER_TYPE WebglInstancingPerformanceRenderer
    RENDERER_FACTORY makeWebglInstancingPerformanceRenderer
    RUNTIME_ADAPTER_HEADER WebglInstancingPerformanceRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglInstancingPerformanceRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglInstancingPerformance/WebglInstancingPerformanceRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglInstancingPerformance"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglInstancingPerformance")
gvm_add_three_sample_shard(
    NAME WebgpuInstanceMesh
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuInstanceMesh/WebgpuInstanceMesh.hpp"
    RENDERER_TYPE WebgpuInstanceMeshRenderer
    RENDERER_FACTORY makeWebgpuInstanceMeshRenderer
    RUNTIME_ADAPTER_HEADER WebgpuInstanceMeshRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuInstanceMeshRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuInstanceMesh/WebgpuInstanceMeshRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuInstanceMesh"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuInstanceMesh")
gvm_add_three_sample_shard(
    NAME WebgpuInstancePoints
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuInstancePoints/WebgpuInstancePoints.hpp"
    RENDERER_TYPE WebgpuInstancePointsRenderer
    RENDERER_FACTORY makeWebgpuInstancePointsRenderer
    RUNTIME_ADAPTER_HEADER WebgpuInstancePointsRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuInstancePointsRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuInstancePoints/WebgpuInstancePointsRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuInstancePoints"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuInstancePoints")
gvm_add_three_sample_shard(
    NAME WebgpuComputePoints
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuComputePoints/WebgpuComputePoints.hpp"
    RENDERER_TYPE WebgpuComputePointsRenderer
    RENDERER_FACTORY makeWebgpuComputePointsRenderer
    RUNTIME_ADAPTER_HEADER WebgpuComputePointsRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuComputePointsRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuComputePoints/WebgpuComputePointsRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuComputePoints"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuComputePoints")
gvm_add_three_sample_shard(
    NAME WebgpuComputeParticles
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuComputeParticles/WebgpuComputeParticles.hpp"
    RENDERER_TYPE WebgpuComputeParticlesRenderer
    RENDERER_FACTORY makeWebgpuComputeParticlesRenderer
    RUNTIME_ADAPTER_HEADER WebgpuComputeParticlesRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuComputeParticlesRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuComputeParticles/WebgpuComputeParticlesRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuComputeParticles"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuComputeParticles")
gvm_add_three_sample_shard(
    NAME WebgpuComputeGeometry
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuComputeGeometry/WebgpuComputeGeometry.hpp"
    RENDERER_TYPE WebgpuComputeGeometryRenderer
    RENDERER_FACTORY makeWebgpuComputeGeometryRenderer
    RUNTIME_ADAPTER_HEADER WebgpuComputeGeometryRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuComputeGeometryRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuComputeGeometry/WebgpuComputeGeometryRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuComputeGeometry"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuComputeGeometry")
gvm_add_three_sample_shard(
    NAME WebgpuComputeBirds
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuComputeBirds/WebgpuComputeBirds.hpp"
    RENDERER_TYPE WebgpuComputeBirdsRenderer
    RENDERER_FACTORY makeWebgpuComputeBirdsRenderer
    RUNTIME_ADAPTER_HEADER WebgpuComputeBirdsRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuComputeBirdsRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuComputeBirds/WebgpuComputeBirdsSkyMesh.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuComputeBirds/WebgpuComputeBirdsRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuComputeBirds"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuComputeBirds")
target_compile_definitions(
    GVMThree_WebgpuComputeBirds_LegacyApp
    PRIVATE GVM_THREE_SAMPLE_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(
    GVMThree_WebgpuComputeBirds_ExperimentalApp
    PRIVATE GVM_THREE_SAMPLE_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}")
gvm_add_three_sample_shard(
    NAME Phase1WebglPostprocessingFxaaRenderSet
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebglPostprocessingFxaaRenderSet/Phase1WebglPostprocessingFxaaRenderSet.hpp"
    RENDERER_TYPE WebglPostprocessingFxaaRenderer
    RENDERER_FACTORY makeWebglPostprocessingFxaaRenderer
    RUNTIME_ADAPTER_HEADER WebglPostprocessingFxaaRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglPostprocessingFxaaRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPostprocessingFxaa/WebglPostprocessingFxaaRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPostprocessingFxaa"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebglPostprocessingFxaaRenderSet")

gvm_add_three_sample_shard(
    NAME Phase1WebgpuPostprocessingFxaaRenderSet
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebgpuPostprocessingFxaaRenderSet/Phase1WebgpuPostprocessingFxaaRenderSet.hpp"
    RENDERER_TYPE WebgpuPostprocessingFxaaRenderer
    RENDERER_FACTORY makeWebgpuPostprocessingFxaaRenderer
    RUNTIME_ADAPTER_HEADER WebgpuPostprocessingFxaaRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuPostprocessingFxaaRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuPostprocessingFxaa/WebgpuPostprocessingFxaaRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuPostprocessingFxaa"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebgpuPostprocessingFxaaRenderSet")

gvm_add_three_sample_shard(
    NAME Phase1WebglCameraArrayRenderSet
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebglCameraArrayRenderSet/Phase1WebglCameraArrayRenderSet.hpp"
    RENDERER_TYPE WebglCameraArrayRenderer
    RENDERER_FACTORY makeWebglCameraArrayRenderer
    RUNTIME_ADAPTER_HEADER CameraArrayRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::CameraArrayRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/CameraArray/CameraArrayRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/CameraArray"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebglCameraArrayRenderSet")

gvm_add_three_sample_shard(
    NAME Phase1WebgpuCameraArrayRenderSet
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebgpuCameraArrayRenderSet/Phase1WebgpuCameraArrayRenderSet.hpp"
    RENDERER_TYPE WebgpuCameraArrayRenderer
    RENDERER_FACTORY makeWebgpuCameraArrayRenderer
    RUNTIME_ADAPTER_HEADER CameraArrayRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::CameraArrayRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/CameraArray/CameraArrayRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/CameraArray"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebgpuCameraArrayRenderSet")
target_compile_definitions(
    GVMThree_Phase1WebgpuCameraArrayRenderSet_LegacyApp
    PRIVATE GVM_CAMERA_ARRAY_WEBGPU=1)
target_compile_definitions(
    GVMThree_Phase1WebgpuCameraArrayRenderSet_ExperimentalApp
    PRIVATE GVM_CAMERA_ARRAY_WEBGPU=1)

gvm_add_three_sample_shard(
    NAME Phase1WebglMaterialsEnvmaps
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebglMaterialsEnvmaps/WebglMaterialsEnvmaps.hpp"
    RENDERER_TYPE WebglMaterialsEnvmapsRenderer
    RENDERER_FACTORY makeWebglMaterialsEnvmapsRenderer
    RUNTIME_ADAPTER_HEADER WebglMaterialsEnvmapsRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglMaterialsEnvmapsRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMaterialsEnvmaps/WebglMaterialsEnvmapsRuntimeAdapter.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMaterialsEnvmaps"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebglMaterialsEnvmaps")

target_link_libraries(
    GVMThree_Phase1WebglMaterialsEnvmaps_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(
    GVMThree_Phase1WebglMaterialsEnvmaps_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")

gvm_add_three_sample_shard(
    NAME WebgpuMaterialsEnvmaps
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuMaterialsEnvmaps/WebgpuMaterialsEnvmaps.hpp"
    RENDERER_TYPE WebgpuMaterialsEnvmapsRenderer
    RENDERER_FACTORY makeWebgpuMaterialsEnvmapsRenderer
    RUNTIME_ADAPTER_HEADER WebgpuMaterialsEnvmapsRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuMaterialsEnvmapsRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuMaterialsEnvmaps/WebgpuMaterialsEnvmapsRuntimeAdapter.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuMaterialsEnvmaps"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuMaterialsEnvmaps")

target_link_libraries(
    GVMThree_WebgpuMaterialsEnvmaps_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(
    GVMThree_WebgpuMaterialsEnvmaps_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")

gvm_add_three_sample_shard(
    NAME WebgpuMaterialsDisplacementmap
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuMaterialsDisplacementmap/WebgpuMaterialsDisplacementmap.hpp"
    RENDERER_TYPE WebgpuMaterialsDisplacementmapRenderer
    RENDERER_FACTORY makeWebgpuMaterialsDisplacementmapRenderer
    RUNTIME_ADAPTER_HEADER WebgpuMaterialsDisplacementmapRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuMaterialsDisplacementmapRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuMaterialsDisplacementmap/WebgpuMaterialsDisplacementmapRuntimeAdapter.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuMaterialsDisplacementmap"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuMaterialsDisplacementmap")

target_link_libraries(
    GVMThree_WebgpuMaterialsDisplacementmap_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(
    GVMThree_WebgpuMaterialsDisplacementmap_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")

gvm_add_three_sample_shard(
    NAME WebgpuMaterialsTransmission
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuMaterialsTransmission/WebgpuMaterialsTransmission.hpp"
    RENDERER_TYPE WebgpuMaterialsTransmissionRenderer
    RENDERER_FACTORY makeWebgpuMaterialsTransmissionRenderer
    RUNTIME_ADAPTER_HEADER WebgpuMaterialsTransmissionRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuMaterialsTransmissionRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuMaterialsTransmission/WebgpuMaterialsTransmissionRuntimeAdapter.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuMaterialsTransmission"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuMaterialsDisplacementmap"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuMaterialsTransmission"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuMaterialsDisplacementmap")

target_link_libraries(
    GVMThree_WebgpuMaterialsTransmission_LegacyApp
    PRIVATE JPEG::JPEG "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(
    GVMThree_WebgpuMaterialsTransmission_ExperimentalApp
    PRIVATE JPEG::JPEG "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_compile_definitions(
    GVMThree_WebgpuMaterialsTransmission_LegacyApp
    PRIVATE GVM_THREE_USE_LIBJPEG_TURBO=1)
target_compile_definitions(
    GVMThree_WebgpuMaterialsTransmission_ExperimentalApp
    PRIVATE GVM_THREE_USE_LIBJPEG_TURBO=1)

gvm_add_three_sample_shard(
    NAME WebgpuParallaxUv
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuParallaxUv/WebgpuParallaxUv.hpp"
    RENDERER_TYPE WebgpuParallaxUvRenderer
    RENDERER_FACTORY makeWebgpuParallaxUvRenderer
    RUNTIME_ADAPTER_HEADER WebgpuParallaxUvRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuParallaxUvRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuParallaxUv/WebgpuParallaxUvRuntimeAdapter.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuParallaxUv"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/ThreeCompat"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuParallaxUv")

target_link_libraries(
    GVMThree_WebgpuParallaxUv_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(
    GVMThree_WebgpuParallaxUv_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")

gvm_add_three_sample_shard(
    NAME MiscUvTests
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/MiscUvTests/MiscUvTests.hpp"
    RENDERER_TYPE MiscUvTestsRenderer
    RENDERER_FACTORY makeMiscUvTestsRenderer
    RUNTIME_ADAPTER_HEADER MiscUvTestsRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::MiscUvTestsRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MiscUvTests/MiscUvTestsRuntimeAdapter.mm"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MiscUvTests"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/MiscUvTests"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/MiscUvTests")

target_link_libraries(
    GVMThree_MiscUvTests_LegacyApp
    PRIVATE "-framework CoreGraphics" "-framework CoreText" "-framework ImageIO" "-lcompression")
target_link_libraries(
    GVMThree_MiscUvTests_ExperimentalApp
    PRIVATE "-framework CoreGraphics" "-framework CoreText" "-framework ImageIO" "-lcompression")
target_compile_definitions(
    GVMThree_MiscUvTests_LegacyApp
    PRIVATE GVM_THREE_SAMPLE_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(
    GVMThree_MiscUvTests_ExperimentalApp
    PRIVATE GVM_THREE_SAMPLE_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}")

gvm_add_three_sample_shard(
    NAME WebgpuTslRagingSea
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuTslRagingSea/WebgpuTslRagingSea.hpp"
    RENDERER_TYPE WebgpuTslRagingSeaRenderer
    RENDERER_FACTORY makeWebgpuTslRagingSeaRenderer
    RUNTIME_ADAPTER_HEADER WebgpuTslRagingSeaRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuTslRagingSeaRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuTslRagingSea/WebgpuTslRagingSeaRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuTslRagingSea"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuTslRagingSea")

gvm_add_three_sample_shard(
    NAME Phase1WebgpuComputeReduceSimple
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuComputeReduce/WebgpuComputeReduce.hpp"
    RENDERER_TYPE Phase1WebgpuComputeReduceSimpleRenderer
    RENDERER_FACTORY makePhase1WebgpuComputeReduceSimpleRenderer
    RUNTIME_ADAPTER_HEADER WebgpuComputeReduceRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuComputeReduceRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuComputeReduce/WebgpuComputeReduceRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuComputeReduce"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuComputeReduce")

gvm_add_three_sample_shard(
    NAME Phase1WebgpuPostprocessingRadialBlurRenderSet
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebgpuPostprocessingRadialBlurRenderSet/Phase1WebgpuPostprocessingRadialBlurRenderSet.hpp"
    RENDERER_TYPE WebgpuPostprocessingRadialBlurRenderer
    RENDERER_FACTORY makeWebgpuPostprocessingRadialBlurRenderer
    RUNTIME_ADAPTER_HEADER WebgpuPostprocessingRadialBlurRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuPostprocessingRadialBlurRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuPostprocessingRadialBlur/WebgpuPostprocessingRadialBlurRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuPostprocessingRadialBlur"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebgpuPostprocessingRadialBlurRenderSet")

gvm_add_three_sample_shard(
    NAME Phase1WebglShadersSkyRenderSet
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebglShadersSkyRenderSet/Phase1WebglShadersSkyRenderSet.hpp"
    RENDERER_TYPE Phase1WebglShadersSkyRenderSetRenderer
    RENDERER_FACTORY makePhase1WebglShadersSkyRenderSetRenderer
    RUNTIME_ADAPTER_HEADER Phase1SkyRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::Phase1SkyRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1Sky/Phase1SkyRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1Sky"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1SkyShared"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebglShadersSkyRenderSet"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1SkyShared")
target_compile_definitions(
    GVMThree_Phase1WebglShadersSkyRenderSet_LegacyApp
    PRIVATE GVM_WEBGL_SKY_ADAPTER=1)
target_compile_definitions(
    GVMThree_Phase1WebglShadersSkyRenderSet_ExperimentalApp
    PRIVATE GVM_WEBGL_SKY_ADAPTER=1)

gvm_add_three_sample_shard(
    NAME Phase1WebgpuSkyRenderSet
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebgpuSkyRenderSet/Phase1WebgpuSkyRenderSet.hpp"
    RENDERER_TYPE Phase1WebgpuSkyRenderSetRenderer
    RENDERER_FACTORY makePhase1WebgpuSkyRenderSetRenderer
    RUNTIME_ADAPTER_HEADER Phase1SkyRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::Phase1SkyRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1Sky/Phase1SkyRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1Sky"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1SkyShared"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebgpuSkyRenderSet"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1SkyShared")
target_compile_definitions(
    GVMThree_Phase1WebgpuSkyRenderSet_LegacyApp
    PRIVATE GVM_WEBGPU_SKY_ADAPTER=1)
target_compile_definitions(
    GVMThree_Phase1WebgpuSkyRenderSet_ExperimentalApp
    PRIVATE GVM_WEBGPU_SKY_ADAPTER=1)

gvm_add_three_sample_shard(
    NAME Phase1WebglVolumePerlinRenderSet
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebglVolumePerlinRenderSet/Phase1WebglVolumePerlinRenderSet.hpp"
    RENDERER_TYPE Phase1WebglVolumePerlinRenderSetRenderer
    RENDERER_FACTORY makePhase1WebglVolumePerlinRenderSetRenderer
    RUNTIME_ADAPTER_HEADER Phase1VolumePerlinRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::Phase1VolumePerlinRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1VolumePerlin/Phase1VolumePerlinRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1VolumePerlin"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1VolumePerlinShared"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebglVolumePerlinRenderSet"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1VolumePerlinShared")
target_compile_definitions(
    GVMThree_Phase1WebglVolumePerlinRenderSet_LegacyApp
    PRIVATE GVM_WEBGL_VOLUME_PERLIN_ADAPTER=1)
target_compile_definitions(
    GVMThree_Phase1WebglVolumePerlinRenderSet_ExperimentalApp
    PRIVATE GVM_WEBGL_VOLUME_PERLIN_ADAPTER=1)

gvm_add_three_sample_shard(
    NAME Phase1WebgpuVolumePerlinRenderSet
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebgpuVolumePerlinRenderSet/Phase1WebgpuVolumePerlinRenderSet.hpp"
    RENDERER_TYPE Phase1WebgpuVolumePerlinRenderSetRenderer
    RENDERER_FACTORY makePhase1WebgpuVolumePerlinRenderSetRenderer
    RUNTIME_ADAPTER_HEADER Phase1VolumePerlinRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::Phase1VolumePerlinRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1VolumePerlin/Phase1VolumePerlinRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1VolumePerlin"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1VolumePerlinShared"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebgpuVolumePerlinRenderSet"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1VolumePerlinShared")
target_compile_definitions(
    GVMThree_Phase1WebgpuVolumePerlinRenderSet_LegacyApp
    PRIVATE GVM_WEBGPU_VOLUME_PERLIN_ADAPTER=1)
target_compile_definitions(
    GVMThree_Phase1WebgpuVolumePerlinRenderSet_ExperimentalApp
    PRIVATE GVM_WEBGPU_VOLUME_PERLIN_ADAPTER=1)

gvm_add_three_sample_shard(
    NAME WebgpuMultipleRendertargets
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuMultipleRendertargets/WebgpuMultipleRendertargets.hpp"
    RENDERER_TYPE WebgpuMultipleRendertargetsRenderer
    RENDERER_FACTORY makeWebgpuMultipleRendertargetsRenderer
    RUNTIME_ADAPTER_HEADER WebgpuMultipleRendertargetsRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuMultipleRendertargetsRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuMultipleRendertargets/WebgpuMultipleRendertargetsRuntimeAdapter.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuMultipleRendertargets"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuMultipleRendertargets")

target_link_libraries(
    GVMThree_WebgpuMultipleRendertargets_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(
    GVMThree_WebgpuMultipleRendertargets_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(
    GVMThree_WebgpuMultipleRendertargets_Legacy
    PRIVATE "-lcompression")
target_link_libraries(
    GVMThree_WebgpuMultipleRendertargets_Experimental
    PRIVATE "-lcompression")

gvm_add_three_sample_shard(
    NAME WebgpuMultipleRendertargetsReadback
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuMultipleRendertargetsReadback/WebgpuMultipleRendertargetsReadback.hpp"
    RENDERER_TYPE WebgpuMultipleRendertargetsReadbackRenderer
    RENDERER_FACTORY makeWebgpuMultipleRendertargetsReadbackRenderer
    RUNTIME_ADAPTER_HEADER WebgpuMultipleRendertargetsReadbackRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuMultipleRendertargetsReadbackRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuMultipleRendertargetsReadback/WebgpuMultipleRendertargetsReadbackRuntimeAdapter.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuMultipleRendertargetsReadback"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuMultipleRendertargetsReadback")

target_link_libraries(
    GVMThree_WebgpuMultipleRendertargetsReadback_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(
    GVMThree_WebgpuMultipleRendertargetsReadback_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(
    GVMThree_WebgpuMultipleRendertargetsReadback_Legacy
    PRIVATE "-lcompression")
target_link_libraries(
    GVMThree_WebgpuMultipleRendertargetsReadback_Experimental
    PRIVATE "-lcompression")

gvm_add_three_sample_shard(
    NAME WebglGeometryTerrain
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglGeometryTerrain/WebglGeometryTerrain.hpp"
    RENDERER_TYPE WebglGeometryTerrainRenderer
    RENDERER_FACTORY makeWebglGeometryTerrainRenderer
    RUNTIME_ADAPTER_HEADER WebglGeometryTerrainRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglGeometryTerrainRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGeometryTerrain/WebglGeometryTerrainRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGeometryTerrain"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglGeometryTerrain")

gvm_add_three_sample_shard(
    NAME WebglGeometryTerrainRaycast
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglGeometryTerrainRaycast/WebglGeometryTerrainRaycast.hpp"
    RENDERER_TYPE WebglGeometryTerrainRaycastRenderer
    RENDERER_FACTORY makeWebglGeometryTerrainRaycastRenderer
    RUNTIME_ADAPTER_HEADER WebglGeometryTerrainRaycastRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglGeometryTerrainRaycastRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGeometryTerrainRaycast/WebglGeometryTerrainRaycastRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGeometryTerrainRaycast"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglGeometryTerrainRaycast")

gvm_add_three_sample_shard(
    NAME WebglInteractivePoints
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglInteractivePoints/WebglInteractivePoints.hpp"
    RENDERER_TYPE WebglInteractivePointsRenderer
    RENDERER_FACTORY makeWebglInteractivePointsRenderer
    RUNTIME_ADAPTER_HEADER WebglInteractivePointsRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglInteractivePointsRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglInteractivePoints/WebglInteractivePointsRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglInteractivePoints"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglInteractivePoints")

gvm_add_three_sample_shard(
    NAME WebglBuffergeometryLinesIndexed
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglBuffergeometryLinesIndexed/WebglBuffergeometryLinesIndexed.hpp"
    RENDERER_TYPE WebglBuffergeometryLinesIndexedRenderer
    RENDERER_FACTORY makeWebglBuffergeometryLinesIndexedRenderer
    RUNTIME_ADAPTER_HEADER WebglBuffergeometryLinesIndexedRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglBuffergeometryLinesIndexedRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglBuffergeometryLinesIndexed/WebglBuffergeometryLinesIndexedRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglBuffergeometryLinesIndexed"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglBuffergeometryLinesIndexed")

gvm_add_three_sample_shard(
    NAME WebglBuffergeometryDrawrange
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglBuffergeometryDrawrange/WebglBuffergeometryDrawrange.hpp"
    RENDERER_TYPE WebglBuffergeometryDrawrangeRenderer
    RENDERER_FACTORY makeWebglBuffergeometryDrawrangeRenderer
    RUNTIME_ADAPTER_HEADER WebglBuffergeometryDrawrangeRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglBuffergeometryDrawrangeRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglBuffergeometryDrawrange/WebglBuffergeometryDrawrangeRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglBuffergeometryDrawrange"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglBuffergeometryDrawrange")

target_link_libraries(GVMThree_WebglInteractivePoints_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(GVMThree_WebglInteractivePoints_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")

gvm_add_three_sample_shard(
    NAME WebglPointsSprites
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglPointsSprites/WebglPointsSprites.hpp"
    RENDERER_TYPE WebglPointsSpritesRenderer
    RENDERER_FACTORY makeWebglPointsSpritesRenderer
    RUNTIME_ADAPTER_HEADER WebglPointsSpritesRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglPointsSpritesRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPointsSprites/WebglPointsSpritesRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPointsSprites"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglPointsSprites")

target_link_libraries(GVMThree_WebglPointsSprites_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(GVMThree_WebglPointsSprites_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")

gvm_add_three_sample_shard(
    NAME WebgpuInstanceSprites
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuInstanceSprites/WebgpuInstanceSprites.hpp"
    RENDERER_TYPE WebgpuInstanceSpritesRenderer
    RENDERER_FACTORY makeWebgpuInstanceSpritesRenderer
    RUNTIME_ADAPTER_HEADER WebgpuInstanceSpritesRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuInstanceSpritesRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuInstanceSprites/WebgpuInstanceSpritesRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuInstanceSprites"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuInstanceSprites")

target_link_libraries(GVMThree_WebgpuInstanceSprites_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(GVMThree_WebgpuInstanceSprites_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")

gvm_add_three_sample_shard(
    NAME WebglGeometryConvex
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglGeometryConvex/WebglGeometryConvex.hpp"
    RENDERER_TYPE WebglGeometryConvexRenderer
    RENDERER_FACTORY makeWebglGeometryConvexRenderer
    RUNTIME_ADAPTER_HEADER WebglGeometryConvexRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglGeometryConvexRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGeometryConvex/WebglGeometryConvexRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGeometryConvex"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglGeometryConvex")

target_link_libraries(
    GVMThree_WebglGeometryConvex_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(
    GVMThree_WebglGeometryConvex_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(
    GVMThree_WebglGeometryConvex_Legacy
    PRIVATE "-lcompression")
target_link_libraries(
    GVMThree_WebglGeometryConvex_Experimental
    PRIVATE "-lcompression")

gvm_add_three_sample_shard(
    NAME WebglGeometryTeapot
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglGeometryTeapot/WebglGeometryTeapot.hpp"
    RENDERER_TYPE WebglGeometryTeapotRenderer
    RENDERER_FACTORY makeWebglGeometryTeapotRenderer
    RUNTIME_ADAPTER_HEADER WebglGeometryTeapotRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglGeometryTeapotRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGeometryTeapot/WebglGeometryTeapotRuntimeAdapter.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGeometryTeapot"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglGeometryTeapot")
target_link_libraries(
    GVMThree_WebglGeometryTeapot_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(
    GVMThree_WebglGeometryTeapot_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(
    GVMThree_WebglGeometryTeapot_Legacy
    PRIVATE "-lcompression")
target_link_libraries(
    GVMThree_WebglGeometryTeapot_Experimental
    PRIVATE "-lcompression")

gvm_add_three_sample_shard(
    NAME Phase1WebglPostprocessingAfterimageRenderSet
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebglPostprocessingAfterimageRenderSet/Phase1WebglPostprocessingAfterimageRenderSet.hpp"
    RENDERER_TYPE Phase1WebglPostprocessingAfterimageRenderSetRenderer
    RENDERER_FACTORY makePhase1WebglPostprocessingAfterimageRenderSetRenderer
    RUNTIME_ADAPTER_HEADER WebglPostprocessingAfterimageRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglPostprocessingAfterimageRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPostprocessingAfterimage/WebglPostprocessingAfterimageRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPostprocessingAfterimage"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebglPostprocessingAfterimageRenderSet")

gvm_add_three_sample_shard(
    NAME Phase1WebglPostprocessingSobel
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebglPostprocessingSobel/Phase1WebglPostprocessingSobel.hpp"
    RENDERER_TYPE Phase1WebglPostprocessingSobelRenderer
    RENDERER_FACTORY makePhase1WebglPostprocessingSobelRenderer
    RUNTIME_ADAPTER_HEADER WebglPostprocessingSobelRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglPostprocessingSobelRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPostprocessingSobel/WebglPostprocessingSobelRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPostprocessingSobel"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebglPostprocessingSobel")

gvm_add_three_sample_shard(
    NAME WebgpuEquirectangularScreen
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuEquirectangularScreen/WebgpuEquirectangularScreen.hpp"
    RENDERER_TYPE WebgpuEquirectangularScreenRenderer
    RENDERER_FACTORY makeWebgpuEquirectangularScreenRenderer
    RUNTIME_ADAPTER_HEADER WebgpuEquirectangularRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuEquirectangularRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuEquirectangular/WebgpuEquirectangularRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuEquirectangular"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuEquirectangularScreen")

target_link_libraries(GVMThree_WebgpuEquirectangularScreen_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics")
target_link_libraries(GVMThree_WebgpuEquirectangularScreen_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics")

gvm_add_three_sample_shard(
    NAME Phase1WebglTexture2DArraySimple
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebglTexture2DArraySimple/Phase1WebglTexture2DArraySimple.hpp"
    RENDERER_TYPE Phase1WebglTexture2DArraySimpleRenderer
    RENDERER_FACTORY makePhase1WebglTexture2DArraySimpleRenderer
    RUNTIME_ADAPTER_HEADER Texture2DArrayRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::Texture2DArrayRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1Texture2DArray/Texture2DArrayRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1Texture2DArray"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebglTexture2DArraySimple")

gvm_add_three_sample_shard(
    NAME Phase1WebgpuTextures2DArraySimple
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebgpuTextures2DArraySimple/Phase1WebgpuTextures2DArraySimple.hpp"
    RENDERER_TYPE Phase1WebgpuTextures2DArraySimpleRenderer
    RENDERER_FACTORY makePhase1WebgpuTextures2DArraySimpleRenderer
    RUNTIME_ADAPTER_HEADER Texture2DArrayRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::Texture2DArrayRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1Texture2DArray/Texture2DArrayRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1Texture2DArray"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebgpuTextures2DArraySimple")

target_link_libraries(GVMThree_Phase1WebglTexture2DArraySimple_LegacyApp
    PRIVATE compression)
target_link_libraries(GVMThree_Phase1WebglTexture2DArraySimple_ExperimentalApp
    PRIVATE compression)
target_link_libraries(GVMThree_Phase1WebgpuTextures2DArraySimple_LegacyApp
    PRIVATE compression)
target_link_libraries(GVMThree_Phase1WebgpuTextures2DArraySimple_ExperimentalApp
    PRIVATE compression)

gvm_add_three_sample_shard(
    NAME Phase1WebglTexture2DArrayCompressedSimple
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebglTexture2DArrayCompressedSimple/Phase1WebglTexture2DArrayCompressedSimple.hpp"
    RENDERER_TYPE Phase1WebglTexture2DArrayCompressedSimpleRenderer
    RENDERER_FACTORY makePhase1WebglTexture2DArrayCompressedSimpleRenderer
    RUNTIME_ADAPTER_HEADER Texture2DArrayCompressedRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::Texture2DArrayCompressedRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1Texture2DArrayCompressed/Texture2DArrayCompressedRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1Texture2DArrayCompressed"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebglTexture2DArrayCompressedSimple")

gvm_add_three_sample_shard(
    NAME Phase1WebgpuTextures2DArrayCompressedSimple
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebgpuTextures2DArrayCompressedSimple/Phase1WebgpuTextures2DArrayCompressedSimple.hpp"
    RENDERER_TYPE Phase1WebgpuTextures2DArrayCompressedSimpleRenderer
    RENDERER_FACTORY makePhase1WebgpuTextures2DArrayCompressedSimpleRenderer
    RUNTIME_ADAPTER_HEADER Texture2DArrayCompressedRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::Texture2DArrayCompressedRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1Texture2DArrayCompressed/Texture2DArrayCompressedRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1Texture2DArrayCompressed"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebgpuTextures2DArrayCompressedSimple")

gvm_add_three_sample_shard(
    NAME WebglTexture2DArrayLayerUpdate
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglTexture2DArrayLayerUpdate/WebglTexture2DArrayLayerUpdate.hpp"
    RENDERER_TYPE WebglTexture2DArrayLayerUpdateRenderer
    RENDERER_FACTORY makeWebglTexture2DArrayLayerUpdateRenderer
    RUNTIME_ADAPTER_HEADER WebglTexture2DArrayLayerUpdateRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglTexture2DArrayLayerUpdateRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglTexture2DArrayLayerUpdate/WebglTexture2DArrayLayerUpdateRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglTexture2DArrayLayerUpdate"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglTexture2DArrayLayerUpdate")

gvm_add_three_sample_shard(
    NAME WebglBuffergeometryInstancingInterleaved
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglBuffergeometryInstancingInterleaved/WebglBuffergeometryInstancingInterleaved.hpp"
    RENDERER_TYPE WebglBuffergeometryInstancingInterleavedRenderer
    RENDERER_FACTORY makeWebglBuffergeometryInstancingInterleavedRenderer
    RUNTIME_ADAPTER_HEADER BuffergeometryInterleavedRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::BuffergeometryInterleavedRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/TexturedBoxSampleData.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1BuffergeometryClosure/BuffergeometryInterleavedRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1BuffergeometryClosure"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglBuffergeometryInstancingInterleaved")

target_link_libraries(
    GVMThree_WebglBuffergeometryInstancingInterleaved_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics")
target_link_libraries(
    GVMThree_WebglBuffergeometryInstancingInterleaved_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics")

gvm_add_three_sample_shard(
    NAME WebglBuffergeometryInstancingBillboards
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglBuffergeometryInstancingBillboards/WebglBuffergeometryInstancingBillboards.hpp"
    RENDERER_TYPE WebglBuffergeometryInstancingBillboardsRenderer
    RENDERER_FACTORY makeWebglBuffergeometryInstancingBillboardsRenderer
    RUNTIME_ADAPTER_HEADER BuffergeometryBillboardsRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::BuffergeometryBillboardsRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/TexturedBoxSampleData.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1BuffergeometryClosure/BuffergeometryBillboardsRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1BuffergeometryClosure"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglBuffergeometryInstancingBillboards")

target_link_libraries(
    GVMThree_WebglBuffergeometryInstancingBillboards_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(
    GVMThree_WebglBuffergeometryInstancingBillboards_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(
    GVMThree_WebglBuffergeometryInstancingBillboards_Legacy
    PRIVATE "-lcompression")
target_link_libraries(
    GVMThree_WebglBuffergeometryInstancingBillboards_Experimental
    PRIVATE "-lcompression")

gvm_add_three_sample_shard(
    NAME WebglBuffergeometryCustomAttributesParticles
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglBuffergeometryCustomAttributesParticles/WebglBuffergeometryCustomAttributesParticles.hpp"
    RENDERER_TYPE WebglBuffergeometryCustomAttributesParticlesRenderer
    RENDERER_FACTORY makeWebglBuffergeometryCustomAttributesParticlesRenderer
    RUNTIME_ADAPTER_HEADER BuffergeometryCustomAttributesParticlesRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::BuffergeometryCustomAttributesParticlesRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1BuffergeometryClosure/BuffergeometryCustomAttributesParticlesRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1BuffergeometryClosure"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglBuffergeometryCustomAttributesParticles")

target_link_libraries(
    GVMThree_WebglBuffergeometryCustomAttributesParticles_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(
    GVMThree_WebglBuffergeometryCustomAttributesParticles_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
gvm_add_three_sample_shard(
    NAME WebglReversedDepthBufferRenderSet
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglReversedDepthBufferRenderSet/WebglReversedDepthBufferRenderSet.hpp"
    RENDERER_TYPE WebglReversedDepthBufferRenderer
    RENDERER_FACTORY makeWebglReversedDepthBufferRenderer
    RUNTIME_ADAPTER_HEADER WebglReversedDepthRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglReversedDepthRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1ReversedDepth/WebglReversedDepthRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1ReversedDepth"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglReversedDepthBufferRenderSet")

gvm_add_three_sample_shard(
    NAME WebgpuReversedDepthBufferRenderSet
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuReversedDepthBufferRenderSet/WebgpuReversedDepthBufferRenderSet.hpp"
    RENDERER_TYPE WebgpuReversedDepthBufferRenderer
    RENDERER_FACTORY makeWebgpuReversedDepthBufferRenderer
    RUNTIME_ADAPTER_HEADER WebgpuReversedDepthRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuReversedDepthRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1ReversedDepth/WebgpuReversedDepthRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1ReversedDepth"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuReversedDepthBufferRenderSet")

gvm_add_three_sample_shard(
    NAME Phase1WebgpuTexturesPartialUpdateSimple
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebgpuTexturesPartialUpdateSimple/Phase1WebgpuTexturesPartialUpdateSimple.hpp"
    RENDERER_TYPE Phase1WebgpuTexturesPartialUpdateSimpleRenderer
    RENDERER_FACTORY makePhase1WebgpuTexturesPartialUpdateSimpleRenderer
    RUNTIME_ADAPTER_HEADER WebgpuTexturesPartialUpdateRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuTexturesPartialUpdateRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuTexturesPartialUpdate/WebgpuTexturesPartialUpdateRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuTexturesPartialUpdate"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebgpuTexturesPartialUpdateSimple")

target_link_libraries(GVMThree_Phase1WebgpuTexturesPartialUpdateSimple_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics")
target_link_libraries(GVMThree_Phase1WebgpuTexturesPartialUpdateSimple_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics")

gvm_add_three_sample_shard(
    NAME WebgpuProceduralTexture
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuProceduralTexture/WebgpuProceduralTexture.hpp"
    RENDERER_TYPE WebgpuProceduralTextureRenderer
    RENDERER_FACTORY makeWebgpuProceduralTextureRenderer
    RUNTIME_ADAPTER_HEADER WebgpuProceduralTextureRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuProceduralTextureRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuProceduralTexture/WebgpuProceduralTextureRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuProceduralTexture"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuProceduralTexture")

gvm_add_three_sample_shard(
    NAME Phase1WebglPanoramaEquirectangular
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebglPanoramaEquirectangular/Phase1WebglPanoramaEquirectangular.hpp"
    RENDERER_TYPE Phase1WebglPanoramaEquirectangularRenderer
    RENDERER_FACTORY makePhase1WebglPanoramaEquirectangularRenderer
    RUNTIME_ADAPTER_HEADER WebglPanoramaEquirectangularRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglPanoramaEquirectangularRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPanoramaEquirectangular/WebglPanoramaEquirectangularRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPanoramaEquirectangular"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebglPanoramaEquirectangular")

target_link_libraries(GVMThree_Phase1WebglPanoramaEquirectangular_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics")
target_link_libraries(GVMThree_Phase1WebglPanoramaEquirectangular_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics")

gvm_add_three_sample_shard(
    NAME WebglPanoramaCube
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglPanoramaCube/WebglPanoramaCube.hpp"
    RENDERER_TYPE WebglPanoramaCubeRenderer
    RENDERER_FACTORY makeWebglPanoramaCubeRenderer
    RUNTIME_ADAPTER_HEADER WebglPanoramaCubeRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglPanoramaCubeRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/TexturedBoxSampleData.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPanoramaCube/WebglPanoramaCubeRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPanoramaCube"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglPanoramaCube")

target_link_libraries(GVMThree_WebglPanoramaCube_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" compression)
target_link_libraries(GVMThree_WebglPanoramaCube_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" compression)

gvm_add_three_sample_shard(
    NAME WebglLoaderTextureTga
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglLoaderTextureTga/WebglLoaderTextureTga.hpp"
    RENDERER_TYPE WebglLoaderTextureTgaRenderer
    RENDERER_FACTORY makeWebglLoaderTextureTgaRenderer
    RUNTIME_ADAPTER_HEADER WebglLoaderTextureTgaRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglLoaderTextureTgaRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/TexturedBoxSampleData.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLoaderTextureTga/WebglLoaderTextureTgaRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLoaderTextureTga"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglLoaderTextureTga")

target_link_libraries(GVMThree_WebglLoaderTextureTga_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" compression)
target_link_libraries(GVMThree_WebglLoaderTextureTga_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" compression)

gvm_add_three_sample_shard(
    NAME Phase1WebglMaterialsTextureAnisotropy
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebglMaterialsTextureAnisotropy/Phase1WebglMaterialsTextureAnisotropy.hpp"
    RENDERER_TYPE Phase1WebglMaterialsTextureAnisotropyRenderer
    RENDERER_FACTORY makePhase1WebglMaterialsTextureAnisotropyRenderer
    RUNTIME_ADAPTER_HEADER TextureAnisotropyRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::TextureAnisotropyRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureAnisotropy/TextureAnisotropyRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureAnisotropy"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebglMaterialsTextureAnisotropy")

gvm_add_three_sample_shard(
    NAME Phase1WebgpuTexturesAnisotropy
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebgpuTexturesAnisotropy/Phase1WebgpuTexturesAnisotropy.hpp"
    RENDERER_TYPE Phase1WebgpuTexturesAnisotropyRenderer
    RENDERER_FACTORY makePhase1WebgpuTexturesAnisotropyRenderer
    RUNTIME_ADAPTER_HEADER TextureAnisotropyRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::TextureAnisotropyRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureAnisotropy/TextureAnisotropyRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureAnisotropy"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1WebgpuTexturesAnisotropy")

gvm_add_three_sample_shard(
    NAME WebgpuTexturegrad
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuTexturegrad/WebgpuTexturegrad.hpp"
    RENDERER_TYPE WebgpuTexturegradRenderer
    RENDERER_FACTORY makeWebgpuTexturegradRenderer
    RUNTIME_ADAPTER_HEADER WebgpuTexturegradRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuTexturegradRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuTexturegrad/WebgpuTexturegradRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuTexturegrad"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuTexturegrad")

target_link_libraries(GVMThree_WebgpuTexturegrad_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics")
target_link_libraries(GVMThree_WebgpuTexturegrad_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics")

gvm_add_three_sample_shard(
    NAME WebgpuComputeTexturePingpong
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuComputeTexturePingpong/WebgpuComputeTexturePingpong.hpp"
    RENDERER_TYPE WebgpuComputeTexturePingpongRenderer
    RENDERER_FACTORY makeWebgpuComputeTexturePingpongRenderer
    RUNTIME_ADAPTER_HEADER WebgpuComputeTexturePingpongRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuComputeTexturePingpongRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuComputeTexturePingpong/WebgpuComputeTexturePingpongRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuComputeTexturePingpong"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuComputeTexturePingpong")

gvm_add_three_sample_shard(
    NAME Phase1GeometryRenderSet
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1GeometryRenderSet/Phase1GeometryRenderSet.hpp"
    RENDERER_TYPE Phase1GeometryRenderSetRenderer
    RENDERER_FACTORY makePhase1GeometryRenderSetRenderer
    RUNTIME_ADAPTER_HEADER WebglGeometryExtrudeShapesRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglGeometryExtrudeShapesRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1GeometryRenderSet/ExtrudeGeometry.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1GeometryRenderSet/WebglGeometryExtrudeShapesRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1GeometryRenderSet"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1GeometryRenderSet")

gvm_add_three_sample_shard(
    NAME WebglGeometries
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglGeometries/WebglGeometries.hpp"
    RENDERER_TYPE WebglGeometriesRenderer
    RENDERER_FACTORY makeWebglGeometriesRenderer
    RUNTIME_ADAPTER_HEADER WebglGeometriesRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglGeometriesRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGeometries/WebglGeometriesBundle.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGeometries/WebglGeometriesRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGeometries"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglGeometries")

target_compile_definitions(GVMThree_WebglGeometries_LegacyApp PRIVATE
    GVM_THREE_SAMPLE_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(GVMThree_WebglGeometries_ExperimentalApp PRIVATE
    GVM_THREE_SAMPLE_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(GVMThree_WebglGeometries_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(GVMThree_WebglGeometries_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")

gvm_add_three_sample_shard(
    NAME WebglGeometryNurbs
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglGeometryNurbs/WebglGeometryNurbs.hpp"
    RENDERER_TYPE WebglGeometryNurbsRenderer
    RENDERER_FACTORY makeWebglGeometryNurbsRenderer
    RUNTIME_ADAPTER_HEADER WebglGeometryNurbsRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglGeometryNurbsRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGeometryNurbs/WebglGeometryNurbsRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGeometryNurbs"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglGeometryNurbs")

target_link_libraries(GVMThree_WebglGeometryNurbs_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(GVMThree_WebglGeometryNurbs_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")

gvm_add_three_sample_shard(
    NAME WebglGeometryExtrudeSplines
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglGeometryExtrudeSplines/WebglGeometryExtrudeSplines.hpp"
    RENDERER_TYPE WebglGeometryExtrudeSplinesRenderer
    RENDERER_FACTORY makeWebglGeometryExtrudeSplinesRenderer
    RUNTIME_ADAPTER_HEADER WebglGeometryExtrudeSplinesRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglGeometryExtrudeSplinesRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGeometryExtrudeSplines/WebglGeometryExtrudeSplinesRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGeometryExtrudeSplines"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglGeometryExtrudeSplines")

gvm_add_three_sample_shard(
    NAME WebglMorphtargetsHorse
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMorphtargetsHorse/WebglMorphtargetsHorse.hpp"
    RENDERER_TYPE WebglMorphtargetsHorseRenderer
    RENDERER_FACTORY makeWebglMorphtargetsHorseRenderer
    RUNTIME_ADAPTER_HEADER WebglMorphtargetsHorseRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglMorphtargetsHorseRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMorphtargetsHorse/WebglMorphtargetsHorseRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMorphtargetsHorse"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMorphtargetsHorse")

gvm_add_three_sample_shard(
    NAME WebgpuInstancingMorph
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuInstancingMorph/WebgpuInstancingMorph.hpp"
    RENDERER_TYPE WebgpuInstancingMorphRenderer
    RENDERER_FACTORY makeWebgpuInstancingMorphRenderer
    RUNTIME_ADAPTER_HEADER WebgpuInstancingMorphRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuInstancingMorphRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/HorseGlb/HorseGlbAsset.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuInstancingMorph/WebgpuInstancingMorphRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/HorseGlb"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuInstancingMorph"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuInstancingMorph")

gvm_add_three_sample_shard(
    NAME WebglInstancingMorph
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglInstancingMorph/WebglInstancingMorph.hpp"
    RENDERER_TYPE WebglInstancingMorphRenderer
    RENDERER_FACTORY makeWebglInstancingMorphRenderer
    RUNTIME_ADAPTER_HEADER WebglInstancingMorphRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglInstancingMorphRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/HorseGlb/HorseGlbAsset.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglInstancingMorph/WebglInstancingMorphRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/HorseGlb"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglInstancingMorph"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglInstancingMorph")

gvm_add_three_sample_shard(
    NAME WebglGeometryColorsLookuptable
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglGeometryColorsLookuptable/WebglGeometryColorsLookuptable.hpp"
    RENDERER_TYPE WebglGeometryColorsLookuptableRenderer
    RENDERER_FACTORY makeWebglGeometryColorsLookuptableRenderer
    RUNTIME_ADAPTER_HEADER WebglGeometryColorsLookuptableRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglGeometryColorsLookuptableRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGeometryColorsLookuptable/WebglGeometryColorsLookuptableRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGeometryColorsLookuptable"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglGeometryColorsLookuptable")

gvm_add_three_sample_shard(
    NAME WebgpuTexturegather
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuTexturegather/WebgpuTexturegather.hpp"
    RENDERER_TYPE WebgpuTexturegatherRenderer
    RENDERER_FACTORY makeWebgpuTexturegatherRenderer
    RUNTIME_ADAPTER_HEADER WebgpuTexturegatherRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuTexturegatherRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuTexturegather/WebgpuTexturegatherRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuTexturegather"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuTexturegather")

gvm_add_three_sample_shard(
    NAME WebgpuSkinning
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuSkinning/WebgpuSkinning.hpp"
    RENDERER_TYPE WebgpuSkinningRenderer
    RENDERER_FACTORY makeWebgpuSkinningRenderer
    RUNTIME_ADAPTER_HEADER WebgpuSkinningRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuSkinningRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MichelleGlb/MichelleGlbAsset.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuSkinning/WebgpuSkinningRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MichelleGlb"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuSkinning"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuSkinning")

target_link_libraries(GVMThree_WebgpuSkinning_LegacyApp
    PRIVATE nlohmann_json::nlohmann_json
            "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(GVMThree_WebgpuSkinning_ExperimentalApp
    PRIVATE nlohmann_json::nlohmann_json
            "-framework ImageIO" "-framework CoreGraphics" "-lcompression")

gvm_add_three_sample_shard(
    NAME WebgpuSkinningInstancing
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuSkinningInstancing/WebgpuSkinningInstancing.hpp"
    RENDERER_TYPE WebgpuSkinningInstancingRenderer
    RENDERER_FACTORY makeWebgpuSkinningInstancingRenderer
    RUNTIME_ADAPTER_HEADER WebgpuSkinningInstancingRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuSkinningInstancingRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MichelleGlb/MichelleGlbAsset.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/TexturedBoxSampleData.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuSkinningInstancing/WebgpuSkinningInstancingRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MichelleGlb"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuSkinningInstancing"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuSkinningInstancing")

target_link_libraries(GVMThree_WebgpuSkinningInstancing_LegacyApp
    PRIVATE nlohmann_json::nlohmann_json
            "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(GVMThree_WebgpuSkinningInstancing_ExperimentalApp
    PRIVATE nlohmann_json::nlohmann_json
            "-framework ImageIO" "-framework CoreGraphics" "-lcompression")

gvm_add_three_sample_shard(
    NAME WebglTslSkinning
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglTslSkinning/WebglTslSkinning.hpp"
    RENDERER_TYPE WebglTslSkinningRenderer
    RENDERER_FACTORY makeWebglTslSkinningRenderer
    RUNTIME_ADAPTER_HEADER WebglTslSkinningRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglTslSkinningRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MichelleGlb/MichelleGlbAsset.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglTslSkinning/WebglTslSkinningRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MichelleGlb"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglTslSkinning"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglTslSkinning")

target_link_libraries(GVMThree_WebglTslSkinning_LegacyApp
    PRIVATE nlohmann_json::nlohmann_json
            "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(GVMThree_WebglTslSkinning_ExperimentalApp
    PRIVATE nlohmann_json::nlohmann_json
            "-framework ImageIO" "-framework CoreGraphics" "-lcompression")

gvm_add_three_sample_shard(
    NAME WebgpuSkinningPoints
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuSkinningPoints/WebgpuSkinningPoints.hpp"
    RENDERER_TYPE WebgpuSkinningPointsRenderer
    RENDERER_FACTORY makeWebgpuSkinningPointsRenderer
    RUNTIME_ADAPTER_HEADER WebgpuSkinningPointsRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuSkinningPointsRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MichelleGlb/MichelleGlbAsset.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuSkinningPoints/WebgpuSkinningPointsRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MichelleGlb"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuSkinningPoints"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuSkinningPoints")

target_link_libraries(GVMThree_WebgpuSkinningPoints_LegacyApp
    PRIVATE nlohmann_json::nlohmann_json
            "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(GVMThree_WebgpuSkinningPoints_ExperimentalApp
    PRIVATE nlohmann_json::nlohmann_json
            "-framework ImageIO" "-framework CoreGraphics" "-lcompression")

gvm_add_three_sample_shard(
    NAME WebglShaderLava
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglShaderLava/WebglShaderLava.hpp"
    RENDERER_TYPE WebglShaderLavaRenderer
    RENDERER_FACTORY makeWebglShaderLavaRenderer
    RUNTIME_ADAPTER_HEADER WebglShaderLavaRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglShaderLavaRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglShaderLava/WebglShaderLavaRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglShaderLava"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglShaderLava")

target_link_libraries(GVMThree_WebglShaderLava_LegacyApp
    PRIVATE JPEG::JPEG "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(GVMThree_WebglShaderLava_ExperimentalApp
    PRIVATE JPEG::JPEG "-framework ImageIO" "-framework CoreGraphics" "-lcompression")

gvm_add_three_sample_shard(
    NAME WebglMaterialsBumpmap
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMaterialsBumpmap/WebglMaterialsBumpmap.hpp"
    RENDERER_TYPE WebglMaterialsBumpmapRenderer
    RENDERER_FACTORY makeWebglMaterialsBumpmapRenderer
    RUNTIME_ADAPTER_HEADER WebglMaterialsBumpmapRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglMaterialsBumpmapRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMaterialsBumpmap/WebglMaterialsBumpmapRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMaterialsBumpmap"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMaterialsBumpmap")

target_link_libraries(GVMThree_WebglMaterialsBumpmap_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(GVMThree_WebglMaterialsBumpmap_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")

gvm_add_three_sample_shard(
    NAME Phase1LoaderMddRenderSet
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1LoaderMddRenderSet/Phase1LoaderMddRenderSet.hpp"
    RENDERER_TYPE Phase1LoaderMddRenderSetRenderer
    RENDERER_FACTORY makePhase1LoaderMddRenderSetRenderer
    RUNTIME_ADAPTER_HEADER WebglLoaderMddRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglLoaderMddRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1LoaderMddRenderSet/WebglLoaderMddRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1LoaderMddRenderSet"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1LoaderMddRenderSet")

gvm_add_three_sample_shard(
    NAME WebglMorphtargets
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMorphtargets/WebglMorphtargets.hpp"
    RENDERER_TYPE WebglMorphtargetsRenderer
    RENDERER_FACTORY makeWebglMorphtargetsRenderer
    RUNTIME_ADAPTER_HEADER MorphTargetsRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::MorphTargetsRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1MorphTargets/MorphTargetsRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1MorphTargets"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMorphtargets"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1MorphTargetsRenderSet")
target_compile_definitions(GVMThree_WebglMorphtargets_LegacyApp
    PRIVATE GVM_THREE_WEBGL_MORPH_TARGETS=1)
target_compile_definitions(GVMThree_WebglMorphtargets_ExperimentalApp
    PRIVATE GVM_THREE_WEBGL_MORPH_TARGETS=1)
target_link_libraries(GVMThree_WebglMorphtargets_LegacyApp
    PRIVATE nlohmann_json::nlohmann_json)
target_link_libraries(GVMThree_WebglMorphtargets_ExperimentalApp
    PRIVATE nlohmann_json::nlohmann_json)

gvm_add_three_sample_shard(
    NAME WebgpuMorphtargets
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuMorphtargets/WebgpuMorphtargets.hpp"
    RENDERER_TYPE WebgpuMorphtargetsRenderer
    RENDERER_FACTORY makeWebgpuMorphtargetsRenderer
    RUNTIME_ADAPTER_HEADER MorphTargetsRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::MorphTargetsRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1MorphTargets/MorphTargetsRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1MorphTargets"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuMorphtargets"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1MorphTargetsRenderSet")
target_compile_definitions(GVMThree_WebgpuMorphtargets_LegacyApp
    PRIVATE GVM_THREE_WEBGPU_MORPH_TARGETS=1)
target_compile_definitions(GVMThree_WebgpuMorphtargets_ExperimentalApp
    PRIVATE GVM_THREE_WEBGPU_MORPH_TARGETS=1)
target_link_libraries(GVMThree_WebgpuMorphtargets_LegacyApp
    PRIVATE nlohmann_json::nlohmann_json)
target_link_libraries(GVMThree_WebgpuMorphtargets_ExperimentalApp
    PRIVATE nlohmann_json::nlohmann_json)

gvm_add_three_sample_shard(
    NAME WebgpuSandbox
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuSandbox/WebgpuSandbox.hpp"
    RENDERER_TYPE WebgpuSandboxRenderer
    RENDERER_FACTORY makeWebgpuSandboxRenderer
    RUNTIME_ADAPTER_HEADER WebgpuSandboxRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuSandboxRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/Ktx1ImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/ThirdParty/PowerVr/PvrTextureDecompressor.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuSandbox/WebgpuSandboxRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuSandbox"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuSandbox")

target_link_libraries(GVMThree_WebgpuSandbox_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(GVMThree_WebgpuSandbox_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")

gvm_add_three_sample_shard(
    NAME WebglHelpers
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglHelpers/WebglHelpers.hpp"
    RENDERER_TYPE WebglHelpersRenderer
    RENDERER_FACTORY makeWebglHelpersRenderer
    RUNTIME_ADAPTER_HEADER WebglHelpersRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglHelpersRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglHelpers/WebglHelpersRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglHelpers"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglHelpers")

gvm_add_three_sample_shard(
    NAME WebglInstancingDynamic
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglInstancingDynamic/WebglInstancingDynamic.hpp"
    RENDERER_TYPE WebglInstancingDynamicRenderer
    RENDERER_FACTORY makeWebglInstancingDynamicRenderer
    RUNTIME_ADAPTER_HEADER WebglInstancingDynamicRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglInstancingDynamicRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/TexturedBoxSampleData.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglInstancingDynamic/WebglInstancingDynamicRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglInstancingDynamic"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglInstancingDynamic")

target_link_libraries(GVMThree_WebglInstancingDynamic_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(GVMThree_WebglInstancingDynamic_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")

gvm_add_three_sample_shard(
    NAME WebgpuRtt
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuRtt/WebgpuRtt.hpp"
    RENDERER_TYPE WebgpuRttRenderer
    RENDERER_FACTORY makeWebgpuRttRenderer
    RUNTIME_ADAPTER_HEADER WebgpuRttRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuRttRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/TexturedBoxSampleData.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuRtt/WebgpuRttRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuRtt"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuRtt")

target_link_libraries(GVMThree_WebgpuRtt_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(GVMThree_WebgpuRtt_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")

gvm_add_three_sample_shard(
    NAME WebgpuPostprocessingDifference
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuPostprocessingDifference/WebgpuPostprocessingDifference.hpp"
    RENDERER_TYPE WebgpuPostprocessingDifferenceRenderer
    RENDERER_FACTORY makeWebgpuPostprocessingDifferenceRenderer
    RUNTIME_ADAPTER_HEADER WebgpuPostprocessingDifferenceRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuPostprocessingDifferenceRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/TexturedBoxSampleData.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuPostprocessingDifference/WebgpuPostprocessingDifferenceRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuPostprocessingDifference"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuPostprocessingDifference")

target_link_libraries(GVMThree_WebgpuPostprocessingDifference_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(GVMThree_WebgpuPostprocessingDifference_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")

gvm_add_three_sample_shard(
    NAME WebglRtt
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglRtt/WebglRtt.hpp"
    RENDERER_TYPE WebglRttRenderer
    RENDERER_FACTORY makeWebglRttRenderer
    RUNTIME_ADAPTER_HEADER WebglRttRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglRttRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/TexturedBoxSampleData.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglRtt/WebglRttRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglRtt"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglRtt")

gvm_add_three_sample_shard(
    NAME WebgpuLayers
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuLayers/WebgpuLayers.hpp"
    RENDERER_TYPE WebgpuLayersRenderer
    RENDERER_FACTORY makeWebgpuLayersRenderer
    RUNTIME_ADAPTER_HEADER WebgpuLayersRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuLayersRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuLayers/WebgpuLayersRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuLayers"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuLayers")

target_link_libraries(GVMThree_WebgpuLayers_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(GVMThree_WebgpuLayers_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")

find_program(GVM_THREE_NODE_EXECUTABLE NAMES node REQUIRED)

add_custom_target(GVMThreeSamplesVerticalSlicesFixture
    COMMAND
        "${GVM_THREE_NODE_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/VerticalSlices/run_vertical_slices.mjs"
        --binary-root "${GVM_THREE_SAMPLE_BINARY_ROOT}"
        --generated-root "${GVM_THREE_SAMPLE_GENERATED_ROOT}"
        --output-dir "${CMAKE_BINARY_DIR}/three-r185-vertical-slice-reports"
    DEPENDS
        GVMThree_SimpleRenderClass_Legacy
        GVMThree_SimpleRenderClass_Experimental
        GVMThree_FullscreenPostprocess_Legacy
        GVMThree_FullscreenPostprocess_Experimental
    COMMENT
        "Running Phase 2 ordinary RenderClass and fullscreen postprocess four-quadrant fixtures"
    VERBATIM
    USES_TERMINAL)

add_custom_target(GVMThreeSamplesRenderSetPhase0GeneratedLint
    COMMAND
        "${GVM_THREE_NODE_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/Tools/lint_generated_artifacts.mjs"
        --legacy-root "${GVM_THREE_SAMPLE_GENERATED_ROOT}/legacy"
        --experimental-root "${GVM_THREE_SAMPLE_GENERATED_ROOT}/experimental"
        --fixture RenderSetPhase0ScenePass:instancing
    DEPENDS
        GVMThree_RenderSetPhase0_Legacy
        GVMThree_RenderSetPhase0_Experimental
    COMMENT
        "Linting RenderSet Phase 0 Legacy/Experimental generated artifacts"
    VERBATIM)

add_custom_target(GVMThreeSamplesRenderSetPhase0Fixture
    COMMAND
        "${GVM_THREE_NODE_EXECUTABLE}"
        "${CMAKE_SOURCE_DIR}/tests/runners/three/node/cli.mjs"
        fixture
        --profile macos-three-r185
        --build-dir "${CMAKE_BINARY_DIR}"
        --report-json "${CMAKE_BINARY_DIR}/three-r185-fixture-reports/phase0/summary.json"
        --no-open-report true
    DEPENDS
        GVMThreeSamplesRenderSetPhase0GeneratedLint
        GVMThree_RenderSetPhase0_Legacy
        GVMThree_RenderSetPhase0_Experimental
    COMMENT
        "Running the mandatory RenderSet Phase 0 Legacy/Experimental x Metal/Vulkan gate"
    VERBATIM
    USES_TERMINAL)

if(GVM_THREE_ORACLE_ROOT)
    if(NOT IS_ABSOLUTE "${GVM_THREE_ORACLE_ROOT}")
        message(FATAL_ERROR "GVM_THREE_ORACLE_ROOT must be an absolute path when configured.")
    endif()

    add_custom_target(GVMThreeSamplesWebglInstancingRaycastFixture
        COMMAND
            "${GVM_THREE_NODE_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1InstancingRaycast/run_webgl_instancing_raycast.mjs"
            --binary-root "${GVM_THREE_SAMPLE_BINARY_ROOT}"
            --generated-root "${GVM_THREE_SAMPLE_GENERATED_ROOT}"
            --oracle-root "${GVM_THREE_ORACLE_ROOT}"
            --output-dir "${CMAKE_BINARY_DIR}/three-r185-webgl-instancing-raycast-reports"
            --hit-input-replay
                "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1InstancingRaycast/Inputs/webgl_instancing_raycast_hit.json"
            --reduced-input-replay
                "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1InstancingRaycast/Inputs/webgl_instancing_raycast_count_125.json"
        DEPENDS
            GVMThree_WebglInstancingRaycast_Legacy
            GVMThree_WebglInstancingRaycast_Experimental
        COMMENT
            "Running r185 webgl_instancing_raycast RenderSet fixture across all four quadrants"
        VERBATIM
        USES_TERMINAL)

    add_custom_target(GVMThreeSamplesWebglBuffergeometryInstancingFixture
        COMMAND
            "${CMAKE_COMMAND}" -E make_directory
            "${CMAKE_BINARY_DIR}/three-r185-empty-asset-pack"
        COMMAND
            "${GVM_THREE_NODE_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglBuffergeometryInstancing/run_webgl_buffergeometry_instancing.mjs"
            --binary-root "${GVM_THREE_SAMPLE_BINARY_ROOT}"
            --generated-root "${GVM_THREE_SAMPLE_GENERATED_ROOT}"
            --upstream-root "${CMAKE_SOURCE_DIR}/build/three-r185-upstream"
            --asset-root "${CMAKE_BINARY_DIR}/three-r185-empty-asset-pack"
            --oracle-root "${GVM_THREE_ORACLE_ROOT}"
            --output-dir
                "${CMAKE_BINARY_DIR}/three-r185-webgl-buffergeometry-instancing-reports"
            --input-replay
                "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglBuffergeometryInstancing/Inputs/webgl_buffergeometry_instancing_count_12500.json"
        DEPENDS
            GVMThree_WebglBuffergeometryInstancing_Legacy
            GVMThree_WebglBuffergeometryInstancing_Experimental
        COMMENT
            "Running r185 50,000-instance single-RenderSet fixture across all four quadrants"
        VERBATIM
        USES_TERMINAL)

    add_custom_target(GVMThreeSamplesWebglGpgpuBirdsFixture
        COMMAND
            "${GVM_THREE_NODE_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGpgpuBirds/run_webgl_gpgpu_birds.mjs"
            --binary-root "${GVM_THREE_SAMPLE_BINARY_ROOT}"
            --generated-root "${GVM_THREE_SAMPLE_GENERATED_ROOT}"
            --upstream-root "${CMAKE_SOURCE_DIR}/build/three-r185-lock-upstream"
            --oracle-root "${GVM_THREE_ORACLE_ROOT}"
            --output-dir
                "${CMAKE_BINARY_DIR}/three-r185-webgl-gpgpu-birds-reports"
            --input-replay
                "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGpgpuBirds/Inputs/webgl_gpgpu_birds_pointer_gui.json"
            --canonical-state
                "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGpgpuBirds/Inputs/webgl_gpgpu_birds_pointer_gui_state.js"
            --repeat 3
        DEPENDS
            GVMThree_WebglGpgpuBirds_Legacy
            GVMThree_WebglGpgpuBirds_Experimental
        COMMENT
            "Running r185 flocking across three scenarios, all quadrants, and three byte-exact repeats"
        VERBATIM
        USES_TERMINAL)

    add_custom_target(GVMThreeSamplesWebglGpgpuProtoplanetFixture
        COMMAND
            "${GVM_THREE_NODE_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGpgpuProtoplanet/run_webgl_gpgpu_protoplanet.mjs"
            --binary-root "${GVM_THREE_SAMPLE_BINARY_ROOT}"
            --generated-root "${GVM_THREE_SAMPLE_GENERATED_ROOT}"
            --upstream-root "${CMAKE_SOURCE_DIR}/build/three-r185-lock-upstream"
            --oracle-root "${GVM_THREE_ORACLE_ROOT}"
            --output-dir
                "${CMAKE_BINARY_DIR}/three-r185-webgl-gpgpu-protoplanet-reports"
            --state-script
                "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGpgpuProtoplanet/Inputs/webgl_gpgpu_protoplanet_restart_gui_state.js"
            --repeat 3
        DEPENDS
            GVMThree_WebglGpgpuProtoplanet_Legacy
            GVMThree_WebglGpgpuProtoplanet_Experimental
        COMMENT
            "Running r185 protoplanet across three scenarios, all quadrants, and three byte-exact repeats"
        VERBATIM
        USES_TERMINAL)

    add_custom_target(GVMThreeSamplesWebglGeometryMinecraftFixture
        COMMAND
            "${GVM_THREE_NODE_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGeometryMinecraft/run_webgl_geometry_minecraft.mjs"
            --binary-root "${GVM_THREE_SAMPLE_BINARY_ROOT}"
            --generated-root "${GVM_THREE_SAMPLE_GENERATED_ROOT}"
            --upstream-root "${CMAKE_SOURCE_DIR}/build/three-r185-lock-upstream"
            --oracle-root "${GVM_THREE_ORACLE_ROOT}"
            --output-dir
                "${CMAKE_BINARY_DIR}/three-r185-webgl-geometry-minecraft-reports"
            --input-replay
                "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGeometryMinecraft/Inputs/webgl_geometry_minecraft_first_person.json"
            --repeat 3
        DEPENDS
            GVMThree_WebglGeometryMinecraft_Legacy
            GVMThree_WebglGeometryMinecraft_Experimental
        COMMENT
            "Running r185 Minecraft terrain across three scenarios, all quadrants, and three byte-exact repeats"
        VERBATIM
        USES_TERMINAL)

    add_custom_target(GVMThreeSamplesWebglPointsWavesFixture
        COMMAND
            "${GVM_THREE_NODE_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPointsWaves/run_webgl_points_waves.mjs"
            --binary-root "${GVM_THREE_SAMPLE_BINARY_ROOT}"
            --generated-root "${GVM_THREE_SAMPLE_GENERATED_ROOT}"
            --upstream-root "${CMAKE_SOURCE_DIR}/build/three-r185-lock-upstream"
            --oracle-root "${GVM_THREE_ORACLE_ROOT}"
            --output-dir
                "${CMAKE_BINARY_DIR}/three-r185-webgl-points-waves-reports"
            --input-replay
                "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPointsWaves/Inputs/webgl_points_waves_camera.json"
            --repeat 3
        DEPENDS
            GVMThree_WebglPointsWaves_Legacy
            GVMThree_WebglPointsWaves_Experimental
        COMMENT
            "Running r185 point waves across three scenarios, all quadrants, and three byte-exact repeats"
        VERBATIM
        USES_TERMINAL)

    add_custom_target(GVMThreeSamplesWebglBuffergeometryIndexedFixture
        COMMAND
            "${CMAKE_COMMAND}" -E make_directory
            "${CMAKE_BINARY_DIR}/three-r185-empty-asset-pack"
        COMMAND
            "${GVM_THREE_NODE_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglBuffergeometryIndexed/run_webgl_buffergeometry_indexed.mjs"
            --binary-root "${GVM_THREE_SAMPLE_BINARY_ROOT}"
            --generated-root "${GVM_THREE_SAMPLE_GENERATED_ROOT}"
            --upstream-root "${CMAKE_SOURCE_DIR}/build/three-r185-upstream"
            --asset-root "${CMAKE_BINARY_DIR}/three-r185-empty-asset-pack"
            --oracle-root "${GVM_THREE_ORACLE_ROOT}"
            --output-dir
                "${CMAKE_BINARY_DIR}/three-r185-webgl-buffergeometry-indexed-reports"
            --input-replay
                "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglBuffergeometryIndexed/Inputs/webgl_buffergeometry_indexed_wireframe.json"
        DEPENDS
            GVMThree_WebglBuffergeometryIndexed_Legacy
            GVMThree_WebglBuffergeometryIndexed_Experimental
        COMMENT
            "Running r185 indexed BufferGeometry filled and wireframe fixture across all four quadrants"
        VERBATIM
        USES_TERMINAL)

    add_custom_target(GVMThreeSamplesWebglBuffergeometryFixture
        COMMAND
            "${CMAKE_COMMAND}" -E make_directory
            "${CMAKE_BINARY_DIR}/three-r185-empty-asset-pack"
        COMMAND
            "${GVM_THREE_NODE_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglBuffergeometry/run_webgl_buffergeometry.mjs"
            --binary-root "${GVM_THREE_SAMPLE_BINARY_ROOT}"
            --generated-root "${GVM_THREE_SAMPLE_GENERATED_ROOT}"
            --upstream-root "${CMAKE_SOURCE_DIR}/build/three-r185-upstream"
            --asset-root "${CMAKE_BINARY_DIR}/three-r185-empty-asset-pack"
            --oracle-root "${GVM_THREE_ORACLE_ROOT}"
            --output-dir
                "${CMAKE_BINARY_DIR}/three-r185-webgl-buffergeometry-reports"
        DEPENDS
            GVMThree_WebglBuffergeometry_Legacy
            GVMThree_WebglBuffergeometry_Experimental
        COMMENT
            "Running r185 transparent BufferGeometry fixture across all four quadrants"
        VERBATIM
        USES_TERMINAL)

    add_custom_target(GVMThreeSamplesWebglBuffergeometryUintFixture
        COMMAND
            "${CMAKE_COMMAND}" -E make_directory
            "${CMAKE_BINARY_DIR}/three-r185-empty-asset-pack"
        COMMAND
            "${GVM_THREE_NODE_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglBuffergeometryUint/run_webgl_buffergeometry_uint.mjs"
            --binary-root "${GVM_THREE_SAMPLE_BINARY_ROOT}"
            --generated-root "${GVM_THREE_SAMPLE_GENERATED_ROOT}"
            --upstream-root "${CMAKE_SOURCE_DIR}/build/three-r185-upstream"
            --asset-root "${CMAKE_BINARY_DIR}/three-r185-empty-asset-pack"
            --oracle-root "${GVM_THREE_ORACLE_ROOT}"
            --output-dir
                "${CMAKE_BINARY_DIR}/three-r185-webgl-buffergeometry-uint-reports"
        DEPENDS
            GVMThree_WebglBuffergeometryUint_Legacy
            GVMThree_WebglBuffergeometryUint_Experimental
        COMMENT
            "Running r185 packed Uint BufferGeometry fixture across all four quadrants"
        VERBATIM
        USES_TERMINAL)

    add_custom_target(GVMThreeSamplesWebglBuffergeometrySelectiveDrawFixture
        COMMAND
            "${CMAKE_COMMAND}" -E make_directory
            "${CMAKE_BINARY_DIR}/three-r185-empty-asset-pack"
        COMMAND
            "${GVM_THREE_NODE_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglBuffergeometrySelectiveDraw/run_webgl_buffergeometry_selective_draw.mjs"
            --binary-root "${GVM_THREE_SAMPLE_BINARY_ROOT}"
            --generated-root "${GVM_THREE_SAMPLE_GENERATED_ROOT}"
            --upstream-root "${CMAKE_SOURCE_DIR}/build/three-r185-upstream"
            --asset-root "${CMAKE_BINARY_DIR}/three-r185-empty-asset-pack"
            --oracle-root "${GVM_THREE_ORACLE_ROOT}"
            --output-dir
                "${CMAKE_BINARY_DIR}/three-r185-webgl-buffergeometry-selective-draw-reports"
            --input-replay
                "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglBuffergeometrySelectiveDraw/Inputs/webgl_buffergeometry_selective_draw_hide.json"
        DEPENDS
            GVMThree_WebglBuffergeometrySelectiveDraw_Legacy
            GVMThree_WebglBuffergeometrySelectiveDraw_Experimental
        COMMENT
            "Running r185 selective LineSegments visibility fixture across all four quadrants"
        VERBATIM
        USES_TERMINAL)

    add_custom_target(GVMThreeSamplesPhase1ShaderCasesFixture
        COMMAND
            "${GVM_THREE_NODE_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1ShaderCases/run_phase1_shader_cases.mjs"
            --binary-root "${GVM_THREE_SAMPLE_BINARY_ROOT}"
            --generated-root "${GVM_THREE_SAMPLE_GENERATED_ROOT}"
            --oracle-root "${GVM_THREE_ORACLE_ROOT}"
            --output-dir "${CMAKE_BINARY_DIR}/three-r185-phase1-shader-case-reports"
        DEPENDS
            GVMThree_WebglShader_Legacy
            GVMThree_WebglShader_Experimental
            GVMThree_WebglBuffergeometryAttributesNone_Legacy
            GVMThree_WebglBuffergeometryAttributesNone_Experimental
            GVMThree_WebglBuffergeometryRawshader_Legacy
            GVMThree_WebglBuffergeometryRawshader_Experimental
        COMMENT
            "Running r185 shader and buffer-geometry four-quadrant fixtures"
        VERBATIM
        USES_TERMINAL)

    add_custom_target(GVMThreeSamplesWebglPostprocessingProceduralFixture
        COMMAND
            "${GVM_THREE_NODE_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPostprocessingProcedural/run_webgl_postprocessing_procedural.mjs"
            --binary-root "${GVM_THREE_SAMPLE_BINARY_ROOT}"
            --generated-root "${GVM_THREE_SAMPLE_GENERATED_ROOT}"
            --output-dir
                "${CMAKE_BINARY_DIR}/three-r185-webgl-postprocessing-procedural-reports"
            --oracle-root "${GVM_THREE_ORACLE_ROOT}"
            --input-replay-1d
                "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPostprocessingProcedural/Inputs/webgl_postprocessing_procedural_1d.json"
            --input-replay-2d
                "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPostprocessingProcedural/Inputs/webgl_postprocessing_procedural_2d.json"
            --repeat 3
        DEPENDS
            GVMThree_Phase1WebglPostprocessingProcedural_Legacy
            GVMThree_Phase1WebglPostprocessingProcedural_Experimental
        COMMENT
            "Running r185 procedural noise across 36 captures with byte-exact stability"
        VERBATIM
        USES_TERMINAL)

    add_custom_target(GVMThreeSamplesWebgpuComputeTextureFixture
        COMMAND
            "${GVM_THREE_NODE_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuComputeTexture/run_webgpu_compute_texture.mjs"
            --binary-root "${GVM_THREE_SAMPLE_BINARY_ROOT}"
            --generated-root "${GVM_THREE_SAMPLE_GENERATED_ROOT}"
            --output-dir "${CMAKE_BINARY_DIR}/three-r185-webgpu-compute-texture-reports"
            --oracle-rgba
                "${GVM_THREE_ORACLE_ROOT}/webgpu_compute_texture/initial.rgba"
            --oracle-metadata
                "${GVM_THREE_ORACLE_ROOT}/webgpu_compute_texture/initial.json"
            --repeat 3
        DEPENDS
            GVMThree_WebgpuComputeTexture_Legacy
            GVMThree_WebgpuComputeTexture_Experimental
        COMMENT
            "Running r185 webgpu_compute_texture four-quadrant oracle fixture"
        VERBATIM
        USES_TERMINAL)

    if(GVM_THREE_ASSET_ROOT)
        if(NOT IS_ABSOLUTE "${GVM_THREE_ASSET_ROOT}")
            message(FATAL_ERROR "GVM_THREE_ASSET_ROOT must be an absolute path when configured.")
        endif()

        add_custom_target(GVMThreeSamplesPhase1TextureCasesFixture
            COMMAND
                "${GVM_THREE_NODE_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/run_phase1_texture_cases.mjs"
                --binary-root "${GVM_THREE_SAMPLE_BINARY_ROOT}"
                --generated-root "${GVM_THREE_SAMPLE_GENERATED_ROOT}"
                --output-dir "${CMAKE_BINARY_DIR}/three-r185-phase1-texture-case-reports"
                --asset-root "${GVM_THREE_ASSET_ROOT}"
                --oracle-root "${GVM_THREE_ORACLE_ROOT}"
                --input-replay
                    "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/Inputs/webgl_materials_texture_canvas_canonical.json"
                --rotation-input-replay
                    "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/Inputs/webgl_materials_texture_rotation_transform.json"
            DEPENDS
                GVMThree_WebglGeometryCube_Legacy
                GVMThree_WebglGeometryCube_Experimental
                GVMThree_WebglMaterialsTextureCanvas_Legacy
                GVMThree_WebglMaterialsTextureCanvas_Experimental
                GVMThree_WebglMaterialsTextureRotation_Legacy
                GVMThree_WebglMaterialsTextureRotation_Experimental
            COMMENT
                "Running r185 RenderSet texture samples across all four UGLC/backend quadrants"
            VERBATIM
            USES_TERMINAL)

        add_custom_target(GVMThreeSamplesWebglBuffergeometryAttributesIntegerFixture
            COMMAND
                "${GVM_THREE_NODE_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglBuffergeometryAttributesInteger/run_webgl_buffergeometry_attributes_integer.mjs"
                --binary-root "${GVM_THREE_SAMPLE_BINARY_ROOT}"
                --generated-root "${GVM_THREE_SAMPLE_GENERATED_ROOT}"
                --output-dir
                    "${CMAKE_BINARY_DIR}/three-r185-webgl-buffergeometry-attributes-integer-reports"
                --asset-root "${GVM_THREE_ASSET_ROOT}"
                --oracle-root "${GVM_THREE_ORACLE_ROOT}"
            DEPENDS
                GVMThree_WebglBuffergeometryAttributesInteger_Legacy
                GVMThree_WebglBuffergeometryAttributesInteger_Experimental
            COMMENT
                "Running r185 integer-attribute texture selection across all four quadrants"
            VERBATIM
            USES_TERMINAL)

        add_custom_target(GVMThreeSamplesWebglCustomAttributesFixture
            COMMAND
                "${GVM_THREE_NODE_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglCustomAttributes/run_webgl_custom_attributes.mjs"
                --binary-root "${GVM_THREE_SAMPLE_BINARY_ROOT}"
                --generated-root "${GVM_THREE_SAMPLE_GENERATED_ROOT}"
                --upstream-root "${CMAKE_SOURCE_DIR}/build/three-r185-upstream"
                --asset-root "${GVM_THREE_ASSET_ROOT}"
                --oracle-root "${GVM_THREE_ORACLE_ROOT}"
                --output-dir
                    "${CMAKE_BINARY_DIR}/three-r185-webgl-custom-attributes-reports"
            DEPENDS
                GVMThree_WebglCustomAttributes_Legacy
                GVMThree_WebglCustomAttributes_Experimental
            COMMENT
                "Running r185 custom attributes across 24 host executions and 16 comparisons"
            VERBATIM
            USES_TERMINAL)

        add_custom_target(GVMThreeSamplesWebglCustomAttributesPointsFixture
            COMMAND
                "${GVM_THREE_NODE_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglCustomAttributesPoints/run_webgl_custom_attributes_points.mjs"
                --binary-root "${GVM_THREE_SAMPLE_BINARY_ROOT}"
                --generated-root "${GVM_THREE_SAMPLE_GENERATED_ROOT}"
                --upstream-root "${CMAKE_SOURCE_DIR}/build/three-r185-upstream"
                --asset-root "${GVM_THREE_ASSET_ROOT}"
                --oracle-root "${GVM_THREE_ORACLE_ROOT}"
                --output-dir
                    "${CMAKE_BINARY_DIR}/three-r185-webgl-custom-attributes-points-reports"
            DEPENDS
                GVMThree_WebglCustomAttributesPoints_Legacy
                GVMThree_WebglCustomAttributesPoints_Experimental
            COMMENT
                "Running r185 custom point attributes across 24 host executions and 16 comparisons"
            VERBATIM
            USES_TERMINAL)

        add_custom_target(GVMThreeSamplesWebglCustomAttributesPoints2Fixture
            COMMAND
                "${GVM_THREE_NODE_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglCustomAttributesPoints2/run_webgl_custom_attributes_points2.mjs"
                --binary-root "${GVM_THREE_SAMPLE_BINARY_ROOT}"
                --generated-root "${GVM_THREE_SAMPLE_GENERATED_ROOT}"
                --upstream-root "${CMAKE_SOURCE_DIR}/build/three-r185-upstream"
                --asset-root "${GVM_THREE_ASSET_ROOT}"
                --oracle-root "${GVM_THREE_ORACLE_ROOT}"
                --output-dir
                    "${CMAKE_BINARY_DIR}/three-r185-webgl-custom-attributes-points2-reports"
            DEPENDS
                GVMThree_WebglCustomAttributesPoints2_Legacy
                GVMThree_WebglCustomAttributesPoints2_Experimental
            COMMENT
                "Running r185 sorted custom point attributes across 24 host executions and 16 comparisons"
            VERBATIM
            USES_TERMINAL)

        add_custom_target(GVMThreeSamplesWebglCustomAttributesPoints3Fixture
            COMMAND
                "${GVM_THREE_NODE_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglCustomAttributesPoints3/run_webgl_custom_attributes_points3.mjs"
                --binary-root "${GVM_THREE_SAMPLE_BINARY_ROOT}"
                --generated-root "${GVM_THREE_SAMPLE_GENERATED_ROOT}"
                --upstream-root "${CMAKE_SOURCE_DIR}/build/three-r185-upstream"
                --asset-root "${GVM_THREE_ASSET_ROOT}"
                --oracle-root "${GVM_THREE_ORACLE_ROOT}"
                --output-dir
                    "${CMAKE_BINARY_DIR}/three-r185-webgl-custom-attributes-points3-reports"
            DEPENDS
                GVMThree_WebglCustomAttributesPoints3_Legacy
                GVMThree_WebglCustomAttributesPoints3_Experimental
            COMMENT
                "Running r185 alpha-tested ball point attributes across 24 host executions and 16 comparisons"
            VERBATIM
            USES_TERMINAL)

        add_custom_target(GVMThreeSamplesWebglMaterialsTexturePartialupdateFixture
            COMMAND
                "${GVM_THREE_NODE_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMaterialsTexturePartialupdate/run_webgl_materials_texture_partialupdate.mjs"
                --binary-root "${GVM_THREE_SAMPLE_BINARY_ROOT}"
                --generated-root "${GVM_THREE_SAMPLE_GENERATED_ROOT}"
                --output-dir
                    "${CMAKE_BINARY_DIR}/three-r185-webgl-materials-texture-partialupdate-reports"
                --asset-root "${GVM_THREE_ASSET_ROOT}"
                --oracle-root "${GVM_THREE_ORACLE_ROOT}"
                --repeat 3
            DEPENDS
                GVMThree_WebglMaterialsTexturePartialupdate_Legacy
                GVMThree_WebglMaterialsTexturePartialupdate_Experimental
            COMMENT
                "Running r185 partial texture updates across all four quadrants with stability checks"
            VERBATIM
            USES_TERMINAL)

        add_custom_target(GVMThreeSamplesWebglLoaderPlyFixture
            COMMAND
                "${GVM_THREE_NODE_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1LoaderPlyRenderSet/run_webgl_loader_ply.mjs"
                --binary-root "${GVM_THREE_SAMPLE_BINARY_ROOT}"
                --generated-root "${GVM_THREE_SAMPLE_GENERATED_ROOT}"
                --asset-root "${GVM_THREE_ASSET_ROOT}"
                --oracle-root "${GVM_THREE_ORACLE_ROOT}"
                --output-dir "${CMAKE_BINARY_DIR}/three-r185-webgl-loader-ply-reports"
            DEPENDS
                GVMThree_Phase1LoaderPlyRenderSet_Legacy
                GVMThree_Phase1LoaderPlyRenderSet_Experimental
            COMMENT
                "Running r185 webgl_loader_ply single-RenderSet shadow fixture across all four quadrants"
            VERBATIM
            USES_TERMINAL)

        add_custom_target(GVMThreeSamplesWebglLoaderXyzFixture
            COMMAND
                "${GVM_THREE_NODE_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1LoaderXyzSimple/run_webgl_loader_xyz.mjs"
                --binary-root "${GVM_THREE_SAMPLE_BINARY_ROOT}"
                --generated-root "${GVM_THREE_SAMPLE_GENERATED_ROOT}"
                --asset-root "${GVM_THREE_ASSET_ROOT}"
                --oracle-root "${GVM_THREE_ORACLE_ROOT}"
                --output-dir "${CMAKE_BINARY_DIR}/three-r185-webgl-loader-xyz-reports"
                --repeat 3
            DEPENDS
                GVMThree_Phase1LoaderXyzSimple_Legacy
                GVMThree_Phase1LoaderXyzSimple_Experimental
            COMMENT
                "Running r185 webgl_loader_xyz across all quadrants with three-run stability"
            VERBATIM
            USES_TERMINAL)
    else()
        message(STATUS "Three.js texture fixtures disabled: set explicit GVM_THREE_ASSET_ROOT to enable them.")
    endif()
else()
    message(STATUS "Three.js Oracle fixtures disabled: set explicit GVM_THREE_ORACLE_ROOT to enable them.")
endif()

gvm_add_three_sample_shard(
    NAME WebglGeometryShapes
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglGeometryShapes/WebglGeometryShapes.hpp"
    RENDERER_TYPE WebglGeometryShapesRenderer
    RENDERER_FACTORY makeWebglGeometryShapesRenderer
    RUNTIME_ADAPTER_HEADER WebglGeometryShapesRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglGeometryShapesRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1GeometryRenderSet/ExtrudeGeometry.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGeometryShapes/WebglGeometryShapesRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1GeometryRenderSet"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGeometryShapes"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglGeometryShapes")

target_link_libraries(GVMThree_WebglGeometryShapes_LegacyApp
    PRIVATE JPEG::JPEG "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(GVMThree_WebglGeometryShapes_ExperimentalApp
    PRIVATE JPEG::JPEG "-framework ImageIO" "-framework CoreGraphics" "-lcompression")

gvm_add_three_sample_shard(
    NAME WebglGeometryColors
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglGeometryColors/WebglGeometryColors.hpp"
    RENDERER_TYPE WebglGeometryColorsRenderer
    RENDERER_FACTORY makeWebglGeometryColorsRenderer
    RUNTIME_ADAPTER_HEADER WebglGeometryColorsRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglGeometryColorsRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGeometryColors/WebglGeometryColorsRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGeometryColors"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglGeometryColors")

gvm_add_three_sample_shard(
    NAME WebglEffectsAscii
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglEffectsAscii/WebglEffectsAscii.hpp"
    RENDERER_TYPE WebglEffectsAsciiRenderer
    RENDERER_FACTORY makeWebglEffectsAsciiRenderer
    RUNTIME_ADAPTER_HEADER WebglEffectsAsciiRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglEffectsAsciiRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglEffectsAscii/WebglEffectsAsciiRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglEffectsAscii"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglEffectsAscii")

gvm_add_three_sample_shard(
    NAME WebglInteractiveCubes
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglInteractiveCubes/WebglInteractiveCubes.hpp"
    RENDERER_TYPE WebglInteractiveCubesRenderer
    RENDERER_FACTORY makeWebglInteractiveCubesRenderer
    RUNTIME_ADAPTER_HEADER WebglInteractiveCubesRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglInteractiveCubesRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglInteractiveCubes/WebglInteractiveCubesRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglInteractiveCubes"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglInteractiveCubes")

gvm_add_three_sample_shard(
    NAME WebglInteractiveCubesOrtho
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglInteractiveCubesOrtho/WebglInteractiveCubesOrtho.hpp"
    RENDERER_TYPE WebglInteractiveCubesOrthoRenderer
    RENDERER_FACTORY makeWebglInteractiveCubesOrthoRenderer
    RUNTIME_ADAPTER_HEADER WebglInteractiveCubesOrthoRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglInteractiveCubesOrthoRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglInteractiveCubesOrtho/WebglInteractiveCubesOrthoRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglInteractiveCubesOrtho"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglInteractiveCubesOrtho")

gvm_add_three_sample_shard(
    NAME WebglInteractiveBuffergeometry
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglInteractiveBuffergeometry/WebglInteractiveBuffergeometry.hpp"
    RENDERER_TYPE WebglInteractiveBuffergeometryRenderer
    RENDERER_FACTORY makeWebglInteractiveBuffergeometryRenderer
    RUNTIME_ADAPTER_HEADER WebglInteractiveBuffergeometryRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglInteractiveBuffergeometryRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglInteractiveBuffergeometry/WebglInteractiveBuffergeometryRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglInteractiveBuffergeometry"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglInteractiveBuffergeometry")

gvm_add_three_sample_shard(
    NAME WebglClipping
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglClipping/WebglClipping.hpp"
    RENDERER_TYPE WebglClippingRenderer
    RENDERER_FACTORY makeWebglClippingRenderer
    RUNTIME_ADAPTER_HEADER WebglClippingRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglClippingRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglClipping/WebglClippingRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglClipping"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglClipping")

gvm_add_three_sample_shard(
    NAME WebglLoaderBvh
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglLoaderBvh/WebglLoaderBvh.hpp"
    RENDERER_TYPE WebglLoaderBvhRenderer
    RENDERER_FACTORY makeWebglLoaderBvhRenderer
    RUNTIME_ADAPTER_HEADER WebglLoaderBvhRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglLoaderBvhRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLoaderBvh/WebglLoaderBvhRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLoaderBvh"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglLoaderBvh")

gvm_add_three_sample_shard(
    NAME WebglInteractiveLines
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglInteractiveLines/WebglInteractiveLines.hpp"
    RENDERER_TYPE WebglInteractiveLinesRenderer
    RENDERER_FACTORY makeWebglInteractiveLinesRenderer
    RUNTIME_ADAPTER_HEADER WebglInteractiveLinesRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglInteractiveLinesRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglInteractiveLines/WebglInteractiveLinesRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglInteractiveLines"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglInteractiveLines")

gvm_add_three_sample_shard(
    NAME WebglInteractiveRaycastingPoints
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglInteractiveRaycastingPoints/WebglInteractiveRaycastingPoints.hpp"
    RENDERER_TYPE WebglInteractiveRaycastingPointsRenderer
    RENDERER_FACTORY makeWebglInteractiveRaycastingPointsRenderer
    RUNTIME_ADAPTER_HEADER WebglInteractiveRaycastingPointsRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglInteractiveRaycastingPointsRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglInteractiveRaycastingPoints/WebglInteractiveRaycastingPointsRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglInteractiveRaycastingPoints"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglInteractiveRaycastingPoints")

gvm_add_three_sample_shard(
    NAME WebglLoader3ds
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglLoader3ds/WebglLoader3ds.hpp"
    RENDERER_TYPE WebglLoader3dsRenderer
    RENDERER_FACTORY makeWebglLoader3dsRenderer
    RUNTIME_ADAPTER_HEADER WebglLoader3dsRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglLoader3dsRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLoader3ds/WebglLoader3dsRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLoader3ds"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglLoader3ds")

target_link_libraries(
    GVMThree_WebglLoader3ds_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(
    GVMThree_WebglLoader3ds_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")

gvm_add_three_sample_shard(
    NAME WebglLoaderObj
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglLoaderObj/WebglLoaderObj.hpp"
    RENDERER_TYPE WebglLoaderObjRenderer
    RENDERER_FACTORY makeWebglLoaderObjRenderer
    RUNTIME_ADAPTER_HEADER WebglLoaderObjRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglLoaderObjRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLoaderObj/WebglLoaderObjRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLoaderObj"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglLoaderObj")

target_link_libraries(
    GVMThree_WebglLoaderObj_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")
target_link_libraries(
    GVMThree_WebglLoaderObj_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" "-lcompression")

gvm_add_three_sample_shard(
    NAME WebglLod
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglLod/WebglLod.hpp"
    RENDERER_TYPE WebglLodRenderer
    RENDERER_FACTORY makeWebglLodRenderer
    RUNTIME_ADAPTER_HEADER WebglLodRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglLodRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLod/WebglLodRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLod"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglLod")

gvm_add_three_sample_shard(
    NAME WebglMaterialsCubemap
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMaterialsCubemap/WebglMaterialsCubemap.hpp"
    RENDERER_TYPE WebglMaterialsCubemapRenderer
    RENDERER_FACTORY makeWebglMaterialsCubemapRenderer
    RUNTIME_ADAPTER_HEADER WebglMaterialsCubemapRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglMaterialsCubemapRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMaterialsCubemap/WebglMaterialsCubemapRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMaterialsCubemap"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMaterialsCubemap")

target_link_libraries(GVMThree_WebglMaterialsCubemap_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" compression)
target_link_libraries(GVMThree_WebglMaterialsCubemap_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" compression)

gvm_add_three_sample_shard(
    NAME WebglMaterialsChannels
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMaterialsChannels/WebglMaterialsChannels.hpp"
    RENDERER_TYPE WebglMaterialsChannelsRenderer
    RENDERER_FACTORY makeWebglMaterialsChannelsRenderer
    RUNTIME_ADAPTER_HEADER WebglMaterialsChannelsRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglMaterialsChannelsRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMaterialsChannels/WebglMaterialsChannelsRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMaterialsChannels"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMaterialsChannels")

target_link_libraries(GVMThree_WebglMaterialsChannels_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" compression)
target_link_libraries(GVMThree_WebglMaterialsChannels_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" compression)

gvm_add_three_sample_shard(
    NAME WebglMaterialsCubemapRefraction
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMaterialsCubemapRefraction/WebglMaterialsCubemapRefraction.hpp"
    RENDERER_TYPE WebglMaterialsCubemapRefractionRenderer
    RENDERER_FACTORY makeWebglMaterialsCubemapRefractionRenderer
    RUNTIME_ADAPTER_HEADER WebglMaterialsCubemapRefractionRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglMaterialsCubemapRefractionRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1LoaderPlyRenderSet/PlyGeometry.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMaterialsCubemapRefraction/WebglMaterialsCubemapRefractionRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1LoaderPlyRenderSet"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMaterialsCubemapRefraction"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMaterialsCubemapRefraction")

target_link_libraries(GVMThree_WebglMaterialsCubemapRefraction_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" compression)
target_link_libraries(GVMThree_WebglMaterialsCubemapRefraction_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" compression)

gvm_add_three_sample_shard(
    NAME WebglMaterialsCubemapMipmaps
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMaterialsCubemapMipmaps/WebglMaterialsCubemapMipmaps.hpp"
    RENDERER_TYPE WebglMaterialsCubemapMipmapsRenderer
    RENDERER_FACTORY makeWebglMaterialsCubemapMipmapsRenderer
    RUNTIME_ADAPTER_HEADER WebglMaterialsCubemapMipmapsRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglMaterialsCubemapMipmapsRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMaterialsCubemapMipmaps/WebglMaterialsCubemapMipmapsRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMaterialsCubemapMipmaps"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMaterialsCubemapMipmaps")

target_link_libraries(GVMThree_WebglMaterialsCubemapMipmaps_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" compression)
target_link_libraries(GVMThree_WebglMaterialsCubemapMipmaps_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" compression)

gvm_add_three_sample_shard(
    NAME WebglMaterialsCubemapRenderToMipmaps
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMaterialsCubemapRenderToMipmaps/WebglMaterialsCubemapRenderToMipmaps.hpp"
    RENDERER_TYPE WebglMaterialsCubemapRenderToMipmapsRenderer
    RENDERER_FACTORY makeWebglMaterialsCubemapRenderToMipmapsRenderer
    RUNTIME_ADAPTER_HEADER WebglMaterialsCubemapRenderToMipmapsRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglMaterialsCubemapRenderToMipmapsRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMaterialsCubemapRenderToMipmaps/WebglMaterialsCubemapRenderToMipmapsRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMaterialsCubemapRenderToMipmaps"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMaterialsCubemapRenderToMipmaps")

gvm_add_three_sample_shard(
    NAME WebglMaterialsPhysicalClearcoat
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMaterialsPhysicalClearcoat/WebglMaterialsPhysicalClearcoat.hpp"
    RENDERER_TYPE WebglMaterialsPhysicalClearcoatRenderer
    RENDERER_FACTORY makeWebglMaterialsPhysicalClearcoatRenderer
    RUNTIME_ADAPTER_HEADER WebglMaterialsPhysicalClearcoatRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglMaterialsPhysicalClearcoatRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMaterialsPhysicalClearcoat/WebglMaterialsPhysicalClearcoatRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMaterialsPhysicalClearcoat"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMaterialsPhysicalClearcoat")

gvm_add_three_sample_shard(
    NAME WebglModifierSimplifier
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglModifierSimplifier/WebglModifierSimplifier.hpp"
    RENDERER_TYPE WebglModifierSimplifierRenderer
    RENDERER_FACTORY makeWebglModifierSimplifierRenderer
    RUNTIME_ADAPTER_HEADER WebglModifierSimplifierRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglModifierSimplifierRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglModifierSimplifier/WebglModifierSimplifierRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglModifierSimplifier"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglModifierSimplifier")

gvm_add_three_sample_shard(
    NAME WebglPointsDynamic
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglPointsDynamic/WebglPointsDynamic.hpp"
    RENDERER_TYPE WebglPointsDynamicRenderer
    RENDERER_FACTORY makeWebglPointsDynamicRenderer
    RUNTIME_ADAPTER_HEADER WebglPointsDynamicRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglPointsDynamicRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPointsDynamic/WebglPointsDynamicRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPointsDynamic"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglPointsDynamic")

gvm_add_three_sample_shard(
    NAME WebglPostprocessingBackgrounds
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglPostprocessingBackgrounds/WebglPostprocessingBackgrounds.hpp"
    RENDERER_TYPE WebglPostprocessingBackgroundsRenderer
    RENDERER_FACTORY makeWebglPostprocessingBackgroundsRenderer
    RUNTIME_ADAPTER_HEADER WebglPostprocessingBackgroundsRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglPostprocessingBackgroundsRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPostprocessingBackgrounds/WebglPostprocessingBackgroundsRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPostprocessingBackgrounds"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglPostprocessingBackgrounds")

target_link_libraries(GVMThree_WebglPostprocessingBackgrounds_LegacyApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" compression)
target_link_libraries(GVMThree_WebglPostprocessingBackgrounds_ExperimentalApp
    PRIVATE "-framework ImageIO" "-framework CoreGraphics" compression)

gvm_add_three_sample_shard(
    NAME WebglPostprocessingGlitch
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglPostprocessingGlitch/WebglPostprocessingGlitch.hpp"
    RENDERER_TYPE WebglPostprocessingGlitchRenderer
    RENDERER_FACTORY makeWebglPostprocessingGlitchRenderer
    RUNTIME_ADAPTER_HEADER WebglPostprocessingGlitchRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglPostprocessingGlitchRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPostprocessingGlitch/WebglPostprocessingGlitchRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPostprocessingGlitch"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglPostprocessingGlitch")

gvm_add_three_sample_shard(
    NAME WebglDepthTexture
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglDepthTexture/WebglDepthTexture.hpp"
    RENDERER_TYPE WebglDepthTextureRenderer
    RENDERER_FACTORY makeWebglDepthTextureRenderer
    RUNTIME_ADAPTER_HEADER WebglDepthTextureRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglDepthTextureRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglDepthTexture/WebglDepthTextureRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglDepthTexture"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglDepthTexture")

gvm_add_three_sample_shard(
    NAME WebgpuDepthTexture
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuDepthTexture/WebgpuDepthTexture.hpp"
    RENDERER_TYPE WebgpuDepthTextureRenderer
    RENDERER_FACTORY makeWebgpuDepthTextureRenderer
    RUNTIME_ADAPTER_HEADER WebgpuDepthTextureRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuDepthTextureRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuDepthTexture/WebgpuDepthTextureRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuDepthTexture"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuDepthTexture")

gvm_add_three_sample_shard(
    NAME WebgpuFogHeight
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuFogHeight/WebgpuFogHeight.hpp"
    RENDERER_TYPE WebgpuFogHeightRenderer
    RENDERER_FACTORY makeWebgpuFogHeightRenderer
    RUNTIME_ADAPTER_HEADER WebgpuFogHeightRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuFogHeightRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuFogHeight/WebgpuFogHeightRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuFogHeight"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuFogHeight")

gvm_add_three_sample_shard(
    NAME WebglLightsSpotlights
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglLightsSpotlights/WebglLightsSpotlights.hpp"
    RENDERER_TYPE WebglLightsSpotlightsRenderer
    RENDERER_FACTORY makeWebglLightsSpotlightsRenderer
    RUNTIME_ADAPTER_HEADER WebglLightsSpotlightsRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglLightsSpotlightsRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLightsSpotlights/WebglLightsSpotlightsRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLightsSpotlights"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglLightsSpotlights")

gvm_add_three_sample_shard(
    NAME WebglLightsRectarealight
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglLightsRectarealight/WebglLightsRectarealight.hpp"
    RENDERER_TYPE WebglLightsRectarealightRenderer
    RENDERER_FACTORY makeWebglLightsRectarealightRenderer
    RUNTIME_ADAPTER_HEADER WebglLightsRectarealightRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglLightsRectarealightRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLightsRectarealight/WebglLightsRectarealightRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglLightsRectarealight"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglLightsRectarealight")

gvm_add_three_sample_shard(
    NAME WebglGeometryCsg
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglGeometryCsg/WebglGeometryCsg.hpp"
    RENDERER_TYPE WebglGeometryCsgRenderer
    RENDERER_FACTORY makeWebglGeometryCsgRenderer
    RUNTIME_ADAPTER_HEADER WebglGeometryCsgRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglGeometryCsgRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGeometryCsg/WebglGeometryCsgRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGeometryCsg"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglGeometryCsg")

gvm_add_three_sample_shard(
    NAME WebglGeometrySplineEditor
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglGeometrySplineEditor/WebglGeometrySplineEditor.hpp"
    RENDERER_TYPE WebglGeometrySplineEditorRenderer
    RENDERER_FACTORY makeWebglGeometrySplineEditorRenderer
    RUNTIME_ADAPTER_HEADER WebglGeometrySplineEditorRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglGeometrySplineEditorRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGeometrySplineEditor/WebglGeometrySplineEditorRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglGeometrySplineEditor"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglGeometrySplineEditor")

gvm_add_three_sample_shard(
    NAME WebglMultipleViews
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMultipleViews/WebglMultipleViews.hpp"
    RENDERER_TYPE WebglMultipleViewsRenderer
    RENDERER_FACTORY makeWebglMultipleViewsRenderer
    RUNTIME_ADAPTER_HEADER WebglMultipleViewsRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglMultipleViewsRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMultipleViews/WebglMultipleViewsRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMultipleViews"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMultipleViews")

gvm_add_three_sample_shard(
    NAME WebglMultipleElements
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMultipleElements/WebglMultipleElements.hpp"
    RENDERER_TYPE WebglMultipleElementsRenderer
    RENDERER_FACTORY makeWebglMultipleElementsRenderer
    RUNTIME_ADAPTER_HEADER WebglMultipleElementsRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglMultipleElementsRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMultipleElements/WebglMultipleElementsRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMultipleElements"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMultipleElements")

gvm_add_three_sample_shard(
    NAME WebglMathObb
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMathObb/WebglMathObb.hpp"
    RENDERER_TYPE WebglMathObbRenderer
    RENDERER_FACTORY makeWebglMathObbRenderer
    RUNTIME_ADAPTER_HEADER WebglMathObbRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglMathObbRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMathObb/WebglMathObbRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMathObb"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMathObb")

gvm_add_three_sample_shard(
    NAME WebglMathOrientationTransform
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMathOrientationTransform/WebglMathOrientationTransform.hpp"
    RENDERER_TYPE WebglMathOrientationTransformRenderer
    RENDERER_FACTORY makeWebglMathOrientationTransformRenderer
    RUNTIME_ADAPTER_HEADER WebglMathOrientationTransformRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglMathOrientationTransformRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMathOrientationTransform/WebglMathOrientationTransformRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMathOrientationTransform"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMathOrientationTransform")

gvm_add_three_sample_shard(
    NAME WebglPostprocessingRgbHalftone
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglPostprocessingRgbHalftone/WebglPostprocessingRgbHalftone.hpp"
    RENDERER_TYPE WebglPostprocessingRgbHalftoneRenderer
    RENDERER_FACTORY makeWebglPostprocessingRgbHalftoneRenderer
    RUNTIME_ADAPTER_HEADER WebglPostprocessingRgbHalftoneRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglPostprocessingRgbHalftoneRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPostprocessingRgbHalftone/WebglPostprocessingRgbHalftoneRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPostprocessingRgbHalftone"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglPostprocessingRgbHalftone")

gvm_add_three_sample_shard(
    NAME WebglPostprocessingOutline
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglPostprocessingOutline/WebglPostprocessingOutline.hpp"
    RENDERER_TYPE WebglPostprocessingOutlineRenderer
    RENDERER_FACTORY makeWebglPostprocessingOutlineRenderer
    RUNTIME_ADAPTER_HEADER WebglPostprocessingOutlineRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglPostprocessingOutlineRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPostprocessingOutline/WebglPostprocessingOutlineRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPostprocessingOutline"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglPostprocessingOutline")

gvm_add_three_sample_shard(
    NAME WebglPostprocessingPixel
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglPostprocessingPixel/WebglPostprocessingPixel.hpp"
    RENDERER_TYPE WebglPostprocessingPixelRenderer
    RENDERER_FACTORY makeWebglPostprocessingPixelRenderer
    RUNTIME_ADAPTER_HEADER WebglPostprocessingPixelRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglPostprocessingPixelRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPostprocessingPixel/WebglPostprocessingPixelRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPostprocessingPixel"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglPostprocessingPixel")

gvm_add_three_sample_shard(
    NAME WebglPostprocessingTransition
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglPostprocessingTransition/WebglPostprocessingTransition.hpp"
    RENDERER_TYPE WebglPostprocessingTransitionRenderer
    RENDERER_FACTORY makeWebglPostprocessingTransitionRenderer
    RUNTIME_ADAPTER_HEADER WebglPostprocessingTransitionRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglPostprocessingTransitionRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPostprocessingTransition/WebglPostprocessingTransitionRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglPostprocessingTransition"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglPostprocessingTransition")

gvm_add_three_sample_shard(
    NAME WebgpuMultipleElements
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuMultipleElements/WebgpuMultipleElements.hpp"
    RENDERER_TYPE WebgpuMultipleElementsRenderer
    RENDERER_FACTORY makeWebgpuMultipleElementsRenderer
    RUNTIME_ADAPTER_HEADER WebgpuMultipleElementsRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuMultipleElementsRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuMultipleElements/WebgpuMultipleElementsRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuMultipleElements"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuMultipleElements")

gvm_add_three_sample_shard(
    NAME WebgpuMultipleCanvas
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuMultipleCanvas/WebgpuMultipleCanvas.hpp"
    RENDERER_TYPE WebgpuMultipleCanvasRenderer
    RENDERER_FACTORY makeWebgpuMultipleCanvasRenderer
    RUNTIME_ADAPTER_HEADER WebgpuMultipleCanvasRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuMultipleCanvasRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuMultipleCanvas/WebgpuMultipleCanvasRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuMultipleCanvas"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuMultipleCanvas")

gvm_add_three_sample_shard(
    NAME WebgpuLightsDynamic
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuLightsDynamic/WebgpuLightsDynamic.hpp"
    RENDERER_TYPE WebgpuLightsDynamicRenderer
    RENDERER_FACTORY makeWebgpuLightsDynamicRenderer
    RUNTIME_ADAPTER_HEADER WebgpuLightsDynamicRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuLightsDynamicRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuLightsDynamic/WebgpuLightsDynamicRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuLightsDynamic"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuLightsDynamic")

gvm_add_three_sample_shard(
    NAME WebgpuLightsSelective
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuLightsSelective/WebgpuLightsSelective.hpp"
    RENDERER_TYPE WebgpuLightsSelectiveRenderer
    RENDERER_FACTORY makeWebgpuLightsSelectiveRenderer
    RUNTIME_ADAPTER_HEADER WebgpuLightsSelectiveRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuLightsSelectiveRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuLightsSelective/WebgpuLightsSelectiveRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuLightsSelective"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuLightsSelective")

gvm_add_three_sample_shard(
    NAME WebgpuPostprocessingPixel
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuPostprocessingPixel/WebgpuPostprocessingPixel.hpp"
    RENDERER_TYPE WebgpuPostprocessingPixelRenderer
    RENDERER_FACTORY makeWebgpuPostprocessingPixelRenderer
    RUNTIME_ADAPTER_HEADER WebgpuPostprocessingPixelRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuPostprocessingPixelRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuPostprocessingPixel/WebgpuPostprocessingPixelRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuPostprocessingPixel"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuPostprocessingPixel")

gvm_add_three_sample_shard(
    NAME WebgpuPostprocessingSobel
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuPostprocessingSobel/WebgpuPostprocessingSobel.hpp"
    RENDERER_TYPE WebgpuPostprocessingSobelRenderer
    RENDERER_FACTORY makeWebgpuPostprocessingSobelRenderer
    RUNTIME_ADAPTER_HEADER WebgpuPostprocessingSobelRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuPostprocessingSobelRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuPostprocessingSobel/WebgpuPostprocessingSobelRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuPostprocessingSobel"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuPostprocessingSobel")

gvm_add_three_sample_shard(
    NAME WebgpuMaterialsToon
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuMaterialsToon/WebgpuMaterialsToon.hpp"
    RENDERER_TYPE WebgpuMaterialsToonRenderer
    RENDERER_FACTORY makeWebgpuMaterialsToonRenderer
    RUNTIME_ADAPTER_HEADER WebgpuMaterialsToonRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuMaterialsToonRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuMaterialsToon/WebgpuMaterialsToonRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuMaterialsToon"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuMaterialsToon")

gvm_add_three_sample_shard(
    NAME WebglMaterialsToon
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMaterialsToon/WebglMaterialsToon.hpp"
    RENDERER_TYPE WebglMaterialsToonRenderer
    RENDERER_FACTORY makeWebglMaterialsToonRenderer
    RUNTIME_ADAPTER_HEADER WebglMaterialsToonRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebglMaterialsToonRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMaterialsToon/WebglMaterialsToonRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebglMaterialsToon"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebglMaterialsToon")

gvm_add_three_sample_shard(
    NAME WebgpuMaterialsBasic
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuMaterialsBasic/WebgpuMaterialsBasic.hpp"
    RENDERER_TYPE WebgpuMaterialsBasicRenderer
    RENDERER_FACTORY makeWebgpuMaterialsBasicRenderer
    RUNTIME_ADAPTER_HEADER WebgpuMaterialsBasicRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::WebgpuMaterialsBasicRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuMaterialsBasic/WebgpuMaterialsBasicRuntimeAdapter.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases/GifImageDecoder.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1BasicRenderSet"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Phase1TextureCases"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/WebgpuMaterialsBasic"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/Phase1BasicRenderSet"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/WebgpuMaterialsBasic")

gvm_add_three_sample_shard(
    NAME MiscControlsOrbit
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/MiscControlsOrbit/MiscControlsOrbit.hpp"
    RENDERER_TYPE MiscControlsOrbitRenderer
    RENDERER_FACTORY makeMiscControlsOrbitRenderer
    RUNTIME_ADAPTER_HEADER MiscControlsOrbitRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::MiscControlsOrbitRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MiscControlsOrbit/MiscControlsOrbitRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MiscControlsOrbit"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/MiscControlsOrbit")

gvm_add_three_sample_shard(
    NAME MiscControlsMap
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/MiscControlsMap/MiscControlsMap.hpp"
    RENDERER_TYPE MiscControlsMapRenderer
    RENDERER_FACTORY makeMiscControlsMapRenderer
    RUNTIME_ADAPTER_HEADER MiscControlsMapRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::MiscControlsMapRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MiscControlsMap/MiscControlsMapRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MiscControlsMap"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/MiscControlsMap")

gvm_add_three_sample_shard(
    NAME MiscControlsTrackball
    DSL_SOURCE
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/MiscControlsTrackball/MiscControlsTrackball.hpp"
    RENDERER_TYPE MiscControlsTrackballRenderer
    RENDERER_FACTORY makeMiscControlsTrackballRenderer
    RUNTIME_ADAPTER_HEADER MiscControlsTrackballRuntimeAdapter.hpp
    RUNTIME_ADAPTER_TYPE GVM::ThreeSamples::MiscControlsTrackballRuntimeAdapter
    HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MiscControlsTrackball/MiscControlsTrackballRuntimeAdapter.cpp"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures"
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MiscControlsTrackball"
    DSL_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl"
        "${CMAKE_CURRENT_SOURCE_DIR}/Dsl/MiscControlsTrackball")

add_dependencies(
    GVMThreeSamplesAll
    GVMThreeSamplesRenderSetPhase0Fixture
    GVMThreeSamplesVerticalSlicesFixture)
foreach(optional_fixture_target IN ITEMS
        GVMThreeSamplesPhase1ShaderCasesFixture
        GVMThreeSamplesWebgpuComputeTextureFixture
        GVMThreeSamplesPhase1TextureCasesFixture
        GVMThreeSamplesWebglBuffergeometryAttributesIntegerFixture
        GVMThreeSamplesWebglCustomAttributesFixture
        GVMThreeSamplesWebglCustomAttributesPointsFixture
        GVMThreeSamplesWebglCustomAttributesPoints2Fixture
        GVMThreeSamplesWebglCustomAttributesPoints3Fixture
        GVMThreeSamplesWebglMaterialsTexturePartialupdateFixture
        GVMThreeSamplesWebglPostprocessingProceduralFixture
        GVMThreeSamplesWebglBuffergeometryIndexedFixture
        GVMThreeSamplesWebglBuffergeometryFixture
        GVMThreeSamplesWebglBuffergeometryUintFixture
        GVMThreeSamplesWebglBuffergeometrySelectiveDrawFixture
        GVMThreeSamplesWebglBuffergeometryInstancingFixture
        GVMThreeSamplesWebglGpgpuBirdsFixture
        GVMThreeSamplesWebglGpgpuProtoplanetFixture
        GVMThreeSamplesWebglGeometryMinecraftFixture
        GVMThreeSamplesWebglPointsWavesFixture
        GVMThreeSamplesWebglInstancingRaycastFixture
        GVMThreeSamplesWebglLoaderPlyFixture
        GVMThreeSamplesWebglLoaderXyzFixture)
    if(TARGET ${optional_fixture_target})
        add_dependencies(GVMThreeSamplesAll ${optional_fixture_target})
    endif()
endforeach()
