/* nds_tx.c - NDS-500 transmitter: blocks -> OFDM -> clipping and filter -> audio */
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "nds.h"

#define N    192                 /* useful symbol, 24 ms */
#define NG   48                  /* guard, 6 ms */
#define NW   16                  /* raised-cosine edge, 2 ms */
#define LSYM (N + NG)
#define BLOCK_LEN ((NDS_NSYNC + NDS_NBODY) * LSYM)
#define TAPS 401
#define CLIP_DB 6.0
#define PASSES  4
#define FFTN 4096

static double bessel_i0(double x)
{
	double s = 1, t = 1;
	for (int k = 1; k < 60; k++) { t *= (x / (2 * k)) * (x / (2 * k)); s += t; if (t < 1e-14 * s) break; }
	return s;
}

void nds_modulate_symbol(const float complex *cell, float complex *out)
{
	float complex x[N];
	for (int i = 0; i < N; i++) {
		double complex s = 0;
		for (int c = 0; c < NDS_NCAR; c++)
			s += cell[c] * cexp(2.0 * I * M_PI * (((c - 5 + N) * i) % N) / N);
		x[i] = (float complex)(s / sqrt(NDS_NCAR));
	}
	for (int i = 0; i < LSYM + NW; i++) {
		float w = 1;
		if (i < NW) w = 0.5f - 0.5f * cosf((float)M_PI * (i + 0.5f) / NW);
		else if (i >= LSYM) w = 0.5f - 0.5f * cosf((float)M_PI * (LSYM + NW - i - 0.5f) / NW);
		out[i] += w * x[(i + N - NG) % N];
	}
}

static float complex map_cell(const uint8_t *b, int bpc)
{
	if (bpc == 1) return (float)((1 - 2 * b[0]) * M_SQRT1_2) * (1 + I);
	if (bpc == 2) return (float)M_SQRT1_2 * ((1 - 2 * b[0]) + I * (1 - 2 * b[1]));
	return ((1 - 2 * b[0]) * (1 + 2 * b[1]) + I * ((1 - 2 * b[2]) * (1 + 2 * b[3]))) / sqrtf(10);
}

static void interleave(const uint8_t *in, int len, uint8_t *out)
{
	int s = nds_ilv_step(len), p = 13 % len;
	for (int j = 0; j < len; j++) { out[j] = in[p]; p = (p + s) % len; }
}

static void block_cells(const nds_grid *g, const nds_block *b, float complex cell[][NDS_NCAR])
{
	uint8_t bi[NDS_BI_BITS], bc[264], bt[264];
	nds_bi_pack(&b->bi, bi);
	nds_conv_encode(bi, NDS_BI_BITS, bc);
	memcpy(bc + 132, bc, 132);
	interleave(bc, 264, bt);

	int P = nds_payload(b->bi.level), bpc = nds_bpc(b->bi.level), ni = nds_info_bits(b->bi.level);
	uint8_t info[NDS_MAX_INFO] = {0}, dc[NDS_MAX_CODED], dt[NDS_MAX_CODED];
	for (int i = 0; i < 8 * P; i++) info[i] = b->payload[i / 8] >> (7 - i % 8) & 1;
	uint32_t crc = nds_crc32(b->payload, P);
	for (int i = 0; i < 32; i++) info[8 * P + i] = crc >> (31 - i) & 1;
	nds_scramble(info, ni);
	nds_conv_encode(info, ni, dc);
	interleave(dc, NDS_DATA_CELLS * bpc, dt);

	for (int n = 0; n < NDS_NSYNC; n++)
		for (int c = 0; c < NDS_NCAR; c++) cell[n][c] = g->sync[n][c];
	for (int n = 0; n < NDS_NBODY; n++)
		for (int c = 0; c < NDS_NCAR; c++) {
			int i = g->idx[n][c];
			cell[NDS_NSYNC + n][c] = g->kind[n][c] == NDS_C_PILOT ? g->pilot[n][c] :
			                         g->kind[n][c] == NDS_C_BI ? map_cell(bt + 2 * i, 2) : map_cell(dt + bpc * i, bpc);
		}
}

static double mean_power(const float complex *x, long n)
{
	double p = 0;
	for (long i = 0; i < n; i++) p += crealf(x[i]) * crealf(x[i]) + cimagf(x[i]) * cimagf(x[i]);
	return n ? p / n : 0;
}

