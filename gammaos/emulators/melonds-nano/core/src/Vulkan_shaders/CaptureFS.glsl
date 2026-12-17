#version 450
#extension GL_GOOGLE_include_directive : require

// FusedA: source A is engine A's 2D output, computed here per subpixel from
// the compositor resolve image like the fused output pass does, for the lines
// whose full resolution compositor output was not made (see
// VKRenderer2D::RenderScreen()); the other lines sample it as usual
//
// SelfB: source B is the destination itself (a capture blending with the
// VRAM bank it writes, same offset): each output texel reads its own old
// value as input attachment, no copy of the bank is made

layout(set = 1, binding = 0) uniform sampler2D InputTexA;
layout(set = 1, binding = 1) uniform sampler2DArray InputTexB;

layout(set = 0, binding = 0, std140) uniform ubCaptureConfig
{
    vec2 uInvCaptureSize;
    int uSrcALayer;
    int uSrcBLayer;
    int uSrcBOffset;
    int uDstMode;
    ivec2 uBlendFactors;
    vec4 uSrcAOffset[48];
    float uSrcBColorFactor;
};

layout(location = 0) smooth in vec4 fTexcoord;

layout(location = 0) out vec4 oColor;

#ifdef SelfB
layout(input_attachment_index = 0, set = 2, binding = 0) uniform subpassInput InputSelfB;
#endif

#ifdef FusedA
// source position in DS pixels
layout(location = 1) smooth in vec2 fSrc;
// cSrcA 3: the 3D layer coordinate (see CaptureVS)
layout(location = 2) smooth in vec2 fTex3D;

layout(set = 1, binding = 2) uniform usampler2D ResolveTexA;
// VKRenderer2D::ResolveColorTex of engine A: colour << 2, alpha: role != 0
layout(set = 1, binding = 8) uniform sampler2D ResolveColorTexA;

// how the draw's lines get source A (VKRenderer::DoCapture() draws runs of
// lines that agree): 0 sampled from InputTexA, 1 the resolve result (no hi-res
// source), 2 with the 3D layer as hi-res source, 3 the same without mosaic,
// from the DS resolution programs of CaptureProgFS
layout(constant_id = 0) const int cSrcA = 0;

// CaptureProgFS's outputs (cSrcA 3)
layout(set = 1, binding = 9) uniform sampler2D CapProgTex;
layout(set = 1, binding = 10) uniform sampler2D CapTransTex;

// VKRenderer2D::sFusedSrc of the run's lines
layout(push_constant) uniform PC
{
    ivec4 uSrc0;
    ivec4 uSrc1;
    // BG0 offset x, BG0 offset y minus the line, BG0 mosaic enable, mosaic
    // size x of the run's lines
    // (cSrcA 2 and 3)
    ivec4 uLine3D;
};

#define FUSED_SCANLINE_BINDING 1
#define FUSED_NUM_SCANLINES 192
// binding 4 is not read (see VKRenderer::DoCapture())
#define FUSED_TEX3D 3
#define FUSED_CAPTURE128 5
#define FUSED_CAPTURE256 6
#define FUSED_MOSAIC 7
#define FUSED_SRC_IS_3D(src) (cSrcA >= 2)
#define FUSED_LINE3D uLine3D
#include "FusedCommon.glsl"
#endif

#ifdef FusedA
// cSrcA 3: what ApplyResolved() returns (halved false) or that >> 1, as
// float. The same 3D fetch, then the program in float: s, the 3D colour >> 2
// (alpha >> 3), is floor(c * 255 * 2^-n), the product the integer path
// converts scaled by a power of two; every other value is an integer or one
// scaled by a power of two, so each floor() is exactly the integer path's
// shift. The clamp to 0..63 then >> 1 is floor(min(y / 2, 31.75)) of the
// value y the integer path shifts (never negative).
vec3 Col3D(bool halved)
{
    // nearest, never at a texel edge (fSrc is at subpixel centres)
    vec2 c1x = fSrc * vec2(1.0 / 256.0, 1.0 / 192.0);
    vec4 p = texture(CapProgTex, c1x);
    if (p.w == 0.0)
        return halved ? p.rgb : texture(CapTransTex, c1x).rgb;
    // the texel BG0CalcAndFetch() picks: the position is a subpixel centre,
    // a quarter texel at least from an edge, far more than the interpolation
    // can move it
    vec4 t = textureLod(Tex3D, fTex3D, 0);
    if (!(t.a > 0.0))
    {
        vec3 c = texture(CapTransTex, c1x).rgb;
        return halved ? floor(c * 0.5) : c;
    }
    vec3 s = floor(t.rgb * 63.75);
    vec3 y2;
    if (p.w > 0.0)
        y2 = s * (p.w - 1.0) + p.rgb;
    else
    {
        float e = floor(t.a * 31.875) + 1.0;
        y2 = (s - p.rgb) * (e * (1.0 / 64.0)) + (p.rgb * 0.5 + 0.25);
    }
    return halved ? floor(min(y2, 31.75)) : floor(min(y2 * 2.0, 63.5));
}
#endif

