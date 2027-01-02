/* rx.c - SSTV receiver: VIS detection, sync tracking, slant correction
 *
 * Works on the demodulated frequency stream. All window averages come from
 * prefix sums, so every check is O(1) regardless of window length.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rx.h"
#include "tones.h"
#include "demod.h"

int sstv_fbuf_init(sstv_fbuf *b, const float *f, long n, double fs)
{
    b->f = f;
    b->n = n;
    b->fs = fs;
    b->fc = FM_CENTER;
    b->nb = NULL;
    b->soft = NULL;
    b->T = NULL;
    b->y = NULL;
    b->tn = 0;
    b->t0f = 0;
    b->tstep = fs / 1000.0;
    b->p0 = 0;
    b->P = malloc(((size_t)n / SSTV_PSTEP + 1) * sizeof(double));
    if (!b->P) return -1;
    sstv_psum_make(b->P, f, n);
    return 0;
}

double sstv_psum_make(double *P, const float *f, long n)
{
    double s = 0;
    P[0] = 0;
    for (long i = 0; i < n; i++) {
        s += f[i];
        if ((i + 1) % SSTV_PSTEP == 0) P[(i + 1) / SSTV_PSTEP] = s;
    }
    return s;
}

void sstv_fbuf_free(sstv_fbuf *b)
{
    free(b->P);
    b->P = NULL;
}

/* the buffer the modes of this kind are looked for in */
static const sstv_fbuf *fb_for(const sstv_fbuf *b, int narrow) { return narrow && b->nb ? b->nb : b; }

/* sum of f before sample i (up to a constant: only differences are used): the stored sum
 * before it plus the few samples in between */
static inline double psum(const sstv_fbuf *b, long i)
{
    long q = i + b->p0, j = q - q % SSTV_PSTEP;
    double s = b->P[j / SSTV_PSTEP];
    for (long k = j - b->p0; k < i; k++) s += b->f[k];
    return s;
}

/* mean of f over sample range [a, c) */
static double mean_rng(const sstv_fbuf *b, double a, double c)
{
    long i = (long)floor(a), j = (long)floor(c);
    if (i < 0) i = 0;
    if (j > b->n) j = b->n;
    if (j <= i) return NAN;
    return (psum(b, j) - psum(b, i)) / (double)(j - i);
}

/* exact average of the piecewise-constant signal over [x0, x1) (fractional) */
static double avg_frac(const sstv_fbuf *b, double x0, double x1)
{
    if (x0 < 0) x0 = 0;
    if (x1 > b->n) x1 = (double)b->n;
    if (x1 <= x0) return NAN;
    long i0 = (long)x0, i1 = (long)x1;
    double F0 = psum(b, i0) + (i0 < b->n ? (x0 - i0) * b->f[i0] : 0);
    double F1 = psum(b, i1) + (i1 < b->n ? (x1 - i1) * b->f[i1] : 0);
    return (F1 - F0) / (x1 - x0);
}

/* ---------------------------------------------------------------- VIS --- */

/* k-th smallest of v[0..n-1] (Hoare selection, O(n), reorders v) */
static float select_k(float *v, long n, long k)
{
    long lo = 0, hi = n - 1;
    while (lo < hi) {
        float piv = v[(lo + hi) / 2];
        long i = lo, j = hi;
        while (i <= j) {
            while (v[i] < piv) i++;
            while (v[j] > piv) j--;
            if (i <= j) { float t = v[i]; v[i] = v[j]; v[j] = t; i++; j--; }
        }
        if (k <= j) hi = j; else if (k >= i) lo = i; else return v[k];
    }
    return v[k];
}

/* median of f over [a, c): a voice burst covering part of the window does not move it */
static double median_rng(const sstv_fbuf *b, double a, double c, float *tmp)
{
    long i = (long)floor(a), j = (long)floor(c);
    if (i < 0) i = 0;
    if (j > b->n) j = b->n;
    if (j <= i) return NAN;
    long n = j - i;
    memcpy(tmp, b->f + i, (size_t)n * sizeof(float));
    return select_k(tmp, n, n / 2);
}

/* s = sample where the start bit begins. Returns error (>=0) or -1 if this is no
 * VIS frame. Robust against voice QRM (contests on 14.230): medians for every
 * window, so a burst over part of a bit does not move it; a burst over whole bits
 * only makes those bits unknown (known: bit i set = bit i readable, bit 7 = parity)
 * while the frame - and so the exact start of the picture - is still found. */
static double vis_eval(const sstv_fbuf *b, double s, int *code, unsigned *known, double *leader)
{
    double ms = b->fs / 1000.0;
    if (s - 312 * ms < 0 || s + 300 * ms >= b->n) return -1;

    /* cheap pre-check: a 1900 Hz-ish leader and at least one 1200 Hz framing bit */
    double ml = mean_rng(b, s - 250 * ms, s - 5 * ms);
    double m0 = mean_rng(b, s + 4 * ms, s + 26 * ms), m9 = mean_rng(b, s + 274 * ms, s + 296 * ms);
    if (!(ml > 1450 && ml < 2350)) return -1;
    if (!((m0 > 900 && m0 < 1500) || (m9 > 900 && m9 < 1500))) return -1;

    float *tmp = malloc((size_t)(260 * ms + 8) * sizeof(float));
    double err = -1, d;
    /* the short framing windows first (by median, absolute range): rejects most positions
     * before the long leader median is computed */
    double mb = median_rng(b, s - 308 * ms, s - 302 * ms, tmp);     /* 10 ms break */
    double ms0 = median_rng(b, s + 4 * ms, s + 26 * ms, tmp);       /* start bit */
    double ms9 = median_rng(b, s + 274 * ms, s + 296 * ms, tmp);    /* stop bit */
    if ((mb > 850 && mb < 1550) + (ms0 > 870 && ms0 < 1530) + (ms9 > 870 && ms9 < 1530) < 2) goto out;
    double L = median_rng(b, s - 250 * ms, s - 5 * ms, tmp);
    if (!(fabs(L - 1900) <= 250)) goto out;
    {   /* the leader must mostly be one tone: >= 50 % of it within +-120 Hz */
        long i0 = (long)(s - 250 * ms), i1 = (long)(s - 5 * ms), in = 0;
        for (long i = i0; i < i1; i++) in += fabsf(b->f[i] - (float)L) <= 120.0f;
        if (in * 2 < i1 - i0) goto out;
    }
    double ref = L - 700.0;     /* 1200 Hz, corrected for mistuning */
    double e = 0;
    int frame = 0;

    d = mb - ref;                                                  /* 10 ms break between the leaders */
    if (fabs(d) <= 100) frame++;
    d = ms0 - ref;                                                 /* start bit */
    if (fabs(d) <= 80) { frame++; e += d * d; } else e += 80 * 80;
    d = ms9 - ref;                                                 /* stop bit */
    if (fabs(d) <= 80) { frame++; e += d * d; } else e += 80 * 80;
    if (frame < 2) goto out;

    int c = 0;
    unsigned kn = 0;
    for (int i = 0; i < 8; i++) {                                  /* 7 data bits + parity */
        double t0 = 30.0 * (i + 1), t1 = t0 + 30.0;
        d = median_rng(b, s + (t0 + 4) * ms, s + (t1 - 4) * ms, tmp) - ref;   /* 1: -100 Hz, 0: +100 Hz */
        double dev = fabs(d) - 100.0;
        if (fabs(dev) <= 70) { kn |= 1u << i; e += dev * dev; if (d < 0) c |= 1 << i; }
        else e += 70 * 70;
    }
    *code = c;
    *known = kn;
    *leader = L;
    err = e;
out:
    free(tmp);
    return err;
}

static int parity7(int v) { int p = 0; for (int i = 0; i < 7; i++) p ^= (v >> i) & 1; return p; }
/* even parity; MMSSTV sends Robot 12 B/W as 0x86 (odd parity), take it too */
static int vis_parity_ok(int code) { return parity7(code & 0x7F) == ((code >> 7) & 1) || (code & 0xFF) == 0x86; }

/* modes that agree with the readable bits (bit i of the mask = mode index i) */
static unsigned long long vis_candidates(int code, unsigned known)
{
    unsigned long long m = 0;
    int full = (known & 0xFF) == 0xFF, pok = full && vis_parity_ok(code);
    for (int i = 0; i < sstv_mode_count() && i < 64; i++) {
        if (sstv_is_narrow(sstv_mode_at(i))) continue;          /* their VIS is the FSK header */
        int v = sstv_mode_at(i)->vis, bad = 0;
        for (int k = 0; k < 7; k++) if ((known >> k & 1) && ((v ^ code) >> k & 1)) bad++;
        if ((known >> 7 & 1) && !full && parity7(v) != ((code >> 7) & 1)) bad++;
        if (bad == 0 || (full && !pok && bad <= 1)) m |= 1ull << i;   /* parity error: one bit may be wrong */
    }
    return m;
}

/* vis_eval's leader test needs half of the 245 ms before the start bit within +-120 Hz of a
 * tone at 1650..2150 Hz. Then 8 neighbouring 40 Hz steps of a histogram hold half of them too;
 * when no 8 do, vis_eval would fail and its medians can be skipped. The histogram slides along
 * with the search, so this costs next to nothing. In noise it refuses most positions. */
