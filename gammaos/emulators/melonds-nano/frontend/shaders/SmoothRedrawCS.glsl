#version 450
// Motion smoothing, exact mode: a screen's 3D scene drawn again at the in-between picture's moment
// (VKRenderer::SmoothDrawBetween(), its polygons put between their places in the two frames) takes
// the picture's pixels where the screen shows the 3D layer: where the real frame's pixel is the 3D
// colour buffer's own (2D drawn over it, a letterbox bar, a status line, keep the warp's picture).
// A scene is used only for the moment it was drawn for (its quarter of the way, uRedrawTags.x),
// whatever the plan of the frame chose. The DS pixels it took are stamped with the frame
// (uRedrawMask, layer 2 * screen + picture): the last look at the picture (SmoothSafeCS) leaves them
// alone. One pixel of the out image each. (MotionSmooth::Record, after the warp and the painter)
#include "SmoothCommon.glsl"
layout(local_size_x = 16, local_size_y = 16) in;

// (the sum of the three channels' differences: a 3D pixel through the capture is 5 bits a channel)
const float kSame3D = 24.0 / 255.0;

void main()
{
    const int k = int(gl_GlobalInvocationID.z);
    const ivec4 o = uOut[k];
    const ivec2 q = ivec2(gl_GlobalInvocationID.xy);
    if (q.x >= kNatW * o.w || q.y >= kNatH * o.w || ((uRedrawTags.x >> (12 + k)) & 1) == 0 || PaintedScreen(k))
        return;
    const vec2 uv = (vec2(q) + 0.5) / vec2(256 * o.w, 192 * o.w);
    // (tests, MELONDS_NANO_SMOOTH_REDRAW_SHOWB=1, uRedrawTags.z: the first picture shows the real frame's
    // 3D colour buffer as copied, its see-through pixels over black)
    if (uRedrawTags.z == 1)
    {
        const vec4 rb = textureLod(uRedraw, vec3(uv, float(RedrawFrameLayer(k))), 0.0);
        imageStore(uMid1, ivec3(o.xy + q, o.z), vec4(rb.rgb * rb.a, 1.0));
        return;
    }
    bool shown = false, looked = false;
    for (int which = 1; which <= 2; which++)
    {
        if (which == 2 && (uFlags & 4) == 0)
            break;
        const int phase = which == 1 ? St.Phase1[k] : St.Phase2[k];
        if (phase <= 0 || phase >= 1024)
            continue;
        int layer = -1;
        for (int i = 0; i < 3; i++)
        {
            const int tag = (uRedrawTags.x >> (i * 4)) & 15;
            if ((tag & 1) != 0 && ((tag >> 1) & 1) == k && ((tag >> 2) & 3) * 256 == phase)
                layer = i;
        }
        if (layer < 0)
            continue;
        if (!looked)
        {
            looked = true;
            const vec4 rb = textureLod(uRedraw, vec3(uv, float(RedrawFrameLayer(k))), 0.0);
            const vec3 d = abs(SrcAtOut(vec2(q), k).rgb - rb.rgb);
            // (an opaque 3D pixel: where the scene is see-through, a 3D model over 2D layers, what is
            // behind it is not in the scene drawn between)
            shown = d.r + d.g + d.b <= kSame3D && rb.a > 0.99;
        }
        if (!shown)
            break;
        const vec4 mid = textureLod(uRedraw, vec3(uv, float(layer)), 0.0);
        if (mid.a <= 0.99)
            continue;
        // (uRedrawTags.x bits 20 and 21: the screen shows its scene through the display capture, 5 bits a channel
        // and no more. The scene drawn between at all 8 had smooth shades where the frames have bands: every
        // other picture a shaded backdrop's bands came and went)
        const bool captured = ((uRedrawTags.x >> (20 + k)) & 1) != 0;
        const vec4 m = vec4(captured ? vec3((ivec3(mid.rgb * 255.0) >> 3) * 8) / 255.0 : mid.rgb, 1.0);
        if (which == 1)
            imageStore(uMid1, ivec3(o.xy + q, o.z), m);
        else
            imageStore(uMid2, ivec3(o.xy + q, o.z), m);
        imageStore(uRedrawMask, ivec3(q / o.w, k * 2 + which - 1), uvec4(uint(uRedrawTags.y)));
    }
}
