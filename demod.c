/* demod.c - FM discriminator for SSTV
 *
 * The audio is mixed down to complex baseband around 1750 Hz (middle of the
 * 1200..2300 Hz SSTV band), low-pass filtered (Blackman windowed sinc, 1100 Hz)
 * and the phase difference between consecutive samples gives the frequency.
 */
#include <math.h>
#include <stdlib.h>
#include "sstv.h"
#include "demod.h"

#define FM_CUTOFF 1100.0
/* on the simulated channel 750 Hz gives 2-3 dB better pictures from 0 to 15 dB SNR than 1100 Hz
 * and still takes +-150 Hz mistuning; 600 Hz does not. Above 20 dB it only blurs. */
#define SOFT_CUTOFF 750.0

struct fmdemod {
    double fs, fc;
    int    ntap;
    float *h;
    float *bre, *bim;     /* doubled delay lines (no modulo in the FIR loop) */
    int    pos;
    double ph, dph;
    double pre, pim;      /* previous filter output */
};

fmdemod *fmdemod_new(double fs)
{
    int N = (int)(fs * 0.005);
    if (N < 15) N = 15;
    return fmdemod_new_ex(fs, FM_CENTER, FM_CUTOFF, N | 1);
}

fmdemod *fmdemod_new_soft(double fs)
{
    int N = (int)(fs * 0.005);
    if (N < 15) N = 15;
    return fmdemod_new_ex(fs, FM_CENTER, SOFT_CUTOFF, N | 1);
}

/* cut-off and length tried on the simulated channel (sstv_enc -n, -f): +-300 Hz around
 * 2100 Hz with an 8 ms filter gave the best pictures from 0 to 10 dB (5-6 dB better
 * than the wide discriminator), 0.5 dB less at 30 dB, and still takes +-150 Hz mistuning */
#define NFM_CUTOFF 300.0
#define NFM_LEN    0.008

fmdemod *fmdemod_new_narrow(double fs)
{
    double fc = NFM_CUTOFF, len = NFM_LEN;
    const char *e;
    if ((e = getenv("SSTV_NFM_CUTOFF"))) fc = atof(e);      /* for tests */
    if ((e = getenv("SSTV_NFM_LEN"))) len = atof(e) / 1000.0;
    int N = (int)(fs * len);
    if (N < 15) N = 15;
    return fmdemod_new_ex(fs, NFM_CENTER, fc, N | 1);
}

double fmdemod_center(const fmdemod *d) { return d->fc; }

fmdemod *fmdemod_new_ex(double fs, double center, double cutoff, int N)
{
    fmdemod *d = calloc(1, sizeof *d);
    N |= 1;
    d->fs = fs;
    d->fc = center;
    d->ntap = N;
    d->h = malloc((size_t)N * sizeof(float));
    d->bre = calloc((size_t)2 * N, sizeof(float));
    d->bim = calloc((size_t)2 * N, sizeof(float));

    double fc = cutoff / fs, sum = 0;
    int M = N - 1;
    for (int i = 0; i < N; i++) {
        double k = i - M / 2.0;
        double s = (k == 0) ? 2 * fc : sin(2 * M_PI * fc * k) / (M_PI * k);
        double w = 0.42 - 0.5 * cos(2 * M_PI * i / M) + 0.08 * cos(4 * M_PI * i / M);
        d->h[i] = (float)(s * w);
        sum += s * w;
    }
    for (int i = 0; i < N; i++) d->h[i] = (float)(d->h[i] / sum);

    d->dph = 2 * M_PI * center / fs;
    d->pre = 1;
    d->pim = 0;
    return d;
}

void fmdemod_free(fmdemod *d)
{
    if (!d) return;
    free(d->h);
    free(d->bre);
    free(d->bim);
    free(d);
}

int fmdemod_delay(const fmdemod *d) { return (d->ntap - 1) / 2; }

float fmdemod_process(fmdemod *d, float x)
{
    double c = cos(d->ph), s = sin(d->ph);
    d->ph += d->dph;
    if (d->ph > 2 * M_PI) d->ph -= 2 * M_PI;

    int N = d->ntap;
    d->pos = (d->pos == 0 ? N : d->pos) - 1;
    d->bre[d->pos] = d->bre[d->pos + N] = (float)(x * c);
    d->bim[d->pos] = d->bim[d->pos + N] = (float)(-x * s);

    const float *br = d->bre + d->pos, *bi = d->bim + d->pos;
    double yr = 0, yi = 0;
    for (int i = 0; i < N; i++) {
        yr += d->h[i] * br[i];
        yi += d->h[i] * bi[i];
    }

    /* y[n] * conj(y[n-1]) */
    double dr = yr * d->pre + yi * d->pim;
    double di = yi * d->pre - yr * d->pim;
    d->pre = yr;
    d->pim = yi;
    return (float)(d->fc + atan2(di, dr) * d->fs / (2 * M_PI));
}

void fmdemod_baseband(const fmdemod *d, float *re, float *im) { *re = (float)d->pre; *im = (float)d->pim; }

static float *demod_buffer(fmdemod *d, const float *x, long n, float **baseband);

float *fm_demod_buffer_ex(const float *x, long n, double fs, float **baseband)
{
    return demod_buffer(fmdemod_new(fs), x, n, baseband);
}

float *fm_demod_buffer_soft(const float *x, long n, double fs)
{
    return demod_buffer(fmdemod_new_soft(fs), x, n, NULL);
}

float *fm_demod_buffer_narrow(const float *x, long n, double fs, float **baseband)
{
    return demod_buffer(fmdemod_new_narrow(fs), x, n, baseband);
}

static float *demod_buffer(fmdemod *d, const float *x, long n, float **baseband)
{
    int D = fmdemod_delay(d);
    float *f = malloc((size_t)(n ? n : 1) * sizeof(float));
    float *y = baseband ? malloc((size_t)(n ? n : 1) * 2 * sizeof(float)) : NULL;
    for (long i = 0; i < n + D; i++) {
        float v = fmdemod_process(d, i < n ? x[i] : 0.0f);
        long j = i - D;
        if (j >= 0 && j < n) {
            f[j] = v;
            if (y) fmdemod_baseband(d, &y[2 * j], &y[2 * j + 1]);
        }
    }
    fmdemod_free(d);
    if (baseband) *baseband = y;
    return f;
}

float *fm_demod_buffer(const float *x, long n, double fs)
{
    fmdemod *d = fmdemod_new(fs);
    int D = fmdemod_delay(d);
    float *f = malloc((size_t)(n ? n : 1) * sizeof(float));
    for (long i = 0; i < n + D; i++) {
        float y = fmdemod_process(d, i < n ? x[i] : 0.0f);
        long j = i - D;
        if (j >= 0 && j < n) f[j] = y;
    }
    fmdemod_free(d);
    return f;
}
