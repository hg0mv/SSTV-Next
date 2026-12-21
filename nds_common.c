/* nds_common.c - NDS-500: coding, erasure code and file layer (TX and RX) */
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "nds.h"

/* ---- levels ---- */
int nds_bpc(int level)       { return level == NDS_F ? 4 : level == NDS_R ? 2 : 1; }
int nds_payload(int level)   { return level == NDS_F ? 490 : level == NDS_R ? 242 : 119; }
int nds_info_bits(int level) { return NDS_DATA_CELLS * nds_bpc(level) / 2 - 6; }

/* ---- sequences and checksums ---- */
void nds_lfsr(uint8_t *bits, int n, unsigned s)
{
	for (int i = 0; i < n; i++) {
		bits[i] = s & 1;
		s = (s >> 1) | ((((s >> 8) ^ (s >> 4)) & 1) << 8);
	}
}

/* Without it constant data (control blocks, padding) gives a constant code word, that is steady
   carriers instead of a noise-like signal, and such blocks are lost even with strong signals */
void nds_scramble(uint8_t *info, int ni)
{
	uint8_t w[NDS_MAX_INFO];
	nds_lfsr(w, ni, 0x1A7);
	for (int i = 0; i < ni; i++) info[i] ^= w[i];
}

unsigned nds_crc16(const uint8_t *d, int n)
{
	unsigned c = 0xFFFF;
	for (int i = 0; i < n; i++) {
		c ^= (unsigned)d[i] << 8;
		for (int b = 0; b < 8; b++) c = (c & 0x8000 ? (c << 1) ^ 0x1021 : c << 1) & 0xFFFF;
	}
	return c;
}

uint32_t nds_crc32(const uint8_t *d, int n)
{
	uint32_t c = 0xFFFFFFFFu;
	for (int i = 0; i < n; i++) {
		c ^= d[i];
		for (int b = 0; b < 8; b++) c = c & 1 ? (c >> 1) ^ 0xEDB88320u : c >> 1;
	}
	return ~c;
}

/* ---- convolutional code, K = 7, 133/171 octal ---- */
static int parity7(unsigned v) { v ^= v >> 4; v ^= v >> 2; v ^= v >> 1; return v & 1; }

void nds_conv_encode(const uint8_t *in, int nin, uint8_t *out)
{
	unsigned st = 0;                    /* the six previous bits, newest on top */
	for (int i = 0; i < nin + 6; i++) {
		unsigned w = (i < nin ? (unsigned)in[i] << 6 : 0) | st;
		*out++ = parity7(w & 0133);
		*out++ = parity7(w & 0171);
		st = w >> 1;
	}
}

void nds_viterbi(const float *llr, int nin, uint8_t *out)
{
	int n = nin + 6;
	uint8_t o0[128], o1[128];
	for (unsigned w = 0; w < 128; w++) { o0[w] = parity7(w & 0133); o1[w] = parity7(w & 0171); }
	uint64_t *dec = malloc(sizeof(uint64_t) * n);
	if (!dec) { memset(out, 0, nin); return; }
	float a[64], b[64], *m = a, *q = b;
	for (int s = 0; s < 64; s++) m[s] = s ? -1e30f : 0;
	for (int i = 0; i < n; i++) {
		float x = llr[2 * i], y = llr[2 * i + 1], best = -1e30f;
		float g[4] = { x + y, x - y, -x + y, -x - y };                /* index 2 o0 + o1 */
		uint64_t d = 0;
		for (int s = 0; s < 64; s++) {                                /* s = w >> 1, w ends in 0 or 1 */
			int w = s << 1;
			float p0 = m[w & 63] + g[2 * o0[w] + o1[w]];
			float p1 = m[(w | 1) & 63] + g[2 * o0[w | 1] + o1[w | 1]];
			if (p1 > p0) { d |= (uint64_t)1 << s; p0 = p1; }
			q[s] = p0;
			if (p0 > best) best = p0;
		}
		for (int s = 0; s < 64; s++) q[s] -= best;
		dec[i] = d;
		float *t = m; m = q; q = t;
	}
	int s = 0;                          /* the tail ends in the zero state */
	for (int i = n - 1; i >= 0; i--) {
		if (i < nin) out[i] = s >> 5;
		s = ((s << 1) & 63) | (int)((dec[i] >> s) & 1);
	}
	free(dec);
}

