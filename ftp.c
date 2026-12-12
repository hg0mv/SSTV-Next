/* ftp.c - background FTP upload of received pictures (see ftp.h) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <time.h>
#include <pthread.h>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
typedef SOCKET sock_t;
#define BADSOCK INVALID_SOCKET
#define sclose closesocket
#else
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#include <netdb.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <arpa/inet.h>
typedef int sock_t;
#define BADSOCK (-1)
#define sclose close
#endif
#include "ftp.h"
#include "tls.h"

#define QMAX     64          /* queued files; the oldest goes when it is full */
#define TIMEOUT  20          /* s, every network step */
#define MAXTRY   5           /* a file the server keeps refusing is given up after this */

static pthread_t thr;
static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static int running, on, test_req, started;
static ftp_cfg conf;
static char q[QMAX][300];
static int qtry[QMAX];
static unsigned qh, qt;                  /* head (next free), tail (oldest) */
static char st_text[200] = "";
static int st_code;                      /* 0 ok/idle, 1 working, 2 warning, -1 error */
static time_t retry_at;
static int fails;

static void status(int code, const char *fmt, ...)
{
    char b[200];
    va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    pthread_mutex_lock(&mx);
    snprintf(st_text, sizeof st_text, "%s", b);
    st_code = code;
    pthread_mutex_unlock(&mx);
}

/* ------------------------------------------------------------ sockets */

static void set_timeouts(sock_t s)
{
#ifdef _WIN32
    DWORD to = TIMEOUT * 1000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&to, sizeof to);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char *)&to, sizeof to);
#else
    struct timeval tv = { TIMEOUT, 0 };
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
#endif
}

/* connect with a time limit */
static sock_t connect_addr(const struct sockaddr *a, socklen_t alen)
{
    sock_t s = socket(a->sa_family, SOCK_STREAM, IPPROTO_TCP);
    if (s == BADSOCK) return BADSOCK;
#ifdef _WIN32
    u_long nb = 1; ioctlsocket(s, FIONBIO, &nb);
    if (connect(s, a, alen) == SOCKET_ERROR) {
        if (WSAGetLastError() != WSAEWOULDBLOCK) { sclose(s); return BADSOCK; }
        fd_set wr, ex; FD_ZERO(&wr); FD_ZERO(&ex); FD_SET(s, &wr); FD_SET(s, &ex);
        struct timeval tv = { TIMEOUT, 0 };
        if (select(0, NULL, &wr, &ex, &tv) <= 0 || FD_ISSET(s, &ex)) { sclose(s); return BADSOCK; }
    }
    nb = 0; ioctlsocket(s, FIONBIO, &nb);
#else
    int fl = fcntl(s, F_GETFL, 0);
    fcntl(s, F_SETFL, fl | O_NONBLOCK);
    if (connect(s, a, alen) < 0) {
        if (errno != EINPROGRESS) { sclose(s); return BADSOCK; }
        struct pollfd pf = { s, POLLOUT, 0 };
        if (poll(&pf, 1, TIMEOUT * 1000) <= 0) { sclose(s); return BADSOCK; }
        int err = 0; socklen_t l = sizeof err;
        getsockopt(s, SOL_SOCKET, SO_ERROR, &err, &l);
        if (err) { sclose(s); return BADSOCK; }
    }
    fcntl(s, F_SETFL, fl);
#endif
    set_timeouts(s);
    return s;
}

static int send_all(sock_t s, tls *t, const char *p, size_t n)
{
    while (n > 0) {
        int m = (int)(n > 16384 ? 16384 : n);
        int k = t ? tls_send(t, p, m) : (int)send(s, p, m, 0);
        if (k <= 0) return -1;
        p += k; n -= (size_t)k;
    }
    return 0;
}

/* ------------------------------------------------------------ control connection */

typedef struct {
    sock_t s;
    tls *tls;                            /* FTPS: the control connection's TLS */
    const ftp_cfg *f;
    char buf[2048]; int len;
    char last[256];                      /* last reply line, for the status */
    char home[200], pwd[200];            /* folder after login, and the upload folder (PWD) */
    int made;                            /* a folder had to be created */
    struct sockaddr_storage peer; socklen_t plen;
} conn;

