#!/usr/bin/env python3
"""The "Apps" home tile icon: three 180x208 RGBA PNGs ico_home_180_sxmdata_{n,f,p}.png (spec 60 s5).

    make_icon.py <out dir>          writes the three PNGs (pure Python + zlib, deterministic)
    make_icon.py --measure          prints the factory measurements below again (needs PIL)

A 3x3 grid of rounded squares in the factory style. Measured on the factory icons
($G80_FW_DIR/rootfs/app/share/images/AppHome/main/ico_home_180_sxmdata_*.png, 2026-11-30):

  all three  180x208 RGBA; the object is a box seen slightly from above, body bottom at y=160,
             under it a mirrored reflection y=160..198 whose alpha fades from ~130 to 0
  _n normal  alpha bbox (47,79)-(133,198), opaque (alpha>200) bbox (53,84)-(127,160): body 74x76
             centred on x=90; silver: opaque pixels avg RGB (158,159,160), bins 128..224 grey,
             dark (32,32,32) outlines; soft black shadow (semi pixels mostly (0,0,0))
  _f focused alpha bbox (23,53)-(158,206): a light-blue glow ~22 px wide around the body, glow
             colour (64,160,224) (4936 of 7165 semi pixels); body blue, opaque avg (97,132,185),
             bins (32,96,160) (32,128,192) (0,32,128); white (224,224,224) details
  _p pressed alpha bbox (38,70)-(142,200): same blue body, glow only ~14 px; opaque avg (100,131,180)

So: _n = silver squares + dark shadow; _f = blue squares + wide glow; _p = blue squares (a little
darker) + narrow glow; each with the reflection. The 3x3 grid fills the factory body box.

Like the factory objects (gear, sxm card) each key is a solid block lit from the top left: the front
face has a chrome gradient and a lit bevel, and the side walls show on the top and right in the key's
own material, shaded by their normal. Do not draw a separate darker square behind each key, which
reads as a misregistered second layer (owner, 2026-12-01).
"""
import math
import os
import struct
import sys
import zlib

W, H = 180, 208
BODY_X0, BODY_Y0, BODY = 51, 86, 74     # front-face box (factory opaque bbox: 53..127 x 84..160; the
                                        # depth adds ~4 px on the right, so the front starts 2 px left)
CELLS, GAP, RADIUS = 3, 5, 4.5
CELL = (BODY - (CELLS - 1) * GAP) / float(CELLS)
FLOOR = BODY_Y0 + BODY                  # 160, where the reflection starts
REFL_H, REFL_A0 = 38, 0.50              # reflection height and start opacity (factory ~130/255)
GLOW = (64, 160, 224)
STYLES = {
    #     front top        front bottom     side colour      outline        glow (width px, peak alpha)
    'n': ((250, 251, 253), (158, 160, 165), (150, 152, 157), (36, 38, 42), None),
    'f': ((120, 186, 248), (24, 84, 172), (30, 80, 160), (6, 26, 70), (22.0, 0.85)),
    'p': ((96, 160, 228), (16, 64, 140), (24, 66, 136), (4, 20, 56), (13.0, 0.75)),
}
SS = 4                                  # supersampling per axis
# 3D look (owner, 2026-12-01: the old per-square dark extrusion up-left read as a second, misregistered
# square behind each key). Like the factory objects, every key is now one solid: a rounded block
# DEPTH px thick whose back face sits up and to the RIGHT (OFF per px of depth), so the top and right
# walls show. Walls are the key's own material, shaded by their normal against a top-left light;
# the front face has a lit bevel and a vertical chrome gradient.
TURN_X, DEPTH_TAPER = 0.94, 0.08        # slight yaw of the whole grid (owner, 2026-11-30)
DEPTH, OFF = 7.0, (0.62, -0.46)
STEP = 0.25                             # depth search step (px)
BEVEL = 2.4                             # front bevel width (px)
_l = (-0.45, -0.65, 0.62)
LIGHT = tuple(v / math.sqrt(sum(c * c for c in _l)) for v in _l)
GLOW_DX, GLOW_DY = 0, 0                 # the glow sits this much right / down of the body (owner, 2026-12-01)


