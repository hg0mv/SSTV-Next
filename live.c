/* live.c - real-time SSTV receiver engine
 *
 * The demodulated frequency stream is kept in one growing buffer together
 * with its prefix sums, so the same offline functions (VIS search, sync
 * tracking, robust slant fit, rendering) work on live data. While an image
 * is coming in it is re-decoded twice a second: every pass refits the line
 * period over all sync pulses received so far, so the slant correction gets
 * better as the image grows and the finished image is fully corrected.
 */
#define _POSIX_C_SOURCE 200809L
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <strings.h>
#include <math.h>
#include <time.h>
#ifndef _WIN32
#include <stdint.h>
#include <unistd.h>
#include <sys/mman.h>
#endif
#include "live.h"
#include "tones.h"
#include "demod.h"
#include "rx.h"
#include "imgio.h"
#include "combine.h"
#include "drm_rx.h"
#include "nds_rx.h"
#include "jp2.h"
#include "fskid.h"

#define RING        (1 << 19)     /* capture -> engine, ~47 s at 11025 Hz */
#define SLICE       1024          /* most samples worked on in one step (~93 ms) */
#define NSAVED      8
#define KEEP_S      30            /* seconds of sound kept for the search during a reception */
#define NREC        8           /* receptions kept for combining */
#define REC_MAX_AGE (3 * 3600)  /* s */

struct live {
    double fs;
    pthread_t th;
    atomic_int run, mute, stop_req, reset_req, nr;

    /* capture thread -> engine */
    pthread_mutex_t rmx;
    float *ring;
    unsigned long wr, rd;
    double file_t0;      /* recording start (WAV input) for picture times; 0: the clock (under omx) */
    long long fed;       /* samples taken since the last reset (engine) */

    /* engine only */
    fmdemod *dm;
    fmdemod *dmn;        /* narrow-mode discriminator (MP73-N ...) */
    float  *nf, *nY;     /* its output and baseband, delayed ndel samples more than f */
    double *nP;
    fmdemod *dms;        /* the weak-signal discriminator (same delay as dm) */
    float  *sf;
    double *sP;
    long    ndel;
    tonespec *ts;        /* tone powers for weak VIS headers */
    float  *Y;           /* complex baseband of f (re, im) */
    float  *T;           /* rows of TS_NB powers, row i = absolute row tbase + i */
    long    tn, tcap, tbase;
    long    abs0;        /* absolute index of f[0] */
    /* the last saved analog picture: the FSK ID after it is added to its file */
    image  *last_img;
    char    last_path[300], last_meta[1600];
    /* recent analog receptions: the same picture received again is combined with them */
    struct { image *img; char mode[16], path[300]; time_t t; float *rq; } rec[NREC];
    int     nrec;
    time_t  last_saved;
    double  own_ppm;     /* own sound card clock (live_set_clock), NAN unknown */
    double  drm_clk;     /* the value the digital receiver was given */
    int     drm_clk_set;
    float  *f;
    double *P;               /* prefix sums of f, as in sstv_fbuf (nP, sP: of nf, sf) */
    double  ps, nps, sps;    /* the sums of all n samples */
    long    n, cap;
    long    search_from;
    long    sync_from;       /* syncs before this belong to an old image */
    long    last_auto;       /* last automatic (no VIS) search */
    int     pending;         /* damaged VIS found, waiting for sync pulses to tell the mode */
    int     vchk;            /* picture started from a VIS: confirm the mode with the syncs */
    image  *frz;             /* lines already shown stay as they were (see keep_lines) */
    int     frz_lines;
    double  frz_ppm;
    sstv_vis vis;            /* that VIS */
    long    last_work;
    double  work_s;          /* how long the last pass over the picture took, s */
    long    forgot;          /* rx_forget has given back the samples before this */
    int     muted_now;
    drm_rx  drm;
    int     drm_shown; long drm_shown_at;
    nds_rx  nds;
    int     nds_shown;       /* blocks in the preview shown */
    nds_request nds_ask, nds_got;                    /* omx: ours for the file being received, the last one heard */
    int     nds_id;          /* file being received, -1 none */
    double  nds_hint_t;      /* last "sync found" message, s */
    char    nds_announced[13];
    fskid_rx fid;
    char    drm_announced[12];
    char    bsr_req[4096]; int bsr_req_len; int bsr_have;     /* omx */
    unsigned bsr_tid; int bsr_list[4096]; int bsr_n; char bsr_from[10];   /* omx */
    double  t0, off;
    time_t  started;
    /* a picture cut by a fade-out ("signal lost") waits here until its expected end: when the
       same mode comes back in step with it, the picture continues instead of a new one */
    struct {
        int on;
        const sstv_mode *m;
        double t0, off, start, bb;       /* decoder start, line 0 position, samples per line */
        double end;                      /* where the picture would end */
        int vis, got;
        time_t started;
        image *img;                      /* what arrived before the fade, saved if nothing comes */
        char meta[1600];
        live_status st;
    } rs;

    /* shared with the UI (omx) */
    pthread_mutex_t omx;
    const sstv_mode *force;
    char    dir[256];
    image  *img;
    unsigned gen;
    live_status st;
    char    saved[NSAVED][300];
    int     sv_head, sv_tail;
};

/* ------------------------------------------------------------- buffer --- */

static void buf_append(live *l, float y, float yn, float ys)
{
    if (l->n + 1 >= l->cap) {
        long nc = l->cap ? l->cap * 2 : (long)(l->fs * 60);
        l->f = realloc(l->f, (size_t)nc * sizeof(float));
        l->P = realloc(l->P, ((size_t)nc / SSTV_PSTEP + 1) * sizeof(double));
        l->Y = realloc(l->Y, (size_t)nc * 2 * sizeof(float));
        l->nf = realloc(l->nf, (size_t)nc * sizeof(float));
        l->nP = realloc(l->nP, ((size_t)nc / SSTV_PSTEP + 1) * sizeof(double));
        l->nY = realloc(l->nY, (size_t)nc * 2 * sizeof(float));
        l->sf = realloc(l->sf, (size_t)nc * sizeof(float));
        l->sP = realloc(l->sP, ((size_t)nc / SSTV_PSTEP + 1) * sizeof(double));
        if (!l->cap) l->P[0] = l->nP[0] = l->sP[0] = 0;
        l->cap = nc;
    }
    l->f[l->n] = y;
    fmdemod_baseband(l->dm, &l->Y[2 * l->n], &l->Y[2 * l->n + 1]);
    l->ps += y;
    l->nf[l->n] = yn;
    fmdemod_baseband(l->dmn, &l->nY[2 * l->n], &l->nY[2 * l->n + 1]);
    l->nps += yn;
    l->sf[l->n] = ys;
    l->sps += ys;
    l->n++;
    if (l->n % SSTV_PSTEP == 0) {
        long j = l->n / SSTV_PSTEP;
        l->P[j] = l->ps; l->nP[j] = l->nps; l->sP[j] = l->sps;
    }
}

/* Gives the memory of the whole pages in p[from, to) (bytes) back to the system. The
 * addresses stay valid (they read as 0 until written again), so no index changes. */
static void mem_forget(void *p, size_t from, size_t to)
{
#if !defined(_WIN32) && defined(MADV_DONTNEED)
    uintptr_t pg = (uintptr_t)sysconf(_SC_PAGESIZE);
    uintptr_t a = ((uintptr_t)p + from + pg - 1) / pg * pg, b = ((uintptr_t)p + to) / pg * pg;
    if (p && b > a) madvise((void *)a, b - a, MADV_DONTNEED);
#else
    (void)p; (void)from; (void)to;
#endif
}

/* the same for samples [a, b) of the wide (f, sf) or the narrow-mode (nf) stream */
static void buf_forget(live *l, int narrow, long a, long b)
{
    if (a < 0) a = 0;
    if (b > l->cap) b = l->cap;
    if (b <= a) return;
    const size_t F = sizeof(float), D = sizeof(double);
    size_t i = (size_t)a, j = (size_t)b, pi = i / SSTV_PSTEP + 1, pj = j / SSTV_PSTEP;
    if (narrow) {
        mem_forget(l->nf, i * F, j * F);
        mem_forget(l->nY, i * 2 * F, j * 2 * F);
        mem_forget(l->nP, pi * D, pj * D);
    } else {
        mem_forget(l->f, i * F, j * F);
        mem_forget(l->Y, i * 2 * F, j * 2 * F);
        mem_forget(l->P, pi * D, pj * D);
        mem_forget(l->sf, i * F, j * F);
        mem_forget(l->sP, pi * D, pj * D);
    }
}

