# Vulkan shaders: every <Name>.glsl here is compiled to SPIR-V with glslc and
# written as a C initializer list to ${CMAKE_CURRENT_BINARY_DIR}/<Name>.spv.inc,
# which the renderers include as "Vulkan_shaders/<Name>.spv.inc".

find_program(GLSLC_EXECUTABLE glslc
    HINTS
        "$ENV{ANDROID_NDK_HOME}/shader-tools/linux-x86_64"
        "$ENV{ANDROID_NDK_HOME}"
        "${CMAKE_ANDROID_NDK}/shader-tools/linux-x86_64"
        "${ANDROID_NDK}/shader-tools/linux-x86_64"
        "/work/android-ndk-r27c/shader-tools/linux-x86_64"
    NO_CMAKE_FIND_ROOT_PATH)

if (NOT GLSLC_EXECUTABLE)
    message(FATAL_ERROR "glslc not found: set ANDROID_NDK_HOME or GLSLC_EXECUTABLE")
endif()
message(STATUS "Vulkan shaders: using ${GLSLC_EXECUTABLE}")

set(VULKAN_SHADER_NAMES
    2DLayerPreVS
    2DLayerPreFS
    2DSpritePreVS
    2DSpritePreFS
    2DSpriteVS
    2DSpriteFS
    2DCompositorVS
    2DCompositorFS

    FinalPassVS
    FinalPassFS
    CaptureVS
    CaptureFS
    CaptureDownscaleVS
    CaptureProgFS
    FusedOutputVS
    FusedOutputFS

    3DClearVS
    3DClearFS
    3DClearBitmapVS
    3DClearBitmapFS
    3DRenderVS
    3DRenderFS
    3DFinalPassVS
    3DFinalPassEdgeFS
    3DFinalPassFogFS
    3DEdgeBlockFS
    3DEdgeTileVS
    3DFogTileVS
)

set(VULKAN_SHADER_OUT_DIR "${CMAKE_CURRENT_BINARY_DIR}")
set(VULKAN_SHADER_OUT "")

# out_name: generated include name, src_name: .glsl source, extra: glslc flags
function(melonds_vk_shader out_name src_name)
    if (out_name MATCHES "_CS$")
        set(shtype comp)
    elseif (src_name MATCHES "VS$")
        set(shtype vert)
    elseif (src_name MATCHES "FS$")
        set(shtype frag)
    elseif (src_name MATCHES "CS$")
        set(shtype comp)
    else()
        message(FATAL_ERROR "Vulkan shader ${src_name}: cannot tell the shader type from the name")
    endif()

    set(input "${CMAKE_CURRENT_SOURCE_DIR}/${src_name}.glsl")
    set(output "${VULKAN_SHADER_OUT_DIR}/${out_name}.spv.inc")
    add_custom_command(
        OUTPUT "${output}"
        COMMAND "${GLSLC_EXECUTABLE}"
            -fshader-stage=${shtype}
            --target-env=vulkan1.1
            -O
            ${ARGN}
            -mfmt=c
            -o "${output}"
            "${input}"
        DEPENDS "${input}" "${CMAKE_CURRENT_SOURCE_DIR}/FusedCommon.glsl"
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        COMMENT "glslc ${out_name}"
        VERBATIM)
    set(VULKAN_SHADER_OUT ${VULKAN_SHADER_OUT} "${output}" PARENT_SCOPE)
endfunction()

foreach(SH_NAME ${VULKAN_SHADER_NAMES})
    melonds_vk_shader(${SH_NAME} ${SH_NAME})
endforeach()

