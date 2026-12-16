#version 450

layout(set = 1, binding = 0) uniform usampler2DArray CurTexture;
layout(set = 1, binding = 1) uniform sampler2DArray Capture128Texture;
layout(set = 1, binding = 2) uniform sampler2DArray Capture256Texture;

layout(set = 0, binding = 0, std140) uniform uConfig
{
    vec2 uScreenSize;
    int uDispCnt;
#ifdef Outline
    int uScale;
#endif
    vec4 uToonColors[32];
    vec4 uEdgeColors[8];
    vec4 uFogColor;
    float uFogDensity[34];
    int uFogOffset;
    int uFogShift;
};

// One source, specialised per draw batch (every branch on a constant folds
// away in the driver). The renderer picks the values from what the whole
// batch has in common, so each variant computes the same as the generic code.
// 0=opaque 1=translucent 2=shadowmask
layout(constant_id = 0) const int cRenderMode = 0;
// 0 = untextured, 1 = texture cache array, 2/3 = 128/256 wide display capture,
// 4 = any (picked per polygon)
layout(constant_id = 1) const int cTexSource = 4;
// polygon blend mode (attr bits 4-5) 0..3, 4 = any (per polygon)
layout(constant_id = 2) const int cBlendMode = 4;
// opaque pixels: drop the ones below alpha 31. Off only when no pixel of the
// batch can be below it (polygon alpha 31 and an opaque texture or decal)
layout(constant_id = 3) const bool cAlphaTest = true;

// the one byte attribute buffer (see 3DEdgeBlockFS)
layout(constant_id = 4) const bool cPackedAttr = false;

// the attribute buffer channels the draw writes (R=1 G=2 B=4, the colour
// mask of attachment 1; 0 for the colour only pass). The depth bytes of a
// WAttr frame are only computed when R and G (written together with the
// depth buffer) reach the buffer
layout(constant_id = 5) const int cAttrMask = 7;

layout(location = 0) smooth in vec4 fColor;
layout(location = 1) smooth in vec2 fTexcoord;
// see 3DRenderVS
layout(location = 2) flat in int fPolyInfo;

#if defined(WBuffer) || defined(WAttr)
layout(location = 3) smooth in float fZ;
#endif

// The edge marking flag of an opaque pixel. The software renderer flags the
// pixels of each row's left and right edge runs and the polygon's first and
// last rows, and the edge marking pass only looks at flagged pixels. Where a
// polygon writes every pixel it covers, a pixel inside it never has a
// neighbour of another polygon ID behind it, so every pixel may carry the
// flag. A polygon that leaves pixels out (texels of alpha 0, or below 31 that
// the translucent draw blends without the ID) has such neighbours inside
// itself, and the flag has to be the real one: the pixel has a neighbour, one
// DS pixel left, right, above or below, outside the polygon, which is where
// an outline weight reaches 0 within that step. Those draws use the Outline
// build of this shader (and of 3DRenderVS), the others this one as it was.
// In the one byte attribute buffer every opaque pixel has bit 6; the Outline
// build sets bit 7 as well on its pixels WITHOUT the edge flag, so the bytes
// of all other draws are the ones they always were.
#ifdef Outline
// see 3DRenderVS
layout(location = 4) noperspective in vec3 fOutline;

// how far each weight moves over one DS pixel, across or down
vec3 OutlineStep()
{
    return max(abs(dFdx(fOutline)), abs(dFdy(fOutline))) * float(uScale);
}
#endif

#ifdef WAttr
// Fogged W-buffered frames with the reversed hardware depth test: the
// fog pass needs the 24 bit depth GL stored, so the attribute buffer
// holds it instead of the polygon ID and edge flag (frames with edge
// marking keep the fragment depth write). R, G and A hold the depth
// bytes (low to high), B the fog flag; the depth bytes are written
// together with the depth buffer (same colour mask as the depth write).
// The value is what the fragment depth fZ became in the D24 buffer
// (fixed point conversion, nearest), see DepthBits()
uint DepthBits(float f)
{
    // f * (2^24 - 1) = f * 2^24 - f, with f * 2^24 exact
    float F = f * 16777216.0;
    float I = floor(F);
    float d = (F - I) - f;
    return uint(int(I) + int(floor(d + 0.5)));
}
vec4 DepthAttr(float f, float fog)
{
    uint d = DepthBits(f);
    return vec4(float(d & 0xFFu) / 255.0, float((d >> 8) & 0xFFu) / 255.0, fog, float((d >> 16) & 0xFFu) / 255.0);
}
#endif

