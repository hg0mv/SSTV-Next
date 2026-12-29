/* rig.c - radio control through Hamlib rigctld (taken over from DigiPan Next) */
#define _POSIX_C_SOURCE 200809L
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdatomic.h>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <pthread.h>
#include <time.h>
#define MSG_NOSIGNAL 0
#else
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <unistd.h>
#include <time.h>
#include <glob.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <sys/prctl.h>
#include <linux/gpio.h>
#include <linux/hidraw.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#endif
#include "rig.h"

#define RIG_INT_PORT 14533          /* own rigctld; DigiPan uses 14532, so both can run */

int  cfg_model = 0, cfg_baud = 0, cfg_cat = 0, cfg_ptt = PTT_VOX, cfg_force_dtr = 0, cfg_force_rts = 0;
#ifdef _WIN32
char cfg_port[96] = "COM3"
#else
char cfg_port[96] = "/dev/ttyUSB0"
#endif
, cfg_model_name[80] = "";
char cfg_server[80] = "";
char cfg_ptt_dev[96] = "";      /* RTS/DTR: another serial port for PTT ("" = the CAT port); CM108: /dev/hidrawN[:gpio]; GPIO: [gpiochipN:]line */       /* host:port of a running rigctld / flrig ("" = the usual local one) */
int  rig_enabled = 0;
static int rig_flrig = 0;
int rig_own_ptt(void);       /* the link is flrig's XML-RPC, not the rigctld protocol */
char rig_status[160] = "Rig: none (no PTT control / VOX)";
RigModel *rig_models = NULL;
int  rig_nmodels = 0;
char rig_ports[16][96];
int  rig_nports = 0;
/* 0 = "Default": no -s, Hamlib uses the model's own rate (its fastest, e.g. 38400 for the
   FT-857), as FreeDV's "Serial Rate: default" */
const int rig_bauds[RIG_NBAUDS] = { 0, 4800, 9600, 19200, 38400, 57600, 115200 };

static char rig_host[64] = "127.0.0.1";
static int rig_port = 4532, rig_fd = -1, rig_models_loaded = 0;
#ifndef _WIN32
static pid_t rigd_pid = -1;
#endif
static pthread_mutex_t rig_mutex = PTHREAD_MUTEX_INITIALIZER;

#ifdef _WIN32
static void hamlib_exe(const char *name, const char *env, char *out, size_t n);
static char *run_capture(const char *cmdline);
#endif
static void msleep_ms(int ms) { struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L }; nanosleep(&ts, NULL); }

#ifdef _WIN32
static void rig_close_nl(void) { if (rig_fd >= 0) { closesocket((SOCKET)rig_fd); rig_fd = -1; } }
#else
static void rig_close_nl(void) { if (rig_fd >= 0) { close(rig_fd); rig_fd = -1; } }
#endif
static void rig_close(void) { pthread_mutex_lock(&rig_mutex); rig_close_nl(); pthread_mutex_unlock(&rig_mutex); }

#ifdef _WIN32
static int rig_connect_to(const char *host, int port)
{
    static int wsa;
    if (!wsa) { WSADATA w; if (WSAStartup(MAKEWORD(2, 2), &w) != 0) return -1; wsa = 1; }
    struct sockaddr_in a; memset(&a, 0, sizeof a);
    a.sin_family = AF_INET; a.sin_port = htons((u_short)port);
    if (inet_pton(AF_INET, host, &a.sin_addr) != 1) return -1;
    SOCKET fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd == INVALID_SOCKET) return -1;
    u_long nb = 1; ioctlsocket(fd, FIONBIO, &nb);
    if (connect(fd, (struct sockaddr *)&a, sizeof a) == SOCKET_ERROR) {
        if (WSAGetLastError() != WSAEWOULDBLOCK) { closesocket(fd); return -1; }
        fd_set wr, ex; FD_ZERO(&wr); FD_ZERO(&ex); FD_SET(fd, &wr); FD_SET(fd, &ex);
        struct timeval tv = { 0, 800000 };
        if (select(0, NULL, &wr, &ex, &tv) <= 0 || FD_ISSET(fd, &ex)) { closesocket(fd); return -1; }
    }
    nb = 0; ioctlsocket(fd, FIONBIO, &nb);
    DWORD to = 1000;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, (const char *)&to, sizeof to);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, (const char *)&to, sizeof to);
    return (int)fd;
}
#else
static int rig_connect_to(const char *host, int port)
{
    struct sockaddr_in a; memset(&a, 0, sizeof a);
    a.sin_family = AF_INET; a.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host, &a.sin_addr) != 1) return -1;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    int fl = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    if (connect(fd, (struct sockaddr *)&a, sizeof a) < 0) {
        if (errno != EINPROGRESS) { close(fd); return -1; }
        struct pollfd pf; pf.fd = fd; pf.events = POLLOUT; pf.revents = 0;
        if (poll(&pf, 1, 800) <= 0) { close(fd); return -1; }
        int err = 0; socklen_t l = sizeof err;
        getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &l);
        if (err) { close(fd); return -1; }
    }
    fcntl(fd, F_SETFL, fl);
    struct timeval tv; tv.tv_sec = 1; tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    return fd;
}

#endif

static int rig_connect(void) { return rig_connect_to(rig_host, rig_port); }

/* ---- flrig: XML-RPC over HTTP (one connection per call). The rigctld commands the
   program sends are translated, so everything else works unchanged. ---- */
