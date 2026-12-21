/* nds_test.c - NDS-500: test vectors of the specification and a round trip (make check),
 * and the block success rate over simulated channels:
 *   nds_test sim XR|R|F|noise awgn|moderate|poor SNR[,SNR...] blocks [seed [carrier dB [k][o]]]
 * the carrier is at a random place within +-200 Hz, relative to the average signal power (k: keyed as CW dots, o: notch off)
 * SNR: average power against noise in 2500 Hz. The whole receiver runs, sync included. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nds_rx.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static uint64_t rs = 88172645463325252ull;
static double rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (rs >> 11) * (1.0 / 9007199254740992.0); }
static double gauss(void) { return sqrt(-2 * log(1 - rnd())) * cos(2 * M_PI * rnd()); }

/* ---- channel: two paths with Gaussian Doppler spectrum (Watterson) ---- */
static float complex *fading(long n, double spread)
{
	enum { H = 200 };                                   /* taps made at 50 Hz */
	long nc = n / 160 + 3;
	double complex *w = malloc(sizeof *w * (nc + 2 * H));
	double h[2 * H + 1], e = 0, s = spread / 2;
	for (int i = 0; i <= 2 * H; i++) { double t = (i - H) / 50.0; h[i] = exp(-4 * M_PI * M_PI * s * s * t * t); e += h[i] * h[i]; }
	for (long i = 0; i < nc + 2 * H; i++) w[i] = (gauss() + I * gauss()) * sqrt(0.5 / e / 2);   /* mean power 1/2 per path */
	double complex *c = calloc(nc, sizeof *c);
	for (long i = 0; i < nc; i++) for (int j = 0; j <= 2 * H; j++) c[i] += h[j] * w[i + j];
	float complex *g = malloc(sizeof *g * n);
	for (long i = 0; i < n; i++) { long k = i / 160; double a = (i % 160) / 160.0; g[i] = (float complex)(c[k] * (1 - a) + c[k + 1] * a); }
	free(w); free(c);
	return g;
}

static double car_db = -200, car_f; static int car_key, notch_off;

static float *channel(const float complex *x, long n, const char *chan, double snr, double foff)
{
	double spread = !strcmp(chan, "moderate") ? 0.5 : !strcmp(chan, "poor") ? 1.0 : 0;
	int d = !strcmp(chan, "moderate") ? 8 : 16;
	float complex *a = spread ? fading(n, spread) : NULL, *b = spread ? fading(n, spread) : NULL;
	float *y = malloc(sizeof *y * n);
	/* audio = Re{x e^jwt}: power 1/2; noise power over 4000 Hz */
	double sg = sqrt(0.5 / pow(10, snr / 10) * 4000 / 2500);
	for (long i = 0; i < n; i++) {
		float complex v = a ? a[i] * x[i] + (i >= d ? b[i] * x[i - d] : 0) : x[i];
		double p = fmod(2 * M_PI * (NDS_FC + foff) / NDS_FS * i, 2 * M_PI);
		y[i] = (float)((crealf(v) * cos(p) - cimagf(v) * sin(p) + sg * gauss()
		                + (car_key && i / 480 % 2 ? 0 : pow(10, car_db / 20) * sin(fmod(2 * M_PI * car_f / NDS_FS * i, 2 * M_PI)))) * 0.05);
	}
	free(a); free(b);
	return y;
}

/* ---- simulation ---- */
typedef struct { const nds_block *b; int bi, good, wrong; double snr; } tally;
static void on_block(void *u, const nds_bi *bi, const uint8_t *p, int ok)
{
	tally *t = u;
	if (!t->b || bi->id != 0x4E44 || bi->index > 253) { t->wrong++; return; }
	t->bi++;
	if (ok) { if (memcmp(p, t->b[bi->index].payload, nds_payload(bi->level))) t->wrong++; else t->good++; }
}