/* During a reception only the stream the picture is decoded from is needed back to its
 * start. The other one and the tone rows only serve to find the next header or the syncs
 * of the next picture, which looks back less than KEEP_S (a lost signal is noticed after
 * 8 s or 10 lines, the automatic search goes back 15 s). Done every 5 s of sound. Not
 * before the mode is confirmed: it may still change to one of the other stream. */
static void rx_forget(live *l, const sstv_mode *m)
{
    long old = l->n - (long)(KEEP_S * l->fs);
    if (l->vchk || old < l->forgot + (long)(5 * l->fs)) return;
    buf_forget(l, !sstv_is_narrow(m), l->forgot, old);
    l->forgot = old;
    long r = l->tn - KEEP_S * 1000L;                  /* (one row per ms) */
    if (r > 0) {
        memmove(l->T, l->T + (size_t)r * TS_NB, (size_t)(l->tn - r) * TS_NB * sizeof(float));
        l->tn -= r; l->tbase += r;
    }
}

/* drop the first k samples (the prefix sums are made again from 0) */
static void buf_trim(live *l, long k)
{
    if (k <= 0) return;
    if (k > l->n) k = l->n;
    memmove(l->f, l->f + k, (size_t)(l->n - k) * sizeof(float));
    memmove(l->Y, l->Y + 2 * k, (size_t)(l->n - k) * 2 * sizeof(float));
    l->ps = sstv_psum_make(l->P, l->f, l->n - k);
    memmove(l->nf, l->nf + k, (size_t)(l->n - k) * sizeof(float));
    memmove(l->nY, l->nY + 2 * k, (size_t)(l->n - k) * 2 * sizeof(float));
    l->nps = sstv_psum_make(l->nP, l->nf, l->n - k);
    memmove(l->sf, l->sf + k, (size_t)(l->n - k) * sizeof(float));
    l->sps = sstv_psum_make(l->sP, l->sf, l->n - k);
    buf_forget(l, 0, l->n - k, l->n); buf_forget(l, 1, l->n - k, l->n);   /* what the move left behind */
    l->forgot = 0;
    l->n -= k;
    l->abs0 += k;
    {   /* tone rows older than the buffer (a few ms of margin) */
        long keep = (long)floor(l->abs0 * 1000.0 / l->fs) - 30, d = keep - l->tbase;
        if (d > l->tn) d = l->tn;
        if (d > 0) {
            memmove(l->T, l->T + (size_t)d * TS_NB, (size_t)(l->tn - d) * TS_NB * sizeof(float));
            mem_forget(l->T, (size_t)(l->tn - d) * TS_NB * sizeof(float), (size_t)l->tn * TS_NB * sizeof(float));
            l->tn -= d; l->tbase += d;
        }
    }
    l->search_from -= k; if (l->search_from < 0) l->search_from = 0;
    l->sync_from -= k; if (l->sync_from < 0) l->sync_from = 0;
    l->last_auto -= k; if (l->last_auto < 0) l->last_auto = 0;
    l->last_work -= k; if (l->last_work < 0) l->last_work = 0;
    l->t0 -= (double)k;
    if (l->rs.on) { l->rs.t0 -= (double)k; l->rs.start -= (double)k; l->rs.end -= (double)k; }
}

static void tone_row(live *l, float x)
{
    float row[TS_NB];
    long j = ts_process(l->ts, x, row);
    if (j < 0) return;
    if (l->tn == 0) l->tbase = j;
    long i = j - l->tbase;
    if (i < 0) return;
    if (i + 1 > l->tcap) {
        long nc = l->tcap ? l->tcap * 2 : 60000;
        while (nc < i + 1) nc *= 2;
        l->T = realloc(l->T, (size_t)nc * TS_NB * sizeof(float));
        l->tcap = nc;
    }
    for (long r = l->tn; r < i; r++) memset(l->T + (size_t)r * TS_NB, 0, TS_NB * sizeof(float));
    memcpy(l->T + (size_t)i * TS_NB, row, sizeof row);
    l->tn = i + 1;
}

/* nb: the narrow-mode buffer, shifted by its longer filter delay so that its sample i is
 * at the same time as sample i of b */
static void fbuf_of(const live *l, sstv_fbuf *b, sstv_fbuf *nb, sstv_fbuf *sb)
{
    memset(b, 0, sizeof *b);
    b->f = l->f; b->n = l->n; b->fs = l->fs; b->P = l->P;
    b->T = l->T; b->tn = l->tn; b->y = l->Y; b->tstep = l->fs / 1000.0;
    b->t0f = l->tbase * b->tstep - (double)l->abs0;
    b->fc = FM_CENTER;
    memset(sb, 0, sizeof *sb);
    sb->f = l->sf; sb->n = l->n; sb->fs = l->fs; sb->P = l->sP;
    b->soft = l->sf ? sb : NULL;
    long k = l->ndel;
    if (l->n > k && l->nf) {
        memset(nb, 0, sizeof *nb);
        nb->f = l->nf + k; nb->n = l->n - k; nb->fs = l->fs; nb->P = l->nP; nb->p0 = k;
        nb->y = l->nY + 2 * k; nb->tstep = b->tstep; nb->fc = fmdemod_center(l->dmn);
        b->nb = nb;
    }
}

/* ------------------------------------------------------------ publish --- */

static void set_msg(live *l, const char *m)
{
    pthread_mutex_lock(&l->omx);
    snprintf(l->st.msg, sizeof l->st.msg, "%s", m);
    pthread_mutex_unlock(&l->omx);
}

static void publish(live *l, image *img, const live_status *st)
{
    pthread_mutex_lock(&l->omx);
    if (img) { image_free(l->img); l->img = img; l->gen++; }
    char msg[sizeof l->st.msg];
    memcpy(msg, l->st.msg, sizeof msg);
    l->st = *st;
    memcpy(l->st.msg, msg, sizeof msg);
    pthread_mutex_unlock(&l->omx);
}

/* the time now: the clock, or for a WAV recording the time in the recording */
static time_t lnow(live *l)
{
    pthread_mutex_lock(&l->omx); double t0 = l->file_t0; pthread_mutex_unlock(&l->omx);
    return t0 > 0 ? (time_t)(t0 + l->fed / l->fs) : time(NULL);
}

/* reception data stored in the PNG (imgio: tEXt "SSTVNext") */
static void make_meta(live *l, const live_status *st, const sstv_rxinfo *info, char *out, size_t n)
{
    struct tm g; gmtime_r(&l->started, &g);
    char ts[32]; strftime(ts, sizeof ts, "%Y-%m-%dT%H:%M:%SZ", &g);
    pthread_mutex_lock(&l->omx); double own = l->own_ppm; pthread_mutex_unlock(&l->omx);
    /* ppm: the sender's clock (ours taken off), rxppm: ours */
    int o = snprintf(out, n, "mode=%s;vis=%d;utc=%s;lines=%d/%d;sync=%d;offset=%.0f;ppm=%.0f",
                     st->mode->id, st->vis, ts, st->lines, st->lines_total, st->syncs, st->offset,
                     isnan(own) ? st->clock_ppm : st->clock_ppm - own);
    if (!isnan(own) && o > 0 && (size_t)o < n) o += snprintf(out + o, n - o, ";rxppm=%.0f", own);
    if (!isnan(st->snr) && o > 0 && (size_t)o < n) o += snprintf(out + o, n - o, ";snr=%.1f", st->snr);
    if (info && info->nlq && o > 0 && (size_t)o + 8 < n) {      /* signal/noise of every line */
        o += snprintf(out + o, n - o, ";q=");
        if ((size_t)o < n) cmb_q_encode(info->lq, info->nlq, out + o, n - o);
    }
}

static void push_saved(live *l, const char *path)
{
    pthread_mutex_lock(&l->omx);
    snprintf(l->saved[l->sv_head % NSAVED], sizeof l->saved[0], "%s", path);
    l->sv_head++;
    if (l->sv_head - l->sv_tail > NSAVED) l->sv_tail = l->sv_head - NSAVED;
    pthread_mutex_unlock(&l->omx);
}

/* keep a reception for combining (the oldest one goes); takes rq over */
static void rec_add(live *l, const image *img, const sstv_mode *m, const char *path, float *rq, time_t now)
{
    if (l->nrec == NREC) {
        image_free(l->rec[0].img); free(l->rec[0].rq);
        memmove(&l->rec[0], &l->rec[1], (NREC - 1) * sizeof l->rec[0]);
        l->nrec--;
    }
    int j = l->nrec++;
    l->rec[j].img = image_new(img->w, img->h);
    memcpy(l->rec[j].img->px, img->px, (size_t)img->w * img->h * 3);
    snprintf(l->rec[j].mode, sizeof l->rec[j].mode, "%s", m->id);
    snprintf(l->rec[j].path, sizeof l->rec[j].path, "%s", path);
    l->rec[j].t = now;
    l->rec[j].rq = rq;
}

