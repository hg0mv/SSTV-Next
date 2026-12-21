/* nds_rx.c - NDS-500 receiver
 *
 * Audio -> complex baseband at 2 kHz (1500 Hz -> 0) -> automatic notch for
 * steady carriers -> search: correlation with
 * the known sync symbols over +-110 Hz -> per block: channel estimate from the
 * pilots, Block Info, data (soft Viterbi) -> collection of blocks by file.
 *
 * The correlation threshold need not be strict: a false candidate costs a
 * little computing time only, the CRC of the Block Info throws it out.
 */
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "nds_rx.h"

#define FS2   2000                       /* baseband rate */
#define N2    48                         /* useful symbol at 2 kHz */
#define L2    60                         /* symbol */
#define SYNC2 (NDS_NSYNC * L2)           /* 480 */
#define BLK2  ((NDS_NSYNC + NDS_NBODY) * L2)     /* 15840 */
#define FFTN  2048
#define HOP   (FFTN - SYNC2)
#define NOFF  56                         /* +-56 steps of 2 bins = +-109 Hz */
#define DFO   (2.0 * FS2 / FFTN)         /* 1.95 Hz */
#define THRESH 0.07f                     /* white noise alone stays below it for hours */
#define WIN0  8                          /* FFT window start in the symbol: 4 ms, +-2 ms free */
#define MARGIN 80                        /* samples needed around a block */
#define NHOP  (FFTN / 4)                 /* notch: frames of 1 s, every 0.26 s */
#define NSEG  32                         /* bins per level estimate, 31 Hz */
#define PHASES 64                        /* resampler filter phases */

static double bessel_i0(double x)
{
	double s = 1, t = 1;
	for (int k = 1; k < 60; k++) { t *= (x / (2 * k)) * (x / (2 * k)); s += t; if (t < 1e-12 * s) break; }
	return s;
}

int nds_rx_init(nds_rx *r, int fs, nds_file_fn on_file, nds_block_fn on_block, void *user)
{
	memset(r, 0, sizeof *r);
	if (fs < 6000) return -1;
	r->on_file = on_file; r->on_block = on_block; r->user = user;
	r->dph = -2 * M_PI * NDS_FC / fs;
	r->step = (double)fs / FS2;
	/* low-pass: flat to 500 Hz, closed from 1500 Hz (what folds back lands above 500 Hz) */
	r->half = (int)ceil(1.9 * fs / 1000.0);
	int nt = 2 * r->half * PHASES + 1;
	r->fir = malloc(sizeof(float) * (nt + 1));
	r->incap = 8 * r->half + 65536;
	r->in = malloc(sizeof(*r->in) * r->incap);
	r->zcap = 4 * BLK2;
	r->z = malloc(sizeof(*r->z) * r->zcap);
	r->tw = malloc(sizeof(*r->tw) * FFTN / 2);
	r->raw = calloc(FFTN, sizeof(*r->raw));
	r->cut = calloc(FFTN, sizeof(*r->cut));
	r->win = malloc(sizeof(float) * FFTN);
	r->ref = calloc(FFTN, sizeof(*r->ref));
	r->spec = malloc(sizeof(*r->spec) * FFTN);
	r->work = malloc(sizeof(*r->work) * FFTN);
	r->met = malloc(sizeof(float) * (2 * NOFF + 1) * HOP);
	if (!r->fir || !r->in || !r->z || !r->tw || !r->raw || !r->cut || !r->win || !r->ref || !r->spec || !r->work || !r->met) { nds_rx_free(r); return -1; }
	for (int i = 0; i < FFTN; i++) r->win[i] = (float)(0.5 - 0.5 * cos(2 * M_PI * i / FFTN));
	double fc = 1000.0 / fs;                 /* cut-off, cycles per input sample */
	for (int i = 0; i < nt; i++) {
		double t = (double)i / PHASES - r->half, u = t / r->half, a = 2 * fc * t;
		r->fir[i] = (float)(2 * fc * (fabs(a) < 1e-12 ? 1 : sin(M_PI * a) / (M_PI * a)) *
		                    bessel_i0(6.0 * sqrt(fmax(0, 1 - u * u))) / bessel_i0(6.0));
	}
	r->fir[nt] = 0;

	nds_grid_init(&r->grid);
	r->ilv_bi = nds_ilv_step(264);
	for (int l = 0; l < 4; l++) r->ilv_data[l] = nds_ilv_step(NDS_DATA_CELLS * nds_bpc(l));
	nds_fft_init(r->tw, FFTN);
	float complex *s8 = calloc((NDS_NSYNC + 1) * 240 + 16, sizeof *s8);
	if (!s8) { nds_rx_free(r); return -1; }
	for (int n = 0; n < NDS_NSYNC; n++) {
		float complex cell[NDS_NCAR];
		for (int c = 0; c < NDS_NCAR; c++) cell[c] = r->grid.sync[n][c];
		nds_modulate_symbol(cell, s8 + n * 240);
	}
	double e = 0;
	for (int i = 0; i < SYNC2; i++) { r->ref[i] = s8[4 * i]; e += crealf(s8[4 * i] * conjf(s8[4 * i])); }
	free(s8);
	for (int i = 0; i < SYNC2; i++) r->ref[i] /= (float)(sqrt(e) * FFTN);
	nds_fft(r->ref, FFTN, r->tw, 0);
	nds_rx_reset(r);
	return 0;
}

