/* wavelog.c - uploads logged QSOs to a Wavelog server (see wavelog.h) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>
#include <pthread.h>
#ifndef _WIN32
#include <sys/stat.h>
#endif
#include "wavelog.h"
#include "netget.h"
#include "fileswap.h"

#define BODY_MAX   8192
#define REPLY_MAX  (256 * 1024)
#define RETRY_MIN  60
#define RETRY_MAX  900

static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static char qpath[400];
static char **q; static int nq, qcap;       /* the queue, oldest first */
static wl_cfg cfg;
static int on, blocked, delay, test_wanted;
static unsigned changes;                    /* counts wake(): new settings or QSO */
static time_t next_try;
static wl_send_fn sender;
static char st_text[200];
static int st_code;

static void set_status(int code, const char *text)      /* mx is held */
{
    st_code = code; snprintf(st_text, sizeof st_text, "%s", text);
}

static int ready(void) { return on && cfg.url[0] && cfg.key[0] && cfg.station[0]; }

#define INCOMPLETE "Wavelog: set server, API key and station ID"
#define REDIRECTS  "Wavelog: the server redirects - try https:// in the address"

/* switched on with something missing: nothing can go out, say so (mx is held) */
static void check_complete(void) { if (on && !ready()) set_status(-1, INCOMPLETE); }

/* ------------------------------------------------------------------ the queue */
static int push(const char *s, size_t len)              /* mx is held */
{
    if (nq == qcap) {
        int nc = qcap ? qcap * 2 : 16;
        char **p = realloc(q, (size_t)nc * sizeof *p); if (!p) return -1;
        q = p; qcap = nc;
    }
    char *c = malloc(len + 1); if (!c) return -1;
    memcpy(c, s, len); c[len] = 0;
    for (char *p = c; *p; p++) if (*p == '\n' || *p == '\r') *p = ' ';
    q[nq++] = c;
    return 0;
}

static void save(void)                                  /* mx is held */
{
    char tmp[420]; snprintf(tmp, sizeof tmp, "%s.tmp", qpath);
    FILE *f = fopen(tmp, "w"); if (!f) { set_status(-1, "Wavelog: cannot write the queue file"); return; }
#ifndef _WIN32
    fchmod(fileno(f), 0600);
#endif
    for (int i = 0; i < nq; i++) fprintf(f, "%s\n", q[i]);
    int bad = ferror(f);
    if (fclose(f) != 0 || bad || file_replace(tmp, qpath) != 0) set_status(-1, "Wavelog: cannot write the queue file");
}

static void drop_first(void)                            /* mx is held */
{
    free(q[0]);
    memmove(q, q + 1, (size_t)(--nq) * sizeof *q);
    save();
}

void wl_init(const char *queue_path)
{
    pthread_mutex_lock(&mx);
    while (nq) free(q[--nq]);
    memset(&cfg, 0, sizeof cfg);
    on = blocked = delay = test_wanted = 0; next_try = 0;
    set_status(0, "");
    snprintf(qpath, sizeof qpath, "%s", queue_path);
    FILE *f = fopen(qpath, "r");
    if (f) {
        char line[2048];
        while (fgets(line, sizeof line, f)) {
            size_t l = strcspn(line, "\r\n");
            if (l >= 5 && !strncmp(line + l - 5, "<EOR>", 5)) push(line, l);   /* a whole record only */
        }
        fclose(f);
    }
    pthread_mutex_unlock(&mx);
}

/* ------------------------------------------------------------ the pure parts */
void wl_endpoint(const char *url, const char *path, char *out, size_t n)
{
    char b[260];
    snprintf(b, sizeof b, "%s%s", strstr(url, "://") ? "" : "https://", url);
    size_t l = strlen(b);
    while (l && b[l - 1] == '/') b[--l] = 0;
    int index = l >= 9 && !strcmp(b + l - 9, "index.php");
    snprintf(out, n, "%s%s/%s", b, index ? "" : "/index.php", path);
}

