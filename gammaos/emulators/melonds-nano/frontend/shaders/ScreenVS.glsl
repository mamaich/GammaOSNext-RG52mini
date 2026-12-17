#version 450

// One full viewport triangle per DS screen. The panel mount turn is applied to
// the texture coordinates, so the screen shader sees the DS screen upright
// whatever the panel's mounting. uRotate180: 1 the panel is mounted upside
// down; 2 and 3 a quarter turn (a portrait panel mounted landscape, the
// viewport then the screen's rectangle on the panel as it scans): 2 when the
// picture's top runs along the panel's first column (its left edge along the
// last row), 3 the other way round.

layout(push_constant) uniform ScreenParams
{
    vec2 uSrcSize;      // renderer output size of one screen, in pixels
    vec2 uDstSize;      // size of the viewport on the panel, in pixels
    int uLayer;         // 0: DS top screen, 1: DS bottom screen
    int uRotate180;
    int uFrame;         // frame counter, for animated shaders
    int uNudge;         // 1: the coordinate a 128th of a texel right and down, so nearest
                        // sampling gives a pixel centre on a texel's edge the texel right of
                        // it or below (VkPresent::NoneNearest); 0 for screen shaders
};

layout(location = 0) out vec2 fTexcoord;

void main()
{
    vec2 pos = vec2(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2));
    gl_Position = vec4(pos * 2.0 - 1.0, 0.0, 1.0);
    if (uRotate180 == 2)
        fTexcoord = vec2(1.0 - pos.y, pos.x);
    else if (uRotate180 == 3)
        fTexcoord = vec2(pos.y, 1.0 - pos.x);
    else
        fTexcoord = (uRotate180 != 0) ? vec2(1.0) - pos : pos;
    if (uNudge != 0)
        fTexcoord += vec2(1.0 / 128.0) / uSrcSize;
}