enum { LBINS = 20 };                                  /* 1520..2320 Hz */
static void leader_count(int *h, float f, int d)
{
    if (f >= 1520.0f && f < 2320.0f) h[(int)((f - 1520.0f) * (1 / 40.0f))] += d;
}
static int leader_possible(const int *h, long n)
{
    int sum = 0;
    for (int i = 0; i < LBINS; i++) {
        sum += h[i] - (i >= 8 ? h[i - 8] : 0);
        if (sum * 2L >= n) return 1;
    }
    return 0;
}

static int vis_find_fm(const sstv_fbuf *b, long from, sstv_vis *v)
{
    double ms = b->fs / 1000.0;
    int h[LBINS] = {0};
    long w0 = -1, w1 = -1;                            /* h counts the samples [w0, w1) */
    for (long s = from + (long)(312 * ms); s + (long)(300 * ms) < b->n; s++) {
        int code;
        unsigned known;
        double L;
        long i0 = (long)(s - 250 * ms), i1 = (long)(s - 5 * ms);      /* as in vis_eval */
        if (w0 < 0) w0 = w1 = i0;
        for (; w1 < i1; w1++) leader_count(h, b->f[w1], 1);
        for (; w0 < i0; w0++) leader_count(h, b->f[w0], -1);
        if (!leader_possible(h, i1 - i0)) continue;
        if (vis_eval(b, s, &code, &known, &L) < 0) continue;

        /* exact position: slide the whole header pattern (end of the leader, start bit,
         * readable bits, stop bit) over +-15 ms and take the best match. Errors are
         * clipped, so voice bursts cannot pull it like they pull a single edge. */
        for (long t = s + 1; t <= s + (long)(20 * ms); t++) {      /* most readable bits first */
            int c2; unsigned k2; double L2;
            if (vis_eval(b, t, &c2, &k2, &L2) >= 0 && __builtin_popcount(k2) > __builtin_popcount(known)) { code = c2; known = k2; L = L2; }
        }
        double ref = L - 700.0, tm[11];
        unsigned use = 0;
        tm[0] = ref; use |= 1;                                      /* start bit */
        for (int i = 0; i < 8; i++) if (known >> i & 1) { tm[i + 1] = ref + ((code >> i & 1) ? -100 : 100); use |= 1u << (i + 1); }
        tm[9] = ref; use |= 1u << 9;                                /* stop bit */
        long best = s;
        double bc = 1e300;
        long lo = s - (long)(15 * ms), hi = s + (long)(25 * ms);
        if (lo < (long)(312 * ms)) lo = (long)(312 * ms);
        for (long t = lo; t <= hi && t + (long)(300 * ms) < b->n; t++) {
            double cst = 0;
            long l0 = t - (long)(30 * ms);                          /* last 30 ms of the leader */
            for (long i = l0; i < t; i++) cst += fmin(fabs(b->f[i] - L), 150.0);
            for (int k = 0; k < 10; k++) {
                if (!(use >> k & 1)) continue;
                long i0 = t + (long)(30 * k * ms), i1 = t + (long)(30 * (k + 1) * ms);
                for (long i = i0; i < i1; i++) cst += fmin(fabs(b->f[i] - tm[k]), 150.0);
            }
            if (cst < bc) { bc = cst; best = t; }
        }
        {
            int c2; unsigned k2; double L2;
            if (vis_eval(b, best, &c2, &k2, &L2) >= 0) {
                s = best;
                if (__builtin_popcount(k2) >= __builtin_popcount(known)) { code = c2; known = k2; L = L2; }
            }
        }

        v->narrow = 0;
        v->offset = L - 1900.0;
        v->img_start = s + 300 * ms;
        v->cand = vis_candidates(code, known);
        v->complete = (known & 0xFF) == 0xFF && vis_parity_ok(code) && sstv_mode_by_vis(code & 0x7F);
        v->code = v->complete ? (code & 0x7F) : -1;
        if (!v->cand) v->cand = ~0ull >> (64 - (sstv_mode_count() < 64 ? sstv_mode_count() : 64));
        return 1;
    }
    return 0;
}

/* ------------------------------------------- weak-signal VIS (tones) --- */

/* Prefix sums of the tone rows (tones.h): column TS_NB is the total */
typedef struct {
    long    r0, nr;
    double *S;
} tsum;

static int tsum_init(tsum *q, const sstv_fbuf *b, long r0, long r1)
{
    if (r0 < 0) r0 = 0;
    if (r1 > b->tn) r1 = b->tn;
    q->r0 = r0;
    q->nr = r1 - r0;
    q->S = NULL;
    if (q->nr <= 0) return 0;
    const int W = TS_NB + 1;
    q->S = malloc((size_t)(q->nr + 1) * W * sizeof(double));
    for (int k = 0; k < W; k++) q->S[k] = 0;
    for (long i = 0; i < q->nr; i++) {
        const float *row = b->T + (size_t)(r0 + i) * TS_NB;
        double *a = q->S + (size_t)i * W, *c = a + W, tot = 0;
        for (int k = 0; k < TS_NB; k++) { c[k] = a[k] + row[k]; tot += row[k]; }
        c[TS_NB] = a[TS_NB] + tot;
    }
    return 1;
}

/* energy of rows [a, b) within +-37.5 Hz of F (F < 0: whole band) */
static double tsum_e(const tsum *q, long a, long b, double F)
{
    a -= q->r0; b -= q->r0;
    if (a < 0) a = 0;
    if (b > q->nr) b = q->nr;
    if (b <= a) return 0;
    const int W = TS_NB + 1;
    const double *A = q->S + (size_t)a * W, *B = q->S + (size_t)b * W;
    if (F < 0) return B[TS_NB] - A[TS_NB];
    int k0 = (int)ceil((F - 37.5 - TS_F0) / TS_DF - 1e-9), k1 = (int)floor((F + 37.5 - TS_F0) / TS_DF + 1e-9);
    if (k0 < 0) k0 = 0;
    if (k1 > TS_NB - 1) k1 = TS_NB - 1;
    double e = 0;
    for (int k = k0; k <= k1; k++) e += B[k] - A[k];
    return e;
}

static double tsum_frac(const tsum *q, long a, long b, double F)
{
    double t = tsum_e(q, a, b, -1);
    return t > 0 ? tsum_e(q, a, b, F) / t : 0;
}

/* VIS header with its start bit at row s, leader offset bin ob: returns the match
 * score (-1: no header), code and known bits */
static double vis_tone_eval(const tsum *q, long s, int ob, int *code, unsigned *known)
{
    double off = TS_DF * ob, ref = 1200 + off;
    double fl = tsum_frac(q, s - 250, s - 10, 1900 + off);
    if (fl < 0.3) return -1;
    double f0 = tsum_frac(q, s + 10, s + 20, ref), f9 = tsum_frac(q, s + 280, s + 290, ref);
    double fb = tsum_frac(q, s - 306, s - 304, ref);
    if ((f0 > 0.25) + (f9 > 0.25) + (fb > 0.1) < 2 || (f0 <= 0.25 && f9 <= 0.25)) return -1;
    double sc = fl + f0 + f9;
    int c = 0;
    unsigned kn = 0;
    for (int i = 0; i < 8; i++) {
        long a = s + 30 * (i + 1) + 10, e = s + 30 * (i + 2) - 10;
        double t = tsum_e(q, a, e, -1);
        if (t <= 0) continue;
        double e1 = tsum_e(q, a, e, 1100 + off), e0 = tsum_e(q, a, e, 1300 + off);
        sc += fmax(e1, e0) / t;
        if ((e1 + e0) / t > 0.2 && fabs(e1 - e0) > 0.35 * (e1 + e0)) {
            kn |= 1u << i;
            if (e1 > e0) c |= 1 << i;
        }
    }
    *code = c;
    *known = kn;
    return sc;
}

static int vis_find_tones(const sstv_fbuf *b, long from, sstv_vis *v)
{
    if (!b->T || b->tn < 700) return 0;
    long slo = (long)ceil((from - b->t0f) / b->tstep) + 312, shi = b->tn - 1 - 302;
    if (slo < 330) slo = 330;
    if (shi < slo) return 0;
    tsum q;
    if (!tsum_init(&q, b, slo - 330, shi + 302)) return 0;
    int found = 0;
    for (long s = slo; s <= shi && !found; s++) {
        double tl = tsum_e(&q, s - 250, s - 10, -1);
        if (tl <= 0) continue;
        int ob = 0;
        double fl = 0;
        for (int o = -8; o <= 8; o++) {
            double e = tsum_e(&q, s - 250, s - 10, 1900 + TS_DF * o) / tl;
            if (e > fl) { fl = e; ob = o; }
        }
        if (fl < 0.3) continue;
        int code;
        unsigned known;
        if (vis_tone_eval(&q, s, ob, &code, &known) < 0) continue;
        /* best alignment of the whole header */
        long best = s;
        double bs = -1;
        for (long t = s - 3; t <= s + 25 && t <= shi; t++) {
            int c2; unsigned k2;
            double sc = vis_tone_eval(&q, t, ob, &c2, &k2);
            if (sc > bs) { bs = sc; best = t; }
        }
        if (vis_tone_eval(&q, best, ob, &code, &known) < 0) continue;
        if ((known & 0xFF) != 0xFF || !vis_parity_ok(code) || !sstv_mode_by_vis(code & 0x7F))
            continue;
        /* mistuning: parabola through the leader bins around the peak */
        double c0 = tsum_e(&q, best - 250, best - 10, 1900 + TS_DF * ob);
        double cl = 0, cr = 0;
        {
            long a = best - 250 - q.r0, e = best - 10 - q.r0;
            const int W = TS_NB + 1;
            int k = (int)lround((1900 + TS_DF * ob - TS_F0) / TS_DF);
            if (k > 0 && k < TS_NB - 1 && a >= 0 && e <= q.nr) {
                double m0 = q.S[e * W + k] - q.S[a * W + k];
                cl = q.S[e * W + k - 1] - q.S[a * W + k - 1];
                cr = q.S[e * W + k + 1] - q.S[a * W + k + 1];
                c0 = m0;
            }
        }
        double den = cl - 2 * c0 + cr, d = den < 0 ? 0.5 * (cl - cr) / den : 0;
        if (d > 0.5) d = 0.5;
        if (d < -0.5) d = -0.5;
        v->offset = TS_DF * (ob + d);
        v->img_start = b->t0f + (best + 300) * b->tstep;
        v->code = code & 0x7F;
        v->narrow = 0;
        v->complete = 1;
        v->cand = vis_candidates(code, known);
        found = 1;
    }
    free(q.S);
    return found;
}

