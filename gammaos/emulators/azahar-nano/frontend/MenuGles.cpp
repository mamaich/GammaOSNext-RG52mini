// How the menu frame is made with GLES2 (see MenuGfx.h for the interface).
//
// The frozen game: when the menu opens, each panel's last game frame (a
// buffer of the game's own queue, as the DRM presenter scanned it out) is
// imported as an EGL image and drawn once into a picture of the panel's
// window size, in the window's own orientation. The menu frames copy it texel
// for pixel, so a frozen game costs one copy, not a filter per frame.
//
// The glass: from the frozen top panel picture, two small passes make the
// pico menu's blur grid (one texel per cell of 18 units, 16 px at 640 lines:
// nine points averaged per cell, then 1 2 1 smoothing twice across and down),
// the same passes melonds-nano makes. The drawer's fragment shader samples
// that grid bilinearly at each pixel and lays the tint, the mist, the lit edge
// and the shadow over it.
//
// The panels: every list command becomes quads laid out in pixels of the
// upright panel, rounded the way the pico menu rounds them (melonds-nano's
// MenuGfx.cpp Build(), command for command), drawn in batches by program,
// texture and clip. The vertex shader turns the upright picture into the
// window's buffer (a portrait buffer of a landscape panel, a panel mounted
// upside down), so everything else works upright.

#define LOG_TAG "azahar-nano"

#include "MenuGfx.h"
#include "MenuLang.h"
#include "MenuPack.h"

#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <chrono>

#define EGL_EGLEXT_PROTOTYPES
#define GL_GLEXT_PROTOTYPES
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <android/hardware_buffer.h>
#include <log/log.h>

