/* audio.h - ALSA capture/playback (capture thread taken over from DigiPan Next)
 *
 * Capture runs in its own thread and hands every block to a callback.
 * A WAV file can stand in for the sound card (testing without a radio).
 */
#ifndef AUDIO_H
#define AUDIO_H

#include <stddef.h>

typedef void (*audio_cb)(const float *x, int n, void *user);

int   audio_list(char devs[][128], int max);       /* capture: "default", "plughw:N,D" ... */
int   audio_out_list(char devs[][128], int max);   /* playback devices, same naming */
/* Text for a device in a list: on Linux "plughw:1,0  USB Audio CODEC", else the name. */
void  audio_dev_label(const char *dev, char *o, size_t n);

/* Input channel: 0 both mixed (mono), 1 left, 2 right - e.g. two receivers on the two
   channels of one sound card, or an SDR with two outputs. Takes effect at the next
   audio_start / audio_start_file. */
void  audio_set_channel(int ch);

/* Starts (or restarts) capture from an ALSA device. status gets a message. */
int   audio_start(const char *device, unsigned rate, audio_cb cb, void *user,
                  char *status, size_t ns);
/* Feeds a WAV file instead of a sound card, at 'speed' x real time (0: as fast as the
   callback returns - it holds the feed back while the receiver is busy). Any PCM/float
   WAV, any sample rate (resampled to 'rate'), the input channel setting applies.
   Loading runs in the feeding thread: see audio_file_state(). After the end the feed
   goes on with silence. */
int   audio_start_file(const char *path, unsigned rate, double speed, audio_cb cb, void *user,
                       char *status, size_t ns);
/* Reads raw 16-bit little-endian mono samples at in_rate from standard input (an SDR
   program piped in, e.g. rtl_fm ... | sstv_next --stdin 48000), resampled to 'rate'.
   The pipe sets the pace. At the end of the input the feed stops. */
int   audio_start_stdin(unsigned in_rate, unsigned rate, audio_cb cb, void *user, char *status, size_t ns);
enum { AF_NONE = 0, AF_LOADING, AF_PLAYING, AF_ERROR };
/* AF_* of the WAV input; pos = samples fed so far (silence after the end counted too),
   len = samples in the file (0 while loading) */
int   audio_file_state(long *pos, long *len);
void  audio_stop(void);
float audio_level(void);                           /* RMS of the last block, 0..1 */
int   audio_running(void);

/* Playback (TX). If wav_path is set, writes a WAV file instead of playing.
   On Windows a capture device name ("Microphone (USB Audio CODEC)") is taken as
   "the playback device of the same card"; a playback name is used as it is. */
typedef struct audio_out audio_out;
audio_out *audio_out_open(const char *device, const char *wav_path, unsigned rate, char *err, size_t ne);
int        audio_out_write(audio_out *o, const float *x, int n);   /* 0 = ok */
void       audio_out_close(audio_out *o, int drain);   /* Linux: the stream is kept open for the next one */
void       audio_out_release(void);                    /* close the kept stream (at exit) */

#endif