static int flrig_call(const char *method, const char *ptype, const char *pval, char *out, size_t on)
{
    char body[512], req[800];
    if (ptype) snprintf(body, sizeof body, "<?xml version=\"1.0\"?><methodCall><methodName>%s</methodName>"
                        "<params><param><value><%s>%s</%s></value></param></params></methodCall>", method, ptype, pval, ptype);
    else snprintf(body, sizeof body, "<?xml version=\"1.0\"?><methodCall><methodName>%s</methodName><params></params></methodCall>", method);
    snprintf(req, sizeof req, "POST /RPC2 HTTP/1.1\r\nHost: %s\r\nContent-Type: text/xml\r\nContent-Length: %d\r\nConnection: close\r\n\r\n%s",
             rig_host, (int)strlen(body), body);
    int fd = rig_connect();
    if (fd < 0) return -1;
    int r = -1;
    if (send(fd, req, strlen(req), MSG_NOSIGNAL) == (int)strlen(req)) {
        char b[4096]; int n = 0, k;
        while (n < (int)sizeof b - 1 && (k = (int)recv(fd, b + n, (int)sizeof b - 1 - n, 0)) > 0) {
            n += k; b[n] = 0;
            if (strstr(b, "</methodResponse>")) break;
        }
        b[n] = 0;
        if (n > 0 && !strstr(b, "<fault>")) {
            r = 0; out[0] = 0;
            char *v = strstr(b, "<value>");
            if (v) {                                     /* the first value, its tags taken off */
                v += 7; size_t o = 0; int tag = 0;
                for (; *v && strncmp(v, "</value>", 8) && o + 1 < on; v++) {
                    if (*v == '<') tag = 1; else if (*v == '>') tag = 0; else if (!tag) out[o++] = *v;
                }
                out[o] = 0;
            }
        }
    }
#ifdef _WIN32
    closesocket((SOCKET)fd);
#else
    close(fd);
#endif
    return r;
}
/* the radio's data mode by flrig's name for it (each radio names it differently) */
static int flrig_mode(int usb, int data)
{
    char v[64];
    if (!data) return flrig_call("rig.set_mode", "string", usb ? "USB" : "LSB", v, sizeof v);
    static const char *up[] = { "PKT-U", "DATA-U", "USB-D", "D-U", "DIG-U", "USB-DATA", "DATA-USB", "PKTUSB", "DIGU", NULL };
    static const char *lo[] = { "PKT-L", "DATA-L", "LSB-D", "D-L", "DIG-L", "LSB-DATA", "DATA-LSB", "PKTLSB", "DIGL", NULL };
    char modes[2048] = "";
    {   /* rig.get_modes: an array; flrig_call keeps only the first value, so read it whole */
        char body[] = "<?xml version=\"1.0\"?><methodCall><methodName>rig.get_modes</methodName><params></params></methodCall>";
        char req[512];
        snprintf(req, sizeof req, "POST /RPC2 HTTP/1.1\r\nHost: %s\r\nContent-Type: text/xml\r\nContent-Length: %d\r\nConnection: close\r\n\r\n%s",
                 rig_host, (int)strlen(body), body);
        int fd = rig_connect();
        if (fd >= 0) {
            if (send(fd, req, strlen(req), MSG_NOSIGNAL) > 0) {
                int n = 0, k;
                while (n < (int)sizeof modes - 1 && (k = (int)recv(fd, modes + n, (int)sizeof modes - 1 - n, 0)) > 0) { n += k; modes[n] = 0; if (strstr(modes, "</methodResponse>")) break; }
            }
#ifdef _WIN32
            closesocket((SOCKET)fd);
#else
            close(fd);
#endif
        }
    }
    const char **l = usb ? up : lo;
    for (int i = 0; l[i]; i++) {
        char key[40]; snprintf(key, sizeof key, ">%s<", l[i]);
        if (strstr(modes, key)) return flrig_call("rig.set_mode", "string", l[i], v, sizeof v);
    }
    return flrig_call("rig.set_mode", "string", usb ? "USB" : "LSB", v, sizeof v);   /* no data mode known */
}
static int flrig_xfer(const char *cmd, char *buf, size_t bsz)
{
    char v[128];
    if (!strcmp(cmd, "f\n")) {
        if (flrig_call("rig.get_vfo", NULL, NULL, v, sizeof v) != 0) return -1;
        snprintf(buf, bsz, "%.100s\n", v); return (int)strlen(buf);
    }
    int r = -11;                                     /* RPRT -11: not available */
    if (cmd[0] == 'F' && cmd[1] == ' ') { char d[32]; snprintf(d, sizeof d, "%.0f", atof(cmd + 2)); r = flrig_call("rig.set_vfo", "double", d, v, sizeof v); }
    else if (cmd[0] == 'T' && cmd[1] == ' ') r = flrig_call("rig.set_ptt", "int", atoi(cmd + 2) ? "1" : "0", v, sizeof v);
    else if (cmd[0] == 'M' && cmd[1] == ' ') {
        const char *m = cmd + 2;
        int usb = !strncmp(m, "USB", 3) || !strncmp(m, "PKTUSB", 6), data = !strncmp(m, "PKT", 3);
        r = flrig_mode(usb, data);
    }
    if (r == -1) return -1;                          /* flrig did not answer */
    snprintf(buf, bsz, "RPRT %d\n", r == 0 ? 0 : r == -11 ? -11 : -9);
    return (int)strlen(buf);
}

/* One request/reply on the rigctld socket; one reconnect attempt. Caller holds rig_mutex. */
static int rig_xfer(const char *cmd, char *buf, size_t bsz)
{
    if (rig_flrig) return flrig_xfer(cmd, buf, bsz);
    for (int attempt = 0; attempt < 2; attempt++) {
        if (rig_fd < 0) rig_fd = rig_connect();
        if (rig_fd < 0) continue;
        if (send(rig_fd, cmd, strlen(cmd), MSG_NOSIGNAL) < 0) { rig_close_nl(); continue; }
        int n = (int)recv(rig_fd, buf, (int)bsz - 1, 0);
        if (n <= 0) { rig_close_nl(); continue; }
        buf[n] = 0;
        return (int)n;
    }
    return -1;
}

int rig_cmd(const char *cmd)
{
    char buf[128];
    pthread_mutex_lock(&rig_mutex);
    int n = rig_xfer(cmd, buf, sizeof buf);
    pthread_mutex_unlock(&rig_mutex);
    if (n < 0) return -1;
    return strstr(buf, "RPRT 0") ? 0 : -2;
}

int rig_get_mode(char *mode, size_t n, int *width)
{
    char buf[128] = "";
    int r = -1;
    *width = 0;
    pthread_mutex_lock(&rig_mutex);
    if (rig_flrig) {
        if (flrig_call("rig.get_mode", NULL, NULL, buf, sizeof buf) == 0 && buf[0]) {
            snprintf(mode, n, "%s", buf); r = 0;
        }
    } else if (rig_xfer("m\n", buf, sizeof buf) > 0 && strncmp(buf, "RPRT", 4)) {
        char *nl = strchr(buf, '\n');               /* "PKTUSB\n2400\n" */
        if (nl && nl > buf) {
            *nl = 0; *width = atoi(nl + 1);
            snprintf(mode, n, "%s", buf); r = 0;
        }
    }
    pthread_mutex_unlock(&rig_mutex);
    return r;
}