# the fused output pass with the frontend's LCD effect (VKRenderer::SetOutputFx())
melonds_vk_shader(FusedOutputFS_FX FusedOutputFS -DOutputFx)
# W buffer variants of the polygon shaders
melonds_vk_shader(3DRenderVS_W 3DRenderVS -DWBuffer)
melonds_vk_shader(3DRenderFS_W 3DRenderFS -DWBuffer)
# W-buffering with a reversed float depth buffer and the hardware depth test
melonds_vk_shader(3DRenderVS_WR 3DRenderVS -DWRev)
melonds_vk_shader(3DClearVS_WR 3DClearVS -DWRev)
melonds_vk_shader(3DClearBitmapFS_WR 3DClearBitmapFS -DWRev)
# the same for fogged frames, with the depth kept in the attribute buffer
melonds_vk_shader(3DRenderFS_WA 3DRenderFS -DWAttr)
melonds_vk_shader(3DClearFS_WA 3DClearFS -DWAttr)
melonds_vk_shader(3DClearBitmapFS_WA 3DClearBitmapFS -DWRev -DWAttr)
melonds_vk_shader(3DFinalPassFogFS_WA 3DFinalPassFogFS -DWAttr)
# opaque draws that work out the edge marking flag per pixel
melonds_vk_shader(3DRenderVS_O 3DRenderVS -DOutline)
melonds_vk_shader(3DRenderFS_O 3DRenderFS -DOutline)
melonds_vk_shader(3DRenderVS_W_O 3DRenderVS -DWBuffer -DOutline)
melonds_vk_shader(3DRenderFS_W_O 3DRenderFS -DWBuffer -DOutline)
melonds_vk_shader(3DRenderVS_WR_O 3DRenderVS -DWRev -DOutline)
# draws of "equal" depth test polygons that write no depth: the test's margin
melonds_vk_shader(3DRenderVS_M 3DRenderVS -DDepthMargin)
melonds_vk_shader(3DRenderVS_W_M 3DRenderVS -DWBuffer -DDepthMargin)
melonds_vk_shader(3DRenderVS_WR_M 3DRenderVS -DWRev -DDepthMargin)
melonds_vk_shader(3DRenderVS_O_M 3DRenderVS -DOutline -DDepthMargin)
melonds_vk_shader(3DRenderVS_W_O_M 3DRenderVS -DWBuffer -DOutline -DDepthMargin)
melonds_vk_shader(3DRenderVS_WR_O_M 3DRenderVS -DWRev -DOutline -DDepthMargin)
# the edge pass of a frame with such draws
melonds_vk_shader(3DEdgeBlockFS_O 3DEdgeBlockFS -DOutline)
melonds_vk_shader(3DFinalPassEdgeFS_O 3DFinalPassEdgeFS -DOutline)
# edge marking with antialiasing: the colour behind a marked pixel
# (the block pass with the colour, _U, and without it, _N)
melonds_vk_shader(3DEdgeBlockFS_U 3DEdgeBlockFS -DUnder=1)
melonds_vk_shader(3DEdgeBlockFS_UO 3DEdgeBlockFS -DUnder=1 -DOutline)
melonds_vk_shader(3DEdgeBlockFS_N 3DEdgeBlockFS -DUnder=2)
melonds_vk_shader(3DEdgeBlockFS_NO 3DEdgeBlockFS -DUnder=2 -DOutline)
melonds_vk_shader(3DEdgeTileVS_U 3DEdgeTileVS -DUnder=1)
melonds_vk_shader(3DFinalPassEdgeFS_U 3DFinalPassEdgeFS -DUnder=1)
melonds_vk_shader(3DFinalPassEdgeFS_UO 3DFinalPassEdgeFS -DUnder=1 -DOutline)

# display capture with engine A's output computed in the pass
melonds_vk_shader(CaptureVS_FA CaptureVS -DFusedA)
melonds_vk_shader(CaptureFS_FA CaptureFS -DFusedA)
# the same, reading source B from the destination texel (input attachment)
melonds_vk_shader(CaptureFS_SB CaptureFS -DSelfB)
melonds_vk_shader(CaptureFS_FA_SB CaptureFS -DFusedA -DSelfB)

# hybrid 2D compositor: DS resolution resolve (its own source) and per subpixel apply
melonds_vk_shader(2DCompositorFS_R 2DResolveFS)
melonds_vk_shader(2DResolve_CS 2DResolveFS -DCompute)
melonds_vk_shader(2DCompositorFS_A 2DCompositorFS -DApply)
# the same pair for an engine with two hi-res sources at once
melonds_vk_shader(2DCompositorFS_RD 2DResolveFS -DDual)
melonds_vk_shader(2DCompositorFS_AD 2DCompositorFS -DApply -DDual)

add_custom_target(Vulkan_shaders ALL DEPENDS ${VULKAN_SHADER_OUT})
add_dependencies(core Vulkan_shaders)
