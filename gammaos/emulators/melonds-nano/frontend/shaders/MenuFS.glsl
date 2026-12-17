#version 450
#extension GL_GOOGLE_include_directive : require

// The in-game menu's pixels (see MenuGfx.cpp for what each kind is given):
//   0 a flat colour (the vertex colours: a fill, a fill fading across)
//   1 an alpha mask from the atlas (text, icons) in the vertex colour
//   2 a picture (the frozen game, a thumbnail), box filtered when it is shrunk
//   3 a stadium or a round box, 4 a disc, 5 a ring, 6 a line: coverage from the distance
//   7 the drawer's frosted glass and its shadow
//   8 a picture with its own alpha
// The coverage of 3 and 4 is the pico menu's: radius minus distance plus a
// half, at pixel centres.

layout(push_constant) uniform MenuParams
{
    vec4 uPanel;        // panel width, height (px), turned, the glass grid holds a picture
    vec4 uGlass;        // drawer width, shadow width (px), mist radius squared (px^2), cell size (px)
    // the grid's span (cells times cell size, px), the panel height for the
    // tint, w: the row of the panel's part of the image (the LCD effect's
    // panel pixels; -1: drawn upright from row 0, for a capture)
    vec4 uGrid;
    vec4 uStop0;        // the tint down the drawer at 0, 0.45 and 1 of the height (recoloured)
    vec4 uStop1;
    vec4 uStop2;
    vec4 uMist;         // the mist in the top corner (recoloured)
    vec4 uAccent;       // the lit edge; w: the drawer's left edge on the panel (px)
};

layout(set = 0, binding = 0) uniform sampler2DArray uTex;
layout(set = 0, binding = 1) uniform sampler2D uGridTex;

layout(location = 0) in vec2 fUv;
layout(location = 1) in vec4 fColor;
layout(location = 2) flat in vec4 fParam;
layout(location = 3) flat in uint fKind;

layout(location = 0) out vec4 oColor;

#include "ScreenFxSample.glsl"
#include "ScreenFxMask.glsl"
#include "PanelColour.glsl"

// fParam: layer, source texels per pixel across and down (w < 0: the frozen
// game shown larger than its image, nearest, VkPresent::NoneNearest); fUv in
// source texels
vec4 Picture()
{
    vec2 ratio = fParam.yz;
    if (fParam.w < 0.0)
    {
        // the DS pixel under the pixel's centre, in whole numbers: a centre
        // on an edge belongs to the pixel right of it or below (the copy pass)
        // (whole numbers held in floats, divided exactly: FxFloorDiv. An integer division
        // has no instruction of its own on the Adreno 610 and took about 8.5 ms a frame
        // over the Duo Lite's two panels while the game ran behind the menu)
        vec2 src = vec2(textureSize(uTex, 0).xy);
        vec2 dst = floor(src / ratio + 0.5);
        vec2 up = floor(fUv / ratio);
        vec2 t = min(FxFloorDiv((2.0 * up + 1.0) * src, 2.0 * dst), src - 1.0);
        return texelFetch(uTex, ivec3(ivec2(t), int(fParam.x)), 0);
    }
    ivec2 n = clamp(ivec2(ceil(ratio - 0.001)), ivec2(1), ivec2(8));
    vec2 size = vec2(textureSize(uTex, 0).xy);
    // (one texel or less per pixel: the one sample the loop would take)
    if (n.x == 1 && n.y == 1)
        return texture(uTex, vec3(fUv / size, fParam.x));
    vec4 sum = vec4(0.0);
    for (int j = 0; j < n.y; j++)
        for (int i = 0; i < n.x; i++)
        {
            vec2 o = (vec2(float(i), float(j)) + 0.5) / vec2(n) - 0.5;
            sum += texture(uTex, vec3((fUv + o * ratio) / size, fParam.x));
        }
    return sum / float(n.x * n.y);
}


// the frozen game with an LCD effect is drawn by a pipeline of its own
// (MenuGfx: UiFxPipe, 1 here); the plain menu pipeline (0) has none of it.
// 2, 3, 4: one kind of quad only, the panels' largest fills drawn without
// the code of every other kind (MenuGfx: PicPipe, GlassPipe, SolidPipe):
// the game's picture with no effect, the drawer's glass, a flat or fading
// colour
layout(constant_id = 0) const int cFx = 0;
// the shapes and the text alone (MenuGfx: UiFlatPipe, 1 here): no picture and
// no glass in it, so the shader the most of the menu's pixels run is a small
// one (their quads never come to this pipeline)
layout(constant_id = 1) const int cFlat = 0;

// The frozen game with the LCD screen effect, the pixels the copy pass draws
// on the panel (ScreenFxFS). fParam.w: ScreenFx::Code() | ScreenFx::kCodeTurned
// when the panel is mounted upside down; fUv in source texels of the upright screen
vec3 FxPicture()
{
    int code = int(fParam.w);
    int fx = code & 0x1F;
    vec2 src = vec2(textureSize(uTex, 0).xy);
    ivec2 dst = ivec2(src / fParam.yz + 0.5);   // the game's rectangle on the panel (px)
    ivec2 up = ivec2(floor(fUv / fParam.yz));   // (fUv at the pixel's centre: half a pixel from an edge)
    vec3 c = ScreenFxSample(fx, uTex, fParam.x, vec4(0.0, 0.0, 1.0, 1.0), src, dst, up);
    // the panel's own pixel (its scan order, from its part's top left)
    ivec2 frag = ivec2(gl_FragCoord.xy);
    ivec2 panel;
    if (uGrid.w >= 0.0)
    {
        panel = frag - ivec2(0, int(uGrid.w));
        // (a panel turned a quarter, MenuVS: the upright pixel, as the copy pass's effect takes it)
        if (uPanel.z == 2.0)
            panel = ivec2(int(uPanel.x) - 1 - panel.y, panel.x);
        else if (uPanel.z == 3.0)
            panel = ivec2(panel.y, int(uPanel.y) - 1 - panel.x);
    }
    else
        panel = ((code & 0x200) != 0) ? (ivec2(uPanel.xy) - 1 - frag) : frag;
    float perDs = max(0.001, min(float(dst.x) / 256.0, float(dst.y) / 192.0));
    return ScreenFxApply(fx, c, panel, FxDsPos(up, dst), (code >> 5) & 0xF, perDs);
}