/* ------------------------------------------- narrow VIS (MMSSTV FSK) --- */

/* MMSSTV narrow modes announce themselves with an FSK header instead of the VIS
 * (MMSSTV Main.cpp ToTX, decoded in sstv.cpp CSSTVDEM, m_fskmode 16..18):
 *   1900 Hz 300 ms, 2100 Hz 100 ms, 1900 Hz 22 ms start bit, then 4 characters of
 *   6 bits, 22 ms a bit, LSB first, 1900 Hz = 1, 2100 Hz = 0:
 *   0x2D, 0x15, mode byte, mode byte ^ 0x15. The first line starts right after it.
 * s = sample where the start bit begins. Returns the error (>= 0) or -1. bits: the 24
 * data bits, known: which of them could be read. */
#define NV_BIT 22.0
static double nvis_eval(const sstv_fbuf *b, double s, unsigned *bits, unsigned *known, double *lead, double *gap,
                        float *tmp)
{
    double ms = b->fs / 1000.0;
    if (s - 402 * ms < 0 || s + (NV_BIT * 25 + 2) * ms >= b->n) return -1;
    /* cheap pre-check on the means: a 1900 Hz-ish leader, then ~200 Hz higher for 100 ms */
    double ml = mean_rng(b, s - 380 * ms, s - 120 * ms), mg = mean_rng(b, s - 85 * ms, s - 15 * ms);
    if (!(ml > 1650 && ml < 2150) || !(mg - ml > 110 && mg - ml < 290)) return -1;
    double L = median_rng(b, s - 380 * ms, s - 110 * ms, tmp);
    double G = median_rng(b, s - 90 * ms, s - 8 * ms, tmp);
    if (!(fabs(L - 1900) <= 250) || fabs(G - L - 200) > 50) return -1;
    {   /* the leader must mostly be one tone */
        long i0 = (long)(s - 380 * ms), i1 = (long)(s - 110 * ms), in = 0;
        for (long i = i0; i < i1; i++) in += fabsf(b->f[i] - (float)L) <= 80.0f;
        if (in * 2 < i1 - i0) return -1;
    }
    double one = 0.5 * (L + G - 200), mid = one + 100, e = 0;     /* 1900 Hz, 2000 Hz corrected */
    double d = median_rng(b, s + 4 * ms, s + 18 * ms, tmp) - one;   /* start bit */
    if (fabs(d) > 60) return -1;
    e += d * d;
    unsigned bt = 0, kn = 0;
    for (int i = 0; i < 24; i++) {
        double t0 = NV_BIT * (i + 1);
        d = median_rng(b, s + (t0 + 5) * ms, s + (t0 + NV_BIT - 5) * ms, tmp) - mid;   /* 1: -100 Hz */
        double dev = fabs(d) - 100.0;
        if (fabs(dev) <= 60) { kn |= 1u << i; e += dev * dev; if (d < 0) bt |= 1u << i; }
        else e += 60 * 60;
    }
    *bits = bt; *known = kn; *lead = L; *gap = G;
    return e;
}

/* the first two characters must be 0x2D 0x15: at least 9 of their 12 bits readable, at most one wrong */
static int nvis_header_err(unsigned bits, unsigned known)
{
    unsigned kh = known & 0xFFF;
    return __builtin_popcount((bits ^ (0x2D | 0x15 << 6)) & kh);
}
static int nvis_header_ok(unsigned bits, unsigned known)
{
    return __builtin_popcount(known & 0xFFF) >= 9 && nvis_header_err(bits, known) <= 1;
}

static int vis_find_narrow(const sstv_fbuf *b, long from, sstv_vis *v)
{
    b = fb_for(b, 1);
    double ms = b->fs / 1000.0;
    float *tmp = malloc((size_t)(300 * ms + 8) * sizeof(float));
    int found = 0;
    for (long s = from + (long)(402 * ms); s + (long)((NV_BIT * 25 + 2) * ms) < b->n; s++) {
        unsigned bits, known;
        double L, G;
        if (nvis_eval(b, s, &bits, &known, &L, &G, tmp) < 0 || !nvis_header_ok(bits, known)) continue;
        /* exact position: the 2100 -> 1900 Hz edge and the readable bits, clipped error over +-12 ms */
        long best = s;
        double bc = 1e300;
        for (long t = s - (long)(12 * ms); t <= s + (long)(12 * ms); t++) {
            double one = 0.5 * (L + G - 200), cst = 0;
            for (long i = t - (long)(30 * ms); i < t; i++) cst += fmin(fabs(b->f[i] - G), 150.0);
            for (long i = t; i < t + (long)(NV_BIT * ms); i++) cst += fmin(fabs(b->f[i] - one), 150.0);
            for (int k = 0; k < 24; k++) {
                if (!(known >> k & 1)) continue;
                double fk = (bits >> k & 1) ? one : one + 200;
                long i0 = t + (long)(NV_BIT * (k + 1) * ms), i1 = t + (long)(NV_BIT * (k + 2) * ms);
                for (long i = i0; i < i1; i++) cst += fmin(fabs(b->f[i] - fk), 150.0);
            }
            if (cst < bc) { bc = cst; best = t; }
        }
        {
            unsigned b2, k2; double L2, G2;
            if (nvis_eval(b, best, &b2, &k2, &L2, &G2, tmp) >= 0 && __builtin_popcount(k2) >= __builtin_popcount(known)) {
                s = best; bits = b2; known = k2; L = L2; G = G2;
            } else if (best != s) {
                s = best;                     /* the edge fit wins; keep the bits read at s */
            }
        }
        int c2 = bits >> 12 & 0x3F, c3 = bits >> 18 & 0x3F;
        if (!nvis_header_ok(bits, known)) { s += (long)(12 * ms); continue; }    /* not this header */
        int herr = nvis_header_err(bits, known);
        const sstv_mode *m = sstv_mode_by_vis(SSTV_NARROW_VIS | c2);
        int full = known == 0xFFFFFF && herr == 0;
        v->narrow = 1;
        v->offset = 0.5 * ((L - 1900.0) + (G - 2100.0));
        v->img_start = s + NV_BIT * 25 * ms;
        v->complete = full && c3 == (c2 ^ 0x15) && m && sstv_is_narrow(m);
        v->code = v->complete ? (SSTV_NARROW_VIS | c2) : -1;
        v->cand = 0;
        for (int i = 0; i < sstv_mode_count() && i < 64; i++) {
            const sstv_mode *q = sstv_mode_at(i);
            if (!sstv_is_narrow(q)) continue;
            int mb = q->vis & 0x3F, ok = 1;
            if (((mb ^ c2) & (known >> 12) & 0x3F) || ((mb ^ 0x15 ^ c3) & (known >> 18) & 0x3F)) ok = 0;
            if (ok || !v->complete) v->cand |= ok ? 1ull << i : 0;
        }
        found = 1;
        break;
    }
    free(tmp);
    return found;
}

/* The VIS is looked for on the FM discriminator (exact timing, robust to voice QRM)
 * and on the tone powers (works on much weaker signals); the earlier header wins.
 * The FSK header of the narrow modes is looked for too. */
static int vis_find_wide(const sstv_fbuf *b, long from, sstv_vis *v);

int sstv_vis_find(const sstv_fbuf *b, long from, sstv_vis *v)
{
    sstv_vis w, n;
    /* the FSK header is 952 ms long, the VIS 610 ms: the live receiver looks again from
     * 650 ms before the newest audio, so the narrow search starts that much earlier */
    long nfrom = from - (long)(0.650 * b->fs);
    int fw = vis_find_wide(b, from, &w), fn = vis_find_narrow(b, nfrom < 0 ? 0 : nfrom, &n);
    if (fn && (!fw || n.img_start < w.img_start)) { *v = n; return 1; }
    if (fw) *v = w;
    return fw;
}

