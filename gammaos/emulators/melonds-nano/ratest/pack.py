#!/usr/bin/env python3
# The GammaOS RetroAchievements test ROM: arm9.bin + arm7.bin into an NDS ROM (a
# header with valid checksums, an empty file system).
# usage: pack.py arm9.bin arm7.bin out.nds
import struct, sys

def crc16(data, crc=0xFFFF):
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ 0xA001 if crc & 1 else crc >> 1
    return crc & 0xFFFF

def up(n, a):
    return (n + a - 1) // a * a

arm9 = open(sys.argv[1], "rb").read()
arm7 = open(sys.argv[2], "rb").read()
ARM9_OFF, ARM9_RAM, ARM7_RAM = 0x8000, 0x02000000, 0x037F8000   # (past the secure area)
arm7_off = up(ARM9_OFF + len(arm9), 0x200)
fnt_off = up(arm7_off + len(arm7), 0x200)
fnt = struct.pack("<IHH", 8, 0xF000, 1) + b"\x00"
fat_off = up(fnt_off + len(fnt), 0x200)
end = up(fat_off + 8, 0x200)

h = bytearray(0x4000)
h[0x000:0x00C] = b"GAMMAOS RA T"
h[0x00C:0x010] = b"GRAT"
h[0x010:0x012] = b"00"
h[0x014] = max(0, (end - 1).bit_length() - 17)
struct.pack_into("<IIII", h, 0x020, ARM9_OFF, ARM9_RAM, ARM9_RAM, len(arm9))
struct.pack_into("<IIII", h, 0x030, arm7_off, ARM7_RAM, ARM7_RAM, len(arm7))
struct.pack_into("<IIII", h, 0x040, fnt_off, len(fnt), fat_off, 0)
struct.pack_into("<II", h, 0x060, 0x00586000, 0x001808F8)
struct.pack_into("<H", h, 0x06E, 0x0D7E)
struct.pack_into("<II", h, 0x080, end, 0x4000)
struct.pack_into("<H", h, 0x15C, 0xCF56)
struct.pack_into("<H", h, 0x15E, crc16(h[0:0x15E]))

rom = bytearray(end)
rom[0:0x4000] = h
rom[ARM9_OFF:ARM9_OFF + len(arm9)] = arm9
rom[arm7_off:arm7_off + len(arm7)] = arm7
rom[fnt_off:fnt_off + len(fnt)] = fnt
open(sys.argv[3], "wb").write(rom)
print("%s: %d bytes" % (sys.argv[3], len(rom)))
