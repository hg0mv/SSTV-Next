/* nds.h - NDS-500, narrow digital SSTV in 500 Hz (experimental, draft 0.2)
 *
 * 11 OFDM carriers around 1500 Hz, 30 ms symbols, self-contained blocks of
 * 7.92 s (sync + Block Info + data), K=7 convolutional code, and a Cauchy
 * Reed-Solomon erasure code across the blocks of a file.
 * Specification and simulations: docs/narrow.
 */
#ifndef NDS_H
#define NDS_H

#include <stdint.h>
#include <complex.h>

#define NDS_FC       1500.0      /* audio centre frequency */
#define NDS_FS       8000        /* sample rate of the specification */
#define NDS_NCAR     11          /* carriers k = -5 .. +5 */
#define NDS_NSYNC    8           /* sync symbols */
#define NDS_NBODY    256         /* symbols of the block body */
#define NDS_BLOCK_S  7.92        /* seconds per block */
#define NDS_BI_CELLS 132
#define NDS_DATA_CELLS 1980
#define NDS_BI_BITS  60          /* with the CRC-16 */
#define NDS_MAX_CODED 7920
#define NDS_MAX_INFO 3954
#define NDS_MAX_PAYLOAD 490
#define NDS_MAX_BLOCKS 255       /* k + m */
#define NDS_HEADER   45          /* file header bytes */

enum { NDS_XR, NDS_R, NDS_F, NDS_CTRL };                                    /* level field */
enum { NDS_T_J2K = 1, NDS_T_JPEG, NDS_T_WEBP, NDS_T_AVIF, NDS_T_PNG, NDS_T_TEXT };

typedef struct {
	int level;                   /* NDS_XR .. NDS_CTRL */
	int id;                      /* file ID */
	int index;                   /* 0..k-1 data, k.. parity */
	int k, n;                    /* data blocks, blocks in this transmission */
} nds_bi;

typedef struct {
	nds_bi bi;
	uint8_t payload[NDS_MAX_PAYLOAD];
} nds_block;

typedef struct {
	int type;                    /* NDS_T_... */
	char call[13], name[17];     /* NUL terminated here */
	uint32_t utc;
	const uint8_t *data;
	int len;
} nds_file;

/* what a block body cell carries: index of the pilot / BI cell / data cell */
enum { NDS_C_PILOT, NDS_C_BI, NDS_C_DATA };
typedef struct {
	uint8_t kind[NDS_NBODY][NDS_NCAR];
	int16_t idx[NDS_NBODY][NDS_NCAR];
	float complex pilot[NDS_NBODY][NDS_NCAR];       /* 0 where no pilot */
	float sync[NDS_NSYNC][NDS_NCAR];                /* +1 / -1 */
} nds_grid;
void nds_grid_init(nds_grid *g);

/* levels */
int nds_bpc(int level);                                 /* bits per cell */
int nds_payload(int level);                             /* bytes per block */
int nds_info_bits(int level);                           /* information bits, without the tail */

/* coding */
void     nds_lfsr(uint8_t *bits, int n, unsigned seed);
void     nds_scramble(uint8_t *info, int ni);            /* information bits of a block; the same call undoes it */
unsigned nds_crc16(const uint8_t *d, int n);
uint32_t nds_crc32(const uint8_t *d, int n);
void     nds_conv_encode(const uint8_t *in, int nin, uint8_t *out);         /* 2 (nin + 6) bits */
void     nds_viterbi(const float *llr, int nin, uint8_t *out);              /* llr > 0: bit 0 */
int      nds_ilv_step(int len);                         /* position j carries bit (13 + s j) mod len */
void     nds_bi_pack(const nds_bi *b, uint8_t *bits);
int      nds_bi_unpack(const uint8_t *bits, nds_bi *b);                     /* 0 = good */

/* erasure code: parity row r of k data blocks of len bytes (data: k * len bytes) */
int  nds_rs_coef(int r, int t);
void nds_rs_parity(const uint8_t *data, int k, int len, int r, uint8_t *out);
/* blk[i] with index idx[i], i < k: any k different blocks -> the k data blocks; 0 = ok */
int  nds_rs_solve(uint8_t *const *blk, const int *idx, int k, int len, uint8_t *out);

/* file layer */
int  nds_file_type(const uint8_t *d, int len);          /* from the content, 0 = unknown */
const char *nds_type_ext(int type);
void nds_header_build(const nds_file *f, uint8_t *h);
int  nds_header_read(const uint8_t *h, int avail, nds_file *f);             /* the fields only */
int  nds_header_parse(const uint8_t *h, int avail, nds_file *f);            /* checks length and CRC */
int  nds_file_id(const uint8_t *h);
/* the blocks of a file (malloc'd), m < 0: default parity; NULL if it does not fit */
nds_block *nds_file_blocks(const nds_file *f, int level, int m, int *count);
/* count parity blocks from row r on (block index k + r): the answer to a repeat request.
   f must be the same as in the first transmission, name and time too */
nds_block *nds_parity_blocks(const nds_file *f, int level, int r, int count);
int nds_data_blocks(int len, int level);                /* k for a content of len bytes */

/* control block: a repeat request, or "file received" */
enum { NDS_Q_REPEAT = 1, NDS_Q_RECEIVED = 2 };
typedef struct {
	int type;                    /* NDS_Q_... */
	char from[13], to[13];       /* the station asking, the station asked */
	int id, level;               /* the file and the level of its blocks */
	int need;                    /* blocks still needed */
	uint8_t have[32];            /* bitmap of the blocks received */
} nds_request;
void nds_request_build(const nds_request *q, nds_block *b);
int  nds_request_parse(const nds_block *b, nds_request *q);                 /* 0 = good */

/* radix-2 FFT, n a power of two; tw: n/2 factors from nds_fft_init */
void nds_fft_init(float complex *tw, int n);
void nds_fft(float complex *x, int n, const float complex *tw, int inverse);   /* not scaled */

/* transmitter (nds_tx.c) */
#define NDS_TX_PAD 200           /* samples at 8 kHz before the first block and after the last */
void nds_modulate_symbol(const float complex *cell, float complex *out);     /* adds 256 samples */
/* complex baseband at 8 kHz with the reference clipping chain, average power 1 */
float complex *nds_tx_baseband(const nds_block *b, int nb, long *nout);
/* audio around 1500 Hz at out_fs, peak = 1 */
float *nds_tx_render(const nds_block *b, int nb, int out_fs, long *nout);

#endif