namespace azahar_nano
{

uint32_t MenuStyle::Recolour(uint32_t rgb, int colour)
{
    if (colour <= 0 || colour >= NumColours)
        return rgb;
    const int16_t* m = Colours[colour].M;
    const int c[3] = {(int)(rgb >> 16) & 255, (int)(rgb >> 8) & 255, (int)rgb & 255};
    uint32_t out = 0;
    for (int i = 0; i < 3; i++)
    {
        int v = (m[3 * i] * c[0] + m[3 * i + 1] * c[1] + m[3 * i + 2] * c[2]) >> 10;
        v = v < 0 ? 0 : v > 255 ? 255 : v;
        out = (out << 8) | (uint32_t)v;
    }
    return out;
}

using namespace MenuArt;

namespace
{

// the fragment kinds of the flat program (melonds-nano's MenuFS kinds)
enum VtxKind : int { KSolid = 0, KMask = 1, KShape = 3, KDisc = 4, KRing = 5, KLine = 6 };

struct Vtx
{
    float X, Y, U, V;
    uint8_t C[4];
    float P[4];
    float Kind;
};
static_assert(sizeof(Vtx) == 40, "vertex layout");

constexpr int kMaxImages = 16;
constexpr uint32_t kMaxQuads = 16383;   // per batch (u16 indices)
constexpr float kCellUnits = 18.0f;     // the glass grid's cell (16 px at 640 lines)

// ---- the shaders ----

// every quad: upright panel px -> the window's buffer
const char* const kVs =
    "precision highp float;\n"
    "attribute vec2 aPos;\n"
    "attribute vec2 aUv;\n"
    "attribute vec4 aCol;\n"
    "attribute vec4 aPrm;\n"
    "attribute float aKind;\n"
    "uniform vec2 uLog;\n"
    "uniform mat2 uRot;\n"
    "varying vec2 vUv;\n"
    "varying vec4 vCol;\n"
    "varying vec4 vPrm;\n"
    "varying float vKind;\n"
    "void main() {\n"
    "  vec2 ndc = vec2(aPos.x / uLog.x * 2.0 - 1.0, 1.0 - aPos.y / uLog.y * 2.0);\n"
    "  gl_Position = vec4(uRot * ndc, 0.0, 1.0);\n"
    "  vUv = aUv; vCol = aCol; vPrm = aPrm; vKind = aKind;\n"
    "}\n";

// the shapes and the text: a flat colour, an atlas mask, a stadium or a round
// box, a disc, a ring, a line (coverage from the distance: the pico's radius
// minus distance plus a half, at pixel centres)
const char* const kFlatFs =
    "precision highp float;\n"
    "varying vec2 vUv;\n"
    "varying vec4 vCol;\n"
    "varying vec4 vPrm;\n"
    "varying float vKind;\n"
    "uniform sampler2D uAtlas;\n"
    "void main() {\n"
    "  vec4 c = vCol;\n"
    "  float k = vKind;\n"
    "  if (k > 0.5 && k < 1.5) {\n"
    "    c.a *= texture2D(uAtlas, vUv).r;\n"
    "  } else if (k > 2.5 && k < 3.5) {\n"
    "    if (vPrm.z > 0.0) {\n"
    "      vec2 hs = vPrm.xy * 0.5;\n"
    "      vec2 q = abs(vUv - hs) - (hs - vec2(vPrm.z));\n"
    "      float d = length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - vPrm.z;\n"
    "      c.a *= clamp(0.5 - d, 0.0, 1.0);\n"
    "    } else {\n"
    "      float r = vPrm.y * 0.5;\n"
    "      float cx = clamp(vUv.x, r, vPrm.x - r);\n"
    "      c.a *= clamp(r - length(vec2(vUv.x - cx, vUv.y - r)) + 0.5, 0.0, 1.0);\n"
    "    }\n"
    "  } else if (k > 3.5 && k < 4.5) {\n"
    "    c.a *= clamp(vPrm.x - length(vUv) + 0.5, 0.0, 1.0);\n"
    "  } else if (k > 4.5 && k < 5.5) {\n"
    "    float d = length(vUv);\n"
    "    c.a *= clamp(vPrm.x - d + 0.5, 0.0, 1.0) - clamp(vPrm.x - vPrm.y - d + 0.5, 0.0, 1.0);\n"
    "  } else if (k > 5.5) {\n"
    "    c.a *= clamp(vPrm.x + 0.5 - abs(vUv.y), 0.0, 1.0);\n"
    "  }\n"
    "  gl_FragColor = c;\n"
    "}\n";

// A picture: vUv is the source position in the source's own upright pixels,
// uSrc turns it into the texture's coordinates (the frozen game is stored in
// the window's orientation). vPrm.yz: source pixels per pixel drawn, box
// filtered when shrunk (melonds-nano's Picture()); vPrm.w > 0: its own alpha
const char* const kPicFs =
    "precision highp float;\n"
    "varying vec2 vUv;\n"
    "varying vec4 vCol;\n"
    "varying vec4 vPrm;\n"
    "uniform sampler2D uTex;\n"
    "uniform mat2 uSrcM;\n"
    "uniform vec2 uSrcB;\n"
    "void main() {\n"
    "  vec2 ratio = vPrm.yz;\n"
    "  vec2 n = clamp(ceil(ratio - 0.001), vec2(1.0), vec2(8.0));\n"
    "  vec4 sum = vec4(0.0);\n"
    "  for (int j = 0; j < 8; j++) {\n"
    "    if (float(j) >= n.y) break;\n"
    "    for (int i = 0; i < 8; i++) {\n"
    "      if (float(i) >= n.x) break;\n"
    "      vec2 o = (vec2(float(i), float(j)) + 0.5) / n - 0.5;\n"
    "      sum += texture2D(uTex, uSrcM * (vUv + o * ratio) + uSrcB);\n"
    "    }\n"
    "  }\n"
    "  vec4 p = sum / (n.x * n.y);\n"
    "  gl_FragColor = vec4(p.rgb * vCol.rgb, vCol.a * (vPrm.w > 0.0 ? p.a : 1.0));\n"
    "}\n";

// the frozen game texel for pixel: vUv is the texture coordinate already
const char* const kCopyFs =
    "precision highp float;\n"
    "varying vec2 vUv;\n"
    "varying vec4 vCol;\n"
    "uniform sampler2D uTex;\n"
    "void main() { gl_FragColor = vec4(texture2D(uTex, vUv).rgb * vCol.rgb, 1.0); }\n";

// vUv: the pixel in the drawer (px from its top left). The game behind is
// blurred where the pixel is on the panel (x plus the drawer's edge), so the
// blur stays put while the drawer slides and fills in under its edge; the
// tint, the mist and the lit edge are the drawer's own and slide with it
const char* const kGlassFs =
    "precision highp float;\n"
    "varying vec2 vUv;\n"
    "uniform vec4 uGlass;\n"     // drawer width, shadow width (px), mist radius squared, the grid holds a picture
    "uniform vec4 uGrid;\n"      // the grid's span across and down (px), the panel height, the drawer's left edge (px)
    "uniform vec3 uStop0;\n"
    "uniform vec3 uStop1;\n"
    "uniform vec3 uStop2;\n"
    "uniform vec3 uMist;\n"
    "uniform vec3 uAccent;\n"
    "uniform vec3 uShadow;\n"    // black through the display colour transform
    "uniform sampler2D uGridTex;\n"
    "void main() {\n"
    "  float x = floor(vUv.x), y = floor(vUv.y);\n"
    "  float pw = uGlass.x, sh = uGlass.y;\n"
    "  if (x >= pw) {\n"
    "    float f = 256.0 - floor((x - pw) * 256.0 / sh);\n"
    "    gl_FragColor = vec4(uShadow, floor(90.0 * f * f / 65536.0) / 255.0);\n"
    "    return;\n"
    "  }\n"
    "  vec3 game = uGlass.w != 0.0 ? texture2D(uGridTex, (vec2(x + uGrid.w, y) + 0.5) / uGrid.xy).rgb : vec3(0.0);\n"
    "  float t = (y + 0.5) / uGrid.z;\n"
    "  vec3 tint = t <= 0.45 ? mix(uStop0, uStop1, t / 0.45) : mix(uStop1, uStop2, (t - 0.45) / 0.55);\n"
    "  float d2 = x * x + y * y;\n"
    "  if (d2 < uGlass.z) {\n"
    "    float f = floor((uGlass.z - d2) * 256.0 / uGlass.z);\n"
    "    tint = mix(tint, uMist, floor(f * f * 70.0 / 65536.0) / 256.0);\n"
    "  }\n"
    "  vec3 c = mix(game, tint, 180.0 / 256.0);\n"
    "  if (x >= pw - 1.0) c = mix(c, uAccent, 70.0 / 256.0);\n"
    "  gl_FragColor = vec4(c, 1.0);\n"
    "}\n";

// full screen passes: clip space position, a coordinate
const char* const kFullVs =
    "precision highp float;\n"
    "attribute vec2 aPos;\n"
    "attribute vec2 aUv;\n"
    "varying vec2 vUv;\n"
    "void main() { gl_Position = vec4(aPos, 0.0, 1.0); vUv = aUv; }\n";

// the game's buffer (an external image) copied as it is scanned out
const char* const kExtFs =
    "#extension GL_OES_EGL_image_external : require\n"
    "precision highp float;\n"
    "varying vec2 vUv;\n"
    "uniform samplerExternalOES uTex;\n"
    "void main() { gl_FragColor = vec4(texture2D(uTex, vUv).rgb, 1.0); }\n";

// The glass, first pass: the frozen top panel averaged into cells, one texel
// per cell (row 0 the panel's top). Nine points per cell (at a sixth, a half
// and five sixths of it across and down), each the frozen pixel there
const char* const kCellsFs =
    "precision highp float;\n"
    "uniform sampler2D uTex;\n"
    "uniform mat2 uSrcM;\n"
    "uniform vec2 uSrcB;\n"
    "uniform vec3 uCell;\n"      // cell size (px), the panel's width and height (px)
    "void main() {\n"
    "  vec2 cell = floor(gl_FragCoord.xy);\n"
    "  vec3 sum = vec3(0.0);\n"
    "  for (int dy = 0; dy < 3; dy++)\n"
    "    for (int dx = 0; dx < 3; dx++) {\n"
    "      vec2 p = cell * uCell.x + floor(vec2(float(2 * dx + 1), float(2 * dy + 1)) * uCell.x / 6.0);\n"
    "      if (p.x < uCell.y && p.y < uCell.z)\n"
    "        sum += texture2D(uTex, uSrcM * (p + 0.5) + uSrcB).rgb;\n"
    "    }\n"
    "  gl_FragColor = vec4(sum / 9.0, 1.0);\n"
    "}\n";

// The glass, second pass: the cells smoothed by 1 2 1 across, then down, and
// that twice (each done as two clamped 1 2 1 steps), the edge cells repeating
const char* const kSmoothFs =
    "precision highp float;\n"
    "uniform sampler2D uTex;\n"
    "uniform vec2 uCount;\n"
    "vec3 at(float x, float y) { return texture2D(uTex, (vec2(x, y) + 0.5) / uCount).rgb; }\n"
    "void main() {\n"
    "  vec2 c = floor(gl_FragCoord.xy);\n"
    "  vec3 sum = vec3(0.0);\n"
    "  for (int oy = 0; oy < 3; oy++) {\n"
    "    float ty = clamp(c.y + float(oy) - 1.0, 0.0, uCount.y - 1.0);\n"
    "    float wo = oy == 1 ? 2.0 : 1.0;\n"
    "    for (int iy = 0; iy < 3; iy++) {\n"
    "      float y = clamp(ty + float(iy) - 1.0, 0.0, uCount.y - 1.0);\n"
    "      float wy = wo * (iy == 1 ? 2.0 : 1.0);\n"
    "      for (int ox = 0; ox < 3; ox++) {\n"
    "        float tx = clamp(c.x + float(ox) - 1.0, 0.0, uCount.x - 1.0);\n"
    "        float wx = ox == 1 ? 2.0 : 1.0;\n"
    "        for (int ix = 0; ix < 3; ix++) {\n"
    "          float x = clamp(tx + float(ix) - 1.0, 0.0, uCount.x - 1.0);\n"
    "          sum += at(x, y) * (wy * wx * (ix == 1 ? 2.0 : 1.0));\n"
    "        }\n"
    "      }\n"
    "    }\n"
    "  }\n"
    "  gl_FragColor = vec4(sum / 256.0, 1.0);\n"
    "}\n";

GLuint Compile(GLenum type, const char* src)
{
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok)
    {
        char log[1024] = {};
        glGetShaderInfoLog(s, sizeof(log), nullptr, log);
        ALOGE("menu: shader compile failed: %s", log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

struct Program
{
    GLuint Id = 0;
    bool Failed = false;
    GLint Log = -1, Rot = -1, Tex = -1, SrcM = -1, SrcB = -1;
    GLint Glass = -1, Grid = -1, Stop[3] = {-1, -1, -1}, Mist = -1, Accent = -1, Shadow = -1, Cell = -1, Count = -1;
};

bool Link(Program& p, const char* vs, const char* fs, bool full)
{
    const GLuint v = Compile(GL_VERTEX_SHADER, vs), f = Compile(GL_FRAGMENT_SHADER, fs);
    if (!v || !f)
        return false;
    p.Id = glCreateProgram();
    glAttachShader(p.Id, v);
    glAttachShader(p.Id, f);
    glBindAttribLocation(p.Id, 0, "aPos");
    glBindAttribLocation(p.Id, 1, "aUv");
    if (!full)
    {
        glBindAttribLocation(p.Id, 2, "aCol");
        glBindAttribLocation(p.Id, 3, "aPrm");
        glBindAttribLocation(p.Id, 4, "aKind");
    }
    glLinkProgram(p.Id);
    glDeleteShader(v);
    glDeleteShader(f);
    GLint ok = 0;
    glGetProgramiv(p.Id, GL_LINK_STATUS, &ok);
    if (!ok)
    {
        char log[1024] = {};
        glGetProgramInfoLog(p.Id, sizeof(log), nullptr, log);
        ALOGE("menu: program link failed: %s", log);
        glDeleteProgram(p.Id);
        p.Id = 0;
        return false;
    }
    p.Log = glGetUniformLocation(p.Id, "uLog");
    p.Rot = glGetUniformLocation(p.Id, "uRot");
    p.Tex = glGetUniformLocation(p.Id, "uTex");
    if (p.Tex < 0)
        p.Tex = glGetUniformLocation(p.Id, "uAtlas");
    if (p.Tex < 0)
        p.Tex = glGetUniformLocation(p.Id, "uGridTex");
    p.SrcM = glGetUniformLocation(p.Id, "uSrcM");
    p.SrcB = glGetUniformLocation(p.Id, "uSrcB");
    p.Glass = glGetUniformLocation(p.Id, "uGlass");
    p.Grid = glGetUniformLocation(p.Id, "uGrid");
    p.Stop[0] = glGetUniformLocation(p.Id, "uStop0");
    p.Stop[1] = glGetUniformLocation(p.Id, "uStop1");
    p.Stop[2] = glGetUniformLocation(p.Id, "uStop2");
    p.Mist = glGetUniformLocation(p.Id, "uMist");
    p.Accent = glGetUniformLocation(p.Id, "uAccent");
    p.Shadow = glGetUniformLocation(p.Id, "uShadow");
    p.Cell = glGetUniformLocation(p.Id, "uCell");
    p.Count = glGetUniformLocation(p.Id, "uCount");
    return true;
}

void SetRgb(float* out, uint32_t rgb)
{
    out[0] = (float)((rgb >> 16) & 255) / 255.0f;
    out[1] = (float)((rgb >> 8) & 255) / 255.0f;
    out[2] = (float)(rgb & 255) / 255.0f;
}

}

// ---- MenuGles ----

struct MenuGles::Impl
{
    struct Panel
    {
        bool On = false;
        int W = 0, H = 0;               // upright (logical) px
        int BufW = 0, BufH = 0;         // the window's buffers
        int OffX = 0, OffY = 0;         // the window's buffer inside that one (SetTargetOffset)
        float Rot[4] = {1, 0, 0, 1};
        float Boost = 1;
        int PackHeight = 0;
        float PackPpu = 1;
        int PackIdx = -1;
        ListMetrics Met;
        // the frozen game, in the window's orientation and size
        GLuint FrozenTex = 0;
        bool FrozenValid = false;
        // the display colour transform for the menu's own colours
        float Cm[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
        bool CmIdentity = true;
        // upright px -> texture coordinates of the frozen picture: M * p + B
        float SrcM[4] = {0, 0, 0, 0};
        float SrcB[2] = {0, 0};
    } Panels[2];

    std::vector<std::string> Dirs;
    std::vector<std::string> DirOfPack;     // where each pack in Packs was read
    std::vector<Pack> Packs;
    bool Loaded = false, LoadFailed = false;

    bool GlOk = false;
    Program Flat, Pic, Copy, Glass, Ext, Cells, Smooth;
    GLuint Atlas[2] = {0, 0};
    GLuint Vbo = 0, Ibo = 0;
    GLuint Fbo = 0;                         // for the passes into a texture
    // the glass grid
    GLuint CellsTex = 0, GridTex = 0;
    int GridW = 0, GridH = 0, CellPx = 16, GridPw = 0;
    bool GridValid = false;

    struct Picture
    {
        bool Used = false;
        int W = 0, H = 0;
        GLuint Tex = 0;
    };
    Picture Images[kMaxImages];

    enum ProgKind : uint8_t { ProgFlat, ProgPic, ProgCopy, ProgGlass };
    struct Batch
    {
        uint8_t Prog = ProgFlat;
        int Tex = -1;               // -1 none, 0..1 atlas, 2 the frozen game, 3+ a picture
        bool Linear = false;        // the atlas sampled bilinear (a scaled icon)
        int Clip[4] = {0, 0, 0, 0}; // upright px: x, y, w, h
        uint32_t First = 0, Quads = 0;
    };
    std::vector<Vtx> Verts;
    std::vector<Batch> Batches;
    // the glass of the list being drawn (its uniforms)
    struct GlassParams
    {
        float Glass[4] = {0, 0, 0, 0};
        float Grid[4] = {0, 0, 0, 0};
        float Stop[3][3] = {};
        float Mist[3] = {}, Accent[3] = {}, Shadow[3] = {};
    } GlassNow;

    // a program made at its first use (ProgFlat .. ProgSmooth); false when it cannot be
    enum ProgId : uint8_t { PFlat, PPic, PCopy, PGlass, PExt, PCells, PSmooth };
    bool Use(int id);
    bool Find();
    bool LoadPacks();
    bool InitGl();
    void MakeGrid();
    uint32_t Col(const Panel& p, uint32_t rgb, float alpha) const;
    void ColRgb(const Panel& p, uint32_t rgb, float* out) const;
    void Build(int pi, const MenuDrawList& list);
    void DrawBatches(int pi);
    void SrcMapping(Panel& p);
};

MenuGles::MenuGles() : P(new Impl) {}

MenuGles::~MenuGles() = default;

void MenuGles::SetTargetOffset(MenuPanel mp, int offX, int offY)
{
    Impl::Panel& p = P->Panels[(int)mp];
    p.OffX = offX;
    p.OffY = offY;
}

void MenuGles::SetPanel(MenuPanel mp, int logicalW, int logicalH, int bufW, int bufH, const float rot[4])
{
    Impl::Panel& p = P->Panels[(int)mp];
    p.On = logicalW > 0 && logicalH > 0;
    p.W = logicalW;
    p.H = logicalH;
    p.BufW = bufW;
    p.BufH = bufH;
    for (int i = 0; i < 4; i++)
        p.Rot[i] = rot[i];
    // a smaller panel gets the whole layout larger (MenuStyle::TextBoost())
    p.Boost = MenuStyle::TextBoost(logicalW, logicalH);
    MenuUnits& u = Lists[(int)mp].U;
    u.PxW = logicalW;
    u.PxH = logicalH;
    u.Boost = p.Boost;
    u.PxPerUnit = (float)logicalH / MenuStyle::DesignH * p.Boost;
    u.H = (float)logicalH / u.PxPerUnit;
    u.W = (float)logicalW / u.PxPerUnit;
    p.Met.S = u.PxPerUnit;
    P->SrcMapping(p);
}

bool MenuGles::HasPanel(MenuPanel p) const
{
    return P->Panels[(int)p].On;
}

// upright px p -> the frozen picture's texture coordinates: the vertex
// shader's mapping (ndc, then the buffer's turn) of a pixel, as an affine map
void MenuGles::Impl::SrcMapping(Panel& p)
{
    if (p.W <= 0 || p.H <= 0)
        return;
    // ndc = D p + e, D = diag(2 / W, -2 / H), e = (-1, 1); clip = R ndc; tex = clip / 2 + 1 / 2
    const float d0 = 2.0f / (float)p.W, d1 = -2.0f / (float)p.H;
    // (R column-major: R = [r0 r2; r1 r3])
    p.SrcM[0] = 0.5f * p.Rot[0] * d0;
    p.SrcM[1] = 0.5f * p.Rot[1] * d0;
    p.SrcM[2] = 0.5f * p.Rot[2] * d1;
    p.SrcM[3] = 0.5f * p.Rot[3] * d1;
    p.SrcB[0] = 0.5f * (p.Rot[0] * -1.0f + p.Rot[2] * 1.0f) + 0.5f;
    p.SrcB[1] = 0.5f * (p.Rot[1] * -1.0f + p.Rot[3] * 1.0f) + 0.5f;
}

bool MenuGles::Impl::Find()
{
    // every pack in the folders
    std::vector<int> heights;
    for (const std::string& dir : Dirs)
    {
        DIR* d = opendir(dir.c_str());
        if (!d)
            continue;
        while (dirent* e = readdir(d))
        {
            int h = 0;
            char tail[8] {};
            if (sscanf(e->d_name, "ui_%d.pac%1s", &h, tail) == 2 && !strcmp(tail, "k") && h > 0 &&
                std::find(heights.begin(), heights.end(), h) == heights.end())
                heights.push_back(h);
        }
        closedir(d);
    }
    std::sort(heights.begin(), heights.end());
    if (heights.empty())
    {
        ALOGE("menu: no ui_<height>.pack in the art folders");
        return false;
    }
    // each panel: the pack made for its size (its pixels per unit), else the
    // nearest larger (scaled down), else the largest. A pack of h lines was
    // made for a landscape panel of that height, at its boost
    auto ppuOf = [](int h) { return (float)h / MenuStyle::DesignH * MenuStyle::TextBoost(h, h); };
    for (Panel& p : Panels)
    {
        if (!p.On)
            continue;
        const float want = p.Met.S;
        p.PackHeight = heights.back();
        for (int h : heights)
            if (fabsf(ppuOf(h) - want) < 1e-4f) { p.PackHeight = h; break; }
        if (fabsf(ppuOf(p.PackHeight) - want) >= 1e-4f)
            for (int h : heights)
                if (ppuOf(h) >= want) { p.PackHeight = h; break; }
        p.PackPpu = ppuOf(p.PackHeight);
    }
    return true;
}

bool MenuGles::Impl::LoadPacks()
{
    if (Loaded || LoadFailed)
        return Loaded;
    LoadFailed = true;
    const auto t0 = std::chrono::steady_clock::now();
    if (!Find())
        return false;
    for (Panel& p : Panels)
    {
        if (!p.On)
            continue;
        const int pick = p.PackHeight;
        int idx = -1;
        for (size_t i = 0; i < Packs.size(); i++)
            if (Packs[i].Height == pick) idx = (int)i;
        if (idx < 0)
        {
            Pack pk;
            char path[512];
            bool ok = false;
            for (const std::string& dir : Dirs)
            {
                snprintf(path, sizeof(path), "%s/ui_%d.pack", dir.c_str(), pick);
                if (Pack::Exists(path))
                {
                    ok = pk.Load(path);
                    break;
                }
            }
            if (!ok)
                return false;
            // the glyphs the language's words need beyond the pack's own: every
            // folder's (the shared words', then this program's)
            if (MenuLang::Code() != "en")
                for (const std::string& dir : Dirs)
                {
                    snprintf(path, sizeof(path), "%s/lang/ui_%d.%s.pack", dir.c_str(), pick, MenuLang::Code().c_str());
                    if (Pack::Exists(path))
                        pk.AddLanguage(path);
                }
            Packs.push_back(std::move(pk));
            idx = (int)Packs.size() - 1;
        }
        p.PackIdx = idx;
    }
    UpperTurkish = MenuLang::TurkishCaps();
    for (Panel& p : Panels)
    {
        if (!p.On)
            continue;
        p.Met.P = &Packs[p.PackIdx];
        p.Met.K = fabsf(p.Met.S - p.PackPpu) < 1e-4f ? 1.0f : p.Met.S / p.PackPpu;
    }
    Loaded = true;
    LoadFailed = false;
    ALOGI("menu: the art read in %.1f ms (language %s; packs %d / %d lines for panels of %d / %d)",
          std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(),
          MenuLang::Code().c_str(), Panels[0].PackHeight, Panels[1].PackHeight, Panels[0].H, Panels[1].H);
    return true;
}

bool MenuGles::Impl::Use(int id)
{
    static const struct { const char* Vs; const char* Fs; bool Full; } kSrc[7] = {
        {kVs, kFlatFs, false}, {kVs, kPicFs, false}, {kVs, kCopyFs, false}, {kVs, kGlassFs, false},
        {kFullVs, kExtFs, true}, {kFullVs, kCellsFs, true}, {kFullVs, kSmoothFs, true},
    };
    Program* const progs[7] = {&Flat, &Pic, &Copy, &Glass, &Ext, &Cells, &Smooth};
    if (id < 0 || id >= 7)
        return false;
    Program& p = *progs[id];
    if (p.Id)
        return true;
    if (p.Failed)
        return false;
    const auto t0 = std::chrono::steady_clock::now();
    if (!Link(p, kSrc[id].Vs, kSrc[id].Fs, kSrc[id].Full))
    {
        p.Failed = true;
        return false;
    }
    ALOGI("menu: program %d made in %.1f ms", id,
          std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    return true;
}

bool MenuGles::Impl::InitGl()
{
    if (GlOk)
        return true;
    // (the programs are made when first used: a notice screen needs only the flat one, and a
    // compile next to the game's own shader builds is kept as short as it can be)
    if (!Use(PFlat))
        return false;
    GLint maxTex = 2048;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxTex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    for (size_t i = 0; i < Packs.size() && i < 2; i++)
    {
        const Pack& pk = Packs[i];
        if ((GLint)pk.AtlasH > maxTex || (GLint)pk.AtlasW > maxTex)
            ALOGW("menu: the atlas (%ux%u) is larger than the GPU's %d: glyphs beyond it are not drawn", pk.AtlasW, pk.AtlasH, maxTex);
        glGenTextures(1, &Atlas[i]);
        glBindTexture(GL_TEXTURE_2D, Atlas[i]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        const GLint h = std::min((GLint)pk.AtlasH, maxTex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE, (GLsizei)pk.AtlasW, h, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, pk.Atlas.data());
    }
    // the quads' indices: 0 1 2, 2 1 3 per quad
    std::vector<uint16_t> idx((size_t)kMaxQuads * 6);
    for (uint32_t q = 0; q < kMaxQuads; q++)
    {
        const uint16_t b = (uint16_t)(q * 4);
        uint16_t* o = &idx[(size_t)q * 6];
        o[0] = b; o[1] = (uint16_t)(b + 1); o[2] = (uint16_t)(b + 2);
        o[3] = (uint16_t)(b + 2); o[4] = (uint16_t)(b + 1); o[5] = (uint16_t)(b + 3);
    }
    glGenBuffers(1, &Ibo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, Ibo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(idx.size() * sizeof(uint16_t)), idx.data(), GL_STATIC_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glGenBuffers(1, &Vbo);
    glGenFramebuffers(1, &Fbo);
    // the glass grid for the top panel's drawer (the drawer as Units().DrawerW()
    // gives it; the cells stay 1/40 of the height, the pico's blur, whatever the boost)
    const Panel& t = Panels[0];
    const float uw = (float)t.W / t.Met.S;
    GridPw = Rnd(MenuStyle::DrawerW(uw * t.Boost) * t.Met.S);
    CellPx = std::max(4, Rnd(kCellUnits * (float)t.H / MenuStyle::DesignH));
    GridW = std::max(1, (GridPw + CellPx - 1) / CellPx);
    GridH = std::max(1, (t.H + CellPx - 1) / CellPx);
    for (GLuint* tex : {&CellsTex, &GridTex})
    {
        glGenTextures(1, tex);
        glBindTexture(GL_TEXTURE_2D, *tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, tex == &GridTex ? GL_LINEAR : GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, tex == &GridTex ? GL_LINEAR : GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, GridW, GridH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    }
    glBindTexture(GL_TEXTURE_2D, 0);
    GlOk = glGetError() == GL_NO_ERROR;
    ALOGI("menu: GL ready %d (glass grid %dx%d cells of %d px)", GlOk ? 1 : 0, GridW, GridH, CellPx);
    return GlOk;
}

bool MenuGles::Load(const std::vector<std::string>& dirs)
{
    P->Dirs = dirs;
    if (!P->LoadPacks())
        return false;
    if (!P->InitGl())
        return false;
    for (int i = 0; i < 2; i++)
        Lists[i].Metrics = P->Panels[i].On ? &P->Panels[i].Met : nullptr;
    return true;
}

bool MenuGles::CanDraw(MenuPanel mp, MenuFont font, const std::string& utf8) const
{
    const Impl::Panel& p = P->Panels[(int)mp];
    if (!p.Met.P || (int)font >= (int)MenuFont::Count)
        return false;
    const Font& f = p.Met.P->Fonts[(int)font];
    std::string vis;
    const char* s = MenuLang::Visual(utf8.c_str(), vis) ? vis.c_str() : utf8.c_str();
    while (*s)
    {
        const uint32_t c = NextCode(s);
        if (c <= ' ')
            continue;
        const Glyph* g = p.Met.P->Find(f, c);
        if (!g || (g->Code != c))
            return false;
    }
    return true;
}

bool MenuGles::Ready() const
{
    return P->Loaded && P->GlOk;
}

bool MenuGles::Frozen(MenuPanel p) const
{
    return P->Panels[(int)p].FrozenValid;
}

void MenuGles::SetColorMatrix(MenuPanel mp, const float m[12])
{
    Impl::Panel& p = P->Panels[(int)mp];
    static const float kId[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
    p.CmIdentity = true;
    for (int i = 0; i < 12; i++)
    {
        p.Cm[i] = m[i];
        if (fabsf(m[i] - kId[i]) > 1e-6f)
            p.CmIdentity = false;
    }
}

void MenuGles::Impl::ColRgb(const Panel& p, uint32_t rgb, float* out) const
{
    float c[3];
    SetRgb(c, rgb);
    if (p.CmIdentity)
    {
        out[0] = c[0]; out[1] = c[1]; out[2] = c[2];
        return;
    }
    for (int i = 0; i < 3; i++)
        out[i] = std::clamp(p.Cm[i] * c[0] + p.Cm[3 + i] * c[1] + p.Cm[6 + i] * c[2] + p.Cm[9 + i], 0.0f, 1.0f);
}

uint32_t MenuGles::Impl::Col(const Panel& p, uint32_t rgb, float alpha) const
{
    float c[3];
    ColRgb(p, rgb, c);
    const float a = alpha < 0 ? 0 : alpha > 1 ? 1 : alpha;
    return (uint32_t)(c[0] * 255.0f + 0.5f) | ((uint32_t)(c[1] * 255.0f + 0.5f) << 8) |
           ((uint32_t)(c[2] * 255.0f + 0.5f) << 16) | ((uint32_t)(a * 255.0f + 0.5f) << 24);
}

bool MenuGles::Freeze(MenuPanel mp, AHardwareBuffer* game, uint32_t transform)
{
    Impl& I = *P;
    Impl::Panel& p = I.Panels[(int)mp];
    p.FrozenValid = false;
    if (mp == MenuPanel::Top)
        I.GridValid = false;
    if (!p.On || !game || !I.GlOk || !I.Use(Impl::PExt))
        return false;
    const auto t0 = std::chrono::steady_clock::now();
    EGLDisplay dpy = eglGetCurrentDisplay();
    EGLClientBuffer cb = eglGetNativeClientBufferANDROID(game);
    const EGLint attrs[] = {EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE};
    EGLImageKHR img = cb ? eglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID, cb, attrs) : EGL_NO_IMAGE_KHR;
    if (img == EGL_NO_IMAGE_KHR)
    {
        ALOGW("menu: the game's frame of panel %d cannot be read (0x%x): no frozen picture", (int)mp, eglGetError());
        return false;
    }
    GLuint ext = 0;
    glGenTextures(1, &ext);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, ext);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glEGLImageTargetTexture2DOES(GL_TEXTURE_EXTERNAL_OES, (GLeglImageOES)img);
    if (!p.FrozenTex)
    {
        glGenTextures(1, &p.FrozenTex);
        glBindTexture(GL_TEXTURE_2D, p.FrozenTex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, p.BufW, p.BufH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, I.Fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, p.FrozenTex, 0);
    const bool fboOk = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    if (fboOk)
    {
        // the buffer as the panel scans it out (the whole buffer over the whole
        // panel): its first row is the panel's top, the window's last GL row
        glViewport(0, 0, p.BufW, p.BufH);
        glDisable(GL_BLEND);
        glDisable(GL_SCISSOR_TEST);
        glUseProgram(I.Ext.Id);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_EXTERNAL_OES, ext);
        glUniform1i(I.Ext.Tex, 0);
        float quad[16] = {-1, -1, 0, 1, 1, -1, 1, 1, -1, 1, 0, 0, 1, 1, 1, 0};
        // RG52 Mini: a buffer SurfaceFlinger turns onto the panel (transform): each corner
        // takes the buffer point the transform brings there. Flips come first, then the turn
        // by 90 degrees clockwise (NATIVE_WINDOW_TRANSFORM_*), so the way back undoes the
        // turn first.
        if ((transform & 7u) != 0)
        {
            for (int v = 0; v < 4; v++)
            {
                float x = quad[v * 4 + 2], y = quad[v * 4 + 3];
                if (transform & 4u) { const float t = x; x = y; y = 1.0f - t; }
                if (transform & 1u) x = 1.0f - x;
                if (transform & 2u) y = 1.0f - y;
                quad[v * 4 + 2] = x;
                quad[v * 4 + 3] = y;
            }
        }
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glEnableVertexAttribArray(0);
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 16, quad);
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 16, quad + 2);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glDisableVertexAttribArray(0);
        glDisableVertexAttribArray(1);
    }
    // (what the copy holds, for the log: the mean of a few pixels across the middle row)
    unsigned sum[3] = {0, 0, 0};
    if (fboOk) {
        uint8_t px[4 * 8] = {};
        glReadPixels(p.BufW / 16, p.BufH / 2, 8, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
        for (int i = 0; i < 8; i++)
            for (int c = 0; c < 3; c++) sum[c] += px[i * 4 + c];
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    // (the copy is done before the game's buffer may go back to its queue)
    glFinish();
    AHardwareBuffer_Desc desc {};
    AHardwareBuffer_describe(game, &desc);
    ALOGI("menu: panel %d game frame %ux%u format %u usage 0x%llx transform %u, copy sample %u %u %u", (int)mp, desc.width,
          desc.height, desc.format, (unsigned long long)desc.usage, transform, sum[0] / 8, sum[1] / 8, sum[2] / 8);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, 0);
    glDeleteTextures(1, &ext);
    eglDestroyImageKHR(dpy, img);
    p.FrozenValid = fboOk;
    if (mp == MenuPanel::Top && fboOk)
        I.MakeGrid();
    ALOGI("menu: panel %d frozen (%dx%d) in %.1f ms", (int)mp, p.BufW, p.BufH,
          std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    return p.FrozenValid;
}

void MenuGles::Impl::MakeGrid()
{
    const Panel& t = Panels[0];
    if (!t.FrozenValid || !GlOk || !Use(PCells) || !Use(PSmooth))
        return;
    glBindFramebuffer(GL_FRAMEBUFFER, Fbo);
    glViewport(0, 0, GridW, GridH);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    const float quad[16] = {-1, -1, 0, 0, 1, -1, 1, 0, -1, 1, 0, 1, 1, 1, 1, 1};
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 16, quad);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 16, quad + 2);
    // the cells: row 0 is the panel's top
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, CellsTex, 0);
    glUseProgram(Cells.Id);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, t.FrozenTex);
    glUniform1i(Cells.Tex, 0);
    glUniformMatrix2fv(Cells.SrcM, 1, GL_FALSE, t.SrcM);
    glUniform2f(Cells.SrcB, t.SrcB[0], t.SrcB[1]);
    glUniform3f(Cells.Cell, (float)CellPx, (float)t.W, (float)t.H);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    // smoothed
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, GridTex, 0);
    glUseProgram(Smooth.Id);
    glBindTexture(GL_TEXTURE_2D, CellsTex);
    glUniform1i(Smooth.Tex, 0);
    glUniform2f(Smooth.Count, (float)GridW, (float)GridH);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glDisableVertexAttribArray(0);
    glDisableVertexAttribArray(1);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    GridValid = true;
}

void MenuGles::Unfreeze()
{
    for (Impl::Panel& p : P->Panels)
    {
        if (p.FrozenTex)
            glDeleteTextures(1, &p.FrozenTex);
        p.FrozenTex = 0;
        p.FrozenValid = false;
    }
    P->GridValid = false;
}

MenuImage MenuGles::AddImage(const uint8_t* rgba, int w, int h)
{
    if (!rgba || w <= 0 || h <= 0 || w > 1024 || h > 1024 || !P->GlOk)
        return NoImage;
    for (int i = 0; i < kMaxImages; i++)
    {
        Impl::Picture& p = P->Images[i];
        if (p.Used)
            continue;
        glGenTextures(1, &p.Tex);
        glBindTexture(GL_TEXTURE_2D, p.Tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
        glBindTexture(GL_TEXTURE_2D, 0);
        p.Used = true;
        p.W = w;
        p.H = h;
        return i;
    }
    return NoImage;
}

void MenuGles::RemoveImage(MenuImage img)
{
    if (img < 0 || img >= kMaxImages || !P->Images[img].Used)
        return;
    Impl::Picture& p = P->Images[img];
    if (p.Tex)
        glDeleteTextures(1, &p.Tex);
    p = Impl::Picture();
}

bool MenuGles::ReadThumb(int w, std::vector<uint8_t>& rgba, int& h)
{
    Impl& I = *P;
    const Impl::Panel& t = I.Panels[0];
    const Impl::Panel& b = I.Panels[1];
    if (!I.GlOk || !t.FrozenValid || w <= 0 || !I.Use(Impl::PPic))
        return false;
    const int h0 = std::max(1, (int)lroundf((float)w * (float)t.H / (float)t.W));
    const int h1 = b.FrozenValid ? std::max(1, (int)lroundf((float)w * (float)b.H / (float)b.W)) : 0;
    h = h0 + h1;
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glBindFramebuffer(GL_FRAMEBUFFER, I.Fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    bool ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    if (ok)
    {
        glViewport(0, 0, w, h);
        glDisable(GL_BLEND);
        glDisable(GL_SCISSOR_TEST);
        glUseProgram(I.Pic.Id);
        glUniform2f(I.Pic.Log, (float)w, (float)h);
        const float id[4] = {1, 0, 0, 1};
        glUniformMatrix2fv(I.Pic.Rot, 1, GL_FALSE, id);
        glUniform1i(I.Pic.Tex, 0);
        glActiveTexture(GL_TEXTURE0);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        for (int k = 0; k < 2; k++)
        {
            const Impl::Panel& p = k == 0 ? t : b;
            if (!p.FrozenValid)
                continue;
            const float y0 = k == 0 ? 0.0f : (float)h0, y1 = k == 0 ? (float)h0 : (float)h;
            const float rx = (float)p.W / (float)w, ry = (float)p.H / (y1 - y0);
            Vtx v[4] = {};
            const float xs[4] = {0, (float)w, 0, (float)w}, ys[4] = {y0, y0, y1, y1};
            const float us[4] = {0, (float)p.W, 0, (float)p.W}, vs[4] = {0, 0, (float)p.H, (float)p.H};
            for (int i = 0; i < 4; i++)
            {
                v[i].X = xs[i]; v[i].Y = ys[i]; v[i].U = us[i]; v[i].V = vs[i];
                v[i].C[0] = v[i].C[1] = v[i].C[2] = v[i].C[3] = 255;
                v[i].P[0] = 0; v[i].P[1] = rx; v[i].P[2] = ry; v[i].P[3] = 0;
            }
            glBindTexture(GL_TEXTURE_2D, p.FrozenTex);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glUniformMatrix2fv(I.Pic.SrcM, 1, GL_FALSE, p.SrcM);
            glUniform2f(I.Pic.SrcB, p.SrcB[0], p.SrcB[1]);
            for (int a = 0; a < 5; a++)
                glEnableVertexAttribArray(a);
            glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(Vtx), &v[0].X);
            glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(Vtx), &v[0].U);
            glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(Vtx), &v[0].C[0]);
            glVertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, sizeof(Vtx), &v[0].P[0]);
            glVertexAttribPointer(4, 1, GL_FLOAT, GL_FALSE, sizeof(Vtx), &v[0].Kind);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        }
        for (int a = 0; a < 5; a++)
            glDisableVertexAttribArray(a);
        std::vector<uint8_t> up((size_t)w * h * 4);
        glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, up.data());
        // (GL's rows go up: the picture's top is its last)
        rgba.resize(up.size());
        for (int y = 0; y < h; y++)
            memcpy(&rgba[(size_t)y * w * 4], &up[(size_t)(h - 1 - y) * w * 4], (size_t)w * 4);
        ok = glGetError() == GL_NO_ERROR;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteTextures(1, &tex);
    return ok;
}

