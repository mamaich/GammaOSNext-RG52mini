#version 450
#extension GL_GOOGLE_include_directive : require

// Fused output pass, written straight into the presented image (or the
// renderer output). For every output pixel it does the work of the 2D
// compositor apply pass (for the engine shown there) and of the final pass,
// so neither the 2D engine output nor the final output has to be written
// and read back at full resolution.
//
// Per DS pixel the 2D compositor resolve image (DS resolution) holds either
// the final 2D colour or the blend program for the single hi-res source
// (3D on BG0, or a hi-res capture bitmap on BG2/BG3). Only the DS pixels
// whose program needs the source fetch the source subpixel; every other DS
// pixel is a plain nearest upscale of the resolve result.
//
// VKRenderer::ComposeFused() draws each screen as runs of lines with the
// same state (engine shown, display mode, master brightness, the hi-res
// source of the compositor chunk the lines were drawn in), the run's state
// in push constants and the kind of work in cPath, so every branch below is
// uniform over a draw.

// what the run's lines show
//   0  screens disabled: black (the final pass clears)
//   1  display mode 0: white
//   2  engine A FIFO / VRAM display of a plain bank: the per line snapshot
//      of the aux input the final pass would have sampled
//   3  engine A VRAM display of a captured bank: the hi-res capture layer
//   4  the same, from the copy of the rows a later capture overwrote
//   5  2D, no hi-res source: the resolve result, nearest upscaled
//   6  2D with the 3D layer as hi-res source
//   7  2D with a hi-res capture BG as source
//   8  the engine's compositor output (lines composited at full resolution)
//   9  as 7, the capture BG drawn 1:1: the line's values come with the draw
//      (uLine3D), nothing is read per line
//  10  as 9 for a 256 wide capture without mosaic or clamping whose programs
//      are all the source as it is (VKRenderer2D::PlainSourceSection()): the
//      resolve colour, or the source subpixel where the resolve put it on top
//  11  as 10 where the resolve put the source on top at every DS pixel and
//      every subpixel the line reads is opaque: the source subpixel as it is,
//      nothing else read (VKRenderer2D::StraightSourceLine())
layout(constant_id = 0) const int cPath = 5;

// how the pass works with the DS resolution final image (Final1xTex,
// 256x384: screen s at rows 192*s, see VKRenderer::ComposeFused())
//   0  not used: every path does its full work per output pixel
//   1  the pass writing it, one invocation per DS pixel (scale 1, position
//      from gl_FragCoord): the final colour of paths 2 and 5
//   2  the output pass reading it: paths 2 and 5 are a nearest upscale of it
layout(constant_id = 1) const int cMode = 0;
// the master brightness mode of the run's lines for the paths with a hi-res
// source (6, 7, 9, 10 and 11, one pipeline per mode): 0 none, 1 up, 2 down;
// 3 from uBright (the other paths)
layout(constant_id = 2) const int cBright = 3;
// the position comes from gl_FragCoord (uPlace.x): the DS resolution pass
// and MELONDS_VK_FRAGCOORD=1; the output pass takes the varyings
layout(constant_id = 3) const int cFragCoord = 0;
#ifdef OutputFx
// FusedOutputFS_FX, the frontend's LCD effect (OutputGain()): 1 the one
// factor, 2 the factor tile, 3 the factor tile of one channel (R16F). Only
// the pipelines made for it use this variant
// (VKRenderer::MakeFusedFxPipelines()); the pass without the effect is the
// shader without OutputFx, as it was before the effects
layout(constant_id = 4) const int cFx = 1;
#endif

layout(set = 1, binding = 0) uniform usampler2D ResolveTex;
layout(set = 1, binding = 1) uniform sampler2D OutputTex;
layout(set = 1, binding = 7) uniform sampler2DArray AuxCopyTex;
layout(set = 1, binding = 8) uniform sampler2DArray AuxInputTex;
// VKRenderer2D::ResolveColorTex: the resolve colour << 2 and the program head (2DResolveFS)
layout(set = 1, binding = 9) uniform sampler2D ResolveColorTex;
layout(set = 1, binding = 10) uniform sampler2D Final1xTex;
#ifdef OutputFx
// the frontend's effect factors times 4/255: 12 x 12, repeating (nearest), layer = screen * 4 + scale - 1
// (RGBA16F, or R16F with cFx 3)
layout(set = 1, binding = 11) uniform sampler2DArray FxTileTex;
#endif