void nds_rx_reset(nds_rx *r)
{
	int64_t t = r->z0 + r->zn;               /* positions go on: the age of the files stays right */
	/* silence before the first sample, so that filter output 0 is input 0 */
	r->inn = r->half;
	r->in0 = -r->half;
	for (int i = 0; i < r->inn; i++) r->in[i] = 0;
	r->next = 0; r->ph = 0;
	memset(r->raw, 0, sizeof(*r->raw) * FFTN);
	memset(r->cut, 0, sizeof(*r->cut) * FFTN);
	r->rawn = FFTN - NHOP;                   /* the first frame starts before the first sample */
	r->zn = 0;
	r->z0 = t - (t ? 0 : FFTN - NHOP);
	r->spos = r->z0;
	r->ncand = 0; r->fly = 0; r->misses = 0;
	r->state = NDS_RX_SEARCH;
	r->hint = 0; r->notch = 0;
}

void nds_rx_free(nds_rx *r)
{
	free(r->fir); free(r->in); free(r->z); free(r->tw); free(r->raw); free(r->cut); free(r->win); free(r->ref); free(r->spec); free(r->work); free(r->met);
	for (int i = 0; i < NDS_RX_FILES; i++)
		for (int j = 0; j < NDS_MAX_BLOCKS; j++) free(r->file[i].blk[j]);
	for (int i = 0; i < NDS_RX_SOFT; i++) free(r->soft[i].llr);
	memset(r, 0, sizeof *r);
}

/* ---- automatic notch ----
 * A steady carrier (or slow CW) is a few bins far above their surroundings in a 1 s
 * spectrum, while the OFDM signal is as flat as noise. Those bins are taken out of the
 * signal; without a carrier the samples pass unchanged. */
static int cmp_float(const void *a, const void *b)
{
	float x = *(const float *)a, y = *(const float *)b;
	return (x > y) - (x < y);
}