void MenuGles::ReleaseGl()
{
    Impl& I = *P;
    Unfreeze();
    for (int i = 0; i < kMaxImages; i++)
        RemoveImage(i);
    for (GLuint& t : I.Atlas)
    {
        if (t)
            glDeleteTextures(1, &t);
        t = 0;
    }
    for (GLuint* t : {&I.CellsTex, &I.GridTex})
    {
        if (*t)
            glDeleteTextures(1, t);
        *t = 0;
    }
    if (I.Vbo)
        glDeleteBuffers(1, &I.Vbo);
    if (I.Ibo)
        glDeleteBuffers(1, &I.Ibo);
    if (I.Fbo)
        glDeleteFramebuffers(1, &I.Fbo);
    I.Vbo = I.Ibo = I.Fbo = 0;
    for (Program* p : {&I.Flat, &I.Pic, &I.Copy, &I.Glass, &I.Ext, &I.Cells, &I.Smooth})
    {
        if (p->Id)
            glDeleteProgram(p->Id);
        *p = Program();
    }
    I.GlOk = false;
}

// ---- one panel's list into quads (upright panel px) and batches ----
// (melonds-nano's MenuGfx.cpp Build(), command for command: the same rounding,
// the same pieces, so the two menus put the same pixels in the same places)
void MenuGles::Impl::Build(int pi, const MenuDrawList& list)
{
    const Panel& p = Panels[pi];
    const ListMetrics& m = p.Met;
    const float S = m.S;
    const int pw = p.W, ph = p.H;
    Verts.clear();
    Batches.clear();
    GlassNow = GlassParams();

    int clip[4] = {0, 0, pw, ph};
    int ox = 0;     // Translate(), px
    // ClipFade(): the box's left and right edge (px) and the fade widths (px)
    bool fadeOn = false;
    float fadeX0 = 0, fadeX1 = 0, fadeL = 0, fadeR = 0;
    auto U = [&](float v) { return Rnd(v * S); };
    auto quadsLeft = [&]() { return Verts.size() / 4 < (size_t)kMaxQuads * 4; };
    auto batchFor = [&](uint8_t prog, int tex, bool linear) -> Batch&
    {
        // (a quad without a texture joins any batch of its program; a textured
        // one any whose texture is the same or not set yet)
        Batch* b = Batches.empty() ? nullptr : &Batches.back();
        const bool texOk = b && (tex < 0 || b->Tex < 0 || (b->Tex == tex && b->Linear == linear));
        const bool same = b && b->Prog == prog && texOk && b->Quads < kMaxQuads && !memcmp(b->Clip, clip, sizeof(clip));
        if (same && tex >= 0 && b->Tex < 0)
        {
            b->Tex = tex;
            b->Linear = linear;
        }
        if (!same)
        {
            Batch nb;
            nb.Prog = prog;
            nb.Tex = tex;
            nb.Linear = linear;
            memcpy(nb.Clip, clip, sizeof(clip));
            nb.First = (uint32_t)(Verts.size() / 4);
            Batches.push_back(nb);
            b = &Batches.back();
        }
        return *b;
    };
    auto put4 = [&](Batch& b, const Vtx (&v)[4])
    {
        Verts.insert(Verts.end(), v, v + 4);
        b.Quads++;
    };
    auto mk = [](float x, float y, float u, float v, uint32_t col, const float* prm, int kind)
    {
        Vtx o;
        o.X = x; o.Y = y; o.U = u; o.V = v;
        o.C[0] = (uint8_t)(col & 255); o.C[1] = (uint8_t)((col >> 8) & 255);
        o.C[2] = (uint8_t)((col >> 16) & 255); o.C[3] = (uint8_t)(col >> 24);
        for (int i = 0; i < 4; i++)
            o.P[i] = prm ? prm[i] : 0.0f;
        o.Kind = (float)kind;
        return o;
    };
    // a quad: corners (x0, y0) .. (x1, y1) px, uv corners, per side colours
    auto quad = [&](uint8_t prog, int tex, bool linear, float x0, float y0, float x1, float y1, float u0, float v0, float u1,
                    float v1, uint32_t colL, uint32_t colR, const float* prm, int kind)
    {
        if (!quadsLeft() || x1 <= x0 || y1 <= y0)
            return;
        Batch& b = batchFor(prog, tex, linear);
        auto put = [&](float a0, float a1, float ua, float ub, uint32_t ca, uint32_t cb)
        {
            const Vtx v[4] = {mk(a0, y0, ua, v0, ca, prm, kind), mk(a1, y0, ub, v0, cb, prm, kind),
                              mk(a0, y1, ua, v1, ca, prm, kind), mk(a1, y1, ub, v1, cb, prm, kind)};
            put4(b, v);
        };
        if (!fadeOn)
        {
            put(x0, x1, u0, u1, colL, colR);
            return;
        }
        // under a ClipFade(): the quad in pieces at the ends of the fades, so
        // each piece's colours run straight from end to end, the alpha of
        // every end scaled by the fade at its place
        auto ramp = [&](float x)
        {
            float f = 1.0f;
            if (fadeL > 0)
                f *= std::clamp((x - fadeX0) / fadeL, 0.0f, 1.0f);
            if (fadeR > 0)
                f *= std::clamp((fadeX1 - x) / fadeR, 0.0f, 1.0f);
            return f;
        };
        auto colAt = [&](float x)
        {
            const float t = (x - x0) / (x1 - x0);
            uint32_t out = 0;
            for (int sh = 0; sh < 32; sh += 8)
            {
                const float a = (float)((colL >> sh) & 255), c = (float)((colR >> sh) & 255);
                float v = a + (c - a) * t;
                if (sh == 24)
                    v *= ramp(x);
                out |= (uint32_t)std::clamp((int)(v + 0.5f), 0, 255) << sh;
            }
            return out;
        };
        float cuts[4] = {x0, x1, x1, x1};
        int n = 1;
        for (float c : {fadeX0 + fadeL, fadeX1 - fadeR})
            if (c > cuts[n - 1] && c < x1)
                cuts[n++] = c;
        cuts[n] = x1;
        for (int i = 0; i < n; i++)
        {
            const float a0 = cuts[i], a1 = cuts[i + 1];
            if (a1 <= a0)
                continue;
            const float ua = u0 + (u1 - u0) * (a0 - x0) / (x1 - x0), ub = u0 + (u1 - u0) * (a1 - x0) / (x1 - x0);
            put(a0, a1, ua, ub, colAt(a0), colAt(a1));
        }
    };
    auto rect = [&](int x, int y, int w, int h, uint32_t col)
    {
        quad(ProgFlat, -1, false, (float)x, (float)y, (float)(x + w), (float)(y + h), 0, 0, 0, 0, col, col, nullptr, KSolid);
    };

    // A Dim() before anything else darkens nothing but the frozen game: it
    // goes into the picture's own colour, the same pixels in one pass
    float dimFolded = 0.0f;
    size_t firstCmd = 0;
    if (!list.Cmds.empty() && list.Cmds.front().Kind == CDim && p.FrozenValid)
    {
        dimFolded = (float)(Col(p, 0, list.Cmds.front().Alpha) >> 24) / 255.0f;
        firstCmd = 1;
    }
    const uint32_t shadeByte = (uint32_t)std::clamp((int)((1.0f - dimFolded) * 255.0f + 0.5f), 0, 255);
    const uint32_t frozenCol = 0xFF000000u | shadeByte | (shadeByte << 8) | (shadeByte << 16);
    // The drawer's glass, when the list begins with it, covers the drawer
    // opaquely (only its shadow lets the game through): the frozen game is
    // drawn from the drawer's right edge on, the same pixels with less fill
    float glassRight = 0.0f;
    {
        int tx = 0;
        for (size_t ci = firstCmd; ci < list.Cmds.size(); ci++)
        {
            const MenuDrawList::Cmd& c = list.Cmds[ci];
            if (c.Kind == CTranslate)
            {
                tx = U(c.F[0]);
                continue;
            }
            if (c.Kind == CGlass)
                glassRight = (float)std::max(0, U(c.F[0]) + tx + U(c.F[1]));
            break;
        }
    }
    // the frozen game, texel for pixel (its texture coordinates at the corners
    // of the upright panel: the shader interpolates them to each pixel's centre)
    if (p.FrozenValid)
    {
        const float x0 = std::min(glassRight, (float)pw);
        auto tc = [&](float x, float y, float& s, float& t)
        {
            s = p.SrcM[0] * x + p.SrcM[2] * y + p.SrcB[0];
            t = p.SrcM[1] * x + p.SrcM[3] * y + p.SrcB[1];
        };
        if (x0 < (float)pw)
        {
            Batch& b = batchFor(ProgCopy, 2, false);
            const float xs[4] = {x0, (float)pw, x0, (float)pw}, ys[4] = {0, 0, (float)ph, (float)ph};
            Vtx v[4];
            for (int i = 0; i < 4; i++)
            {
                float s, t;
                tc(xs[i], ys[i], s, t);
                v[i] = mk(xs[i], ys[i], s, t, frozenCol, nullptr, 0);
            }
            put4(b, v);
        }
    }

    const Pack* pk = m.P;
    const float K = m.K;
    const int atlas = p.PackIdx >= 0 && p.PackIdx < 2 ? p.PackIdx : 0;
    for (size_t ci = firstCmd; ci < list.Cmds.size(); ci++)
    {
        const MenuDrawList::Cmd& c = list.Cmds[ci];
        const uint32_t col = Col(p, c.Rgb, c.Alpha);
        switch (c.Kind)
        {
        case CFill:
            if (c.Alpha > 0)
                rect(U(c.F[0]) + ox, U(c.F[1]), U(c.F[2]), U(c.F[3]), col);
            break;
        case CFade:
        {
            const int x = U(c.F[0]) + ox, y = U(c.F[1]), w = U(c.F[2]), h = U(c.F[3]);
            quad(ProgFlat, -1, false, (float)x, (float)y, (float)(x + w), (float)(y + h), 0, 0, 0, 0, Col(p, c.Rgb, c.F[4]),
                 Col(p, c.Rgb, c.F[5]), nullptr, KSolid);
            break;
        }
        case CFadeV:
        {
            const int x = U(c.F[0]) + ox, y = U(c.F[1]), w = U(c.F[2]), h = U(c.F[3]);
            if (w <= 0 || h <= 0 || !quadsLeft())
                break;
            Batch& b = batchFor(ProgFlat, -1, false);
            const uint32_t top = Col(p, c.Rgb, c.F[4]), bot = Col(p, c.Rgb, c.F[5]);
            const float x0 = (float)x, x1 = (float)(x + w), y0 = (float)y, y1 = (float)(y + h);
            const Vtx v[4] = {mk(x0, y0, 0, 0, top, nullptr, KSolid), mk(x1, y0, 0, 0, top, nullptr, KSolid),
                              mk(x0, y1, 0, 0, bot, nullptr, KSolid), mk(x1, y1, 0, 0, bot, nullptr, KSolid)};
            put4(b, v);
            break;
        }
        case CFrame:
        {
            const int x = U(c.F[0]) + ox, y = U(c.F[1]), w = U(c.F[2]), h = U(c.F[3]);
            const int r = std::max(U(c.F[4]), 1);
            rect(x, y, w, r, col);
            rect(x, y + h - r, w, r, col);
            rect(x, y + r, r, h - 2 * r, col);
            rect(x + w - r, y + r, r, h - 2 * r, col);
            break;
        }
        case CLine:
        {
            const float x0 = c.F[0] * S + (float)ox, y0 = c.F[1] * S, x1 = c.F[2] * S + (float)ox, y1 = c.F[3] * S;
            const float wpx = c.F[4] > 0 ? std::max(c.F[4] * S, 1.0f) : 1.0f;
            if (x0 == x1 || y0 == y1)
            {
                const int t = std::max(1, Rnd(wpx));
                if (y0 == y1)
                    rect(Rnd(std::min(x0, x1)), Rnd(y0 - wpx * 0.5f), Rnd(fabsf(x1 - x0)), t, col);
                else
                    rect(Rnd(x0 - wpx * 0.5f), Rnd(std::min(y0, y1)), t, Rnd(fabsf(y1 - y0)), col);
                break;
            }
            const float dx = x1 - x0, dy = y1 - y0, len = sqrtf(dx * dx + dy * dy);
            const float ux = dx / len, uy = dy / len, nx = -uy, ny = ux, hw = wpx * 0.5f + 1.0f;
            (void)ux;
            if (!quadsLeft())
                break;
            Batch& b = batchFor(ProgFlat, -1, false);
            const float prm[4] = {wpx * 0.5f, 0, 0, 0};
            const float px[4] = {x0 + nx * hw, x1 + nx * hw, x0 - nx * hw, x1 - nx * hw};
            const float py[4] = {y0 + ny * hw, y1 + ny * hw, y0 - ny * hw, y1 - ny * hw};
            const float vy[4] = {hw, hw, -hw, -hw};
            Vtx v[4];
            for (int i = 0; i < 4; i++)
                v[i] = mk(px[i], py[i], (i & 1) ? len : 0.0f, vy[i], col, prm, KLine);
            put4(b, v);
            break;
        }
        case CPill:
        {
            const int x = U(c.F[0]) + ox, y = U(c.F[1]), w = U(c.F[2]), h = U(c.F[3]);
            const float prm[4] = {(float)w, (float)h, 0, 0};
            quad(ProgFlat, -1, false, (float)x, (float)y, (float)(x + w), (float)(y + h), 0, 0, (float)w, (float)h, col, col,
                 prm, KShape);
            break;
        }
        case CRound:
        case CRoundFade:
        {
            const int x = U(c.F[0]) + ox, y = U(c.F[1]), w = U(c.F[2]), h = U(c.F[3]);
            const float r = std::min(c.F[4] * S, (float)std::min(w, h) * 0.5f);
            const float prm[4] = {(float)w, (float)h, std::max(r, 0.001f), 0};
            const bool fade = c.Kind == CRoundFade;
            if (fade && c.Sub == 1)
            {
                if (w <= 0 || h <= 0 || !quadsLeft())
                    break;
                Batch& b = batchFor(ProgFlat, -1, false);
                const uint32_t top = Col(p, c.Rgb, c.F[5]), bot = Col(p, c.Rgb, c.F[6]);
                const float x0 = (float)x, x1 = (float)(x + w), y0 = (float)y, y1 = (float)(y + h);
                const float fw = (float)w, fh = (float)h;
                const Vtx v[4] = {mk(x0, y0, 0, 0, top, prm, KShape), mk(x1, y0, fw, 0, top, prm, KShape),
                                  mk(x0, y1, 0, fh, bot, prm, KShape), mk(x1, y1, fw, fh, bot, prm, KShape)};
                put4(b, v);
                break;
            }
            quad(ProgFlat, -1, false, (float)x, (float)y, (float)(x + w), (float)(y + h), 0, 0, (float)w, (float)h,
                 fade ? Col(p, c.Rgb, c.F[5]) : col, fade ? Col(p, c.Rgb, c.F[6]) : col, prm, KShape);
            break;
        }
        case CDisc:
        case CRing:
        {
            // centre and radius as the pico gets them: whole pixels for the centre
            const float cx = (float)(U(c.F[0]) + ox), cy = (float)U(c.F[1]);
            const float r = c.Kind == CDisc ? (float)U(c.F[2]) : c.F[2] * S;
            const float x0 = floorf(cx - r - 1), y0 = floorf(cy - r - 1), n = floorf(r * 2 + 3);
            const float prm[4] = {r, c.Kind == CRing ? c.F[3] * S : 0.0f, 0, 0};
            quad(ProgFlat, -1, false, x0, y0, x0 + n, y0 + n, x0 - cx, y0 - cy, x0 + n - cx, y0 + n - cy, col, col, prm,
                 c.Kind == CDisc ? KDisc : KRing);
            break;
        }
        case CDim:
            rect(0, 0, pw, ph, Col(p, 0, c.Alpha));
            break;
        case CIcon:
        case CIconMid:
        {
            if (!pk || c.Sub >= (uint8_t)MenuIcon::Count)
                break;
            const IconRect& ir = pk->Icons[c.Sub];
            if (!ir.W)
                break;
            const float w = K == 1.0f ? (float)ir.W : (float)Rnd(ir.W * K);
            const float h = K == 1.0f ? (float)ir.H : (float)Rnd(ir.H * K);
            float x, y;
            if (c.Kind == CIcon)
            {
                x = (float)(U(c.F[0]) + ox);
                y = (float)U(c.F[1]);
            }
            else
            {
                x = (float)(U(c.F[0]) + ox - (int)w / 2);
                y = (float)(U(c.F[1]) - (int)h / 2);
            }
            const float aw = (float)pk->AtlasW, ah = (float)pk->AtlasH;
            quad(ProgFlat, atlas, K != 1.0f, x, y, x + w, y + h, ir.X / aw, ir.Y / ah, (ir.X + ir.W) / aw, (ir.Y + ir.H) / ah,
                 col, col, nullptr, KMask);
            break;
        }
        case CIconScaled:
        {
            if (!pk || c.Sub >= (uint8_t)MenuIcon::Count)
                break;
            const IconRect& ir = pk->Icons[c.Sub];
            if (!ir.W)
                break;
            const int x = U(c.F[0]) + ox, y = U(c.F[1]), w = U(c.F[2]), h = U(c.F[3]);
            const float aw = (float)pk->AtlasW, ah = (float)pk->AtlasH;
            quad(ProgFlat, atlas, true, (float)x, (float)y, (float)(x + w), (float)(y + h), ir.X / aw, ir.Y / ah,
                 (ir.X + ir.W) / aw, (ir.Y + ir.H) / ah, col, col, nullptr, KMask);
            break;
        }
        case CImage:
        {
            const int id = c.Arg;
            if (id < 0 || id >= kMaxImages || !Images[id].Used)
                break;
            const Picture& pic = Images[id];
            const int x = U(c.F[0]) + ox, y = U(c.F[1]), w = U(c.F[2]), h = U(c.F[3]);
            if (w <= 0 || h <= 0)
                break;
            // (the last one: the picture's own alpha counts, kPicFs)
            const float prm[4] = {0, (float)pic.W / (float)w, (float)pic.H / (float)h, c.Sub ? 1.0f : 0.0f};
            quad(ProgPic, 3 + id, true, (float)x, (float)y, (float)(x + w), (float)(y + h), 0, 0, (float)pic.W, (float)pic.H,
                 col, col, prm, 0);
            break;
        }
        case CText:
        {
            if (!pk || c.Sub >= (uint8_t)MenuFont::Count || c.Arg < 0 || (size_t)c.Arg >= list.Strings.size())
                break;
            const Font& f = pk->Fonts[c.Sub];
            const char* s = list.Strings.c_str() + c.Arg;
            const bool upper = c.Flags & FUpper;
            const int ls = LetterSpacingPack(m, c.F[2]);
            const int w = WidthPx(m, Width64(m, f, s, ls, upper));
            int x = U(c.F[0]) + ox;
            const int align = c.Flags & FAlignMask;
            if (align == (int)MenuAlign::Middle)
                x -= w / 2;
            else if (align == (int)MenuAlign::End)
                x -= w;
            const int base = U(c.F[1]);
            const float aw = (float)pk->AtlasW, ah = (float)pk->AtlasH;
            int64_t pen = 0;
            uint32_t prev = 0;
            while (*s)
            {
                uint32_t code = NextCode(s);
                if (upper)
                    code = Upper(code);
                pen += pk->KernOf(f, prev, code);
                const Glyph* g = pk->Find(f, code);
                if (g)
                {
                    if (g->W && g->H)
                    {
                        const int gxPack = (int)((pen + 32) >> 6) + g->Xo;
                        float gx, gy, gw, gh;
                        if (K == 1.0f)
                        {
                            gx = (float)(x + gxPack);
                            gy = (float)(base + g->Yo);
                            gw = g->W;
                            gh = g->H;
                        }
                        else
                        {
                            gx = (float)x + gxPack * K;
                            gy = (float)base + g->Yo * K;
                            gw = g->W * K;
                            gh = g->H * K;
                        }
                        quad(ProgFlat, atlas, K != 1.0f, gx, gy, gx + gw, gy + gh, g->X / aw, g->Y / ah, (g->X + g->W) / aw,
                             (g->Y + g->H) / ah, col, col, nullptr, KMask);
                    }
                    pen += g->Adv;
                }
                pen += (int64_t)ls * 64;
                prev = code;
            }
            break;
        }
        case CGlass:
        {
            const int gx = U(c.F[0]) + ox;
            const int dw = U(c.F[1]), sh = U(MenuStyle::ShadowW);
            const int R = (int)((float)dw * 1.1f);
            GlassNow.Glass[0] = (float)dw;
            GlassNow.Glass[1] = (float)sh;
            GlassNow.Glass[2] = (float)R * (float)R;
            GlassNow.Glass[3] = pi == 0 && GridValid ? 1.0f : 0.0f;
            // the grid was made for the drawer's own width: spread over this one
            const float span = GridPw > 0 ? (float)(GridW * CellPx) * (float)dw / (float)GridPw : (float)(GridW * CellPx);
            GlassNow.Grid[0] = span;
            GlassNow.Grid[1] = (float)(GridH * CellPx);
            GlassNow.Grid[2] = (float)ph;
            // the drawer's left edge on the panel (below 0 while it slides in)
            GlassNow.Grid[3] = (float)gx;
            static const uint32_t kAir[3] = {0x0A1C40, 0x0A2552, 0x050F24};
            for (int i = 0; i < 3; i++)
                ColRgb(p, MenuStyle::Recolour(kAir[i], c.Sub), GlassNow.Stop[i]);
            ColRgb(p, MenuStyle::Recolour(0x2664CC, c.Sub), GlassNow.Mist);
            ColRgb(p, MenuStyle::Accent(c.Sub), GlassNow.Accent);
            ColRgb(p, 0x000000, GlassNow.Shadow);
            quad(ProgGlass, -1, false, (float)gx, 0, (float)(gx + dw + sh), (float)ph, 0, 0, (float)(dw + sh), (float)ph,
                 0xFFFFFFFFu, 0xFFFFFFFFu, nullptr, 0);
            break;
        }
        case CClip:
        {
            int x = U(c.F[0]) + ox, y = U(c.F[1]), w = U(c.F[2]), h = U(c.F[3]);
            const int x1 = std::min(x + w, pw), y1 = std::min(y + h, ph);
            x = std::max(x, 0);
            y = std::max(y, 0);
            clip[0] = x; clip[1] = y; clip[2] = std::max(0, x1 - x); clip[3] = std::max(0, y1 - y);
            fadeOn = false;
            break;
        }
        case CClipFade:
        {
            // (inside the clip in force too: a title sliding with its page stays on the drawer)
            const int bx = U(c.F[0]) + ox, by = U(c.F[1]), bw = U(c.F[2]), bh = U(c.F[3]);
            const int x = std::max(bx, clip[0]), y = std::max(by, clip[1]);
            const int x1 = std::min(bx + bw, clip[0] + clip[2]);
            const int y1 = std::min(by + bh, clip[1] + clip[3]);
            clip[0] = x; clip[1] = y; clip[2] = std::max(0, x1 - x); clip[3] = std::max(0, y1 - y);
            fadeX0 = (float)bx;
            fadeX1 = (float)(bx + bw);
            fadeL = c.F[4] * S;
            fadeR = c.F[5] * S;
            fadeOn = fadeL > 0 || fadeR > 0;
            break;
        }
        case CNoClip:
            clip[0] = 0; clip[1] = 0; clip[2] = pw; clip[3] = ph;
            fadeOn = false;
            break;
        case CTranslate:
            ox = U(c.F[0]);
            break;
        default:
            break;
        }
    }
}

