#version 450

// The DS resolution form of engine A's resolve programs for the fused
// display capture (CaptureFS cSrcA 3): what the capture runs per subpixel
// with the 3D layer as hi-res source, as floats it can use as they are
// instead of unpacking the 64 bit program for every subpixel. Every value
// is a small integer or one scaled by a power of two, exact in fp16.
//
// The capture's blend reads the colour >> 1: the program is halved too.
// oProg: mode 0 (the source does not matter): the colour >> 1, w 0
//        mode 1, (s * a + k) >> shift: k * 2^-(shift + 1), w
//          1 + a * 2^-(shift + 1)
//        3D blend, (s * e + k * (32 - e) + 16) >> 5: k, w -1
// oTrans: the colour (for mode 0, and a transparent source)

layout(set = 1, binding = 0) uniform usampler2D ResolveTex;

layout(location = 0) out vec4 oProg;
layout(location = 1) out vec4 oTrans;

void main()
{
    uvec2 prog = texelFetch(ResolveTex, ivec2(gl_FragCoord.xy), 0).rg;

    // see FusedCommon.glsl: Unpack18(), RunResolved(), ApplyResolved()
    vec3 trans = clamp(vec3(uvec3(prog.x, prog.x >> 6, prog.x >> 12) & 0x3Fu), 0.0, 63.0);
    vec3 k = vec3(float(prog.y & 0x7FFu), float((prog.y >> 11) & 0x7FFu), float((prog.y >> 22) | ((prog.x >> 26) << 10)));
    uint mode = (prog.x >> 18) & 0x3u;

    if (mode == 0u)
        oProg = vec4(floor(trans * 0.5), 0.0);
    else if (mode == 1u)
    {
        float scale = ((prog.x >> 25) & 0x1u) != 0u ? (1.0 / 64.0) : (1.0 / 32.0);
        oProg = vec4(k * scale, 1.0 + float((prog.x >> 20) & 0x1Fu) * scale);
    }
    else
        oProg = vec4(k, -1.0);
    oTrans = vec4(trans, 0.0);
}