static void notch_frame(nds_rx *r)
{
	enum { LO = FFTN / 2 - 512, HI = FFTN / 2 + 512, NS = (HI - LO) / NSEG };   /* +-500 Hz */
	float p[FFTN], med[NS], pk = 0;
	uint8_t out[FFTN] = {0};
	for (int i = 0; i < FFTN; i++) r->work[i] = r->raw[i] * r->win[i];
	nds_fft(r->work, FFTN, r->tw, 0);
	for (int i = 0; i < FFTN; i++) {                         /* p[FFTN / 2] is 1500 Hz */
		float complex v = r->work[(i + FFTN / 2) & (FFTN - 1)];
		p[i] = crealf(v) * crealf(v) + cimagf(v) * cimagf(v);
	}
	for (int s = 0; s < NS; s++) {
		float t[NSEG];
		memcpy(t, p + LO + s * NSEG, sizeof t);
		qsort(t, NSEG, sizeof *t, cmp_float);
		med[s] = t[NSEG / 2];
	}
	r->notch = 0;
	for (int i = LO; i < HI; i++) {
		/* level: second highest median of five segments, right at the edge of the
		   signal too, and not lifted by a segment full of CW */
		int s = (i - LO) / NSEG;
		float a = 0, b = 0;
		for (int j = s - 2; j <= s + 2; j++) {
			if (j < 0 || j >= NS) continue;
			if (med[j] > a) { b = a; a = med[j]; } else if (med[j] > b) b = med[j];
		}
		if (p[i] <= 16 * b || out[i]) continue;          /* noise: once in 65000 bins */
		int l = i, h = i;
		while (l > LO && p[l - 1] > 4 * b) l--;
		while (h < HI - 1 && p[h + 1] > 4 * b) h++;
		for (int j = l; j <= h; j++) {
			out[j] = 1;
			if (p[j] > pk) { pk = p[j]; r->notch_hz = NDS_FC + (j - FFTN / 2) * (double)FS2 / FFTN; }
		}
		r->notch++;
	}
	if (!r->notch) return;
	for (int i = 0; i < FFTN; i++) if (!out[(i + FFTN / 2) & (FFTN - 1)]) r->work[i] = 0;
	nds_fft(r->work, FFTN, r->tw, 1);
	for (int i = 0; i < FFTN; i++) r->cut[i] += r->work[i] / (2.0f * FFTN);     /* four windows add up to 2 */
}

/* one sample into the notch; every NHOP samples as many come out into z */
static void baseband_put(nds_rx *r, float complex v)
{
	r->raw[r->rawn++] = v;
	if (r->rawn < FFTN) return;
	if (!r->notch_off) notch_frame(r);
	for (int i = 0; i < NHOP; i++) r->z[r->zn++] = r->raw[i] - r->cut[i];
	memmove(r->raw, r->raw + NHOP, sizeof(*r->raw) * (FFTN - NHOP));
	memmove(r->cut, r->cut + NHOP, sizeof(*r->cut) * (FFTN - NHOP));
	memset(r->cut + FFTN - NHOP, 0, sizeof(*r->cut) * NHOP);
	r->rawn -= NHOP;
}

/* ---- search ---- */
static void add_cand(nds_rx *r, int64_t t, float f, float m)
{
	int slot = -1;
	for (int i = 0; i < r->ncand; i++)
		if (llabs(r->cand[i].t - t) < 40) {              /* the same peak (or its echo) */
			if (r->cand[i].m >= m) return;
			slot = i;
			break;
		}
	if (slot < 0) {
		if (r->ncand < NDS_RX_CAND) slot = r->ncand++;
		else {                                           /* full: the weakest one goes */
			slot = 0;
			for (int i = 1; i < r->ncand; i++) if (r->cand[i].m < r->cand[slot].m) slot = i;
			if (r->cand[slot].m >= m) return;
		}
	}
	r->cand[slot] = (nds_cand){ t, f, m };
}

static void search_chunk(nds_rx *r)
{
	const float complex *z = r->z + (r->spos - r->z0);
	float e[HOP], best[HOP]; int bo[HOP];
	double s = 0;
	for (int i = 0; i < SYNC2; i++) s += crealf(z[i] * conjf(z[i]));
	for (int i = 0; i < HOP; i++) {
		e[i] = (float)s;
		s += crealf(z[i + SYNC2] * conjf(z[i + SYNC2])) - crealf(z[i] * conjf(z[i]));
		best[i] = -1; bo[i] = 0;
	}
	double tot = 0;
	for (int i = 0; i < FFTN; i++) tot += crealf(z[i] * conjf(z[i]));
	float floor_e = (float)(1e-6 * tot + 1e-12);             /* digital silence, edges */
	memcpy(r->spec, z, sizeof(*z) * FFTN);
	nds_fft(r->spec, FFTN, r->tw, 0);
	for (int o = 0; o <= 2 * NOFF; o++) {
		int sh = 2 * (o - NOFF);
		for (int i = 0; i < FFTN; i++) r->work[i] = r->spec[i] * conjf(r->ref[(i - sh) & (FFTN - 1)]);
		nds_fft(r->work, FFTN, r->tw, 1);
		float *m = r->met + (size_t)o * HOP;
		for (int i = 0; i < HOP; i++) {
			float a = crealf(r->work[i]), b = cimagf(r->work[i]);
			m[i] = e[i] > floor_e ? (a * a + b * b) / e[i] : 0;
			if (m[i] > best[i]) { best[i] = m[i]; bo[i] = o; }
		}
	}
	for (int i = 0; i < HOP; i++) {
		if (best[i] < THRESH) continue;
		int lo = i > 40 ? i - 40 : 0, hi = i + 40 < HOP ? i + 40 : HOP - 1, top = 1;
		for (int j = lo; j <= hi && top; j++) if (best[j] > best[i]) top = 0;
		if (!top) continue;
		double f = (bo[i] - NOFF) * DFO;
		if (bo[i] > 0 && bo[i] < 2 * NOFF) {             /* parabola over three offsets */
			double a = r->met[(size_t)(bo[i] - 1) * HOP + i], b = best[i], c = r->met[(size_t)(bo[i] + 1) * HOP + i];
			double q = a - 2 * b + c;
			if (q < 0) f += DFO * fmax(-0.5, fmin(0.5, 0.5 * (a - c) / q));
		}
		add_cand(r, r->spos + i, (float)f, best[i]);
	}
	r->spos += HOP;
}