/* appends s as the inside of a JSON string */
static int json_put(char *out, size_t n, size_t *o, const char *s)
{
    for (; *s; s++) {
        unsigned char ch = (unsigned char)*s;
        char e[8];
        if (ch == '"' || ch == '\\') snprintf(e, sizeof e, "\\%c", ch);
        else if (ch < 32) snprintf(e, sizeof e, "\\u%04x", ch);
        else { e[0] = (char)ch; e[1] = 0; }
        size_t l = strlen(e);
        if (*o + l + 1 > n) return -1;
        memcpy(out + *o, e, l + 1); *o += l;
    }
    return 0;
}

static int raw_put(char *out, size_t n, size_t *o, const char *s)
{
    size_t l = strlen(s);
    if (*o + l + 1 > n) return -1;
    memcpy(out + *o, s, l + 1); *o += l;
    return 0;
}

int wl_body(const wl_cfg *c, const char *adif, char *out, size_t n)
{
    size_t o = 0;
    if (raw_put(out, n, &o, "{\"key\":\"") || json_put(out, n, &o, c->key)
        || raw_put(out, n, &o, "\",\"station_profile_id\":\"") || json_put(out, n, &o, c->station)
        || raw_put(out, n, &o, "\",\"type\":\"adif\",\"string\":\"") || json_put(out, n, &o, adif)
        || raw_put(out, n, &o, "\"}")) return -1;
    return 0;
}

int wl_result(long status, const char *reply)
{
    if (status == 201 && reply && strstr(reply, "\"created\"")) return WL_OK;
    if (status == 400 && reply && strstr(reply, "\"abort\"")) return WL_REJECTED;
    if ((status >= 200 && status < 400) || status == 401 || status == 403 || status == 404) return WL_CONFIG;
    return WL_RETRY;
}

/* the first non-empty string after "key": (a string, or an array of strings) */
static void json_text(const char *j, const char *key, char *out, size_t n)
{
    out[0] = 0;
    char k[40]; snprintf(k, sizeof k, "\"%s\"", key);
    const char *p = j ? strstr(j, k) : NULL;
    if (!p) return;
    p += strlen(k);
    while (*p == ' ' || *p == ':' || *p == '[') p++;
    while (*p == '"') {
        size_t o = 0;
        for (p++; *p && *p != '"'; p++) {
            if (*p == '\\' && p[1]) p++;
            if (o + 1 < n) out[o++] = isprint((unsigned char)*p) || (unsigned char)*p >= 128 ? *p : ' ';
        }
        out[o] = 0;
        if (o || !*p) return;
        p++;
        while (*p == ' ' || *p == ',') p++;
    }
    if (!out[0]) {                                       /* a number */
        size_t o = 0;
        while (isdigit((unsigned char)*p) && o + 1 < n) out[o++] = *p++;
        out[o] = 0;
    }
}

/* ----------------------------------------------------------------- sending */
static void call_of(const char *adif, char *out, size_t n)
{
    const char *p = strstr(adif, "<CALL:");
    out[0] = 0;
    if (!p) return;
    int len = atoi(p + 6); p = strchr(p, '>');
    if (p && len > 0) snprintf(out, n, "%.*s", len, p + 1);
}

