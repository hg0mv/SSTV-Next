/* jp2.c - JPEG 2000 decoding and encoding through the system OpenJPEG library
 *
 * libopenjp2 is loaded at run time (dlopen), so it is not a build
 * dependency; without it JPEG 2000 pictures are only saved, not shown, and not made.
 * Only the small, stable part of the OpenJPEG 2.x API is used.
 */
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "jp2.h"

typedef struct {
	uint32_t dx, dy, w, h, x0, y0, prec, bpp, sgnd, resno_decoded, factor;
	int32_t *data;
	uint16_t alpha;
} opj_comp;

typedef struct {
	uint32_t x0, y0, x1, y1, numcomps;
	int color_space;
	opj_comp *comps;
	uint8_t *icc;
	uint32_t icclen;
} opj_img;

typedef struct { uint32_t dx, dy, w, h, x0, y0, prec, bpp, sgnd; } opj_cmptparm;

/* opj_cparameters_t up to the last member used; the same in every 2.x since 2.1 */
typedef struct {
	int tile_size_on, cp_tx0, cp_ty0, cp_tdx, cp_tdy;
	int cp_disto_alloc, cp_fixed_alloc, cp_fixed_quality;
	int *cp_matrice;
	char *cp_comment;
	int csty, prog_order;
	struct { uint32_t a[8]; int prg[2]; char order[5]; uint32_t tile; int32_t t[4]; uint32_t b[20]; } poc[32];
	uint32_t numpocs;
	int numlayers;
	float rates[100], distoratio[100];
	int numresolution, cblockw, cblockh, mode, irreversible, roi_compno, roi_shift, res_spec;
	int prcw[33], prch[33];
	char infile[4096], outfile[4096];
	int index_on;
	char index[4096];
	int offset_x0, offset_y0, sub_dx, sub_dy, decod_format, cod_format;
	int jpwl[2 + 16 * 2 + 16 * 3 + 4 + 16 * 2];
	int cp_cinema, max_comp_size, cp_rsiz;
	char tp_on, tp_flag, mct;
} opj_cparams;

static void *lib;
static int enc_ok;                       /* the encoder functions were found too */
static int tried;
static void *(*p_stream_file)(const char *, size_t, int);
static void  (*p_stream_destroy)(void *);
static void *(*p_create_decompress)(int);
static void  (*p_default_params)(void *);
static int   (*p_setup)(void *, void *);
static int   (*p_read_header)(void *, void *, opj_img **);
static int   (*p_decode)(void *, void *, opj_img *);
static int   (*p_end)(void *, void *);
static void  (*p_destroy_codec)(void *);
static void  (*p_image_destroy)(opj_img *);
static int   (*p_strict)(void *, int);              /* 2.5 and later, optional */
static void  (*p_set_read)(void *, size_t (*)(void *, size_t, void *));
static void  (*p_set_len)(void *, uint64_t);
static opj_img *(*p_image_create)(uint32_t, opj_cmptparm *, int);
static void *(*p_create_compress)(int);
static void  (*p_default_enc)(void *);
static int   (*p_setup_enc)(void *, void *, opj_img *);
static int   (*p_start)(void *, opj_img *, void *);
static int   (*p_encode)(void *, void *);
static int   (*p_end_enc)(void *, void *);
static void *(*p_stream_create)(size_t, int);
static void  (*p_set_write)(void *, size_t (*)(void *, size_t, void *));
static void  (*p_set_skip)(void *, int64_t (*)(int64_t, void *));
static void  (*p_set_seek)(void *, int (*)(int64_t, void *));
static void  (*p_set_user)(void *, void *, void (*)(void *));

