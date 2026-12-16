#version 450
#extension GL_GOOGLE_include_directive : require

// Default screen shader: a straight copy of the renderer's output.
//
// This is the plug in point for screen shaders (scanlines, LCD grids, colour
// correction): a replacement is any fragment shader with this interface,
// compiled to SPIR-V and passed with --screen-shader.
//   set 0 binding 0: the renderer output, a 2D array (layer = uLayer)
//   push constants:  ScreenParams below (vertex and fragment stages)
//   input 0:         texture coordinates, 0..1 over the DS screen, upright
//
// The built in copy also comes with the panel's colour matrix (PanelColour.glsl); a
// replacement shader is used as it is.

layout(push_constant) uniform ScreenParams
{
    vec2 uSrcSize;
    vec2 uDstSize;
    int uLayer;
    int uRotate180;
    int uFrame;
    int uPad;
};

layout(set = 0, binding = 0) uniform sampler2DArray uScreen;

layout(location = 0) in vec2 fTexcoord;
layout(location = 0) out vec4 oColor;

#include "PanelColour.glsl"

void main()
{
    oColor = PanelOut(vec4(texture(uScreen, vec3(fTexcoord, float(uLayer))).rgb, 1.0));
}
