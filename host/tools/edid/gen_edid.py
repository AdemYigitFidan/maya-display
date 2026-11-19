#!/usr/bin/env python3
"""EDID generator for the Maya tablet virtual monitor (karar.md K-02).

Produces a 256-byte EDID 1.4 blob: base block (2 DTDs, range limits, name)
plus one CTA-861 extension block (2 more DTDs).
"""
from __future__ import annotations

import argparse
from dataclasses import dataclass

SIZE_MM = (274, 171)
NAME = "MAYA-IDEATAB"
MANUFACTURER = "MMR"  # unassigned PNP ID (checked against /usr/share/hwdata/pnp.ids)
PRODUCT_CODE = 0x0001
WEEK, YEAR = 47, 2026


@dataclass(frozen=True)
class Mode:
    pclk_khz: int
    h_active: int
    h_sync_start: int
    h_sync_end: int
    h_total: int
    v_active: int
    v_sync_start: int
    v_sync_end: int
    v_total: int
    hsync_pos: bool = True
    vsync_pos: bool = False


MODES: tuple[Mode, ...] = (
    Mode(352250, 2944, 2992, 3024, 3104, 1840, 1843, 1849, 1893),
    Mode(201500, 2208, 2256, 2288, 2368, 1380, 1383, 1389, 1420),
    Mode(160000, 1960, 2008, 2040, 2120, 1224, 1227, 1237, 1259),
    Mode(92500, 1472, 1520, 1552, 1632, 920, 923, 929, 947),
)


def _checksum_fix(block: bytearray) -> bytes:
    block[127] = (-sum(block[:127])) % 256
    return bytes(block)


def build_dtd(mode: Mode, size_mm: tuple[int, int]) -> bytes:
    """18-byte Detailed Timing Descriptor (VESA E-EDID 1.4 table 3.21)."""
    h_blank = mode.h_total - mode.h_active
    v_blank = mode.v_total - mode.v_active
    h_fp = mode.h_sync_start - mode.h_active
    h_sw = mode.h_sync_end - mode.h_sync_start
    v_fp = mode.v_sync_start - mode.v_active
    v_sw = mode.v_sync_end - mode.v_sync_start
    w_mm, h_mm = size_mm
    pclk = mode.pclk_khz // 10
    if mode.pclk_khz % 10 or not 0 < pclk <= 0xFFFF:
        raise ValueError("pixel clock must be a multiple of 10 kHz, <= 655.35 MHz")
    if min(h_blank, v_blank, h_fp, h_sw, v_fp, v_sw) < 0:
        raise ValueError("inconsistent timings")
    if max(mode.h_active, h_blank) > 0xFFF or max(mode.v_active, v_blank) > 0xFFF:
        raise ValueError("active/blank exceeds 12 bits")
    if h_fp > 0x3FF or h_sw > 0x3FF or v_fp > 0x3F or v_sw > 0x3F:
        raise ValueError("porch/sync exceeds field width")
    if max(w_mm, h_mm) > 0xFFF:
        raise ValueError("image size exceeds 12 bits")
    d = bytearray(18)
    d[0:2] = pclk.to_bytes(2, "little")
    d[2] = mode.h_active & 0xFF
    d[3] = h_blank & 0xFF
    d[4] = ((mode.h_active >> 8) << 4) | (h_blank >> 8)
    d[5] = mode.v_active & 0xFF
    d[6] = v_blank & 0xFF
    d[7] = ((mode.v_active >> 8) << 4) | (v_blank >> 8)
    d[8] = h_fp & 0xFF
    d[9] = h_sw & 0xFF
    d[10] = ((v_fp & 0x0F) << 4) | (v_sw & 0x0F)
    d[11] = ((h_fp >> 8) << 6) | ((h_sw >> 8) << 4) | ((v_fp >> 4) << 2) | (v_sw >> 4)
    d[12] = w_mm & 0xFF
    d[13] = h_mm & 0xFF
    d[14] = ((w_mm >> 8) << 4) | (h_mm >> 8)
    d[15] = 0  # horizontal border
    d[16] = 0  # vertical border
    d[17] = 0x18 | (int(mode.vsync_pos) << 2) | (int(mode.hsync_pos) << 1)
    return bytes(d)


def _manufacturer_id(code: str) -> bytes:
    v = 0
    for ch in code:
        v = (v << 5) | (ord(ch) - ord("A") + 1)
    return v.to_bytes(2, "big")


