#!/usr/bin/env python3
"""Convert the PAM images `slopde --render-*` writes into PNG, with only the stdlib.
usage: pam2png.py in.pam out.png"""
import struct, sys, zlib


def read_pam(path):
    with open(path, "rb") as f:
        data = f.read()
    end = data.index(b"ENDHDR\n") + len(b"ENDHDR\n")
    hdr = dict(line.split(" ", 1) for line in data[:end].decode().splitlines()[1:-1])
    w, h, depth = int(hdr["WIDTH"]), int(hdr["HEIGHT"]), int(hdr["DEPTH"])
    return w, h, depth, data[end:end + w * h * depth]


def write_png(path, w, h, depth, px):
    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body) & 0xffffffff)
    stride = w * depth
    raw = b"".join(b"\0" + px[y * stride:(y + 1) * stride] for y in range(h))
    colour = 6 if depth == 4 else 2
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n")
        f.write(chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, colour, 0, 0, 0)))
        f.write(chunk(b"IDAT", zlib.compress(raw, 9)))
        f.write(chunk(b"IEND", b""))


if __name__ == "__main__":
    write_png(sys.argv[2], *read_pam(sys.argv[1]))
