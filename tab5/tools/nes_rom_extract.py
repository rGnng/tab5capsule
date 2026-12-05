#!/usr/bin/env python3
"""
Dr. Mario (NES) ROM Asset & NSF Extractor
=========================================
Extracts 100% authentic graphics, nametables, palettes, OAM metasprites,
and an NSF music image directly from either:
  1) A standard 64 KB iNES Dr. Mario ROM (.nes: 16B header + 32KB PRG + 32KB CHR)
  2) The disassembled workspace directory (--from-analysis <root>)

Usage:
  python3 nes_rom_extract.py --rom drmario.nes --out-dir ../main
  python3 nes_rom_extract.py --from-analysis /Users/n/Downloads/drmario.1 --out-dir ../main
"""
import argparse
import os
import re
import sys

# Standard NES 2C02 64-color master palette
NES_RGB = [
    (84,84,84),(0,30,116),(8,16,144),(48,0,136),(68,0,100),(92,0,48),(84,4,0),(60,24,0),
    (32,42,0),(8,58,0),(0,64,0),(0,60,0),(0,50,60),(0,0,0),(0,0,0),(0,0,0),
    (152,150,152),(8,76,196),(48,50,236),(92,30,228),(136,20,176),(160,20,100),(152,34,32),(120,60,0),
    (84,90,0),(40,114,0),(8,124,0),(0,118,40),(0,102,120),(0,0,0),(0,0,0),(0,0,0),
    (236,238,236),(76,154,236),(120,124,236),(176,98,236),(228,84,236),(236,88,180),(236,106,100),(212,136,32),
    (160,170,0),(116,196,0),(76,208,32),(56,204,108),(56,180,204),(60,60,60),(0,0,0),(0,0,0),
    (236,238,236),(168,204,236),(188,188,236),(212,178,236),(236,174,236),(236,174,212),(236,180,176),(228,196,144),
    (204,210,120),(180,222,120),(168,226,144),(152,226,180),(160,214,228),(160,162,160),(0,0,0),(0,0,0),
]

def rgb565(r, g, b):
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)

def fmt_u8(name, data):
    lines = [f"static const uint8_t {name}[{len(data)}] = {{"]
    for i in range(0, len(data), 16):
        lines.append("    " + ", ".join(f"0x{b:02X}" for b in data[i:i+16]) + ",")
    lines.append("};")
    return "\n".join(lines)

def decode_nes_display_list(prg, start_addr, nt=None, pal=None):
    """Exact interpreter for Dr. Mario's $B6DC PPU display list stream."""
    if nt is None:
        nt = bytearray([0xFF] * 1024)
    if pal is None:
        pal = bytearray(32)

    def run(addr, depth=0):
        if depth > 8:
            return
        o = addr - 0x8000
        while 0 <= o < len(prg):
            hi = prg[o]
            if hi >= 0x80:
                return
            if hi == 0x4C:  # JSR sub-stream
                sub = prg[o+1] | (prg[o+2] << 8)
                run(sub, depth + 1)
                o += 3
                continue
            if hi == 0x60:  # RTS from sub-stream
                return
            lo = prg[o+1]
            ctrl = prg[o+2]
            o += 3
            ppu_addr = (hi << 8) | lo
            inc = 32 if (ctrl & 0x80) else 1
            rle = bool(ctrl & 0x40)
            cnt = ctrl & 0x3F
            if cnt == 0:
                cnt = 64
            if rle:
                val = prg[o]
                o += 1
                vals = [val] * cnt
            else:
                vals = prg[o:o+cnt]
                o += cnt
            for b in vals:
                if 0x2000 <= ppu_addr < 0x2400:
                    nt[ppu_addr - 0x2000] = b
                elif 0x3F00 <= ppu_addr < 0x3F20:
                    pal[ppu_addr - 0x3F00] = b
                ppu_addr = (ppu_addr + inc) & 0x3FFF

    run(start_addr)
    return bytes(nt), bytes(pal)

def chr_planar_to_packed2(chr4k):
    """Convert NES 2bpp planar 4KB CHR bank (256 tiles x 16B) to packed 2-bit-per-pixel rows (256 x 16B)."""
    out = bytearray()
    for tid in range(256):
        base = tid * 16
        for y in range(8):
            p0 = chr4k[base + y]
            p1 = chr4k[base + 8 + y]
            for gx in range(0, 8, 4):
                b = 0
                for k in range(4):
                    bit = 7 - (gx + k)
                    ci = ((p0 >> bit) & 1) | (((p1 >> bit) & 1) << 1)
                    b |= (ci << (6 - k * 2))
                out.append(b)
    return bytes(out)

