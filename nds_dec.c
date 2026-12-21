/* nds_dec - command line NDS-500 decoder: WAV -> received files */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nds_rx.h"
#include "wav.h"

static const char *outdir = ".";
static const char *lname[] = { "XR", "R", "F", "ctrl" };
static int verbose, files;
static double now;

/* the name comes from the air: letters, digits, - and _ only, the ending follows the content */
static void done(void *u, const nds_file *f, const nds_bi *bi)
{
	(void)u;
	char base[20], call[14], path[1024];
	int n = 0, c = 0;
	const char *dot = strrchr(f->name, '.');
	for (const char *p = f->name; *p && p != dot; p++)
		base[n++] = (*p >= '0' && *p <= '9') || (*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') || *p == '-' ? *p : '_';
	base[n] = 0;
	for (const char *p = f->call; *p; p++) call[c++] = *p > 32 && *p < 127 ? *p : '?';
	call[c] = 0;
	snprintf(path, sizeof path, "%s/%s_%04X.%s", outdir, n ? base : "nds", bi->id, nds_type_ext(f->type));
	FILE *o = fopen(path, "wb");
	if (!o) { perror(path); return; }
	size_t w = fwrite(f->data, 1, f->len, o);
	if (fclose(o) || w != (size_t)f->len) { perror(path); return; }
	files++;
	printf("%7.1fs received %s from %s, %d bytes, level %s\n", now, path, c ? call : "(no callsign)", f->len, lname[bi->level]);
	fflush(stdout);
}

static void block(void *u, const nds_bi *b, const uint8_t *p, int ok)
{
	(void)p;
	const nds_rx *r = u;
	if (verbose) printf("%7.1fs block %3d (k %d, n %d) level %s file %04X  %s  snr %+.1f dB  offset %+.1f Hz\n",
	                    now, b->index, b->k, b->n, lname[b->level], b->id, ok ? "ok " : "BAD", r->snr, r->foff);
}

int main(int argc, char **argv)
{
	int opt = 1;
	while (opt < argc && argv[opt][0] == '-') {
		if (!strcmp(argv[opt], "-v")) verbose = 1;
		else if (!strcmp(argv[opt], "-o") && opt + 1 < argc) outdir = argv[++opt];
		else break;
		opt++;
	}
	if (opt >= argc || argv[opt][0] == '-') { fprintf(stderr, "usage: nds_dec [-v] [-o dir] in.wav [more.wav ...]\n"); return 1; }
	static nds_rx r;
	double fs0 = 0;
	for (; opt < argc; opt++) {                /* several recordings: blocks of a file add up */
		double fs; long n;
		float *x = wav_read(argv[opt], &fs, &n);
		if (!x) return 1;
		if (fs0 && fs != fs0) { fprintf(stderr, "%s: different sample rate\n", argv[opt]); return 1; }
		if (!fs0 && nds_rx_init(&r, (int)fs, done, block, &r)) { fprintf(stderr, "%s: sample rate too low\n", argv[opt]); return 1; }
		fs0 = fs;
		int blk = (int)fs / 10;
		for (long i = 0; i < n; i += blk) {
			now = i / fs;
			nds_rx_process(&r, x + i, (int)(n - i < blk ? n - i : blk));
		}
		nds_rx_flush(&r);
		free(x);
	}
	printf("end: %ld blocks good, %ld bad, %ld combined, %ld sync candidates, %d files\n", r.blk_ok, r.blk_bad, r.combined, r.tried, files);
	for (int i = 0; i < NDS_RX_FILES; i++)
		if (r.file[i].used && !r.file[i].done)
			printf("incomplete: file %04X level %s, %d of %d blocks\n", r.file[i].id, lname[r.file[i].level], r.file[i].have, r.file[i].k);
	nds_rx_free(&r);
	return files ? 0 : 2;
}