int rig_set_mode(const char *mode, int width)
{
    if (rig_flrig) {
        char v[64];
        pthread_mutex_lock(&rig_mutex);
        int r = flrig_call("rig.set_mode", "string", mode, v, sizeof v);
        pthread_mutex_unlock(&rig_mutex);
        return r;
    }
    char cmd[64];
    snprintf(cmd, sizeof cmd, "M %.31s %d\n", mode, width);
    return rig_cmd(cmd);
}

/* rigctld -C for the lines kept high ("dtr_state=ON,rts_state=ON"); Hamlib refuses one
   that is also the PTT line, so that one is left out */
static void force_conf(char *o, size_t n)
{
    o[0] = 0;
    if (cfg_force_dtr && cfg_ptt != PTT_DTR) snprintf(o, n, "dtr_state=ON");
    else if (cfg_ptt == PTT_RTS && !rig_own_ptt()) snprintf(o, n, "dtr_state=OFF");    /* only RTS keys: DTR low (some interfaces key on either) */
    if (cfg_force_rts && cfg_ptt != PTT_RTS) snprintf(o + strlen(o), n - strlen(o), "%srts_state=ON", o[0] ? "," : "");
    else if (cfg_ptt == PTT_DTR && !rig_own_ptt()) snprintf(o + strlen(o), n - strlen(o), "%srts_state=OFF", o[0] ? "," : "");
}

/* ---- PTT on a serial line (RTS or DTR) of cfg_port, without CAT ---------------------
 * As FreeDV's "Serial Port PTT": the line is high (+V) while transmitting. Opening a
 * port raises both lines on most systems, so the PTT line is cleared at once. */
static int ser_ln = 1;              /* the line of the open port: 1 RTS, 2 DTR, 3 CM108 GPIO, 4 GPIO line */
/* the PTT keyed by the program itself, not by Hamlib / flrig: RTS/DTR without CAT, with
   a CAT program of the user's, or on a port of its own; CM108 and GPIO always */
