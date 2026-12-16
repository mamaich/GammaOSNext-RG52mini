#version 450

// same varyings as 2DCompositorVS, so the per subpixel coordinates match the
// compositor apply pass bit for bit

// bits 0-7: scale factor, bit 9: the screen is drawn rotated by 180
// degrees (the rest of the block is FusedOutputFS's)
layout(push_constant) uniform PC
{
    int uConfig;
};

layout(location = 0) in vec2 vPosition;

layout(location = 0) smooth out vec4 fTexcoord;
// the position in the screen, 0..1 (FusedOutputFS cMode 2)
layout(location = 1) smooth out vec2 fUV;

void main()
{
    gl_Position = vec4((vPosition * 2) - 1, 0.5, 1);
    // a rotated screen shows the mirrored position: the vertex values are
    // exact (0 or 1) and every subpixel lands where the other orientation
    // puts the opposite one
    vec2 p = ((uConfig & 0x200) != 0) ? (1.0 - vPosition) : vPosition;
    fTexcoord.xy = p * vec2(256, 192);
    fTexcoord.zw = fTexcoord.xy * (uConfig & 0xFF);
    fUV = p;
}
