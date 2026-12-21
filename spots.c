/* spots.c - SSTV spots from the DX clusters (see spots.h) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <math.h>
#include <time.h>
#include <pthread.h>
#include <stdatomic.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif
#include "spots.h"
#include "netget.h"

#define MAXSP   100                 /* SSTV spots kept */
#define MAXFEED 400                 /* spots read from one feed text */
#define MAXTEXT (512 * 1024)
#define PERIOD  60                  /* seconds between two downloads (HamQTH asks for >= 15) */

static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;
static spot sp[MAXSP];
static int nsp;
static atomic_int changed, state;
static atomic_int online = 1, kick, started;
static char urls[600];

/* ------------------------------------------------------------ parsing */

static time_t utc_mk(int y, int mo, int d, int h, int mi, int s)
{
    /* days from civil (H. Hinnant), no timegm() needed */
    y -= mo <= 2;
    long era = (y >= 0 ? y : y - 399) / 400;
    long yoe = y - era * 400;
    long doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    long days = era * 146097 + doe - 719468;
    return (time_t)days * 86400 + h * 3600 + mi * 60 + s;
}

/* "2026-12-06T06:25:52Z", "2026-12-06 06:25", or "0625Z" / "0625" (today, or yesterday) */
static time_t parse_time(const char *s, time_t now)
{
    int y, mo, d, h, mi, se = 0;
    while (*s == ' ') s++;
    if (sscanf(s, "%d-%d-%d%*1[T ]%d:%d:%d", &y, &mo, &d, &h, &mi, &se) >= 5 && y > 1990 && mo >= 1 && mo <= 12)
        return utc_mk(y, mo, d, h, mi, se);
    if (isdigit((unsigned char)s[0]) && isdigit((unsigned char)s[1]) && isdigit((unsigned char)s[2]) && isdigit((unsigned char)s[3])) {
        h = (s[0] - '0') * 10 + (s[1] - '0'); mi = (s[2] - '0') * 10 + (s[3] - '0');
        if (h < 24 && mi < 60) {
            time_t day = now - now % 86400, t = day + h * 3600 + mi * 60;
            if (t > now + 600) t -= 86400;
            return t;
        }
    }
    return now;
}

static double norm_khz(double f)
{
    if (f > 1e6) return f / 1000.0;         /* Hz */
    if (f > 0 && f < 1000) return f * 1000; /* MHz */
    return f;
}

/* printable ASCII only (the UI fonts), at most n-1 bytes */
static void clean(char *d, size_t n, const char *s, size_t len)
{
    size_t k = 0;
    for (size_t i = 0; i < len && k + 1 < n; i++) {
        unsigned char ch = (unsigned char)s[i];
        d[k++] = ch >= 32 && ch < 127 ? (char)ch : (ch >= 128 ? '?' : ' ');
    }
    while (k && d[k - 1] == ' ') k--;
    d[k] = 0;
    size_t i = 0; while (d[i] == ' ') i++;
    if (i) memmove(d, d + i, k - i + 1);
}

/* the value of "key" in one JSON object [o, e): a string (unescaped) or a bare word; 0 = missing/null */
static int json_val(const char *o, const char *e, const char *key, char *out, size_t n)
{
    char pat[40]; snprintf(pat, sizeof pat, "\"%s\"", key);
    size_t pl = strlen(pat);
    for (const char *p = o; p + pl < e; p++) {
        if (memcmp(p, pat, pl)) continue;
        const char *q = p + pl;
        while (q < e && isspace((unsigned char)*q)) q++;
        if (q >= e || *q != ':') continue;
        q++;
        while (q < e && isspace((unsigned char)*q)) q++;
        if (q < e && *q == '"') {
            char tmp[256]; size_t k = 0;
            for (q++; q < e && *q != '"'; q++) {
                char ch = *q;
                if (ch == '\\' && q + 1 < e) {
                    q++;
                    ch = *q == 'n' || *q == 't' || *q == 'r' ? ' ' : *q;
                    if (*q == 'u') { ch = '?'; q += q + 4 < e ? 4 : 0; }
                }
                if (k + 1 < sizeof tmp) tmp[k++] = ch;
            }
            clean(out, n, tmp, k);
            return 1;
        }
        const char *v = q;
        while (q < e && *q != ',' && *q != '}' && !isspace((unsigned char)*q)) q++;
        if (q - v == 4 && !memcmp(v, "null", 4)) return 0;
        clean(out, n, v, (size_t)(q - v));
        return out[0] != 0;
    }
    return 0;
}

