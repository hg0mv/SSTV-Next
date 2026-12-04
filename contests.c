/* contests.c - SSTV contest and event calendar (see contests.h) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>
#include <pthread.h>
#include <stdatomic.h>
#ifdef _WIN32
#include <windows.h>
#include <winhttp.h>
#else
#include <dlfcn.h>
#include <unistd.h>
#endif
#include "contests.h"
#include "fileswap.h"

#define MAXEV   128
#define MAXTEXT 65536

/* the traditional SSTV contests as described in the SSTV Handbook (2012); whether each
   one is still held is not known - hence unverified, until the web list says otherwise */
static const char builtin[] =
    "@ 3 WE 03 12:00 24h | DARC SSTV Contest | https://www.darc.de/ | ? 80-10 m, RSV + nr\n"
    "@ 2 SAT 04 21:00-1d 24h | Russian SSTV Contest | | ? CQ RUSTEST, RSV + zone + nr\n"
    "@ 1 WE 05 00:00 48h | Danish SSTV Contest | | ? 80-2 m\n"
    "@ 08-01 00:00 31d | JASTA SSTV Activity | | ? all August, RSV + nr\n"
    "@ 1 SAT 12 12:00 24h | Ukrainian SSTV Contest | | ? CQ UKR Contest, 80-10 m\n";

static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;
static contest ev[MAXEV];
static int nev;
static atomic_int changed;
static atomic_int online = 1, kick;           /* downloads allowed; download now */
static char dir[300], web_url[300];

/* ------------------------------------------------------------ dates */

static time_t utc_mk(int y, int mo, int d, int h, int mi)
{
    /* days from civil (proleptic Gregorian), no time zone involved */
    y -= mo <= 2;
    long era = (y >= 0 ? y : y - 399) / 400;
    long yoe = y - era * 400;
    long doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    long days = era * 146097 + doe - 719468;
    return (time_t)days * 86400 + h * 3600 + mi * 60;
}
static int wday_of(int y, int mo, int d) { long days = (long)(utc_mk(y, mo, d, 0, 0) / 86400); return (int)(((days % 7) + 11) % 7); } /* 0 = Sunday */
static int mdays(int y, int mo) { static const int m[] = { 31,28,31,30,31,30,31,31,30,31,30,31 }; return mo == 2 && ((y % 4 == 0 && y % 100) || y % 400 == 0) ? 29 : m[mo - 1]; }

/* day of month of the Nth (n = 1..5, -1 = last) weekday wd in y/mo; 0 if none */
static int nth_wday(int y, int mo, int n, int wd)
{
    if (n > 0) {
        int d = 1 + (wd - wday_of(y, mo, 1) + 7) % 7 + 7 * (n - 1);
        return d <= mdays(y, mo) ? d : 0;
    }
    int last = mdays(y, mo);
    return last - (wday_of(y, mo, last) - wd + 7) % 7;
}

/* ------------------------------------------------------------ parsing */