static int vis_find_wide(const sstv_fbuf *b, long from, sstv_vis *v)
{
    sstv_vis a = {0}, t = {0};
    int fa = vis_find_fm(b, from, &a), ft = vis_find_tones(b, from, &t);
    if (getenv("SSTV_DEBUG") && ft) fprintf(stderr, "tone VIS %d at %.0f off %+.1f (fm %d %.0f)\n", t.code, t.img_start, t.offset, fa ? a.code : -9, fa ? a.img_start : 0);
    if (!fa && !ft) return 0;
    if (fa && ft) {
        double tol = 0.03 * b->fs;
        if (fabs(a.img_start - t.img_start) < tol) {      /* the same header */
            if (!a.complete) { a.code = t.code; a.complete = 1; a.cand = t.cand; }
            *v = a;
            return 1;
        }
        *v = a.img_start < t.img_start ? a : t;
        return 1;
    }
    *v = fa ? a : t;
    return 1;
}

/* --------------------------------------------------------------- sync --- */

/* Prefix sums of a soft "is this sync" indicator: 1 at 1200 Hz, 0 at 1500 Hz */
typedef struct {
    long    r0, r1;
    int     W;
    double *S;
    float  *V;      /* matched 1200 Hz filter on the baseband (NULL: not available) */
} syncbox;

/* Matched 1200 Hz (+off) filter on the discriminator's baseband: for every window of
 * W samples starting at r0 + i, |sum of the baseband turned to 1200 Hz|^2 / (W * energy).
 * 1 for a clean sync pulse, ~1/(W * 2 kHz) for noise; keeps working far below the FM
 * threshold, where the discriminator only gives clicks.
 * It goes on where it stopped when more samples have come (see sstv_track). */
typedef struct {
    int     W, Wc, L;
    double  cr, ci, pr, pi;         /* oscillator: step, phase */
    double  Cr, Ci, E, acc;
    long    n;                      /* samples taken */
    float  *z;                      /* the last Wc turned samples (re, im) */
    float  *c;                      /* the last L coherent values */
} tonefilt;

static int tf_init(tonefilt *t, const sstv_fbuf *b, int W, double off, double fsync)
{
    memset(t, 0, sizeof *t);
    double w = -2 * M_PI * (fsync + off - b->fc) / b->fs;
    t->cr = cos(w); t->ci = sin(w);
    t->pr = 1;
    t->W = W;
    /* coherent over at most 5 ms (a mistuning of 50 Hz then costs < 20 %), the rest of
     * the window is summed in power */
    t->Wc = (int)lround(0.005 * b->fs);
    if (t->Wc > W) t->Wc = W;
    t->L = W - t->Wc + 1;
    t->z = calloc((size_t)t->Wc * 2, sizeof(float));
    t->c = calloc((size_t)t->L, sizeof(float));
    return t->z && t->c ? 0 : -1;
}

static void tf_free(tonefilt *t) { free(t->z); free(t->c); t->z = t->c = NULL; }

/* takes the samples up to nr of y (re, im), V[0..nr): the result, 0 where a window is not complete */
static void tf_run(tonefilt *t, const float *y, long nr, float *V)
{
    int Wc = t->Wc, L = t->L;
    for (long i = t->n; i < nr; i++) {
        double yr = y[2 * i], yi = y[2 * i + 1];
        float *z = t->z + 2 * (i % Wc), zr = (float)(yr * t->pr - yi * t->pi), zi = (float)(yr * t->pi + yi * t->pr);
        double q = t->pr * t->cr - t->pi * t->ci; t->pi = t->pr * t->ci + t->pi * t->cr; t->pr = q;
        if ((i & 1023) == 0) { double m = 1.0 / hypot(t->pr, t->pi); t->pr *= m; t->pi *= m; }
        t->Cr += zr; t->Ci += zi; t->E += (double)zr * zr + (double)zi * zi;
        if (i >= Wc) { t->Cr -= z[0]; t->Ci -= z[1]; t->E -= (double)z[0] * z[0] + (double)z[1] * z[1]; }
        z[0] = zr; z[1] = zi;
        long p = i - Wc + 1;                       /* the coherent value of the window that starts at p */
        if (p < 0) continue;
        float v = 0;
        if (t->E > 1e-20) {
            double x = (t->Cr * t->Cr + t->Ci * t->Ci) / (Wc * t->E);
            v = (float)(x > 1 ? 1 : x);
        }
        if (L == 1) { V[p] = v; continue; }
        t->acc += v;                               /* V[p] = mean of the coherent values over [p, p + W - Wc] */
        if (p >= L) t->acc -= t->c[p % L];
        t->c[p % L] = v;
        if (p >= L - 1) V[p - L + 1] = (float)(t->acc / L);
    }
    t->n = nr;
    /* the last windows are not complete yet: the coherent values there are count as 0 */
    double acc = t->acc;
    for (long p = nr - Wc + 1 > 0 ? nr - Wc + 1 : 0; p < nr; p++) {
        if (L == 1) { V[p] = 0; continue; }
        if (p >= L && p - L < nr - Wc + 1) acc -= t->c[p % L];
        if (p >= L - 1) V[p - L + 1] = (float)(acc / L);
    }
    for (long p = nr - L + 1 > 0 ? nr - L + 1 : 0; p < nr; p++) V[p] = 0;
}

/* the filter over [r0, r1) at once; NULL if there is no baseband */
static float *tone_sync(const sstv_fbuf *b, long r0, long r1, int W, double off, double fsync)
{
    long nr = r1 - r0;
    if (!b->y || nr <= W || W < 1) return NULL;
    tonefilt t;
    float *V = malloc((size_t)nr * sizeof(float));
    if (V && tf_init(&t, b, W, off, fsync) == 0) tf_run(&t, b->y + 2 * r0, nr, V);
    tf_free(&t);
    return V;
}

/* What the passes over a growing picture share: the sync indicator and the filter above for
 * the samples already seen */
struct sstv_track {
    long     r0, n, cap;            /* for the samples r0 .. r0 + n */
    int      W;
    double   off, fsync;
    double  *S;
    float   *V;
    tonefilt t;
};

sstv_track *sstv_track_new(void) { return calloc(1, sizeof(sstv_track)); }

void sstv_track_reset(sstv_track *k)
{
    free(k->S); free(k->V);
    tf_free(&k->t);
    memset(k, 0, sizeof *k);
}

void sstv_track_free(sstv_track *k) { if (k) { sstv_track_reset(k); free(k); } }

/* |sum of the baseband turned to 1200 Hz + off|^2 / (len * energy) over [p, p+len): 1 for a
 * clean tone, -1 if outside the buffer */
static double sync_purity(const sstv_fbuf *b, long p, int len, double off, double fsync)
{
    if (!b->y || p < 0 || p + len > b->n || len < 4) return -1;
    double w = -2 * M_PI * (fsync + off - b->fc) / b->fs, cr = 0, ci = 0, e = 0;
    for (int i = 0; i < len; i++) {
        double yr = b->y[2 * (p + i)], yi = b->y[2 * (p + i) + 1], c = cos(w * i), s = sin(w * i);
        cr += yr * c - yi * s;
        ci += yr * s + yi * c;
        e += yr * yr + yi * yi;
    }
    return e > 1e-20 ? (cr * cr + ci * ci) / (len * e) : -1;
}

/* mistuning from the spectrum of the sync pulses: the power at 1200 Hz + f, summed over
 * the pulses (starting at p[i], len samples each), peaks at the true offset. Unlike the
 * mean of the discriminator's frequency it is not pulled towards the middle of the band
 * by noise. NAN: no baseband or no clear peak. */
static double sync_spectrum_offset(const sstv_fbuf *b, const double *p, int n, int len, double fsync)
{
    if (!b->y || n < 8 || len < 8) return NAN;
    enum { NF = 141 };                              /* -350 .. +350 Hz in 5 Hz steps */
    double P[NF];
    for (int k = 0; k < NF; k++) {
        double f = -350 + 5.0 * k, w = -2 * M_PI * (fsync + f - b->fc) / b->fs;
        double sr = cos(w), si = sin(w), acc = 0;
        for (int i = 0; i < n; i++) {
            long q = (long)lround(p[i]);
            if (q < 0 || q + len > b->n) continue;
            double cr = 0, ci = 0, er = 1, ei = 0;
            const float *y = b->y + 2 * q;
            for (int j = 0; j < len; j++) {
                double yr = y[2 * j], yi = y[2 * j + 1];
                cr += yr * er - yi * ei;
                ci += yr * ei + yi * er;
                double t = er * sr - ei * si; ei = er * si + ei * sr; er = t;
            }
            acc += cr * cr + ci * ci;
        }
        P[k] = acc;
    }
    int m = 0; double mean = 0;
    for (int k = 0; k < NF; k++) { if (P[k] > P[m]) m = k; mean += P[k] / NF; }
    if (m == 0 || m == NF - 1 || P[m] < 2 * mean) return NAN;     /* edge or no clear tone */
    double d = P[m - 1] - 2 * P[m] + P[m + 1], frac = d < 0 ? 0.5 * (P[m - 1] - P[m + 1]) / d : 0;
    return -350 + 5.0 * (m + frac);
}

static int cmp_d(const void *x, const void *y)
{
    double a = *(const double *)x, b = *(const double *)y;
    return a < b ? -1 : a > b;
}
static double median_d(double *v, int n) { qsort(v, n, sizeof *v, cmp_d); return n % 2 ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]); }

/* purity -> S/N in 2.5 kHz (dB). Noise alone gives ~1/(len * B), B the noise bandwidth of
 * the discriminator's filter; the rest is S/(S+N) over B. PURITY_B was calibrated on
 * simulated channels. */