static int load(void)
{
	if (tried) return lib != NULL;
	tried = 1;
#ifdef _WIN32
	const char *names[] = {"openjp2.dll", "libopenjp2-7.dll", "libopenjp2.dll", NULL};   /* next to the exe */
#else
	const char *names[] = {"libopenjp2.so.7", "libopenjp2.so", NULL};
#endif
	for (int i = 0; names[i] && !lib; i++) lib = dlopen(names[i], RTLD_NOW);
	if (!lib) return 0;
#define SYM(v, n) if (!(*(void **)&v = dlsym(lib, n))) { dlclose(lib); lib = NULL; return 0; }
	SYM(p_stream_file, "opj_stream_create_default_file_stream");
	SYM(p_stream_destroy, "opj_stream_destroy");
	SYM(p_create_decompress, "opj_create_decompress");
	SYM(p_default_params, "opj_set_default_decoder_parameters");
	SYM(p_setup, "opj_setup_decoder");
	SYM(p_read_header, "opj_read_header");
	SYM(p_decode, "opj_decode");
	SYM(p_end, "opj_end_decompress");
	SYM(p_destroy_codec, "opj_destroy_codec");
	SYM(p_image_destroy, "opj_image_destroy");
	*(void **)&p_strict = dlsym(lib, "opj_decoder_set_strict_mode");
#define ESYM(v, n) if (!(*(void **)&v = dlsym(lib, n))) return 1;      /* can still decode */
	ESYM(p_image_create, "opj_image_create");
	ESYM(p_create_compress, "opj_create_compress");
	ESYM(p_default_enc, "opj_set_default_encoder_parameters");
	ESYM(p_setup_enc, "opj_setup_encoder");
	ESYM(p_start, "opj_start_compress");
	ESYM(p_encode, "opj_encode");
	ESYM(p_end_enc, "opj_end_compress");
	ESYM(p_stream_create, "opj_stream_create");
	ESYM(p_set_read, "opj_stream_set_read_function");
	ESYM(p_set_len, "opj_stream_set_user_data_length");
	ESYM(p_set_write, "opj_stream_set_write_function");
	ESYM(p_set_skip, "opj_stream_set_skip_function");
	ESYM(p_set_seek, "opj_stream_set_seek_function");
	ESYM(p_set_user, "opj_stream_set_user_data");
	enc_ok = 1;
	return 1;
}

int jp2_available(void) { return load(); }

static image *decode(void *st, int fmt, int partial);

image *jp2_load(const char *path)
{
	if (!load()) return NULL;
	FILE *f = fopen(path, "rb");
	if (!f) return NULL;
	unsigned char sig[12] = {0};
	size_t n = fread(sig, 1, 12, f);
	fclose(f);
	int fmt;
	if (n >= 4 && sig[0] == 0xff && sig[1] == 0x4f && sig[2] == 0xff && sig[3] == 0x51) fmt = 0;   /* J2K codestream */
	else if (n >= 12 && !memcmp(sig + 4, "jP  ", 4)) fmt = 2;                                    /* JP2 file */
	else return NULL;
	void *st = p_stream_file(path, 1 << 20, 1);
	return st ? decode(st, fmt, 0) : NULL;
}