/* The same picture received before (ISS events, nets: sent again and again)? Then all
 * copies are combined into <first copy>_combined.png, which gets better with every
 * reception, and shown. The new reception is kept for the next time. */
static void combine_recent(live *l, const image *img, const sstv_mode *m, const char *path, const char *meta)
{
    time_t now = lnow(l);
    image *use[NREC + 1];
    const float *uq[NREC + 1];
    int dx[NREC + 1], dy[NREC + 1], idx[NREC + 1], n = 0;
    use[0] = (image *)img; idx[0] = -1; dx[0] = dy[0] = 0;
    float *rq = NULL;
    char q[1100];
    if (img_meta_get(meta, "q", q, sizeof q)) {
        rq = malloc(img->h * sizeof(float));
        if (!cmb_q_rows(q, img->h, 0, rq)) { free(rq); rq = NULL; }
    }
    uq[0] = rq;
    n = 1;
    for (int i = 0; i < l->nrec; i++) {
        if (strcmp(l->rec[i].mode, m->id) || now - l->rec[i].t > REC_MAX_AGE) continue;
        int x, y; double sc;
        if (!cmb_match(img, l->rec[i].img, &x, &y, &sc)) continue;
        use[n] = l->rec[i].img; uq[n] = l->rec[i].rq; dx[n] = x; dy[n] = y; idx[n] = i; n++;
    }
    if (n >= 2) {
        /* the frame of the copy with the most rows (a partial or late copy fits into it) */
        int r = 0, best = -1;
        for (int i = 0; i < n; i++) { int k = cmb_rows(use[i]); if (k > best) { best = k; r = i; } }
        int rx = dx[r], ry = dy[r];
        image *u2[NREC + 1]; const float *q2[NREC + 1]; int dx2[NREC + 1], dy2[NREC + 1], k = 0, haveq = 0;
        u2[k] = use[r]; q2[k] = uq[r]; dx2[k] = dy2[k] = 0; k++;
        for (int i = 0; i < n; i++) {
            if (i == r) continue;
            u2[k] = use[i]; q2[k] = uq[i]; dx2[k] = dx[i] - rx; dy2[k] = dy[i] - ry; k++;
        }
        for (int i = 0; i < k; i++) haveq += q2[i] != NULL;
        image *out = cmb_merge_q(u2, dx2, dy2, haveq == k ? q2 : NULL, k);
        /* name: the earliest copy's file + _combined */
        const char *first = path;
        time_t ft = now;
        for (int i = 1; i < n; i++) if (l->rec[idx[i]].t < ft) { ft = l->rec[idx[i]].t; first = l->rec[idx[i]].path; }
        char cp[320];
        snprintf(cp, sizeof cp, "%s", first);
        char *dot = strstr(cp, "_part.png");
        if (!dot) dot = strstr(cp, ".png");
        if (dot) snprintf(dot, cp + sizeof cp - dot, "_combined.png");
        struct tm g; gmtime_r(&now, &g);
        char ts[32], cm[200];
        strftime(ts, sizeof ts, "%Y-%m-%dT%H:%M:%SZ", &g);
        snprintf(cm, sizeof cm, "mode=%s;utc=%s;combined=%d", m->id, ts, n);
        char msg[120];
        if (img_save_png_meta(cp, out, cm) == 0) {
            push_saved(l, cp);
            snprintf(msg, sizeof msg, "Received again: %d copies combined -> %.70s", n, strrchr(cp, '/') ? strrchr(cp, '/') + 1 : cp);
            live_status st;
            pthread_mutex_lock(&l->omx); st = l->st; pthread_mutex_unlock(&l->omx);
            st.combined = n;
            publish(l, out, &st);                   /* show the combined picture (publish owns it) */
            set_msg(l, msg);
        } else image_free(out);
    }
    rec_add(l, img, m, path, rq, now);
}

/* where the picture started now is saved: <rx dir>/<start UTC>_<mode>[_part].png */
static void pic_path(live *l, const sstv_mode *m, int partial, char *dir, size_t dn, char *path, size_t pn)
{
    pthread_mutex_lock(&l->omx); snprintf(dir, dn, "%s", l->dir); pthread_mutex_unlock(&l->omx);
    struct tm g; gmtime_r(&l->started, &g);
    char name[64];
    strftime(name, sizeof name, "%Y%m%d_%H%M%SZ", &g);
    snprintf(path, pn, "%.200s/%s_%s%s.png", dir, name, m->id, partial ? "_part" : "");
}

/* A picture that did not arrive whole is not saved (only Save now saves one), but it
 * is kept in memory: when the same picture is received again in full, it still helps
 * the combined copy. */
static void keep_unsaved(live *l, const image *img, const sstv_mode *m, const char *meta)
{
    char dir[256], path[300], q[1100];
    pic_path(l, m, 1, dir, sizeof dir, path, sizeof path);
    float *rq = NULL;
    if (meta && img_meta_get(meta, "q", q, sizeof q)) {
        rq = malloc(img->h * sizeof(float));
        if (!cmb_q_rows(q, img->h, 0, rq)) { free(rq); rq = NULL; }
    }
    rec_add(l, img, m, path, rq, lnow(l));
}

static void save_image(live *l, const image *img, const sstv_mode *m, int partial, const char *meta)
{
    char dir[256], path[300];
    pic_path(l, m, partial, dir, sizeof dir, path, sizeof path);
    mkdir_p(dir);
    char msg[120];
    if (img_save_png_meta(path, img, meta) == 0) {
        push_saved(l, path);
        snprintf(msg, sizeof msg, "Saved %.100s", strrchr(path, '/') + 1);
        image_free(l->last_img);
        l->last_img = image_new(img->w, img->h);
        memcpy(l->last_img->px, img->px, (size_t)img->w * img->h * 3);
        snprintf(l->last_path, sizeof l->last_path, "%s", path);
        snprintf(l->last_meta, sizeof l->last_meta, "%s", meta ? meta : "");
        l->last_saved = lnow(l);
        set_msg(l, msg);
        combine_recent(l, img, m, path, meta ? meta : "");
        return;
    } else {
        snprintf(msg, sizeof msg, "Cannot save the image to %.90s", dir);
    }
    set_msg(l, msg);
}

/* ------------------------------------------------------------- engine --- */

/* Every pass decodes the whole picture again with the newest slant fit. Lines a few
 * behind the newest are kept as first shown, so they do not keep changing (their noise
 * pattern moved with every refit); a line's own timing barely changes with the fit.
 * Only a really different fit (another clock, e.g. the first estimate was off) redraws
 * them all. img: the new pass, changed in place; got: lines received so far. */
#define FRZ_BEHIND 3          /* lines behind the newest one that stay as they are */
#define FRZ_FROM   16         /* lines needed before the fit is trusted */
#define FRZ_PPM    25.0       /* a fit this far from the kept lines' one redraws them */
static void keep_lines(live *l, image *img, const sstv_mode *m, int got, const sstv_rxinfo *info)
{
    if (l->frz && (l->frz->w != img->w || l->frz->h != img->h)) { image_free(l->frz); l->frz = NULL; l->frz_lines = 0; }
    if (l->frz_lines > 0 && fabs(info->clock_ppm - l->frz_ppm) > FRZ_PPM) l->frz_lines = 0;
    int keep = l->frz_lines * m->rows; if (keep > img->h) keep = img->h;
    if (keep > 0) memcpy(img->px, l->frz->px, (size_t)keep * img->w * 3);
    int commit = got - FRZ_BEHIND;
    if (got < FRZ_FROM) commit = 0;
    if (commit > l->frz_lines) {
        if (!l->frz) l->frz = image_new(img->w, img->h);
        int r0 = l->frz_lines * m->rows, r1 = commit * m->rows; if (r1 > img->h) r1 = img->h;
        if (r1 > r0) memcpy(l->frz->px + (size_t)r0 * img->w * 3, img->px + (size_t)r0 * img->w * 3, (size_t)(r1 - r0) * img->w * 3);
        if (l->frz_lines == 0) l->frz_ppm = info->clock_ppm;
        l->frz_lines = commit;
    }
}

