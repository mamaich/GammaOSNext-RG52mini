#!/usr/bin/env python3
# make_packs.py - the in-game menu art packs (ui_<height>.pack) of the nano emulators
# (melonds-nano, azahar-nano 1.0.9 and later, retroarch-nano's in-game menu).
#
# GammaOS Next for RG52 Mini. The author's packs are not part of the published sources
# (GammaOS-1.5.1-sources/SOURCES.txt: "The art of the in-game menus, which the system image
# installs"), so these are our own: Roboto (external/roboto-fonts, Apache 2.0) for the text and
# Material Symbols Outlined (Apache 2.0) for the icons. A first, rough version; the look is to be
# refined.
#
# The file format is the one MenuDrawList.cpp's Pack::Load reads (MNUI version 2):
#   32 byte header: "MNUI", u32 version 2, height, atlas width, atlas height, font count
#                   (MenuFont::Count), icon count, atlas offset
#   a 24 byte record per font: u8 role, u8 0, u16 px, i16 ascent, i16 descent, u32 glyphs,
#                   u32 kerning pairs, u32 glyph table offset, u32 kerning table offset
#   a 12 byte record per icon: u8 id (MenuIcon), u8 0, u16 x, y, w, h, u16 0
#   glyph tables (20 bytes each, by code point): u32 code, i16 xo, yo (from the pen on the
#                   baseline to the bitmap's top left), u16 x, y, w, h (atlas), i32 advance (1/64 px)
#   kerning tables (8 bytes each, by key): u32 (left << 16 | right, ASCII only), i32 (1/64 px)
#   the atlas: one coverage byte per pixel, rows top to bottom
# A pack of height h is made for a landscape panel h pixels tall: a design unit is
# h / 720 * TextBoost pixels (MenuGfx.h, MenuStyle).
#
# Usage: make_packs.py --roboto Roboto-Regular.ttf --symbols MaterialSymbolsOutlined.ttf
#                      --codepoints MaterialSymbolsOutlined.codepoints --out menu 480 720 1080

import argparse
import os
import struct
import sys
import unicodedata

from PIL import Image, ImageDraw, ImageFont

DESIGN_H = 720.0


def text_boost(d):
    # MenuStyle::TextBoost for a landscape panel d pixels tall (its smaller side)
    if d >= 700:
        return 1.0
    if d <= 480:
        return 1.30
    return 1.0 + (700.0 - d) / (700.0 - 480.0) * 0.30


# MenuFont, in order: design size and weight
FONTS = [
    ("Brand", 16, 600), ("Sub", 15, 300), ("Realm", 15, 500), ("Tag11", 11, 600),
    ("Tag13", 13, 600), ("Row", 21, 400), ("RowFocus", 21, 500), ("Value", 16, 400),
    ("Title", 29, 400), ("Info", 15, 400), ("Hint", 13, 500), ("HintKey", 10, 600),
]

# MenuIcon, in order: design size and what is drawn (a Material Symbol by name with its fill,
# a letter of Roboto, or the hint ring)
ICONS = [
    ("Gamma", 26, ("letter", "γ", 700)),
    ("Play", 22, ("sym", "play_arrow", 0)),
    ("Save", 22, ("sym", "save", 0)),
    ("Load", 22, ("sym", "folder_open", 0)),
    ("Display", 22, ("sym", "desktop_windows", 0)),
    ("Sound", 22, ("sym", "volume_up", 0)),
    ("Controls", 22, ("sym", "sports_esports", 0)),
    ("Performance", 22, ("sym", "bolt", 0)),
    ("System", 22, ("sym", "settings", 0)),
    ("Cheats", 22, ("sym", "auto_fix_high", 0)),
    ("Override", 22, ("sym", "tune", 0)),
    ("Reset", 22, ("sym", "restart_alt", 0)),
    ("Exit", 22, ("sym", "logout", 0)),
    ("Speed", 22, ("sym", "speed", 0)),
    ("Chev", 16, ("sym", "chevron_right", 0)),
    ("Back", 16, ("sym", "chevron_left", 0)),
    ("HintRing", 16.6, ("ring", 1.2)),
    ("Trophy", 22, ("sym", "emoji_events", 0)),
    ("TrophyLarge", 48, ("sym", "emoji_events", 0)),
    ("Backspace", 30, ("sym", "backspace", 0)),
    ("Shift", 30, ("sym", "shift", 0)),
    ("ShiftOn", 30, ("sym", "shift", 1)),
    ("CapsLock", 30, ("sym", "keyboard_capslock", 1)),
    ("Space", 30, ("sym", "space_bar", 0)),
    ("Enter", 30, ("sym", "keyboard_return", 0)),
    ("Eye", 22, ("sym", "visibility", 0)),
    ("EyeOff", 22, ("sym", "visibility_off", 0)),
    ("Tick", 16, ("sym", "check", 0)),
    ("Cross", 16, ("sym", "close", 0)),
    ("Offline", 22, ("sym", "cloud_off", 0)),
    ("Online", 22, ("sym", "cloud", 0)),
    ("Lock", 22, ("sym", "lock", 0)),
    ("Timer", 22, ("sym", "timer", 0)),
    ("Crown", 22, ("sym", "crown", 0)),
    ("User", 22, ("sym", "person", 0)),
    ("KeyLeft", 30, ("sym", "keyboard_arrow_left", 0)),
    ("KeyRight", 30, ("sym", "keyboard_arrow_right", 0)),
]

