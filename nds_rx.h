/* nds_rx.h - NDS-500 receiver (audio samples -> blocks -> files) */
#ifndef NDS_RX_H
#define NDS_RX_H

#include "nds.h"

#define NDS_RX_FILES 8           /* files collected at the same time */
#define NDS_RX_SOFT  24          /* failed blocks kept for combining */
#define NDS_RX_CAND  32

enum { NDS_RX_SEARCH, NDS_RX_SYNC };

/* a block was tried: ok = 1 payload good, 0 only the Block Info is known (payload NULL) */
typedef void (*nds_block_fn)(void *user, const nds_bi *bi, const uint8_t *payload, int ok);
/* a complete file with a good CRC; the data is valid during the call only */
typedef void (*nds_file_fn)(void *user, const nds_file *f, const nds_bi *bi);

/* the blocks of one file */
typedef struct {
	int used, done;
	int id, level, k, n;
	int have;                        /* good blocks */
	uint8_t got[NDS_MAX_BLOCKS];
	uint8_t *blk[NDS_MAX_BLOCKS];
	int64_t last;                    /* position of the last block (for replacing) */
} nds_coll;

typedef struct { int64_t t; float f, m; } nds_cand;

typedef struct {
	/* ---- status for the user interface (read only) ---- */
	int state;                       /* NDS_RX_SEARCH / NDS_RX_SYNC */
	nds_bi bi;                       /* last block */
	double foff;                     /* frequency offset, Hz */
	double snr;                      /* dB in 2500 Hz, last block */
	double hint;                     /* best sync waiting for its block to end (0: none) */
	double metric;                   /* sync correlation of the last block */
	long blk_ok, blk_bad;            /* data CRC */
	long tried;                      /* sync candidates tried */
	long combined;                   /* blocks saved by adding an earlier copy */
	int notch;                       /* carriers being removed now */
	double notch_hz;                 /* audio frequency of the strongest one */
	float complex scope[256]; int nscope;    /* equalised data cells */

	nds_coll file[NDS_RX_FILES];

	/* ---- internals ---- */
	nds_block_fn on_block;
	nds_file_fn on_file;
	void *user;
	double ph, dph;                  /* mixer 1500 Hz -> 0 */
	double step, next;               /* resampler: input samples per output, next position */
	float *fir; int half;            /* prototype filter, half length in input samples */
	float complex *in; int inn, incap; int64_t in0;     /* mixed input, position of in[0] */
	int notch_off;                   /* 1: leave carriers alone (tests) */
	float complex *raw, *cut; int rawn;      /* notch: input frame, removed part (overlap-add) */
	float *win;
	float complex *z; int zn, zcap; int64_t z0;         /* 2 kHz baseband, position of z[0] */
	int64_t spos;                    /* searched up to here */
	float complex *tw, *ref, *spec, *work;
	float *met;                      /* metric: offsets x positions */
	nds_cand cand[NDS_RX_CAND]; int ncand;
	int fly; int64_t fly_t; double fly_f; nds_bi fly_bi;     /* the block expected next */
	int misses;                      /* expected blocks missed in a row */
	nds_grid grid;
	int ilv_bi, ilv_data[4];
	struct { int used; nds_bi bi; int64_t t; float *llr; } soft[NDS_RX_SOFT];
} nds_rx;

int  nds_rx_init(nds_rx *r, int input_fs, nds_file_fn on_file, nds_block_fn on_block, void *user);
void nds_rx_free(nds_rx *r);
void nds_rx_reset(nds_rx *r);        /* new audio stream; the blocks collected stay */
void nds_rx_process(nds_rx *r, const float *x, int n);
/* the start of a file whose first blocks are all there (progressive picture): bytes of the
   content, malloc'd; 0 if the header block is missing */
int  nds_rx_prefix(const nds_coll *f, nds_file *head, uint8_t **data);
void nds_rx_flush(nds_rx *r);        /* end of a recording: decode what is in the buffers */

#endif