void MenuGles::Impl::DrawBatches(int pi)
{
    const Panel& p = Panels[pi];
    if (Verts.empty())
        return;
    glBindBuffer(GL_ARRAY_BUFFER, Vbo);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(Verts.size() * sizeof(Vtx)), Verts.data(), GL_STREAM_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, Ibo);
    for (int a = 0; a < 5; a++)
        glEnableVertexAttribArray(a);
    glEnable(GL_BLEND);
    // (the window's alpha kept for a compositor: the menu over a transparent ground)
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glActiveTexture(GL_TEXTURE0);
    int curProg = -1, curTex = -2;
    bool curLinear = false;
    int curClip[4] = {-1, -1, -1, -1};
    for (const Batch& b : Batches)
    {
        if (!b.Quads)
            continue;
        if (b.Prog != curProg && !Use(b.Prog == ProgFlat ? PFlat : b.Prog == ProgPic ? PPic : b.Prog == ProgCopy ? PCopy : PGlass))
            continue;
        if (b.Prog != curProg)
        {
            const Program& pr = b.Prog == ProgFlat ? Flat : b.Prog == ProgPic ? Pic : b.Prog == ProgCopy ? Copy : Glass;
            glUseProgram(pr.Id);
            glUniform2f(pr.Log, (float)p.W, (float)p.H);
            glUniformMatrix2fv(pr.Rot, 1, GL_FALSE, p.Rot);
            if (pr.Tex >= 0)
                glUniform1i(pr.Tex, 0);
            if (b.Prog == ProgPic)
            {
                // a picture uploaded upright: its px over its size
                curTex = -2;
            }
            if (b.Prog == ProgGlass)
            {
                glUniform4fv(pr.Glass, 1, GlassNow.Glass);
                glUniform4fv(pr.Grid, 1, GlassNow.Grid);
                for (int i = 0; i < 3; i++)
                    glUniform3fv(pr.Stop[i], 1, GlassNow.Stop[i]);
                glUniform3fv(pr.Mist, 1, GlassNow.Mist);
                glUniform3fv(pr.Accent, 1, GlassNow.Accent);
                glUniform3fv(pr.Shadow, 1, GlassNow.Shadow);
                glBindTexture(GL_TEXTURE_2D, GridTex);
                curTex = -3;
            }
            // (the copy and the picture blend nothing they need: the frozen
            // game is the first thing drawn where it lies)
            if (b.Prog == ProgCopy)
                glDisable(GL_BLEND);
            else
                glEnable(GL_BLEND);
            curProg = b.Prog;
        }
        if (b.Tex != curTex || (b.Tex >= 0 && b.Tex < 2 && b.Linear != curLinear))
        {
            GLuint t = 0;
            if (b.Tex >= 0 && b.Tex < 2)
                t = Atlas[b.Tex];
            else if (b.Tex == 2)
                t = p.FrozenTex;
            else if (b.Tex >= 3 && b.Tex - 3 < kMaxImages)
                t = Images[b.Tex - 3].Tex;
            if (b.Prog != ProgGlass)
                glBindTexture(GL_TEXTURE_2D, t);
            if (b.Tex >= 0 && b.Tex < 2)
            {
                const GLint f = b.Linear ? GL_LINEAR : GL_NEAREST;
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, f);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, f);
                curLinear = b.Linear;
            }
            if (b.Prog == ProgPic && b.Tex >= 3 && b.Tex - 3 < kMaxImages)
            {
                const Picture& pic = Images[b.Tex - 3];
                const float sm[4] = {1.0f / (float)pic.W, 0, 0, 1.0f / (float)pic.H};
                glUniformMatrix2fv(Pic.SrcM, 1, GL_FALSE, sm);
                glUniform2f(Pic.SrcB, 0.0f, 0.0f);
            }
            curTex = b.Tex;
        }
        if (memcmp(b.Clip, curClip, sizeof(curClip)) != 0)
        {
            memcpy(curClip, b.Clip, sizeof(curClip));
            if (b.Clip[0] <= 0 && b.Clip[1] <= 0 && b.Clip[2] >= p.W && b.Clip[3] >= p.H)
                glDisable(GL_SCISSOR_TEST);
            else
            {
                // the upright box's corners into the buffer: the box there
                float bx[2], by[2];
                for (int k = 0; k < 2; k++)
                {
                    const float x = (float)(b.Clip[0] + (k ? b.Clip[2] : 0)), y = (float)(b.Clip[1] + (k ? b.Clip[3] : 0));
                    const float nx = x / (float)p.W * 2.0f - 1.0f, ny = 1.0f - y / (float)p.H * 2.0f;
                    const float cx = p.Rot[0] * nx + p.Rot[2] * ny, cy = p.Rot[1] * nx + p.Rot[3] * ny;
                    bx[k] = (cx + 1.0f) * 0.5f * (float)p.BufW;
                    by[k] = (cy + 1.0f) * 0.5f * (float)p.BufH;
                }
                const int sx = (int)lroundf(std::min(bx[0], bx[1])), ex = (int)lroundf(std::max(bx[0], bx[1]));
                const int sy = (int)lroundf(std::min(by[0], by[1])), ey = (int)lroundf(std::max(by[0], by[1]));
                glEnable(GL_SCISSOR_TEST);
                glScissor(sx - p.OffX, sy - p.OffY, std::max(0, ex - sx), std::max(0, ey - sy));
            }
        }
        const GLsizei stride = sizeof(Vtx);
        const char* base = (const char*)(uintptr_t)((size_t)b.First * 4 * sizeof(Vtx));
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, stride, base + offsetof(Vtx, X));
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, stride, base + offsetof(Vtx, U));
        glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride, base + offsetof(Vtx, C));
        glVertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, stride, base + offsetof(Vtx, P));
        glVertexAttribPointer(4, 1, GL_FLOAT, GL_FALSE, stride, base + offsetof(Vtx, Kind));
        glDrawElements(GL_TRIANGLES, (GLsizei)(b.Quads * 6), GL_UNSIGNED_SHORT, nullptr);
    }
    for (int a = 0; a < 5; a++)
        glDisableVertexAttribArray(a);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
}

