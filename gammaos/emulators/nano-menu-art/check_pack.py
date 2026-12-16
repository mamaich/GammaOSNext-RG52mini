#!/usr/bin/env python3
# check_pack.py - reads ui_<height>.pack files the way MenuDrawList.cpp's Pack::Load does and
# checks every table and rectangle against the file and the atlas.
import struct
import sys

FONT_COUNT, ICON_COUNT = 12, 37


def check(path):
    b = open(path, "rb").read()
    assert len(b) >= 32 and b[:4] == b"MNUI", "not a menu pack"
    ver, height, aw, ah, nf, ni, aoff = struct.unpack_from("<7I", b, 4)
    assert ver == 2 and aw and ah and aoff + aw * ah <= len(b) and nf == FONT_COUNT, "header"
    assert ah <= 8192
    off = 32
    roles = set()
    total = 0
    for _ in range(nf):
        role, _z, px, asc, desc, ng, nk, goff, koff = struct.unpack_from("<BBHhhIIII", b, off)
        off += 24
        assert role < FONT_COUNT and role not in roles
        roles.add(role)
        assert goff + ng * 20 <= len(b) and koff + nk * 8 <= len(b)
        codes = []
        q = False
        for g in range(ng):
            code, xo, yo, x, y, w, h, adv = struct.unpack_from("<IhhHHHHi", b, goff + g * 20)
            assert x + w <= aw and y + h <= ah, f"glyph {code:#x} outside the atlas"
            codes.append(code)
            q |= code == ord("?")
        assert codes == sorted(codes), "glyphs not sorted"
        assert q, "no '?'"
        keys = [struct.unpack_from("<Ii", b, koff + k * 8)[0] for k in range(nk)]
        assert keys == sorted(keys), "kerning not sorted"
        total += ng
    seen = set()
    for _ in range(ni):
        iid, _z, x, y, w, h, _z2 = struct.unpack_from("<BBHHHHH", b, off)
        off += 12
        assert iid < ICON_COUNT and iid not in seen and w and h and x + w <= aw and y + h <= ah
        seen.add(iid)
    assert len(seen) == ICON_COUNT, "icons missing"
    print(f"{path}: ok, height {height}, atlas {aw}x{ah}, {nf} fonts ({total} glyphs), {ni} icons")


for p in sys.argv[1:]:
    check(p)