static void start_rx(live *l, const sstv_mode *m, double t0, double off, int vis)
{
    l->frz_lines = 0;
    l->t0 = t0;
    l->off = off;
    l->search_from = (long)t0;
    l->vchk = 0;
    l->started = lnow(l);
    l->last_work = 0;
    live_status st; memset(&st, 0, sizeof st);
    st.state = LIVE_RX; st.mode = m; st.vis = vis; st.offset = isnan(off) ? 0 : off; st.snr = NAN;
    st.lines_total = sstv_nlines(m);
    image *blank = image_new(m->width, m->height);
    publish(l, blank, &st);
    char msg[120];
    if (vis >= SSTV_NARROW_VIS) snprintf(msg, sizeof msg, "Narrow header: %s, tuning offset %+.0f Hz", m->name, off);
    else if (vis >= 0) snprintf(msg, sizeof msg, "VIS %d: %s, tuning offset %+.0f Hz", vis, m->name, off);
    else if (vis == -2) snprintf(msg, sizeof msg, "VIS damaged by QRM - %s from its sync pulses", m->name);
    else if (vis == -3) snprintf(msg, sizeof msg, "VIS misread (QRM) - the sync pulses say %s", m->name);
    else snprintf(msg, sizeof msg, "No VIS - %s recognised from its sync pulses", m->name);
    set_msg(l, msg);
}

static void rs_drop(live *l, int save);

/* A picture that started without a clean VIS (recognised from sync pulses, or a VIS
 * damaged by QRM) and stopped early is saved only if it looks like a real signal:
 * heavy QRN can line up as sync pulses for a while (often as Wraase SC2-180). A real
 * weak picture at -6 dB still has a sync on about every second line. */
static int looks_real(const live_status *st, int got)
{
    if (st->vis >= 0) return 1;                      /* a VIS (checked against the syncs) */
    if (st->syncs < 12 || st->syncs * 4 < got) return 0;
    if (fabs(st->clock_ppm) > 500) return 0;         /* no sound card is that far off */
    if (!isnan(st->snr) && st->snr < -8) return 0;
    return 1;
}

/* finish the image being received: final decode, save, back to idle */
static void finish_rx(live *l, int reason)    /* 0 complete, 1 signal lost, 2 Save now, 3 cut (TX, new input) */
{
    live_status st;
    pthread_mutex_lock(&l->omx); st = l->st; pthread_mutex_unlock(&l->omx);
    const sstv_mode *m = st.mode;
    sstv_fbuf b, nb, sb; fbuf_of(l, &b, &nb, &sb);
    sstv_rxinfo info;
    image *img = sstv_decode_ex(&b, m, l->t0, l->off, atomic_load(&l->nr) ? SSTV_NR : 0, &info);
    double bb = info.line_ms * l->fs / 1000.0, start = info.end - sstv_nlines(m) * bb;
    int got = reason == 1 ? info.last_sync + 1 : (int)((l->n - start) / bb);
    if (got > sstv_nlines(m)) got = sstv_nlines(m);
    if (got < 0) got = 0;
    keep_lines(l, img, m, got + FRZ_BEHIND, &info);    /* (the saved picture is what was shown) */
    l->frz_lines = 0;
    st.state = LIVE_IDLE; st.lines = got; st.syncs = info.syncs; st.clock_ppm = info.clock_ppm; st.offset = info.offset;
    st.snr = info.snr;
    int partial = got < sstv_nlines(m);
    if (partial && reason == 1) {                    /* after the last sync pulse there was only noise */
        int r0 = got * m->rows;
        if (r0 < img->h) memset(img->px + (size_t)r0 * img->w * 3, 0, (size_t)(img->h - r0) * img->w * 3);
    }
    image *keep = image_new(img->w, img->h);          /* publish() takes img over */
    memcpy(keep->px, img->px, (size_t)img->w * img->h * 3);
    publish(l, img, &st);
    char meta[1600];
    make_meta(l, &st, &info, meta, sizeof meta);
    int real = !partial || reason == 2 || looks_real(&st, got);   /* (Save now: what the user asked for) */
    /* only a whole picture is saved by itself; a partial one only on Save now */
    int save = !partial || reason == 2;
    if (reason == 1 && partial && got >= 3 && real) {   /* may come back: keep it until its expected end */
        rs_drop(l, 1);
        l->rs.on = 1; l->rs.m = m; l->rs.t0 = l->t0; l->rs.off = l->off;
        l->rs.start = start; l->rs.bb = bb; l->rs.end = start + sstv_nlines(m) * bb;
        l->rs.vis = st.vis; l->rs.got = got; l->rs.started = l->started;
        l->rs.img = keep; keep = NULL;
        snprintf(l->rs.meta, sizeof l->rs.meta, "%s", meta);
        l->rs.st = st;
        char msg[120];
        snprintf(msg, sizeof msg, "Signal lost at line %d - waiting for it to come back", got);
        set_msg(l, msg);
    }
    else if (save && got >= sstv_nlines(m) / 5 && real) save_image(l, keep, m, partial, meta);
    else if (got >= sstv_nlines(m) / 5 && real) {
        keep_unsaved(l, keep, m, meta);
        char msg[120];
        snprintf(msg, sizeof msg, "Picture cut at line %d of %d - not saved (Save now saves a partial one)", got, sstv_nlines(m));
        set_msg(l, msg);
    }
    else if (!real) set_msg(l, "Not saved: too few sync pulses for a picture (noise or QRN?)");
    else set_msg(l, reason == 2 ? "Stopped - too little received, not saved" : "Signal lost - too little received, not saved");
    /* look for the next image right after what was used */
    long next = reason == 0 ? (long)info.end : (long)(start + got * bb);
    if (next > l->n) next = l->n;
    if (next < 0) next = 0;
    l->search_from = next;
    l->sync_from = next;
    image_free(keep);
}

/* the cut picture did not come back (or something else started): it is not saved,
 * only kept for combining with a later whole copy */
static void rs_drop(live *l, int keep)
{
    if (!l->rs.on) return;
    l->rs.on = 0;
    if (keep && l->rs.got >= sstv_nlines(l->rs.m) / 5) {
        time_t s = l->started;
        l->started = l->rs.started;                  /* (named after the picture's start) */
        keep_unsaved(l, l->rs.img, l->rs.m, l->rs.meta);
        l->started = s;
        char msg[120];
        snprintf(msg, sizeof msg, "%s did not come back after line %d - not saved", l->rs.m->name, l->rs.got);
        set_msg(l, msg);
    }
    image_free(l->rs.img); l->rs.img = NULL;
}

/* Save now while a cut picture waits for its signal: save what arrived */
static void rs_save(live *l)
{
    time_t s = l->started;
    l->started = l->rs.started;
    save_image(l, l->rs.img, l->rs.m, 1, l->rs.meta);
    l->started = s;
    l->rs.on = 0;
    image_free(l->rs.img); l->rs.img = NULL;
}

/* a picture recognised from its sync pulses: is it the cut one coming back in step? */
static int rs_resume(live *l, const sstv_mode *m, double t0)
{
    if (!l->rs.on || m != l->rs.m) return 0;
    /* t0 is where the picture would have started: before line 0 by the extra sync (Scottie) */
    double k = (t0 + m->pre_sync_ms * l->fs / 1000.0 - l->rs.start) / l->rs.bb;
    long ki = lround(k);
    if (ki < 1 || ki >= sstv_nlines(m) || fabs(k - ki) * l->rs.bb > 0.006 * l->fs) return 0;
    l->t0 = l->rs.t0; l->off = l->rs.off;
    l->search_from = (long)t0;
    l->vchk = 0;
    l->started = l->rs.started;
    l->last_work = 0;
    live_status st = l->rs.st;
    st.state = LIVE_RX;
    image *img = l->rs.img; l->rs.img = NULL; l->rs.on = 0;
    publish(l, img, &st);
    char msg[120];
    snprintf(msg, sizeof msg, "Signal back - %s continues at line %ld", m->name, ki);
    set_msg(l, msg);
    return 1;
}