layout(location = 0) out vec4 oColor;
layout(location = 1) out vec4 oAttr;

vec4 FinalColor()
{
    vec4 col;
    vec4 vcol = fColor;
    int blendmode = cBlendMode < 4 ? cBlendMode : ((fPolyInfo >> 7) & 0x3);

    if (blendmode == 2)
    {
        if ((uDispCnt & (1<<1)) == 0)
        {
            // toon
            vec3 tooncolor = uToonColors[int(vcol.r * 31)].rgb;
            vcol.rgb = tooncolor;
        }
        else
        {
            // highlight
            vcol.rgb = vcol.rrr;
        }
    }

    if (cTexSource == 0 || (cTexSource == 4 && (fPolyInfo & (1 << 11)) != 0))
    {
        // no texture
        col = vcol;
    }
    else
    {
        vec3 texcoord = vec3(fTexcoord, (fPolyInfo >> 16) & 0xFFFF);
        vec4 tcol;
        int src = cTexSource < 4 ? cTexSource - 1 : ((fPolyInfo >> 9) & 0x3);
        if (src == 0)
            tcol = vec4(texture(CurTexture, texcoord)) / vec4(63,63,63,31);
        else if (src == 1)
            tcol = texture(Capture128Texture, texcoord);
        else
            tcol = texture(Capture256Texture, texcoord);

        if ((blendmode & 1) != 0)
        {
            // decal
            col.rgb = (tcol.rgb * tcol.a) + (vcol.rgb * (1.0-tcol.a));
            col.a = vcol.a;
        }
        else
        {
            // modulate
            col = vcol * tcol;
        }
    }

    if (blendmode == 2)
    {
        if ((uDispCnt & (1<<1)) != 0)
        {
            vec3 tooncolor = uToonColors[int(vcol.r * 31)].rgb;
            col.rgb = min(col.rgb + tooncolor, 1.0);
        }
    }

    return col.rgba;
}

void main()
{
    if (cRenderMode == 2)
    {
        oColor = vec4(0,0,0,1);
    }
    else
    {
        vec4 col = FinalColor();
        if (cRenderMode == 0)
        {
            // opaque pixels
#ifdef Outline
            // (derivatives are taken before any fragment is dropped, the
            // rest is left to the fragments that stay)
            vec3 ostep = OutlineStep();
#endif
            if (cAlphaTest && col.a < 30.5/31) discard;
#ifdef Outline
            bool outline = any(lessThanEqual(fOutline, ostep));
#endif

#ifdef WAttr
            if ((cAttrMask & 3) != 0)
                oAttr = DepthAttr(fZ, float((fPolyInfo >> 6) & 0x1));
            else
                oAttr = vec4(0.0, 0.0, float((fPolyInfo >> 6) & 0x1), 0.0);
#else
            if (cPackedAttr)
            {
#ifdef Outline
                // and bit 7 on the pixels that do not carry the edge flag
                // (inside the polygon): only this build writes it, and the
                // edge pass of a frame with such a draw looks at it
                oAttr = vec4(float((fPolyInfo & 0x3F) | (outline ? 0x40 : 0xC0)) / 255.0, 0.0, 0.0, 1.0);
#else
                // the polygon ID and the opaque flag in one byte
                oAttr = vec4(float((fPolyInfo & 0x3F) | 0x40) / 255.0, 0.0, 0.0, 1.0);
#endif
            }
            else
            {
                oAttr.r = float(fPolyInfo & 0x3F) / 63.0;
#ifdef Outline
                // edge flag for edge marking (see OutlineStep)
                oAttr.g = outline ? 1.0 : 0.0;
#else
                // edge flag for edge marking: the software renderer flags the
                // pixels on each span's edges, and an opaque pixel inside the
                // span can never have a neighbour of another polygon ID behind
                // it, so flagging every opaque pixel marks the same pixels
                oAttr.g = 1;
#endif
                oAttr.b = float((fPolyInfo >> 6) & 0x1);
                oAttr.a = 1;
            }
#endif
        }
        else
        {
            // translucent pixels
            if (col.a < 0.5/31) discard;
            if (col.a >= 30.5/31) discard;

#ifdef WAttr
            if ((cAttrMask & 3) != 0)
                oAttr = DepthAttr(fZ, 0.0);
            else
                oAttr = vec4(0.0);
#else
            oAttr.b = 0;
            oAttr.a = 1;
#endif
        }

        oColor = col;
    }

#ifdef WBuffer
    gl_FragDepth = fZ;
#endif
}