/* takes the stream st */
static image *decode(void *st, int fmt, int partial)
{
	void *codec = p_create_decompress(fmt);
	void *params = calloc(1, 1 << 16);       /* opj_dparameters_t, generously sized */
	opj_img *im = NULL;
	image *out = NULL;
	p_default_params(params);
	if (codec && p_setup(codec, params) && (!partial || (p_strict && p_strict(codec, 0))) &&
	    p_read_header(st, codec, &im) && p_decode(codec, st, im) && (p_end(codec, st) || partial)) {
		int nc = (int)im->numcomps;
		if (nc >= 1 && im->comps[0].data && (nc < 3 || (im->comps[1].data && im->comps[2].data)) && im->comps[0].w > 0 && im->comps[0].h > 0 && im->comps[0].w < 10000 && im->comps[0].h < 10000) {
			int w = (int)im->comps[0].w, h = (int)im->comps[0].h;
			out = image_new(w, h);
			for (int y = 0; y < h; y++)
				for (int x = 0; x < w; x++)
					for (int ch = 0; ch < 3; ch++) {
						opj_comp *c = &im->comps[nc >= 3 ? ch : 0];
						int cx = (int)(x * im->comps[0].dx / (c->dx ? c->dx : 1));
						int cy = (int)(y * im->comps[0].dy / (c->dy ? c->dy : 1));
						if (cx >= (int)c->w) cx = (int)c->w - 1;
						if (cy >= (int)c->h) cy = (int)c->h - 1;
						int v = c->data[(size_t)cy * c->w + cx];
						if (c->sgnd) v += 1 << (c->prec - 1);
						if (c->prec > 8) v >>= c->prec - 8;
						else if (c->prec < 8) v <<= 8 - c->prec;
						out->px[((size_t)y * w + x) * 3 + ch] = (unsigned char)(v < 0 ? 0 : v > 255 ? 255 : v);
					}
			/* sYCC (colour space 3) -> RGB */
			if (im->color_space == 3 && nc >= 3)
				for (int i = 0; i < w * h; i++) {
					unsigned char *p = out->px + i * 3;
					double Y = p[0], cb = p[1] - 128.0, cr = p[2] - 128.0;
					double r = Y + 1.402 * cr, g = Y - 0.344136 * cb - 0.714136 * cr, b = Y + 1.772 * cb;
					p[0] = (unsigned char)(r < 0 ? 0 : r > 255 ? 255 : r);
					p[1] = (unsigned char)(g < 0 ? 0 : g > 255 ? 255 : g);
					p[2] = (unsigned char)(b < 0 ? 0 : b > 255 ? 255 : b);
				}
		}
	}
	if (im) p_image_destroy(im);
	if (codec) p_destroy_codec(codec);
	p_stream_destroy(st);
	free(params);
	return out;
}

/* ---- from memory ---- */
typedef struct { const unsigned char *b; size_t len, pos; } rmem;
static size_t rmem_read(void *d, size_t n, void *u)
{
	rmem *m = u;
	if (m->pos >= m->len) return (size_t)-1;
	if (n > m->len - m->pos) n = m->len - m->pos;
	memcpy(d, m->b + m->pos, n);
	m->pos += n;
	return n;
}
static int64_t rmem_skip(int64_t n, void *u)
{
	rmem *m = u;
	if (n < 0 || (uint64_t)n > m->len - m->pos) { m->pos = m->len; return -1; }
	m->pos += (size_t)n;
	return n;
}
static int rmem_seek(int64_t p, void *u)
{
	rmem *m = u;
	if (p < 0 || (uint64_t)p > m->len) return 0;
	m->pos = (size_t)p;
	return 1;
}

image *jp2_load_mem(const unsigned char *data, int len, int partial)
{
	if (len < 60 || memcmp(data, "\xff\x4f\xff\x51", 4) || !load() || !enc_ok) return NULL;
	rmem m = { data, (size_t)len, 0 };
	void *st = p_stream_create(1 << 16, 1);
	if (!st) return NULL;
	p_set_read(st, rmem_read);
	p_set_skip(st, rmem_skip);
	p_set_seek(st, rmem_seek);
	p_set_user(st, &m, NULL);
	p_set_len(st, m.len);
	return decode(st, 0, partial);
}

/* ---- encoding ---- */
typedef struct { unsigned char *b; size_t len, cap, pos; int bad; } mem;

static int mem_room(mem *m, size_t end)
{
	if (end > m->cap) {
		size_t c = end * 2 + 4096;
		unsigned char *b = realloc(m->b, c);
		if (!b) { m->bad = 1; return 0; }
		memset(b + m->cap, 0, c - m->cap);
		m->b = b; m->cap = c;
	}
	if (end > m->len) m->len = end;
	return 1;
}
static size_t mem_write(void *d, size_t n, void *u)
{
	mem *m = u;
	if (!mem_room(m, m->pos + n)) return (size_t)-1;
	memcpy(m->b + m->pos, d, n);
	m->pos += n;
	return n;
}
static int64_t mem_skip(int64_t n, void *u)
{
	mem *m = u;
	if (n < 0 || !mem_room(m, m->pos + (size_t)n)) return -1;
	m->pos += (size_t)n;
	return n;
}
static int mem_seek(int64_t p, void *u)
{
	mem *m = u;
	if (p < 0 || !mem_room(m, (size_t)p)) return 0;
	m->pos = (size_t)p;
	return 1;
}

