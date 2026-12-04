/* contests.h - SSTV contest and event calendar
 *
 * Sources, all in the same text format:
 *   - the list kept on the web (default https://hg0mv.hu/sstv/contests.txt), downloaded
 *     in the background now and then and cached in ~/.config/sstvnext/contests_web.txt;
 *     once there is a web list it replaces the built-in one
 *   - the built-in list (the traditional contests, marked unverified)
 *   - your own ~/.config/sstvnext/contests.txt, always added
 *
 * One event per line, fields separated by '|', times in UTC, '#' starts a comment:
 *   2027-05-08 10:00 | 2027-05-12 18:00 | ARISS SSTV event | https://www.ariss.org/ | 145.800 FM
 *   @ 3 WE 03 12:00 24h | DARC SSTV Contest | https://... | 80-10 m
 * Recurring lines start with '@':
 *   @ N DAY MM HH:MM[-1d] DUR   the Nth (1-5, L = last) MON..SUN of month MM; WE = weekend
 *                               (its Saturday); -1d starts the day before (e.g. 00:00 MSK)
 *   @ MM-DD HH:MM DUR           the same date every year
 * DUR: hours (24h) or days (31d). A note starting with '?' marks an unverified event.
 */
#ifndef CONTESTS_H
#define CONTESTS_H

#include <time.h>

typedef struct {
    time_t start, end;
    char   name[64];
    char   url[200];
    char   note[80];
    int    unverified;
} contest;

/* cfgdir: ~/.config/sstvnext; url: the web list ("" = no download); on: downloads allowed */
void contests_init(const char *cfgdir, const char *url, int on);
/* allow or stop the download (off: no network connection at all; the cached list stays) */
void contests_online(int on);
/* running and coming events (not yet ended), running first, then by start; returns the count */
int  contests_upcoming(time_t now, contest *out, int max);
/* 1 once after the list changed (a download arrived) */
int  contests_changed(void);

/* for tests: parse one text into a list (no files, no download) */
int  contests_parse(const char *text, contest *out, int max, int year_from, int year_to);

#endif
