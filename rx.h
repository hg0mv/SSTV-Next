/* rx.h - SSTV receiver: VIS detection, sync tracking, slant correction */
#ifndef RX_H
#define RX_H

#include "sstv.h"
#include "image.h"

#define SSTV_PSTEP 8   /* samples per stored prefix sum */

/* Demodulated frequency stream + prefix sums for fast window averages */
typedef struct sstv_fbuf {
    const float *f;
    long   n;
    double fs;
    double fc;         /* centre of the discriminator's baseband (FM_CENTER, narrow NFM_CENTER) */
    /* optional: the same audio through the narrow-mode discriminator, sample i at the same
       time as sample i here; the narrow modes are looked for and decoded on it (NULL: here) */
    const struct sstv_fbuf *nb;
    double *P;         /* prefix sums of f, one per SSTV_PSTEP samples to save memory: P[j] is the
                          sum before sample j * SSTV_PSTEP, counted from p0 samples before f[0] */
    long   p0;         /* (not 0 only for nb, which starts inside a longer buffer) */
    /* optional tone powers (tones.h), NULL if not available: row r is centred on
       sample t0f + r * tstep of f; used to find weak VIS headers */
    const float *T;
    long   tn;
    const float *y;    /* optional complex baseband of the discriminator (re, im per sample of f) */
    double t0f, tstep;
    const struct sstv_fbuf *soft;   /* the same signal through the narrower filter, for weak pictures; or NULL */
} sstv_fbuf;

int  sstv_fbuf_init(sstv_fbuf *b, const float *f, long n, double fs);
void sstv_fbuf_free(sstv_fbuf *b);
/* fills P (n / SSTV_PSTEP + 1 values) from f[0..n); returns the sum of all of f */
double sstv_psum_make(double *P, const float *f, long n);

typedef struct {
    int    code;        /* VIS code, -1: some bits unreadable (QRM); narrow: SSTV_NARROW_VIS | mode byte */
    int    narrow;      /* the FSK header of the MMSSTV narrow modes, not a VIS */
    int    complete;    /* all bits read, parity ok, mode known */
    unsigned long long cand;   /* modes that fit the readable bits (bit i = mode index i) */
    double offset;      /* measured mistuning, Hz (leader - 1900) */
    double img_start;   /* sample index right after the stop bit */
} sstv_vis;

/* Searches for the next VIS header starting at sample 'from'. 1 = found.
 * A header damaged by QRM is still found (code -1, cand = possible modes). */
int sstv_vis_find(const sstv_fbuf *b, long from, sstv_vis *v);

/* Damaged header: picks the mode from the sync pulses of the first lines (the
 * readable bits only give a bonus). final: decide with the audio there is.
 * 1 = *out set, 0 = not enough audio yet, -1 = no mode fits. */
int sstv_vis_resolve(const sstv_fbuf *b, const sstv_vis *v, int final, const sstv_mode **out);

/* Without VIS and without knowing the mode: finds a regular train of sync
 * pulses (at least 10) and the mode whose timing matches it. */
int sstv_auto_find(const sstv_fbuf *b, long from, double off, const sstv_mode **mode, double *t0);

/* Without VIS: looks for a periodic sync pattern of the given mode. */
int sstv_sync_find(const sstv_fbuf *b, const sstv_mode *m, long from, double off, double *t0);

typedef struct {
    int    syncs;       /* sync pulses used in the final fit */
    double line_ms;     /* measured line period */
    double clock_ppm;   /* estimated TX/RX clock difference */
    double end;         /* sample index of image end */
    int    last_sync;   /* last line where a sync pulse was seen, -1: none */
    double offset;      /* mistuning used (measured on the syncs if off was NAN) */
    double snr;         /* signal/noise in 2.5 kHz, dB, from the sync pulses; NAN: unknown */
    int    nlq;         /* lines with a quality below (0: none measured) */
    unsigned char lq[1024];   /* per line: signal/noise of its sync pulse, dB + 20 (1..80), 0 unknown */
} sstv_rxinfo;

#define SSTV_NR 1      /* sstv_decode_ex flag: remove impulse noise (QRM specks) */

/* Decodes one image whose first line starts at sample t0 (after VIS).
 * off: mistuning from the VIS; NAN = measure it on the sync pulses. */
image *sstv_decode(const sstv_fbuf *b, const sstv_mode *m, double t0, double off, sstv_rxinfo *info);
image *sstv_decode_ex(const sstv_fbuf *b, const sstv_mode *m, double t0, double off, int flags, sstv_rxinfo *info);

/* The same for a picture that is still coming in, decoded again and again: a pass does not
 * repeat what an earlier one has done, and gives the same result.
 * track: one per picture, reset before the next one and when f moves (b->f[0] is another sample).
 * The first 'kept' lines are only measured, not drawn (the caller has them from an earlier
 * pass), if the clock found is within 'tol' of 'ppm'. Else everything is drawn. */
typedef struct sstv_track sstv_track;
sstv_track *sstv_track_new(void);
void  sstv_track_reset(sstv_track *k);
void  sstv_track_free(sstv_track *k);
image *sstv_decode_next(const sstv_fbuf *b, const sstv_mode *m, double t0, double off, int flags, sstv_rxinfo *info,
                        sstv_track *track, int kept, double ppm, double tol);

#endif
