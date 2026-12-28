#!/usr/bin/env python3
"""Put screenshots side by side in a grid, with a grey gap between them and no border.

    python3 tools/sheet.py docs/screens.png 3 towers.png cells.png networks.png 5g.png starlink.png phones.png

The second argument is the number of columns. A short last row is centred. Each shot is brought to 320 x 240: a shot saved at
a whole multiple of that size is cut back to it by taking every nth pixel.
"""
import struct
import sys
import zlib

W, H, GAP, GREY = 320, 240, 9, b"\x50\x50\x50"


def load(path):
    data = open(path, "rb").read()
    i, idat = 8, b""
    while i < len(data):
        n, kind = struct.unpack(">I4s", data[i:i + 8])
        body = data[i + 8:i + 8 + n]
        if kind == b"IHDR":
            w, h, _, colour = struct.unpack(">IIBB", body[:10])
        elif kind == b"IDAT":
            idat += body
        i += 12 + n
    bpp = 3 if colour == 2 else 4
    raw, stride, rows, prev, k = zlib.decompress(idat), w * bpp, [], bytearray(w * bpp), 0
    for _ in range(h):
        f, line = raw[k], bytearray(raw[k + 1:k + 1 + stride])
        k += 1 + stride
        for x in range(stride):
            a = line[x - bpp] if x >= bpp else 0
            b = prev[x]
            c = prev[x - bpp] if x >= bpp else 0
            if f == 1:
                line[x] = (line[x] + a) & 255
            elif f == 2:
                line[x] = (line[x] + b) & 255
            elif f == 3:
                line[x] = (line[x] + (a + b) // 2) & 255
            elif f == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[x] = (line[x] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        rows.append([bytes(line[x * bpp:x * bpp + 3]) for x in range(w)])
        prev = line
    n = w // W
    if w != W * n or h != H * n:
        sys.exit(f"{path} is {w} x {h}, not a whole multiple of {W} x {H}")
    return [[rows[y * n + n // 2][x * n + n // 2] for x in range(W)] for y in range(H)]


def main():
    out, cols, shots = sys.argv[1], int(sys.argv[2]), [load(p) for p in sys.argv[3:]]
    rows_n = (len(shots) + cols - 1) // cols
    tw, th = cols * W + (cols - 1) * GAP, rows_n * H + (rows_n - 1) * GAP
    img = [[GREY] * tw for _ in range(th)]
    for n, px in enumerate(shots):
        row = n // cols
        in_row = min(cols, len(shots) - row * cols)
        ox = (cols - in_row) * (W + GAP) // 2 + n % cols * (W + GAP)
        oy = row * (H + GAP)
        for y in range(H):
            img[oy + y][ox:ox + W] = px[y]
    raw = b"".join(b"\0" + b"".join(row) for row in img)

    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))

    open(out, "wb").write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", tw, th, 8, 2, 0, 0, 0))
                          + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))
    print(f"saved {out} {tw} {th}")


if __name__ == "__main__":
    main()
