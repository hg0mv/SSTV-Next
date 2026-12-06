/* spotpost.c - one spot to a DX cluster node (see spotpost.h) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <time.h>
#include <pthread.h>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#define CLOSESOCK(s) closesocket((SOCKET)(s))
#else
#include <unistd.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netdb.h>
#include <poll.h>
#define CLOSESOCK(s) close(s)
#endif
#include "spotpost.h"

static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;
static int state;
static char state_msg[160];
static struct { char node[128], call[24], dx[24], comment[64]; double khz; } job;

static void set_state(int s, const char *m)
{
    pthread_mutex_lock(&mx); state = s; snprintf(state_msg, sizeof state_msg, "%s", m); pthread_mutex_unlock(&mx);
}

int spotpost_state(char *msg, size_t n)
{
    pthread_mutex_lock(&mx);
    int s = state;
    if (msg && n) snprintf(msg, n, "%s", state_msg);
    pthread_mutex_unlock(&mx);
    return s;
}

/* waits up to ms for data; appends what came (telnet option bytes dropped) to b; -1 closed/error */
static int rd(int fd, char *b, size_t cap, size_t *len, int ms)
{
#ifdef _WIN32
    fd_set r; FD_ZERO(&r); FD_SET((SOCKET)fd, &r);
    struct timeval tv = { ms / 1000, (ms % 1000) * 1000 };
    int k = select(0, &r, NULL, NULL, &tv);
#else
    struct pollfd p = { fd, POLLIN, 0 };
    int k = poll(&p, 1, ms);
#endif
    if (k <= 0) return 0;
    char t[512];
    int n = (int)recv(fd, t, sizeof t, 0);
    if (n <= 0) return -1;
    for (int i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)t[i];
        if (ch == 255 && i + 2 < n) { i += 2; continue; }   /* IAC DO/WILL x: ignored */
        if (ch == 0 || ch == 255) continue;
        if (*len + 1 < cap) { b[(*len)++] = (char)ch; b[*len] = 0; }
        else { memmove(b, b + cap / 2, cap / 2); *len = cap / 2 - 1; b[*len] = 0; }   /* keep the end */
    }
    return n;
}

static int wr(int fd, const char *s) { size_t l = strlen(s); return send(fd, s, (int)l, 0) == (int)l ? 0 : -1; }

static int ci_has(const char *hay, const char *w)
{
    size_t l = strlen(w);
    for (; *hay; hay++) if (!strncasecmp(hay, w, l)) return 1;
    return 0;
}

/* reads until one of the words comes (case ignored) or ms passes; 1 = found */
static int wait_for(int fd, char *b, size_t cap, size_t *len, const char *const *words, int ms)
{
    for (int t = 0; t < ms; t += 200) {
        for (int i = 0; words[i]; i++) if (ci_has(b, words[i])) return 1;
        if (rd(fd, b, cap, len, 200) < 0) break;
    }
    for (int i = 0; words[i]; i++) if (ci_has(b, words[i])) return 1;
    return 0;
}