/* ---- one block ---- */
typedef struct {
	float complex y[NDS_NBODY][NDS_NCAR];    /* received cells */
	float complex h[NDS_NBODY][NDS_NCAR];    /* channel estimate */
	float nv[NDS_NCAR];                      /* noise variance per carrier */
	double snr;
} body;

static void demod_cells(const nds_rx *r, int64_t t, double f, double tau, body *b)
{
	float complex tab[NDS_NCAR][N2];
	for (int c = 0; c < NDS_NCAR; c++) {
		/* window start, and the part of the delay below one sample */
		double w = 2 * M_PI * (c - 5) / N2;
		for (int i = 0; i < N2; i++)
			tab[c][i] = (float complex)(cexp(-I * w * (i + WIN0 - (L2 - N2) - tau)) / N2);
	}
	const float complex *z = r->z + (t - r->z0) + SYNC2 + WIN0;
	double complex rot = 1, st = cexp(-2 * I * M_PI * f / FS2);
	for (int n = 0; n < NDS_NBODY; n++, z += L2) {
		float complex s[N2];
		rot = cexp(-2 * I * M_PI * f / FS2 * (double)(n * L2));
		for (int i = 0; i < N2; i++) { s[i] = z[i] * (float complex)rot; rot *= st; }
		for (int c = 0; c < NDS_NCAR; c++) {
			float re = 0, im = 0;
			for (int i = 0; i < N2; i++) {
				float a = crealf(s[i]), d = cimagf(s[i]), p = crealf(tab[c][i]), q = cimagf(tab[c][i]);
				re += a * p - d * q; im += a * q + d * p;
			}
			b->y[n][c] = re + I * im;
		}
	}
}

/* pilots of carrier c are at n = n0, n0 + 4, ... with (c + n0) % 4 == 0 */
static int pilot0(int c) { return (4 - c % 4) % 4; }