static int sim(int argc, char **argv)
{
	if (argc < 6) { fprintf(stderr, "usage: nds_test sim XR|R|F|noise awgn|moderate|poor SNR[,SNR...] blocks [seed]\n"); return 1; }
	int noise = !strcmp(argv[2], "noise"), lv = !strcmp(argv[2], "XR") ? NDS_XR : !strcmp(argv[2], "F") ? NDS_F : NDS_R;
	int total = atoi(argv[5]);
	if (argc > 6) rs ^= (uint64_t)atoi(argv[6]) * 0x9E3779B97F4A7C15ull;
	if (argc > 7) { car_db = atof(argv[7]); car_key = strchr(argv[7], 'k') != NULL; notch_off = strchr(argv[7], 'o') != NULL; }
	for (char *s = strtok(argv[4], ","); s; s = strtok(NULL, ",")) {
		double snr = atof(s);
		tally t = {0};
		long tried = 0, bad = 0; int sent = 0;
		while (sent < total) {                          /* 15 blocks per run: a 3 kB picture in R */
			int nb = total - sent < 15 ? total - sent : 15;
			nds_block *b = calloc(nb, sizeof *b);
			for (int i = 0; i < nb; i++) {
				b[i].bi = (nds_bi){ lv, 0x4E44, i, 200, nb };
				for (int j = 0; j < NDS_MAX_PAYLOAD; j++) b[i].payload[j] = (uint8_t)(rnd() * 256);
			}
			long n; float complex *x = nds_tx_baseband(b, nb, &n);
			long lead = 4000 + (long)(rnd() * 8000), tot = lead + n + 8000;
			float complex *z = calloc(tot, sizeof *z);
			if (!noise) memcpy(z + lead, x, sizeof *x * n);
			car_f = NDS_FC - 200 + rnd() * 400;
			float *y = channel(z, tot, argv[3], snr, rnd() * 160 - 80);
			nds_rx *r = malloc(sizeof *r);
			t.b = noise ? NULL : b;
			nds_rx_init(r, NDS_FS, NULL, on_block, &t);
			r->notch_off = notch_off;
			nds_rx_process(r, y, (int)tot);
			nds_rx_flush(r);
			tried += r->tried; bad += r->blk_bad;
			nds_rx_free(r); free(r); free(y); free(z); free(x); free(b);
			sent += nb;
		}
		if (noise) printf("noise only, %.0f s: %ld candidates tried, %d false blocks\n", total * NDS_BLOCK_S, tried, t.wrong);
		else printf("%-2s %-8s %+5.1f dB  block info %.3f  data %.3f  wrong %d  (%d blocks)\n",
		            argv[2], argv[3], snr, (double)t.bi / total, (double)t.good / total, t.wrong, total);
		fflush(stdout);
	}
	return 0;
}

/* ---- checks ---- */
static int hex_eq(const uint8_t *d, int n, const char *hex)
{
	char t[256];
	for (int i = 0; i < n; i++) sprintf(t + 2 * i, "%02x", d[i]);
	return !strcmp(t, hex);
}
static int bits_eq(unsigned seed, const char *want)
{
	uint8_t b[24];
	nds_lfsr(b, 24, seed);
	for (int i = 0; i < 24; i++) if (b[i] != want[i] - '0') return 0;
	return 1;
}

/* blocks of constant bytes and a repeat request, which is mostly zeros, must get through too */
static nds_block want[10]; static int want_ok;
static void on_const(void *u, const nds_bi *bi, const uint8_t *p, int ok)
{
	(void)u;
	if (ok && bi->index < 10 && !memcmp(p, want[bi->index].payload, nds_payload(bi->level))) want_ok++;
}
static int constant_blocks(int level, double snr)
{
	static const uint8_t v[3] = { 0x00, 0xFF, 0x55 };
	int nb = 3;
	memset(want, 0, sizeof want);
	if (level == NDS_CTRL) {
		nds_request q = { NDS_Q_REPEAT, "OE1XYZ", "HG0MV", 0x4E44, NDS_R, 3, { 0xF8, 0x7F } };
		nds_request_build(&q, &want[0]);
		nb = 1;
	} else for (int i = 0; i < nb; i++) {
		want[i].bi = (nds_bi){ level, 0x4E44, i, 200, nb };
		memset(want[i].payload, v[i], NDS_MAX_PAYLOAD);
	}
	long n; float *x = nds_tx_render(want, nb, NDS_FS, &n);
	double sg = 0.47 * M_SQRT1_2 * sqrt(pow(10, -snr / 10) * 4000 / 2500);
	for (long i = 0; i < n; i++) x[i] = (float)((x[i] + sg * gauss()) * 0.3);
	nds_rx *r = malloc(sizeof *r);
	nds_rx_init(r, NDS_FS, NULL, on_const, NULL);
	want_ok = 0;
	nds_rx_process(r, x, (int)n);
	nds_rx_flush(r);
	nds_rx_free(r); free(r); free(x);
	return want_ok == nb;
}

