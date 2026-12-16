#version 450

// Prerender of a BG layer into its layer texture. A palette layer (types
// 0-4) is stored as palette indices, not colours: R the colour index (for
// 16 colour tiles with the map entry's palette in the high nibble), G the
// map entry's palette number (256 colour text and extended tiles, whether
// or not extended palettes are on), A opaque. The compositor and the
// resolve pass look the colour up in the palette as it is for their lines,
// so a palette write or the extended palette switch (DISPCNT bit 30) never
// re-renders a layer. A direct colour bitmap (type 5) holds its colours.
layout(set = 1, binding = 0) uniform usampler2D VRAMTex;

struct sBGConfig
{
    ivec2 Size;
    int Type;
    int PalOffset;
    int TileOffset;
    int MapOffset;
    bool Clamp;
};

layout(set = 0, binding = 0, std140) uniform ubBGConfig
{
    int uVRAMMask;
    sBGConfig uBGConfig[4];
};

layout(push_constant) uniform PC
{
    int uCurBG;
};

layout(location = 0) smooth in vec2 fTexcoord;

layout(location = 0) out vec4 oColor;

// the index texel: colour index, palette number, opaque
vec4 IndexTexel(int col, int pal, bool opaque)
{
    return vec4(float(col) / 255.0, float(pal) / 255.0, 0.0, opaque ? 1.0 : 0.0);
}

int VRAMRead8(int addr)
{
    ivec2 coord = ivec2(addr & 0x3FF, (addr >> 10) & uVRAMMask);
    int val = int(texelFetch(VRAMTex, coord, 0).r);
    return val;
}

int VRAMRead16(int addr)
{
    ivec2 coord = ivec2(addr & 0x3FF, (addr >> 10) & uVRAMMask);
    int lo = int(texelFetch(VRAMTex, coord, 0).r);
    int hi = int(texelFetch(VRAMTex, coord+ivec2(1,0), 0).r);
    return lo | (hi << 8);
}

vec4 GetBGLayerPixel(int layer, ivec2 coord)
{
    vec4 ret;

    if (uBGConfig[layer].Type == 0)
    {
        // text - 16-color tiles

        int mapoffset = uBGConfig[layer].MapOffset +
            (((coord.x >> 3) & 0x1F) << 1) +
            (((coord.y >> 3) & 0x1F) << 6);

        if (uBGConfig[layer].Size.y == 512)
        {
            if (uBGConfig[layer].Size.x == 512)
            {
                mapoffset +=
                    (((coord.x >> 8) & 0x1) << 11) +
                    (((coord.y >> 8) & 0x1) << 12);
            }
            else
            {
                mapoffset +=
                    (((coord.y >> 8) & 0x1) << 11);
            }
        }
        else if (uBGConfig[layer].Size.x == 512)
        {
            mapoffset +=
                (((coord.x >> 8) & 0x1) << 11);
        }

        int mapval = VRAMRead16(mapoffset);
        int tileoffset = (uBGConfig[layer].TileOffset << 1) + ((mapval & 0x3FF) << 6);

        if ((mapval & (1<<10)) != 0)
            tileoffset += (7 - (coord.x & 0x7));
        else
            tileoffset += (coord.x & 0x7);

        if ((mapval & (1<<11)) != 0)
            tileoffset += ((7 - (coord.y & 0x7)) << 3);
        else
            tileoffset += ((coord.y & 0x7) << 3);

        int col = VRAMRead8(tileoffset >> 1);
        if ((tileoffset & 0x1) != 0)
            col >>= 4;
        else
            col &= 0xF;
        col += ((mapval >> 12) << 4);

        ret = IndexTexel(col, 0, (col & 0xF) != 0);
    }
    else if (uBGConfig[layer].Type == 1)
    {
        // text - 256-color tiles

        int mapoffset = uBGConfig[layer].MapOffset +
            (((coord.x >> 3) & 0x1F) << 1) +
            (((coord.y >> 3) & 0x1F) << 6);

        if (uBGConfig[layer].Size.y == 512)
        {
            if (uBGConfig[layer].Size.x == 512)
            {
                mapoffset +=
                    (((coord.x >> 8) & 0x1) << 11) +
                    (((coord.y >> 8) & 0x1) << 12);
            }
            else
            {
                mapoffset +=
                    (((coord.y >> 8) & 0x1) << 11);
            }
        }
        else if (uBGConfig[layer].Size.x == 512)
        {
            mapoffset +=
                (((coord.x >> 8) & 0x1) << 11);
        }

        int mapval = VRAMRead16(mapoffset);
        int tileoffset = uBGConfig[layer].TileOffset + ((mapval & 0x3FF) << 6);

        if ((mapval & (1<<10)) != 0)
            tileoffset += (7 - (coord.x & 0x7));
        else
            tileoffset += (coord.x & 0x7);

        if ((mapval & (1<<11)) != 0)
            tileoffset += ((7 - (coord.y & 0x7)) << 3);
        else
            tileoffset += ((coord.y & 0x7) << 3);

        int col = VRAMRead8(tileoffset);

        ret = IndexTexel(col, mapval >> 12, col != 0);
    }
    else if (uBGConfig[layer].Type == 2)
    {
        // affine - 256 color tiles

        int mapoffset = uBGConfig[layer].MapOffset +
            (coord.x >> 3) +
            ((coord.y >> 3) * (uBGConfig[layer].Size.x >> 3));

        int mapval = VRAMRead8(mapoffset);
        int tileoffset = uBGConfig[layer].TileOffset + (mapval << 6);

        tileoffset += ((coord.y & 0x7) << 3);
        tileoffset += (coord.x & 0x7);

        int col = VRAMRead8(tileoffset);

        ret = IndexTexel(col, 0, col != 0);
    }
    else if (uBGConfig[layer].Type == 3)
    {
        // extended - 256 color tiles

        int mapoffset = uBGConfig[layer].MapOffset +
            (((coord.x >> 3) +
            ((coord.y >> 3) * (uBGConfig[layer].Size.x >> 3))) << 1);

        int mapval = VRAMRead16(mapoffset);
        int tileoffset = uBGConfig[layer].TileOffset + ((mapval & 0x3FF) << 6);

        if ((mapval & (1<<10)) != 0)
            tileoffset += (7 - (coord.x & 0x7));
        else
            tileoffset += (coord.x & 0x7);

        if ((mapval & (1<<11)) != 0)
            tileoffset += ((7 - (coord.y & 0x7)) << 3);
        else
            tileoffset += ((coord.y & 0x7) << 3);

        int col = VRAMRead8(tileoffset);

        ret = IndexTexel(col, mapval >> 12, col != 0);
    }
    else if (uBGConfig[layer].Type == 4)
    {
        // extended - 256 color bitmap

        int mapoffset = uBGConfig[layer].MapOffset +
            coord.x +
            (coord.y * uBGConfig[layer].Size.x);

        int col = VRAMRead8(mapoffset);

        ret = IndexTexel(col, 0, col != 0);
    }
    else if (uBGConfig[layer].Type == 5)
    {
        // extended - direct color bitmap

        int mapoffset = uBGConfig[layer].MapOffset +
            ((coord.x +
            (coord.y * uBGConfig[layer].Size.x)) << 1);

        int col = VRAMRead16(mapoffset);

        ret.r = float((col << 1) & 0x3E) / 63;
        ret.g = float((col >> 4) & 0x3E) / 63;
        ret.b = float((col >> 9) & 0x3E) / 63;
        ret.a = float(col >> 15);
    }

    return ret;
}

void main()
{
    oColor = GetBGLayerPixel(uCurBG, ivec2(fTexcoord));
}