/* channel estimate; also the remaining frequency error and delay (samples) */
static void estimate(const nds_rx *r, body *b, double *df, double *dtau)
{
	float complex raw[NDS_NBODY][NDS_NCAR];
	double complex cf = 0, ct = 0;
	double nsum = 0, nvc[NDS_NCAR];
	for (int c = 0; c < NDS_NCAR; c++) {
		float complex p[NDS_NBODY / 4];
		int n0 = pilot0(c), np = NDS_NBODY / 4;
		for (int i = 0; i < np; i++) {
			float complex q = r->grid.pilot[n0 + 4 * i][c];
			p[i] = b->y[n0 + 4 * i][c] * conjf(q) * 0.5f;            /* |pilot|^2 = 2 */
		}
		double nv = 0;
		for (int i = 0; i + 1 < np; i++) cf += p[i + 1] * conjf(p[i]);
		for (int i = 1; i + 1 < np; i++) {
			float complex d = p[i] - 0.5f * (p[i - 1] + p[i + 1]);
			nv += crealf(d * conjf(d));
		}
		nvc[c] = nv / (np - 2) / 1.5 * 2;                            /* pilots have twice the energy */
		nsum += nvc[c];
		for (int n = 0; n < NDS_NBODY; n++) {
			int i = n < n0 ? 0 : (n - n0) / 4;
			if (i > np - 2) i = np - 2;
			float a = (n - n0 - 4 * i) / 4.0f;
			raw[n][c] = n < n0 ? p[0] : a > 1 ? p[np - 1] : p[i] + a * (p[i + 1] - p[i]);
		}
	}
	double hp = 0;
	for (int n = 0; n < NDS_NBODY; n++)
		for (int c = 0; c + 1 < NDS_NCAR; c++) ct += raw[n][c + 1] * conjf(raw[n][c]);
	*df = carg(cf) / (2 * M_PI * 4 * L2 / (double)FS2);
	*dtau = -carg(ct) / (2 * M_PI / N2);

	static const float w[5] = { 1 / 9.f, 2 / 9.f, 3 / 9.f, 2 / 9.f, 1 / 9.f };
	float complex sm[NDS_NBODY][NDS_NCAR];
	for (int c = 0; c < NDS_NCAR; c++)
		for (int n = 0; n < NDS_NBODY; n++) {
			if (n < 2 || n >= NDS_NBODY - 2) { sm[n][c] = raw[n][c]; continue; }
			float complex s = 0;
			for (int i = 0; i < 5; i++) s += w[i] * raw[n + i - 2][c];
			sm[n][c] = s;
		}
	for (int n = 0; n < NDS_NBODY; n++)
		for (int c = 0; c < NDS_NCAR; c++) {
			b->h[n][c] = c == 0 || c == NDS_NCAR - 1 ? sm[n][c] : 0.25f * (sm[n][c - 1] + 2 * sm[n][c] + sm[n][c + 1]);
			hp += crealf(b->h[n][c] * conjf(b->h[n][c]));
		}
	/* noise per carrier, so that a carrier on top of the signal takes out one OFDM carrier
	   only; pulled a little to the mean, 62 pilots alone are not very exact */
	double mean = nsum / NDS_NCAR;
	for (int c = 0; c < NDS_NCAR; c++) b->nv[c] = (float)(0.8 * nvc[c] + 0.2 * mean + 1e-20);
	/* the mean cell energy is 1.25; noise density = variance / 41.67 Hz */
	double ps = hp / NDS_NBODY * 1.25;
	b->snr = 10 * log10(ps / (mean * 2500 / (FS2 / (double)N2) + 1e-20) + 1e-10);
}

static void cell_llr(const body *b, int n, int c, int bpc, float *l)
{
	float complex h = b->h[n][c], e = b->y[n][c] * conjf(h);         /* = |h|^2 * cell */
	float h2 = crealf(h * conjf(h)), g = 1 / b->nv[c], re = crealf(e), im = cimagf(e);
	if (bpc == 1) l[0] = 4 * (float)M_SQRT1_2 * (re + im) * g;
	else if (bpc == 2) { l[0] = 4 * (float)M_SQRT1_2 * re * g; l[1] = 4 * (float)M_SQRT1_2 * im * g; }
	else {
		const float a = 0.316227766f;
		l[0] = 4 * a * re * g; l[1] = 4 * a * (2 * a * h2 - fabsf(re)) * g;
		l[2] = 4 * a * im * g; l[3] = 4 * a * (2 * a * h2 - fabsf(im)) * g;
	}
}

/* cells of one kind -> soft bits in coded order */
static void collect_llr(const nds_rx *r, const body *b, int kind, int bpc, int step, int len, float *out)
{
	for (int n = 0; n < NDS_NBODY; n++)
		for (int c = 0; c < NDS_NCAR; c++) {
			if (r->grid.kind[n][c] != kind) continue;
			float l[4];
			cell_llr(b, n, c, bpc, l);
			int j = r->grid.idx[n][c] * bpc;
			for (int i = 0; i < bpc; i++) out[(int)((13 + (int64_t)step * (j + i)) % len)] = l[i];
		}
}