void MenuGles::Render(MenuPanel mp)
{
    Impl& I = *P;
    const int pi = (int)mp;
    const Impl::Panel& p = I.Panels[pi];
    glViewport(-p.OffX, -p.OffY, p.BufW, p.BufH);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0.0f, 0.0f, 0.0f, p.FrozenValid ? 1.0f : 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    if (!I.GlOk || !p.On)
        return;
    I.Build(pi, Lists[pi]);
    I.DrawBatches(pi);
}

bool MenuGles::Shot(MenuPanel mp, const std::string& path)
{
    const Impl::Panel& p = P->Panels[(int)mp];
    if (!p.On)
        return false;
    std::vector<uint8_t> px((size_t)p.BufW * p.BufH * 4);
    glReadPixels(0, 0, p.BufW, p.BufH, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    FILE* f = fopen(path.c_str(), "wb");
    if (!f)
        return false;
    fprintf(f, "P6\n%d %d\n255\n", p.W, p.H);
    std::vector<uint8_t> row((size_t)p.W * 3);
    for (int y = 0; y < p.H; y++)
    {
        for (int x = 0; x < p.W; x++)
        {
            // the pixel's centre through the vertex shader's mapping
            const float nx = ((float)x + 0.5f) / (float)p.W * 2.0f - 1.0f, ny = 1.0f - ((float)y + 0.5f) / (float)p.H * 2.0f;
            const float cx = p.Rot[0] * nx + p.Rot[2] * ny, cy = p.Rot[1] * nx + p.Rot[3] * ny;
            const int bx = std::clamp((int)floorf((cx + 1.0f) * 0.5f * (float)p.BufW), 0, p.BufW - 1);
            const int by = std::clamp((int)floorf((cy + 1.0f) * 0.5f * (float)p.BufH), 0, p.BufH - 1);
            const uint8_t* s = &px[((size_t)by * p.BufW + bx) * 4];
            row[(size_t)x * 3] = s[0];
            row[(size_t)x * 3 + 1] = s[1];
            row[(size_t)x * 3 + 2] = s[2];
        }
        fwrite(row.data(), 1, row.size(), f);
    }
    fclose(f);
    return true;
}

}