layout(push_constant) uniform PC
{
    // bits 0-7: scale factor, bit 9: rotated (vertex shader), bit 8: screen,
    // bits 10-11 and 12-20: the frontend's LCD effect's mode and which one it
    // is (for the line keys only), see VKRenderer::SetOutputFx()
    int uConfig;
    int uBright;        // master brightness mode | factor << 8
    int uAuxLayer;
    float uAuxFactor;
    ivec4 uSrc0;        // VKRenderer2D::sFusedSrc::S0
    ivec4 uSrc1;        // VKRenderer2D::sFusedSrc::S1
    // x: take the position from gl_FragCoord instead of the varyings
    // (testing, and the DS resolution pass), y: the screen is drawn rotated
    // by 180 degrees (with x; the vertex shader mirrors the varyings
    // otherwise), zw: viewport origin
    ivec4 uPlace;
    // BG0 offset x, BG0 offset y minus the line, BG0 mosaic enable, mosaic
    // size x of the run's lines
    // (cPath 6; cPath 9: the capture BG's reference x, reference y minus
    // 256 times the line, its mosaic enable, mosaic size x)
    ivec4 uLine3D;
#ifdef OutputFx
    vec4 uFxGain;
#endif
};

// the shown engine's ubScanlineConfig
#define FUSED_SCANLINE_BINDING 0
#define FUSED_NUM_SCANLINES 192
// binding 3 is not read (the 3D layer with the border sampler, see
// VKRenderer::ComposeFused())
#define FUSED_TEX3D 2
#define FUSED_CAPTURE128 4
#define FUSED_CAPTURE256 5
#define FUSED_MOSAIC 6
#define FUSED_SRC_IS_3D(src) (cPath == 6)
#define FUSED_LINE3D uLine3D
#include "FusedCommon.glsl"


layout(location = 0) smooth in vec4 fTexcoord;
// the position in the screen, 0..1
layout(location = 1) smooth in vec2 fUV;

layout(location = 0) out vec4 oColor;

mediump ivec3 MasterBrightness(mediump ivec3 color, mediump int brightmode, mediump int evy)
{
    if (cBright < 3)
        brightmode = cBright;
    if (brightmode == 1)
    {
        // up
        color += (((0x3F - color) * evy) >> 4);
    }
    else if (brightmode == 2)
    {
        // down
        color -= (((color * evy) + 0xF) >> 4);
    }

    return color;
}

// The factor that takes the colour this pass composed (0..63 a channel) to
// the one it writes (0..1): 4/255, or with the frontend's LCD effect the
// effect's factor times that (worked out on the CPU), so the effect adds no
// arithmetic but the fetch of its tile: one factor (mode 1, uFxGain), or the
// factor of the pixel's place in its screen's tile (modes 2 and 3: the tile repeats
// every 12 pixels from the screen's origin, gl_FragCoord / 12 + uFxGain.xy,
// layer uFxGain.z). Never in the DS resolution pass
#ifdef OutputFx
vec3 OutputGain()
{
    if (cMode == 1)
        return vec3(4.0 / 255.0);
    if (cFx == 1)
        return uFxGain.rgb;
    vec4 f = texture(FxTileTex, vec3(gl_FragCoord.xy * (1.0 / 12.0) + uFxGain.xy, uFxGain.z));
    return (cFx == 3) ? f.rrr : f.rgb;
}
#endif