# the code points every font carries: ASCII, Latin-1, Latin Extended-A, Greek, Cyrillic and the
# punctuation the menus use (game titles in other scripts show '?')
CHARS = (list(range(0x20, 0x7F)) + list(range(0xA0, 0x180)) + list(range(0x384, 0x3CF)) +
         list(range(0x400, 0x460)) + list(range(0x490, 0x4A0)) +
         [0x2013, 0x2014, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2026, 0x2030, 0x2039,
          0x203A, 0x20AC, 0x2116, 0x2122, 0x2190, 0x2191, 0x2192, 0x2193, 0x2212])
# (no unassigned code points: they would only carry the font's empty box)
CHARS = sorted(c for c in set(CHARS) if unicodedata.category(chr(c)) != "Cn")


def roboto(path, px, weight):
    f = ImageFont.truetype(path, px, layout_engine=ImageFont.Layout.RAQM)
    f.set_variation_by_axes([weight, 100, 0])
    return f


def render_glyph(font, ch):
    l, t, r, b = font.getbbox(ch, anchor="ls")
    adv = int(round(font.getlength(ch) * 64))
    if r <= l or b <= t:
        return None, 0, 0, adv
    img = Image.new("L", (r - l, b - t), 0)
    ImageDraw.Draw(img).text((-l, -t), ch, font=font, fill=255, anchor="ls")
    return img, l, t, adv


