// GammaOS LCD screen effects: the DS screen's colour at a panel pixel, as the
// effect's own resampling gives it (ScreenFxFS, and MenuFS for the frozen
// game). The effect's factor then multiplies it.
//
// The resampling works on a grid of the DS screen: the largest whole scale of
// it the viewport shows without shrinking it, never above the image's own
// (512x384 on a 640x480 panel, the hi-res framebuffer drastic-nano's shaders
// get; the image's own scale on a panel as large as it or larger).
//
//   tex, layer   the image holding the screen (linear sampler) and its layer
//   rect         the screen's rectangle in it, normalised (offset, size)
//   src          the screen's size in the image (px): 256 s x 192 s
//   dst          the screen's size on the panel (px, whole)
//   up           the panel pixel on the upright screen
//
// One fetch per pixel: the Mali-G52 pays for every instruction over the
// panel's 600 000 pixels a frame (the copy pass gives the prescale effects
// their grid position from the interpolated texture coordinate, one
// multiply-add, and everything per screen worked out on the CPU).

vec2 FxGrid(vec2 src, vec2 dst)
{
    float s = src.x / 256.0;
    float k = max(1.0, floor(dst.x / 256.0 + 0.001));
    return vec2(256.0, 192.0) * min(s, k);
}

// floor(num / den) of whole numbers held in floats (below 2^24), exactly: a
// division lands a hair to either side of a whole result depending on the
// GPU, one step puts it right. A pixel centre on a texel edge (every fifth
// pixel at 2.5 panel pixels per DS pixel) then belongs to the texel on its
// right or below on every GPU, as exact arithmetic has it
vec2 FxFloorDiv(vec2 num, vec2 den)
{
    vec2 q = floor(num / den);
    return q + vec2(greaterThanEqual(num, den * (q + 1.0))) - vec2(lessThan(num, den * q));
}

// the panel pixel's centre on the DS screen in DS pixels (0..256, 0..192), exactly
vec2 FxDsPos(ivec2 up, ivec2 dst)
{
    vec2 num = vec2(2 * up + 1) * vec2(256.0, 192.0);
    vec2 den = vec2(2 * dst);
    vec2 whole = FxFloorDiv(num, den);
    return whole + (num - whole * den) / den;
}

// The 2xPrescale family and 2x/3xPrescaleFast: the grid upscaled by n with
// nearest filtering, then linearly to the panel. Inside a grid texel that is
// the texel; within half an upscaled texel of its edge a linear blend into the
// next one (drastic-nano's prescale shaders blend exactly there and by exactly
// that weight). One hardware linear fetch does it: inside a grid texel at its
// centre (an image finer than the grid averaged under it), near an edge at the
// right place between the two image texels on either side of it (across a
// DS pixel's edge those are the two DS pixels' colours, so 2D comes out as
// drastic-nano draws it).
//   t     the pixel's centre on the grid in grid texels, less a half
//   r     image texels per grid texel
//   map   image texels to the normalised coordinate: xy scale, zw offset
vec3 FxPrescaleAt(sampler2DArray tex, float layer, vec2 t, vec2 r, float n, vec2 src, vec4 map)
{
    vec2 k = floor(t);
    vec2 w = clamp((t - k - 0.5) * n + 0.5, 0.0, 1.0);
    vec2 at;
    if (r.x == 1.0)
    {
        // the image is the grid (the canvas is composed at its scale): the
        // texel centres and the blend between them
        at = k + 0.5 + w;
    }
    else
    {
        vec2 edge = r * (k + 1.0) - 0.5 + w;
        at = mix(edge, r * (k + 0.5 + w), vec2(equal(w, vec2(0.0))) + vec2(equal(w, vec2(1.0))));
    }
    at = clamp(at, vec2(0.5), src - 0.5);
    return texture(tex, vec3(at * map.xy + map.zw, layer)).rgb;
}

// The 4xLCD family and azahar-nano's set: the grid texel under the pixel, at its centre (an image
// finer than the grid averaged under it by the linear fetch); up is the
// panel pixel on the upright screen, dst the screen's size on the panel
vec3 FxNearestAt(sampler2DArray tex, float layer, vec2 grid, vec2 r, ivec2 dst, ivec2 up, vec4 map)
{
    vec2 t = min(FxFloorDiv(vec2(2 * up + 1) * grid, vec2(2 * dst)), grid - 1.0);
    return texture(tex, vec3((t + 0.5) * r * map.xy + map.zw, layer)).rgb;
}

// the effect's resampling of the screen held in rect of the image (MenuFS)
vec3 ScreenFxSample(int fx, sampler2DArray tex, float layer, vec4 rect, vec2 src, ivec2 dst, ivec2 up)
{
    vec2 grid = FxGrid(src, vec2(dst));
    vec4 map = vec4(rect.zw / src, rect.xy);
    if (fx >= 1 && fx <= 9)
        return FxPrescaleAt(tex, layer, (vec2(up) + 0.5) / vec2(dst) * grid - 0.5, src / grid, fx == 9 ? 3.0 : 2.0,
                            src, map);
    return FxNearestAt(tex, layer, grid, src / grid, dst, up, map);
}
