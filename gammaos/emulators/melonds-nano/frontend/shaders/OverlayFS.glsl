#version 450
#extension GL_GOOGLE_include_directive : require

// The performance overlay: lines of text from the push constants in a 5x7
// pixel font on a dimmed box. One font pixel is uScale output pixels; the
// box is uCols x uRows cells of 6x9 font pixels plus a 2 pixel border.

layout(push_constant) uniform OverlayParams
{
    uint uFlags;        // bit 0: the screen is written rotated by 180 degrees (set by the renderer)
    uint uCols;
    uint uRows;
    uint uTints;        // the text colour of each row, 4 bits per row: 0 white, 1 cyan, 2 green, 3 red, 4 amber
    uint uText[28];     // uCols x uRows characters, 4 per word, lowest byte first
};

layout(location = 0) in vec2 fBox;
layout(location = 0) out vec4 oColor;

#include "PanelColour.glsl"

// characters 32..95, rows 0..5 in .x (5 bits each, row 0 lowest, bit 4 = left), row 6 in .y
const uvec2 kGlyphs[64] = uvec2[64](
    uvec2(0x00000000u, 0x00u),
    uvec2(0x00000000u, 0x00u),
    uvec2(0x00000000u, 0x00u),
    uvec2(0x00000000u, 0x00u),
    uvec2(0x00000000u, 0x00u),
    uvec2(0x26820b38u, 0x03u),
    uvec2(0x00000000u, 0x00u),
    uvec2(0x00000000u, 0x00u),
    uvec2(0x00000000u, 0x00u),
    uvec2(0x00000000u, 0x00u),
    uvec2(0x00000000u, 0x00u),
    uvec2(0x00000000u, 0x00u),
    uvec2(0x00000000u, 0x00u),
    uvec2(0x000f8000u, 0x00u),
    uvec2(0x18000000u, 0x0cu),
    uvec2(0x20820821u, 0x10u),
    uvec2(0x239ace2eu, 0x0eu),
    uvec2(0x08421184u, 0x0eu),
    uvec2(0x1041062eu, 0x1fu),
    uvec2(0x2211105fu, 0x0eu),
    uvec2(0x05f928c2u, 0x02u),
    uvec2(0x2210fa1fu, 0x0eu),
    uvec2(0x231f4106u, 0x0eu),
    uvec2(0x1082083fu, 0x08u),
    uvec2(0x2317462eu, 0x0eu),
    uvec2(0x0417c62eu, 0x0cu),
    uvec2(0x18c03180u, 0x00u),
    uvec2(0x00000000u, 0x00u),
    uvec2(0x00000000u, 0x00u),
    uvec2(0x00000000u, 0x00u),
    uvec2(0x10411110u, 0x10u),
    uvec2(0x00000000u, 0x00u),
    uvec2(0x00000000u, 0x00u),
    uvec2(0x231fc62eu, 0x11u),
    uvec2(0x231f463eu, 0x1eu),
    uvec2(0x2308422eu, 0x0eu),
    uvec2(0x2318c63eu, 0x1eu),
    uvec2(0x210f421fu, 0x1fu),
    uvec2(0x210f421fu, 0x10u),
    uvec2(0x231bc22eu, 0x0fu),
    uvec2(0x231fc631u, 0x11u),
    uvec2(0x0842108eu, 0x0eu),
    uvec2(0x24210847u, 0x0cu),
    uvec2(0x254c5251u, 0x11u),
    uvec2(0x21084210u, 0x1fu),
    uvec2(0x231ad771u, 0x11u),
    uvec2(0x233ae631u, 0x11u),
    uvec2(0x2318c62eu, 0x0eu),
    uvec2(0x210f463eu, 0x10u),
    uvec2(0x2558c62eu, 0x0du),
    uvec2(0x254f463eu, 0x11u),
    uvec2(0x0217420fu, 0x1eu),
    uvec2(0x0842109fu, 0x04u),
    uvec2(0x2318c631u, 0x0eu),
    uvec2(0x1518c631u, 0x04u),
    uvec2(0x2b5ac631u, 0x0au),
    uvec2(0x22a22a31u, 0x11u),
    uvec2(0x08422a31u, 0x04u),
    uvec2(0x2082083fu, 0x1fu),
    uvec2(0x00000000u, 0x00u),
    uvec2(0x00000000u, 0x00u),
    uvec2(0x00000000u, 0x00u),
    uvec2(0x00000000u, 0x00u),
    uvec2(0x00000000u, 0x00u));

void main()
{
    vec2 size = vec2(float(uCols * 6u + 3u), float(uRows * 9u + 3u));
    vec2 p = fBox * size;
    if ((uFlags & 1u) != 0u)
        p = size - p;
    ivec2 q = ivec2(floor(p)) - ivec2(2);
    oColor = PanelOut(vec4(0.0, 0.0, 0.0, 0.6));
    if (q.x < 0 || q.y < 0)
        return;
    uint col = uint(q.x) / 6u, row = uint(q.y) / 9u;
    uint gx = uint(q.x) % 6u, gy = uint(q.y) % 9u;
    if (col >= uCols || row >= uRows || gx >= 5u || gy >= 7u)
        return;
    uint idx = row * uCols + col;
    uint ch = (uText[idx >> 2] >> ((idx & 3u) * 8u)) & 0xFFu;
    if (ch < 32u || ch > 95u)
        return;
    uvec2 g = kGlyphs[ch - 32u];
    uint bits = gy < 6u ? (g.x >> (gy * 5u)) & 0x1Fu : g.y;
    if (((bits >> (4u - gx)) & 1u) != 0u)
    {
        uint tint = (uTints >> (row * 4u)) & 0xFu;
        vec3 c = vec3(1.0);
        if (tint == 1u) c = vec3(0.3, 0.8, 1.0);
        else if (tint == 2u) c = vec3(0.2, 1.0, 0.4);
        else if (tint == 3u) c = vec3(1.0, 0.35, 0.3);
        else if (tint == 4u) c = vec3(1.0, 0.7, 0.1);
        oColor = PanelOut(vec4(c, 1.0));
    }
}