def centred(img, box):
    # the ink of img centred in a box x box square
    bb = img.getbbox()
    out = Image.new("L", (box, box), 0)
    if not bb:
        return out
    ink = img.crop(bb)
    out.paste(ink, ((box - ink.width) // 2, (box - ink.height) // 2))
    return out


def render_icon(kind, size, ppu, args, codepoints):
    box = max(4, int(round(size * ppu)))
    if kind[0] == "ring":
        ss = 8
        big = Image.new("L", (box * ss, box * ss), 0)
        stroke = max(1.0, kind[1] * ppu) * ss
        half = stroke / 2.0
        ImageDraw.Draw(big).ellipse((half, half, box * ss - half - 1, box * ss - half - 1),
                                    outline=255, width=int(round(stroke)))
        return big.resize((box, box), Image.LANCZOS)
    if kind[0] == "letter":
        f = roboto(args.roboto, int(round(box * 1.1)), kind[2])
        img = Image.new("L", (box * 2, box * 2), 0)
        ImageDraw.Draw(img).text((box, box), kind[1], font=f, fill=255, anchor="mm")
        return centred(img, box)
    name, fill = kind[1], kind[2]
    f = ImageFont.truetype(args.symbols, box, layout_engine=ImageFont.Layout.BASIC)
    f.set_variation_by_axes([fill, 0, max(20, min(48, size)), 400])
    img = Image.new("L", (box * 2, box * 2), 0)
    ImageDraw.Draw(img).text((box, box), chr(codepoints[name]), font=f, fill=255, anchor="mm")
    return centred(img, box)


def shelf_pack(items, width):
    # items: list of (key, image); returns {key: (x, y)}, height. 2 px apart (scaled drawing).
    pad = 2
    order = sorted(items, key=lambda kv: (-kv[1].height, -kv[1].width))
    x = y = shelf = 0
    pos = {}
    for key, img in order:
        if x + img.width + pad > width:
            x = 0
            y += shelf + pad
            shelf = 0
        pos[key] = (x, y)
        x += img.width + pad
        shelf = max(shelf, img.height)
    return pos, y + shelf


def make_pack(height, args, codepoints):
    ppu = height / DESIGN_H * text_boost(height)
    fonts = []
    items = []
    for role, (name, size, weight) in enumerate(FONTS):
        px = int(round(size * ppu))
        f = roboto(args.roboto, px, weight)
        asc, desc = f.getmetrics()
        glyphs = []
        for c in CHARS:
            img, xo, yo, adv = render_glyph(f, chr(c))
            glyphs.append([c, xo, yo, adv, img])
            if img is not None:
                items.append((("g", role, c), img))
        kern = []
        printable = [chr(c) for c in range(0x21, 0x7F)]
        single = {ch: f.getlength(ch) for ch in printable}
        for a in printable:
            for b in printable:
                k = f.getlength(a + b) - single[a] - single[b]
                k64 = int(round(k * 64))
                if abs(k64) >= 8:
                    kern.append(((ord(a) << 16) | ord(b), k64))
        kern.sort()
        fonts.append((role, px, asc, desc, glyphs, kern))
    icons = []
    for idx, (name, size, kind) in enumerate(ICONS):
        img = render_icon(kind, size, ppu, args, codepoints)
        icons.append((idx, img))
        items.append((("i", idx), img))

    aw = 1024 if height <= 720 else 2048
    pos, ah = shelf_pack(items, aw)
    if ah > 8192:
        sys.exit(f"ui_{height}: atlas {aw}x{ah} is too tall")
    atlas = Image.new("L", (aw, ah), 0)
    for key, img in items:
        atlas.paste(img, pos[key])

    nf, ni = len(fonts), len(icons)
    off = 32 + nf * 24 + ni * 12
    tables = bytearray()
    frec = bytearray()
    for role, px, asc, desc, glyphs, kern in fonts:
        goff = off + len(tables)
        for c, xo, yo, adv, img in glyphs:
            x, y = pos[("g", role, c)] if img is not None else (0, 0)
            w, h = (img.width, img.height) if img is not None else (0, 0)
            tables += struct.pack("<IhhHHHHi", c, xo, yo, x, y, w, h, adv)
        koff = off + len(tables)
        for key, val in kern:
            tables += struct.pack("<Ii", key, val)
        frec += struct.pack("<BBHhhIIII", role, 0, px, asc, desc, len(glyphs), len(kern), goff, koff)
    irec = bytearray()
    for idx, img in icons:
        x, y = pos[("i", idx)]
        irec += struct.pack("<BBHHHHH", idx, 0, x, y, img.width, img.height, 0)
    aoff = off + len(tables)
    aoff = (aoff + 3) & ~3
    head = b"MNUI" + struct.pack("<7I", 2, height, aw, ah, nf, ni, aoff)
    body = head + frec + irec + tables
    body += b"\0" * (aoff - len(body))
    body += atlas.tobytes()
    path = os.path.join(args.out, f"ui_{height}.pack")
    with open(path, "wb") as fo:
        fo.write(body)
    if args.preview:
        atlas.save(os.path.join(args.preview, f"ui_{height}.png"))
    print(f"{path}: {len(body)} bytes, atlas {aw}x{ah}, unit {ppu:.4f} px")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--roboto", required=True)
    ap.add_argument("--symbols", required=True)
    ap.add_argument("--codepoints", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--preview", help="also write each atlas as a PNG here")
    ap.add_argument("heights", nargs="+", type=int)
    args = ap.parse_args()
    codepoints = {}
    with open(args.codepoints) as f:
        for line in f:
            parts = line.split()
            if len(parts) == 2:
                codepoints.setdefault(parts[0], int(parts[1], 16))
    os.makedirs(args.out, exist_ok=True)
    for h in args.heights:
        make_pack(h, args, codepoints)


if __name__ == "__main__":
    main()
