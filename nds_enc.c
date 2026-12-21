/* nds_enc - command line NDS-500 encoder: file -> WAV */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "nds.h"
#include "wav.h"
#include "imgio.h"
#include "jp2.h"
#include "nds_pic.h"

#define SMALL 5000               /* a file up to this size is sent as it is, unless -b is given */

/* a .jp2 file is a JPEG 2000 codestream in boxes: the codestream alone is shorter */
static int jp2_codestream(const uint8_t *d, long len, long *off, long *n)
{
	if (len < 12 || memcmp(d, "\0\0\0\x0CjP  ", 8)) return -1;
	for (long p = 0; p + 8 <= len; ) {
		uint32_t l = (uint32_t)d[p] << 24 | (uint32_t)d[p + 1] << 16 | (uint32_t)d[p + 2] << 8 | d[p + 3];
		if (!l) l = (uint32_t)(len - p);
		if (l < 8 || l > (uint32_t)(len - p)) return -1;
		if (!memcmp(d + p + 4, "jp2c", 4)) { *off = p + 8; *n = l - 8; return 0; }
		p += l;
	}
	return -1;
}

int main(int argc, char **argv)
{
	int level = NDS_R, m = -1, fs = 48000, opt = 1, bytes = 0, pw = 320, ph = 256;
	const char *call = "", *name = NULL;
	double gain = 0.8;
	while (opt + 1 < argc && argv[opt][0] == '-') {
		const char *o = argv[opt], *v = argv[opt + 1];
		if (!strcmp(o, "-l")) level = !strcmp(v, "XR") ? NDS_XR : !strcmp(v, "R") ? NDS_R : !strcmp(v, "F") ? NDS_F : -1;
		else if (!strcmp(o, "-c")) call = v;
		else if (!strcmp(o, "-n")) name = v;
		else if (!strcmp(o, "-p")) m = atoi(v);
		else if (!strcmp(o, "-s")) fs = atoi(v);
		else if (!strcmp(o, "-g")) gain = atof(v);
		else if (!strcmp(o, "-b")) { if ((bytes = atoi(v)) < 300) level = -1; }
		else if (!strcmp(o, "-z")) { if (sscanf(v, "%dx%d", &pw, &ph) != 2 || pw < 16 || ph < 16 || pw > 4000 || ph > 4000) level = -1; }
		else break;
		opt += 2;
	}
	if (argc - opt != 2 || level < 0 || fs < 6000 || fs > 192000) {
		fprintf(stderr, "usage: nds_enc [-l XR|R|F] [-c CALL] [-n name.j2k] [-p parity_blocks] [-s sample_rate]\n"
		                "               [-g peak 0..1] [-b bytes] [-z 320x256] picture out.wav\n");
		return 1;
	}
	FILE *f = fopen(argv[opt], "rb");
	if (!f) { perror(argv[opt]); return 1; }
	static uint8_t buf[1 << 20];
	int made = 0;                    /* a new picture: the name gets its ending */
	long len = (long)fread(buf, 1, sizeof buf, f), off = 0;
	fclose(f);
	/* a large file, or a size asked for: make a small picture of it */
	if (bytes || len > SMALL) {
		int pl = 0, type, w = 0, h = 0, small = bytes ? bytes : 3000;
		image *img = img_load(argv[opt]);
		if (!img) img = jp2_load(argv[opt]);
		unsigned char *p = img ? nds_picture(img, pw, ph, small, &pl, &type, &w, &h) : NULL;
		image_free(img);
		if (p) {
			fprintf(stderr, "picture made smaller: %s %dx%d, %d bytes\n", type == NDS_T_J2K ? "JPEG 2000" : "JPEG", w, h, pl);
			memcpy(buf, p, pl);
			len = pl;
			made = 1;
			free(p);
		} else if (bytes) {
			fprintf(stderr, "%s: cannot make a picture of %d bytes of it\n", argv[opt], bytes);
			return 1;
		}
	}
	jp2_codestream(buf, len, &off, &len);
	nds_file nf = { .type = nds_file_type(buf + off, (int)len), .data = buf + off, .len = (int)len, .utc = 0 };
	struct stat sb;                  /* the time of the file: sent again it must be the same, the ID does not cover it */
	if (!stat(argv[opt], &sb)) nf.utc = (uint32_t)sb.st_mtime;
	if (!nf.type) { fprintf(stderr, "%s: not JPEG 2000, JPEG, WebP, AVIF, PNG or text\n", argv[opt]); return 1; }
	if (!name) { name = strrchr(argv[opt], '/'); name = name ? name + 1 : argv[opt]; }
	snprintf(nf.call, sizeof nf.call, "%s", call);
	const char *dot = strrchr(name, '.');
	if (made) {
		int stem = dot && dot != name ? (int)(dot - name) : (int)strlen(name);
		if (stem > 12) stem = 12;
		while (stem > 0 && ((unsigned char)name[stem] & 0xC0) == 0x80) stem--;      /* no half UTF-8 letter */
		snprintf(nf.name, sizeof nf.name, "%.*s.%s", stem, name, nds_type_ext(nf.type));
	} else snprintf(nf.name, sizeof nf.name, "%s", name);
	int nb; long n;
	nds_block *b = nds_file_blocks(&nf, level, m, &nb);
	if (!b) {
		fprintf(stderr, "%s: %ld bytes do not fit (at most %d at this level)\n", argv[opt], len, 254 * nds_payload(level) - NDS_HEADER);
		return 1;
	}
	float *x = nds_tx_render(b, nb, fs, &n);
	if (!x) { fprintf(stderr, "out of memory\n"); return 1; }
	fprintf(stderr, "%ld bytes, level %s, %d + %d blocks, %.0f s, file ID %04X\n",
	        len, level == NDS_XR ? "XR" : level == NDS_R ? "R" : "F", b->bi.k, nb - b->bi.k, nb * NDS_BLOCK_S, b->bi.id);
	for (long i = 0; i < n; i++) x[i] *= (float)gain;
	int e = wav_write(argv[opt + 1], x, n, fs);
	free(x); free(b);
	return e ? 1 : 0;
}