static char *trim(char *s)
{
    while (isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
    return s;
}

static long dur_secs(const char *s)
{
    char *e; long v = strtol(s, &e, 10);
    if (v <= 0 || v > 400) return 0;
    if (*e == 'h' || *e == 'H') return v * 3600;
    if (*e == 'd' || *e == 'D') return v * 86400;
    return 0;
}

static void fill_text(contest *c, char **f, int nf)
{
    snprintf(c->name, sizeof c->name, "%s", nf > 0 ? f[0] : "");
    snprintf(c->url, sizeof c->url, "%s", nf > 1 ? f[1] : "");
    const char *note = nf > 2 ? f[2] : "";
    c->unverified = note[0] == '?';
    if (c->unverified) { note++; while (*note == ' ') note++; }
    snprintf(c->note, sizeof c->note, "%s", note);
    if (strncmp(c->url, "http://", 7) && strncmp(c->url, "https://", 8)) c->url[0] = 0;   /* only web links are opened */
}

int contests_parse(const char *text, contest *out, int max, int year_from, int year_to)
{
    int n = 0;
    const char *p = text;
    while (*p && n < max) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        char line[512];
        if (len >= sizeof line) len = sizeof line - 1;
        memcpy(line, p, len); line[len] = 0;
        p = nl ? nl + 1 : p + strlen(p);
        char *hash = strchr(line, '#'); if (hash) *hash = 0;
        char *s = trim(line);
        if (!*s) continue;
        char *f[5]; int nf = 0;
        for (char *t = s; nf < 5; ) {                   /* split at '|' */
            char *bar = strchr(t, '|');
            if (bar) *bar = 0;
            f[nf++] = trim(t);
            if (!bar) break;
            t = bar + 1;
        }
        if (s[0] == '@') {                              /* recurring */
            if (nf < 2 || !f[1][0]) continue;
            char a[8], b[8], c3[8], tm[16], du[8];
            int k = sscanf(f[0] + 1, " %7s %7s %7s %15s %7s", a, b, c3, tm, du);
            int fixed = k >= 3 && strchr(a, '-') != NULL;   /* @ MM-DD HH:MM DUR */
            int mo = 0, dd = 0, nth = 0, wd = -1, we = 0;
            const char *ts, *ds;
            if (fixed) {
                if (sscanf(a, "%d-%d", &mo, &dd) != 2) continue;
                ts = b; ds = c3;
            } else {
                if (k < 5) continue;
                nth = (a[0] == 'L' || a[0] == 'l') ? -1 : atoi(a);
                static const char *wn[] = { "SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT" };
                for (int i = 0; i < 7; i++) if (!strcasecmp(b, wn[i])) wd = i;
                if (!strcasecmp(b, "WE")) { wd = 6; we = 1; }
                mo = atoi(c3);
                if (wd < 0 || nth == 0 || nth > 5) continue;
                ts = tm; ds = du;
            }
            (void)we;
            int hh, mi, back = 0;
            if (sscanf(ts, "%d:%d", &hh, &mi) != 2 || hh < 0 || hh > 23 || mi < 0 || mi > 59) continue;
            if (strstr(ts, "-1d")) back = 1;
            long dur = dur_secs(ds);
            if (mo < 1 || mo > 12 || !dur) continue;
            for (int y = year_from; y <= year_to && n < max; y++) {
                int d = fixed ? dd : nth_wday(y, mo, nth, wd);
                if (d < 1 || d > mdays(y, mo)) continue;
                contest *c = &out[n];
                c->start = utc_mk(y, mo, d, hh, mi) - back * 86400;
                c->end = c->start + dur;
                fill_text(c, f + 1, nf - 1);
                n++;
            }
        } else {                                        /* dated */
            if (nf < 3 || !f[2][0]) continue;
            int y1, m1, d1, h1, i1, y2, m2, d2, h2, i2;
            if (sscanf(f[0], "%d-%d-%d %d:%d", &y1, &m1, &d1, &h1, &i1) != 5) continue;
            if (sscanf(f[1], "%d-%d-%d %d:%d", &y2, &m2, &d2, &h2, &i2) != 5) continue;
            if (m1 < 1 || m1 > 12 || m2 < 1 || m2 > 12 || d1 < 1 || d1 > 31 || d2 < 1 || d2 > 31) continue;
            contest *c = &out[n];
            c->start = utc_mk(y1, m1, d1, h1, i1);
            c->end = utc_mk(y2, m2, d2, h2, i2);
            if (c->end <= c->start) continue;
            fill_text(c, f + 2, nf - 2);
            n++;
        }
    }
    return n;
}

/* ------------------------------------------------------------ files */

static char *read_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *b = malloc(MAXTEXT + 1);
    size_t n = b ? fread(b, 1, MAXTEXT, f) : 0;
    fclose(f);
    if (!b) return NULL;
    b[n] = 0;
    return b;
}

