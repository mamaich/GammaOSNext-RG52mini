#version 450

// The performance overlay box: one triangle covering the viewport, which
// the renderer places over the box (see VKRenderer::OverlayDraw).

// The first word of every box's push block is its flags (bit 0, the panel
// mounted upside down, is the fragment shader's); bits 1 and 2 put the box on a
// panel turned a quarter (VKRenderer::PanelOverlays(): the viewport is then the
// box as the panel scans it), so fBox stays the upright box's coordinate.
layout(push_constant) uniform BoxFlags
{
    uint uFlags;
};

layout(location = 0) out vec2 fBox;

void main()
{
    vec2 pos = vec2(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2));
    gl_Position = vec4(pos * 2.0 - 1.0, 0.0, 1.0);
    if ((uFlags & 2u) != 0u)
        fBox = vec2(1.0 - pos.y, pos.x);
    else if ((uFlags & 4u) != 0u)
        fBox = vec2(pos.y, 1.0 - pos.x);
    else
        fBox = pos;
}