def png_to_packed2(png_path):
    from PIL import Image
    im = Image.open(png_path).convert("L")
    vmap = {0: 0, 60: 1, 120: 2, 255: 3}
    step = im.width // 128
    out = bytearray()
    for tid in range(256):
        tx, ty = (tid % 16) * 8, (tid // 16) * 8
        for y in range(8):
            for x in range(0, 8, 4):
                b = (
                    (vmap[im.getpixel(((tx+x+0)*step, (ty+y)*step))] << 6) |
                    (vmap[im.getpixel(((tx+x+1)*step, (ty+y)*step))] << 4) |
                    (vmap[im.getpixel(((tx+x+2)*step, (ty+y)*step))] << 2) |
                    (vmap[im.getpixel(((tx+x+3)*step, (ty+y)*step))])
                )
                out.append(b)
    return bytes(out)

def load_prg_from_asm(asm_path):
    prg = bytearray(0x8000)
    cur_data_addr = None
    with open(asm_path) as f:
        for line in f:
            m = re.search(r";\s*([0-9A-Fa-f]{4}):\s*([0-9A-Fa-f ]+)", line)
            if m:
                addr = int(m.group(1), 16)
                for i, tok in enumerate(m.group(2).strip().split()):
                    if 0x8000 <= addr + i <= 0xFFFF:
                        prg[addr + i - 0x8000] = int(tok, 16)
                cur_data_addr = None
                continue
            m2 = re.match(r";\s*----\s*data\s*\$([0-9A-Fa-f]{4})-", line)
            if m2:
                cur_data_addr = int(m2.group(1), 16)
                continue
            m3 = re.match(r"\s*\.byte\s+(.*)", line)
            if m3 and cur_data_addr is not None:
                for tok in m3.group(1).split(","):
                    tok = tok.strip()
                    if tok.startswith("$"):
                        if 0x8000 <= cur_data_addr <= 0xFFFF:
                            prg[cur_data_addr - 0x8000] = int(tok[1:], 16)
                        cur_data_addr += 1
            elif line.strip().startswith(".word") and cur_data_addr is not None:
                for tok in line.strip()[5:].split(","):
                    tok = tok.strip()
                    if tok.startswith("$"):
                        v = int(tok[1:], 16)
                        prg[cur_data_addr - 0x8000] = v & 0xFF
                        prg[cur_data_addr + 1 - 0x8000] = v >> 8
                        cur_data_addr += 2
    return bytes(prg)

def extract_logo_from_chr3(chr3_packed):
    """Stitch the exact 180x34 Dr. MARIO title logo from CHR 4K bank 3."""
    def get_px(x, y):
        tx, ty = x // 8, y // 8
        tid = ty * 16 + tx
        lx, ly = x % 8, y % 8
        b = chr3_packed[tid * 16 + ly * 2 + (lx >> 2)]
        return (b >> (6 - ((lx & 3) * 2))) & 0x03

    W, H = 180, 34
    remap = {3: 0, 0: 1, 1: 2, 2: 3}
    grid = [[0] * W for _ in range(H)]
    for y in range(H):
        for x in range(124):
            grid[y][x] = remap[get_px(4 + x, 47 + y)]
    for y in range(33):
        for x in range(56):
            grid[y][124 + x] = remap[get_px(x, 95 + y)]
    packed = bytearray()
    for y in range(H):
        for x in range(0, W, 4):
            packed.append((grid[y][x] << 6) | (grid[y][x+1] << 4) | (grid[y][x+2] << 2) | grid[y][x+3])
    return W, H, bytes(packed)

def build_nsf(prg32k):
    """Build a standalone 16-track NSF image from Dr. Mario's 32KB PRG ROM."""
    nsf = bytearray(128 + 0x8000)
    nsf[0:5] = b"NESM\x1A"
    nsf[5] = 1
    nsf[6] = 16
    nsf[7] = 1
    nsf[8:10]  = (0x8000).to_bytes(2, "little")  # load
    nsf[10:12] = (0xFF80).to_bytes(2, "little")  # init stub
    nsf[12:14] = (0xD470).to_bytes(2, "little")  # play
    nsf[14:23] = b"Dr. Mario"
    nsf[46:61] = b"Hirokazu Tanaka"
    nsf[78:91] = b"1990 Nintendo"
    nsf[110:112] = (16666).to_bytes(2, "little")
    nsf[128:] = prg32k
    # INIT stub at $FF80: pha; jsr $D2BF; pla; clc; adc #1; sta $06F5; rts
    stub = bytes([0x48, 0x20, 0xBF, 0xD2, 0x68, 0x18, 0x69, 0x01, 0x8D, 0xF5, 0x06, 0x60])
    nsf[128 + 0x7F80 : 128 + 0x7F80 + len(stub)] = stub
    return bytes(nsf)

def main():
    ap = argparse.ArgumentParser(description="Extract Dr. Mario NES ROM assets & NSF")
    ap.add_argument("--rom", help="Path to 64 KB iNES Dr. Mario ROM (.nes)")
    ap.add_argument("--from-analysis", help="Path to disassembled drmario workspace")
    ap.add_argument("--out-dir", required=True, help="Output directory for C++ headers & drmario.nsf")
    args = ap.parse_args()

    if args.rom:
        raw = open(args.rom, "rb").read()
        if raw[:4] != b"NES\x1a" or len(raw) < 16 + 0x8000 + 0x8000:
            sys.exit("Invalid iNES Dr. Mario ROM (expected 64KB iNES with 32KB PRG + 32KB CHR)")
        prg = raw[16 : 16 + 0x8000]
        chr_rom = raw[16 + 0x8000 : 16 + 0x10000]
        chr0 = chr_planar_to_packed2(chr_rom[0*4096 : 1*4096])
        chr2 = chr_planar_to_packed2(chr_rom[2*4096 : 3*4096])
        chr3 = chr_planar_to_packed2(chr_rom[3*4096 : 4*4096])
        chr5 = chr_planar_to_packed2(chr_rom[5*4096 : 6*4096])
        chr6 = chr_planar_to_packed2(chr_rom[6*4096 : 7*4096])
        chr7 = chr_planar_to_packed2(chr_rom[7*4096 : 8*4096])
    elif args.from_analysis:
        root = args.from_analysis
        prg = load_prg_from_asm(os.path.join(root, "nes/nes_drmario.asm"))
        chr0 = png_to_packed2(os.path.join(root, "nes/chr/chr_4kbank0.png"))
        chr2 = png_to_packed2(os.path.join(root, "nes/chr/chr_4kbank2.png"))
        chr3 = png_to_packed2(os.path.join(root, "nes/chr/chr_4kbank3.png"))
        chr5 = png_to_packed2(os.path.join(root, "nes/chr/chr_4kbank5.png"))
        chr6 = png_to_packed2(os.path.join(root, "nes/chr/chr_4kbank6.png"))
        chr7 = png_to_packed2(os.path.join(root, "nes/chr/chr_4kbank7.png"))
    else:
        sys.exit("Specify either --rom <drmario.nes> or --from-analysis <dir>")

    assert prg[0xFFE8-0x8000 : 0xFFF0-0x8000] == b"DR.MARIO", "ROM signature mismatch at $FFE8!"
    os.makedirs(args.out_dir, exist_ok=True)

    # Decode ALL 4 screen nametables & palettes directly from PRG display lists!
    nt_title, _      = decode_nes_display_list(prg, 0xB936)
    nt_opt_2p, _     = decode_nes_display_list(prg, 0xBD97)
    nt_opt,   _      = decode_nes_display_list(prg, 0xA284, nt=bytearray(nt_opt_2p)) # 1P hides P2 row
    nt_1p,    _      = decode_nes_display_list(prg, 0xC1B2)
    nt_2p,    _      = decode_nes_display_list(prg, 0xC613)
    nt_cutscene, _   = decode_nes_display_list(prg, 0xCA74)
    _, pal_title     = decode_nes_display_list(prg, 0xA5A9)
    _, pal_opt       = decode_nes_display_list(prg, 0xA5CD)
    _, pal_1p        = decode_nes_display_list(prg, 0xA585)
    _, pal_cut_day   = decode_nes_display_list(prg, 0xA615)
    _, pal_cut_night = decode_nes_display_list(prg, 0xA639)
    _, pal_cut_end   = decode_nes_display_list(prg, 0xA695)
    # Exact Options Screen attribute tables for active row 0 (Level), 1 (Speed), 2 (Music)
    nt_r0, _ = decode_nes_display_list(prg, 0xA2D2, nt=bytearray(nt_opt_2p))
    nt_r1, _ = decode_nes_display_list(prg, 0xA319, nt=bytearray(nt_opt_2p))
    nt_r2, _ = decode_nes_display_list(prg, 0xA360, nt=bytearray(nt_opt_2p))
    attr_opt_r0 = nt_r0[960:1024]
    attr_opt_r1 = nt_r1[960:1024]
    attr_opt_r2 = nt_r2[960:1024]

    # Write standalone PRG & NSF for the music converter
    open(os.path.join(args.out_dir, "drmario_prg.bin"), "wb").write(prg)
    open(os.path.join(args.out_dir, "drmario.nsf"), "wb").write(build_nsf(prg))

    # Write nes_logo_data.h
    lw, lh, ldata = extract_logo_from_chr3(chr3)
    with open(os.path.join(args.out_dir, "nes_logo_data.h"), "w") as f:
        f.write("#pragma once\n#include <stdint.h>\n\n")
        f.write(f"static constexpr int NES_LOGO_W = {lw};\n")
        f.write(f"static constexpr int NES_LOGO_H = {lh};\n")
        f.write(fmt_u8("NES_LOGO_DATA", ldata) + "\n")

    # Write nes_rom_assets.h
    def r16(addr):
        o = addr - 0x8000
        return prg[o] | (prg[o+1] << 8)

    ms_ids = [8, 9, 10, 11, 12, 19, 20, 21, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51,
              52, 53, 54, 55, 56, 57, 58, 59, 60, 61, 62, 63, 64, 65, 66, 67, 68, 69, 70, 71, 72, 73, 74]
    parts = [
        "#pragma once",
        "#include <stdint.h>",
        "",
        "// Generated by nes_rom_extract.py — 100% authentic Dr. Mario NES ROM assets",
        "static const uint16_t NES_MASTER_PAL[64] = {",
    ]
    for i in range(0, 64, 8):
        parts.append("    " + ", ".join(f"0x{rgb565(*NES_RGB[j]):04X}" for j in range(i, i+8)) + ",")
    parts += ["};", "", fmt_u8("NES_PAL_1P", pal_1p), ""]

    parts += [
        fmt_u8("NES_PAL_TITLE_BG", pal_title[:16]), "",
        fmt_u8("NES_PAL_OPT_BG", pal_opt[:16]), "",
        fmt_u8("NES_PAL_CUT_DAY", pal_cut_day), "",
        fmt_u8("NES_PAL_CUT_NIGHT", pal_cut_night), "",
        fmt_u8("NES_PAL_CUT_END", pal_cut_end), "",
        fmt_u8("NES_ATTR_OPT_R0", attr_opt_r0), "",
        fmt_u8("NES_ATTR_OPT_R1", attr_opt_r1), "",
        fmt_u8("NES_ATTR_OPT_R2", attr_opt_r2), "",
        fmt_u8("NES_CHR_BANK0", chr0), "",
        fmt_u8("NES_CHR_BANK2", chr2), "",
        fmt_u8("NES_CHR_BANK3", chr3), "",
        fmt_u8("NES_CHR_BANK5", chr5), "",
        fmt_u8("NES_CHR_BANK6", chr6), "",
        fmt_u8("NES_CHR_BANK7", chr7), "",
        fmt_u8("NES_NT_TITLE", nt_title), "",
        fmt_u8("NES_NT_1P", nt_1p), "",
        fmt_u8("NES_NT_2P", nt_2p), "",
        fmt_u8("NES_NT_OPT", nt_opt), "",
        fmt_u8("NES_NT_OPT_2P", nt_opt_2p), "",
        fmt_u8("NES_NT_CUTSCENE", nt_cutscene), "",
        "struct NesOamEntry { int8_t dx, dy; uint8_t tile, attr; };",
        "struct NesMetasprite { const NesOamEntry* entries; uint8_t count; };",
        "",
    ]
    for mid in ms_ids:
        o = r16(0xA8DC + mid * 2) - 0x8000
        entries = []
        while o < len(prg) and prg[o] != 0x80:
            dy = prg[o] if prg[o] < 128 else prg[o] - 256
            tid, attr = prg[o+1], prg[o+2]
            dx = prg[o+3] if prg[o+3] < 128 else prg[o+3] - 256
            entries.append((dx, dy, tid, attr))
            o += 4
        parts.append(f"static const NesOamEntry NES_MS_{mid}_DATA[{len(entries)}] = {{")
        for dx, dy, tid, attr in entries:
            parts.append(f"    {{ {dx:3d}, {dy:3d}, 0x{tid:02X}, 0x{attr:02X} }},")
        parts.append("};")
        parts.append(f"static constexpr NesMetasprite NES_MS_{mid} = {{ NES_MS_{mid}_DATA, {len(entries)} }};")
        parts.append("")

    with open(os.path.join(args.out_dir, "nes_rom_assets.h"), "w") as f:
        f.write("\n".join(parts) + "\n")

    print(f"OK! Extracted nes_rom_assets.h, nes_logo_data.h, drmario_prg.bin, drmario.nsf -> {args.out_dir}")

if __name__ == "__main__":
    main()