def inv_turn(px, py):
    """output pixel -> flat body coordinates (inverse of the yaw)."""
    cx = BODY_X0 + BODY / 2.0
    cy = BODY_Y0 + BODY / 2.0
    qx = cx + (px - cx) / TURN_X
    u = min(1.0, max(0.0, (qx - BODY_X0) / float(BODY)))
    return qx, cy + (py - cy) / (1.0 - DEPTH_TAPER * (1.0 - u))


def squares():
    out = []
    for r in range(CELLS):
        for c in range(CELLS):
            x = BODY_X0 + c * (CELL + GAP)
            y = BODY_Y0 + r * (CELL + GAP)
            out.append((x, y, x + CELL, y + CELL))
    return out


def sdf_rrect(px, py, sq, rad=RADIUS):
    """signed distance from a point to a rounded rectangle (negative inside)."""
    x0, y0, x1, y1 = sq
    cx, cy = (x0 + x1) / 2.0, (y0 + y1) / 2.0
    hx, hy = (x1 - x0) / 2.0 - rad, (y1 - y0) / 2.0 - rad
    dx, dy = abs(px - cx) - hx, abs(py - cy) - hy
    ox, oy = max(dx, 0.0), max(dy, 0.0)
    return math.hypot(ox, oy) + min(max(dx, dy), 0.0) - rad


def normal2(px, py, sq):
    """outward unit normal of the rounded rectangle's outline nearest (px, py)."""
    e = 0.05
    gx = sdf_rrect(px + e, py, sq) - sdf_rrect(px - e, py, sq)
    gy = sdf_rrect(px, py + e, sq) - sdf_rrect(px, py - e, sq)
    n = math.hypot(gx, gy) or 1.0
    return gx / n, gy / n


def over(dst, src):
    """premultiplied-free 'over' of (r,g,b,a) floats 0..1."""
    sr, sg, sb, sa = src
    dr, dg, db, da = dst
    a = sa + da * (1 - sa)
    if a <= 0:
        return (0.0, 0.0, 0.0, 0.0)
    f = lambda s, d: (s * sa + d * da * (1 - sa)) / a
    return (f(sr, dr), f(sg, dg), f(sb, db), a)


def lit(n3):
    return n3[0] * LIGHT[0] + n3[1] * LIGHT[1] + n3[2] * LIGHT[2]


FLAT = LIGHT[2]                          # brightness of the flat front face, the reference


def front_colour(px, py, d, sq, top, bot, edge):
    t = (py - sq[1]) / (sq[3] - sq[1])
    t = t * t * (3 - 2 * t)                                   # chrome: bright top, quick fall-off
    col = [top[i] + (bot[i] - top[i]) * t for i in range(3)]
    if -d < BEVEL:                                            # rounded bevel: normal tilts outwards
        s = 1.0 - (-d) / BEVEL
        nx, ny = normal2(px, py, sq)
        n3 = (nx * s, ny * s, math.sqrt(max(0.0, 1.0 - s * s)))
        k = 0.55 + 0.45 * lit(n3) / FLAT
        col = [c * k for c in col]
        spec = max(0.0, lit(n3)) ** 24 * 0.9                  # glint on the top-left bevel
        col = [c + (255 - c) * spec for c in col]
        if -d < 0.8:                                          # thin dark outline, as the factory art
            col = [c * 0.5 + e * 0.5 for c, e in zip(col, edge)]
    return col


def side_colour(px, py, depth, sq, side, edge):
    nx, ny = normal2(px, py, sq)
    k = 0.48 + 0.70 * max(0.0, lit((nx, ny, 0.0)))            # top wall lit, right wall in shade
    k *= 1.0 - 0.35 * depth / DEPTH                           # darker towards the back
    col = [min(255.0, c * k) for c in side]
    if DEPTH - depth < 0.8:                                   # back edge outline
        col = [c * 0.5 + e * 0.5 for c, e in zip(col, edge)]
    return col