static void reload(void)
{
    time_t now = time(NULL);
    struct tm g; gmtime_r(&now, &g);
    int y0 = g.tm_year + 1900 - 1, y1 = g.tm_year + 1900 + 1;
    static contest tmp[MAXEV];
    int n = 0;
    char p[400];
    snprintf(p, sizeof p, "%s/contests_web.txt", dir);
    char *web = read_file(p);
    if (web) { n += contests_parse(web, tmp + n, MAXEV - n, y0, y1); free(web); }
    else n += contests_parse(builtin, tmp + n, MAXEV - n, y0, y1);
    snprintf(p, sizeof p, "%s/contests.txt", dir);
    char *own = read_file(p);
    if (own) { n += contests_parse(own, tmp + n, MAXEV - n, y0, y1); free(own); }
    pthread_mutex_lock(&mx);
    memcpy(ev, tmp, sizeof ev[0] * (size_t)n);
    nev = n;
    pthread_mutex_unlock(&mx);
}

/* ------------------------------------------------------------ download */

typedef struct { char *b; size_t n; } buf;

#ifndef _WIN32
static size_t on_data(char *d, size_t sz, size_t nm, void *u)
{
    buf *b = u; size_t k = sz * nm;
    if (b->n + k > MAXTEXT) return 0;                   /* too big: stop */
    memcpy(b->b + b->n, d, k); b->n += k;
    return k;
}
#endif

/* the web list into b (0 ok) - libcurl loaded at run time on Linux, WinHTTP on Windows */
static int download(const char *url, buf *b)
{
#ifdef _WIN32
    wchar_t wurl[400];
    if (!MultiByteToWideChar(CP_UTF8, 0, url, -1, wurl, 400)) return -1;
    URL_COMPONENTS uc; memset(&uc, 0, sizeof uc); uc.dwStructSize = sizeof uc;
    wchar_t host[200], path[400];
    uc.lpszHostName = host; uc.dwHostNameLength = 200;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 400;
    if (!WinHttpCrackUrl(wurl, 0, 0, &uc)) return -1;
    int rc = -1;
    HINTERNET s = WinHttpOpen(L"SSTV-Next", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) return -1;
    WinHttpSetTimeouts(s, 15000, 15000, 15000, 15000);
    HINTERNET c = WinHttpConnect(s, host, uc.nPort, 0);
    HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", path, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                         uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0) : NULL;
    if (r && WinHttpSendRequest(r, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(r, NULL)) {
        DWORD code = 0, sz = sizeof code;
        WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &code, &sz, WINHTTP_NO_HEADER_INDEX);
        if (code == 200) {
            rc = 0;
            for (;;) {
                DWORD got = 0;
                if (b->n >= MAXTEXT) { rc = -1; break; }
                if (!WinHttpReadData(r, b->b + b->n, (DWORD)(MAXTEXT - b->n), &got)) { rc = -1; break; }
                if (!got) break;
                b->n += got;
            }
        }
    }
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    WinHttpCloseHandle(s);
    return rc;
#else
    static void *lib;
    if (!lib) lib = dlopen("libcurl.so.4", RTLD_NOW);
    if (!lib) lib = dlopen("libcurl-gnutls.so.4", RTLD_NOW);
    if (!lib) lib = dlopen("libcurl.so", RTLD_NOW);
    if (!lib) return -1;
    void *(*init)(void) = (void *(*)(void))dlsym(lib, "curl_easy_init");
    int (*setopt)(void *, int, ...) = (int (*)(void *, int, ...))dlsym(lib, "curl_easy_setopt");
    int (*perform)(void *) = (int (*)(void *))dlsym(lib, "curl_easy_perform");
    void (*cleanup)(void *) = (void (*)(void *))dlsym(lib, "curl_easy_cleanup");
    if (!init || !setopt || !perform || !cleanup) return -1;
    void *h = init();
    if (!h) return -1;
    setopt(h, 10002, url);                              /* CURLOPT_URL */
    setopt(h, 20011, on_data);                          /* CURLOPT_WRITEFUNCTION */
    setopt(h, 10001, (void *)b);                        /* CURLOPT_WRITEDATA */
    setopt(h, 52, 1L);                                  /* CURLOPT_FOLLOWLOCATION */
    setopt(h, 45, 1L);                                  /* CURLOPT_FAILONERROR */
    setopt(h, 13, 20L);                                 /* CURLOPT_TIMEOUT */
    setopt(h, 99, 1L);                                  /* CURLOPT_NOSIGNAL (threads) */
    setopt(h, 10018, "SSTV-Next");                      /* CURLOPT_USERAGENT */
    int rc = perform(h);
    cleanup(h);
    return rc == 0 ? 0 : -1;
#endif
}