#define PURITY_B 2400.0
static double purity_snr(double v, int len, double fs)
{
    double v0 = fs / (len * PURITY_B);
    double x = (v - v0) / (1 - v0);
    if (x < 1e-3) x = 1e-3;
    if (x > 0.999) x = 0.999;
    return 10 * log10(x / (1 - x) * PURITY_B / 2500.0) - 2.0;     /* -2 dB: calibration */
}

/* fsync, fblack: the sync and black frequencies of the mode (wide 1200/1500, narrow 1900/2044).
 * k: the same picture's track, goes on from its last pass and owns S and V; or NULL */
static void syncbox_init(syncbox *sb, const sstv_fbuf *b, long r0, long r1, int W, double off,
                         double fsync, double fblack, sstv_track *k)
{
    if (r0 < 0) r0 = 0;
    if (r1 > b->n) r1 = b->n;
    if (r1 < r0) r1 = r0;
    sb->r0 = r0;
    sb->r1 = r1;
    sb->W = W;
    long nr = r1 - r0, i0 = 0;
    if (k) {
        if (k->r0 != r0 || k->W != W || k->off != off || k->fsync != fsync || k->n > nr) {
            sstv_track_reset(k);
            k->r0 = r0; k->W = W; k->off = off; k->fsync = fsync;
            tf_init(&k->t, b, W, off, fsync);
        }
        if (nr + 1 > k->cap) {
            k->cap = nr + 1 + nr / 4 + (long)(10 * b->fs);
            k->S = realloc(k->S, (size_t)k->cap * sizeof(double));
            k->V = realloc(k->V, (size_t)k->cap * sizeof(float));
        }
        i0 = k->n;
        k->n = nr;
        sb->S = k->S;
        sb->V = b->y && nr > W ? k->V : NULL;
        if (sb->V) tf_run(&k->t, b->y + 2 * r0, nr, sb->V);
    } else {
        sb->S = malloc((size_t)(nr + 1) * sizeof(double));
        sb->V = tone_sync(b, r0, r1, W, off, fsync);
    }
    if (i0 == 0) sb->S[0] = 0;
    for (long i = i0; i < nr; i++) {
        double x = (fblack + off - b->f[r0 + i]) / (fblack - fsync);
        if (x < 0) x = 0;
        if (x > 1) x = 1;
        sb->S[i + 1] = sb->S[i] + x;
    }
}

static void syncbox_free(syncbox *sb) { free(sb->S); free(sb->V); sb->S = NULL; sb->V = NULL; }

#define SB_TONE_GAIN 2.5

/* fraction of the W-sample window starting at p that looks like sync */
static double syncbox_at(const syncbox *sb, long p)
{
    if (p < sb->r0 || p + sb->W > sb->r1) return 0;
    double v = (sb->S[p - sb->r0 + sb->W] - sb->S[p - sb->r0]) / sb->W;
    if (sb->V) {
        /* the matched filter, lifted (monotonically, so its peak stays where it is) so that
         * a weak pulse still reaches the FM thresholds; below 1, so that on a strong signal
         * the FM measure keeps deciding where the pulse is */
        double t = sb->V[p - sb->r0], g = SB_TONE_GAIN;
        t = 0.95 * g * t / (1 + (g - 1) * t);
        if (t > v) v = t;
    }
    return v;
}

static long syncbox_peak(const syncbox *sb, long lo, long hi, double *val)
{
    long best = -1;
    double bv = -1;
    for (long p = lo; p <= hi; p++) {
        double v = syncbox_at(sb, p);
        if (v > bv) { bv = v; best = p; }
    }
    *val = bv;
    return best;
}

int sstv_sync_find(const sstv_fbuf *b, const sstv_mode *m, long from, double off, double *t0)
{
    b = fb_for(b, sstv_is_narrow(m));
    double ms = b->fs / 1000.0, Ln = sstv_line_ms(m) * ms;
    int si = sstv_sync_seg(m);
    int W = (int)lround(m->seg[si].ms * ms);
    if (W < 1) W = 1;
    syncbox sb;
    syncbox_init(&sb, b, from, b->n, W, off, sstv_f_sync(m), sstv_f_black(m), NULL);

    int found = 0;
    for (long p = from; p + (long)(3 * Ln) < b->n; p++) {
        if (syncbox_at(&sb, p) < 0.7) continue;
        double v1, v2;
        long q1 = syncbox_peak(&sb, p + (long)(0.99 * Ln), p + (long)(1.01 * Ln), &v1);
        long q2 = syncbox_peak(&sb, p + (long)(1.98 * Ln), p + (long)(2.02 * Ln), &v2);
        if (v1 < 0.7 || v2 < 0.7 || q1 < 0 || q2 < 0) continue;
        double v;
        long pk = syncbox_peak(&sb, p, p + W / 2, &v);
        *t0 = pk - (m->pre_sync_ms + sstv_seg_start_ms(m, si)) * ms;
        while (*t0 < 0) *t0 += Ln;                /* before the recording: a whole line later */
        found = 1;
        break;
    }
    syncbox_free(&sb);
    return found;
}

/* -------------------------------------------------- damaged VIS fix --- */

/* how well the sync pulses after t0 fit mode m over its first K lines:
 * hits at the expected places, minus pulses half way between them */
static double sync_fit(const syncbox *sb, const sstv_mode *m, double t0, double ms, int K)
{
    double Ln = sstv_line_ms(m) * ms, pos[2 * 16 * 2];
    int np = 0, hits = 0, extra = 0;
    for (int k = 0; k < K; k++)
        for (int j = 0; j < m->nseg && np < (int)(sizeof pos / sizeof pos[0]); j++)
            if (m->seg[j].type == SEG_SYNC) pos[np++] = t0 + (m->pre_sync_ms + sstv_seg_start_ms(m, j)) * ms + k * Ln;
    for (int i = 0; i < np; i++) {
        double w = 3 * ms + 0.002 * (pos[i] - t0), v;
        syncbox_peak(sb, (long)(pos[i] - w), (long)(pos[i] + w), &v);
        hits += v >= 0.6;
        if (i + 1 < np) {
            double q = 0.5 * (pos[i] + pos[i + 1]);
            syncbox_peak(sb, (long)(q - 3 * ms), (long)(q + 3 * ms), &v);
            extra += v >= 0.6;
        }
    }
    if (getenv("SSTV_DEBUG")) fprintf(stderr, "    %-14s K %d syncs %d hits %d extra %d\n", m->name, K, np, hits, extra);
    return np ? (hits - extra) / (double)np : -1;
}

int sstv_vis_resolve(const sstv_fbuf *b, const sstv_vis *v, int final, const sstv_mode **out)
{
    b = fb_for(b, v->narrow);
    /* Every mode is scored on its sync pulses; the readable VIS bits only give a
     * bonus, because a strong voice burst can also flip a bit, not just blur it. */
    double ms = b->fs / 1000.0, t0 = v->img_start, need = 0;
    int nm = sstv_mode_count() < 64 ? sstv_mode_count() : 64;
    unsigned long long cls = 0;                                 /* the modes of this kind of VIS */
    for (int i = 0; i < nm; i++) if (sstv_is_narrow(sstv_mode_at(i)) == !!v->narrow) cls |= 1ull << i;
    int all = (v->cand & cls) == cls;
    for (int i = 0; i < nm; i++) {
        const sstv_mode *m = sstv_mode_at(i);
        if (!(cls >> i & 1)) continue;
        double e = (m->pre_sync_ms + 6 * sstv_line_ms(m)) * ms + 20 * ms;
        if (e > need) need = e;
    }
    if (b->n < (long)(t0 + need)) {
        if (!final) return 0;                                   /* wait for 6 lines of the slowest */
        need = b->n - t0;
    }
    syncbox sb;
    /* shortest sync: Martin 4.86 ms; narrow: MC-N 8 ms */
    int W = (int)lround((v->narrow ? 7.5 : 4.5) * ms);
    syncbox_init(&sb, b, (long)(t0 - 20 * ms), (long)(t0 + need + 20 * ms), W, v->offset,
                 v->narrow ? SSTV_N_SYNC : SSTV_F_SYNC, v->narrow ? SSTV_N_BLACK : SSTV_F_BLACK, NULL);
    const sstv_mode *best = NULL;
    double bs = -1e9, bfit = -1;
    for (int i = 0; i < nm; i++) {
        const sstv_mode *m = sstv_mode_at(i);
        if (!(cls >> i & 1)) continue;
        /* a parity-valid VIS can only be misread into a code two bits away
           (the narrow FSK header has no parity bit: not for it) */
        if (!v->narrow && v->complete && v->code >= 0) {
            int a = v->code | parity7(v->code) << 7, c = m->vis | parity7(m->vis) << 7;
            if (__builtin_popcount((unsigned)(a ^ c)) > 2) continue;
        }
        int K = 6;
        while (K > 3 && (m->pre_sync_ms + K * sstv_line_ms(m)) * ms > need) K--;
        if ((m->pre_sync_ms + K * sstv_line_ms(m)) * ms > need + 20 * ms) continue;   /* too little audio for it */
        double fit = sync_fit(&sb, m, t0, ms, K);
        double sc = fit + (!all && (v->cand >> i & 1) ? 0.25 : 0);
        if (getenv("SSTV_DEBUG")) fprintf(stderr, "  resolve %-14s fit %.2f%s\n", m->name, fit, !all && (v->cand >> i & 1) ? " (VIS bits fit)" : "");
        if (sc > bs + 1e-9) { bs = sc; bfit = fit; best = m; }  /* equal timing (S1/S3 ...): the first one */
    }
    syncbox_free(&sb);
    if (!best || bfit < 0.5) return -1;
    *out = best;
    return 1;
}