// fUv: the pixel in the drawer (px from its top left). The game behind is
// blurred where the pixel is on the panel (x plus the drawer's edge), so the
// blur stays put while the drawer slides and fills in under its edge; the
// tint, the mist and the lit edge are the drawer's own and slide with it
vec4 Glass()
{
    float x = floor(fUv.x), y = floor(fUv.y);
    float pw = uGlass.x, sh = uGlass.y;
    if (x >= pw)
    {
        // the shadow: black falling off with the square of the distance
        float f = 256.0 - floor((x - pw) * 256.0 / sh);
        return vec4(0.0, 0.0, 0.0, floor(90.0 * f * f / 65536.0) / 255.0);
    }
    vec3 game = uPanel.w != 0.0 ? texture(uGridTex, (vec2(x + uAccent.w, y) + 0.5) / uGrid.xy).rgb : vec3(0.0);
    float t = (y + 0.5) / uGrid.z;
    vec3 tint = t <= 0.45 ? mix(uStop0.rgb, uStop1.rgb, t / 0.45) : mix(uStop1.rgb, uStop2.rgb, (t - 0.45) / 0.55);
    float d2 = x * x + y * y;
    if (d2 < uGlass.z)
    {
        float f = floor((uGlass.z - d2) * 256.0 / uGlass.z);
        tint = mix(tint, uMist.rgb, floor(f * f * 70.0 / 65536.0) / 256.0);
    }
    vec3 c = mix(game, tint, 180.0 / 256.0);
    if (x >= pw - 1.0)
        c = mix(c, uAccent.rgb, 70.0 / 256.0);
    return vec4(c, 1.0);
}

void main()
{
    if (cFx == 5)
    {
        // the frozen (or running) game with its LCD effect alone (MenuGfx: FxPicPipe), nothing
        // of the other kinds' code in it and nothing blended: the general pipeline with the
        // effect (cFx 1) took about 30 ms a frame over the Duo Lite's two panels while the
        // game ran behind the menu
        oColor = PanelOut(fParam.w > 0.0 ? vec4(clamp(FxPicture(), 0.0, 1.0) * fColor.rgb, fColor.a)
                                         : vec4(Picture().rgb * fColor.rgb, fColor.a));
        return;
    }
    if (cFx == 2)
    {
        oColor = PanelOut(vec4(Picture().rgb * fColor.rgb, fColor.a));
        return;
    }
    if (cFx == 3)
    {
        oColor = PanelOut(Glass());
        return;
    }
    if (cFx == 4)
    {
        oColor = PanelOut(fColor);
        return;
    }
    vec4 c = fColor;
    switch (fKind)
    {
    case 1u:
        c.a *= texture(uTex, vec3(fUv, 0.0)).r;
        break;
    case 2u:
        if (cFlat != 0)
            break;
        if (cFx != 0 && fParam.w > 0.0)
            c = vec4(clamp(FxPicture(), 0.0, 1.0) * fColor.rgb, fColor.a);
        else
            c = vec4(Picture().rgb * fColor.rgb, fColor.a);
        break;
    case 3u:
    {
        // fParam: width, height (a stadium), or z: the corners' radius (a
        // round box); fUv from the box's top left
        if (fParam.z > 0.0)
        {
            vec2 hs = fParam.xy * 0.5;
            vec2 q = abs(fUv - hs) - (hs - vec2(fParam.z));
            float d = length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - fParam.z;
            c.a *= clamp(0.5 - d, 0.0, 1.0);
            break;
        }
        float r = fParam.y * 0.5;
        float cx = clamp(fUv.x, r, fParam.x - r);
        c.a *= clamp(r - length(vec2(fUv.x - cx, fUv.y - r)) + 0.5, 0.0, 1.0);
        break;
    }
    case 4u:
        // fParam.x: radius; fUv from the centre
        c.a *= clamp(fParam.x - length(fUv) + 0.5, 0.0, 1.0);
        break;
    case 5u:
    {
        // fParam: outer radius, stroke
        float d = length(fUv);
        c.a *= clamp(fParam.x - d + 0.5, 0.0, 1.0) - clamp(fParam.x - fParam.y - d + 0.5, 0.0, 1.0);
        break;
    }
    case 6u:
        // fParam.x: half the width; fUv.y across the line
        c.a *= clamp(fParam.x + 0.5 - abs(fUv.y), 0.0, 1.0);
        break;
    case 7u:
        if (cFlat != 0)
            break;
        c = Glass();
        break;
    case 8u:
    {
        if (cFlat != 0)
            break;
        // a picture with its own alpha (MenuDrawList::Bitmap(): a badge, an avatar)
        vec4 p = Picture();
        c = vec4(p.rgb * fColor.rgb, fColor.a * p.a);
        break;
    }
    default:
        break;
    }
    oColor = PanelOut(c);
}
