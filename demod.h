/* demod.h - FM discriminator for SSTV (instantaneous frequency in Hz)
 *
 * Streaming: fmdemod_process() takes one audio sample and returns the
 * frequency estimate, delayed by fmdemod_delay() samples. This same object
 * will be used by the live (ALSA) receiver.
 */
#ifndef DEMOD_H
#define DEMOD_H

#define FM_CENTER 1750.0     /* mixing frequency: freq = FM_CENTER + angle * fs / 2pi */

typedef struct fmdemod fmdemod;

fmdemod *fmdemod_new(double fs);
/* narrow modes: mixing frequency, low-pass cut-off and filter length of one's own;
 * taps = 2 * (delay) + 1 */
#define NFM_CENTER 2100.0    /* middle of 1900 Hz sync .. 2300 Hz white */
fmdemod *fmdemod_new_ex(double fs, double center, double cutoff, int taps);
/* the narrow-mode discriminator (MMSSTV narrow: 1600..2500 Hz band-pass) */
fmdemod *fmdemod_new_narrow(double fs);
double   fmdemod_center(const fmdemod *d);
void     fmdemod_free(fmdemod *d);
float    fmdemod_process(fmdemod *d, float x);
int      fmdemod_delay(const fmdemod *d);
/* for the picture of a weak signal: the same discriminator with a narrower low-pass, same delay */
fmdemod *fmdemod_new_soft(double fs);
/* filtered complex baseband (around FM_CENTER) of the sample just processed */
void     fmdemod_baseband(const fmdemod *d, float *re, float *im);

/* Offline helper: whole buffer -> frequency array, delay compensated */
float   *fm_demod_buffer(const float *x, long n, double fs);
/* the same, also giving the complex baseband (2 floats per sample, malloc'd) */
float   *fm_demod_buffer_ex(const float *x, long n, double fs, float **baseband);
/* the same with the weak-signal discriminator */
float   *fm_demod_buffer_soft(const float *x, long n, double fs);
/* the same with the narrow-mode discriminator */
float   *fm_demod_buffer_narrow(const float *x, long n, double fs, float **baseband);

#endif