int rig_own_ptt(void)
{
    if (cfg_ptt == PTT_CM108 || cfg_ptt == PTT_GPIO) return 1;
    if (cfg_ptt != PTT_RTS && cfg_ptt != PTT_DTR) return 0;
    return cfg_cat != CAT_HAMLIB || (cfg_ptt_dev[0] && strcmp(cfg_ptt_dev, cfg_port));
}
static const char *ser_path(void) { return cfg_ptt_dev[0] ? cfg_ptt_dev : cfg_port; }
#ifdef _WIN32
static HANDLE ser_h = INVALID_HANDLE_VALUE;
static int ser_is_open(void) { return ser_h != INVALID_HANDLE_VALUE; }
static int ser_line(int on)
{
    DWORD f = ser_ln == 2 ? (on ? SETDTR : CLRDTR) : (on ? SETRTS : CLRRTS);
    return EscapeCommFunction(ser_h, f) ? 0 : -1;
}
static void ser_close_nl(void)
{
    if (!ser_is_open()) return;
    ser_line(0);
    CloseHandle(ser_h); ser_h = INVALID_HANDLE_VALUE;
}
static int ser_open_nl(char *err, size_t ne)
{
    if (cfg_ptt == PTT_CM108 || cfg_ptt == PTT_GPIO) { snprintf(err, ne, "CM108 / GPIO PTT works on Linux only"); return -1; }
    ser_ln = cfg_ptt == PTT_DTR ? 2 : 1;
    const char *sp = ser_path();
    char path[120]; snprintf(path, sizeof path, "\\\\.\\%s", sp);   /* \\.\COM11: any COM number */
    if (!strncmp(sp, "\\\\", 2)) snprintf(path, sizeof path, "%s", sp);
    ser_h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (ser_h == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        snprintf(err, ne, "%s", e == ERROR_ACCESS_DENIED ? "port in use by another program" :
                 e == ERROR_FILE_NOT_FOUND ? "no such port" : "cannot open the port");
        return -1;
    }
    DCB d; memset(&d, 0, sizeof d); d.DCBlength = sizeof d;
    if (GetCommState(ser_h, &d)) {
        d.fDtrControl = DTR_CONTROL_DISABLE; d.fRtsControl = RTS_CONTROL_DISABLE;   /* both low: only the PTT line keys */
        if (ser_ln != 2 && cfg_force_dtr) d.fDtrControl = DTR_CONTROL_ENABLE;   /* e.g. powers the interface */
        if (ser_ln != 1 && cfg_force_rts) d.fRtsControl = RTS_CONTROL_ENABLE;
        d.fOutxCtsFlow = FALSE; d.fOutxDsrFlow = FALSE;
        SetCommState(ser_h, &d);
    }
    ser_line(0);
    if (ser_ln != 2 && cfg_force_dtr) EscapeCommFunction(ser_h, SETDTR);
    if (ser_ln != 1 && cfg_force_rts) EscapeCommFunction(ser_h, SETRTS);
    return 0;
}
#else
static int ser_fd = -1, cm_gpio = 3;
static int ser_is_open(void) { return ser_fd >= 0; }
static int ser_line(int on)
{
    if (ser_ln == 3) {   /* CM108 / CM119 sound chip: HID output report sets its GPIO pins (as Direwolf) */
        unsigned char r[5] = { 0, 0, (unsigned char)(1u << (cm_gpio - 1)), (unsigned char)(on ? 1u << (cm_gpio - 1) : 0), 0 };
        return write(ser_fd, r, sizeof r) == (ssize_t)sizeof r ? 0 : -1;
    }
    if (ser_ln == 4) {   /* a GPIO line (Raspberry Pi), requested as an output */
        struct gpio_v2_line_values v; memset(&v, 0, sizeof v);
        v.mask = 1; v.bits = on ? 1 : 0;
        return ioctl(ser_fd, GPIO_V2_LINE_SET_VALUES_IOCTL, &v) == 0 ? 0 : -1;
    }
    int bit = ser_ln == 2 ? TIOCM_DTR : TIOCM_RTS;
    return ioctl(ser_fd, on ? TIOCMBIS : TIOCMBIC, &bit) == 0 ? 0 : -1;
}
/* CM108: "/dev/hidraw1" or "/dev/hidraw1:4" (GPIO pin, default 3) */
static int cm108_open(char *err, size_t ne)
{
    char p[100]; snprintf(p, sizeof p, "%s", cfg_ptt_dev[0] ? cfg_ptt_dev : "/dev/hidraw0");
    char *c = strrchr(p, ':'); cm_gpio = 3;
    if (c) { cm_gpio = atoi(c + 1); *c = 0; if (cm_gpio < 1 || cm_gpio > 8) cm_gpio = 3; }
    /* only a hidraw device: a serial port opened here would raise its DTR and RTS lines
       and key a radio connected to it (the field may still hold an RTS/DTR port) */
    ser_fd = open(p, O_WRONLY | O_NOCTTY | O_NONBLOCK);
    if (ser_fd < 0) { snprintf(err, ne, "%.40s: %.50s", p, strerror(errno)); return -1; }
    struct hidraw_devinfo hi;
    if (isatty(ser_fd) || ioctl(ser_fd, HIDIOCGRAWINFO, &hi) < 0) {
        snprintf(err, ne, "%.40s is not a CM108 (choose a /dev/hidrawN)", p); close(ser_fd); ser_fd = -1; return -1;
    }
    ser_ln = 3;
    if (ser_line(0) != 0) { snprintf(err, ne, "%.40s: not a CM108 (HID write failed)", p); close(ser_fd); ser_fd = -1; return -1; }
    return 0;
}
/* GPIO: "17" (on gpiochip0) or "gpiochip4:17" / "/dev/gpiochip4:17" (Raspberry Pi 5) */
static int gpio_open(char *err, size_t ne)
{
    char chip[64] = "/dev/gpiochip0"; int line = -1;
    const char *d = cfg_ptt_dev, *c = strrchr(d, ':');
    if (c) {
        snprintf(chip, sizeof chip, "%s%.*s", d[0] == '/' ? "" : "/dev/", (int)(c - d), d);
        line = atoi(c + 1);
    } else if (d[0]) line = atoi(d);
    if (line < 0 || !d[0]) { snprintf(err, ne, "give the GPIO line number (e.g. 17 or gpiochip0:17)"); return -1; }
    int cfd = open(chip, O_RDWR);
    if (cfd < 0) { snprintf(err, ne, "%.30s: %.50s", chip, strerror(errno)); return -1; }
    struct gpio_v2_line_request rq; memset(&rq, 0, sizeof rq);
    rq.offsets[0] = (unsigned)line; rq.num_lines = 1;
    rq.config.flags = GPIO_V2_LINE_FLAG_OUTPUT;
    snprintf(rq.consumer, sizeof rq.consumer, "sstv-next PTT");
    int r = ioctl(cfd, GPIO_V2_GET_LINE_IOCTL, &rq);
    close(cfd);
    if (r < 0) { snprintf(err, ne, "GPIO %d on %.30s: %.40s", line, chip, strerror(errno)); return -1; }
    ser_fd = rq.fd; ser_ln = 4;
    ser_line(0);
    return 0;
}
static void ser_close_nl(void)
{
    if (!ser_is_open()) return;
    ser_line(0);
    close(ser_fd); ser_fd = -1;
}
static int ser_open_nl(char *err, size_t ne)
{
    if (cfg_ptt == PTT_CM108) return cm108_open(err, ne);
    if (cfg_ptt == PTT_GPIO) return gpio_open(err, ne);
    ser_ln = cfg_ptt == PTT_DTR ? 2 : 1;
    ser_fd = open(ser_path(), O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (ser_fd < 0) { snprintf(err, ne, "%.60s", strerror(errno)); return -1; }
    ser_line(0);
    int hb = (ser_ln != 2 && cfg_force_dtr ? TIOCM_DTR : 0) | (ser_ln != 1 && cfg_force_rts ? TIOCM_RTS : 0);
    if (hb) ioctl(ser_fd, TIOCMBIS, &hb);            /* e.g. powers the interface */
    /* open() raises both lines: the other one goes low unless it is kept on, so only
       the PTT line keys (RTS without DTR, as some sound interfaces need) */
    int lo = (ser_ln == 1 ? TIOCM_DTR : TIOCM_RTS) & ~hb;
    ioctl(ser_fd, TIOCMBIC, &lo);
    struct termios t;
    if (tcgetattr(ser_fd, &t) == 0) { t.c_cflag &= ~(tcflag_t)HUPCL; t.c_cflag |= CLOCAL; tcsetattr(ser_fd, TCSANOW, &t); }
    return 0;
}
#endif

int rig_serial_ok(void) { pthread_mutex_lock(&rig_mutex); int r = ser_is_open(); pthread_mutex_unlock(&rig_mutex); return r; }

/* host:port of the running rigctld / flrig: cfg_server, or the program's usual local port */
int rig_server(char *host, size_t hn)
{
    int def = cfg_cat == CAT_FLRIG ? 12345 : 4532, port = def;
    char h[80]; snprintf(h, sizeof h, "%s", cfg_server[0] ? cfg_server : "127.0.0.1");
    char *c = strrchr(h, ':');
    if (c) { port = atoi(c + 1); *c = 0; if (port <= 0 || port > 65535) port = def; }
    if (!h[0]) snprintf(h, sizeof h, "127.0.0.1");
    if (!strcmp(h, "localhost")) snprintf(h, sizeof h, "127.0.0.1");
    snprintf(host, hn, "%s", h);
    return port;
}
/* something listening on 127.0.0.1:port (a rigctld or flrig the user runs) */
int rig_probe(int port)
{
    int fd = rig_connect_to("127.0.0.1", port);
    if (fd < 0) return 0;
#ifdef _WIN32
    closesocket((SOCKET)fd);
#else
    close(fd);
#endif
    return 1;
}

int rig_ptt(int on)
{
    pthread_mutex_lock(&rig_mutex);
    if (ser_is_open()) { int r = ser_line(on); pthread_mutex_unlock(&rig_mutex); return r; }
    pthread_mutex_unlock(&rig_mutex);
    return rig_enabled && cfg_ptt != PTT_VOX ? rig_cmd(on ? "T 1\n" : "T 0\n") : 0;
}

int rig_get_freq(double *hz)
{
    if (!rig_enabled) return -1;
    char b[128];
    pthread_mutex_lock(&rig_mutex);
    int n = rig_xfer("f\n", b, sizeof b);
    pthread_mutex_unlock(&rig_mutex);
    if (n <= 0 || !strncmp(b, "RPRT", 4)) return -1;
    double f = atof(b);
    if (f < 1e5) return -1;
    *hz = f;
    return 0;
}

int rig_get_level(const char *name, double *v)
{
    if (!rig_enabled) return -1;
    char cmd[48], b[128];
    snprintf(cmd, sizeof cmd, "l %.40s\n", name);
    pthread_mutex_lock(&rig_mutex);
    int n = rig_xfer(cmd, b, sizeof b);
    pthread_mutex_unlock(&rig_mutex);
    if (n <= 0) return -1;
    if (!strncmp(b, "RPRT", 4)) return -2;
    char *e; double d = strtod(b, &e);
    if (e == b) return -2;
    *v = d;
    return 0;
}

static void trim_copy(char *dst, size_t n, const char *s, size_t len)
{
    while (len > 0 && (*s == ' ')) { s++; len--; }
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\r' || s[len - 1] == '\n')) len--;
    if (len >= n) len = n - 1;
    memcpy(dst, s, len); dst[len] = 0;
}

/* Parse the output of "rigctl -l": fixed columns id(6) 2sp mfg(23) model(24) ... */
void rig_load_models(void)
{
    if (rig_models_loaded) return;
    rig_models_loaded = 1;
#ifdef _WIN32
    char exe[MAX_PATH + 32]; hamlib_exe("rigctl", "DIGIPAN_RIGCTL", exe, sizeof exe);
    char cmd[MAX_PATH + 64]; snprintf(cmd, sizeof cmd, "\"%s\" -l", exe);
    char *out = run_capture(cmd);
    if (!out) return;
    char *save = NULL;
#else
    const char *exe = getenv("DIGIPAN_RIGCTL"); if (!exe) exe = "rigctl";
    char cmd[300]; snprintf(cmd, sizeof cmd, "%s -l 2>/dev/null", exe);
    FILE *p = popen(cmd, "r"); if (!p) return;
#endif
    int cap = 0; char l[512];
#ifdef _WIN32
    for (char *ln = strtok_r(out, "\n", &save); ln; ln = strtok_r(NULL, "\n", &save)) {
        snprintf(l, sizeof l, "%s", ln);
#else
    while (fgets(l, sizeof l, p)) {
#endif
        int id = atoi(l); size_t L = strlen(l);
        if (id <= 0 || L < 32 || l[6] != ' ') continue;
        char mfg[32], mod[40];
        trim_copy(mfg, sizeof mfg, l + 8, 23);
        trim_copy(mod, sizeof mod, l + 31, L - 31 > 24 ? 24 : L - 31);
        if (rig_nmodels == cap) {
            cap = cap ? cap * 2 : 512;
            RigModel *nm = realloc(rig_models, (size_t)cap * sizeof *nm);
            if (!nm) break;
            rig_models = nm;
        }
        rig_models[rig_nmodels].id = id;
        snprintf(rig_models[rig_nmodels].name, sizeof rig_models[0].name, "%s %s", mfg, mod);
        rig_nmodels++;
    }
#ifdef _WIN32
    free(out);
#else
    pclose(p);
#endif
}

#ifdef _WIN32
/* serial ports from HKLM\HARDWARE\DEVICEMAP\SERIALCOMM ("COM3", ...) */
void rig_scan_ports(void)
{
    rig_nports = 0;
    HKEY k;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "HARDWARE\\DEVICEMAP\\SERIALCOMM", 0, KEY_READ, &k) != ERROR_SUCCESS) return;
    for (DWORD i = 0; rig_nports < 16; i++) {
        char name[256], val[96]; DWORD nl = sizeof name, vl = sizeof val, type;
        if (RegEnumValueA(k, i, name, &nl, NULL, &type, (BYTE *)val, &vl) != ERROR_SUCCESS) break;
        if (type != REG_SZ) continue;
        val[vl < sizeof val ? vl : sizeof val - 1] = 0;
        snprintf(rig_ports[rig_nports++], sizeof rig_ports[0], "%.90s", val);
    }
    RegCloseKey(k);
}
#else
void rig_scan_ports(void)
{
    const char *pats[] = { "/dev/ttyUSB*", "/dev/ttyACM*", "/dev/serial/by-id/*" };
    rig_nports = 0;
    for (int k = 0; k < 3; k++) {
        glob_t g; if (glob(pats[k], 0, NULL, &g) != 0) continue;
        for (size_t i = 0; i < g.gl_pathc && rig_nports < 16; i++)
            snprintf(rig_ports[rig_nports++], sizeof rig_ports[0], "%.90s", g.gl_pathv[i]);
        globfree(&g);
    }
}