static uint8_t got[8192]; static int got_len, got_files; static char got_call[13];
static void on_file(void *u, const nds_file *f, const nds_bi *bi)
{
	(void)u; (void)bi;
	got_files++; got_len = f->len;
	memcpy(got, f->data, f->len);
	strcpy(got_call, f->call);
}

/* a file through a channel; the block numbers in lost are not sent (silence) */
static int roundtrip(int level, int len, double snr, int fs, const int *lost, int nlost)
{
	uint8_t d[8192];
	for (int i = 0; i < len; i++) d[i] = (uint8_t)(rnd() * 256);
	memcpy(d, "\xFF\x4F\xFF\x51", 4);
	nds_file f = { .type = NDS_T_J2K, .call = "HG0MV", .name = "test.j2k", .data = d, .len = len };
	int nb; long n;
	nds_block *b = nds_file_blocks(&f, level, -1, &nb);
	if (!b) return 0;
	float *x = nds_tx_render(b, nb, fs, &n);
	double sg = 0.47 * M_SQRT1_2 * sqrt(pow(10, -snr / 10) * (fs / 2.0) / 2500);     /* average 6.5 dB below peak */
	long bl = (long)(NDS_BLOCK_S * fs), pad = (long)NDS_TX_PAD * fs / NDS_FS;
	for (int i = 0; i < nlost; i++) memset(x + pad + lost[i] * bl, 0, sizeof *x * bl);
	for (long i = 0; i < n; i++) x[i] = (float)((x[i] + sg * gauss()) * 0.3);
	nds_rx *r = malloc(sizeof *r);
	nds_rx_init(r, fs, on_file, NULL, NULL);
	got_files = got_len = 0;
	for (long i = 0; i < n; i += 777) nds_rx_process(r, x + i, (int)(n - i < 777 ? n - i : 777));
	nds_rx_flush(r);
	nds_rx_free(r); free(r); free(x); free(b);
	return got_files == 1 && got_len == len && !memcmp(got, d, len) && !strcmp(got_call, "HG0MV");
}

