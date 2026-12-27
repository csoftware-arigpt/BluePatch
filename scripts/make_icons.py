#!/usr/bin/env python3
"""Generate the 144x144 RGBA BluePatch app icon (no external deps)."""
import math, struct, zlib

W = H = 144


def write_png(path, px):
    raw = bytearray()
    for y in range(H):
        raw.append(0)
        raw.extend(px[y * W * 4:(y + 1) * W * 4])

    def chunk(tag, data):
        c = struct.pack(">I", len(data)) + tag + data
        return c + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", W, H, 8, 6, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(bytes(raw), 9))
    png += chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(png)


class Canvas:
    def __init__(self):
        self.px = bytearray(W * H * 4)

    def blend(self, x, y, r, g, b, a=1.0):
        if x < 0 or y < 0 or x >= W or y >= H or a <= 0:
            return
        i = (y * W + x) * 4
        sa = max(0.0, min(1.0, a))
        da = self.px[i + 3] / 255.0
        oa = sa + da * (1 - sa)
        if oa <= 0:
            return
        for k, c in enumerate((r, g, b)):
            dc = self.px[i + k] / 255.0
            self.px[i + k] = int(round((c * sa + dc * da * (1 - sa)) / oa * 255))
        self.px[i + 3] = int(round(oa * 255))

    def disc(self, cx, cy, rad, c1, c2, alpha=1.0):
        for y in range(H):
            for x in range(W):
                d = math.hypot(x + 0.5 - cx, y + 0.5 - cy)
                cov = rad - d + 0.5
                if cov <= 0:
                    continue
                t = max(0.0, min(1.0, ((x - cx) / rad + (y - cy) / rad + 2.0) / 4.0))
                col = [c1[k] + (c2[k] - c1[k]) * t for k in range(3)]
                self.blend(x, y, col[0], col[1], col[2], min(1.0, cov) * alpha)

    def ring(self, cx, cy, rad, width, c, alpha=1.0):
        for y in range(H):
            for x in range(W):
                d = math.hypot(x + 0.5 - cx, y + 0.5 - cy)
                cov = min(rad + 0.5 - d, d - (rad - width) + 0.5)
                if cov <= 0:
                    continue
                self.blend(x, y, c[0], c[1], c[2], min(1.0, cov) * alpha)

    def rect(self, x0, y0, x1, y1, c, alpha=1.0, radius=0.0):
        for y in range(max(0, int(y0)), min(H, int(y1))):
            for x in range(max(0, int(x0)), min(W, int(x1))):
                fx, fy = x + 0.5, y + 0.5
                if radius > 0:
                    dx = max(x0 + radius - fx, 0, fx - (x1 - radius))
                    dy = max(y0 + radius - fy, 0, fy - (y1 - radius))
                    cov = radius - math.hypot(dx, dy) + 0.5
                    if cov <= 0:
                        continue
                    a = min(1.0, cov) * alpha
                else:
                    a = alpha
                self.blend(x, y, c[0], c[1], c[2], a)

    def line(self, ax, ay, bx, by, c, width=5.0, alpha=1.0):
        length = math.hypot(bx - ax, by - ay)
        steps = max(1, int(length * 2))
        for i in range(steps + 1):
            t = i / steps
            x = ax + (bx - ax) * t
            y = ay + (by - ay) * t
            self.rect(x - width / 2, y - width / 2, x + width / 2, y + width / 2,
                      c, alpha, radius=width / 2)


def make_bluepatch(path):
    cv = Canvas()
    # dark blue disc with a cyan rim
    cv.disc(72, 72, 70, (0.03, 0.07, 0.14), (0.05, 0.22, 0.34))
    cv.ring(72, 72, 67, 3.5, (0.29, 0.85, 1.0))
    # Bluetooth rune
    w = (0.94, 0.98, 1.0)
    cv.line(72, 30, 72, 112, w, 7.0)
    cv.line(72, 30, 96, 51, w, 7.0)
    cv.line(96, 51, 72, 72, w, 7.0)
    cv.line(72, 72, 96, 93, w, 7.0)
    cv.line(96, 93, 72, 114, w, 7.0)
    cv.line(50, 48, 94, 93, w, 7.0)
    cv.line(50, 96, 94, 51, w, 7.0)
    # green "patch applied" check badge
    cv.disc(108, 106, 22, (0.16, 0.62, 0.32), (0.27, 0.85, 0.49))
    cv.ring(108, 106, 21, 2.5, (0.05, 0.16, 0.10))
    green_dark = (0.03, 0.14, 0.07)
    cv.line(98, 106, 105, 113, green_dark, 5.0)
    cv.line(105, 113, 119, 98, green_dark, 5.0)
    write_png(path, cv.px)


if __name__ == "__main__":
    make_bluepatch("assets/bluepatch/icon.png")
    print("icons written")
