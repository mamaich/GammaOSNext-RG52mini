// GammaOS LCD screen effects: what each one makes of a pixel of the DS screen,
// for the in-game menu's frozen game (MenuFS). The game's own passes take the
// same factors from tiles worked out on the CPU (ScreenFxTile.cpp, the same
// expressions): this is that maths for the one picture the menu draws.
//
// The effects are the GammaOS one pass LCD set drastic-nano ships (the
// 2xPrescale and 4xLCD families, same names, same numbers; ScreenFx.h) and
// azahar-nano's LCD set (LCD1x, LCD3x, Retro).
//
//   fx     the effect, 1..17 (0 is no effect and never gets here)
//   c      the DS screen's colour at this panel pixel, 0..1
//   panel  the panel pixel, counted from the top left of the panel's part of
//          the scanout image: the order the panel scans its pixels in,
//          whichever way it is mounted. The RGB stripes and the dark rows
//          follow the panel's own pixels (drastic-nano draws them into the
//          scanout image the same way: measured on both panel sizes)
//   ds     the pixel's centre on the upright DS screen in DS pixels
//          (0..256 across, 0..192 down): the grids, the scanlines and the
//          dots follow the DS pixels at every scale
//   cell   panel pixels per DS pixel the way the 4xLCD family counts them
//          (ScreenFx::Cell(): 1 on a 640x480 panel, 2 on a 1024x768 one)
//   perDs  panel pixels per DS pixel, the smaller of the two axes' (azahar-nano's
//          set fades in with it)
// The result is not clamped where an 8 bit target clamps it as it is
// written; the 4xLCD family clamps as its shaders do.

const int kFxPrescaleLcd = 1;
const int kFxLcdLight = 2;
const int kFxLcdStrong = 3;
const int kFxGridSoft = 4;
const int kFxGridStrong = 5;
const int kFxHybrid = 6;
const int kFxScanline = 7;
const int kFxPrescale2 = 8;
const int kFxPrescale3 = 9;
const int kFxDot = 10;
const int kFxGridLight = 11;
const int kFxGridMedium = 12;
const int kFxGridHeavy = 13;
const int kFxSubpixel = 14;
const int kFxLcd1x = 15;
const int kFxLcd3x = 16;
const int kFxRetro = 17;

const float kFxPi = 3.141592654;

// RGB stripes one panel pixel wide (the other two channels at `off`), every
// other panel row darkened by `dark`, all of it lifted by `gain`
vec3 FxStripes(ivec2 panel, float off, float dark, float gain)
{
    // (the remainder in floats: an integer one has no instruction of its own on the
    // Adreno 610; exact, the pixel counts are far below 2^22)
    int stripe = panel.x - 3 * int(floor((float(panel.x) + 0.5) / 3.0));
    vec3 m = vec3(off);
    if (stripe == 0)
        m.r = 1.0;
    else if (stripe == 1)
        m.g = 1.0;
    else
        m.b = 1.0;
    float rowLevel = 1.0 - dark * float(panel.y & 1);
    return m * rowLevel * gain;
}

// how far into the soft line on the right and bottom edge of its DS pixel the
// pixel lies (0 inside, 1 on the edge); the line is `width` DS pixels wide
float FxEdgeLine(vec2 ds, float width)
{
    vec2 f = fract(ds);
    return max(smoothstep(1.0 - width, 1.0, f.x), smoothstep(1.0 - width, 1.0, f.y));
}