static int read_line(conn *c, char *out, size_t n)
{
    for (;;) {
        char *nl = memchr(c->buf, '\n', (size_t)c->len);
        if (nl) {
            size_t l = (size_t)(nl - c->buf);
            size_t k = l < n - 1 ? l : n - 1;
            memcpy(out, c->buf, k); out[k] = 0;
            if (k > 0 && out[k - 1] == '\r') out[k - 1] = 0;
            c->len -= (int)(l + 1);
            memmove(c->buf, nl + 1, (size_t)c->len);
            return 0;
        }
        if (c->len >= (int)sizeof c->buf - 1) c->len = 0;            /* overlong line: drop */
        int room = (int)(sizeof c->buf - 1 - (size_t)c->len);
        int k = c->tls ? tls_recv(c->tls, c->buf + c->len, room) : (int)recv(c->s, c->buf + c->len, room, 0);
        if (k <= 0) return -1;
        c->len += k;
    }
}

/* reply code (multi-line replies read to their end), -1: connection lost / timeout */
static int reply(conn *c)
{
    char l[512];
    if (read_line(c, l, sizeof l) != 0) { snprintf(c->last, sizeof c->last, "no answer from the server"); return -1; }
    int code = atoi(l);
    if (strlen(l) >= 4 && l[3] == '-') {
        char end[5]; snprintf(end, sizeof end, "%.3s ", l);
        do { if (read_line(c, l, sizeof l) != 0) return -1; } while (strncmp(l, end, 4) != 0);
    }
    snprintf(c->last, sizeof c->last, "%.200s", l);
    return code;
}

static int cmd(conn *c, const char *fmt, ...)
{
    char b[600];
    va_list ap; va_start(ap, fmt); int n = vsnprintf(b, sizeof b - 2, fmt, ap); va_end(ap);
    if (n < 0 || n >= (int)sizeof b - 2) return -1;
    if (strpbrk(b, "\r\n")) return -1;                              /* no command injection via names */
    memcpy(b + n, "\r\n", 3);
    if (send_all(c->s, c->tls, b, (size_t)n + 2) != 0) { snprintf(c->last, sizeof c->last, "connection lost"); return -1; }
    return reply(c);
}

/* the folder in a 257 reply: 257 "/path" ... */
static void pwd_of(conn *c, char *out, size_t n)
{
    out[0] = 0;
    if (cmd(c, "PWD") != 257) return;
    const char *a = strchr(c->last, '"'), *b = a ? strrchr(a + 1, '"') : NULL;
    if (a && b && b > a + 1) snprintf(out, n, "%.*s", (int)(b - a - 1), a + 1);
}

static void hint(conn *c, const char *h)
{
    size_t l = strlen(c->last);
    if (l + strlen(h) < sizeof c->last) memcpy(c->last + l, h, strlen(h) + 1);
}

/* TLS on the control connection */
static int start_tls(conn *c)
{
    char err[200];
    c->tls = tls_open((intptr_t)c->s, c->f->host, c->f->verify, NULL, err, sizeof err);
    if (c->tls) return 0;
    if (strstr(err, "certificate")) snprintf(c->last, sizeof c->last, "%.150s - or turn Cert check off", err);
    else snprintf(c->last, sizeof c->last, "%.190s", err);
    return -1;
}

