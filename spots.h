/* spots.h - SSTV spots from the DX clusters
 *
 * The world's DX cluster spots are read now and then from public web feeds that carry the
 * whole cluster network (default: HamQTH and DX Summit, see SPOTS_DEFAULT_URLS), and only
 * the SSTV ones are kept: a comment that names SSTV or an SSTV mode (PD120, Scottie,
 * MMSSTV, EasyPal, ...), or a spot right on an SSTV calling frequency (14.230, 14.233,
 * 21.340, 28.680 MHz) whose comment names no other mode. They stay for SPOTS_KEEP seconds.
 *
 * Feeds understood: JSON arrays of spot objects (HamQTH api/v2: dxcall/spotter/freq/
 * comment/time; DX Summit: dx_call/de_call/frequency/info/time) and plain cluster lines
 * ("DX de SPOTTER:  14230.0  DXCALL  comment  0712Z").
 */
#ifndef SPOTS_H
#define SPOTS_H

#include <time.h>

#define SPOTS_DEFAULT_URLS "https://www.hamqth.com/api/v2/spots?limit=200 https://www.dxsummit.fi/api/v1/spots?limit_to=50"
#define SPOTS_KEEP (3 * 3600)

typedef struct {
    time_t t;               /* spot time (UTC) */
    double khz;
    char   dx[16], de[16];  /* the station spotted, the spotter */
    char   comment[64];
    int    by_freq;         /* kept only for its frequency (the comment says nothing) */
} spot;

/* urls: feeds separated by spaces ("" = none); on: downloads allowed */
void spots_init(const char *urls, int on);
/* allow or stop the download (off: no network connection at all; the list is emptied) */
void spots_online(int on);
/* the SSTV spots, newest first; returns the count */
int  spots_get(spot *out, int max);
/* 1 once after the list changed */
int  spots_changed(void);
/* the state for the UI: 0 nothing fetched yet, 1 ok, -1 no feed reachable */
int  spots_state(void);

/* for tests: every spot in a feed text (no filtering); now: for times given as HHMM only */
int  spots_parse(const char *text, time_t now, spot *out, int max);
/* 1: an SSTV spot (sets s->by_freq) */
int  spots_is_sstv(spot *s);

#endif