/* ---------------------------------------------------- auto detection --- */

/* Mode recognition without VIS: find the 1200 Hz sync pulses, then look for a
 * regular train of them whose spacing and pulse length match a mode. */
typedef struct { long s; double len; } pulse;

static int find_pulses(const sstv_fbuf *b, long from, double off, int narrow, pulse *p, int maxp)
{
    /* wide: below 1350 Hz; narrow: 1900 Hz sync between 1800 Hz and the 2044 Hz black level */
    double ms = b->fs / 1000.0, thr = (narrow ? 1972.0 : 1350.0) + off, lo = narrow ? 1800.0 + off : -1e9;
    long h = (long)(0.5 * ms) + 1, start = -1;
    int np = 0;
    for (long i = from + h; i < b->n - h && np < maxp; i++) {
        double a = (psum(b, i + h) - psum(b, i - h)) / (2 * h);   /* 1 ms average */
        int in = a < thr && a > lo;
        if (in && start < 0) start = i;
        else if (!in && start >= 0) {
            double len = (double)(i - start);
            /* narrow modes: 8 or 9 ms syncs only - dark picture parts dip below 1972 Hz in noise */
            if (narrow ? len >= 5.5 * ms && len <= 14 * ms : len >= 3.5 * ms && len <= 24 * ms) { p[np].s = start; p[np].len = len; np++; }
            start = -1;
        }
    }
    return np;
}

/* how well the tones of the line starting at 'ls' match the mode (lower is better) */
static double tone_error(const sstv_fbuf *b, const sstv_mode *m, double ls, double off)
{
    double ms = b->fs / 1000.0, e = 0;
    int k = 0;
    for (int j = 0; j < m->nseg; j++) {
        const sstv_seg *g = &m->seg[j];
        if (g->type == SEG_SCAN || g->ms < 1.0) continue;
        double a = ls + sstv_seg_start_ms(m, j) * ms, d = g->ms * ms;
        double v = mean_rng(b, a + 0.2 * d, a + 0.8 * d);
        if (isnan(v)) continue;
        e += fabs(v - (g->freq + off)); k++;
    }
    return k ? e / k : 1e9;
}

/* Weak signals: sync pulses from the 4 ms matched filter (tone_sync). Runs above half
 * of their peak give the pulse: a window of W is half-power 0.29 W before the start and
 * 0.71 W before the end. Where both finders saw a pulse, the discriminator's wins unless
 * it is only a fragment (clicks cut it). */
static int find_pulses_tone(const sstv_fbuf *b, long from, double off, double fsync, pulse *p, int np, int maxp)
{
    double ms = b->fs / 1000.0;
    /* narrow: 7 ms, so that the 2044 Hz black level, only 144 Hz away, does not pass for sync */
    int nar = fsync == SSTV_N_SYNC;
    int W = (int)lround((nar ? 7 : 4) * ms);
    double lmin = (nar ? 5.5 : 3.5) * ms, lmax = (nar ? 14 : 24) * ms;
    if (from < 0) from = 0;
    float *V = tone_sync(b, from, b->n, W, off, fsync);
    if (!V) return np;
    long nr = b->n - from - W;
    pulse *q = malloc((size_t)maxp * sizeof *q);
    int nq = 0;
    for (long i = 0; i < nr && nq < maxp; i++) {
        if (V[i] < 0.4f) continue;
        long e = i;
        float mx = 0;
        while (e < nr && V[e] >= 0.15f) { if (V[e] > mx) mx = V[e]; e++; }
        long a = i, z = e;                  /* half of the peak */
        while (a < e && V[a] < 0.5f * mx) a++;
        while (z > a && V[z - 1] < 0.5f * mx) z--;
        double st = from + a + 0.29 * W, len = (z - a) + 0.41 * W;
        i = e;
        if (len < lmin || len > lmax) continue;
        /* a pulse, not a fluttering carrier near 1200 Hz: little of it just before and after */
        long g = (long)lround(3 * ms), b0 = a - W - g, a1 = z + W;
        if (b0 < 0 || a1 + g > nr) continue;
        double sb = 0, sa = 0;
        for (long t = 0; t < g; t++) { sb += V[b0 + t]; sa += V[a1 + t]; }
        if (sb / g > 0.5 * mx || sa / g > 0.5 * mx) continue;
        q[nq].s = (long)lround(st); q[nq].len = len; nq++;
    }
    free(V);
    /* drop discriminator fragments inside a longer tone pulse, then tone pulses that
     * are already there */
    int k = 0;
    for (int i = 0; i < np; i++) {
        int frag = 0;
        for (int j = 0; j < nq && !frag; j++)
            frag = p[i].s < q[j].s + q[j].len && q[j].s < p[i].s + p[i].len && p[i].len < 0.8 * q[j].len;
        if (!frag) p[k++] = p[i];
    }
    np = k;
    int n0 = np;
    for (int j = 0; j < nq && np < maxp; j++) {
        int dup = 0;
        for (int i = 0; i < n0 && !dup; i++) dup = p[i].s < q[j].s + q[j].len && q[j].s < p[i].s + p[i].len;
        if (!dup) p[np++] = q[j];
    }
    free(q);
    for (int i = 1; i < np; i++) {          /* back into time order */
        pulse t = p[i]; int j = i - 1;
        while (j >= 0 && p[j].s > t.s) { p[j + 1] = p[j]; j--; }
        p[j + 1] = t;
    }
    return np;
}

int sstv_auto_find(const sstv_fbuf *b, long from, double off, const sstv_mode **mode, double *t0)
{
    enum { MAXP = 4096 };
    pulse *pw = malloc(2 * MAXP * sizeof *pw), *pn = pw + MAXP, *p = pw;   /* wide, narrow sync pulses */
    int npw = find_pulses(b, from, off, 0, pw, MAXP);
    npw = find_pulses_tone(b, from, off, SSTV_F_SYNC, pw, npw, MAXP);
    const sstv_fbuf *bn = fb_for(b, 1);
    int npn = find_pulses(bn, from, off, 1, pn, MAXP);
    npn = find_pulses_tone(bn, from, off, SSTV_N_SYNC, pn, npn, MAXP);
    int np = npw;
    double ms = b->fs / 1000.0;
    if (getenv("SSTV_DEBUG")) {
        fprintf(stderr, "auto from %ld: %d wide, %d narrow pulses\n", from, npw, npn);
    }
    const sstv_mode *best = NULL;
    int bestn = 0, bestfirst = -1;
    pulse *bestp = pw;
    double bestscore = 7.0;          /* at least ~8 clean periods */

    for (int mi = 0; mi < sstv_mode_count(); mi++) {
        const sstv_mode *m = sstv_mode_at(mi);
        int nar = sstv_is_narrow(m);
        /* same timing as an earlier mode (S3 = S1 ...): cannot be told apart without VIS */
        int dup = 0;
        for (int k = 0; k < mi && !dup; k++) {
            const sstv_mode *o = sstv_mode_at(k);
            dup = sstv_is_narrow(o) == nar && fabs(sstv_line_ms(o) - sstv_line_ms(m)) < 0.01 && sstv_sync_count(o) == sstv_sync_count(m) && o->height >= m->height;
        }
        if (dup) continue;
        p = nar ? pn : pw;
        np = nar ? npn : npw;
        double sp = sstv_line_ms(m) * ms / sstv_sync_count(m);
        double sl = m->seg[sstv_sync_seg(m)].ms * ms;
        /* narrow: the narrow discriminator's longer filter and the black level close by
           make the pulses look ~3 ms longer; the period tells MC (8 ms) from MP (9 ms) anyway */
        double ltol = nar ? 4.5 * ms : fmax(1.5 * ms, 0.35 * sl);
        for (int i = 0; i < np; i++) {
            if (fabs(p[i].len - sl) > ltol) continue;
            int cnt = 1, last = i, miss = 0;
            for (int j = i + 1; j < np; j++) {
                double d = (double)(p[j].s - p[last].s);
                if (d > 3.5 * sp) break;
                double k = floor(d / sp + 0.5);
                if (k < 1 || fabs(d - k * sp) > 1.5 * ms + 0.003 * k * sp) continue;
                if (fabs(p[j].len - sl) > ltol) continue;
                if (nar && cnt == 1 && k != 1) break;   /* narrow: a train starts with two neighbours (not in the FSK header) */
                cnt++; miss += (int)k - 1; last = j;
            }
            /* missing pulses cost: a Robot 72 train must not pass for Robot 36 with every other pulse missing */
            double score = cnt - 0.7 * miss;
            if (nar && cnt >= 10) {
                /* narrow: MP110-N lines (858 ms) are two MC110-N lines (428.5 ms) plus 1 ms - pulses
                   half way between the ones of the train say that it is the faster mode */
                int extra = 0;
                for (int j = i + 1; j < last; j++) {
                    double d = (double)(p[j].s - p[i].s), k = floor(d / sp);
                    if (fabs(d - (k + 0.5) * sp) < 1.5 * ms + 0.003 * k * sp) extra++;
                }
                score -= extra;
            }
            if (cnt >= 10 && score > bestscore) { bestscore = score; bestn = cnt; best = m; bestfirst = i; bestp = p; }
            if (getenv("SSTV_DEBUG") && cnt >= 5) fprintf(stderr, "  auto %-10s pulse %ld cnt %d miss %d score %.1f\n", m->name, p[i].s, cnt, miss, score);
            if (cnt >= 10) break;           /* first good train of this mode is enough */
        }
    }
    int ok = 0;
    if (best && bestn >= 10) {
        const sstv_mode *m = best;
        p = bestp;
        double ps = (double)p[bestfirst].s;
        int si = sstv_sync_seg(m), ns = sstv_sync_count(m);
        double ls = ps - sstv_seg_start_ms(m, si) * ms;           /* pulse = first sync of a line */
        if (ns > 1) {
            /* Robot 36: is this pulse the even (R-Y) or the odd (B-Y) half? */
            double sp = sstv_line_ms(m) * ms / ns, e0 = 0, e1 = 0;
            for (int k = 0; k < 4; k++) {
                e0 += tone_error(b, m, ls + k * ns * sp, off);
                e1 += tone_error(b, m, ls - sp + (k + 1) * ns * sp, off);
            }
            if (e1 < e0) ls += sp;                                /* start at the next even line */
        }
        *mode = m;
        *t0 = ls - m->pre_sync_ms * ms;
        /* before the start of the recording (the first pulse found was right at its start):
           begin a whole line later - setting it to 0 put the line grid out of step */
        while (*t0 < 0) *t0 += sstv_line_ms(m) * ms;
        ok = 1;
    }
    free(pw);
    return ok;
}

