#version 450
#extension GL_GOOGLE_include_directive : require

// The in-game menu's ground on a panel (MenuGfx.cpp): a picture of the panel's
// own size copied texel for pixel, in the vertex colour (the frozen game as
// MakeFxShown() drew it, the lower panel's dim folded in; or Rest, the upper
// panel with the open drawer's glass). It covers what it is drawn on, so it
// is not blended, and it takes no filter: the kind of MenuFS.glsl that draws
// it (2, a picture) would sample the same texel with all of its other parts
// in the way.

layout(set = 0, binding = 0) uniform sampler2DArray uTex;

layout(location = 0) in vec2 fUv;
layout(location = 1) in vec4 fColor;
layout(location = 2) flat in vec4 fParam;   // x: the layer

layout(location = 0) out vec4 oColor;

#include "PanelColour.glsl"

void main()
{
    vec3 t = texelFetch(uTex, ivec3(ivec2(fUv), int(fParam.x)), 0).rgb;
    oColor = PanelOut(vec4(t * fColor.rgb, 1.0));
}