int spotpost_dialogue(int fd, const char *call, double khz, const char *dx, const char *comment, char *msg, size_t n)
{
    char b[4096] = ""; size_t len = 0;
    static const char *const login[] = { "login", "call:", "callsign", "your call", NULL };
    if (!wait_for(fd, b, sizeof b, &len, login, 15000)) { snprintf(msg, n, "Spot: the cluster asked for no login"); return -1; }
    char l[64]; snprintf(l, sizeof l, "%s\r\n", call);
    if (wr(fd, l)) { snprintf(msg, n, "Spot: the cluster closed the connection"); return -1; }
    /* logged in: the prompt ("... >" / "dxspider >" / "Hello ...") or a password question */
    b[0] = 0; len = 0;
    static const char *const in[] = { ">", "hello", "welcome", "password", NULL };
    wait_for(fd, b, sizeof b, &len, in, 10000);
    if (ci_has(b, "password")) { wr(fd, "bye\r\n"); snprintf(msg, n, "Spot: this cluster wants a password - choose another node"); return -1; }
    { int k = 0; while (k < 15 && rd(fd, b, sizeof b, &len, 200) > 0) k++; }   /* the rest of the greeting */
    char cmd[200];
    snprintf(cmd, sizeof cmd, "DX %.1f %s %s\r\n", khz, dx, comment);
    b[0] = 0; len = 0;
    if (wr(fd, cmd)) { snprintf(msg, n, "Spot: the cluster closed the connection"); return -1; }
    for (int t = 0; t < 4000; t += 200) if (rd(fd, b, sizeof b, &len, 200) < 0) break;
    wr(fd, "bye\r\n");
    static const char *const bad[] = { "not allowed", "invalid", "error", "sorry", "denied", "unknown command", "usage", NULL };
    for (int i = 0; bad[i]; i++)
        if (ci_has(b, bad[i])) {
            char why[80] = ""; const char *p = b; while (*p == '\r' || *p == '\n' || *p == ' ') p++;
            size_t k = 0; while (p[k] && p[k] != '\r' && p[k] != '\n' && k < sizeof why - 1) { why[k] = isprint((unsigned char)p[k]) ? p[k] : ' '; k++; }
            why[k] = 0;
            snprintf(msg, n, "Spot refused: %s", why);
            return -1;
        }
    snprintf(msg, n, "Spotted: %s on %.1f kHz", dx, khz);
    return 0;
}

static int open_node(const char *node)
{
    char host[128]; int port = 23;
    snprintf(host, sizeof host, "%s", node);
    char *c = strrchr(host, ':'); if (c) { *c = 0; port = atoi(c + 1); }
    if (!host[0] || port <= 0 || port > 65535) return -1;
#ifdef _WIN32
    static int wsa; if (!wsa) { WSADATA w; if (WSAStartup(MAKEWORD(2, 2), &w) != 0) return -1; wsa = 1; }
#endif
    char ps[8]; snprintf(ps, sizeof ps, "%d", port);
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints); hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, ps, &hints, &res) != 0) return -1;
    int fd = -1;
    for (struct addrinfo *a = res; a; a = a->ai_next) {
        int s = (int)socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (s < 0) continue;
        if (connect(s, a->ai_addr, (int)a->ai_addrlen) == 0) { fd = s; break; }
        CLOSESOCK(s);
    }
    freeaddrinfo(res);
    return fd;
}

static void *worker(void *u)
{
    (void)u;
    char msg[160];
    int fd = open_node(job.node);
    if (fd < 0) { snprintf(msg, sizeof msg, "Spot: cannot reach the cluster %s", job.node); set_state(-1, msg); return NULL; }
    int rc = spotpost_dialogue(fd, job.call, job.khz, job.dx, job.comment, msg, sizeof msg);
    CLOSESOCK(fd);
    set_state(rc == 0 ? 2 : -1, msg);
    return NULL;
}

int spotpost_send(const char *node, const char *call, double khz, const char *dx, const char *comment)
{
    pthread_mutex_lock(&mx);
    if (state == 1) { pthread_mutex_unlock(&mx); return -1; }
    state = 1; snprintf(state_msg, sizeof state_msg, "Spot: sending to %s...", node);
    snprintf(job.node, sizeof job.node, "%s", node);
    snprintf(job.call, sizeof job.call, "%s", call);
    snprintf(job.dx, sizeof job.dx, "%s", dx);
    snprintf(job.comment, sizeof job.comment, "%s", comment);
    job.khz = khz;
    pthread_mutex_unlock(&mx);
    pthread_t th;
    if (pthread_create(&th, NULL, worker, NULL) != 0) { set_state(-1, "Spot: cannot start"); return 0; }
    pthread_detach(th);
    return 0;
}