static int ftp_open(conn *c, const ftp_cfg *f)
{
    memset(c, 0, sizeof *c);
    c->s = BADSOCK;
    c->f = f;
    char port[8]; snprintf(port, sizeof port, "%d", f->port > 0 && f->port < 65536 ? f->port : f->tls == 2 ? 990 : 21);
    struct addrinfo hints, *ai = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC; hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(f->host, port, &hints, &ai) != 0 || !ai) { snprintf(c->last, sizeof c->last, "unknown server name %.100s", f->host); return -1; }
    for (struct addrinfo *p = ai; p && c->s == BADSOCK; p = p->ai_next) {
        c->s = connect_addr(p->ai_addr, (socklen_t)p->ai_addrlen);
        if (c->s != BADSOCK) { memcpy(&c->peer, p->ai_addr, p->ai_addrlen); c->plen = (socklen_t)p->ai_addrlen; }
    }
    freeaddrinfo(ai);
    if (c->s == BADSOCK) { snprintf(c->last, sizeof c->last, "cannot connect to %.100s:%s", f->host, port); return -1; }
    if (f->tls == 2 && start_tls(c) != 0) {                         /* implicit FTPS: TLS from the first byte */
        if (!strstr(c->last, "certificate")) hint(c, " - plain FTP or FTPS on this port?");
        return -1;
    }
    int r = reply(c);
    if (r != 220) {
        if (r < 0 && f->tls == 1) hint(c, " - Implicit FTPS on this port?");
        else if (r > 0 && !f->tls && (strstr(c->last, "TLS") || strstr(c->last, "SSL"))) hint(c, " - choose FTPS");
        return -1;
    }
    if (f->tls == 1) {                                              /* explicit FTPS */
        r = cmd(c, "AUTH TLS");
        if (r != 234) {
            if (r > 0) { char l[200]; snprintf(l, sizeof l, "%.190s", c->last); snprintf(c->last, sizeof c->last, "the server does not offer FTPS (AUTH TLS: %.150s)", l); }
            return -1;
        }
        c->len = 0;                                                 /* nothing in clear text may be left over */
        if (start_tls(c) != 0) return -1;
    }
    r = cmd(c, "USER %s", f->user[0] ? f->user : "anonymous");
    if (r == 331 || r == 332) r = cmd(c, "PASS %s", f->pass);
    if (r != 230 && r != 202) {
        if (r > 0 && !f->tls && (strstr(c->last, "TLS") || strstr(c->last, "SSL"))) hint(c, " - choose FTPS");
        return -1;
    }
    if (c->tls) {                                                   /* the pictures go encrypted too */
        cmd(c, "PBSZ 0");
        if (cmd(c, "PROT P") != 200) {
            char l[200]; snprintf(l, sizeof l, "%.190s", c->last);
            snprintf(c->last, sizeof c->last, "the server refuses encrypted data (PROT P: %.150s)", l);
            return -1;
        }
    }
    if (cmd(c, "TYPE I") != 200) return -1;
    pwd_of(c, c->home, sizeof c->home);
    if (f->dir[0]) {                                                /* the folder, created when missing */
        if (cmd(c, "CWD %s", f->dir) == 250) { pwd_of(c, c->pwd, sizeof c->pwd); return 0; }
        char d[200]; snprintf(d, sizeof d, "%s", f->dir);
        char *p = d;
        if (*p == '/') { if (cmd(c, "CWD /") != 250) return -1; while (*p == '/') p++; }
        while (*p) {
            char *e = strchr(p, '/'); if (e) *e = 0;
            if (*p && cmd(c, "CWD %s", p) != 250) {
                if (cmd(c, "MKD %s", p) == 257) c->made = 1;
                if (cmd(c, "CWD %s", p) != 250) return -1;
            }
            if (!e) break;
            p = e + 1;
        }
    }
    pwd_of(c, c->pwd, sizeof c->pwd);
    return 0;
}

/* the Test result: where the pictures really go on the server */
static void test_status(const conn *c, const ftp_cfg *f)
{
    const char *where = c->pwd[0] ? c->pwd : f->dir[0] ? f->dir : c->home[0] ? c->home : "(login folder)";
    char p[24];
    if (c->tls) snprintf(p, sizeof p, "FTPS (%s)", tls_version(c->tls)); else snprintf(p, sizeof p, "FTP");
    if (c->made)
        status(2, "%s: created %s (login folder %s) - your web folder?", p, where, c->home[0] ? c->home : "?");
    else status(0, "%s: logged in - pictures go to %s", p, where);
}

/* without a goodbye: after a failure */
static void conn_drop(conn *c)
{
    if (c->tls) { tls_close(c->tls); c->tls = NULL; }
    if (c->s != BADSOCK) sclose(c->s);
    c->s = BADSOCK;
}

static void ftp_close(conn *c)
{
    if (c->s == BADSOCK) return;
    cmd(c, "QUIT");
    conn_drop(c);
}