static void work_idle(live *l)
{
    sstv_fbuf b, nb, sb; fbuf_of(l, &b, &nb, &sb);
    const sstv_mode *force;
    pthread_mutex_lock(&l->omx); force = l->force; pthread_mutex_unlock(&l->omx);

    if (l->rs.on && l->n > l->rs.end + 2 * l->rs.bb) rs_drop(l, 1);   /* the cut picture did not come back */
    sstv_vis v;
    if (sstv_vis_find(&b, l->search_from, &v)) {
        if (v.complete) {                                /* a VIS always wins over the forced mode */
            l->pending = 0;
            rs_drop(l, 1);
            start_rx(l, sstv_mode_by_vis(v.code), v.img_start, v.offset, v.code);
            l->vis = v; l->vchk = 1;                      /* two flipped bits pass the parity */
            return;
        }
        /* header damaged by QRM: the picture start is known, the mode comes from the syncs */
        const sstv_mode *m;
        int r = sstv_vis_resolve(&b, &v, 0, &m);
        if (r == 1) { l->pending = 0; rs_drop(l, 1); start_rx(l, m, v.img_start, v.offset, -2); return; }
        if (r == 0) {
            if (!l->pending) set_msg(l, "VIS damaged by QRM - checking the sync pulses...");
            l->pending = 1;
            return;                                      /* look again with more audio */
        }
        l->pending = 0;
        set_msg(l, "VIS damaged by QRM - mode not recognised");
        l->search_from = (long)v.img_start;
        return;
    }
    l->pending = 0;
    /* start-bit positions up to n - 300 ms are checked; the next pass begins there
     * (sstv_vis_find starts 312 ms after 'from') - nothing is examined twice */
    long keep = l->n - (long)(0.650 * l->fs);      /* the tone rows lag ~12 ms */
    if (keep > l->search_from) l->search_from = keep;

    if (force) {                                     /* receive without VIS: periodic syncs */
        double Ln = sstv_line_ms(force) * l->fs / 1000.0;
        long from = l->n - (long)(4 * Ln);
        if (from < l->sync_from) from = l->sync_from;
        if (from < 0) from = 0;
        double t0;
        if (l->n - from > 3 * Ln && sstv_sync_find(&b, force, from, 0, &t0)) {
            if (!rs_resume(l, force, t0)) { rs_drop(l, 1); start_rx(l, force, t0, NAN, -1); }
            return;
        }
    }

    else if (l->nds.state != NDS_RX_SYNC && l->nds.hint < 0.25 && l->n - l->last_auto >= (long)(0.5 * l->fs)) {
        /* no VIS (missed, faded, or tuned in late): recognise the mode from its sync pulses */
        l->last_auto = l->n;
        long from = l->n - (long)(15 * l->fs);
        if (from < l->sync_from) from = l->sync_from;
        if (from < 0) from = 0;
        const sstv_mode *m; double t0;
        if (sstv_auto_find(&b, from, 0, &m, &t0)) {
            if (!rs_resume(l, m, t0)) { rs_drop(l, 1); start_rx(l, m, t0, NAN, -1); }
            return;
        }
    }

    /* keep the buffer short while nothing is coming (the automatic search looks back 15 s) */
    if (l->n > (long)(35 * l->fs)) {
        long k = l->n - (long)(20 * l->fs);
        if (l->rs.on && k > (long)l->rs.t0 - (long)l->fs) k = (long)l->rs.t0 - (long)l->fs;   /* the cut picture stays */
        buf_trim(l, k);
    }
}

static void work_rx(live *l)
{
    live_status st;
    pthread_mutex_lock(&l->omx); st = l->st; pthread_mutex_unlock(&l->omx);
    const sstv_mode *m = st.mode;
    sstv_fbuf b, nb, sb; fbuf_of(l, &b, &nb, &sb);
    sstv_rxinfo info;
    image *img = sstv_decode_ex(&b, m, l->t0, l->off, atomic_load(&l->nr) ? SSTV_NR : 0, &info);
    int H = sstv_nlines(m);
    double bb = info.line_ms * l->fs / 1000.0, start = info.end - H * bb;
    int got = (int)((l->n - start) / bb);
    if (got > H) got = H;
    if (got < 0) got = 0;
    keep_lines(l, img, m, got, &info);
    st.lines = got; st.syncs = info.syncs; st.clock_ppm = info.clock_ppm; st.offset = info.offset;
    st.snr = info.snr;
    publish(l, img, &st);

    if (l->vchk) {
        /* a few seconds in: do the sync pulses agree with the VIS? */
        const sstv_mode *m2;
        int r = sstv_vis_resolve(&b, &l->vis, 0, &m2);
        if (r != 0) l->vchk = 0;
        if (r == 1 && m2 != m) {                         /* (img now belongs to the snapshot) */
            start_rx(l, m2, l->vis.img_start, l->vis.offset, -3);
            return;
        }
    }
    if (l->n >= (long)(info.end + 0.05 * l->fs)) { finish_rx(l, 0); return; }

    /* a new VIS after the last good line: another station started - close this picture, take the new one */
    long vfrom = (long)(start + (info.last_sync + 1) * bb);
    if (vfrom < l->search_from) vfrom = l->search_from;
    sstv_vis v;
    if (sstv_vis_find(&b, vfrom, &v) && v.complete) {
        finish_rx(l, 1);
        start_rx(l, sstv_mode_by_vis(v.code), v.img_start, v.offset, v.code);
        return;
    }
    l->search_from = l->n - (long)(0.615 * l->fs);
    /* no sync for ~8 s (and at least 10 lines): the station stopped or faded out */
    int lost = (int)(8.0 / (info.line_ms / 1000.0)); if (lost < 10) lost = 10;
    if (got > 12 && got - info.last_sync > lost) finish_rx(l, 1);
}

/* the user says the picture being received is a false one: drop it all */
static void discard_rx(live *l)
{
    live_status st;
    pthread_mutex_lock(&l->omx);
    st = l->st;
    image_free(l->img); l->img = NULL; l->gen++;      /* the empty picture area again */
    pthread_mutex_unlock(&l->omx);
    st.state = LIVE_IDLE; st.mode = NULL; st.lines = 0;
    publish(l, NULL, &st);
    l->frz_lines = 0; l->pending = 0; l->vchk = 0;
    l->search_from = l->sync_from = l->n;
    set_msg(l, "Reception stopped - not saved");
}

/* ---------------------------------------------------- digital (HamDRM) --- */

static const char *qam_name[3] = {"4-QAM", "16-QAM", "64-QAM"};

static void heard(live *l, const char *call, int src)
{
    char m[120];
    pthread_mutex_lock(&l->omx);
    snprintf(l->st.heard_call, sizeof l->st.heard_call, "%s", call);
    l->st.heard_src = src;
    l->st.heard_new++;
    pthread_mutex_unlock(&l->omx);
    snprintf(m, sizeof m, "%s: %s", src == 1 ? "FSK ID" : "Digital station", call);
    set_msg(l, m);
}

/* the FSK ID right after a picture belongs to it: the callsign goes into its file too */
static void fskid_cb(void *user, const char *call)
{
    live *l = user;
    heard(l, call, 1);
    if (l->last_img && l->last_path[0] && lnow(l) - l->last_saved <= 20 && !strstr(l->last_meta, ";call=")) {
        size_t o = strlen(l->last_meta);
        snprintf(l->last_meta + o, sizeof l->last_meta - o, ";call=%s", call);
        img_save_png_meta(l->last_path, l->last_img, l->last_meta);
        push_saved(l, l->last_path);               /* let the gallery reload it */
    }
}