static int decode_data(const float *llr, int level, uint8_t *payload)
{
	int P = nds_payload(level), ni = nds_info_bits(level);
	uint8_t bits[NDS_MAX_INFO];
	nds_viterbi(llr, ni, bits);
	nds_scramble(bits, ni);
	memset(payload, 0, P);
	for (int i = 0; i < 8 * P; i++) payload[i / 8] |= bits[i] << (7 - i % 8);
	uint32_t crc = 0;
	for (int i = 0; i < 32; i++) crc = crc << 1 | bits[8 * P + i];
	return crc == nds_crc32(payload, P) ? 0 : -1;
}

/* ---- blocks kept for combining ---- */
static int soft_find(const nds_rx *r, const nds_bi *b)
{
	for (int i = 0; i < NDS_RX_SOFT; i++) {
		const nds_bi *s = &r->soft[i].bi;
		if (r->soft[i].used && s->id == b->id && s->level == b->level && s->index == b->index && s->k == b->k) return i;
	}
	return -1;
}
static void soft_store(nds_rx *r, const nds_bi *b, int64_t t, const float *llr, int len)
{
	int s = soft_find(r, b);
	for (int i = 0; s < 0 && i < NDS_RX_SOFT; i++) if (!r->soft[i].used) s = i;
	if (s < 0) { s = 0; for (int i = 1; i < NDS_RX_SOFT; i++) if (r->soft[i].t < r->soft[s].t) s = i; }
	if (!r->soft[s].llr && !(r->soft[s].llr = malloc(sizeof(float) * NDS_MAX_CODED))) return;
	r->soft[s].used = 1; r->soft[s].bi = *b; r->soft[s].t = t;
	memcpy(r->soft[s].llr, llr, sizeof(float) * len);
}

/* ---- files ---- */
static void coll_try(nds_rx *r, nds_coll *f, const nds_bi *bi)
{
	int P = nds_payload(f->level), idx[NDS_MAX_BLOCKS], c = 0;
	uint8_t *blk[NDS_MAX_BLOCKS], *out = malloc((size_t)f->k * P);
	if (!out) return;
	for (int i = 0; i < NDS_MAX_BLOCKS && c < f->k; i++) if (f->got[i]) { idx[c] = i; blk[c++] = f->blk[i]; }
	nds_file nf;
	if (c == f->k && !nds_rs_solve(blk, idx, f->k, P, out) && !nds_header_parse(out, f->k * P, &nf)) {
		f->done = 1;
		if (r->on_file) r->on_file(r->user, &nf, bi);
	} else if (c == f->k) {
		/* good blocks that give a bad file: two files with the same ID (the ID does not cover
		   the time in the header). Start again with the newest block. */
		memset(f->got, 0, sizeof f->got);
		f->got[bi->index] = 1;
		f->have = 1;
	}
	free(out);
}

static void coll_add(nds_rx *r, const nds_bi *b, int64_t t, const uint8_t *payload)
{
	nds_coll *f = NULL;
	for (int i = 0; i < NDS_RX_FILES && !f; i++) {
		nds_coll *q = &r->file[i];
		if (q->used && q->id == b->id && q->level == b->level && q->k == b->k) f = q;
	}
	if (!f) {                               /* a free place, else the oldest one */
		f = &r->file[0];
		for (int i = 0; i < NDS_RX_FILES; i++) {
			if (!r->file[i].used) { f = &r->file[i]; break; }
			if (r->file[i].last < f->last) f = &r->file[i];
		}
		f->used = 1; f->done = 0; f->have = 0;
		f->id = b->id; f->level = b->level; f->k = b->k;
		memset(f->got, 0, sizeof f->got);
	}
	f->last = t; f->n = b->n;
	if (f->got[b->index]) return;
	int P = nds_payload(b->level);
	if (!f->blk[b->index] && !(f->blk[b->index] = malloc(NDS_MAX_PAYLOAD))) return;
	memcpy(f->blk[b->index], payload, P);
	f->got[b->index] = 1;
	f->have++;
	if (!f->done && f->have >= f->k) coll_try(r, f, b);
}

int nds_rx_prefix(const nds_coll *f, nds_file *head, uint8_t **data)
{
	if (!f->used || !f->got[0]) return 0;
	int P = nds_payload(f->level), c = 0;
	while (c < f->k && f->got[c]) c++;
	uint8_t *d = malloc((size_t)c * P);
	if (!d) return 0;
	for (int i = 0; i < c; i++) memcpy(d + (size_t)i * P, f->blk[i], P);
	if (nds_header_read(d, c * P, head)) { free(d); return 0; }
	int n = c * P - NDS_HEADER;
	if (n > head->len) n = head->len;
	memmove(d, d + NDS_HEADER, n);
	head->data = NULL;
	*data = d;
	return n;
}

