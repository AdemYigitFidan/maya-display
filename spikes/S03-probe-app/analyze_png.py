#!/usr/bin/env python3
"""S03 spike: analyze tablet screencaps (stdlib only).

usage:
  analyze_png.py color <screencap.png>   # 4 vertical bars Y=16,235,0,255 -> mean RGB per bar
  analyze_png.py crop  <screencap.png>   # 2px red outer ring, 2px green inner ring, black inside
"""
import struct
import sys
import zlib


def read_png(path):
    data = open(path, "rb").read()
    assert data[:8] == b"\x89PNG\r\n\x1a\n", "not a PNG"
    pos, idat, w = 8, b"", None
    while pos < len(data):
        n, typ = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + n]
        pos += 12 + n
        if typ == b"IHDR":
            w, h, depth, ctype = struct.unpack(">IIBB", body[:10])
            assert depth == 8 and ctype in (2, 6), f"unsupported PNG depth={depth} ctype={ctype}"
            bpp = 3 if ctype == 2 else 4
        elif typ == b"IDAT":
            idat += body
        elif typ == b"IEND":
            break
    raw = zlib.decompress(idat)
    stride = w * bpp
    rows, prev = [], bytearray(stride)
    for y in range(h):
        f = raw[y * (stride + 1)]
        line = bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for x in range(stride):
            a = line[x - bpp] if x >= bpp else 0
            b = prev[x]
            c = prev[x - bpp] if x >= bpp else 0
            if f == 1:
                line[x] = (line[x] + a) & 255
            elif f == 2:
                line[x] = (line[x] + b) & 255
            elif f == 3:
                line[x] = (line[x] + ((a + b) >> 1)) & 255
            elif f == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[x] = (line[x] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        rows.append(bytes(line))
        prev = line
    return w, h, bpp, rows


def px(img, x, y):
    w, h, bpp, rows = img
    o = x * bpp
    return tuple(rows[y][o:o + 3])


def landscape(img):
    """Return accessor (x,y)->rgb in landscape orientation and (W,H)."""
    w, h = img[0], img[1]
    if w >= h:
        return (lambda x, y: px(img, x, y)), w, h
    return (lambda x, y: px(img, y, h - 1 - x)), h, w   # rotate 90° (portrait capture)


def mean_rgb(get, x0, x1, y0, y1, step=7):
    acc, n = [0, 0, 0], 0
    for y in range(y0, y1, step):
        for x in range(x0, x1, step):
            r, g, b = get(x, y)
            acc[0] += r; acc[1] += g; acc[2] += b; n += 1
    return tuple(round(v / n, 1) for v in acc)


def color(path):
    get, W, H = landscape(read_png(path))
    print(f"{path}: {W}x{H}")
    for i, yval in enumerate((16, 235, 0, 255)):
        x0, x1 = W * i // 4 + W // 16, W * (i + 1) // 4 - W // 16
        print(f"  bar{i} (encoded Y={yval:3d}): mean RGB = {mean_rgb(get, x0, x1, H // 4, 3 * H // 4)}")


def classify(rgb):
    r, g, b = rgb
    if r > 150 and g < 100 and b < 100:
        return "R"
    if g > 150 and r < 120 and b < 120:
        return "G"
    if r < 40 and g < 40 and b < 40:
        return "K"
    return "?"


def crop(path):
    get, W, H = landscape(read_png(path))
    print(f"{path}: {W}x{H}")
    probes = {
        "left": [(d, H // 2) for d in range(6)],
        "right": [(W - 1 - d, H // 2) for d in range(6)],
        "top": [(W // 2, d) for d in range(6)],
        "bottom": [(W // 2, H - 1 - d) for d in range(6)],
    }
    ok = True
    for side, pts in probes.items():
        seq = "".join(classify(get(x, y)) for x, y in pts)
        good = seq[:2] == "RR" and seq[2:4] == "GG" and seq[4:] == "KK"
        ok &= good
        print(f"  {side:6s} edge->in: {seq}  {'OK' if good else 'MISMATCH'}  raw={[get(x, y) for x, y in pts[:5]]}")
    print("  RESULT:", "PASS (rings exactly at panel edges)" if ok else "CHECK (see raw; scaling may blur 2px rings)")


if __name__ == "__main__":
    {"color": color, "crop": crop}[sys.argv[1]](sys.argv[2])