/* ---------------------------------------------------------- line fit --- */

/* median by selection (as select_k): the line fit takes it of up to H^2 / 2 slopes in every
 * pass, where sorting was slow. Reorders v. */
static double median(double *v, int n)
{
    int k = n / 2, lo = 0, hi = n - 1;
    while (lo < hi) {
        double piv = v[lo + (hi - lo) / 2];
        int i = lo, j = hi;
        while (i <= j) {
            while (v[i] < piv) i++;
            while (v[j] > piv) j--;
            if (i <= j) { double t = v[i]; v[i] = v[j]; v[j] = t; i++; j--; }
        }
        if (k <= j) hi = j; else if (k >= i) lo = i; else break;
    }
    if (n & 1) return v[k];
    double m = v[0];                                 /* the one before it: the largest of the lower half */
    for (int i = 1; i < k; i++) if (v[i] > m) m = v[i];
    return 0.5 * (m + v[k]);
}

/* Robust fit T = a + b*K: Theil-Sen start, then least squares on inliers.
 * Returns the number of inliers. */
static int fit_robust(const int *K, const double *T, int n, double tol, double *a, double *b)
{
    if (n < 2) return 0;
    int npair = 0, cap = n * (n - 1) / 2;
    double *tmp = malloc((size_t)(cap > n ? cap : n) * sizeof(double));
    for (int i = 0; i < n; i++)
        for (int j = i + 1; j < n; j++)
            if (K[j] - K[i] >= 4) tmp[npair++] = (T[j] - T[i]) / (K[j] - K[i]);
    if (npair == 0) { free(tmp); return 0; }
    double bb = median(tmp, npair);
    for (int i = 0; i < n; i++) tmp[i] = T[i] - bb * K[i];
    double aa = median(tmp, n);
    free(tmp);

    int cnt = 0;
    for (int it = 0; it < 2; it++) {
        double sk = 0, st = 0, skk = 0, skt = 0;
        cnt = 0;
        for (int i = 0; i < n; i++) {
            if (fabs(T[i] - (aa + bb * K[i])) > tol) continue;
            sk += K[i]; st += T[i]; skk += (double)K[i] * K[i]; skt += K[i] * T[i];
            cnt++;
        }
        double den = cnt * skk - sk * sk;
        if (cnt < 2 || den <= 0) break;
        bb = (cnt * skt - sk * st) / den;
        aa = (st - bb * sk) / cnt;
    }
    *a = aa;
    *b = bb;
    return cnt;
}

/* ------------------------------------------------------------ decode --- */

/* ------------------------------------------------------ noise removal --- */

static int med3(int a, int b, int c)
{
    if (a > b) { int t = a; a = b; b = t; }
    if (b > c) b = c;
    return a > b ? a : b;
}

/* Interference hits a picture along its lines (time runs along a line), so a
 * damaged pixel stands out from its upper and lower neighbours, which were sent
 * a whole line earlier/later. A pixel is replaced by the vertical median only if
 * it is an outlier both vertically and horizontally: thin vertical lines (equal
 * up/down) and thin horizontal lines (equal left/right) are left alone. */
static void despeckle(unsigned char *pl, int w, int h, int thr, const unsigned char *rows_ok)
{
    unsigned char *src = malloc((size_t)w * h);
    for (int pass = 0; pass < 2; pass++) {
        memcpy(src, pl, (size_t)w * h);
        for (int y = 1; y < h - 1; y++) {
            if (!rows_ok[y - 1] || !rows_ok[y] || !rows_ok[y + 1]) continue;
            const unsigned char *u = src + (size_t)(y - 1) * w, *c = src + (size_t)y * w, *d = src + (size_t)(y + 1) * w;
            unsigned char *o = pl + (size_t)y * w;
            for (int x = 1; x < w - 1; x++) {
                int p = c[x], mv = med3(u[x], p, d[x]), mh = med3(c[x - 1], p, c[x + 1]);
                if (abs(p - mv) > thr && abs(p - mh) > thr) o[x] = (unsigned char)mv;
            }
        }
    }
    free(src);
}

image *sstv_decode(const sstv_fbuf *b, const sstv_mode *m, double t0, double off, sstv_rxinfo *info)
{
    return sstv_decode_ex(b, m, t0, off, 0, info);
}

/* per line: 0 = the normal filter, 1 = the narrow one. Full below SOFT_SNR, none above
 * SHARP_SNR, from the median sync SNR of the lines around it. NULL: all 0. */
#define SOFT_SNR  14.0
#define SHARP_SNR 22.0
#define SOFT_AVG  6                  /* lines on each side */
static float *soft_weights(const sstv_fbuf *b, double a, double bb, int W, int H, double off, double fsync)
{
    if (fabs(off) > 200) return NULL;           /* far off tune the narrow filter would cut */
    int len = (int)lround(0.8 * W), max = (int)lround(0.005 * b->fs);
    if (len > max) len = max;
    double *d = malloc((size_t)H * sizeof(double));
    float *w = calloc((size_t)H, sizeof(float));
    if (!d || !w) { free(d); free(w); return NULL; }
    for (int k = 0; k < H; k++) {
        double v = sync_purity(b, (long)lround(a + bb * k + 0.1 * W), len, off, fsync);
        d[k] = v < 0 ? NAN : purity_snr(v, len, b->fs);
    }
    for (int k = 0; k < H; k++) {
        double near_[2 * SOFT_AVG + 1];
        int n = 0;
        for (int j = k - SOFT_AVG; j <= k + SOFT_AVG; j++) if (j >= 0 && j < H && !isnan(d[j])) near_[n++] = d[j];
        if (!n) continue;
        double s = (SHARP_SNR - median_d(near_, n)) / (SHARP_SNR - SOFT_SNR);
        w[k] = (float)(s < 0 ? 0 : s > 1 ? 1 : s);
    }
    free(d);
    return w;
}

image *sstv_decode_ex(const sstv_fbuf *b, const sstv_mode *m, double t0, double off, int flags, sstv_rxinfo *info)
{
    return sstv_decode_next(b, m, t0, off, flags, info, NULL, 0, 0, 0);
}