def body_pixel(x, y, sqs, style):
    """colour + coverage of the keys at pixel (x, y): nearest surface wins (front face, else the
    closest side wall at the smallest depth), supersampled."""
    top, bot, side, edge, _ = STYLES[style]
    acc = [0.0, 0.0, 0.0, 0.0]
    nsteps = int(DEPTH / STEP)
    for sy in range(SS):
        for sx in range(SS):
            ox, oy = x + (sx + 0.5) / SS, y + (sy + 0.5) / SS
            col = None
            px, py = inv_turn(ox, oy)
            for sq in sqs:
                d = sdf_rrect(px, py, sq)
                if d <= 0:
                    col = front_colour(px, py, d, sq, top, bot, edge)
                    break
            if col is None:
                best = None
                for sq in sqs:
                    for k in range(1, nsteps + 1):
                        z = k * STEP
                        qx, qy = inv_turn(ox - z * OFF[0], oy - z * OFF[1])
                        if sdf_rrect(qx, qy, sq) <= 0:
                            if best is None or z < best[0]:
                                best = (z, qx, qy, sq)
                            break
                        if best is not None and z >= best[0]:
                            break
                if best is not None:
                    col = side_colour(best[1], best[2], best[0], best[3], side, edge)
            if col is not None:
                for i in range(3):
                    acc[i] += col[i]
                acc[3] += 1
    if acc[3] == 0:
        return (0.0, 0.0, 0.0, 0.0)
    return (acc[0] / acc[3] / 255.0, acc[1] / acc[3] / 255.0, acc[2] / acc[3] / 255.0, acc[3] / float(SS * SS))


def plate_mask():
    """How much of each pixel the turned, extruded grid's bounding block covers (0..1, anti-aliased from
    the signed distance; owner 2026-12-01: a 0/1 mask made the glow edge a staircase)."""
    box = (BODY_X0 - 1.0, BODY_Y0 - 1.0, BODY_X0 + BODY + 1.0, FLOOR + 0.0)
    ks = [i * STEP for i in range(int(DEPTH / STEP) + 1)]
    m = [[0.0] * W for _ in range(H)]
    for y in range(H):
        for x in range(W):
            d = sdf_rrect(*inv_turn(x + 0.5, y + 0.5), sq=box, rad=7.0)
            if d > DEPTH + 2.0:                               # too far for any depth step to reach
                continue
            d = min(sdf_rrect(*inv_turn(x + 0.5 - k * OFF[0], y + 0.5 - k * OFF[1]), sq=box, rad=7.0)
                    for k in ks)
            m[y][x] = min(1.0, max(0.0, 0.5 - d))
    return m


def fade(y, start, width):
    """1 above start, a smooth fall to 0 over width px below it (no hard cut line)."""
    t = min(1.0, max(0.0, (y + 0.5 - start) / float(width)))
    return 1.0 - t * t * (3 - 2 * t)


def blur(m, sigma):
    """separable gaussian blur of a W x H float mask (edges read as 0)."""
    r = int(math.ceil(3 * sigma))
    k = [math.exp(-(i * i) / (2.0 * sigma * sigma)) for i in range(-r, r + 1)]
    t = sum(k)
    k = [v / t for v in k]
    tmp = [[sum(k[i + r] * (row[x + i] if 0 <= x + i < W else 0.0) for i in range(-r, r + 1)) for x in range(W)] for row in m]
    return [[sum(k[i + r] * (tmp[y + i][x] if 0 <= y + i < H else 0.0) for i in range(-r, r + 1)) for x in range(W)] for y in range(H)]


