#!/usr/bin/env python3
"""Rebuilds PuzzleLeagueTrainers.inc from PuzzleLeagueTrainers.s.

    python3 make_table.py <path to the US ROM (.z64)>

Needs binutils for MIPS (mips-linux-gnu-as/ld/objcopy/nm). The ROM is only
read to check each patched instruction and to compute the hash of the stock
words; none of its bytes go into the output.
"""
import os
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
NAME = "PuzzleLeagueTrainers"
ROM_BASE, RAM_BASE = 0x1050, 0x80000450  # the game's main segment


def main():
    rom = open(sys.argv[1], "rb").read()
    work = tempfile.mkdtemp()
    obj, elf, binf = (os.path.join(work, NAME + e) for e in (".o", ".elf", ".bin"))
    run = lambda *a: subprocess.check_call(list(a))
    run("mips-linux-gnu-as", "-EB", "-march=vr4300", "-mabi=32", "-mno-shared", "-non_shared", "-G0", "-O1",
        os.path.join(HERE, NAME + ".s"), "-o", obj)
    run("mips-linux-gnu-ld", "-EB", "-T", os.path.join(HERE, NAME + ".ld"), obj, "-o", elf)
    run("mips-linux-gnu-objcopy", "-O", "binary", "-j", ".text", elf, binf)
    flipf = os.path.join(work, NAME + ".flip.bin")
    run("mips-linux-gnu-objcopy", "-O", "binary", "-j", ".flip", elf, flipf)
    syms = {}
    for line in subprocess.check_output(["mips-linux-gnu-nm", elf]).decode().splitlines():
        part = line.split()
        if len(part) == 3:
            syms[part[2]] = int(part[0], 16)
    code = open(binf, "rb").read()
    assert len(code) % 4 == 0 and syms["_end"] <= 0x800C93FC, "routine no longer fits its block"
    flip = open(flipf, "rb").read()
    # second block: the two "ShowWinner: Internal error" strings, 0x800C5030-0x800C50A3
    assert len(flip) % 4 == 0 and syms["stubF"] == 0x800C5030 and syms["_flipend"] <= 0x800C50A4

    stock = lambda a: struct.unpack(">I", rom[a - RAM_BASE + ROM_BASE:a - RAM_BASE + ROM_BASE + 4])[0]
    words = []  # (address, new word)
    hi = lambda a: ((a + 0x8000) >> 16) & 0xFFFF
    lo = lambda a: a & 0xFFFF

    def imm(address, new_imm, expect):
        assert stock(address) == expect, hex(address)
        words.append((address, (expect & 0xFFFF0000) | new_imm))

    def jal(address, target, was):
        assert stock(address) == 0x0C000000 | ((was >> 2) & 0x3FFFFFF), hex(address)
        words.append((address, 0x0C000000 | ((target >> 2) & 0x3FFFFFF)))

    eff, tbl = syms["eff"], syms["tbl"]
    jal(0x800133A4, syms["stubA"], 0x80012A64)   # trainer screen: per-player input
    jal(0x800122C8, syms["stubB0"], 0x80027E80)  # trainer screen: show name, P1
    jal(0x80012374, syms["stubB1"], 0x80027E80)  # ... P2
    jal(0x80012328, syms["stubC0"], 0x80029244)  # trainer screen: name colour, P1
    jal(0x800123B0, syms["stubC1"], 0x80029244)  # ... P2
    imm(0x80012B48, hi(eff), 0x3C04800B)         # trainer screen: voice on confirm
    imm(0x80012B50, lo(eff), 0x84845A10)
    imm(0x800140E4, hi(tbl), 0x3C13800B)         # Pokemon screen: whose pictures and names
    imm(0x800140E8, lo(tbl), 0x26735A10)
    imm(0x800140C8, 0x6874, 0x26D65B54)          # Pokemon screen: the 17-trainer picture table
    imm(0x800144A8, hi(eff), 0x3C04800B)         # Pokemon screen: voice on confirm, P1
    imm(0x800144AC, lo(eff), 0x84845A10)
    imm(0x80014690, hi(eff + 2), 0x3C04800B)     # ... P2
    imm(0x80014694, lo(eff + 2), 0x84845A12)
    def word(address, new, expect):
        assert stock(address) == expect, hex(address)
        words.append((address, new))

    call = lambda target: 0x0C000000 | ((target >> 2) & 0x3FFFFFF)
    word(0x80018980, call(syms["stubW"]), 0x3C03800B)  # match setup: trainer of P1, and the stage
    word(0x80018984, 0, 0x84635A10)
    word(0x80018978, 0x08000000 | ((syms["stubN"] >> 2) & 0x3FFFFFF), 0x0800627F)  # the game's own stage-16 match
    li_v1_16 = 0x24030010
    word(0x8003AAB4, call(syms["stubS"]), 0x3C03801A)  # end of a round: which flow
    word(0x8003AAB8, li_v1_16, 0x8C63CF98)
    word(0x8001BEDC, call(syms["stubS"]), 0x3C03801A)  # back to the menus: how far
    word(0x8001BEE0, 0, 0x8C63CF98)
    word(0x8001BEE4, li_v1_16, 0x24020010)
    word(0x80041F64, call(syms["stubS"]), 0x3C02801A)  # winner screen: which kind
    word(0x80041F68, 0, 0x8C42CF98)
    word(0x80041138, call(syms["stubV"]), 0x00071943)  # winner screen: whose picture and name
    word(0x8004113C, 0x00071943, 0x00628023)
    word(0x800140CC, call(syms["stubS"]), 0x3C02801A)  # Pokemon screen between rounds: backdrop
    word(0x800140D0, 0, 0x8C42CF98)
    imm(0x80018998, hi(eff + 2), 0x3C03800B)     # ... P2
    imm(0x8001899C, lo(eff + 2), 0x84635A12)
    # The game's 2P name table misspells one picture file ("noqutext.bif")
    assert stock(0x800C3910) == struct.unpack(">I", b"noqu")[0]
    words.append((0x800C3910, struct.unpack(">I", b"niqu")[0]))
    jal(0x80048778, syms["stubF"], 0x8009B680)   # stage backdrop set up: mirror for trainer 16 on the left
    for i in range(0, len(flip), 4):
        words.append((syms["stubF"] + i, struct.unpack(">I", flip[i:i + 4])[0]))
    for i in range(0, len(code), 4):
        words.append((syms["_start"] + i, struct.unpack(">I", code[i:i + 4])[0]))

    h = 0xCBF29CE484222325
    for address, _ in words:
        for byte in struct.pack(">I", stock(address)):
            h = ((h ^ byte) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    with open(os.path.join(HERE, NAME + ".inc"), "w") as out:
        out.write("// Generated by make_table.py from %s.s; do not edit.\n" % NAME)
        out.write("// {address, new word}; the first entry is the one Apply() looks at first.\n")
        out.write("static const uint64_t %sStockHash = 0x%016XULL;\n" % (NAME, h))
        out.write("static const NetplayRamPatch::Word %sWords[] = {\n" % NAME)
        for address, value in words:
            out.write("    {0x%08X, 0x%08X},\n" % (address, value))
        out.write("};\n")
    print("%d words, stock hash %016X" % (len(words), h))


if __name__ == "__main__":
    main()
