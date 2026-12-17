#version 450
#extension GL_GOOGLE_include_directive : require

// The copy pass with an LCD screen effect (VkPresent, ScreenFx.h): one DS
// screen drawn at the panel's own resolution, resampled as the effect does it
// (ScreenFxSample.glsl) and multiplied by the effect's factor: one for every
// pixel, or the pixel's factor from a small tile that repeats over the screen
// (worked out on the CPU, ScreenFxTile.h). The factor's position comes from
// gl_FragCoord, so every panel pixel gets what drastic-nano's shader of the
// same name gives it there.

// the first 32 bytes are ScreenVS's ScreenParams; the rest is worked out per
// screen on the CPU (VkPresent::FxPush()), so a pixel costs a few
// multiply-adds and two fetches
layout(push_constant) uniform FxParams
{
    vec2 uSrcSize;      // the screen's size in the sampled image, px (256 s x 192 s)
    vec2 uDstSize;      // the screen's size on the panel, px
    int uLayer;         // the image layer holding it
    int uRotate180;     // the panel is mounted upside down (1), turned a quarter (2, 3: ScreenVS); then
                        // uDstSize is the upright screen's size and the tile is looked up upright
    int uFrame;
    int uCode;          // the effect | 0 no factor, 1 uGain, 2 the tile << 8 | the short prescale << 16
                        // | the supersample << 17 | its four fetches << 18
    vec4 uMap;          // image texels to the normalised coordinate: xy scale, zw offset (the short prescale: + half a texel)
    ivec4 uOrigins;     // zw: the top left of the screen's viewport in the target
    vec4 uGain;         // xyz: the one factor (mode 1); w: the tile's layer (mode 2)
    vec4 uTileMap;      // the tile coordinate: gl_FragCoord.xy * xy + zw
    vec4 uGrid;         // xy: the grid (ScreenFxSample.glsl), zw: image texels per grid texel
                        // (the supersample: xy the image's screen size, zw a quarter of a pixel's footprint)
};

layout(set = 0, binding = 0) uniform mediump sampler2DArray uScreen;
layout(set = 0, binding = 1) uniform mediump sampler2DArray uFxTile;     // nearest, repeating

layout(location = 0) in vec2 fTexcoord;     // the upright screen, 0..1 (ScreenVS)
layout(location = 0) out vec4 oColor;

#include "ScreenFxSample.glsl"
#include "PanelColour.glsl"

// the upright screen's pixel of a pixel `local` of the viewport (the screen as the panel scans
// it) on a panel turned a quarter: 2, the screen's top along the viewport's left column; 3, the
// other way; dst the upright screen's size
ivec2 QuarterUpright(ivec2 local, ivec2 dst)
{
    return uRotate180 == 2 ? ivec2(dst.x - 1 - local.y, local.x) : ivec2(local.y, dst.y - 1 - local.x);
}

void main()
{
    int fx = uCode & 0xFF;
    mediump vec3 c;
    if ((uCode & 0x20000) != 0)
    {
        // the prescale effects on an image finer than the panel's pixels: the
        // pixel's footprint on it averaged, by one linear fetch at its centre
        // (the image at most twice the pixel across), else by four at the
        // centres of its quarters (VkPresent::SupersampleFx())
        vec2 at = fTexcoord * uGrid.xy;
        vec2 lo = vec2(0.5), hi = uSrcSize - 0.5;
        if ((uCode & 0x40000) != 0)
        {
            vec2 q = uGrid.zw;
            c = 0.25 * (texture(uScreen, vec3(clamp(at - q, lo, hi) * uMap.xy + uMap.zw, float(uLayer))).rgb +
                        texture(uScreen, vec3(clamp(at + vec2(q.x, -q.y), lo, hi) * uMap.xy + uMap.zw, float(uLayer))).rgb +
                        texture(uScreen, vec3(clamp(at + vec2(-q.x, q.y), lo, hi) * uMap.xy + uMap.zw, float(uLayer))).rgb +
                        texture(uScreen, vec3(clamp(at + q, lo, hi) * uMap.xy + uMap.zw, float(uLayer))).rgb);
        }
        else
            c = texture(uScreen, vec3(clamp(at, lo, hi) * uMap.xy + uMap.zw, float(uLayer))).rgb;
    }
    else if ((uCode & 0x10000) != 0)
    {
        // the prescale from an image that is the grid (the canvas), the
        // screen at most twice the grid's size on the panel: the blend never
        // reaches past an edge texel's centre, so FxPrescaleAt() without its
        // clamp (the half texel is in uMap.zw)
        float n = (fx == 9) ? 3.0 : 2.0;
        vec2 t = fTexcoord * uGrid.xy - 0.5;
        vec2 k = floor(t);
        vec2 w = clamp((t - k) * n + (0.5 - 0.5 * n), 0.0, 1.0);
        c = texture(uScreen, vec3((k + w) * uMap.xy + uMap.zw, float(uLayer))).rgb;
    }
    else if (fx >= 1 && fx <= 9)
    {
        c = FxPrescaleAt(uScreen, float(uLayer), fTexcoord * uGrid.xy - 0.5, uGrid.zw, fx == 9 ? 3.0 : 2.0,
                         uSrcSize, uMap);
    }
    else
    {
        // the 4xLCD family and azahar-nano's set sample the DS pixels as they
        // are: exactly, from the pixel (a centre on a DS pixel's edge goes
        // right and down)
        ivec2 dst = ivec2(uDstSize + 0.5);
        ivec2 local = ivec2(gl_FragCoord.xy) - uOrigins.zw;
        ivec2 up;
        if (uRotate180 >= 2)
            up = QuarterUpright(local, dst);
        else
            up = (uRotate180 != 0) ? (dst - 1 - local) : local;
        c = FxNearestAt(uScreen, float(uLayer), uGrid.xy, uGrid.zw, dst, up, uMap);
    }
    int mode = (uCode >> 8) & 0xFF;
    if (mode == 1)
        c *= uGain.rgb;
    else if (mode == 2)
    {
        if (uRotate180 >= 2)
        {
            // a panel turned a quarter: the tile is the upright screen's (VkPresent::BuildFxTiles()),
            // taken at the upright pixel, so the effect looks as on an unturned panel
            ivec2 up = QuarterUpright(ivec2(gl_FragCoord.xy) - uOrigins.zw, ivec2(uDstSize + 0.5));
            c *= texture(uFxTile, vec3((vec2(up) + 0.5) * uTileMap.xy, uGain.w)).rgb;
        }
        else
            c *= texture(uFxTile, vec3(gl_FragCoord.xy * uTileMap.xy + uTileMap.zw, uGain.w)).rgb;
    }
    oColor = PanelOut(vec4(c, 1.0));
}