def render(style):
    glow = STYLES[style][4]
    sqs = squares()
    x0, x1 = BODY_X0 - 3, BODY_X0 + BODY + DEPTH * OFF[0] + 3
    y0, y1 = BODY_Y0 + DEPTH * OFF[1] - 3, FLOOR + 3
    body = [[body_pixel(x, y, sqs, style) if x0 <= x <= x1 and y0 <= y <= y1 else (0.0, 0.0, 0.0, 0.0)
             for x in range(W)] for y in range(H)]
    mask = plate_mask()
    # glow / shadow follow the block's silhouette: a blur of it (0.5 at its edge, so x2 = full at the edge);
    # nothing is drawn inside the block, so the gaps between keys stay clear
    soft = blur(mask, glow[0] / 2.2 if glow else 3.0)
    img = []
    for y in range(H):
        row = []
        for x in range(W):
            px = (0.0, 0.0, 0.0, 0.0)
            out = 1.0 - mask[y][x]                            # the part of the pixel outside the block
            if out > 0.0:
                f = min(1.0, 2.0 * soft[y][x])
                if glow:
                    gy, gx = y - GLOW_DY, x - GLOW_DX
                    f = min(1.0, 2.0 * soft[gy][gx]) if 0 <= gy < H and 0 <= gx < W else 0.0
                    f *= fade(y, FLOOR + GLOW_DY, glow[0])
                    px = over(px, (GLOW[0] / 255.0, GLOW[1] / 255.0, GLOW[2] / 255.0, glow[1] * f * out))
                else:                                         # soft dark shadow (normal state)
                    px = over(px, (0.0, 0.0, 0.0, 0.22 * f * out * fade(y, FLOOR, 4)))
            if y >= FLOOR and y < FLOOR + REFL_H:             # reflection of the body above the floor
                src = body[2 * FLOOR - y - 1][x] if 2 * FLOOR - y - 1 >= 0 else (0, 0, 0, 0)
                k = REFL_A0 * (1 - (y - FLOOR) / float(REFL_H)) ** 2
                px = over(px, (src[0], src[1], src[2], src[3] * k))
            px = over(px, body[y][x])
            row.append(px)
        img.append(row)
    return img


def png_bytes(img):
    raw = bytearray()
    for row in img:
        raw.append(0)
        for r, g, b, a in row:
            raw += bytes([int(round(min(1, max(0, v)) * 255)) for v in (r, g, b, a)])

    def chunk(tag, data):
        c = struct.pack('>I', len(data)) + tag + data
        return c + struct.pack('>I', zlib.crc32(tag + data) & 0xffffffff)
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', W, H, 8, 6, 0, 0, 0)) +
            chunk(b'IDAT', zlib.compress(bytes(raw), 9)) + chunk(b'IEND', b''))


def measure():
    from PIL import Image
    d = os.path.join(os.environ.get('G80_FW_DIR', os.path.expanduser('~/Downloads/NaU/2017_G80_9_2_in_touch_USA_unpacked')),
                     'rootfs/app/share/images/AppHome/main')
    for s in 'nfp':
        im = Image.open(os.path.join(d, 'ico_home_180_sxmdata_%s.png' % s)).convert('RGBA')
        a = im.split()[3]
        px = [p for p in im.getdata() if p[3] > 200]
        avg = [round(sum(p[i] for p in px) / float(len(px))) for i in range(3)]
        print(s, im.size, 'alpha bbox', a.getbbox(), 'opaque bbox', a.point(lambda v: 255 if v > 200 else 0).getbbox(), 'avg', avg)


def main(argv):
    if argv == ['--measure']:
        measure()
        return 0
    if len(argv) != 1:
        sys.stderr.write(__doc__)
        return 2
    os.makedirs(argv[0], exist_ok=True)
    for s in 'nfp':
        p = os.path.join(argv[0], 'ico_home_180_sxmdata_%s.png' % s)
        data = png_bytes(render(s))
        with open(p + '.tmp', 'wb') as f:
            f.write(data)
        os.replace(p + '.tmp', p)
        print('make_icon: %s (%d bytes)' % (p, len(data)))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