int wl_step(wl_send_fn send)
{
    pthread_mutex_lock(&mx);
    if (!ready() || !nq) { pthread_mutex_unlock(&mx); return WL_IDLE; }
    char url[400], body[BODY_MAX], call[32];
    wl_endpoint(cfg.url, "api/qso", url, sizeof url);
    int fits = wl_body(&cfg, q[0], body, sizeof body) == 0;
    call_of(q[0], call, sizeof call);
    set_status(1, "Wavelog: uploading...");
    pthread_mutex_unlock(&mx);

    char *reply = NULL; size_t len = 0;
    long code = fits ? send(url, body, REPLY_MAX, &reply, &len) : 0;
    int res = fits ? wl_result(code, reply) : WL_REJECTED;
    char why[120] = "", msg[200];
    json_text(reply, res == WL_REJECTED ? "messages" : "reason", why, sizeof why);
    free(reply);

    pthread_mutex_lock(&mx);
    if (res == WL_OK) {
        snprintf(msg, sizeof msg, "Wavelog: uploaded %s", call);
        set_status(0, msg); drop_first();
    } else if (res == WL_REJECTED) {
        snprintf(msg, sizeof msg, "Wavelog rejected %s: %s", call, why[0] ? why : "no reason given");
        char rej[420]; snprintf(rej, sizeof rej, "%s.rejected", qpath);
        FILE *f = fopen(rej, "a");
        if (f) {
#ifndef _WIN32
            fchmod(fileno(f), 0600);
#endif
            int ok = fprintf(f, "%s\n", q[0]) > 0;
            if (fclose(f) == 0 && ok) { set_status(2, msg); drop_first(); }
            else { set_status(-1, "Wavelog: cannot write the file of rejected QSOs"); res = WL_CONFIG; }
        } else { set_status(-1, "Wavelog: cannot write the file of rejected QSOs"); res = WL_CONFIG; }
    } else if (res == WL_CONFIG) {
        if (code >= 300 && code < 400) snprintf(msg, sizeof msg, REDIRECTS);
        else if (why[0]) snprintf(msg, sizeof msg, "Wavelog: %s (HTTP %ld)", why, code);
        else snprintf(msg, sizeof msg, "Wavelog: no Wavelog at this address? (HTTP %ld)", code);
        set_status(-1, msg);
    } else {
        if (code) snprintf(msg, sizeof msg, "Wavelog: server error (HTTP %ld) - trying again later", code);
        else snprintf(msg, sizeof msg, "Wavelog: no answer - trying again later");
        set_status(2, msg);
    }
    pthread_mutex_unlock(&mx);
    return res;
}

/* ------------------------------------------------------------- the Test button */
static void url_escape(const char *s, char *out, size_t n)
{
    size_t o = 0;
    for (; *s && o + 4 < n; s++) {
        unsigned char ch = (unsigned char)*s;
        if (isalnum(ch) || ch == '-' || ch == '_' || ch == '.') out[o++] = (char)ch;
        else o += (size_t)snprintf(out + o, n - o, "%%%02X", ch);
    }
    out[o] = 0;
}

int wl_check(wl_send_fn send, char *msg, size_t n)
{
    pthread_mutex_lock(&mx);
    wl_cfg c = cfg;
    pthread_mutex_unlock(&mx);
    if (!c.url[0] || !c.key[0] || !c.station[0]) { snprintf(msg, n, INCOMPLETE); return -1; }

    char key[200], path[240], url[500], *r = NULL; size_t len = 0;
    url_escape(c.key, key, sizeof key);
    snprintf(path, sizeof path, "api/station_info/%s", key);
    wl_endpoint(c.url, path, url, sizeof url);
    long code = send(url, NULL, REPLY_MAX, &r, &len);
    if (code != 200 || !r || r[strspn(r, " \r\n\t")] != '[') {
        if (code == 401) snprintf(msg, n, "Wavelog: wrong API key");
        else if (code >= 300 && code < 400) snprintf(msg, n, REDIRECTS);
        else if (code) snprintf(msg, n, "Wavelog: no Wavelog at this address? (HTTP %ld)", code);
        else snprintf(msg, n, "Wavelog: no answer from the server");
        free(r); return -1;
    }
    /* the profile with this station_id: one flat object of the array */
    char call[32] = "", name[64] = ""; int found = 0;
    for (char *o = strchr(r, '{'); o && !found; ) {
        char *e = strchr(o, '}'); if (!e) break;
        *e = 0;
        char id[16]; json_text(o, "station_id", id, sizeof id);
        if (!strcmp(id, c.station)) {
            found = 1;
            json_text(o, "station_callsign", call, sizeof call);
            json_text(o, "station_profile_name", name, sizeof name);
        }
        o = strchr(e + 1, '{');
    }
    free(r); r = NULL;
    if (!found) { snprintf(msg, n, "Wavelog: station profile %s not found", c.station); return -1; }

    snprintf(path, sizeof path, "api/auth/%s", key);
    wl_endpoint(c.url, path, url, sizeof url);
    code = send(url, NULL, REPLY_MAX, &r, &len);
    const char *rg = code == 200 && r ? strstr(r, "<rights>") : NULL;
    int write = 0;
    if (rg) for (rg += 8; *rg && *rg != '<'; rg++) if (*rg == 'w') write = 1;
    free(r);
    if (!write) { snprintf(msg, n, rg ? "Wavelog: this API key is read only" : "Wavelog: cannot check the rights of the key"); return -1; }
    snprintf(msg, n, "OK: %s / %s", call, name);
    return 0;
}

