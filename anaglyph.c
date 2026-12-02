/* anaglyph.c - red-cyan 3D picture from one ordinary photo (see anaglyph.h)
 *
 * 1. sharpness: blurred |Laplacian| - the subject in focus is sharp, the background is not
 * 2. subject mask: sharpness + colour model (foreground / background colour histograms,
 *    re-estimated a few times), cleaned up (small pieces removed, holes filled), then
 *    softened along the picture's own edges (guided filter)
 * 3. depth: background far (a little nearer towards the bottom), subject in the screen
 *    plane with a rounded body (distance from its outline), the lowest part comes forward
 * 4. two views by depth-image based rendering: every pixel is shifted by its disparity,
 *    nearer ones cover farther ones, gaps are filled from the farther neighbour;
 *    4x horizontal supersampling for sub-pixel shifts; black stereo window at the edges
 * 5. half-colour anaglyph
 */
#include "anaglyph.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static void blur(float *a, int w, int h, float sigma)
{
    if (sigma < 0.3f) return;
    int r = (int)ceilf(sigma * 3);
    float *k = malloc(sizeof(float) * (2 * r + 1)), s = 0;
    float *t = malloc(sizeof(float) * (size_t)(w > h ? w : h));
    if (!k || !t) { free(k); free(t); return; }
    for (int i = -r; i <= r; i++) s += k[i + r] = expf(-0.5f * i * i / (sigma * sigma));
    for (int i = 0; i <= 2 * r; i++) k[i] /= s;
    for (int y = 0; y < h; y++) {
        float *row = a + (size_t)y * w;
        for (int x = 0; x < w; x++) {
            float v = 0;
            for (int i = -r; i <= r; i++) { int xx = x + i; xx = xx < 0 ? -xx : xx >= w ? 2 * w - 2 - xx : xx; if (xx < 0) xx = 0; v += k[i + r] * row[xx]; }
            t[x] = v;
        }
        memcpy(row, t, sizeof(float) * w);
    }
    for (int x = 0; x < w; x++) {
        for (int y = 0; y < h; y++) {
            float v = 0;
            for (int i = -r; i <= r; i++) { int yy = y + i; yy = yy < 0 ? -yy : yy >= h ? 2 * h - 2 - yy : yy; if (yy < 0) yy = 0; v += k[i + r] * a[(size_t)yy * w + x]; }
            t[y] = v;
        }
        for (int y = 0; y < h; y++) a[(size_t)y * w + x] = t[y];
    }
    free(k); free(t);
}

/* box mean with radius r (integral image) */
static void boxmean(const float *a, float *o, int w, int h, int r)
{
    double *I = calloc((size_t)(w + 1) * (h + 1), sizeof(double));
    if (!I) { memcpy(o, a, sizeof(float) * w * h); return; }
    for (int y = 0; y < h; y++) {
        double s = 0;
        for (int x = 0; x < w; x++) { s += a[(size_t)y * w + x]; I[(size_t)(y + 1) * (w + 1) + x + 1] = I[(size_t)y * (w + 1) + x + 1] + s; }
    }
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int x0 = x - r < 0 ? 0 : x - r, x1 = x + r + 1 > w ? w : x + r + 1;
            int y0 = y - r < 0 ? 0 : y - r, y1 = y + r + 1 > h ? h : y + r + 1;
            double s = I[(size_t)y1 * (w + 1) + x1] - I[(size_t)y0 * (w + 1) + x1] - I[(size_t)y1 * (w + 1) + x0] + I[(size_t)y0 * (w + 1) + x0];
            o[(size_t)y * w + x] = (float)(s / ((x1 - x0) * (y1 - y0)));
        }
    free(I);
}

/* guided filter (He et al.): smooths p, keeping the edges of the guide g */
static void guided(const float *g, float *p, int w, int h, int r, float eps)
{
    size_t n = (size_t)w * h;
    float *mg = malloc(n * sizeof(float) * 6);
    if (!mg) return;
    float *mp = mg + n, *t = mp + n, *mgp = t + n, *mgg = mgp + n, *ab = mgg + n;
    boxmean(g, mg, w, h, r); boxmean(p, mp, w, h, r);
    for (size_t i = 0; i < n; i++) t[i] = g[i] * p[i];
    boxmean(t, mgp, w, h, r);
    for (size_t i = 0; i < n; i++) t[i] = g[i] * g[i];
    boxmean(t, mgg, w, h, r);
    for (size_t i = 0; i < n; i++) {              /* a in t, b in ab */
        float var = mgg[i] - mg[i] * mg[i], cov = mgp[i] - mg[i] * mp[i];
        t[i] = cov / (var + eps); ab[i] = mp[i] - t[i] * mg[i];
    }
    boxmean(t, mgg, w, h, r); boxmean(ab, mgp, w, h, r);
    for (size_t i = 0; i < n; i++) p[i] = mgg[i] * g[i] + mgp[i];
    free(mg);
}