#endif

/* the list for the PTT device: 0 serial ports, 1 CM108 (/dev/hidraw*), 2 GPIO chips */
void rig_scan_ptt_devs(int kind)
{
    if (kind == 0) { rig_scan_ports(); return; }
    rig_nports = 0;
#ifndef _WIN32
    glob_t g;
    if (glob(kind == 1 ? "/dev/hidraw*" : "/dev/gpiochip*", 0, NULL, &g) != 0) return;
    for (size_t i = 0; i < g.gl_pathc && rig_nports < 16; i++)
        snprintf(rig_ports[rig_nports++], sizeof rig_ports[0], kind == 2 ? "%.80s:" : "%.90s", g.gl_pathv[i]);
    globfree(&g);
#endif
}

#ifdef _WIN32
static HANDLE rigd_proc, rigd_job;

/* Hamlib program: env override, else hamlib\ next to our exe, else the PATH */
static void hamlib_exe(const char *name, const char *env, char *out, size_t n)
{
    const char *e = getenv(env);
    if (e && *e) { snprintf(out, n, "%s", e); return; }
    char me[MAX_PATH];
    DWORD l = GetModuleFileNameA(NULL, me, sizeof me);
    if (l > 0 && l < sizeof me) {
        char *sl = strrchr(me, '\\'); if (sl) *sl = 0;
        snprintf(out, n, "%s\\hamlib\\%s.exe", me, name);
        if (GetFileAttributesA(out) != INVALID_FILE_ATTRIBUTES) return;
    }
    snprintf(out, n, "%s.exe", name);
}