/* ---- interleaver ---- */
static int gcd(int a, int b) { while (b) { int t = a % b; a = b; b = t; } return a; }
int nds_ilv_step(int len)
{
	int s = (int)lround(0.618 * len);
	while (gcd(s, len) != 1) s++;
	return s;
}

/* ---- Block Info ---- */
static uint8_t *put_bits(uint8_t *p, unsigned v, int n) { while (n--) *p++ = (v >> n) & 1; return p; }
static unsigned get_bits(const uint8_t **p, int n) { unsigned v = 0; while (n--) v = v << 1 | *(*p)++; return v; }

/* the CRC covers 44 bits: bit by bit, not a whole number of bytes */
static unsigned crc16_bits(const uint8_t *bits, int n)
{
	unsigned c = 0xFFFF;
	for (int i = 0; i < n; i++) {
		unsigned f = ((c >> 15) ^ bits[i]) & 1;
		c = (c << 1) & 0xFFFF;
		if (f) c ^= 0x1021;
	}
	return c;
}

void nds_bi_pack(const nds_bi *b, uint8_t *bits)
{
	uint8_t *p = put_bits(bits, 0, 2);
	p = put_bits(p, b->level, 2);
	p = put_bits(p, b->id, 16);
	p = put_bits(p, b->index, 8);
	p = put_bits(p, b->k, 8);
	p = put_bits(p, b->n, 8);
	put_bits(p, crc16_bits(bits, 44), 16);
}

int nds_bi_unpack(const uint8_t *bits, nds_bi *b)
{
	const uint8_t *p = bits;
	int ver = get_bits(&p, 2);
	b->level = get_bits(&p, 2);
	b->id    = get_bits(&p, 16);
	b->index = get_bits(&p, 8);
	b->k     = get_bits(&p, 8);
	b->n     = get_bits(&p, 8);
	if (get_bits(&p, 16) != crc16_bits(bits, 44) || ver) return -1;
	return b->k < 1 || b->k > 254 || b->n < 1 || b->index > 254 ? -1 : 0;
}

/* ---- the cells of the block body ---- */
void nds_grid_init(nds_grid *g)
{
	uint8_t s[NDS_NSYNC * NDS_NCAR], b[2 * 704];
	nds_lfsr(s, sizeof s, 0x1D5);
	nds_lfsr(b, sizeof b, 0x0F3);
	for (int i = 0; i < NDS_NSYNC * NDS_NCAR; i++) g->sync[i / NDS_NCAR][i % NDS_NCAR] = 1 - 2 * s[i];
	int np = 0, nb = 0, nd = 0, nc = 0;
	for (int n = 0; n < NDS_NBODY; n++)
		for (int c = 0; c < NDS_NCAR; c++) {
			g->pilot[n][c] = 0;
			if ((c + n) % 4 == 0) {
				int q = 2 * b[2 * np] + b[2 * np + 1];
				g->kind[n][c] = NDS_C_PILOT;
				g->idx[n][c] = np++;
				g->pilot[n][c] = (float complex)(M_SQRT2 * cexp(I * M_PI * (2 * q + 1) / 4));
			} else if (nc++ % 16 == 0) {
				g->kind[n][c] = NDS_C_BI;
				g->idx[n][c] = nb++;
			} else {
				g->kind[n][c] = NDS_C_DATA;
				g->idx[n][c] = nd++;
			}
		}
}