/* -------------------------------------------------------------- the thread */
static void wake(void);

static void *worker(void *unused)
{
    (void)unused;
    pthread_mutex_lock(&mx);
    for (;;) {
        if (test_wanted) {
            test_wanted = 0;
            set_status(1, "Wavelog: testing...");
            pthread_mutex_unlock(&mx);
            char m[200]; int ok = wl_check(sender, m, sizeof m) == 0;
            pthread_mutex_lock(&mx);
            set_status(ok ? 0 : -1, m);
            if (ok) { blocked = delay = 0; next_try = 0; }
            continue;
        }
        if (!ready() || !nq || blocked) { pthread_cond_wait(&cv, &mx); continue; }
        if (time(NULL) < next_try) {
            struct timespec ts = { next_try, 0 };
            pthread_cond_timedwait(&cv, &mx, &ts);
            continue;
        }
        unsigned before = changes;
        pthread_mutex_unlock(&mx);
        int res = wl_step(sender);
        pthread_mutex_lock(&mx);
        if (changes != before) continue;        /* changed while sending: try again at once */
        if (res == WL_CONFIG) blocked = 1;
        else if (res == WL_RETRY) {
            delay = !delay ? RETRY_MIN : delay * 2 > RETRY_MAX ? RETRY_MAX : delay * 2;
            next_try = time(NULL) + delay;
        } else { delay = 0; next_try = 0; }
    }
    return NULL;
}

void wl_start_with(wl_send_fn send)
{
    static int started;
    if (started) return;
    pthread_t t;
    sender = send;
    if (pthread_create(&t, NULL, worker, NULL) != 0) return;
    pthread_detach(t);
    started = 1;
}

void wl_start(void) { wl_start_with(net_request); }

static void wake(void) { changes++; blocked = delay = 0; next_try = 0; pthread_cond_signal(&cv); }   /* mx is held */

void wl_config(const wl_cfg *c, int enable)
{
    pthread_mutex_lock(&mx);
    if (on != !!enable || strcmp(cfg.url, c->url) || strcmp(cfg.key, c->key) || strcmp(cfg.station, c->station)) {
        cfg = *c; on = !!enable;
        set_status(0, "");
        check_complete();
        wake();
    }
    pthread_mutex_unlock(&mx);
}

void wl_queue(const char *adif)
{
    pthread_mutex_lock(&mx);
    if (on && push(adif, strlen(adif)) == 0) { save(); check_complete(); wake(); }
    pthread_mutex_unlock(&mx);
}

void wl_test(void)
{
    pthread_mutex_lock(&mx);
    test_wanted = 1; set_status(1, "Wavelog: testing...");
    pthread_cond_signal(&cv);
    pthread_mutex_unlock(&mx);
}

int wl_status(char *text, size_t n, int *pending)
{
    pthread_mutex_lock(&mx);
    if (text && n) snprintf(text, n, "%s", st_text);
    int c = st_code;
    if (pending) *pending = nq;
    pthread_mutex_unlock(&mx);
    return c;
}
