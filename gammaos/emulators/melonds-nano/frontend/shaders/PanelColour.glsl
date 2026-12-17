// The panel's colour matrix (PanelColour.h): GammaOS's display colour correction for the
// panel a fragment lands on (LiveDisplay, Night Light and reading mode for every screen,
// Screen Calibration for each panel on its own), which programs that scan out without
// SurfaceFlinger apply themselves.
//
// Included by every fragment shader whose result goes to a scanout image. Each of them is
// compiled twice (frontend/CMakeLists.txt): as it always was, where the two functions below
// are nothing at all, and with PANEL_COLOUR_SET naming the descriptor set of the matrix, for
// the pipelines used only while a matrix is not the identity. So with no correction set the
// shaders and their cost are exactly the ones without this file.

#ifdef PANEL_COLOUR_SET

// the rows of the matrix: the factors of red, green and blue, and the offset in w
layout(set = PANEL_COLOUR_SET, binding = 0) uniform PanelColourBlock
{
    vec4 uPanelRed;
    vec4 uPanelGreen;
    vec4 uPanelBlue;
};

// a colour with its own alpha (opaque, or blended by source alpha: the blend of two
// corrected colours is the corrected blend)
vec4 PanelOut(vec4 c)
{
    vec4 v = vec4(c.rgb, 1.0);
    return vec4(clamp(vec3(dot(uPanelRed, v), dot(uPanelGreen, v), dot(uPanelBlue, v)), 0.0, 1.0), c.a);
}

// a colour already multiplied by its alpha: the offset takes the alpha too
vec4 PanelOutPremultiplied(vec4 c)
{
    return vec4(clamp(vec3(dot(uPanelRed, c), dot(uPanelGreen, c), dot(uPanelBlue, c)), 0.0, 1.0), c.a);
}

#else

#define PanelOut(c) (c)
#define PanelOutPremultiplied(c) (c)

#endif
