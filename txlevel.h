/* txlevel.h - automatic TX audio level search (taken over from FT-8 Next)
 *
 * While a steady tone is transmitted, the audio drive is raised step by step
 * and the radio's ALC and output power meters are read back over CAT. The
 * best drive is just below the point where the ALC starts to act or the
 * output power stops growing: there the transmitter is linear (clean signal,
 * no splatter) and still gives practically full power.
 *
 * Pure logic, no I/O: feed one measurement per step, transmit currentGain.
 */
#ifndef TXLEVEL_H
#define TXLEVEL_H

enum { TXL_RUNNING, TXL_DONE, TXL_FAILED };
enum {
    TXL_R_NONE,
    TXL_R_ALC_KNEE,       /* ALC started to act: result is just below it */
    TXL_R_POWER_PLATEAU,  /* output stopped growing: result is at the knee */
    TXL_R_MAX_DRIVE,      /* even the highest level is not enough */
    TXL_R_NO_OUTPUT,      /* no measurable RF output at all */
    TXL_R_HIGH_SWR,       /* antenna problem, stopped for safety */
    TXL_R_NO_METERS,      /* the radio reports neither ALC nor power */
    TXL_R_TOO_HOT         /* ALC acts even at the lowest level */
};

typedef struct {
    double gain_db;       /* TX level used for this step */
    int has_alc, has_power, has_swr;
    double alc;           /* 0..1 (Hamlib scale) */
    double power;         /* relative 0..1 or watts: only ratios are used */
    double swr;
} txl_sample;

typedef struct {
    double start_db, step_db, max_db, min_db;
    double alc_threshold; /* ALC reading that counts as "acting" */
    double backoff_db;    /* stay this far below the ALC knee */
    double plateau_ratio; /* < 3 % power growth per step = flat */
    double swr_limit;
} txl_params;

#define TXL_MAX_SAMPLES 128
typedef struct {
    txl_params p;
    double gain;
    int going_down, state, reason;
    double result;
    txl_sample s[TXL_MAX_SAMPLES];
    int n;
} txl_search;

void txl_defaults(txl_params *p);
void txl_init(txl_search *t, const txl_params *p);
int  txl_feed(txl_search *t, const txl_sample *in);   /* returns the state */
int  txl_had_alc(const txl_search *t);                 /* any step reported ALC */

#endif