// azahar-nano's LCD set (ScreenFxTile.cpp AzaharLcd(), the same maths; lcd1x
// and lcd3x by Gigaherz, lcd1x tweaked by jdgleaver, retro-v2 by Hyllian):
// the factor at a pixel whose centre is f of the way through its DS pixel
vec3 FxAzaharLcd(int fx, vec2 f, float perDs)
{
    float k = clamp((perDs - 1.5) / 1.5, 0.0, 1.0);
    if (fx == kFxLcd1x)
    {
        float down = (16.0 + sin(2.0 * kFxPi * (f.y - 0.25))) / 17.0;
        float across = (4.0 + sin(2.0 * kFxPi * (f.x - 0.25))) / 5.0;
        return vec3(mix(1.0, down * across, k));
    }
    if (fx == kFxLcd3x)
    {
        // one sine across per channel, a third of a DS pixel apart
        float down = (16.0 + sin(2.0 * kFxPi * f.y)) / 17.0;
        vec3 shift = kFxPi * vec3(0.5, 0.5 - 2.0 / 3.0, 0.5 - 4.0 / 3.0);
        return mix(vec3(1.0), down * (4.0 + sin(2.0 * kFxPi * f.x + shift)) / 5.0, k);
    }
    // Retro: the gap in the last 0.16 of the DS pixel, antialiased over one
    // panel pixel, worked out on light (the colour squared)
    float px = 1.0 / perDs;
    vec2 g = clamp(clamp(f + 0.5 * px, 0.0, 1.0) - 0.84, 0.0, px) / px;
    float light = mix(mix(1.0, 1.04 + f.x * f.y, k), 0.36, max(g.x, g.y) * k);
    return vec3(sqrt(light));
}

vec3 ScreenFxApply(int fx, vec3 c, ivec2 panel, vec2 ds, int cell, float perDs)
{
    if (fx >= kFxLcd1x)
        return c * FxAzaharLcd(fx, fract(ds), perDs);
    if (fx <= kFxScanline)
    {
        vec3 k;
        if (fx == kFxPrescaleLcd)
            k = FxStripes(panel, 0.70, 0.2, 1.03);
        else if (fx == kFxLcdLight)
            k = FxStripes(panel, 0.84, 0.10, 1.02);
        else if (fx == kFxLcdStrong)
            k = FxStripes(panel, 0.58, 0.30, 1.08);
        else if (fx == kFxGridSoft)
            k = vec3(mix(1.04, 0.70, FxEdgeLine(ds, 0.28)));
        else if (fx == kFxGridStrong)
            k = vec3(mix(1.08, 0.45, FxEdgeLine(ds, 0.32)));
        else if (fx == kFxHybrid)
            k = FxStripes(panel, 0.86, 0.0, 1.0) * mix(1.06, 0.62, FxEdgeLine(ds, 0.28));
        else
            k = vec3(mix(1.05, 0.60, smoothstep(1.0 - 0.35, 1.0, fract(ds.y))));
        return c * k;
    }
    if (fx < kFxDot)
        return c;

    // the 4xLCD family: where in its DS pixel the panel pixel lies, in cells
    float n = float(cell);
    vec2 q = floor(fract(ds) * n);
    bool edge = n > 1.0 && (q.x >= n - 1.0 || q.y >= n - 1.0);
    if (fx == kFxDot)
    {
        // a rounded dot: brightest in the middle, a gap all round
        vec2 centre = vec2((n - 1.0) * 0.5 - 0.5);
        float d = length(q - centre) / max(n * 0.5, 1.0);
        float k = edge ? 0.50 : (1.12 - 0.22 * d);
        return min(c * k, vec3(1.0));
    }
    if (fx == kFxGridLight)
        return c * (edge ? 0.78 : 1.0);
    if (fx == kFxGridMedium)
        return min(c * (edge ? 0.58 : 1.06), vec3(1.0));
    if (fx == kFxGridHeavy)
    {
        // a soft bevel falling off towards the bottom right of the dot
        float body = 1.10 - 0.08 * ((q.x + q.y) / max(n - 2.0, 1.0));
        return min(c * (edge ? 0.40 : body), vec3(1.0));
    }
    // kFxSubpixel: from four cells across an RGB triple and a gap per DS pixel,
    // a plain grid below that
    vec3 m;
    if (n >= 4.0)
    {
        if (q.x < 1.0)
            m = vec3(1.00, 0.72, 0.72);
        else if (q.x < 2.0)
            m = vec3(0.72, 1.00, 0.72);
        else if (q.x < 3.0)
            m = vec3(0.72, 0.72, 1.00);
        else
            m = vec3(0.45);
        if (q.y >= n - 1.0)
            m *= 0.55;
    }
    else
        m = edge ? vec3(0.75) : vec3(1.0);
    return min(c * m * 1.08, vec3(1.0));
}