static int json_any(const char *o, const char *e, const char *const *keys, char *out, size_t n)
{
    out[0] = 0;
    for (; *keys; keys++) if (json_val(o, e, *keys, out, n)) return 1;
    return 0;
}

static int from_json_obj(const char *o, const char *e, time_t now, spot *s)
{
    static const char *const kdx[] = { "dxcall", "dx_call", "dx", NULL };
    static const char *const kde[] = { "spotter", "de_call", "de", NULL };
    static const char *const kfr[] = { "freq", "frequency", NULL };
    static const char *const kcm[] = { "comment", "info", NULL };
    static const char *const ktm[] = { "time", NULL };
    char f[32], t[40];
    memset(s, 0, sizeof *s);
    if (!json_any(o, e, kdx, s->dx, sizeof s->dx) || !json_any(o, e, kfr, f, sizeof f)) return 0;
    json_any(o, e, kde, s->de, sizeof s->de);
    json_any(o, e, kcm, s->comment, sizeof s->comment);
    s->khz = norm_khz(atof(f));
    s->t = json_any(o, e, ktm, t, sizeof t) ? parse_time(t, now) : now;
    return s->khz > 100;
}

/* "DX de SP2ZIE:    14230.0  DF3TE        SSTV PD120 59                0712Z" */
static int from_line(const char *l, const char *e, time_t now, spot *s)
{
    memset(s, 0, sizeof *s);
    if (e - l < 30 || strncmp(l, "DX de ", 6)) return 0;
    const char *p = l + 6, *c = memchr(p, ':', (size_t)(e - p));
    if (!c) return 0;
    clean(s->de, sizeof s->de, p, (size_t)(c - p));
    p = c + 1;
    char *end;
    double f = strtod(p, &end);
    if (end == p || end > e) return 0;
    s->khz = norm_khz(f);
    p = end; while (p < e && *p == ' ') p++;
    const char *d0 = p; while (p < e && *p != ' ') p++;
    clean(s->dx, sizeof s->dx, d0, (size_t)(p - d0));
    /* the time: the last "HHMMZ" word of the line */
    const char *z = e; while (z > p && (z[-1] == ' ' || z[-1] == '\r' || z[-1] == 7)) z--;
    const char *tz = z;
    if (z - p >= 5 && z[-1] == 'Z' && isdigit((unsigned char)z[-5])) { tz = z - 5; s->t = parse_time(tz, now); }
    else s->t = now;
    clean(s->comment, sizeof s->comment, p, (size_t)(tz - p));
    return s->dx[0] && s->khz > 100;
}

