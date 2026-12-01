#!/usr/bin/env python3
"""Small ray tracer: renders a stereo pair and combines it into a red-cyan anaglyph.
Off-axis cameras: things at depth ZC sit in the screen plane, nearer ones come out of it."""
import sys
import numpy as np
from PIL import Image, ImageDraw, ImageFont

W, H = int(sys.argv[1]), int(sys.argv[2])
out = sys.argv[3]
EYE = float(sys.argv[4]) if len(sys.argv) > 4 else 0.2    # eye separation (scene units)
ZC = 8.0          # depth of the screen plane
FOV_W = 6.4       # screen-plane width at ZC

font = ImageFont.truetype("/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf", 200)

def text_tex(txt, fill):
    l, t, r, b = font.getbbox(txt)
    im = Image.new("RGBA", (r - l + 40, b - t + 40), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    d.text((20 - l, 20 - t), txt, font=font, fill=fill, stroke_width=8, stroke_fill=(20, 20, 30, 255))
    return np.asarray(im).astype(np.float32) / 255.0

# floating text planes: (texture, centre x, y, z, width)
TEXTS = [
    (text_tex("HG0MV", (255, 220, 90, 255)), 0.0, 1.45, 6.3, 3.6),
    (text_tex("SSTV 3D", (120, 230, 255, 255)), 0.0, -0.95, 6.6, 2.6),
]
# spheres: centre, radius, colour
SPH = [
    ((-2.4, -0.5, 6.6), 0.55, (0.95, 0.55, 0.25)),
    ((2.4, 0.2, 7.2), 0.7, (0.45, 0.85, 0.45)),
    ((-1.2, 0.6, 10.5), 0.9, (0.55, 0.6, 1.0)),
    ((1.9, -1.0, 5.6), 0.4, (1.0, 0.85, 0.4)),
    ((0.6, 1.4, 14.0), 1.3, (0.9, 0.5, 0.8)),
    ((-3.2, 1.6, 16.0), 1.1, (0.6, 0.9, 0.9)),
]
FLOOR_Y = -1.6
LIGHT = np.array([-0.5, 0.8, -0.4]); LIGHT /= np.linalg.norm(LIGHT)

def render(cx):
    xs = (np.arange(W) + 0.5) / W - 0.5
    ys = 0.5 - (np.arange(H) + 0.5) / H
    px, py = np.meshgrid(xs * FOV_W, ys * FOV_W * H / W)
    o = np.array([cx, 0.0, 0.0])
    d = np.stack([px - cx, py, np.full_like(px, ZC)], -1)
    d /= np.linalg.norm(d, axis=-1, keepdims=True)
    tbest = np.full(px.shape, np.inf)
    col = np.zeros(px.shape + (3,))
    # sky
    sky = 0.5 + 0.5 * d[..., 1:2]
    col[:] = (1 - sky) * np.array([0.35, 0.35, 0.45]) + sky * np.array([0.08, 0.1, 0.2])
    # floor: checkerboard
    with np.errstate(divide="ignore", invalid="ignore"):
        t = (FLOOR_Y - o[1]) / d[..., 1]
    m = (t > 0) & (t < tbest)
    hx = o[0] + t * d[..., 0]; hz = o[2] + t * d[..., 2]
    chk = ((np.floor(hx) + np.floor(hz)) % 2 == 0)
    fc = np.where(chk[..., None], np.array([0.75, 0.75, 0.72]), np.array([0.25, 0.27, 0.32]))
    fog = np.clip(np.exp(-np.nan_to_num(t, posinf=1e3) / 30), 0, 1)[..., None]
    fc = fc * fog + col * (1 - fog)
    col = np.where(m[..., None], fc, col); tbest = np.where(m, t, tbest)
    floor_hit = m
    # spheres
    for c, r, sc in SPH:
        c = np.array(c); oc = o - c
        b = (d * oc).sum(-1); cc = (oc * oc).sum() - r * r
        disc = b * b - cc
        with np.errstate(invalid="ignore"):
            t = -b - np.sqrt(disc)
        m = (disc > 0) & (t > 0) & (t < tbest)
        p = o + t[..., None] * d
        n = (p - c) / r
        diff = np.clip((n * LIGHT).sum(-1), 0, 1)
        h = LIGHT - d; h /= np.linalg.norm(h, axis=-1, keepdims=True)
        spec = np.clip((n * h).sum(-1), 0, 1) ** 40
        sh = (0.18 + 0.82 * diff)[..., None] * np.array(sc) + 0.6 * spec[..., None]
        col = np.where(m[..., None], sh, col); tbest = np.where(m, t, tbest)
        floor_hit &= ~m
    # sphere shadows on the floor
    pf = o + np.nan_to_num(tbest)[..., None] * d
    for c, r, _ in SPH:
        c = np.array(c); oc = pf - c
        b = (LIGHT * oc).sum(-1); cc = (oc * oc).sum(-1) - r * r
        sh = floor_hit & (b * b - cc > 0) & (b < 0)
        col = np.where(sh[..., None], col * 0.45, col)
    # text planes (alpha-blended, facing the viewer)
    for tex, x0, y0, z0, w in TEXTS:
        th, tw = tex.shape[:2]; h = w * th / tw
        t = (z0 - o[2]) / d[..., 2]
        hx = o[0] + t * d[..., 0]; hy = o[1] + t * d[..., 1]
        u = (hx - (x0 - w / 2)) / w; v = ((y0 + h / 2) - hy) / h
        m = (u >= 0) & (u < 1) & (v >= 0) & (v < 1) & (t < tbest)
        ui = np.clip((u * tw).astype(int), 0, tw - 1); vi = np.clip((v * th).astype(int), 0, th - 1)
        s = tex[vi, ui]; a = (s[..., 3] * m)[..., None]
        col = col * (1 - a) + s[..., :3] * a
        tbest = np.where(a[..., 0] > 0.5, t, tbest)
    return np.clip(col, 0, 1)

SS = 2  # supersampling
W0, H0 = W, H; W, H = W * SS, H * SS
L = render(-EYE / 2); R = render(EYE / 2)
def down(a): return a.reshape(H0, SS, W0, SS, 3).mean((1, 3))
L, R = down(L), down(R)
# half-colour anaglyph: left eye (red filter) gets the left picture's luminance,
# right eye (cyan) the right picture's green and blue - less rivalry than full colour
lum = L @ np.array([0.299, 0.587, 0.114])
A = np.stack([lum, R[..., 1], R[..., 2]], -1)
Image.fromarray((A * 255 + 0.5).astype(np.uint8)).save(out)
side = np.concatenate([L, np.ones((H0, 8, 3)), R], 1)
Image.fromarray((side * 255 + 0.5).astype(np.uint8)).save(out.replace(".png", "_pair.png"))