ivec4 FetchA(vec2 coordA)
{
#ifdef FusedA
    if (cSrcA == 3)
        return ivec4(ivec3(Col3D(false)) << 2, 255);
    if (cSrcA != 0)
    {
        int line = int(fSrc.y);
        int xpos = int(fSrc.x);
        ivec3 col;
        if (cSrcA == 1)
        {
            // no source: the resolve colour (see FusedOutputFS path 5)
            vec4 rc = texture(ResolveColorTexA, (vec2(xpos, line) + 0.5) / vec2(256.0, 192.0));
            col = ivec3(rc.rgb * 255.0 + 0.5) >> 2;
        }
        else
        {
            // normalised nearest fetch at the texel centre (see FusedOutputFS)
            uvec2 prog = texture(ResolveTexA, (vec2(xpos, line) + 0.5) / vec2(256.0, 192.0)).rg;
            col = ApplyResolved(prog, line, xpos, vec2(fSrc.x, fract(fSrc.y)), uSrc0, uSrc1);
        }
        // what the apply pass writes: col << 2, alpha 1
        return ivec4(col << 2, 255);
    }
#endif
    return ivec4(texture(InputTexA, coordA) * 255.0);
}

// FetchA(coordA) >> 3 as float
vec4 FetchA5(vec2 coordA)
{
#ifdef FusedA
    if (cSrcA == 3)
        return vec4(Col3D(true), 31.0);
    if (cSrcA != 0)
    {
        ivec4 a = FetchA(coordA) >> 3;
        return vec4(a);
    }
#endif
    return floor(texture(InputTexA, coordA) * 255.0 * 0.125);
}

vec4 FetchB(vec3 coordB)
{
#ifdef SelfB
    // the texel this invocation writes: coordB samples the same one
    return subpassLoad(InputSelfB);
#else
    return texture(InputTexB, coordB);
#endif
}

float GetSrcAPos(float line)
{
    int iline = int(line);
    float a = uSrcAOffset[iline>>2][iline&0x3];
    iline++;
    float b = uSrcAOffset[iline>>2][iline&0x3];
    return mix(a, b, fract(line));
}

void main()
{
    vec2 coordA = fTexcoord.xy;
    vec3 coordB = vec3(fTexcoord.xw, uSrcBLayer);
    ivec4 cap_out;

    // apply scroll for 3D layer, if we're capturing that
    if (uSrcALayer == 1)
    {
        int line = int(fTexcoord.z);
        coordA.x += uSrcAOffset[line>>2][line&0x3];
        //coordA.x += GetSrcAPos(fTexcoord.z);
    }

    if (uDstMode == 0)
    {
        // source A only
        cap_out = FetchA(coordA);
    }
    else if (uDstMode == 1)
    {
        // source B only
        cap_out = ivec4(FetchB(coordB) * uSrcBColorFactor);
    }
    else
    {
        // sources A and B blended, in float: every value is a small integer
        // (exact in fp32), and floor(x * 2^-n) of the product x the integer
        // path converted is that conversion shifted right by n. The integer
        // multiplies and conversions cost several times more on Mali.
        vec4 srcA = FetchA5(coordA);
        // (b * f) * 2^-3 rounds as b * f does
        vec4 srcB = floor(FetchB(coordB) * (uSrcBColorFactor * 0.125));

        float eva = float(uBlendFactors[0]);
        float evb = float(uBlendFactors[1]);

        float aa = (srcA.a > 0.0) ? 1.0 : 0.0;
        float ab = (srcB.a > 0.0) ? 1.0 : 0.0;

        vec3 sum = (srcA.rgb * (aa * eva)) + (srcB.rgb * (ab * evb)) + 8.0;
        // (the value is stored as unorm8: within far less than half a step
        // of the integer path's (x << 3) / 255)
        vec3 rgb = min(floor(sum * 0.0625), 31.0) * (8.0 / 255.0);
        float a = max((eva > 0.0) ? aa : 0.0, (evb > 0.0) ? ab : 0.0);
        oColor = vec4(rgb, a);
        return;
    }

    oColor = vec4(vec3(cap_out.rgb) / 255.0, (cap_out.a>0) ? 1.0 : 0.0);
}