/* the comment "Created by OpenJPEG ..." is 1 % of a 3 kB picture: out of the main header */
static size_t strip_comment(unsigned char *b, size_t n)
{
	size_t p = 2;
	while (p + 4 <= n && b[p] == 0xff && b[p + 1] != 0x90) {         /* up to the first tile part */
		size_t l = 2 + ((size_t)b[p + 2] << 8 | b[p + 3]);
		if (p + l > n) break;
		if (b[p + 1] == 0x64) { memmove(b + p, b + p + l, n - p - l); n -= l; }
		else p += l;
	}
	return n;
}

static unsigned char *encode_once(const image *img, double bytes, size_t *len)
{
	opj_cmptparm cp[3];
	memset(cp, 0, sizeof cp);
	for (int c = 0; c < 3; c++) {
		cp[c].dx = cp[c].dy = 1;
		cp[c].w = (uint32_t)img->w; cp[c].h = (uint32_t)img->h;
		cp[c].prec = cp[c].bpp = 8;
	}
	opj_cparams *par = calloc(1, 1 << 16);   /* the library fills its own, longer structure */
	opj_img *im = p_image_create(3, cp, 1);
	void *codec = p_create_compress(0), *st = p_stream_create(1 << 16, 0);
	mem m = {0};
	int ok = 0;
	if (par && im && codec && st) {
		im->x1 = (uint32_t)img->w; im->y1 = (uint32_t)img->h;
		size_t n = (size_t)img->w * img->h;
		for (size_t i = 0; i < n; i++)
			for (int c = 0; c < 3; c++) im->comps[c].data[i] = img->px[i * 3 + c];
		p_default_enc(par);
		par->cp_disto_alloc = 1;
		par->irreversible = 1;           /* 9-7 wavelet */
		par->mct = 1;                    /* RGB -> YCbCr */
		par->numlayers = 1;
		par->rates[0] = (float)(3.0 * n / bytes);
		int s = img->w < img->h ? img->w : img->h;
		while (par->numresolution > 1 && s >> (par->numresolution - 1) < 2) par->numresolution--;
		p_set_write(st, mem_write);
		p_set_skip(st, mem_skip);
		p_set_seek(st, mem_seek);
		p_set_user(st, &m, NULL);
		ok = p_setup_enc(codec, par, im) && p_start(codec, im, st) && p_encode(codec, st) && p_end_enc(codec, st);
	}
	if (st) p_stream_destroy(st);
	if (codec) p_destroy_codec(codec);
	if (im) p_image_destroy(im);
	free(par);
	if (!ok || m.bad || m.len < 4) { free(m.b); return NULL; }
	*len = strip_comment(m.b, m.len);
	return m.b;
}

unsigned char *jp2_encode(const image *img, int max_bytes, int *len)
{
	if (!load() || !enc_ok || max_bytes < 200 || img->w < 1 || img->h < 1) return NULL;
	/* the rate control of the library is close, not exact: search the target that fills the limit */
	double lo = max_bytes * 0.5, hi = max_bytes + 200.0;
	unsigned char *best = NULL;
	size_t bl = 0;
	for (int i = 0; i < 10; i++) {
		double t = i ? (lo + hi) / 2 : max_bytes;
		size_t n = 0;
		unsigned char *b = encode_once(img, t, &n);
		if (!b) break;
		if (n <= (size_t)max_bytes) {
			lo = t;
			if (n > bl) { free(best); best = b; bl = n; b = NULL; }
		} else hi = t;
		free(b);
	}
	*len = (int)bl;
	return best;
}