/* passive data connection: EPSV, then PASV; always to the server's own address (NAT) */
static sock_t data_conn(conn *c)
{
    int port = -1;
    if (cmd(c, "EPSV") == 229) {
        const char *p = strchr(c->last, '(');
        if (p && p[1] && p[2] == p[1] && p[3] == p[1]) port = atoi(p + 4);
    }
    if (port <= 0 && c->peer.ss_family == AF_INET && cmd(c, "PASV") == 227) {
        const char *p = strchr(c->last, '(');
        int h[6];
        if (p && sscanf(p + 1, "%d,%d,%d,%d,%d,%d", &h[0], &h[1], &h[2], &h[3], &h[4], &h[5]) == 6) port = h[4] * 256 + h[5];
    }
    if (port <= 0 || port > 65535) return BADSOCK;
    struct sockaddr_storage a; memcpy(&a, &c->peer, sizeof a);
    if (a.ss_family == AF_INET) ((struct sockaddr_in *)&a)->sin_port = htons((unsigned short)port);
    else ((struct sockaddr_in6 *)&a)->sin6_port = htons((unsigned short)port);
    return connect_addr((struct sockaddr *)&a, c->plen);
}

/* 0 ok, 1 the server refused this file, -1 connection problem */
static int put_file(conn *c, const char *path, const char *name)
{
    FILE *f = fopen(path, "rb");
    if (!f) return 2;                                               /* gone meanwhile: nothing to do */
    sock_t d = data_conn(c);
    if (d == BADSOCK) { fclose(f); return -1; }
    int r = cmd(c, "STOR %s", name);
    if (r != 125 && r != 150) { sclose(d); fclose(f); return r < 0 ? -1 : 1; }
    tls *dt = NULL;
    if (c->tls) {                                                   /* FTPS: the data connection is TLS too, continuing the session */
        char err[200];
        dt = tls_open((intptr_t)d, c->f->host, c->f->verify, c->tls, err, sizeof err);
        if (!dt) {
            sclose(d); fclose(f);
            reply(c);                                               /* the server's word on the failed transfer */
            snprintf(c->last, sizeof c->last, "data connection: %.180s", err);
            return -1;
        }
    }
    char b[16384]; size_t k; int bad = 0;
    while ((k = fread(b, 1, sizeof b, f)) > 0) if (send_all(d, dt, b, k) != 0) { bad = 1; break; }
    fclose(f);
    if (dt) tls_close(dt);
#ifdef _WIN32
    shutdown(d, SD_SEND);
#else
    shutdown(d, SHUT_WR);
#endif
    {   /* wait for the server's end: closing with unread bytes (a TLS session ticket,
           its close_notify) would reset the connection and lose the file's tail */
        char junk[512]; int g = 0;
        while (g < 64 && recv(d, junk, sizeof junk, 0) > 0) g++;
    }
    sclose(d);
    r = reply(c);
    if (bad || r < 0) return -1;
    return r == 226 || r == 250 ? 0 : 1;
}

static const char *base_name(const char *p)
{
    const char *b = p;
    for (const char *s = p; *s; s++) if (*s == '/' || *s == '\\') b = s + 1;
    return b;
}

/* ------------------------------------------------------------ worker */

#define PRE(f) ((f)->tls ? "FTPS" : "FTP")

static void hhmm(char *t, size_t n) { time_t now = time(NULL); struct tm lt; localtime_r(&now, &lt); strftime(t, n, "%H:%M", &lt); }

static void session(const ftp_cfg *f, int test)
{
    conn c;
    status(1, "%s: connecting to %s...", PRE(f), f->host);
    if (ftp_open(&c, f) != 0) {
        status(-1, "%s: %s", PRE(f), c.last);
        conn_drop(&c);
        pthread_mutex_lock(&mx); fails++; retry_at = time(NULL) + (fails > 4 ? 300 : 30 << (fails - 1)); pthread_mutex_unlock(&mx);
        return;
    }
    if (test) test_status(&c, f);
    int sent = 0;
    for (;;) {
        char path[300]; int idx;
        pthread_mutex_lock(&mx);
        if (qt == qh || !running) { pthread_mutex_unlock(&mx); break; }
        idx = (int)(qt % QMAX);
        snprintf(path, sizeof path, "%s", q[idx]);
        pthread_mutex_unlock(&mx);
        const char *name = base_name(path);
        status(1, "%s: uploading %s", PRE(f), name);
        int r = put_file(&c, path, name);
        if (r == 0 && f->latest) {                                  /* the newest one as latest.png too */
            int r2 = put_file(&c, path, "latest.tmp");
            if (r2 == 0 && cmd(&c, "RNFR latest.tmp") == 350 && cmd(&c, "RNTO latest.png") != 250) {
                cmd(&c, "DELE latest.png");                         /* servers that do not overwrite */
                if (cmd(&c, "RNFR latest.tmp") == 350) cmd(&c, "RNTO latest.png");
            }
            if (r2 < 0) r = -1;
        }
        pthread_mutex_lock(&mx);
        int same = qt != qh && !strcmp(q[qt % QMAX], path);
        if (r == 0 || r == 2) { if (same) qt++; fails = 0; }
        else if (r == 1 && same && ++qtry[qt % QMAX] >= MAXTRY) qt++;   /* the server keeps refusing it */
        pthread_mutex_unlock(&mx);
        if (r < 0 || r == 1) {
            status(-1, "%s: %s - %s", PRE(f), name, c.last);
            pthread_mutex_lock(&mx); fails++; retry_at = time(NULL) + (fails > 4 ? 300 : 30 << (fails - 1)); pthread_mutex_unlock(&mx);
            break;
        }
        if (r == 0) { char t[8]; hhmm(t, sizeof t); status(0, "%s: %s uploaded %s", PRE(f), name, t); sent++; }
    }
    ftp_close(&c);
}