/* a list that holds at least one event line, nothing that looks like a web page */
static int looks_like_list(const char *t)
{
    if (strstr(t, "<html") || strstr(t, "<HTML") || strstr(t, "<!DOCTYPE")) return 0;
    static contest tmp[8];
    return contests_parse(t, tmp, 8, 2000, 2100) > 0;
}

static void *updater(void *u)
{
    (void)u;
    for (;;) {
        atomic_store(&kick, 0);
        buf b = { atomic_load(&online) ? malloc(MAXTEXT + 1) : NULL, 0 };   /* offline: no connection at all */
        if (b.b && download(web_url, &b) == 0) {
            b.b[b.n] = 0;
            if (looks_like_list(b.b)) {
                char p[400], t[400];
                snprintf(p, sizeof p, "%s/contests_web.txt", dir);
                snprintf(t, sizeof t, "%s/contests_web.tmp", dir);
                FILE *f = fopen(t, "wb");
                if (f) {
                    int ok = fwrite(b.b, 1, b.n, f) == b.n;
                    ok &= fclose(f) == 0;
                    if (ok && file_replace(t, p) == 0) { reload(); atomic_store(&changed, 1); }
                    else remove(t);
                }
            }
        }
        free(b.b);
        for (int i = 0; i < 12 * 3600; i++) {           /* again in 12 hours; the dates move on daily */
#ifdef _WIN32
            Sleep(1000);
#else
            sleep(1);
#endif
            if (i % 3600 == 3599) { reload(); atomic_store(&changed, 1); }
            if (atomic_load(&kick)) break;               /* switched on: fetch now */
        }
    }
    return NULL;
}

void contests_online(int on)
{
    int was = atomic_exchange(&online, on ? 1 : 0);
    if (on && !was) atomic_store(&kick, 1);
}

void contests_init(const char *cfgdir, const char *url, int on)
{
    atomic_store(&online, on ? 1 : 0);
    snprintf(dir, sizeof dir, "%s", cfgdir);
    snprintf(web_url, sizeof web_url, "%s", url ? url : "");
    reload();
    if (web_url[0]) {
        pthread_t th;
        if (pthread_create(&th, NULL, updater, NULL) == 0) pthread_detach(th);
    }
}

int contests_changed(void) { return atomic_exchange(&changed, 0); }

static int cmp_ev(const void *a, const void *b)
{
    const contest *x = a, *y = b;
    return (x->start > y->start) - (x->start < y->start);
}

int contests_upcoming(time_t now, contest *res, int max)
{
    static contest out[MAXEV];                          /* only the UI thread calls this */
    pthread_mutex_lock(&mx);
    int n = 0;
    for (int pass = 0; pass < 2; pass++)                /* running ones, then the coming ones */
        for (int i = 0; i < nev; i++) {
            int run = ev[i].start <= now && ev[i].end > now;
            if ((pass == 0 && run) || (pass == 1 && ev[i].start > now)) {
                if (n < MAXEV) out[n++] = ev[i];
            }
        }
    pthread_mutex_unlock(&mx);
    /* sort each group by start; running group first */
    int r = 0; while (r < n && out[r].start <= now) r++;
    qsort(out, (size_t)r, sizeof out[0], cmp_ev);
    qsort(out + r, (size_t)(n - r), sizeof out[0], cmp_ev);
    /* the same event from two sources (web + own file): once */
    int k = 0;
    for (int i = 0; i < n; i++) {
        int dup = 0;
        for (int j = 0; j < k; j++) if (out[j].start == out[i].start && !strcasecmp(out[j].name, out[i].name)) dup = 1;
        if (!dup) out[k++] = out[i];
    }
    if (k > max) k = max;
    memcpy(res, out, sizeof out[0] * (size_t)k);
    return k;
}