/* ---- GF(2^8), polynomial 0x11D ---- */
static uint8_t gexp[512], glog[256];
static void gf_init(void)
{
	if (gexp[0]) return;
	uint8_t e[512];
	int v = 1;
	for (int i = 0; i < 255; i++) {
		e[i] = e[i + 255] = v;
		glog[v] = i;
		v <<= 1;
		if (v & 0x100) v ^= 0x11D;
	}
	e[510] = e[0]; e[511] = e[1];
	memcpy(gexp + 1, e + 1, 511);
	gexp[0] = e[0];                     /* last: marks the table as ready */
}
static uint8_t ginv(uint8_t a) { return gexp[255 - glog[a]]; }
/* d ^= c * s */
static void gf_axpy(uint8_t *d, uint8_t c, const uint8_t *s, int n)
{
	if (!c) return;
	int l = glog[c];
	for (int i = 0; i < n; i++) if (s[i]) d[i] ^= gexp[l + glog[s[i]]];
}

int nds_rs_coef(int r, int t) { gf_init(); return ginv((uint8_t)((255 - r) ^ t)); }

void nds_rs_parity(const uint8_t *data, int k, int len, int r, uint8_t *out)
{
	memset(out, 0, len);
	for (int t = 0; t < k; t++) gf_axpy(out, nds_rs_coef(r, t), data + (size_t)t * len, len);
}

int nds_rs_solve(uint8_t *const *blk, const int *idx, int k, int len, uint8_t *out)
{
	gf_init();
	if (k < 1 || k > 254) return -1;
	uint8_t have[256] = {0}, miss[256];
	for (int i = 0; i < k; i++) {
		if (idx[i] < 0 || idx[i] > 254 || have[idx[i]]) return -1;
		have[idx[i]] = 1;
		if (idx[i] < k) memcpy(out + (size_t)idx[i] * len, blk[i], len);
	}
	int e = 0;
	for (int t = 0; t < k; t++) if (!have[t]) miss[e++] = t;
	if (!e) return 0;
	/* only the missing data blocks are unknown: e parity equations with e unknowns */
	uint8_t *a = calloc((size_t)e, e), *rhs = malloc((size_t)e * len);
	if (!a || !rhs) { free(a); free(rhs); return -1; }
	int row = 0, bad = 0;
	for (int i = 0; i < k; i++) {
		if (idx[i] < k) continue;
		int r = idx[i] - k;
		uint8_t *y = rhs + (size_t)row * len;
		memcpy(y, blk[i], len);
		for (int t = 0; t < k; t++) if (have[t]) gf_axpy(y, nds_rs_coef(r, t), out + (size_t)t * len, len);
		for (int j = 0; j < e; j++) a[row * e + j] = nds_rs_coef(r, miss[j]);
		row++;
	}
	for (int c = 0; c < e && !bad; c++) {
		int p = c;
		while (p < e && !a[p * e + c]) p++;
		if (p == e) { bad = 1; break; }         /* cannot happen with a Cauchy matrix */
		if (p != c) {
			for (int j = 0; j < e; j++) { uint8_t t = a[p * e + j]; a[p * e + j] = a[c * e + j]; a[c * e + j] = t; }
			for (int j = 0; j < len; j++) { uint8_t t = rhs[(size_t)p * len + j]; rhs[(size_t)p * len + j] = rhs[(size_t)c * len + j]; rhs[(size_t)c * len + j] = t; }
		}
		uint8_t iv = ginv(a[c * e + c]);
		int l = glog[iv];
		for (int j = 0; j < e; j++) { uint8_t *v = &a[c * e + j]; if (*v) *v = gexp[l + glog[*v]]; }
		for (int j = 0; j < len; j++) { uint8_t *v = &rhs[(size_t)c * len + j]; if (*v) *v = gexp[l + glog[*v]]; }
		for (int r = 0; r < e; r++) {
			uint8_t f = a[r * e + c];
			if (r == c || !f) continue;
			gf_axpy(a + r * e, f, a + c * e, e);
			gf_axpy(rhs + (size_t)r * len, f, rhs + (size_t)c * len, len);
		}
	}
	if (!bad) for (int j = 0; j < e; j++) memcpy(out + (size_t)miss[j] * len, rhs + (size_t)j * len, len);
	free(a); free(rhs);
	return bad ? -1 : 0;
}

