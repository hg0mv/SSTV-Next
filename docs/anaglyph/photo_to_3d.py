import cv2, numpy as np
im = cv2.imread('bird.jpg'); h, w = im.shape[:2]
g = cv2.cvtColor(im, cv2.COLOR_BGR2GRAY).astype(np.float32)
lap = np.abs(cv2.Laplacian(g, cv2.CV_32F, ksize=3))
sharp = cv2.GaussianBlur(lap, (0, 0), 4)
mask = np.full((h, w), cv2.GC_PR_BGD, np.uint8)
mask[sharp > np.percentile(sharp, 75)] = cv2.GC_PR_FGD
mask[sharp > np.percentile(sharp, 90)] = cv2.GC_FGD
mask[:40, :] = cv2.GC_BGD; mask[:, 300:] = np.where(mask[:, 300:] == cv2.GC_FGD, cv2.GC_PR_FGD, mask[:, 300:])
bg = np.zeros((1, 65), np.float64); fg = np.zeros((1, 65), np.float64)
cv2.grabCut(im, mask, None, bg, fg, 6, cv2.GC_INIT_WITH_MASK)
m = ((mask == cv2.GC_FGD) | (mask == cv2.GC_PR_FGD)).astype(np.uint8) * 255
cv2.imwrite('fg.png', m)
cv2.imwrite('sharp.png', np.clip(sharp / sharp.max() * 255 * 2, 0, 255).astype(np.uint8))
# --- second step: depth map and stereo pair (run after the segmentation above) ---
import cv2, numpy as np, sys
from PIL import Image
im = cv2.imread('bird.jpg'); h, w = im.shape[:2]
fg = cv2.imread('fg.png', 0) > 127
yy, xx = np.mgrid[0:h, 0:w].astype(np.float32)
# mound: foreground below the line under the bird's feet (rises to the right)
ground = 205 - (xx - 80) * 0.06
mound = fg & (yy > ground)
bird = fg & ~mound
# remove tiny pieces of the bird mask
n, lab, st, _ = cv2.connectedComponentsWithStats(bird.astype(np.uint8))
keep = np.zeros_like(bird)
for i in range(1, n):
    if st[i, cv2.CC_STAT_AREA] > 300: keep |= lab == i
bird = keep; mound = fg & ~bird
depth = 0.12 * yy / h                                   # background: far, slightly nearer at the bottom
leaf = np.exp(-(((xx - 20) / 110) ** 2 + ((yy - 250) / 95) ** 2))     # out-of-focus leaves, lower left: in front
depth = np.where(fg, depth, depth + 0.6 * leaf * (xx < 175))
depth = np.where(mound, 0.55 + 0.45 * np.clip((yy - 185) / 70, 0, 1), depth)
dt = cv2.distanceTransform(bird.astype(np.uint8), cv2.DIST_L2, 5)
depth = np.where(bird, 0.62 + 0.12 * np.clip(dt / 14, 0, 1), depth)   # rounded body
depth = cv2.GaussianBlur(depth.astype(np.float32), (0, 0), 1.2)
S = 4
big = np.asarray(Image.open('bird.jpg').resize((w * S, h * S), Image.LANCZOS)).astype(np.float32) / 255
D = cv2.resize(depth, (w * S, h * S), interpolation=cv2.INTER_LINEAR)
K = float(sys.argv[1]) if len(sys.argv) > 1 else 12.0  # disparity range in 320-px pixels
disp = K * S * (D - 0.62)                               # bird in the screen plane, mound in front, background behind
def view(sign):
    H, W = D.shape
    out = np.zeros_like(big); zb = np.full((H, W), -1.0)
    xs = np.arange(W)
    for y in range(H):
        xt = np.round(xs + sign * disp[y] / 2).astype(int)
        order = np.argsort(D[y])                        # far first, near overwrites
        xt_o = xt[order]; ok = (xt_o >= 0) & (xt_o < W)
        out[y, xt_o[ok]] = big[y, order[ok]]; zb[y, xt_o[ok]] = D[y, order[ok]]
        hole = zb[y] < 0
        if hole.any():                                   # fill gaps from the farther neighbour
            idx = np.where(~hole, xs, 0); np.maximum.accumulate(idx, out=idx)
            idx2 = np.where(~hole, xs, W - 1); idx2 = np.minimum.accumulate(idx2[::-1])[::-1]
            pick = np.where(zb[y, idx] <= zb[y, idx2], idx, idx2)
            out[y, hole] = out[y, pick[hole]]
    return out
L = view(+1); R = view(-1)
B = 16
for V in (L, R): V[:, :B] = 0; V[:, -B:] = 0          # stereo window: no half-seen strips at the edges
lum = L @ np.array([0.299, 0.587, 0.114])
A = np.stack([lum, R[..., 1], R[..., 2]], -1)
img = Image.fromarray((np.clip(A, 0, 1) * 255 + .5).astype(np.uint8))
img.save('bird_anaglyph_1280.png')
img.resize((w, h), Image.LANCZOS).save('bird_anaglyph_320x256.png')
Image.fromarray((depth / depth.max() * 255).astype(np.uint8)).resize((640, 512)).save('bird_depth.png')
