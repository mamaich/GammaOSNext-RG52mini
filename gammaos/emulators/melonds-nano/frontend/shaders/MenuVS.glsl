#version 450

// The in-game menu's shapes, text and pictures (MenuGfx.cpp): quads laid out
// in pixels of the upright panel. A panel mounted upside down gets the whole
// picture turned here, so everything else works upright; so does a portrait
// panel mounted landscape (a quarter turn: uPanel.xy is then the upright size,
// the viewport the panel's part as it scans, uPanel.yx across and down).

layout(push_constant) uniform MenuParams
{
    vec4 uPanel;        // panel width, height (px, upright), 1: turned by 180 degrees (2, 3: a quarter turn, as ScreenVS), 1: the glass grid holds a picture
    vec4 uGlass;
    vec4 uGrid;
    vec4 uStop0;
    vec4 uStop1;
    vec4 uStop2;
    vec4 uMist;
    vec4 uAccent;
};

layout(location = 0) in vec2 iPos;
layout(location = 1) in vec2 iUv;
layout(location = 2) in vec4 iColor;
layout(location = 3) in vec4 iParam;
layout(location = 4) in uint iKind;

layout(location = 0) out vec2 fUv;
layout(location = 1) out vec4 fColor;
layout(location = 2) flat out vec4 fParam;
layout(location = 3) flat out uint fKind;

void main()
{
    vec2 p = iPos;
    if (uPanel.z == 2.0)
        gl_Position = vec4(vec2(p.y, uPanel.x - p.x) / uPanel.yx * 2.0 - 1.0, 0.0, 1.0);
    else if (uPanel.z == 3.0)
        gl_Position = vec4(vec2(uPanel.y - p.y, p.x) / uPanel.yx * 2.0 - 1.0, 0.0, 1.0);
    else
    {
        if (uPanel.z != 0.0)
            p = uPanel.xy - p;
        gl_Position = vec4(p / uPanel.xy * 2.0 - 1.0, 0.0, 1.0);
    }
    fUv = iUv;
    fColor = iColor;
    fParam = iParam;
    fKind = iKind;
}
