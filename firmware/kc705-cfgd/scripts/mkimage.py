#!/usr/bin/env python3
"""Pack kc705_cfgd.elf into the flash image read by boot/bootloader.c (see the header comment there).

    python3 scripts/mkimage.py build/kc705_cfgd.elf build/kc705_cfgd_flash.bin
"""
import struct, sys, zlib

MAGIC, VERSION, MAX_SEG = 0x3530374B, 1, 16


def load_segments(path):
    d = open(path, "rb").read()
    if d[:4] != b"\x7fELF" or d[4] != 1:
        sys.exit("not a 32-bit ELF")
    end = "<" if d[5] == 1 else ">"
    (e_entry, e_phoff, e_phentsize, e_phnum) = (struct.unpack_from(end + "I", d, 24)[0], struct.unpack_from(end + "I", d, 28)[0],
                                                struct.unpack_from(end + "H", d, 42)[0], struct.unpack_from(end + "H", d, 44)[0])
    segs = []
    for i in range(e_phnum):
        p_type, p_off, p_vaddr, p_paddr, p_filesz, p_memsz, _, _ = struct.unpack_from(end + "8I", d, e_phoff + i * e_phentsize)
        if p_type != 1 or p_memsz == 0:  # PT_LOAD only
            continue
        data = d[p_off:p_off + p_filesz]
        if data:
            segs.append((p_paddr, data))
        if p_memsz > p_filesz:
            segs.append((p_paddr + p_filesz, p_memsz - p_filesz))  # zero fill
    return e_entry, segs


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    entry, segs = load_segments(sys.argv[1])
    # the bootloader runs from LMB above the vectors (0x0-0x4f): the firmware may only touch the vectors there
    for addr, data in segs:
        n = data if isinstance(data, int) else len(data)
        if addr < 0x80000000 and addr + n > 0x50:
            sys.exit(f"segment 0x{addr:08x}+{n} overlaps the bootloader in LMB")
    # DDR3 segments first: the bootloader checks DDR3 with the first segment's address
    segs.sort(key=lambda s: s[0] < 0x80000000)
    if not segs or len(segs) > MAX_SEG:
        sys.exit(f"{len(segs)} segments (1..{MAX_SEG} allowed)")
    off = 32 + 12 * len(segs)
    table, blobs, crc, total = [], [], 0, 0
    for addr, data in segs:
        if isinstance(data, int):
            table.append((addr, data, 0))
            continue
        off = (off + 3) & ~3
        table.append((addr, len(data), off))
        pad = (-len(data)) % 4
        blobs.append((off, data + b"\0" * pad))
        crc = zlib.crc32(data, crc)
        total += len(data)
        off += len(data) + pad
    img = bytearray(off)
    struct.pack_into("<8I", img, 0, MAGIC, VERSION, entry, len(table), crc & 0xFFFFFFFF, total, 0, 0)
    for i, t in enumerate(table):
        struct.pack_into("<3I", img, 32 + 12 * i, *t)
    for o, b in blobs:
        img[o:o + len(b)] = b
    open(sys.argv[2], "wb").write(img)
    # also an S-record copy at address 0 (for tools that take SREC data files, e.g. write_cfgmem -loaddata)
    with open(sys.argv[2].rsplit(".", 1)[0] + ".srec", "w") as f:
        def rec(t, addr, data):
            body = bytes([len(data) + 5]) + addr.to_bytes(4, "big") + data
            f.write(f"S{t}" + body.hex().upper() + f"{(~sum(body)) & 0xFF:02X}\n")
        for o in range(0, len(img), 32):
            rec(3, o, bytes(img[o:o + 32]))
        rec(7, 0, b"")
    for a, n, o in table:
        print(f"  segment 0x{a:08x} {n:8d} bytes {'zero fill' if o == 0 else f'at +0x{o:x}'}")
    print(f"{sys.argv[2]}: {len(img)} bytes, entry 0x{entry:08x}, crc 0x{crc & 0xFFFFFFFF:08x}")


if __name__ == "__main__":
    main()