static int cmpf(const void *a, const void *b) { float x = *(const float *)a, y = *(const float *)b; return x < y ? -1 : x > y; }

/* 4-connected components of m == val; small ones (< minarea) are flipped;
 * with 'border_keeps', components touching the picture's edge are never flipped */
static void clean(unsigned char *m, int w, int h, unsigned char val, int minarea, int border_keeps)
{
    size_t n = (size_t)w * h;
    int *st = malloc(n * sizeof(int)), *lab = malloc(n * sizeof(int));
    if (!st || !lab) { free(st); free(lab); return; }
    for (size_t i = 0; i < n; i++) lab[i] = -1;
    int *comp = malloc(n * sizeof(int));
    if (!comp) { free(st); free(lab); return; }
    for (size_t s = 0; s < n; s++) {
        if (m[s] != val || lab[s] >= 0) continue;
        int sp = 0, cn = 0, edge = 0;
        st[sp++] = (int)s; lab[s] = (int)s;
        while (sp) {
            int i = st[--sp], x = i % w, y = i / w;
            comp[cn++] = i;
            if (x == 0 || y == 0 || x == w - 1 || y == h - 1) edge = 1;
            int nb[4] = { x > 0 ? i - 1 : -1, x < w - 1 ? i + 1 : -1, y > 0 ? i - w : -1, y < h - 1 ? i + w : -1 };
            for (int k = 0; k < 4; k++) if (nb[k] >= 0 && m[nb[k]] == val && lab[nb[k]] < 0) { lab[nb[k]] = (int)s; st[sp++] = nb[k]; }
        }
        if (cn < minarea && !(border_keeps && edge))
            for (int k = 0; k < cn; k++) m[comp[k]] = !val;
    }
    free(st); free(lab); free(comp);
}

/* chamfer distance (pixels) from the outline, inside the mask */
static void distance(const unsigned char *m, float *d, int w, int h)
{
    const float A = 1.0f, B = 1.4142f, BIG = 1e9f;
    for (int i = 0; i < w * h; i++) d[i] = m[i] ? BIG : 0;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            float *p = d + (size_t)y * w + x;
            if (*p == 0) continue;
            if (x > 0 && p[-1] + A < *p) *p = p[-1] + A;
            if (y > 0) {
                if (p[-w] + A < *p) *p = p[-w] + A;
                if (x > 0 && p[-w - 1] + B < *p) *p = p[-w - 1] + B;
                if (x < w - 1 && p[-w + 1] + B < *p) *p = p[-w + 1] + B;
            }
        }
    for (int y = h - 1; y >= 0; y--)
        for (int x = w - 1; x >= 0; x--) {
            float *p = d + (size_t)y * w + x;
            if (*p == 0) continue;
            if (x < w - 1 && p[1] + A < *p) *p = p[1] + A;
            if (y < h - 1) {
                if (p[w] + A < *p) *p = p[w] + A;
                if (x < w - 1 && p[w + 1] + B < *p) *p = p[w + 1] + B;
                if (x > 0 && p[w - 1] + B < *p) *p = p[w - 1] + B;
            }
        }
    for (int i = 0; i < w * h; i++) if (d[i] >= BIG) d[i] = (float)(w + h);
}

#define HB 16   /* colour histogram: 16 levels per channel */
static int cbin(const unsigned char *p) { return (p[0] >> 4) * HB * HB + (p[1] >> 4) * HB + (p[2] >> 4); }

