# melonds-vktest: headless Vulkan renderer vs software renderer comparison

add_executable(melonds-vktest
    main.cpp
    Platform.cpp
    vktest.h
    # the frontend's LCD effect factors (--fx)
    ../frontend/ScreenFxTile.cpp
    ../frontend/ScreenFxTile.h
    # the frontend's motion smoothing (--smooth)
    ../frontend/MotionSmooth.cpp
    ../frontend/MotionSmooth.h)

find_program(VKTEST_GLSLC glslc
    PATHS "$ENV{ANDROID_NDK_HOME}/shader-tools/linux-x86_64" "/work/android-ndk-r27c/shader-tools/linux-x86_64")
set(VKTEST_SHADER_DIR "${CMAKE_CURRENT_BINARY_DIR}/frontend_shaders")
file(MAKE_DIRECTORY "${VKTEST_SHADER_DIR}")
set(VKTEST_SHADER_OUT "")
foreach(SH Smooth3DVS Smooth3DFS SmoothNatCS SmoothRangeCS SmoothMatchCS SmoothVoteCS SmoothTidyCS SmoothPickCS SmoothEdgeCS SmoothDecideCS SmoothWarpCS SmoothKeepCS SmoothPaintCS SmoothPaintSbCS SmoothSplatCS SmoothSafeCS SmoothRedrawCS)
    set(out "${VKTEST_SHADER_DIR}/${SH}.spv.inc")
    if (SH MATCHES "VS$")
        set(stage vert)
    elseif (SH MATCHES "CS$")
        set(stage comp)
    else()
        set(stage frag)
    endif()
    add_custom_command(
        OUTPUT "${out}"
        COMMAND "${VKTEST_GLSLC}" -fshader-stage=${stage} --target-env=vulkan1.1 -O -mfmt=c
            -o "${out}" "${CMAKE_CURRENT_SOURCE_DIR}/../frontend/shaders/${SH}.glsl"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/../frontend/shaders/${SH}.glsl"
            "${CMAKE_CURRENT_SOURCE_DIR}/../frontend/shaders/SmoothCommon.glsl"
            "${CMAKE_CURRENT_SOURCE_DIR}/../frontend/shaders/SmoothPaint.glsl"
        VERBATIM)
    list(APPEND VKTEST_SHADER_OUT "${out}")
endforeach()
add_custom_target(melonds-vktest-shaders DEPENDS ${VKTEST_SHADER_OUT})
add_dependencies(melonds-vktest melonds-vktest-shaders)

target_include_directories(melonds-vktest PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../frontend" "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(melonds-vktest PRIVATE core ${CMAKE_DL_LIBS})