/* try a block at t with offset f; guess: Block Info to use when it does not decode; 1 = block */
static int try_block(nds_rx *r, int64_t t, double f, float metric, const nds_bi *guess)
{
	if (t - 8 < r->z0) return 0;
	body *b = malloc(sizeof *b);
	float *llr = malloc(sizeof(float) * NDS_MAX_CODED);
	int res = 0;
	if (!b || !llr) goto out;
	r->tried++;
	double tau = 0, df, dt;
	for (int pass = 0; pass < 2; pass++) {
		demod_cells(r, t, f, tau, b);
		estimate(r, b, &df, &dt);
		if (pass == 1) break;
		f += df;                            /* pilots: frequency and mean delay, better than the sync */
		dt = fmax(-6, fmin(6, dt));
		int whole = (int)lround(dt);
		if (t + whole < r->z0) whole = 0;
		t += whole;
		tau = dt - whole;
	}
	estimate(r, b, &df, &dt);

	float bl[264];
	collect_llr(r, b, NDS_C_BI, 2, r->ilv_bi, 264, bl);
	for (int i = 0; i < 132; i++) bl[i] += bl[i + 132];
	uint8_t bits[NDS_BI_BITS], payload[NDS_MAX_PAYLOAD];
	nds_bi bi;
	nds_viterbi(bl, NDS_BI_BITS, bits);
	int known = !nds_bi_unpack(bits, &bi);
	if (!known) {
		if (!guess) goto out;
		bi = *guess;
	}
	int bpc = nds_bpc(bi.level), len = NDS_DATA_CELLS * bpc;
	collect_llr(r, b, NDS_C_DATA, bpc, r->ilv_data[bi.level], len, llr);
	int ok = !decode_data(llr, bi.level, payload);
	if (!known && !ok) goto out;
	if (!ok) {
		int s = soft_find(r, &bi);
		if (s >= 0) {
			for (int i = 0; i < len; i++) llr[i] += r->soft[s].llr[i];
			if (!decode_data(llr, bi.level, payload)) { ok = 1; r->combined++; }
		}
		if (!ok) soft_store(r, &bi, t, llr, len);
	}
	if (ok) { int s = soft_find(r, &bi); if (s >= 0) r->soft[s].used = 0; }

	res = 1;
	r->state = NDS_RX_SYNC;
	r->bi = bi; r->foff = f; r->snr = b->snr; r->metric = metric;
	if (ok) r->blk_ok++; else r->blk_bad++;
	r->nscope = 0;
	for (int n = 0; n < NDS_NBODY && r->nscope < 256; n += 5)
		for (int c = 0; c < NDS_NCAR && r->nscope < 256; c++)
			if (r->grid.kind[n][c] == NDS_C_DATA) {
				float complex h = b->h[n][c];
				r->scope[r->nscope++] = b->y[n][c] * conjf(h) / (crealf(h * conjf(h)) + 1e-20f);
			}
	if (ok && bi.level != NDS_CTRL) coll_add(r, &bi, t, payload);
	if (r->on_block) r->on_block(r->user, &bi, ok ? payload : NULL, ok);
	/* what comes next */
	r->fly = bi.level != NDS_CTRL && bi.index + 1 < bi.n && bi.index + 1 < 255;
	if (!r->fly) r->state = NDS_RX_SEARCH;           /* that was the last one */
	r->fly_t = t + BLK2; r->fly_f = f;
	r->fly_bi = bi; r->fly_bi.index++;
	r->misses = 0;
out:
	free(b); free(llr);
	return res;
}