int main(int argc, char **argv)
{
	if (argc > 1 && !strcmp(argv[1], "sim")) return sim(argc, argv);

	/* the table of test vectors in the specification */
	CHECK(bits_eq(0x1D5, "101010111001011100101110"));
	CHECK(bits_eq(0x0F3, "110011110101001100010000"));
	CHECK(bits_eq(0x1A7, "111001011100101110010111"));
	CHECK(nds_crc16((const uint8_t *)"123456789", 9) == 0x29B1);
	CHECK(nds_crc32((const uint8_t *)"123456789", 9) == 0xCBF43926u);
	CHECK(nds_rs_coef(0, 0) == 0xFD && nds_rs_coef(0, 1) == 0x7E && nds_rs_coef(1, 0) == 0x7E);
	uint8_t d3[12] = { 0,1,2,3, 1,2,3,4, 2,3,4,5 }, p[4], h[NDS_HEADER], c100[100] = { 0xFF, 0x4F, 0xFF, 0x51 };
	nds_rs_parity(d3, 3, 4, 0, p); CHECK(hex_eq(p, 4, "9d1dbedb"));
	nds_rs_parity(d3, 3, 4, 1, p); CHECK(hex_eq(p, 4, "031807cf"));
	nds_file f = { .type = NDS_T_J2K, .call = "HG0MV", .name = "bird.j2k", .data = c100, .len = 100 };
	nds_header_build(&f, h);
	CHECK(hex_eq(h, NDS_HEADER, "4e44530101000000644847304d5600000000000000626972642e6a326b000000000000000023e2e42b00000000"));
	CHECK(nds_ilv_step(264) == 163 && nds_ilv_step(1980) == 1229 && nds_ilv_step(3960) == 2447 && nds_ilv_step(7920) == 4897);
	CHECK(nds_info_bits(NDS_XR) == 984 && nds_info_bits(NDS_R) == 1974 && nds_info_bits(NDS_F) == 3954);

	/* cell counts */
	nds_grid *g = malloc(sizeof *g);
	nds_grid_init(g);
	int cnt[3] = {0};
	for (int n = 0; n < NDS_NBODY; n++) for (int c = 0; c < NDS_NCAR; c++) cnt[g->kind[n][c]]++;
	CHECK(cnt[NDS_C_PILOT] == 704 && cnt[NDS_C_BI] == 132 && cnt[NDS_C_DATA] == 1980);
	free(g);

	/* Block Info */
	nds_bi a = { NDS_F, 0xBEEF, 200, 201, 226 }, b;
	uint8_t bits[NDS_BI_BITS];
	nds_bi_pack(&a, bits);
	CHECK(!nds_bi_unpack(bits, &b) && b.level == a.level && b.id == a.id && b.index == a.index && b.k == a.k && b.n == a.n);
	bits[17] ^= 1;
	CHECK(nds_bi_unpack(bits, &b));

	/* erasure code: random k of k + m */
	for (int t = 0; t < 200; t++) {
		int k = 1 + (int)(rnd() * 120), m = 1 + (int)(rnd() * 100);
		static uint8_t data[254 * 16], all[255][16], out[254 * 16];
		uint8_t *bl[255]; int id[255];
		for (int i = 0; i < k * 16; i++) data[i] = (uint8_t)(rnd() * 256);
		for (int i = 0; i < k + m; i++) {
			id[i] = i;
			if (i < k) memcpy(all[i], data + i * 16, 16); else nds_rs_parity(data, k, 16, i - k, all[i]);
		}
		for (int i = 0; i < k; i++) { int j = i + (int)(rnd() * (k + m - i)), x = id[i]; id[i] = id[j]; id[j] = x; }
		for (int i = 0; i < k; i++) bl[i] = all[id[i]];
		CHECK(!nds_rs_solve(bl, id, k, 16, out) && !memcmp(out, data, k * 16));
	}

	/* repeat request: lose 4 of 13 + 2 blocks, fresh parity completes the file */
	{
		uint8_t c3[3000];
		for (int i = 0; i < 3000; i++) c3[i] = (uint8_t)(rnd() * 256);
		nds_file q = { .type = NDS_T_J2K, .call = "HG0MV", .name = "a.j2k", .data = c3, .len = 3000, .utc = 5 };
		int nb; nds_block *a3 = nds_file_blocks(&q, NDS_R, -1, &nb), *fx = nds_parity_blocks(&q, NDS_R, 2, 3), cb;
		CHECK(a3 && fx && nb == 15 && fx[0].bi.index == 15 && fx[2].bi.index == 17 && fx[0].bi.id == a3[0].bi.id && fx[2].bi.n == 18);
		CHECK(!nds_parity_blocks(&q, NDS_R, 240, 3));
		uint8_t *bl[13], out[13 * 242]; int ix[13], m = 0;
		for (int i = 4; i < 15; i++) { ix[m] = i; bl[m++] = a3[i].payload; }
		for (int i = 0; i < 2; i++) { ix[m] = fx[i + 1].bi.index; bl[m++] = fx[i + 1].payload; }
		nds_file g3;
		CHECK(!nds_rs_solve(bl, ix, 13, 242, out) && !nds_header_parse(out, sizeof out, &g3) && !memcmp(g3.data, c3, 3000));
		nds_request r1 = { NDS_Q_REPEAT, "OE1XYZ", "HG0MV", a3[0].bi.id, NDS_R, 2, { 0xF0, 0x7F } }, r2;
		nds_request_build(&r1, &cb);
		CHECK(!nds_request_parse(&cb, &r2) && !memcmp(&r1, &r2, sizeof r1));
		CHECK(cb.payload[0] == 1 && !memcmp(cb.payload + 13, "HG0MV", 6) && cb.payload[28] == 2 && cb.payload[29] == 0xF0);
		free(a3); free(fx);
	}

	CHECK(constant_blocks(NDS_XR, 0));
	CHECK(constant_blocks(NDS_R, 3));
	CHECK(constant_blocks(NDS_F, 10));
	CHECK(constant_blocks(NDS_CTRL, -3));

	/* the whole chain */
	int lost2[] = { 0, 5 }, lost3[] = { 0, 5, 6 };
	CHECK(roundtrip(NDS_R, 3000, 6, 48000, NULL, 0));
	CHECK(roundtrip(NDS_F, 3000, 12, 44100, NULL, 0));
	CHECK(roundtrip(NDS_XR, 700, 0, 11025, NULL, 0));
	CHECK(roundtrip(NDS_R, 3000, 6, 8000, lost2, 2));        /* 13 + 2: two may be lost, */
	CHECK(!roundtrip(NDS_R, 3000, 6, 8000, lost3, 3));       /* three not */

	printf(fails ? "nds: %d failures\n" : "nds: all tests passed\n", fails);
	return fails != 0;
}