int spots_parse(const char *text, time_t now, spot *out, int max)
{
    int n = 0;
    const char *p = text;
    while (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t') p++;
    if (*p == '[' || *p == '{') {                    /* JSON: every innermost object */
        const char *start = NULL; int str = 0;
        for (; *p && n < max; p++) {
            if (str) { if (*p == '\\' && p[1]) p++; else if (*p == '"') str = 0; continue; }
            if (*p == '"') str = 1;
            else if (*p == '{') start = p;
            else if (*p == '}' && start) { if (from_json_obj(start, p, now, &out[n])) n++; start = NULL; }
        }
        return n;
    }
    while (*p && n < max) {                          /* cluster lines */
        const char *e = strchr(p, '\n'); if (!e) e = p + strlen(p);
        if (from_line(p, e, now, &out[n])) n++;
        p = *e ? e + 1 : e;
    }
    return n;
}

/* ------------------------------------------------------------ the SSTV filter */

static int has_word(const char *up, const char *w)      /* w as a whole word in up */
{
    size_t l = strlen(w);
    for (const char *p = strstr(up, w); p; p = strstr(p + 1, w)) {
        int a = p == up || !isalnum((unsigned char)p[-1]);
        int b = !isalnum((unsigned char)p[l]);
        if (a && b) return 1;
    }
    return 0;
}

static int ham_band(double k)
{
    static const double b[][2] = { { 1810, 2000 }, { 3500, 4000 }, { 5250, 5450 }, { 7000, 7300 }, { 10100, 10150 },
        { 14000, 14350 }, { 18068, 18168 }, { 21000, 21450 }, { 24890, 24990 }, { 26965, 27405 }, { 28000, 29700 },
        { 50000, 54000 }, { 144000, 148000 }, { 430000, 440000 } };
    for (size_t i = 0; i < sizeof b / sizeof b[0]; i++) if (k >= b[i][0] && k <= b[i][1]) return 1;
    return 0;
}

int spots_is_sstv(spot *s)
{
    s->by_freq = 0;
    if (!ham_band(s->khz)) return 0;
    char up[sizeof s->comment];
    for (size_t i = 0; i < sizeof up; i++) up[i] = (char)toupper((unsigned char)s->comment[i]);
    up[sizeof up - 1] = 0;
    static const char *const any[] = { "SSTV", "EASYPAL", "HAMDRM", "NDS-500", "NDS500", "PD50", "PD90", "PD120", "PD160", "PD180",
        "PD240", "PD290", "SCOTTIE", "ROBOT36", "ROBOT 36", "ROBOT72", "ROBOT 72", "WRAASE", "PASOKON", NULL };
    for (int i = 0; any[i]; i++) if (strstr(up, any[i])) return 1;
    static const char *const word[] = { "DRM", "MARTIN M1", "MARTIN M2", "SC2-180", "SC2 180", "PICTURE", "PICTURES", "PIC", NULL };
    for (int i = 0; word[i]; i++) if (has_word(up, word[i])) return 1;
    /* right on an SSTV calling frequency, and the comment names no other mode */
    static const double cf[] = { 14230, 14233, 21340, 28680 };
    for (size_t i = 0; i < sizeof cf / sizeof cf[0]; i++)
        if (fabs(s->khz - cf[i]) <= 1.5) {
            static const char *const other[] = { "CW", "SSB", "USB", "LSB", "AM", "FM", "FT8", "FT4", "RTTY", "PSK",
                "PSK31", "JS8", "OLIVIA", "MFSK", NULL };
            for (int k = 0; other[k]; k++) if (has_word(up, other[k])) return 0;
            /* a two-digit RS report ("57", "59") is a phone QSO; SSTV gives RSV ("595") */
            for (const char *q = up; *q; q++)
                if (q[0] >= '1' && q[0] <= '5' && q[1] >= '1' && q[1] <= '9' && (q == up || !isalnum((unsigned char)q[-1]))
                    && !isalnum((unsigned char)q[2]) && q[2] != '.') return 0;
            s->by_freq = 1;
            return 1;
        }
    return 0;
}

/* ------------------------------------------------------------ the list */

static int same(const spot *a, const spot *b)
{
    return !strcasecmp(a->dx, b->dx) && fabs(a->khz - b->khz) < 1.0 && llabs((long long)(a->t - b->t)) < 15 * 60;
}

static int cmp_new(const void *a, const void *b)
{
    const spot *x = a, *y = b;
    return (x->t < y->t) - (x->t > y->t);
}

/* adds the SSTV spots of f; drops the old ones; 1 = the list changed */
static int merge(spot *f, int nf, time_t now)
{
    int ch = 0;
    pthread_mutex_lock(&mx);
    for (int i = 0; i < nf; i++) {
        if (f[i].t > now + 300) f[i].t = now;
        if (f[i].t < now - SPOTS_KEEP || !spots_is_sstv(&f[i])) continue;
        int k = 0;
        while (k < nsp && !same(&sp[k], &f[i])) k++;
        if (k < nsp) {                                   /* seen: the newer one wins */
            if (f[i].t > sp[k].t) {
                if (!f[i].comment[0]) snprintf(f[i].comment, sizeof f[i].comment, "%s", sp[k].comment);
                if (sp[k].by_freq == 0) f[i].by_freq = 0;
                sp[k] = f[i]; ch = 1;
            }
            continue;
        }
        if (nsp == MAXSP) { qsort(sp, (size_t)nsp, sizeof sp[0], cmp_new); nsp--; }
        sp[nsp++] = f[i]; ch = 1;
    }
    int k = 0;
    for (int i = 0; i < nsp; i++) if (sp[i].t >= now - SPOTS_KEEP) sp[k++] = sp[i];
    if (k != nsp) ch = 1;
    nsp = k;
    pthread_mutex_unlock(&mx);
    return ch;
}

static void nap(int s)
{
#ifdef _WIN32
    Sleep((DWORD)s * 1000);
#else
    sleep((unsigned)s);
#endif
}

static void *updater(void *u)
{
    (void)u;
    spot *f = malloc(sizeof *f * MAXFEED);
    if (!f) return NULL;
    for (;;) {
        atomic_store(&kick, 0);
        time_t now = time(NULL);
        if (atomic_load(&online)) {                     /* off: no connection at all */
            int ok = 0, ch = 0;
            char list[sizeof urls]; snprintf(list, sizeof list, "%s", urls);
            for (char *sv = NULL, *u1 = strtok_r(list, " \t,", &sv); u1; u1 = strtok_r(NULL, " \t,", &sv)) {
                if (!atomic_load(&online)) break;
                size_t n = 0;
                char *t = net_get(u1, MAXTEXT, &n);
                if (!t) continue;
                if (!strstr(t, "<html") && !strstr(t, "<HTML")) {
                    int nf = spots_parse(t, time(NULL), f, MAXFEED);
                    if (nf > 0) ok = 1;
                    ch |= merge(f, nf, time(NULL));
                }
                free(t);
            }
            if (atomic_load(&online)) {
                int was = atomic_exchange(&state, ok ? 1 : -1);
                if (ch || was != (ok ? 1 : -1)) atomic_store(&changed, 1);
            }
        } else if (merge(f, 0, now)) atomic_store(&changed, 1);
        for (int i = 0; i < PERIOD && !atomic_load(&kick); i++) nap(1);
    }
    return NULL;
}

void spots_online(int on)
{
    int was = atomic_exchange(&online, on ? 1 : 0);
    if (!on) {                                           /* off: forget what was there */
        pthread_mutex_lock(&mx); nsp = 0; pthread_mutex_unlock(&mx);
        atomic_store(&state, 0); atomic_store(&changed, 1);
    }
    if (on && !was) {
        atomic_store(&kick, 1);
        if (urls[0] && !atomic_exchange(&started, 1)) {
            pthread_t th;
            if (pthread_create(&th, NULL, updater, NULL) == 0) pthread_detach(th);
        }
    }
}

void spots_init(const char *u, int on)
{
    snprintf(urls, sizeof urls, "%s", u ? u : "");
    atomic_store(&online, 0);
    spots_online(on);                                    /* the thread starts only when switched on */
}

int spots_get(spot *out, int max)
{
    pthread_mutex_lock(&mx);
    qsort(sp, (size_t)nsp, sizeof sp[0], cmp_new);
    int n = nsp < max ? nsp : max;
    memcpy(out, sp, sizeof sp[0] * (size_t)n);
    pthread_mutex_unlock(&mx);
    return n;
}

int spots_changed(void) { return atomic_exchange(&changed, 0); }
int spots_state(void) { return atomic_load(&state); }