/* runs a console program without a window and returns its output (malloc'd) */
static char *run_capture(const char *cmdline)
{
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    HANDLE rd, wr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return NULL;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOA si; memset(&si, 0, sizeof si); si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES; si.hStdOutput = wr; si.hStdError = wr; si.hStdInput = NULL;
    PROCESS_INFORMATION pi;
    char cl[1024]; snprintf(cl, sizeof cl, "%s", cmdline);
    if (!CreateProcessA(NULL, cl, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) { CloseHandle(rd); CloseHandle(wr); return NULL; }
    CloseHandle(wr);
    size_t cap = 65536, n = 0; char *buf = malloc(cap);
    DWORD got;
    while (ReadFile(rd, buf + n, (DWORD)(cap - n - 1), &got, NULL) && got > 0) {
        n += got;
        if (cap - n < 4096) { cap *= 2; buf = realloc(buf, cap); }
    }
    buf[n] = 0;
    CloseHandle(rd);
    WaitForSingleObject(pi.hProcess, 3000);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    return buf;
}

static void rigd_stop(void)
{
    rig_close();
    if (rigd_proc) {
        TerminateProcess(rigd_proc, 0);
        WaitForSingleObject(rigd_proc, 1500);
        CloseHandle(rigd_proc);
        rigd_proc = NULL;
    }
}

static int rigd_start(void)
{
    char exe[MAX_PATH + 32]; hamlib_exe("rigctld", "DIGIPAN_RIGCTLD", exe, sizeof exe);
    /* COM10 and above need the \\.\ prefix */
    char port[120];
    if (!_strnicmp(cfg_port, "COM", 3) && atoi(cfg_port + 3) >= 10) snprintf(port, sizeof port, "\\\\.\\%s", cfg_port);
    else snprintf(port, sizeof port, "%s", cfg_port);
    char cl[1024];
    char sp[24] = ""; if (cfg_baud > 0) snprintf(sp, sizeof sp, " -s %d", cfg_baud);
    const char *pt = rig_own_ptt() ? "" : cfg_ptt == PTT_RTS ? " -P RTS" : cfg_ptt == PTT_DTR ? " -P DTR" : "";   /* PTT line of the CAT port */
    char fc[64] = ""; force_conf(fc, sizeof fc);
    char fca[80] = ""; if (fc[0]) snprintf(fca, sizeof fca, " -C %s", fc);
    snprintf(cl, sizeof cl, "\"%s\" -m %d -r %s%s%s%s -t %d -T 127.0.0.1", exe, cfg_model, port, sp, pt, fca, RIG_INT_PORT);
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    HANDLE rd, wr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) { snprintf(rig_status, sizeof rig_status, "Rig: cannot create pipe"); return -1; }
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOA si; memset(&si, 0, sizeof si); si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES; si.hStdError = wr; si.hStdOutput = NULL; si.hStdInput = NULL;
    PROCESS_INFORMATION pi;
    if (!CreateProcessA(NULL, cl, NULL, NULL, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED, NULL, NULL, &si, &pi)) {
        CloseHandle(rd); CloseHandle(wr);
        snprintf(rig_status, sizeof rig_status, "Rig: rigctld.exe not found - put Hamlib into the hamlib folder");
        return -1;
    }
    /* the job kills rigctld when we exit, even after a crash: never a stray rigctld keeping the port */
    if (!rigd_job) {
        rigd_job = CreateJobObjectA(NULL, NULL);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li; memset(&li, 0, sizeof li);
        li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (rigd_job) SetInformationJobObject(rigd_job, JobObjectExtendedLimitInformation, &li, sizeof li);
    }
    if (rigd_job) AssignProcessToJobObject(rigd_job, pi.hProcess);
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    CloseHandle(wr);
    rigd_proc = pi.hProcess;
    int fd = -1;
    for (int i = 0; i < 60; i++) {
        if (WaitForSingleObject(rigd_proc, 0) == WAIT_OBJECT_0) {
            char e[200] = ""; DWORD avail = 0, got = 0;
            if (PeekNamedPipe(rd, NULL, 0, NULL, &avail, NULL) && avail) { ReadFile(rd, e, sizeof e - 1, &got, NULL); e[got] = 0; }
            for (char *q2 = e; *q2; q2++) if (*q2 == '\n' || *q2 == '\r') { *q2 = 0; break; }
            snprintf(rig_status, sizeof rig_status, "Rig: rigctld failed: %.110s", e[0] ? e : "check port/model/baud");
            CloseHandle(rigd_proc); rigd_proc = NULL; CloseHandle(rd);
            return -1;
        }
        fd = rig_connect();
        if (fd >= 0) break;
        msleep_ms(100);
    }
    CloseHandle(rd);
    if (fd < 0) { rigd_stop(); snprintf(rig_status, sizeof rig_status, "Rig: rigctld did not start listening"); return -1; }
    pthread_mutex_lock(&rig_mutex); rig_close_nl(); rig_fd = fd; pthread_mutex_unlock(&rig_mutex);
    return 0;
}
#else
static void rigd_stop(void)
{
    rig_close();
    if (rigd_pid > 0) {
        kill(rigd_pid, SIGTERM);
        int done = 0;
        for (int i = 0; i < 30 && !done; i++) { if (waitpid(rigd_pid, NULL, WNOHANG) == rigd_pid) done = 1; else msleep_ms(50); }
        if (!done) { kill(rigd_pid, SIGKILL); waitpid(rigd_pid, NULL, 0); }
        rigd_pid = -1;
    }
}