/* ---- file layer ---- */
int nds_file_type(const uint8_t *d, int len)
{
	if (len >= 4 && !memcmp(d, "\xFF\x4F\xFF\x51", 4)) return NDS_T_J2K;
	if (len >= 3 && !memcmp(d, "\xFF\xD8\xFF", 3)) return NDS_T_JPEG;
	if (len >= 12 && !memcmp(d, "RIFF", 4) && !memcmp(d + 8, "WEBP", 4)) return NDS_T_WEBP;
	if (len >= 12 && !memcmp(d + 4, "ftypavi", 7)) return NDS_T_AVIF;
	if (len >= 8 && !memcmp(d, "\x89PNG\r\n\x1a\n", 8)) return NDS_T_PNG;
	for (int i = 0; i < len; i++)                       /* text: valid UTF-8 without control characters */
		if (d[i] < 32 && d[i] != '\n' && d[i] != '\r' && d[i] != '\t') return 0;
		else if (d[i] >= 0x80) {
			int m = d[i] >= 0xC2 && d[i] <= 0xDF ? 1 : (d[i] & 0xF0) == 0xE0 ? 2 : d[i] >= 0xF0 && d[i] <= 0xF4 ? 3 : 0;
			if (!m || i + m >= len) return 0;
			while (m--) if ((d[++i] & 0xC0) != 0x80) return 0;
		}
	return len ? NDS_T_TEXT : 0;
}

const char *nds_type_ext(int type)
{
	static const char *e[] = { "bin", "j2k", "jpg", "webp", "avif", "png", "txt" };
	return type >= 1 && type <= 6 ? e[type] : e[0];
}

static void be32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

void nds_header_build(const nds_file *f, uint8_t *h)
{
	memset(h, 0, NDS_HEADER);
	memcpy(h, "NDS", 3);
	h[3] = 1;
	h[4] = f->type;
	h[6] = f->len >> 16; h[7] = f->len >> 8; h[8] = f->len;
	memcpy(h + 9, f->call, strnlen(f->call, 12));
	memcpy(h + 21, f->name, strnlen(f->name, 16));
	be32(h + 37, nds_crc32(f->data, f->len));
	be32(h + 41, f->utc);
}

int nds_header_read(const uint8_t *h, int avail, nds_file *f)
{
	if (avail < NDS_HEADER || memcmp(h, "NDS", 3) || h[3] != 1) return -1;
	f->type = h[4];
	f->len = h[6] << 16 | h[7] << 8 | h[8];
	memcpy(f->call, h + 9, 12);  f->call[12] = 0;
	memcpy(f->name, h + 21, 16); f->name[16] = 0;
	f->utc = rd32(h + 41);
	f->data = h + NDS_HEADER;
	return 0;
}

int nds_header_parse(const uint8_t *h, int avail, nds_file *f)
{
	if (nds_header_read(h, avail, f) || f->len > avail - NDS_HEADER) return -1;
	return nds_crc32(f->data, f->len) == rd32(h + 37) ? 0 : -1;
}

int nds_file_id(const uint8_t *h) { return (int)nds_crc16(h + 6, 35); }

int nds_data_blocks(int len, int level)
{
	int P = nds_payload(level);
	return (len + NDS_HEADER + P - 1) / P;
}