/* the estimated depth, 0 = far .. 1 = near; *d0 = the subject's depth (screen plane) */
static float *estimate_depth(const image *src, float *d0)
{
    int w = src->w, h = src->h;
    size_t n = (size_t)w * h;
    float sc = w / 320.0f; if (sc < 0.5f) sc = 0.5f;
    float *g = malloc(n * sizeof(float)), *sh = malloc(n * sizeof(float)), *sc2 = malloc(n * sizeof(float));
    float *tmp = malloc(n * sizeof(float)), *dep = malloc(n * sizeof(float));
    unsigned char *m = malloc(n);
    float *hf = malloc(sizeof(float) * HB * HB * HB * 2), *hb = hf + HB * HB * HB;
    if (!g || !sh || !sc2 || !tmp || !dep || !m || !hf) { free(g); free(sh); free(sc2); free(tmp); free(dep); free(m); free(hf); return NULL; }
    for (size_t i = 0; i < n; i++) { const unsigned char *p = src->px + i * 3; g[i] = (0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2]) / 255.0f; }
    /* 1. sharpness */
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int xl = x > 0 ? x - 1 : x, xr = x < w - 1 ? x + 1 : x, yu = y > 0 ? y - 1 : y, yd = y < h - 1 ? y + 1 : y;
            sh[(size_t)y * w + x] = fabsf(4 * g[(size_t)y * w + x] - g[(size_t)y * w + xl] - g[(size_t)y * w + xr] - g[(size_t)yu * w + x] - g[(size_t)yd * w + x]);
        }
    blur(sh, w, h, 4 * sc);
    memcpy(tmp, sh, n * sizeof(float));
    qsort(tmp, n, sizeof(float), cmpf);
    float p50 = tmp[n / 2], p60 = tmp[n * 6 / 10], p75 = tmp[n * 3 / 4], p90 = tmp[n * 9 / 10];
    if (p90 - p50 < 1e-6f) p90 = p50 + 1e-6f;
    /* 2. subject mask: sharpness + colour model, three rounds */
    for (size_t i = 0; i < n; i++) m[i] = sh[i] > p75;
    for (int it = 0; it < 3; it++) {
        double nf = 0, nb = 0;
        memset(hf, 0, sizeof(float) * HB * HB * HB * 2);
        for (size_t i = 0; i < n; i++) {
            int b = cbin(src->px + i * 3), y = (int)(i / w);
            int fgs = it ? m[i] : sh[i] > p90;
            int bgs = it ? !m[i] : (sh[i] < p60 || y < h / 6);
            if (fgs) { hf[b]++; nf++; } else if (bgs) { hb[b]++; nb++; }
        }
        if (nf < 1 || nb < 1) break;
        for (size_t i = 0; i < n; i++) {
            int b = cbin(src->px + i * 3);
            float pf = (float)((hf[b] + 0.5) / nf), pb = (float)((hb[b] + 0.5) / nb);
            float col = pf / (pf + pb);
            float s = (sh[i] - p50) / (p90 - p50); s = s < 0 ? 0 : s > 1 ? 1 : s;
            sc2[i] = 0.55f * col + 0.45f * s;
        }
        blur(sc2, w, h, 1.5f * sc);
        for (size_t i = 0; i < n; i++) m[i] = sc2[i] > 0.5f;
    }
    clean(m, w, h, 1, (int)(n / 100), 0);              /* small sharp specks: background */
    clean(m, w, h, 0, (int)(n / 20), 1);               /* holes in the subject: subject */
    long cnt = 0; for (size_t i = 0; i < n; i++) cnt += m[i];
    if (cnt < (long)(n / 200) || cnt > (long)(n * 9 / 10)) {     /* nothing found: just a tilted plane */
        for (size_t i = 0; i < n; i++) dep[i] = 0.5f * (float)(i / w) / h;
        *d0 = 0.25f;
        free(g); free(sh); free(sc2); free(tmp); free(m); free(hf);
        return dep;
    }
    /* soft edges along the picture's own edges */
    for (size_t i = 0; i < n; i++) sc2[i] = m[i];
    guided(g, sc2, w, h, (int)(3 * sc + 0.5f), 0.002f);
    distance(m, tmp, w, h);
    /* 3. depth */
    double sd = 0, sa = 0;
    for (size_t i = 0; i < n; i++) {
        float y = (float)(i / w) / h, a = sc2[i] < 0 ? 0 : sc2[i] > 1 ? 1 : sc2[i];
        float low = (y - 0.72f) / 0.28f; low = low < 0 ? 0 : low > 1 ? 1 : low;
        float bg = 0.12f * y + 0.3f * low * low;
        float body = tmp[i] / (14 * sc); body = body > 1 ? 1 : body;
        float fg = 0.62f + 0.12f * body + 0.35f * low;
        dep[i] = bg * (1 - a) + fg * a;
        if (a > 0.5f && low <= 0) { sd += dep[i]; sa++; }
    }
    blur(dep, w, h, 1.2f * sc);
    *d0 = sa > 0 ? (float)(sd / sa) : 0.62f;
    free(g); free(sh); free(sc2); free(tmp); free(m); free(hf);
    return dep;
}