/* a complete picture (or file) arrived */
static void drm_done(void *user, const char *name, const uint8_t *data, long len, int partial)
{
    live *l = user;
    if (!strcmp(name, "bsr.bin")) {               /* another station asks for missing segments */
        if (partial) return;
        unsigned tid; int list[4096];
        int n = mot_bsr_parse((const char *)data, len, &tid, list, 4096);
        if (n <= 0) return;
        char m[120];
        pthread_mutex_lock(&l->omx);
        l->bsr_tid = tid; l->bsr_n = n; memcpy(l->bsr_list, list, sizeof(int) * n);
        snprintf(l->bsr_from, sizeof l->bsr_from, "%s", l->drm.label);
        l->st.bsr_new++;
        pthread_mutex_unlock(&l->omx);
        snprintf(m, sizeof m, "Repeat request (BSR) from %s: %d segments", l->drm.label[0] ? l->drm.label : "?", n);
        set_msg(l, m);
        return;
    }
    char dir[256];
    pthread_mutex_lock(&l->omx); snprintf(dir, sizeof dir, "%s", l->dir); pthread_mutex_unlock(&l->omx);
    char ddir[300]; snprintf(ddir, sizeof ddir, "%.250s/digital", dir);
    mkdir_p(ddir);
    time_t now = lnow(l); struct tm g; gmtime_r(&now, &g);
    char ts[32]; strftime(ts, sizeof ts, "%Y%m%d_%H%M%SZ", &g);
    char raw[600];
    snprintf(raw, sizeof raw, "%s/%s_%s%.200s", ddir, ts, partial ? "part_" : "", name);
    FILE *f = fopen(raw, "wb");
    if (f) { fwrite(data, 1, (size_t)len, f); fclose(f); }
    image *img = img_load(raw);
    if (!img) img = jp2_load(raw);
    if (partial && f) remove(raw);                 /* only whole pictures are saved */
    char msg[120];
    if (img) {
        char path[300];
        snprintf(path, sizeof path, "%.200s/%s_DRM.png", dir, ts);
        if (!partial && img_save_png(path, img) == 0) {
            pthread_mutex_lock(&l->omx);
            snprintf(l->saved[l->sv_head % NSAVED], sizeof l->saved[0], "%s", path);
            l->sv_head++;
            if (l->sv_head - l->sv_tail > NSAVED) l->sv_tail = l->sv_head - NSAVED;
            pthread_mutex_unlock(&l->omx);
        }
        live_status st; pthread_mutex_lock(&l->omx); st = l->st; pthread_mutex_unlock(&l->omx);
        if (st.state != LIVE_RX) { st.mode = NULL; publish(l, img, &st); } else image_free(img);
        if (partial) snprintf(msg, sizeof msg, "Digital picture incomplete (%ld bytes) - shown, not saved", len);
        else snprintf(msg, sizeof msg, "Digital picture received: %.60s (%ld bytes)", name, len);
    } else {
        const char *ext = strrchr(name, '.');
        if (ext && (!strcmp(ext, ".jp2") || !strcmp(ext, ".j2k")) && !jp2_available())
            snprintf(msg, sizeof msg, "JPEG 2000 received but libopenjp2 is missing - saved as file");
        else
            snprintf(msg, sizeof msg, "Digital file received: %.70s", name);
    }
    pthread_mutex_lock(&l->omx); l->st.drm_new++; pthread_mutex_unlock(&l->omx);
    set_msg(l, msg);
}

/* copy the digital receiver's state into the shared status */
static void drm_status(live *l)
{
    drm_rx *r = &l->drm;
    int have, tot; const char *nm;
    mot_rx_progress(&r->mot, &have, &tot, &nm);
    pthread_mutex_lock(&l->omx);
    live_status *st = &l->st;
    int was = st->drm_sync;
    st->drm_sync = r->state == DRM_RX_SYNC && r->params_ok;
    if (st->drm_sync) {
        st->nds_k = 0;                            /* the status line shows the newer one */
        snprintf(st->drm_info, sizeof st->drm_info, "Mode %c  %s  %s  %s kHz", "ABE"[r->mode], qam_name[r->qam],
                 r->prot ? "Norm" : "High", r->so ? "2.5" : "2.3");
        snprintf(st->drm_call, sizeof st->drm_call, "%s", r->label);
        st->drm_snr = r->snr;
        st->drm_foff = r->foff;
    }
    st->drm_have = have;
    st->drm_total = tot;
    if (have != l->bsr_have) {                    /* keep a repeat request ready */
        l->bsr_have = have;
        l->bsr_req_len = mot_rx_bsr(&r->mot, l->bsr_req, sizeof l->bsr_req);
    }
    st->drm_can_bsr = !st->drm_sync && l->bsr_req_len > 0 && strcmp(nm, "bsr.bin");
    snprintf(st->drm_name, sizeof st->drm_name, "%s", nm);
    pthread_mutex_unlock(&l->omx);
    if (st->drm_sync && !was) set_msg(l, "Digital signal (HamDRM) - receiving");
    if (!st->drm_sync) l->drm_announced[0] = 0;
    else if (r->fac_since_sync >= 6) {          /* the label is complete after a super frame */
        char lab[12];
        snprintf(lab, sizeof lab, "%s", r->label);
        for (char *q = lab + strlen(lab); q > lab && q[-1] == ' '; q--) q[-1] = 0;
        for (char *q = lab; *q; q++) *q = (char)toupper((unsigned char)*q);
        if (fskid_valid_call(lab) && strcmp(lab, l->drm_announced)) {
            snprintf(l->drm_announced, sizeof l->drm_announced, "%s", lab);
            heard(l, lab, 2);
        }
    }
    if (!st->drm_sync && was && tot > 0 && have < tot && strcmp(nm, "bsr.bin")) {
        char m[120];
        snprintf(m, sizeof m, "Digital signal ended - %d of %d segments missing (Ask repeat sends a BSR)", tot - have, tot);
        set_msg(l, m);
    }
    /* show the picture growing: decode what arrived so far, about once a second */
    if (st->drm_sync && have > l->drm_shown && l->n - l->drm_shown_at > (long)l->fs) {
        live_status cur; pthread_mutex_lock(&l->omx); cur = l->st; pthread_mutex_unlock(&l->omx);
        const char *ext = strrchr(nm, '.');
        if (cur.state != LIVE_RX && ext && (!strcasecmp(ext, ".jpg") || !strcasecmp(ext, ".jpeg"))) {
            uint8_t *d = NULL;
            long len = mot_rx_prefix(&r->mot, &d);
            if (len > 600) {
                image *img = img_load_mem(d, (int)len);
                if (img) { cur.mode = NULL; publish(l, img, &cur); }
            }
            free(d);
        }
        l->drm_shown = have;
        l->drm_shown_at = l->n;
    }
    if (!have) l->drm_shown = 0;
}

/* ------------------------------------------------- narrow digital (NDS-500) --- */

static const char *nds_lname[4] = {"XR", "R", "F", "ctrl"};

/* the callsign comes from the air: only what a callsign can hold */
static void nds_clean_call(const char *in, char *out)
{
    int n = 0;
    for (; *in && n < 12; in++) {
        int ch = toupper((unsigned char)*in);
        if (isalnum(ch) || ch == '/' || ch == '-') out[n++] = (char)ch;
    }
    out[n] = 0;
}

/* a file is complete */
static void nds_done(void *user, const nds_file *f, const nds_bi *bi)
{
    live *l = user;
    char dir[256], ddir[300], raw[600], msg[120], call[13];
    pthread_mutex_lock(&l->omx); snprintf(dir, sizeof dir, "%s", l->dir); pthread_mutex_unlock(&l->omx);
    snprintf(ddir, sizeof ddir, "%.250s/digital", dir);
    mkdir_p(ddir);
    nds_clean_call(f->call, call);
    pthread_mutex_lock(&l->omx); snprintf(l->st.nds_call, sizeof l->st.nds_call, "%s", call); pthread_mutex_unlock(&l->omx);
    if (call[0] && strcmp(call, l->nds_announced) && fskid_valid_call(call)) {     /* the header block came from the parity */
        snprintf(l->nds_announced, sizeof l->nds_announced, "%s", call);
        heard(l, call, 2);
    }
    time_t now = lnow(l); struct tm g; gmtime_r(&now, &g);
    char ts[32]; strftime(ts, sizeof ts, "%Y%m%d_%H%M%SZ", &g);
    snprintf(raw, sizeof raw, "%s/%s_NDS_%04X.%s", ddir, ts, bi->id, nds_type_ext(f->type));
    int saved = 0;
    FILE *o = fopen(raw, "wb");
    if (o) { saved = fwrite(f->data, 1, (size_t)f->len, o) == (size_t)f->len; if (fclose(o)) saved = 0; }
    if (f->type == NDS_T_TEXT) {
        char t[80]; int n = 0;
        for (int i = 0; i < f->len && n < 70; i++) t[n++] = f->data[i] < 32 ? ' ' : (char)f->data[i];
        while (n > 0 && ((unsigned char)t[n - 1] & 0x80)) n--;      /* no letter cut in half at the end */
        t[n] = 0;
        snprintf(msg, sizeof msg, "NDS-500 text from %s: %s", call[0] ? call : "?", t);
        set_msg(l, msg);
        return;
    }
    image *img = f->type == NDS_T_J2K ? jp2_load_mem(f->data, f->len, 0) : img_load_mem(f->data, f->len);
    if (img) {
        char path[300], meta[200], iso[32];
        strftime(iso, sizeof iso, "%Y-%m-%dT%H:%M:%SZ", &g);
        int k = snprintf(meta, sizeof meta, "mode=nds;utc=%s;snr=%.1f;offset=%+.0f", iso, l->nds.snr, l->nds.foff);
        if (call[0]) snprintf(meta + k, sizeof meta - (size_t)k, ";call=%s", call);
        snprintf(path, sizeof path, "%.200s/%s_NDS.png", dir, ts);
        if (img_save_png_meta(path, img, meta) == 0) push_saved(l, path); else saved = 0;
        live_status st; pthread_mutex_lock(&l->omx); st = l->st; pthread_mutex_unlock(&l->omx);
        if (st.state != LIVE_RX) { st.mode = NULL; publish(l, img, &st); } else image_free(img);
        snprintf(msg, sizeof msg, "NDS-500 picture received%s%s (%d bytes)%s", call[0] ? " from " : "", call, f->len, saved ? "" : " - COULD NOT SAVE IT");
    } else if (f->type == NDS_T_J2K && !jp2_available())
        snprintf(msg, sizeof msg, "JPEG 2000 received but libopenjp2 is missing - saved as file");
    else snprintf(msg, sizeof msg, "NDS-500 file received, cannot show it (%s, %d bytes)", nds_type_ext(f->type), f->len);
    set_msg(l, msg);
}