/* everything whose samples are complete */
static void run_blocks(nds_rx *r)
{
	int64_t end = r->z0 + r->zn;
	for (;;) {
		int c = -1;
		for (int i = 0; i < r->ncand; i++) if (c < 0 || r->cand[i].t < r->cand[c].t) c = i;
		int64_t t = c >= 0 ? r->cand[c].t : INT64_MAX;
		int fly = r->fly && r->fly_t - 10 <= t;           /* the expected block comes first */
		if (fly) t = r->fly_t;
		if (t == INT64_MAX || t + BLK2 + MARGIN > end || t + SYNC2 > r->spos) return;
		int64_t was = t; int good = 0;
		if (fly) {
			nds_bi g = r->fly_bi; double f = r->fly_f;
			/* a sync near the expected place is a little more exact than the clock */
			for (int i = 0; i < r->ncand && !good; i++)
				if (llabs(r->cand[i].t - t) <= 10 && fabs(r->cand[i].f - f) < 5)
					good = try_block(r, r->cand[i].t, r->cand[i].f, r->cand[i].m, &g);
			if (!good) good = try_block(r, t, f, 0, &g);
			if (!good) {
				/* faded: keep the beat for some blocks, the transmission may go on */
				if (++r->misses > 3 || g.index + 1 >= g.n) { r->fly = 0; r->state = NDS_RX_SEARCH; }
				else { r->fly_t += BLK2; r->fly_bi.index++; }
				/* another station may have started here: its candidates are still in the list */
				continue;
			}
		} else {
			nds_cand k = r->cand[c];
			r->cand[c] = r->cand[--r->ncand];
			good = try_block(r, k.t, k.f, k.m, NULL);
			if (!good) continue;
		}
		/* peaks inside a decoded block are noise */
		for (int i = 0; i < r->ncand; )
			if (r->cand[i].t < was + BLK2 - 40) r->cand[i] = r->cand[--r->ncand]; else i++;
	}
}

static void run_baseband(nds_rx *r)
{
	while (r->z0 + r->zn - r->spos >= FFTN) { search_chunk(r); run_blocks(r); }
	run_blocks(r);
	r->hint = 0;
	for (int i = 0; i < r->ncand; i++) if (r->cand[i].m > r->hint) r->hint = r->cand[i].m;
	/* forget what no block can need any more */
	int64_t keep = r->z0 + r->zn - BLK2 - 4 * FFTN;
	if (keep > r->spos) keep = r->spos;
	if (keep - r->z0 > BLK2 / 2) {
		int d = (int)(keep - r->z0);
		memmove(r->z, r->z + d, sizeof(*r->z) * (r->zn - d));
		r->zn -= d; r->z0 = keep;
	}
}

void nds_rx_process(nds_rx *r, const float *x, int n)
{
	while (n > 0) {
		int m = r->incap - r->inn < n ? r->incap - r->inn : n;
		for (int i = 0; i < m; i++) {
			r->in[r->inn++] = x[i] * ((float)cos(r->ph) + I * (float)sin(r->ph));
			r->ph += r->dph;
			if (r->ph < -M_PI) r->ph += 2 * M_PI;
		}
		x += m; n -= m;
		/* output samples whose filter span is complete (next is relative to in[0]) */
		double pos = r->next + r->half;
		while (pos + r->half + 1 < r->inn && r->zn + NHOP <= r->zcap) {
			int i0 = (int)ceil(pos - r->half);
			if (i0 < 0) i0 = 0;
			double q = (i0 - pos + r->half) * PHASES;
			int k = (int)q;
			float fr = (float)(q - k), re = 0, im = 0;
			for (int i = i0; k < 2 * r->half * PHASES; i++, k += PHASES) {
				float h = r->fir[k] + fr * (r->fir[k + 1] - r->fir[k]);
				re += h * crealf(r->in[i]); im += h * cimagf(r->in[i]);
			}
			baseband_put(r, re + I * im);
			pos += r->step;
		}
		r->next = pos - r->half;
		int drop = (int)floor(pos) - r->half - 1;
		if (drop > r->inn) drop = r->inn;
		if (drop > 0) {
			memmove(r->in, r->in + drop, sizeof(*r->in) * (r->inn - drop));
			r->inn -= drop; r->in0 += drop; r->next -= drop;
		}
		run_baseband(r);
	}
}

void nds_rx_flush(nds_rx *r)
{
	float z[512] = {0};
	int left = (int)(r->step * (3 * FFTN + 4 * MARGIN)) + 4 * r->half;
	for (; left > 0; left -= 512) nds_rx_process(r, z, 512);
}