#define SS 4
/* one eye's view: every pixel shifted by sign * disparity / 2 */
static void render_view(const image *src, const float *dep, const float *disp, int sign, float *out)
{
    int w = src->w, h = src->h, W = w * SS;
    float *col = malloc(sizeof(float) * W * 3), *z = malloc(sizeof(float) * W);
    if (!col || !z) { free(col); free(z); return; }
    for (int y = 0; y < h; y++) {
        const unsigned char *row = src->px + (size_t)y * w * 3;
        const float *dr = dep + (size_t)y * w, *pr = disp + (size_t)y * w;
        for (int j = 0; j < W; j++) z[j] = -1;
        for (int j = 0; j < W; j++) {
            float sx = (j + 0.5f) / SS - 0.5f;
            int x0 = (int)floorf(sx); float f = sx - x0;
            int xa = x0 < 0 ? 0 : x0, xb = x0 + 1 >= w ? w - 1 : x0 + 1;
            if (x0 >= w) xa = w - 1;
            float d = dr[xa] * (1 - f) + dr[xb] * f, p = pr[xa] * (1 - f) + pr[xb] * f;
            int t = (int)lrintf(j + sign * p * SS / 2);
            if (t < 0 || t >= W || d <= z[t]) continue;
            z[t] = d;
            for (int c = 0; c < 3; c++) col[t * 3 + c] = row[xa * 3 + c] * (1 - f) + row[xb * 3 + c] * f;
        }
        for (int j = 0; j < W; j++) {              /* gaps: from the farther neighbour */
            if (z[j] >= 0) continue;
            int l = j - 1, r = j + 1;
            while (l >= 0 && z[l] < 0) l--;
            while (r < W && z[r] < 0) r++;
            int s = l < 0 ? r : r >= W ? l : (z[l] <= z[r] ? l : r);
            if (s < 0 || s >= W) { col[j * 3] = col[j * 3 + 1] = col[j * 3 + 2] = 0; continue; }
            for (int c = 0; c < 3; c++) col[j * 3 + c] = col[s * 3 + c];
        }
        for (int x = 0; x < w; x++)
            for (int c = 0; c < 3; c++) {
                float s = 0;
                for (int k = 0; k < SS; k++) s += col[(x * SS + k) * 3 + c];
                out[((size_t)y * w + x) * 3 + c] = s / SS;
            }
    }
    free(col); free(z);
}

image *anaglyph_make(const image *src, int level)
{
    if (!src || src->w < 8 || src->h < 8) return NULL;
    if (level < 1) level = 1;
    if (level > 3) level = 3;
    int w = src->w, h = src->h;
    size_t n = (size_t)w * h;
    float d0;
    float *dep = estimate_depth(src, &d0);
    float *disp = malloc(n * sizeof(float)), *L = malloc(n * 3 * sizeof(float)), *R = malloc(n * 3 * sizeof(float));
    image *o = image_new(w, h);
    if (!dep || !disp || !L || !R || !o) { free(dep); free(disp); free(L); free(R); image_free(o); return NULL; }
    /* disparity: 8 / 12 / 16 pixels per unit of depth on a 320 px wide picture */
    float K = (4.0f + 4.0f * level) * w / 320.0f, maxd = 0;
    for (size_t i = 0; i < n; i++) { disp[i] = K * (dep[i] - d0); if (fabsf(disp[i]) > maxd) maxd = fabsf(disp[i]); }
    render_view(src, dep, disp, +1, L);     /* left eye: near things to the right */
    render_view(src, dep, disp, -1, R);
    int B = (int)ceilf(maxd / 2) + 1;       /* stereo window: no half-seen strips at the edges */
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            size_t i = (size_t)y * w + x;
            unsigned char *p = o->px + i * 3;
            if (x < B || x >= w - B) { p[0] = p[1] = p[2] = 0; continue; }
            float lum = 0.299f * L[i * 3] + 0.587f * L[i * 3 + 1] + 0.114f * L[i * 3 + 2];
            float v[3] = { lum, R[i * 3 + 1], R[i * 3 + 2] };
            for (int c = 0; c < 3; c++) p[c] = (unsigned char)(v[c] < 0 ? 0 : v[c] > 255 ? 255 : v[c] + 0.5f);
        }
    free(dep); free(disp); free(L); free(R);
    return o;
}