/* clip the envelope at CLIP_DB above rms, then the band filter; four times over */
static int clip_chain(float complex *x, long n)
{
	float complex *tw = malloc(sizeof *tw * FFTN / 2), *H = calloc(FFTN, sizeof *H);
	float complex *w = malloc(sizeof *w * FFTN), *y = malloc(sizeof *y * n);
	int ok = tw && H && w && y;
	if (ok) {
		double h[TAPS], sum = 0;
		for (int i = 0; i < TAPS; i++) {
			int t = i - TAPS / 2;
			double a = 2.0 * 250 / NDS_FS * t, r = 2.0 * i / (TAPS - 1) - 1;
			h[i] = (t ? sin(M_PI * a) / (M_PI * a) : 1) * bessel_i0(8 * sqrt(1 - r * r));
			sum += h[i];
		}
		for (int i = 0; i < TAPS; i++) H[i] = (float)(h[i] / sum / FFTN);
		nds_fft_init(tw, FFTN);
		nds_fft(H, FFTN, tw, 0);
		double rms = sqrt(mean_power(x, n));
		for (int pass = 0; pass < PASSES; pass++) {
			if (pass) rms = sqrt(mean_power(x, n));
			float a = (float)(rms * pow(10, CLIP_DB / 20));
			for (long i = 0; i < n; i++) { float m = cabsf(x[i]); if (m > a) x[i] *= a / m; }
			const int hop = FFTN - TAPS + 1;                     /* overlap-save, delay compensated */
			for (long o = 0; o < n; o += hop) {
				for (int i = 0; i < FFTN; i++) {
					long j = o + i - (TAPS - 1) + TAPS / 2;
					w[i] = j >= 0 && j < n ? x[j] : 0;
				}
				nds_fft(w, FFTN, tw, 0);
				for (int i = 0; i < FFTN; i++) w[i] *= H[i];
				nds_fft(w, FFTN, tw, 1);
				for (int i = 0; i < hop && o + i < n; i++) y[o + i] = w[TAPS - 1 + i];
			}
			memcpy(x, y, sizeof *x * n);
		}
	}
	free(tw); free(H); free(w); free(y);
	return ok ? 0 : -1;
}

float complex *nds_tx_baseband(const nds_block *b, int nb, long *nout)
{
	long n = (long)nb * BLOCK_LEN + NW + 2 * NDS_TX_PAD;
	float complex *x = calloc(n, sizeof *x);
	nds_grid *g = malloc(sizeof *g);
	if (!x || !g || nb < 1) { free(x); free(g); return NULL; }
	nds_grid_init(g);
	float complex cell[NDS_NSYNC + NDS_NBODY][NDS_NCAR];
	for (int i = 0; i < nb; i++) {
		block_cells(g, &b[i], cell);
		for (int s = 0; s < NDS_NSYNC + NDS_NBODY; s++)
			nds_modulate_symbol(cell[s], x + NDS_TX_PAD + (long)i * BLOCK_LEN + (long)s * LSYM);
	}
	free(g);
	if (clip_chain(x, n)) { free(x); return NULL; }
	float s = (float)(1 / sqrt(mean_power(x + NDS_TX_PAD, n - 2 * NDS_TX_PAD)));
	for (long i = 0; i < n; i++) x[i] *= s;
	*nout = n;
	return x;
}

float *nds_tx_render(const nds_block *b, int nb, int out_fs, long *nout)
{
	if (out_fs < 4000) return NULL;
	long n;
	float complex *x = nds_tx_baseband(b, nb, &n);
	if (!x) return NULL;
	/* interpolation: the signal fills only +-250 of +-4000 Hz, 24 taps are plenty */
	enum { T = 24 };
	int d = out_fs, r = NDS_FS;
	while (r) { int t = d % r; d = r; r = t; }                    /* d = gcd */
	int ph = out_fs / d, st = NDS_FS / d;                         /* output m is input m * st / ph */
	float *tab = malloc(sizeof *tab * ph * T);
	long no = (long)((double)n * out_fs / NDS_FS);
	float *y = malloc(sizeof *y * no);
	if (!tab || !y) { free(tab); free(y); free(x); return NULL; }
	for (int p = 0; p < ph; p++) {
		double sum = 0, h[T];
		for (int i = 0; i < T; i++) {
			double t = i - (T / 2 - 1) - (double)p / ph, u = t / (T / 2);
			h[i] = fabs(u) >= 1 ? 0 : (fabs(t) < 1e-9 ? 1 : sin(M_PI * t) / (M_PI * t)) * bessel_i0(8 * sqrt(1 - u * u));
			sum += h[i];
		}
		for (int i = 0; i < T; i++) tab[p * T + i] = (float)(h[i] / sum);
	}
	double peak = 0, w = 2 * M_PI * NDS_FC / out_fs;
	for (long m = 0; m < no; m++) {
		int64_t q = (int64_t)m * st;
		long i0 = (long)(q / ph) - (T / 2 - 1);
		const float *h = tab + (q % ph) * T;
		float re = 0, im = 0;
		for (int i = 0; i < T; i++)
			if (i0 + i >= 0 && i0 + i < n) { re += h[i] * crealf(x[i0 + i]); im += h[i] * cimagf(x[i0 + i]); }
		double e = hypot(re, im), a = fmod(w * m, 2 * M_PI);
		if (e > peak) peak = e;                               /* the envelope, not the audio wave */
		y[m] = (float)(re * cos(a) - im * sin(a));
	}
	for (long m = 0; m < no; m++) y[m] /= (float)peak;
	free(tab); free(x);
	*nout = no;
	return y;
}