def _chromaticity() -> bytes:
    """sRGB primaries and D65 white point, 10-bit encoded (bytes 25..34)."""
    pts = [0.640, 0.330, 0.300, 0.600, 0.150, 0.060, 0.3127, 0.3290]
    v = [round(p * 1024) for p in pts]  # Rx Ry Gx Gy Bx By Wx Wy
    low = bytearray(2)
    low[0] = (v[0] & 3) << 6 | (v[1] & 3) << 4 | (v[2] & 3) << 2 | (v[3] & 3)
    low[1] = (v[4] & 3) << 6 | (v[5] & 3) << 4 | (v[6] & 3) << 2 | (v[7] & 3)
    return bytes(low) + bytes(x >> 2 for x in v)


def _text_descriptor(tag: int, text: str) -> bytes:
    payload = (text.encode("ascii") + b"\n").ljust(13, b" ")
    if len(payload) > 13:
        raise ValueError("text too long")
    return b"\x00\x00\x00" + bytes([tag, 0]) + payload


def _range_limits() -> bytes:
    d = bytearray(18)
    d[3] = 0xFD
    d[5], d[6] = 56, 61          # vertical Hz
    d[7], d[8] = 30, 120         # horizontal kHz (30: covers mandatory 640x480@60 at 31.5 kHz)
    d[9] = 36                    # max pixel clock, 10 MHz units
    d[10] = 0x01                 # range limits only
    d[11] = 0x0A
    d[12:18] = b"\x20" * 6
    return bytes(d)


def build_base_block(modes, name: str, size_mm: tuple[int, int]) -> bytes:
    if len(modes) != 2:
        raise ValueError("base block carries exactly two DTDs")
    b = bytearray(128)
    b[0:8] = bytes([0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0])
    b[8:10] = _manufacturer_id(MANUFACTURER)
    b[10:12] = PRODUCT_CODE.to_bytes(2, "little")
    b[12:16] = bytes(4)          # serial
    b[16] = WEEK
    b[17] = YEAR - 1990
    b[18], b[19] = 1, 4          # EDID 1.4
    b[20] = 0xA5                 # digital, 8 bpc, DisplayPort
    b[21] = round(size_mm[0] / 10)
    b[22] = round(size_mm[1] / 10)
    b[23] = 0x78                 # gamma 2.2
    b[24] = 0x06                 # sRGB default, preferred timing is native
    b[25:35] = _chromaticity()
    # Established timings: only 640x480@60 (byte 35 bit 5), required by CTA-861 (VIC 1).
    b[35:38] = bytes([0x20, 0x00, 0x00])
    for i in range(8):           # standard timings unused
        b[38 + 2 * i: 40 + 2 * i] = b"\x01\x01"
    b[54:72] = build_dtd(modes[0], size_mm)
    b[72:90] = build_dtd(modes[1], size_mm)
    b[90:108] = _range_limits()
    b[108:126] = _text_descriptor(0xFC, name)
    b[126] = 1                   # one extension block
    return _checksum_fix(b)


def build_cta_block(modes, size_mm: tuple[int, int]) -> bytes:
    if len(modes) > 6:
        raise ValueError("too many DTDs for CTA block")
    c = bytearray(128)
    c[0] = 0x02
    c[1] = 3
    # Data block collection: Video Capability Data Block (extended tag 0x00).
    # 0x4A = QS=1 (RGB quantization selectable), S_IT=10 and S_CE=10 (always underscanned).
    vcdb = bytes([(7 << 5) | 2, 0x00, 0x4A])
    c[4:4 + len(vcdb)] = vcdb
    off = 4 + len(vcdb)
    c[2] = off                   # DTDs start right after the data blocks
    c[3] = 0x80                  # IT formats underscanned by default, no native DTD count
    for m in modes:
        c[off:off + 18] = build_dtd(m, size_mm)
        off += 18
    return _checksum_fix(c)


def build_edid() -> bytes:
    return (build_base_block(MODES[:2], NAME, SIZE_MM)
            + build_cta_block(MODES[2:], SIZE_MM))


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("-o", "--output", required=True, help="output .bin path")
    args = ap.parse_args()
    with open(args.output, "wb") as f:
        f.write(build_edid())


if __name__ == "__main__":
    main()
