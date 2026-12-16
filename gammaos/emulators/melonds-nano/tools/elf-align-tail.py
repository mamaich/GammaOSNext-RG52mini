#!/usr/bin/env python3
# Makes a stripped llvm-bolt output loadable again without the hole llvm-bolt leaves
# in the file.
#
# llvm-bolt appends a new load segment behind the bss and writes it at a file offset
# equal to its address, so the file grows by the size of the bss (128 MB of JIT code
# buffer here). It also moves the program header table into that segment. llvm-strip
# closes the hole, but two things are wrong afterwards:
#
#   1. the new segment sits at a file offset that no longer matches its address modulo
#      the page size, so the loader maps it shifted;
#   2. the Android loader finds the ELF header by subtracting the file offset of the
#      program header table from its address in memory, which only works while the
#      table's address and file offset are the same distance apart as in the first
#      segment. Behind the closed hole they are not.
#
# This tool fixes both: the tail of the file (the misplaced segment and everything
# behind it) moves forward by the few bytes that make it page congruent, and the
# program header table moves into the first segment, into the space of the old
# .eh_frame_hdr lookup table that llvm-bolt replaced with a new one (kept in the file
# as .bolt.org.eh_frame_hdr and referenced by nothing).
#
#   elf-align-tail.py <in> <out> [page size, default 16384]
import struct, sys

PT_LOAD, PT_PHDR, SHT_NOBITS = 1, 6, 8
DEAD_SECTION = b'.bolt.org.eh_frame_hdr'

def fail(msg):
    sys.exit('elf-align-tail: ' + msg)

def main():
    if len(sys.argv) < 3:
        fail('usage: elf-align-tail.py <in> <out> [page size]')
    src, dst = sys.argv[1], sys.argv[2]
    page = int(sys.argv[3], 0) if len(sys.argv) > 3 else 16384
    d = bytearray(open(src, 'rb').read())
    if d[:4] != b'\x7fELF' or d[4] != 2 or d[5] != 1:
        fail('not a little endian ELF64 file')
    phoff, shoff = struct.unpack_from('<QQ', d, 0x20)
    phentsize, phnum, shentsize, shnum, shstrndx = struct.unpack_from('<HHHHH', d, 0x36)
    if phentsize != 56 or shentsize != 64 or not shnum:
        fail('unexpected header sizes or no section headers')

    def ph(i):      # type, flags, offset, vaddr, paddr, filesz, memsz, align
        return list(struct.unpack_from('<IIQQQQQQ', d, phoff + i * phentsize))
    def put_ph(i, v):
        struct.pack_into('<IIQQQQQQ', d, phoff + i * phentsize, *v)
    def sh(i):      # name, type, flags, addr, offset, size, link, info, align, entsize
        return list(struct.unpack_from('<IIQQQQIIQQ', d, shoff + i * shentsize))

    # --- 1. page congruence of the appended segment ---------------------------------
    cut, delta = None, 0
    for i in range(phnum):
        p = ph(i)
        if p[0] == PT_LOAD and (p[2] - p[3]) % page:
            if cut is not None:
                fail('more than one misplaced load segment')
            cut, delta = p[2], (p[3] - p[2]) % page
    if cut is not None:
        for i in range(phnum):
            p = ph(i)
            if p[2] < cut < p[2] + p[5]:
                fail('a segment straddles the moved range')
        for i in range(phnum):
            p = ph(i)
            if p[2] >= cut:
                p[2] += delta
                put_ph(i, p)
        for i in range(shnum):
            o = shoff + i * shentsize
            stype, = struct.unpack_from('<I', d, o + 4)
            soff, = struct.unpack_from('<Q', d, o + 24)
            if soff >= cut and stype != SHT_NOBITS:
                struct.pack_into('<Q', d, o + 24, soff + delta)
        if phoff >= cut:
            phoff += delta
        if shoff >= cut:
            shoff += delta
        d[cut:cut] = bytes(delta)
        struct.pack_into('<QQ', d, 0x20, phoff, shoff)

    # --- 2. program header table back into the first segment -------------------------
    first = None
    for i in range(phnum):
        p = ph(i)
        if p[0] == PT_LOAD and p[2] == 0:
            first = p
    if first is None:
        fail('no load segment starts at the beginning of the file')
    bias = first[3]                       # address minus file offset in that segment
    table_ok = first[2] <= phoff and phoff + phnum * phentsize <= first[2] + first[5]
    if not table_ok:
        names = sh(shstrndx)
        target = None
        for i in range(shnum):
            s = sh(i)
            end = d.index(b'\0', names[4] + s[0])
            if bytes(d[names[4] + s[0]:end]) == DEAD_SECTION:
                target = s
        need = phnum * phentsize
        if target is None:
            fail('no %s section to hold the program headers' % DEAD_SECTION.decode())
        new_off = (target[4] + 7) & ~7
        if new_off + need > target[4] + target[5]:
            fail('%s is too small for the program headers' % DEAD_SECTION.decode())
        if not (first[2] <= new_off and new_off + need <= first[2] + first[5]) or target[3] - target[4] != bias:
            fail('%s is not inside the first load segment' % DEAD_SECTION.decode())
        table = bytes(d[phoff:phoff + need])
        d[new_off:new_off + need] = table
        phoff = new_off
        struct.pack_into('<Q', d, 0x20, phoff)
        for i in range(phnum):
            p = ph(i)
            if p[0] == PT_PHDR:
                p[2], p[3], p[4] = new_off, new_off + bias, new_off + bias
                put_ph(i, p)

    open(dst, 'wb').write(d)

main()
