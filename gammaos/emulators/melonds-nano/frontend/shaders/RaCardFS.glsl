#version 450
#extension GL_GOOGLE_include_directive : require

// A RetroAchievements picture over the top screen (RaUi.h): a card, the
// progress pill, a challenge badge, a leaderboard's box, or a strip of text
// on its ticker. The picture is premultiplied RGBA drawn in memory at the
// panel's pixels (MenuGfx::Raster()); the box may be larger than that on a
// render bigger than the panel, so it is sampled "sharp": each texel holds
// its colour over its middle and blends into the next over one output pixel
// at its edge (the panel's own scaler then brings it back to its size).

layout(push_constant) uniform CardParams
{
    uint uFlags;        // bit 0: the screen is written rotated by 180 degrees (set by the renderer)
    float uAlpha;       // the box's opacity
    vec2 uSharp;        // output pixels per texel, across and down
    vec4 uSrc;          // the part of the picture shown: x, y, w, h in texels
    vec4 uFade;         // soft left and right edges, as fractions of the box (0: hard)
};

layout(set = 0, binding = 0) uniform sampler2D uPic;

layout(location = 0) in vec2 fBox;
layout(location = 0) out vec4 oColor;

#include "PanelColour.glsl"

void main()
{
    vec2 b = fBox;
    if ((uFlags & 1u) != 0u)
        b = vec2(1.0) - b;
    vec2 t = uSrc.xy + b * uSrc.zw - 0.5;
    vec2 i = floor(t);
    vec2 f = clamp((t - i - 0.5) * max(uSharp, vec2(1.0)) + 0.5, 0.0, 1.0);
    vec4 c = texture(uPic, (i + 0.5 + f) / vec2(textureSize(uPic, 0)));
    float a = uAlpha;
    if (uFade.x > 0.0)
        a *= clamp(b.x / uFade.x, 0.0, 1.0);
    if (uFade.y > 0.0)
        a *= clamp((1.0 - b.x) / uFade.y, 0.0, 1.0);
    oColor = PanelOutPremultiplied(c * a);
}