static void *worker(void *unused)
{
    (void)unused;
    pthread_mutex_lock(&mx);
    while (running) {
        int ready = test_req || (on && qt != qh && time(NULL) >= retry_at);
        if (!ready) {
            struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); ts.tv_sec += 1;
            pthread_cond_timedwait(&cv, &mx, &ts);
            continue;
        }
        int test = test_req; test_req = 0;
        if (test) { fails = 0; retry_at = 0; }
        ftp_cfg f = conf;
        int go = on;
        pthread_mutex_unlock(&mx);
        if (!f.host[0]) status(-1, "FTP: no server set");
        else if (go || test) {
            if (!go) {                                              /* test only: do not upload the queue */
                conn c;
                status(1, "%s: connecting to %s...", PRE(&f), f.host);
                if (ftp_open(&c, &f) == 0) { test_status(&c, &f); ftp_close(&c); }
                else { status(-1, "%s: %s", PRE(&f), c.last); conn_drop(&c); }
            } else session(&f, test);
        }
        pthread_mutex_lock(&mx);
    }
    pthread_mutex_unlock(&mx);
    return NULL;
}

void ftp_start(void)
{
#ifdef _WIN32
    static int wsa;
    if (!wsa) { WSADATA w; if (WSAStartup(MAKEWORD(2, 2), &w) == 0) wsa = 1; }
#endif
    pthread_mutex_lock(&mx);
    if (started) { pthread_mutex_unlock(&mx); return; }
    running = 1; started = 1;
    pthread_mutex_unlock(&mx);
    pthread_create(&thr, NULL, worker, NULL);
}

void ftp_stop(void)
{
    pthread_mutex_lock(&mx);
    if (!started) { pthread_mutex_unlock(&mx); return; }
    running = 0; started = 0;
    pthread_cond_signal(&cv);
    pthread_mutex_unlock(&mx);
    pthread_join(thr, NULL);
}

void ftp_config(const ftp_cfg *c, int en)
{
    pthread_mutex_lock(&mx);
    conf = *c;
    on = en;
    fails = 0; retry_at = 0;
    if (!on) { st_code = 0; snprintf(st_text, sizeof st_text, "%s", ""); }
    pthread_cond_signal(&cv);
    pthread_mutex_unlock(&mx);
}

void ftp_queue(const char *path)
{
    pthread_mutex_lock(&mx);
    if (on) {
        for (unsigned i = qt; i != qh; i++)                         /* already waiting (saved again): once is enough */
            if (!strcmp(q[i % QMAX], path)) { pthread_mutex_unlock(&mx); return; }
        if (qh - qt >= QMAX) qt++;                                  /* full: the oldest goes */
        snprintf(q[qh % QMAX], sizeof q[0], "%s", path);
        qtry[qh % QMAX] = 0;
        qh++;
        pthread_cond_signal(&cv);
    }
    pthread_mutex_unlock(&mx);
}

void ftp_test(void)
{
    pthread_mutex_lock(&mx);
    test_req = 1;
    pthread_cond_signal(&cv);
    pthread_mutex_unlock(&mx);
}

int ftp_status(char *text, size_t n, int *pending)
{
    pthread_mutex_lock(&mx);
    snprintf(text, n, "%s", st_text);
    int c = st_code;
    if (pending) *pending = (int)(qh - qt);
    pthread_mutex_unlock(&mx);
    return c;
}