/* Start rigctld as a child and wait until it listens. 0 = ok, else message in rig_status. */
static int rigd_start(void)
{
    const char *exe = getenv("DIGIPAN_RIGCTLD"); if (!exe) exe = "rigctld";
    char m[16], b[16], t[16];
    snprintf(m, sizeof m, "%d", cfg_model); snprintf(b, sizeof b, "%d", cfg_baud); snprintf(t, sizeof t, "%d", RIG_INT_PORT);
    int ep[2]; if (pipe(ep) != 0) { snprintf(rig_status, sizeof rig_status, "Rig: cannot create pipe"); return -1; }
    pid_t pid = fork();
    if (pid < 0) { close(ep[0]); close(ep[1]); snprintf(rig_status, sizeof rig_status, "Rig: fork failed"); return -1; }
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGTERM);              /* die with us, never leave a stray rigctld */
        if (getppid() == 1) _exit(1);
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); }
        dup2(ep[1], 2); close(ep[0]); close(ep[1]);
        const char *av[16]; int ac = 0;
        av[ac++] = exe; av[ac++] = "-m"; av[ac++] = m; av[ac++] = "-r"; av[ac++] = cfg_port;
        if (cfg_baud > 0) { av[ac++] = "-s"; av[ac++] = b; }
        if ((cfg_ptt == PTT_RTS || cfg_ptt == PTT_DTR) && !rig_own_ptt()) { av[ac++] = "-P"; av[ac++] = cfg_ptt == PTT_DTR ? "DTR" : "RTS"; }
        char fc[64] = ""; force_conf(fc, sizeof fc);
        if (fc[0]) { av[ac++] = "-C"; av[ac++] = fc; }   /* PTT line of the CAT port */
        av[ac++] = "-t"; av[ac++] = t; av[ac++] = "-T"; av[ac++] = "127.0.0.1"; av[ac] = NULL;
        execvp(exe, (char *const *)av);
        dprintf(2, "cannot run %s", exe); _exit(127);
    }
    close(ep[1]); fcntl(ep[0], F_SETFL, fcntl(ep[0], F_GETFL, 0) | O_NONBLOCK);
    rigd_pid = pid;
    int fd = -1;
    for (int i = 0; i < 60; i++) {
        int st = 0;
        if (waitpid(pid, &st, WNOHANG) == pid) {
            rigd_pid = -1;
            char e[200] = "";
            ssize_t n = read(ep[0], e, sizeof e - 1); if (n < 0) n = 0; e[n] = 0;
            for (char *q = e; *q; q++) if (*q == '\n' || *q == '\r') { *q = 0; break; }
            if (WIFEXITED(st) && WEXITSTATUS(st) == 127) snprintf(rig_status, sizeof rig_status, "Rig: rigctld not found - install Hamlib");
            else snprintf(rig_status, sizeof rig_status, "Rig: rigctld failed: %.110s", e[0] ? e : "check port/model/baud");
            close(ep[0]); return -1;
        }
        fd = rig_connect();
        if (fd >= 0) break;
        msleep_ms(100);
    }
    close(ep[0]);
    if (fd < 0) { rigd_stop(); snprintf(rig_status, sizeof rig_status, "Rig: rigctld did not start listening"); return -1; }
    pthread_mutex_lock(&rig_mutex); rig_close_nl(); rig_fd = fd; pthread_mutex_unlock(&rig_mutex);
    return 0;
}

#endif

void rig_use_external(const char *host, int port)
{
    rigd_stop();
    rig_close();
    rig_flrig = 0;
    snprintf(rig_host, sizeof rig_host, "%.60s", host);
    rig_port = port;
    rig_enabled = 1;
    snprintf(rig_status, sizeof rig_status, "Rig: external rigctld %s:%d", rig_host, rig_port);
}

static const char *ptt_name(void)
{
    static const char *n[] = { "VOX", "CAT", "RTS", "DTR", "CM108", "GPIO" };
    return cfg_ptt >= 0 && cfg_ptt <= PTT_GPIO ? n[cfg_ptt] : "?";
}
static const char *ptt_where(void)
{
    if (cfg_ptt == PTT_CM108) return cfg_ptt_dev[0] ? cfg_ptt_dev : "/dev/hidraw0";
    if (cfg_ptt == PTT_GPIO) return cfg_ptt_dev[0] ? cfg_ptt_dev : "?";
    return ser_path();
}
static int own_ptt_open(char *err, size_t ne)
{
    pthread_mutex_lock(&rig_mutex); int r = ser_open_nl(err, ne); pthread_mutex_unlock(&rig_mutex);
    return r;
}