static nds_coll *nds_cur(live *l)
{
    for (int i = 0; i < NDS_RX_FILES; i++) {
        nds_coll *f = &l->nds.file[i];
        if (f->used && f->id == l->nds.bi.id && f->level == l->nds.bi.level && f->k == l->nds.bi.k) return f;
    }
    return NULL;
}

/* a block came in, good or bad */
static void nds_block_cb(void *user, const nds_bi *bi, const uint8_t *payload, int ok)
{
    live *l = user;
    if (bi->level == NDS_CTRL) {
        nds_block b; nds_request q; char m[120], from[13], to[13];
        if (!ok) return;
        b.bi = *bi;
        memcpy(b.payload, payload, sizeof b.payload < 119 ? sizeof b.payload : 119);
        if (nds_request_parse(&b, &q)) return;
        nds_clean_call(q.from, from); nds_clean_call(q.to, to);
        snprintf(q.from, sizeof q.from, "%s", from); snprintf(q.to, sizeof q.to, "%s", to);
        pthread_mutex_lock(&l->omx); l->nds_got = q; l->st.nds_req_new++; pthread_mutex_unlock(&l->omx);
        if (q.type == NDS_Q_REPEAT) snprintf(m, sizeof m, "NDS-500: %s asks %s for %d more block%s", from[0] ? from : "?", to[0] ? to : "the sender", q.need, q.need == 1 ? "" : "s");
        else snprintf(m, sizeof m, "NDS-500: %s has received the picture", from[0] ? from : "?");
        set_msg(l, m);
        return;
    }
    pthread_mutex_lock(&l->omx);
    int guess = l->st.state == LIVE_RX && l->st.vis == -1 && !l->force;
    pthread_mutex_unlock(&l->omx);
    if (guess) { finish_rx(l, 1); rs_drop(l, 1); }     /* an analog "picture" from sync pulses alone: it was this signal */
    nds_coll *f = nds_cur(l);
    nds_file head; uint8_t *d = NULL;
    int n = f ? nds_rx_prefix(f, &head, &d) : 0;
    char call[13] = "", msg[120];
    if (n) nds_clean_call(head.call, call);
    pthread_mutex_lock(&l->omx);
    live_status *st = &l->st;
    int fresh = l->nds_id != bi->id || !st->nds_sync;
    if (l->nds_id != bi->id) { l->nds_shown = 0; l->nds_announced[0] = 0; st->nds_call[0] = 0; }
    if (fresh) st->nds_bad = 0;
    l->nds_id = bi->id;
    st->nds_sync = 1;
    if (st->state != LIVE_RX) st->mode = NULL;     /* the status line is ours now, picture or not */
    st->nds_level = bi->level;
    st->nds_k = bi->k;
    st->nds_have = !f ? 0 : f->have > f->k ? f->k : f->have;
    st->nds_done = f && f->done;
    st->nds_snr = l->nds.snr; st->nds_foff = l->nds.foff;
    if (!ok) st->nds_bad++;
    if (call[0]) snprintf(st->nds_call, sizeof st->nds_call, "%s", call);
    if (f) {                                       /* keep a repeat request ready */
        nds_request *q = &l->nds_ask;
        memset(q, 0, sizeof *q);
        q->type = NDS_Q_REPEAT; q->id = bi->id; q->level = bi->level;
        q->need = f->have < f->k ? f->k - f->have : 0;
        for (int i = 0; i < NDS_MAX_BLOCKS; i++) if (f->got[i]) q->have[i / 8] |= (uint8_t)(1 << (i % 8));
        snprintf(q->to, sizeof q->to, "%s", st->nds_call);
    }
    live_status cur = *st;
    pthread_mutex_unlock(&l->omx);
    if (fresh && !(f && f->done)) {
        snprintf(msg, sizeof msg, "NDS-500 %s - receiving, about %.0f s left", nds_lname[bi->level],
                 (bi->n > bi->index ? bi->n - bi->index - 1 : 0) * NDS_BLOCK_S);
        set_msg(l, msg);
    }
    if (call[0] && strcmp(call, l->nds_announced) && fskid_valid_call(call)) {
        snprintf(l->nds_announced, sizeof l->nds_announced, "%s", call);
        heard(l, call, 2);
    }
    /* the picture so far: a JPEG 2000 cut short is a soft one, it sharpens block by block */
    if (n && f && !f->done && cur.state != LIVE_RX && f->have > l->nds_shown && n > 200) {
        image *img = head.type == NDS_T_J2K ? jp2_load_mem(d, n, 1) : head.type == NDS_T_JPEG ? img_load_mem(d, n) : NULL;
        if (img) { cur.mode = NULL; publish(l, img, &cur); }
        l->nds_shown = f->have;
    }
    free(d);
}

static void nds_status(live *l)
{
    double t = (double)l->fed / l->fs;
    int sync = l->nds.state == NDS_RX_SYNC, end = 0, miss = 0;
    pthread_mutex_lock(&l->omx);
    live_status *st = &l->st;
    if (st->nds_sync && !sync) { st->nds_sync = 0; end = 1; miss = st->nds_done ? 0 : st->nds_k - st->nds_have; }
    st->nds_can_ask = !sync && st->nds_have > 0 && !st->nds_done && l->nds_ask.need > 0;
    pthread_mutex_unlock(&l->omx);
    if (end && miss > 0) {
        char m[120];
        snprintf(m, sizeof m, "NDS-500: %d more block%s needed - Ask repeat sends a request", miss, miss > 1 ? "s" : "");
        set_msg(l, m);
    }
    /* the first block takes 8 s: say early that something is coming */
    if (!sync && !end && l->nds.hint > 0.25 && t - l->nds_hint_t > 10) {
        l->nds_hint_t = t;
        set_msg(l, "NDS-500 signal found - the first block takes 8 s");
    }
}

