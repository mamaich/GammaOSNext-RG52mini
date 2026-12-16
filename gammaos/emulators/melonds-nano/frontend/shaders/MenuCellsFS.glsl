#version 450

// The glass, first pass: the frozen game behind the drawer averaged into
// cells, one texel per cell. Nine points per cell (at a sixth, a half and five
// sixths of it across and down), read from the DS screen where it shows on
// the panel; points outside the screen count as black.

layout(push_constant) uniform CellParams
{
    ivec4 uGame;        // the DS screen on the panel: x, y, width, height (px)
    ivec4 uCell;        // cell size (px), layer of the frozen picture, its width and height
};

layout(set = 0, binding = 0) uniform sampler2DArray uFrozen;

layout(location = 0) out vec4 oColor;

void main()
{
    ivec2 cell = ivec2(gl_FragCoord.xy);
    vec3 sum = vec3(0.0);
    for (int dy = 0; dy < 3; dy++)
        for (int dx = 0; dx < 3; dx++)
        {
            ivec2 p = cell * uCell.x + (ivec2(2 * dx + 1, 2 * dy + 1) * uCell.x) / 6;
            ivec2 q = p - uGame.xy;
            if (q.x >= 0 && q.y >= 0 && q.x < uGame.z && q.y < uGame.w)
            {
                ivec2 t = (q * uCell.zw) / uGame.zw;
                sum += texelFetch(uFrozen, ivec3(t, uCell.y), 0).rgb;
            }
        }
    oColor = vec4(sum / 9.0, 1.0);
}