int rig_apply(void)
{
    rigd_stop();
    pthread_mutex_lock(&rig_mutex); ser_close_nl(); pthread_mutex_unlock(&rig_mutex);
    if (cfg_ptt == PTT_CAT && !cfg_cat) cfg_cat = CAT_HAMLIB;   /* keying by CAT needs CAT */
    if (!cfg_cat && rig_own_ptt()) {                 /* PTT of our own (RTS / DTR / CM108 / GPIO), no CAT */
        rig_enabled = 0;
        char err[96] = "";
        int r = own_ptt_open(err, sizeof err);
        if (r != 0) { snprintf(rig_status, sizeof rig_status, "Rig: PTT %s failed: %.90s", ptt_name(), err); return -1; }
        snprintf(rig_status, sizeof rig_status, "Rig: PTT %s on %.50s OK - no CAT", ptt_name(), ptt_where());
        return 0;
    }
    if (!cfg_cat) { rig_enabled = 0; snprintf(rig_status, sizeof rig_status, "Rig: PTT control off (VOX)"); return 0; }
    if (cfg_cat == CAT_RIGCTLD || cfg_cat == CAT_FLRIG) {    /* a program already running talks to the radio */
        int fl = cfg_cat == CAT_FLRIG;
        char host[64]; int port = rig_server(host, sizeof host);
        rig_close();
        pthread_mutex_lock(&rig_mutex); rig_flrig = fl; snprintf(rig_host, sizeof rig_host, "%s", host); rig_port = port; pthread_mutex_unlock(&rig_mutex);
        rig_enabled = 1;
        double hz;
        if (rig_get_freq(&hz) == 0) snprintf(rig_status, sizeof rig_status, "Rig: %s %s:%d - CAT OK, %.4f MHz", fl ? "flrig" : "rigctld", host, port, hz / 1e6);
        else snprintf(rig_status, sizeof rig_status, "Rig: no answer from %s on %s:%d - is it running?", fl ? "flrig" : "rigctld", host, port);
        if (rig_own_ptt()) {                         /* PTT of our own, CAT by the other program */
            char err[96] = "";
            if (own_ptt_open(err, sizeof err) != 0) snprintf(rig_status, sizeof rig_status, "Rig: PTT %s failed: %.90s", ptt_name(), err);
        }
        return 0;
    }
    pthread_mutex_lock(&rig_mutex); rig_flrig = 0; pthread_mutex_unlock(&rig_mutex);
    if (cfg_model <= 0) { rig_enabled = 0; snprintf(rig_status, sizeof rig_status, "Select a radio model first"); return -1; }
    snprintf(rig_status, sizeof rig_status, "Rig: starting %.40s ...", cfg_model_name);
    snprintf(rig_host, sizeof rig_host, "127.0.0.1"); rig_port = RIG_INT_PORT;
    if (rigd_start() != 0) {
        rig_enabled = 0;
        if (rig_probe(4532)) snprintf(rig_status, sizeof rig_status, "Rig: our rigctld could not start - a rigctld already runs on port 4532: choose CAT rigctld");
        else if (rig_probe(12345)) snprintf(rig_status, sizeof rig_status, "Rig: our rigctld could not start - flrig runs (port 12345): choose CAT flrig");
        return -1;
    }
    rig_enabled = 1;
    double hz;
    if (rig_get_freq(&hz) == 0) snprintf(rig_status, sizeof rig_status, "Rig: %.40s - CAT OK, %.4f MHz", cfg_model_name, hz / 1e6);
    else snprintf(rig_status, sizeof rig_status, "Rig: %.40s - rigctld runs but the radio does not answer (check cable, Baud = the CAT rate set in the radio)", cfg_model_name);
    if (rig_own_ptt()) {                             /* PTT on another port / CM108 / GPIO */
        char err[96] = "";
        if (own_ptt_open(err, sizeof err) != 0) snprintf(rig_status, sizeof rig_status, "Rig: CAT OK, but PTT %s failed: %.80s", ptt_name(), err);
    }
    return 0;
}

/* ---- background apply / PTT test: the window keeps answering meanwhile ---- */
static atomic_int rig_busy_n = 0;
int rig_busy(void) { return atomic_load(&rig_busy_n) > 0; }
static void *apply_worker(void *u) { (void)u; rig_apply(); atomic_fetch_sub(&rig_busy_n, 1); return NULL; }
static void *ptt_test_worker(void *u)
{
    (void)u;
    int r = rig_ptt(1);
    if (r == 0) msleep_ms(1000);
    rig_ptt(0);
    snprintf(rig_status, sizeof rig_status, r == 0 ? "Test PTT: keyed for 1 s - did the radio go to TX?" :
             "Test PTT failed - the radio did not answer (check port, Baud, PTT)");
    atomic_fetch_sub(&rig_busy_n, 1);
    return NULL;
}
/* One long-lived worker thread does the background jobs. It must not exit while rigctld
   runs: rigctld is started with PR_SET_PDEATHSIG, and Linux sends that signal when the
   *thread* that forked it ends - a short-lived thread per job killed rigctld right after
   Apply. */
static pthread_mutex_t job_mx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t job_cv = PTHREAD_COND_INITIALIZER;
static void *(*job_fn)(void *);
static void *job_loop(void *u)
{
    (void)u;
    for (;;) {
        pthread_mutex_lock(&job_mx);
        while (!job_fn) pthread_cond_wait(&job_cv, &job_mx);
        void *(*fn)(void *) = job_fn; job_fn = NULL;
        pthread_mutex_unlock(&job_mx);
        fn(NULL);                                    /* clears rig_busy_n when done */
    }
    return NULL;
}
static void run_bg(void *(*fn)(void *))
{
    static int started, ok;
    int expect = 0;
    if (!atomic_compare_exchange_strong(&rig_busy_n, &expect, 1)) return;   /* one at a time */
    if (!started) { started = 1; pthread_t t; ok = pthread_create(&t, NULL, job_loop, NULL) == 0; if (ok) pthread_detach(t); }
    if (!ok) { fn(NULL); return; }                   /* no thread: do it here */
    pthread_mutex_lock(&job_mx); job_fn = fn; pthread_cond_signal(&job_cv); pthread_mutex_unlock(&job_mx);
}
void rig_apply_async(void)
{
    if (cfg_cat == CAT_HAMLIB || (cfg_ptt == PTT_CAT && !cfg_cat)) snprintf(rig_status, sizeof rig_status, "Rig: starting %.40s ...", cfg_model_name[0] ? cfg_model_name : "rigctld");
    run_bg(apply_worker);
}
void rig_test_ptt_async(void)
{
    snprintf(rig_status, sizeof rig_status, "Test PTT: keying ...");
    run_bg(ptt_test_worker);
}

/* ---- the radio's frequency, read every 2 s in the background for the main window; not
   while transmitting (rig_poll_hold), nor while an apply or PTT test has the radio ---- */
static atomic_llong rig_freq_q = 0;
static atomic_int rig_hold = 0;
static void *poll_worker(void *u)
{
    (void)u;
    for (;;) {
        msleep_ms(2000);
        if (!rig_enabled) { atomic_store(&rig_freq_q, 0); continue; }
        if (atomic_load(&rig_hold) || rig_busy()) continue;
        double hz;
        if (rig_get_freq(&hz) == 0) atomic_store(&rig_freq_q, (long long)(hz + 0.5));
    }
    return NULL;
}
void rig_poll_start(void)
{
    static int started;
    if (started) return;
    started = 1;
    pthread_t t;
    if (pthread_create(&t, NULL, poll_worker, NULL) == 0) pthread_detach(t);
}
void rig_poll_hold(int on) { atomic_store(&rig_hold, on); }
double rig_freq_now(void) { return rig_enabled ? (double)atomic_load(&rig_freq_q) : 0.0; }

void rig_shutdown(void)
{
    for (int i = 0; i < 100 && rig_busy(); i++) msleep_ms(100);   /* let a running apply finish */
    rig_ptt(0);                     /* belt and braces */
    pthread_mutex_lock(&rig_mutex); ser_close_nl(); pthread_mutex_unlock(&rig_mutex);
    rig_close();
    rigd_stop();
}