image *sstv_decode_next(const sstv_fbuf *b, const sstv_mode *m, double t0, double off, int flags, sstv_rxinfo *info,
                        sstv_track *track, int kept, double ppm, double tol)
{
    b = fb_for(b, sstv_is_narrow(m));
    double ms = b->fs / 1000.0;
    double Ln = sstv_line_ms(m) * ms;              /* nominal line, samples */
    int si = sstv_sync_seg(m), H = sstv_nlines(m), Wd = m->width;   /* H: transmitted lines */
    double sync_in_line = sstv_seg_start_ms(m, si);
    int W = (int)lround(m->seg[si].ms * ms);
    if (W < 1) W = 1;

    syncbox sb;
    /* no VIS: measure the mistuning on the sync pulses. Narrow modes: always, as 1 Hz is a grey
     * level there and noise pulls the 1900 Hz leader of their header towards the band centre */
    int vis_off = !isnan(off), measure_off = !vis_off || sstv_is_narrow(m);
    if (!vis_off) off = 0;
    double fsync = sstv_f_sync(m), fblack = sstv_f_black(m), fwhite = sstv_f_white(m);
    syncbox_init(&sb, b, (long)(t0 - 50 * ms), (long)(t0 + (H + 2) * Ln * 1.02), W, off, fsync, fblack, track);

    /* model: sync of line k starts at a + bb*k */
    double a = t0 + (m->pre_sync_ms + sync_in_line) * ms, bb = Ln;
    double win = 0.03 * Ln;
    if (win < 4 * ms) win = 4 * ms;

    int *K = malloc((size_t)H * sizeof(int));
    double *T = malloc((size_t)H * sizeof(double));
    int np = 0, last_sync = -1;
    double sk = 0, st = 0, skk = 0, skt = 0;

    /* pass 1: track the sync pulses line by line */
    for (int k = 0; k < H; k++) {
        double pred = a + bb * k, v;
        long p = syncbox_peak(&sb, (long)(pred - win), (long)(pred + win), &v);
        if (p < 0 || v < 0.6) continue;
        last_sync = k;
        K[np] = k;
        T[np] = (double)p;
        np++;
        sk += k; st += p; skk += (double)k * k; skt += (double)k * p;
        if (np >= 8 && K[np - 1] - K[0] >= 8) {
            double den = np * skk - sk * sk;
            double nb = (np * skt - sk * st) / den;
            if (fabs(nb / Ln - 1) < 0.01) { bb = nb; a = (st - bb * sk) / np; }
        } else {
            a = st / np - bb * sk / np;   /* keep nominal slope, fix offset */
        }
    }

    /* pass 2: robust final fit -> slant correction */
    int used = 0;
    if (np >= 8) {
        double fa, fb;
        used = fit_robust(K, T, np, 1.5 * ms, &fa, &fb);
        if (used >= 8 && fabs(fb / Ln - 1) < 0.01) { a = fa; bb = fb; }
        else used = 0;
    }
    if (used >= 8) {
        /* last line whose sync fits the line model: foreign pulses (another station
         * starting with a different line rate) must not keep a finished picture alive */
        unsigned char *in = calloc((size_t)H, 1);
        for (int i = 0; i < np; i++) if (fabs(T[i] - (a + bb * K[i])) <= 1.5 * ms) in[K[i]] = 1;
        int ls = -1;
        for (int k = 0; k < H; k++) {
            if (!in[k]) continue;
            int run = 0;
            for (int j = k - 4; j <= k; j++) run += j >= 0 && in[j];
            if (run >= 3 || k < 4) ls = k;           /* sporadic coincidences do not count */
        }
        free(in);
        last_sync = ls;
    }
    if (measure_off && np >= 8) {
        /* from the spectrum of the sync pulses that fit the line model; without the
         * baseband: the mean frequency in their middle (pulled towards the band centre
         * in heavy noise) */
        double *ps = malloc((size_t)np * sizeof(double));
        int nps = 0, len = (int)lround(0.8 * W), cap = (int)lround(0.015 * b->fs);
        if (len > cap) len = cap;
        double acc = 0; int cnt = 0;
        for (int i = 0; i < np; i++) {
            if (fabs(T[i] - (a + bb * K[i])) > 1.5 * ms) continue;
            ps[nps++] = a + bb * K[i] + 0.1 * W;
            double v = mean_rng(b, T[i] + 0.2 * W, T[i] + 0.8 * W);
            if (!isnan(v)) { acc += v; cnt++; }
        }
        double so = sync_spectrum_offset(b, ps, nps, len, fsync);
        free(ps);
        if (!isnan(so)) off = so;
        else if (cnt >= 8 && !vis_off) off = acc / cnt - fsync;
    }
    /* signal/noise: how pure the 1200 Hz tone is in the middle of the fitted sync pulses */
    double snr = NAN;
    if (b->y && np >= 8) {
        int len = (int)lround(0.8 * W), max = (int)lround(0.005 * b->fs);
        if (len > max) len = max;
        double *pv = malloc((size_t)np * sizeof(double));
        int nv = 0;
        for (int i = 0; i < np; i++) {
            if (fabs(T[i] - (a + bb * K[i])) > 1.5 * ms) continue;
            double v = sync_purity(b, (long)lround(a + bb * K[i] + 0.1 * W), len, off, fsync);
            if (v >= 0) pv[nv++] = v;
        }
        if (nv >= 8) snr = purity_snr(median_d(pv, nv), len, b->fs);
        free(pv);
    }
    /* the same for every line on its fitted sync position: shows fades (QSB) line by line */
    int nlq = 0;
    unsigned char *lq = info ? info->lq : NULL;
    if (lq) memset(lq, 0, sizeof info->lq);
    if (lq && b->y && np >= 8) {
        int len = (int)lround(0.8 * W), max = (int)lround(0.005 * b->fs);
        if (len > max) len = max;
        nlq = H < (int)sizeof info->lq ? H : (int)sizeof info->lq;
        for (int k = 0; k < nlq; k++) {
            double v = sync_purity(b, (long)lround(a + bb * k + 0.1 * W), len, off, fsync);
            if (v < 0) continue;
            double d = purity_snr(v, len, b->fs);
            int q = (int)lround(d) + 20;
            lq[k] = (unsigned char)(q < 1 ? 1 : q > 80 ? 80 : q);
        }
    }
    /* how much of each line comes from the narrower filter: by the SNR around it (QSB) */
    float *soft = b->soft && b->y && np >= 8 ? soft_weights(b, a, bb, W, H, off, fsync) : NULL;
    free(K);
    free(T);
    if (!track) syncbox_free(&sb);

    /* pass 3: render, every segment scaled with the measured line period.
     * Values go into per-channel planes (RGB, or Y/Cr/Cb for PD) first. */
    double r = bb / Ln;
    double clock_ppm = (Ln / bb - 1) * 1e6;
    /* kept lines are left out, except the last two: despeckle looks two rows up */
    int k0 = kept > 2 && !(fabs(clock_ppm - ppm) > tol) ? kept - 2 : 0;
    if (k0 > H) k0 = H;
    int ycc = sstv_is_ycc(m);
    size_t plane = (size_t)Wd * m->height;
    unsigned char *pl = calloc(3 * plane, 1);      /* [ch][row][x], ch: R/G/B or Y/Cr/Cb */
    if (ycc) memset(pl + plane, 128, 2 * plane);    /* neutral chroma: lines not received yet stay black */
    for (int k = k0; k < H; k++) {
        double s = a + bb * k;
        for (int j = 0; j < m->nseg; j++) {
            const sstv_seg *g = &m->seg[j];
            if (g->type != SEG_SCAN) continue;
            int ch = ycc ? (int)g->ch - (int)CH_Y : (int)g->ch;
            double st0 = s + (sstv_seg_start_ms(m, j) - sync_in_line) * ms * r;
            double pd = g->ms * ms * r / Wd;
            for (int x = 0; x < Wd; x++) {
                double f = avg_frac(b, st0 + x * pd, st0 + (x + 1) * pd);
                if (isnan(f)) continue;                   /* not received yet: keep black */
                if (soft && soft[k] > 0) {
                    double g2 = avg_frac(b->soft, st0 + x * pd, st0 + (x + 1) * pd);
                    if (!isnan(g2)) f += soft[k] * (g2 - f);
                }
                double v = (f - off - fblack) * 255.0 / (fwhite - fblack);
                unsigned char u = (unsigned char)(v < 0 ? 0 : v > 255 ? 255 : v + 0.5);
                /* luma/RGB scan belongs to one row; PD chroma is shared by all rows */
                for (int rr = 0; rr < m->rows; rr++) {
                    if (ch == 0 && ycc && rr != g->row) continue;
                    if (!ycc && rr != g->row) continue;
                    pl[ch * plane + (size_t)(k * m->rows + rr) * Wd + x] = u;
                }
            }
            /* the filter smears the next tone (sync, separator) into the last pixel(s) of a scan,
             * which shows as a coloured column at the right edge: repeat the inner pixel */
            if (Wd > 3 && !isnan(avg_frac(b, st0 + (Wd - 1) * pd, st0 + Wd * pd)))
                for (int rr = 0; rr < m->rows; rr++) {
                    if ((ch == 0 || !ycc) && rr != g->row) continue;
                    unsigned char *row = pl + ch * plane + (size_t)(k * m->rows + rr) * Wd;
                    if (ycc && ch != 0) row[Wd - 1] = row[Wd - 2] = row[Wd - 3];   /* chroma: half-rate, 2 px */
                    else row[Wd - 1] = row[Wd - 2];
                }
        }
    }
    free(soft);
    if (flags & SSTV_NR) {
        /* only rows that have been received (an unreceived row reads as all 0) */
        unsigned char *ok = calloc((size_t)m->height, 1);
        for (int k = k0; k < H; k++) {
            double s = a + bb * k + (sstv_line_ms(m) - sstv_seg_start_ms(m, si)) * ms * r;   /* line end */
            if (s <= b->n) for (int rr = 0; rr < m->rows; rr++) ok[k * m->rows + rr] = 1;
        }
        for (int ch = 0; ch < 3; ch++) despeckle(pl + ch * plane, Wd, m->height, ycc && ch ? 28 : 40, ok);
        free(ok);
    }
    image *img = image_new(Wd, m->height);
    for (size_t i = (size_t)(k0 * m->rows) * Wd; i < plane; i++) {
        unsigned char *px = img->px + i * 3;
        if (ycc) sstv_mode_ycc_to_rgb(m, pl[i], pl[plane + i], pl[2 * plane + i], px);
        else { px[0] = pl[i]; px[1] = pl[plane + i]; px[2] = pl[2 * plane + i]; }
    }
    free(pl);

    if (info) {
        info->syncs = used;
        info->line_ms = bb / ms;
        info->clock_ppm = clock_ppm;
        info->end = a - sync_in_line * ms * r + bb * H;
        info->last_sync = last_sync;
        info->offset = off;
        info->snr = snr;
        info->nlq = nlq;
    }
    return img;
}