/* blocks first .. first + count - 1; n: "blocks sent" field, the index after the last one */
static nds_block *make_blocks(const nds_file *f, int level, int first, int count)
{
	int P = nds_payload(level), k = nds_data_blocks(f->len, level);
	uint8_t *d = calloc(k, P);
	nds_block *b = calloc(count, sizeof *b);
	if (!d || !b) { free(d); free(b); return NULL; }
	nds_header_build(f, d);
	memcpy(d + NDS_HEADER, f->data, f->len);
	int id = nds_file_id(d);
	for (int i = 0; i < count; i++) {
		int x = first + i;
		b[i].bi = (nds_bi){ level, id, x, k, first + count };
		if (x < k) memcpy(b[i].payload, d + (size_t)x * P, P);
		else nds_rs_parity(d, k, P, x - k, b[i].payload);
	}
	free(d);
	return b;
}

static int fits(const nds_file *f, int level)
{
	return level >= NDS_XR && level <= NDS_F && f->len >= 1 && f->len <= 254 * nds_payload(level) - NDS_HEADER;
}

nds_block *nds_file_blocks(const nds_file *f, int level, int m, int *count)
{
	if (!fits(f, level)) return NULL;
	int k = nds_data_blocks(f->len, level);
	if (m < 0) m = (k + 7) / 8;
	if (k + m > NDS_MAX_BLOCKS) m = NDS_MAX_BLOCKS - k;
	*count = k + m;
	return make_blocks(f, level, 0, k + m);
}

nds_block *nds_parity_blocks(const nds_file *f, int level, int r, int count)
{
	if (!fits(f, level) || r < 0 || count < 1) return NULL;
	int k = nds_data_blocks(f->len, level);
	return k + r + count > NDS_MAX_BLOCKS ? NULL : make_blocks(f, level, k + r, count);
}

/* ---- control blocks ---- */
void nds_request_build(const nds_request *q, nds_block *b)
{
	memset(b, 0, sizeof *b);
	b->bi = (nds_bi){ NDS_CTRL, q->id, 0, 1, 1 };
	uint8_t *p = b->payload;
	p[0] = q->type;
	memcpy(p + 1, q->from, strnlen(q->from, 12));
	memcpy(p + 13, q->to, strnlen(q->to, 12));
	p[25] = q->id >> 8; p[26] = q->id;
	p[27] = q->level;
	p[28] = q->need;
	memcpy(p + 29, q->have, 32);
}

int nds_request_parse(const nds_block *b, nds_request *q)
{
	const uint8_t *p = b->payload;
	memset(q, 0, sizeof *q);
	q->type = p[0];
	memcpy(q->from, p + 1, 12);
	memcpy(q->to, p + 13, 12);
	q->id = p[25] << 8 | p[26];
	q->level = p[27];
	q->need = p[28];
	memcpy(q->have, p + 29, 32);
	return b->bi.level != NDS_CTRL || q->id != b->bi.id || q->level > NDS_F ||
	       (q->type != NDS_Q_REPEAT && q->type != NDS_Q_RECEIVED) ? -1 : 0;
}

/* ---- FFT ---- */
void nds_fft_init(float complex *tw, int n)
{
	for (int i = 0; i < n / 2; i++) tw[i] = (float complex)cexp(-2.0 * I * M_PI * i / n);
}

void nds_fft(float complex *x, int n, const float complex *tw, int inverse)
{
	for (int i = 1, j = 0; i < n; i++) {
		int bit = n >> 1;
		for (; j & bit; bit >>= 1) j ^= bit;
		j ^= bit;
		if (i < j) { float complex t = x[i]; x[i] = x[j]; x[j] = t; }
	}
	float sg = inverse ? -1.0f : 1.0f;
	for (int l = 2; l <= n; l <<= 1) {
		int h = l / 2, st = n / l;
		for (int i = 0; i < n; i += l)
			for (int j = 0; j < h; j++) {
				float wr = crealf(tw[j * st]), wi = sg * cimagf(tw[j * st]);
				float *a = (float *)&x[i + j], *b = (float *)&x[i + j + h];
				float tr = b[0] * wr - b[1] * wi, ti = b[0] * wi + b[1] * wr;
				b[0] = a[0] - tr; b[1] = a[1] - ti;
				a[0] += tr; a[1] += ti;
			}
	}
}
