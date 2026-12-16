#version 450

// The glass, second pass: the cells smoothed by 1 2 1 across, then down, and
// that twice (the two across and the two down passes commute, so each is done
// as two clamped 1 2 1 steps here), the edge cells repeating outwards.

layout(push_constant) uniform SmoothParams
{
    ivec4 uCount;       // cells across and down
};

layout(set = 0, binding = 1) uniform sampler2D uCells;

layout(location = 0) out vec4 oColor;

int Cl(int v, int n) { return clamp(v, 0, n - 1); }

void main()
{
    ivec2 c = ivec2(gl_FragCoord.xy);
    // the weights of one clamped 1 2 1 step twice, as index lists: the outer
    // step's three taps, each the inner step's three
    const float w[3] = float[3](1.0, 2.0, 1.0);
    vec3 sum = vec3(0.0);
    for (int oy = 0; oy < 3; oy++)
    {
        int ty = Cl(c.y + oy - 1, uCount.y);
        for (int iy = 0; iy < 3; iy++)
        {
            int y = Cl(ty + iy - 1, uCount.y);
            float wy = w[oy] * w[iy];
            for (int ox = 0; ox < 3; ox++)
            {
                int tx = Cl(c.x + ox - 1, uCount.x);
                for (int ix = 0; ix < 3; ix++)
                {
                    int x = Cl(tx + ix - 1, uCount.x);
                    sum += texelFetch(uCells, ivec2(x, y), 0).rgb * (wy * w[ox] * w[ix]);
                }
            }
        }
    }
    oColor = vec4(sum / 256.0, 1.0);
}