void main()
{
    // the subpixel: its centre in DS pixels and its position at scale. The
    // varyings are those of the compositor apply pass; from gl_FragCoord the
    // centre is computed as (pixel + 0.5) / scale, the same value at the
    // power of two scales (and what a mirrored screen needs)
    vec2 tc;
    ivec2 pixel;
    if (cFragCoord != 0)
    {
        int scale = uConfig & 0xFF;
        pixel = ivec2(gl_FragCoord.xy) - uPlace.zw;
        if (uPlace.y != 0)
            pixel = ivec2((256 * scale) - 1, (192 * scale) - 1) - pixel;
        tc = (vec2(pixel) + 0.5) / float(scale);
    }
    else
    {
        tc = fTexcoord.xy;
        pixel = ivec2(fTexcoord.zw);
    }
    // the subpixel's DS pixel in Final1xTex (nearest: the coordinate is
    // inside the texel, at least 1/8 texel from its edges)
    vec2 uv1x;
    if (cMode == 2)
    {
        vec2 uv = (cFragCoord != 0) ? (tc / vec2(256.0, 192.0)) : fUV;
        uv1x = vec2(uv.x, (uv.y + float((uConfig >> 8) & 1)) * 0.5);
        if (cPath == 2 || cPath == 5)
        {
#ifdef OutputFx
            vec4 t = texture(Final1xTex, uv1x);
            oColor = vec4(t.rgb * (OutputGain() * (255.0 / 4.0)), t.a);
#else
            oColor = texture(Final1xTex, uv1x);
#endif
            return;
        }
    }

    vec2 bgcoord = vec2(tc.x, fract(tc.y));
    int xpos = int(tc.x);
    int line = int(tc.y);

    if (cPath == 0)
    {
        oColor = vec4(0, 0, 0, 1);
        return;
    }

    // the colour maths stay below 2^12: 16 bit integers (relaxed precision)
    // are exact and twice as fast here
    mediump ivec3 col;
    if (cPath == 1)
    {
        // screen disabled (white), no master brightness
        col = ivec3(63, 63, 63);
    }
    else
    {
        if (cPath == 2)
            col = ivec3(texelFetch(AuxInputTex, ivec3(xpos, line, uAuxLayer), 0).rgb * uAuxFactor);
        // normalised nearest fetches at the texel centres (exact): a
        // texelFetch costs much more per output pixel here
        // (256 DS pixels across both images whatever scale they were made
        // at: the texel centres when the output is composed at theirs, the
        // nearest texel when it is composed smaller, see
        // VKRenderer::SetOutputFollowsLayer())
        else if (cPath == 3)
            col = ivec3(texture(Capture256Tex, vec3((vec2(pixel) + 0.5) / float(256 * (uConfig & 0xFF)), uAuxLayer)).rgb * uAuxFactor);
        else if (cPath == 4)
            col = ivec3(texture(AuxCopyTex, vec3((vec2(pixel) + 0.5) / float(256 * (uConfig & 0xFF)), 0)).rgb * uAuxFactor);
        else if (cPath == 10)
        {
            // Path 9's fetches, without the choice of layer: one capture
            // fetch issued with the resolve colour fetch. Every program of
            // these lines is mode 1 with a = 16, no shift and k below 16, for
            // which path 9 computes (s * 16 + k) >> 4 = s: so a DS pixel
            // whose resolve put the source on top shows the source subpixel
            // where it is opaque, and every other subpixel the resolve colour
            vec4 rc = textureLod(ResolveColorTex, (vec2(xpos, line) + 0.5) / vec2(256.0, 192.0), 0);
            vec2 bgpos = vec2(uLine3D.xy) / 256 + tc;
            bgpos.y += uSrc0.w;
            vec4 srccol = textureLod(Capture256Tex, vec3(bgpos / vec2(uSrc1.xy), uSrc0.z), 0);
            mediump ivec4 v = ivec4(rc * 255.0 + 0.5);
            col = v.rgb >> 2;
            if (((v.a >> 5) != 0) && (srccol.a > 0))
            {
                mediump ivec4 s = ivec4(srccol * 255.0) >> ivec4(2,2,2,3);
                col = s.rgb;
            }
        }
        else if (cPath == 11)
        {
            // path 10 with every DS pixel's mode not 0 and every srccol opaque
            vec2 bgpos = vec2(uLine3D.xy) / 256 + tc;
            bgpos.y += uSrc0.w;
            vec4 srccol = textureLod(Capture256Tex, vec3(bgpos / vec2(uSrc1.xy), uSrc0.z), 0);
            mediump ivec4 s = ivec4(srccol * 255.0) >> ivec4(2,2,2,3);
            col = s.rgb;
        }
        else if (cPath == 8)
        {
            ivec2 osize = textureSize(OutputTex, 0);
            col = (ivec4(texelFetch(OutputTex, (pixel * osize.x) / (256 * (uConfig & 0xFF)), 0) * 255.0) >> 2).rgb;
        }
        else
        {
            if (cPath == 5)
            {
                // without a source the resolve pass never writes a program:
                // the resolve colour (nearest, at the texel centre)
                vec4 rc = texture(ResolveColorTex, (vec2(xpos, line) + 0.5) / vec2(256.0, 192.0));
                col = ivec3(rc.rgb * 255.0 + 0.5) >> 2;
            }
            else if (cMode == 1)
            {
                // the DS pixel's colour unless the resolve left a program
                // for the source (alpha 1 in the resolve colour): that one
                // the output pass computes per subpixel
                vec4 rc = texture(ResolveColorTex, (vec2(xpos, line) + 0.5) / vec2(256.0, 192.0));
                if (rc.a != 0.0)
                {
                    oColor = vec4(0.0);
                    return;
                }
                col = ivec3(rc.rgb * 255.0 + 0.5) >> 2;
            }
            else
            {
                // ApplyResolved() from the resolve colour texel, which holds
                // the DS pixel's colour and the head of its program (see
                // 2DResolveFS): the program words are only fetched for the
                // few pixels whose k is neither the colour nor 0. Normalised
                // nearest fetches at the texel centre: the same texel, much
                // cheaper than a texelFetch per output pixel. The texel and
                // the source subpixel are fetched together, before anything
                // decides on them: the pass is bound by the latency of
                // dependent fetches, not by their number
                vec4 rc = textureLod(ResolveColorTex, (vec2(xpos, line) + 0.5) / vec2(256.0, 192.0), 0);
                int mossize = (cPath == 6 || cPath == 9) ? uLine3D.w : uScanline[line].MosaicSize.x;
                if (mossize > 0)
                    MosaicX = texelFetch(MosaicTex, ivec2(xpos, mossize), 0).r;
                vec4 srccol;
                if (cPath == 6)
                    srccol = BG0CalcAndFetch(bgcoord, line, uSrc1);
                else if (cPath == 9)
                    srccol = BGCaptureStraightFetch(tc, uSrc0, uSrc1);
                else
                    srccol = BGCaptureFetch(uSrc0.x, bgcoord, line, uSrc0, uSrc1);

                mediump ivec4 v = ivec4(rc * 255.0 + 0.5);
                col = v.rgb >> 2;
                mediump int mode = v.a >> 5;
                if (mode != 0)
                {
                    if (srccol.a > 0)
                    {
                        mediump ivec4 s = ivec4(srccol * 255.0) >> ivec4(2,2,2,3);
                        mediump ivec3 k;
                        if ((v.r & 3) != 0)
                            k = ((v.r & 1) != 0) ? col : ivec3(0);
                        else
                        {
                            uvec2 prog = textureLod(ResolveTex, (vec2(xpos, line) + 0.5) / vec2(256.0, 192.0), 0).rg;
                            k = ivec3(int(prog.y & 0x7FFu), int((prog.y >> 11) & 0x7FFu), int((prog.y >> 22) | ((prog.x >> 26) << 10)));
                        }
                        if (mode == 1)
                            col = ((s.rgb * (v.a & 0x1F)) + k) >> (4 + (v.g & 1));
                        else
                        {
                            mediump int eva = (s.a & 0x1F) + 1;
                            col = ((s.rgb * eva) + (k * (32 - eva)) + 0x10) >> 5;
                        }
                    }
                    col = clamp(col, 0, 63);
                }
            }
        }

        col = MasterBrightness(col, uBright & 0xFF, uBright >> 8);
    }

    // col is 0..63 here (the brightness keeps it in range): the 8 bit
    // value (col << 2) | (col >> 6) is col * 4
#ifdef OutputFx
    oColor = vec4(vec3(col) * OutputGain(), 1.0);
#else
    oColor = vec4(vec3(col) * (4.0 / 255.0), 1.0);
#endif
}