static void *engine(void *arg)
{
    live *l = arg;
    float *tmp = malloc(RING * sizeof(float));
    struct timespec nap = { 0, 20000000 };
    while (atomic_load(&l->run)) {
        /* take what the capture thread has delivered, at most SLICE at a time: a backlog
           (a WAV file fed fast) is worked through in the same steps as live sound */
        pthread_mutex_lock(&l->rmx);
        unsigned long avail = l->wr - l->rd;
        if (avail > RING) { l->rd = l->wr - RING; avail = RING; }     /* overrun: keep the newest */
        int more = avail > SLICE;
        if (more) avail = SLICE;
        for (unsigned long i = 0; i < avail; i++) tmp[i] = l->ring[(l->rd + i) & (RING - 1)];
        l->rd += avail;
        pthread_mutex_unlock(&l->rmx);

        int muted = atomic_load(&l->mute);
        int rst = atomic_exchange(&l->reset_req, 0);
        if ((muted && !l->muted_now) || rst) {
            /* transmitting (or new stream): do not decode our own signal */
            live_status st; pthread_mutex_lock(&l->omx); st = l->st; pthread_mutex_unlock(&l->omx);
            if (st.state == LIVE_RX) finish_rx(l, 3);
            rs_drop(l, 1);
            buf_trim(l, l->n);
            l->search_from = l->sync_from = 0;
            fmdemod_free(l->dm); l->dm = fmdemod_new(l->fs);
            fmdemod_free(l->dmn); l->dmn = fmdemod_new_narrow(l->fs);
            fmdemod_free(l->dms); l->dms = fmdemod_new_soft(l->fs);
            ts_free(l->ts); l->ts = ts_new(l->fs, fmdemod_delay(l->dm));
            l->abs0 = 0; l->tn = 0; l->tbase = 0;
            drm_rx_reset(&l->drm);
            nds_rx_reset(&l->nds);                 /* (the blocks collected so far stay) */
            nds_status(l);
            if (rst) { l->fed = 0; l->nds_hint_t = -100; }
        }
        l->muted_now = muted;
        if (muted) { if (!more) nanosleep(&nap, NULL); continue; }

        for (unsigned long i = 0; i < avail; i++) {
            float f = fmdemod_process(l->dm, tmp[i]);
            buf_append(l, f, fmdemod_process(l->dmn, tmp[i]), fmdemod_process(l->dms, tmp[i]));
            fskid_process(&l->fid, f);
            tone_row(l, tmp[i]);
        }
        l->fed += (long long)avail;
        if (avail) {
            /* the digital receiver starts its clock tracking from our own clock error */
            pthread_mutex_lock(&l->omx); double own = l->own_ppm; pthread_mutex_unlock(&l->omx);
            if (!l->drm_clk_set || (own != l->drm_clk && !(isnan(own) && isnan(l->drm_clk)))) {
                drm_rx_set_clock(&l->drm, own);
                l->drm_clk = own; l->drm_clk_set = 1;
            }
            drm_rx_process(&l->drm, tmp, (int)avail); drm_status(l);
            nds_rx_process(&l->nds, tmp, (int)avail); nds_status(l);
        }

        live_status st; pthread_mutex_lock(&l->omx); st = l->st; pthread_mutex_unlock(&l->omx);
        int stop = st.state == LIVE_RX ? atomic_exchange(&l->stop_req, 0) : 0;
        if (stop == 3) discard_rx(l);
        else if (stop) finish_rx(l, stop == 1 ? 2 : 3);  /* Save now / end of the recording */
        else if (st.state == LIVE_RX) {
            /* every pass decodes the whole picture so far: a slow CPU makes fewer passes
               (at most a quarter of the time goes into them) instead of falling behind */
            double gap = fmin(fmax(0.5, 3 * l->work_s), 10);
            if (l->n - l->last_work >= (long)(gap * l->fs)) {
                struct timespec a, b;
                l->last_work = l->n;
                rx_forget(l, st.mode);
                clock_gettime(CLOCK_MONOTONIC, &a);
                work_rx(l);
                clock_gettime(CLOCK_MONOTONIC, &b);
                l->work_s = (double)(b.tv_sec - a.tv_sec) + (b.tv_nsec - a.tv_nsec) * 1e-9;
            }
        } else {
            if (atomic_exchange(&l->stop_req, 0) == 1 && l->rs.on) rs_save(l);   /* Save now: the cut picture */
            if (l->n - l->last_work >= (long)(0.1 * l->fs)) { l->last_work = l->n; work_idle(l); }
        }
        if (!more) nanosleep(&nap, NULL);
    }
    free(tmp);
    return NULL;
}

/* ---------------------------------------------------------------- API --- */

live *live_new(double fs, const char *save_dir)
{
    live *l = calloc(1, sizeof *l);
    l->fs = fs;
    l->ring = calloc(RING, sizeof(float));
    l->dm = fmdemod_new(fs);
    l->dmn = fmdemod_new_narrow(fs);
    l->dms = fmdemod_new_soft(fs);
    l->ndel = fmdemod_delay(l->dmn) - fmdemod_delay(l->dm);
    if (l->ndel < 0) l->ndel = 0;                    /* (the narrow filter is the longer one) */
    l->st.snr = NAN;
    l->own_ppm = NAN;
    l->ts = ts_new(fs, fmdemod_delay(l->dm));
    pthread_mutex_init(&l->rmx, NULL);
    pthread_mutex_init(&l->omx, NULL);
    snprintf(l->dir, sizeof l->dir, "%s", save_dir);
    snprintf(l->st.msg, sizeof l->st.msg, "Waiting for an SSTV signal");
    drm_rx_init(&l->drm, (int)fs, drm_done, l);
    nds_rx_init(&l->nds, (int)fs, nds_done, nds_block_cb, l);
    l->nds_id = -1; l->nds_hint_t = -100;
    fskid_init(&l->fid, fs, fskid_cb, l);
    atomic_store(&l->nr, 1);
    atomic_store(&l->run, 1);
    pthread_create(&l->th, NULL, engine, l);
    return l;
}

void live_free(live *l)
{
    if (!l) return;
    atomic_store(&l->run, 0);
    pthread_join(l->th, NULL);
    rs_drop(l, 1);                                   /* a picture still waiting for its signal */
    fmdemod_free(l->dm);
    fmdemod_free(l->dmn);
    ts_free(l->ts);
    free(l->T);
    image_free(l->last_img);
    for (int i = 0; i < l->nrec; i++) { image_free(l->rec[i].img); free(l->rec[i].rq); }
    drm_rx_free(&l->drm);
    nds_rx_free(&l->nds);
    fskid_free(&l->fid);
    free(l->ring); free(l->f); free(l->Y); free(l->P);
    free(l->nf); free(l->nY); free(l->nP);
    fmdemod_free(l->dms); free(l->sf); free(l->sP);
    image_free(l->img);
    image_free(l->frz);
    free(l);
}

void live_push(live *l, const float *x, int n)
{
    pthread_mutex_lock(&l->rmx);
    for (int i = 0; i < n; i++) l->ring[(l->wr + (unsigned long)i) & (RING - 1)] = x[i];
    l->wr += (unsigned long)n;
    pthread_mutex_unlock(&l->rmx);
}

void live_mute(live *l, int on) { atomic_store(&l->mute, on); }
void live_set_clock(live *l, double ppm) { pthread_mutex_lock(&l->omx); l->own_ppm = ppm; pthread_mutex_unlock(&l->omx); }
void live_set_nr(live *l, int on) { atomic_store(&l->nr, on); }
void live_stop(live *l) { atomic_store(&l->stop_req, 1); }
void live_discard(live *l) { atomic_store(&l->stop_req, 3); }
void live_end_input(live *l) { atomic_store(&l->stop_req, 2); }
void live_reset(live *l) { atomic_store(&l->reset_req, 1); }

long live_backlog(live *l)
{
    pthread_mutex_lock(&l->rmx); long b = (long)(l->wr - l->rd); pthread_mutex_unlock(&l->rmx);
    return b;
}

void live_set_file_clock(live *l, double t0)
{
    pthread_mutex_lock(&l->omx); l->file_t0 = t0; pthread_mutex_unlock(&l->omx);
}

void live_set_force(live *l, const sstv_mode *m)
{
    pthread_mutex_lock(&l->omx); l->force = m; pthread_mutex_unlock(&l->omx);
}

void live_set_dir(live *l, const char *save_dir)
{
    pthread_mutex_lock(&l->omx); snprintf(l->dir, sizeof l->dir, "%s", save_dir); pthread_mutex_unlock(&l->omx);
}

int live_snapshot(live *l, unsigned *gen, image **img, live_status *st)
{
    int r = 0;
    pthread_mutex_lock(&l->omx);
    *st = l->st;
    if (l->gen != *gen) {                             /* (NULL: the picture was discarded) */
        image *c = NULL;
        if (l->img) { c = image_new(l->img->w, l->img->h); memcpy(c->px, l->img->px, (size_t)c->w * c->h * 3); }
        *img = c; *gen = l->gen; r = 1;
    }
    pthread_mutex_unlock(&l->omx);
    return r;
}

int live_take_saved(live *l, char *path, size_t n)
{
    int r = 0;
    pthread_mutex_lock(&l->omx);
    if (l->sv_tail < l->sv_head) { snprintf(path, n, "%s", l->saved[l->sv_tail % NSAVED]); l->sv_tail++; r = 1; }
    pthread_mutex_unlock(&l->omx);
    return r;
}

int live_nds_request(live *l, nds_request *q)
{
    pthread_mutex_lock(&l->omx);
    int r = l->st.nds_can_ask;
    *q = l->nds_ask;
    pthread_mutex_unlock(&l->omx);
    return r;
}
void live_last_nds_request(live *l, nds_request *q)
{
    pthread_mutex_lock(&l->omx); *q = l->nds_got; pthread_mutex_unlock(&l->omx);
}

int live_bsr_request(live *l, char *out, int max)
{
    pthread_mutex_lock(&l->omx);
    int n = l->bsr_req_len < max ? l->bsr_req_len : 0;
    if (n) memcpy(out, l->bsr_req, n);
    pthread_mutex_unlock(&l->omx);
    return n;
}

int live_last_bsr(live *l, unsigned *tid, int *list, int max, char *from, size_t fn)
{
    pthread_mutex_lock(&l->omx);
    int n = l->bsr_n < max ? l->bsr_n : max;
    *tid = l->bsr_tid;
    memcpy(list, l->bsr_list, sizeof(int) * n);
    snprintf(from, fn, "%s", l->bsr_from);
    pthread_mutex_unlock(&l->omx);
    return n;
}
