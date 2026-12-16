#version 450
// Motion smoothing: each 3D pixel's moves, whole pixels packed as SmoothCommon.glsl
// PackVec with flag 1 (a move of 1000 or more: none, the polygon was not in that frame)
layout(location = 0) in vec4 vMoves;
layout(location = 0) out uvec2 oMoves;

uint Pack(vec2 v)
{
    if (abs(v.x) >= 1000.0 || abs(v.y) >= 1000.0)
        return 0u;
    const ivec2 i = clamp(ivec2(floor(v + 0.5)), ivec2(-63), ivec2(63));
    return (uint(i.x) & 0xFFu) | ((uint(i.y) & 0xFFu) << 8) | (1u << 16);
}

void main()
{
    // (bits 17-31: the surface's depth, for the splat in the exact mode, SmoothSplatCS)
    const uint depth = uint(clamp(gl_FragCoord.z, 0.0, 1.0) * 32767.0) << 17;
    const uint a = Pack(vMoves.xy), b = Pack(vMoves.zw);
    oMoves = uvec2(a != 0u ? a | depth : 0u, b != 0u ? b | depth : 0u);
}
