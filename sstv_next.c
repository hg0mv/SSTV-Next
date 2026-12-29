#define _POSIX_C_SOURCE 200809L
/*
 * SSTV Next - native X11 SSTV transceiver
 * Build: make   (needs libX11, libasound, pthreads)
 *
 * Live receive with automatic mode detection (VIS), progressive picture,
 * slant correction and automatic saving; transmit of an image from a folder
 * with a callsign overlay. Radio control (rigctld), sound card handling and
 * the ADIF log are the ones proven in DigiPan Next.
 */
#include <X11/Xlib.h>
#include <X11/keysym.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <signal.h>
#include <unistd.h>
#include <glob.h>
#include <ctype.h>
#include "sstv.h"
#include "image.h"
#include "ftp.h"
#include "contests.h"
#include "spots.h"
#include "spotpost.h"
#include "anaglyph.h"
#include "imgio.h"
#include "tx.h"
#include "live.h"
#include "audio.h"
#include "rig.h"
#include "adif.h"
#include "config.h"
#include "tpl.h"
#include "ui.h"
#include "drm_tx.h"
#include "nds.h"
#include "nds_pic.h"
#include "mot.h"
#include "rsfile.h"
#include "fskid.h"
#include "version.h"
#include "wavelog.h"
#include "relwatch.h"
#include "camera.h"
#include "txlevel.h"
#include "logo.h"
#ifdef _WIN32
#include <shellapi.h>
#include <commdlg.h>
#else
#include <sys/wait.h>
#endif
#include <sys/stat.h>

#define APP        "SSTV Next " SSTVNEXT_VERSION
#define SUPPORT_URL "https://ko-fi.com/hg0mv"
#define AUDIO_RATE 11025
#define W0 1280
#define H0 820
#define MIN_W 1100
#define MIN_H 720
#define FFT_N 2048
#define SPEC_RING 4096
#define TX_LIMIT_EXTRA 20       /* s: automatic stop beyond the mode's length */

typedef struct { col_t bg, panel, panel2, grid, text, muted, green, cyan, blue, yellow, red, black, accent, accent2, tx, inset, hi,
                 border, menu, menuline, hdr0, hdr1, btn0, btn1, title, callbg, calltext, warnbg, supbg, suptext,
                 ctrl, on_accent, on_tx, on_red; } Palette;   /* control outline; text on a filled accent */
static Display *dpy;
static Window win;
static GC gc;
static Visual *vis;
static int scr, depth, width = W0, height = H0;
static Palette c;
static volatile sig_atomic_t quit_sig = 0;

/* ---- audio / receive ---- */
static live *lv;
#define STDIN_DEV "stdin (SDR pipe)"   /* --stdin: the extra audio input */
static char audio_devices[32][128];
static int audio_device_count = 0, audio_device_selected = -1, audio_menu = 0;
static char out_devices[32][128];                 /* playback (TX) devices; cfg.audio_out "" = same as input */
static int out_device_count = 0;
static char audio_status[160] = "Audio input not connected";
static int audio_ok(void) { return !strncmp(audio_status, "Audio OK", 8) || !strncmp(audio_status, "Test input", 10) || !strncmp(audio_status, "WAV file", 8); }
static char test_wav[512] = "", tx_wav[300] = "";   /* test_wav: the WAV file being decoded instead of the sound card */
static int wav_arg_fast;                 /* the WAV came as a bare argument (dropped on the program): decode it fast */
static double test_speed = 1.0;
static pthread_mutex_t spec_mutex = PTHREAD_MUTEX_INITIALIZER;
static float spec_ring[SPEC_RING];
static unsigned long spec_wr = 0;
static double spec_db[FFT_N / 2 + 1];

static image *rx_img = NULL;          /* last live picture */
static unsigned rx_gen = 0;
static live_status rx_st;
static image *view_img = NULL;        /* a saved picture opened from the gallery */
static char view_name[200] = "", view_path[300] = "";
static char view_meta[2048] = "";      /* its reception data (PNG text), "" if none */
/* signal report for the reply (%S %O %K %Q): the last analog picture received */
typedef struct { int valid; double snr, offset, ppm; int syncs, lines; char call[16]; } Report;
static Report last_rep;

/* Own sound card clock (ppm, the decoder's sign): the median slant of the last good
 * pictures. Most stations are close to right, so what they all seem to have is ours.
 * NAN until 5 pictures were measured. */
#define CLK_MIN 5
static double own_clock(void)
{
    if (cfg.nclk < CLK_MIN) return NAN;
    double v[16];
    int n = cfg.nclk;
    memcpy(v, cfg.clk, n * sizeof(double));
    for (int i = 1; i < n; i++) { double t = v[i]; int k = i - 1; while (k >= 0 && v[k] > t) { v[k + 1] = v[k]; k--; } v[k + 1] = t; }
    return n % 2 ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
}

/* a good analog reception: its slant goes into the history */
static void clock_learn(const live_status *st)
{
    if (!st->mode || st->lines < sstv_nlines(st->mode) / 2 || st->syncs < st->lines * 6 / 10) return;
    if (sstv_nlines(st->mode) * sstv_line_ms(st->mode) < 30000) return;   /* 8 s B/W: too short to measure well */
    if (!isnan(st->snr) && st->snr < 6) return;
    if (fabs(st->clock_ppm) > 8000) return;
    if (cfg.nclk == 16) { memmove(cfg.clk, cfg.clk + 1, 15 * sizeof(double)); cfg.nclk--; }
    cfg.clk[cfg.nclk++] = st->clock_ppm;
    config_save();
    live_set_clock(lv, own_clock());
}

/* our transmission at the right speed although the sound card's clock is off:
   resampled by the own clock error (windowed sinc) */
static float *clock_fix(float *x, long *n)
{
    double e = own_clock();
    if (!cfg.txclk || isnan(e) || fabs(e) < 20) return x;
    double k = 1 + e * 1e-6;                     /* we play k times slower than we think */
    long m = (long)(*n / k);
    float *y = malloc(sizeof(float) * (m > 0 ? m : 1));
    if (!y) return x;
    const int H = 8;
    for (long j = 0; j < m; j++) {
        double t = j * k;
        long i0 = (long)floor(t);
        double s = 0;
        for (long i = i0 - H + 1; i <= i0 + H; i++) {
            if (i < 0 || i >= *n) continue;
            double d = t - i, w = d == 0 ? 1 : sin(M_PI * d) / (M_PI * d);
            w *= 0.42 + 0.5 * cos(M_PI * d / H) + 0.08 * cos(2 * M_PI * d / H);   /* Blackman */
            s += x[i] * w;
        }
        y[j] = (float)s;
    }
    free(x);
    *n = m;
    return y;
}
static int rx_force = -1;             /* -1: auto, else index into the mode table */
#define NMODEIDS sstv_mode_count()
#define MODE_ID(i) (sstv_mode_at(i)->id)

/* gallery of received pictures */
#define NGAL 100                      /* newest received pictures in the gallery (was 24) */
#define TW 128
#define TH 102
typedef struct { char path[300]; image *thumb; char snr[12]; } GalItem;
static GalItem gal[NGAL];
static int ngal = 0, gal_scroll = 0;
static int gal_menu = 0, gal_menu_x, gal_menu_y;   /* right click on a picture: 1 + its index */
static int rx_menu = 0, rx_menu_x, rx_menu_y;      /* right click on the picture being received */

/* ---- transmit ---- */
static char tx_files[512][300];
static int tx_nfiles = 0, tx_idx = 0, tx_mode_i = 1;
static image *tx_src = NULL;          /* file as loaded */
static int cam_mode = 0;              /* webcam: 0 off (a file), 1 live, 2 snapshot taken */
static unsigned cam_gen = 0;          /* last frame taken over (0: none yet) */
static char cam_name[200] = "", cam_when[16] = "";
static image *tx_bg = NULL;           /* background at mode size */
static image *tx_img = NULL;          /* background + template: what goes out */
static pthread_mutex_t tx_img_mutex = PTHREAD_MUTEX_INITIALIZER;
static atomic_int tx_req = 0, tx_abort = 0, tx_state = 0, tx_running = 0;
/* the RX on / RX off button (not saved: the program always starts listening) */
static atomic_int rx_on = 1;
static void rx_mute(live *l, int tx) { live_mute(l, tx || !atomic_load(&rx_on)); }
static atomic_long tx_done = 0, tx_total = 1;
static pthread_t tx_thread;
static pthread_mutex_t tx_msg_mutex = PTHREAD_MUTEX_INITIALIZER;
static char tx_msg[128] = "";
static char last_mode_name[32] = "";  /* for the log comment */

/* ---- templates / editor ---- */
static char tpl_dir[300];
static tpl cur_tpl;
static char tpl_names[64][48];
static int tpl_count = 0;
static int edit_mode = 0, sel = -1, drag = 0, ed_focus = 0, tpl_dirty = 0, del_confirm = 0;
static int ed_fresh = 0;               /* new text object: the first key replaces the default text */
static double drag_fx, drag_fy;
static tobj drag_start;
static int ex0, ey0, ew = 1, eh = 1;  /* editor canvas on screen */
static char ed_msg[120] = "";

/* ---- dialogs / log ---- */
static int rig_dlg = 0, rig_focus = 1, rig_scroll = 0, cli_rig = 0;
static int rig_sb_drag = 0, rig_port_menu = 0;   /* dragging the model list's scroll bar; the port list is open */
static int *rig_vis = NULL, rig_nvis = 0;
static char rig_filter[48] = "";
static char his_call[24] = "", lg_rs[8] = "595", lg_rr[8] = "595", lg_freq[16] = "";
static int ftp_dlg = 0, ftp_focus = 0;
static int wl_dlg = 0, wl_focus = 0;                 /* the Wavelog dialog */
static char ftp_port_s[8];
static int log_focus = -1, log_dlg = 0, log_sel = 0, log_scroll = 0, log_confirm = 0, log_dupe_hard = 0, freq_auto = 0;
static time_t qso_start = 0;
static char log_msg[120] = "", log_dupe[96] = "";
static time_t log_msg_until = 0;
static int log_msg_ok = 1;

static void msleep_ms(int ms) { struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L }; nanosleep(&ts, NULL); }
static double mono_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec * 1e-9; }
static void tx_set_msg(const char *m) { pthread_mutex_lock(&tx_msg_mutex); snprintf(tx_msg, sizeof tx_msg, "%.120s", m); pthread_mutex_unlock(&tx_msg_mutex); }
static int tx_active(void) { return atomic_load(&tx_req) || atomic_load(&tx_state) != 0; }
static const sstv_mode *tx_mode(void) { return sstv_mode_at(tx_mode_i < NMODEIDS ? tx_mode_i : 0); }
/* the entry after the analog modes is the digital mode (HamDRM) */
static const int drm_sizes[][2] = {{320, 240}, {480, 360}, {640, 480}, {800, 600}};
#define NDRMSIZE 4
static const int drm_kbs[] = {6, 8, 12, 16, 24, 32, 48, 64};
#define NDRMKB 8
static int tx_jpeg_len, tx_jpeg_q;                 /* size of the picture as it would be sent */
/* digital transmissions we made (to answer repeat requests) */
typedef struct { unsigned tid; char name[64]; unsigned char *data; int len; drm_params p; } DrmSent;
#define NSENT 6
static DrmSent drm_sent[NSENT];
static int drm_nsent;
static int tx_kind;                                /* 0 picture, 1 repeat request (bsr.bin), 2 fix, 3 tune tone, 4 level tone (TX level wizard) */
static atomic_int lvl_gain_cdb;                    /* level tone: TX level in 1/100 dB, changed while it is on the air */
#define LVL_TONE_S 50.0         /* s; the longest level tone (the wizard needs about 35 s at most) */
#define TUNE_HZ 1500.0          /* tune tone: black level, the middle of the SSTV band */
#define TUNE_HZ_NARROW 2100.0   /* narrow modes: the middle of their 1900..2300 Hz band */
#define TUNE_S  10.0            /* s; Tune or Esc stops it earlier */
static char tx_bsr_text[4096]; static int tx_bsr_len;
static int fix_idx = -1, fix_n; static int fix_list[4096]; static char fix_from[10];
/* NDS-500 transmissions we made: sent again they keep name and time, so that the blocks of
   both fit together; repeat requests are answered with parity blocks not sent before */
typedef struct { nds_file f; unsigned char *data; int id, level, next; } NdsSent;
static NdsSent nds_sent[NSENT];
static int nds_nsent;
static int nds_fix_idx = -1, nds_fix_n;
static nds_request nds_ask;
static unsigned seen_ndsreq;
static unsigned seen_bsr, seen_heard;
static int tx_is_drm(void) { return tx_mode_i == NMODEIDS; }
static int tx_is_nds(void) { return tx_mode_i == NMODEIDS + 1; }        /* NDS-500, narrow digital */
static int tx_is_digital(void) { return tx_mode_i >= NMODEIDS; }
static const char *const nds_level_name[] = {"XR", "R", "F"};
#define NDS_PW 320
#define NDS_PH 256
/* blocks (data + parity) and seconds of the largest file of the size chosen */
static int nds_blocks(void)
{
    int P = nds_payload(cfg.nds_level), k = (cfg.nds_kb * 1000 + NDS_HEADER + P - 1) / P;
    return k + (k + 7) / 8;
}
static int tx_w(void) { return tx_is_nds() ? NDS_PW : tx_is_drm() ? drm_sizes[cfg.drm_size][0] : tx_mode()->width; }
static int tx_h(void) { return tx_is_nds() ? NDS_PH : tx_is_drm() ? drm_sizes[cfg.drm_size][1] : tx_mode()->height; }
static const char *tx_name(void) { return tx_is_nds() ? "NDS-500" : tx_is_drm() ? "Digital DRM" : tx_mode()->name; }
static drm_params tx_drm_params(void)
{
    drm_params p = { cfg.drm_rob, cfg.drm_so, cfg.drm_qam, cfg.drm_prot, 1, "" };
    snprintf(p.call, sizeof p.call, "%.9s", cfg.call);
    return p;
}
static void tx_mode_set(int i)
{
    tx_mode_i = (i + NMODEIDS + 2) % (NMODEIDS + 2);
    snprintf(cfg.tx_mode, sizeof cfg.tx_mode, "%s", tx_is_nds() ? "nds" : tx_is_drm() ? "drm" : MODE_ID(tx_mode_i));
}

static void tx_prepare(int full);
/* reply in the mode the other station uses: once per reception, at its clean VIS, or
 * when a whole picture (started without one) is in; never from a fragment or noise */
static void tx_follow(const live_status *was, const live_status *now)
{
    if (!cfg.tx_follow || tx_active()) return;
    int want = -1;
    if (now->drm_sync) { if (!was->drm_sync) want = NMODEIDS; }
    else if (now->nds_sync) { if (!was->nds_sync) want = NMODEIDS + 1; }     /* NDS-500 */
    else if (now->state == LIVE_RX) {
        if (now->mode && now->vis >= 0 && (was->state != LIVE_RX || was->mode != now->mode))
            for (int i = 0; i < NMODEIDS; i++) if (sstv_mode_at(i) == now->mode) want = i;
    }
    else if (was->state == LIVE_RX && was->vis < 0 && now->mode && now->lines >= sstv_nlines(now->mode)) {
        for (int i = 0; i < NMODEIDS; i++) if (sstv_mode_at(i) == now->mode) want = i;
    }
    if (want < 0 || want == tx_mode_i) return;
    tx_mode_set(want); config_save(); tx_prepare(0);
    char m[80]; snprintf(m, sizeof m, "TX mode: %s, as received", tx_name());
    tx_set_msg(m);
}

/* ================================================================ drawing */

static col_t rgb(unsigned r, unsigned g, unsigned b) { return RGB(r, g, b); }
static void init_palette(void)
{
    if (cfg.light) {
        /* light theme (the header button between the state and Support): for a bright room or daylight */
        c.bg = RGB(238, 241, 245);  c.panel = RGB(255, 255, 255); c.panel2 = RGB(232, 236, 241);
        c.grid = RGB(200, 208, 217); c.text = RGB(31, 35, 40);    c.muted = RGB(87, 96, 106);
        c.green = RGB(26, 127, 55);  c.cyan = RGB(9, 105, 218);   c.blue = RGB(9, 105, 218);
        c.yellow = RGB(154, 103, 0); c.red = RGB(207, 34, 46);    c.black = RGB(1, 4, 9);
        c.accent = RGB(9, 105, 218); c.accent2 = RGB(13, 140, 128); c.tx = RGB(188, 76, 0);
        c.inset = RGB(246, 248, 250); c.hi = RGB(221, 228, 236);
        c.border = RGB(208, 215, 222); c.menu = RGB(255, 255, 255); c.menuline = RGB(190, 198, 207);
        c.hdr0 = RGB(250, 251, 252); c.hdr1 = RGB(236, 240, 244);
        c.btn0 = RGB(246, 248, 250); c.btn1 = RGB(231, 235, 240); c.title = RGB(36, 41, 47);
        c.callbg = RGB(218, 251, 225); c.calltext = RGB(26, 127, 55); c.warnbg = RGB(255, 244, 205);
        c.supbg = RGB(255, 235, 241); c.suptext = RGB(191, 57, 98);
        c.ctrl = c.grid; c.on_accent = c.on_tx = c.on_red = RGB(255, 255, 255);
        return;
    }
    /* dark theme: three blue-grey surface levels; blue = controls, teal = receive, orange = transmit only.
     * Text is at least 5:1 and control outlines 3:1 against the card. */
    c.bg = RGB(11, 15, 20);     c.panel = RGB(18, 24, 33);    c.panel2 = RGB(32, 42, 55);
    c.grid = RGB(46, 59, 77);   c.text = RGB(232, 238, 245);  c.muted = RGB(175, 188, 203);
    c.green = RGB(95, 211, 141); c.cyan = RGB(106, 171, 255); c.blue = RGB(31, 78, 133);
    c.yellow = RGB(242, 196, 90); c.red = RGB(255, 122, 122); c.black = RGB(1, 4, 9);
    c.accent = RGB(106, 171, 255); c.accent2 = RGB(61, 214, 192); c.tx = RGB(255, 159, 90);
    c.inset = RGB(8, 11, 16);   c.hi = RGB(44, 56, 71);
    c.border = RGB(38, 50, 65); c.menu = RGB(24, 32, 43);     c.menuline = RGB(56, 70, 88);
    c.hdr0 = c.hdr1 = RGB(18, 24, 33);
    c.btn0 = c.btn1 = RGB(32, 42, 55); c.title = RGB(232, 238, 245);
    c.callbg = RGB(18, 52, 32); c.calltext = RGB(126, 231, 135); c.warnbg = RGB(56, 46, 16);
    c.supbg = RGB(58, 24, 36); c.suptext = RGB(255, 182, 202);
    c.ctrl = RGB(104, 124, 150); c.on_accent = RGB(7, 18, 31);
    c.on_tx = RGB(28, 14, 4);   c.on_red = RGB(34, 7, 7);
}
/* Drawing goes into ui.c's framebuffer. begin_buf()/end_buf() mark a region that is
 * sent to the window in one piece (no flicker); drawing is clipped to it. */
static int bx0, by0, bw0, bh0, in_buf = 0;
static void fill(int x, int y, int w, int h, col_t v) { if (w > 0 && h > 0) ui_fill(x, y, w, h, v); }
static void begin_buf(int x, int y, int w, int h)
{
    if (w < 1 || h < 1) return;
    bx0 = x; by0 = y; bw0 = w; bh0 = h; in_buf = 1;
    ui_clip(x, y, w, h);
}
static void end_buf(void)
{
    if (!in_buf) return;
    ui_noclip();
    ui_present(bx0, by0, bw0, bh0);
    in_buf = 0;
}
static void flush_ui(void) { ui_flush(); }

/* rounded button; active = accent coloured. The label is centred (or cut with ...) */
/* a small corner mark: this button has more on a right click */
static void menu_mark(int x, int y, int w, int h, int active)
{
    col_t m = !active ? c.muted : cfg.light ? RGB(210, 228, 255) : c.accent;
    for (int j = 0; j < 5; j++) ui_fill_a(x + w - 4 - j, y + h - 8 + j, j + 1, 1, m, 0.9);
}
static void button_label(int x, int y, int w, int h, const char *s, col_t fg)
{
    int tw = ui_text_w(F_REG, s), ty = y + h / 2 + 5;
    if (tw <= w - 12) ui_text(F_REG, x + (w - tw) / 2, ty, s, fg);
    else ui_text_fit(F_REG, x + 6, ty, s, fg, w - 12);
}
/* active = switched on: in the dark theme tinted with an accent outline, in the light one filled */
static void button(int x, int y, int w, int h, const char *s, int active)
{
    int r = cfg.light ? (h >= 30 ? 7 : 6) : (h >= 30 ? 8 : 6);
    col_t fg = c.text;
    if (active && cfg.light) {
        ui_rrect_grad(x, y, w, h + 1, r, RGB(56, 139, 253), RGB(31, 106, 222));
        ui_rrect_line(x, y, w, h + 1, r, RGB(121, 184, 255), 0.55);
        fg = RGB(255, 255, 255);
    } else if (active) {
        ui_rrect(x, y, w, h + 1, r, RGB(20, 46, 80), 1);
        ui_rrect_line(x, y, w, h + 1, r, c.accent, 1);
    } else {
        ui_rrect_grad(x, y, w, h + 1, r, c.btn0, c.btn1);
        ui_rrect_line(x, y, w, h + 1, r, c.ctrl, 1);
        if (cfg.light) ui_fill_a(x + r, y + 1, w - 2 * r, 1, RGB(255, 255, 255), 0.06);     /* top light edge */
    }
    button_label(x, y, w, h, s, fg);
}
/* the main action of a row or a dialog (Log QSO, Apply, Save ...) */
static void button_primary(int x, int y, int w, int h, const char *s)
{
    if (cfg.light) { button(x, y, w, h, s, 1); return; }
    ui_rrect(x, y, w, h + 1, h >= 30 ? 8 : 6, c.accent, 1);
    button_label(x, y, w, h, s, c.on_accent);
}
/* ---- one-line text editing: the caret can be put anywhere in the focused field ---- */
static const char *caret_buf = NULL;     /* the field the caret is in */
static size_t caret = 0;                 /* byte offset in it */
static size_t caret_get(const char *s)
{
    size_t n = strlen(s);
    if (s != caret_buf || caret > n) { caret_buf = s; caret = n; }   /* a new field: at the end */
    return caret;
}
static size_t u8_prev(const char *s, size_t i)
{
    if (!i) return 0;
    i--;
    while (i > 0 && ((unsigned char)s[i] & 0xC0) == 0x80) i--;
    return i;
}
static size_t u8_next(const char *s, size_t i)
{
    if (!s[i]) return i;
    i++;
    while (s[i] && ((unsigned char)s[i] & 0xC0) == 0x80) i++;
    return i;
}
/* width of s[a..b) */
static int sub_w(int font, const char *s, size_t a, size_t b)
{
    char t[512];
    size_t l = b > a ? b - a : 0;
    if (l >= sizeof t) l = sizeof t - 1;
    memcpy(t, s + a, l); t[l] = 0;
    return ui_text_w(font, t);
}
/* first byte shown in a field of inner width w, so that position cur is visible */
static size_t field_start(int font, const char *s, size_t cur, int w)
{
    size_t st = 0;
    while (st < cur && sub_w(font, s, st, cur) > w) st = u8_next(s, st);
    return st;
}
/* the text of a field from x (left edge of the box): the caret where it is when focused,
   otherwise the end of a long text */
static void field_text(int font, int x, int y, int w, int h, const char *s, int focus, col_t col)
{
    size_t cur = focus ? caret_get(s) : strlen(s), st = field_start(font, s, cur, w - 16);
    ui_text_fit(font, x + 7, y + h / 2 + 5, s + st, col, w - 14);
    if (focus) fill(x + 8 + sub_w(font, s, st, cur), y + 6, 1, h - 11, c.accent);
}
/* a click in a field: the caret goes to the nearest character boundary */
static void field_click(int font, int x, int w, const char *s, int mx)
{
    size_t cur = caret_get(s), st = field_start(font, s, cur, w - 16), best = st;
    int bd = 1 << 30;
    for (size_t i = st;; i = u8_next(s, i)) {
        int d = abs(x + 7 + sub_w(font, s, st, i) - mx);
        if (d < bd) { bd = d; best = i; }
        if (!s[i]) break;
    }
    caret_buf = s; caret = best;
}
/* editing keys (arrows, Home, End, BackSpace, Delete) and typed characters, inserted at the
   caret. filt: accepts (and may change) a character, NULL: any printable one.
   Returns 1 if the text changed. */
static int line_edit(char *s, size_t size, KeySym ks, const char *kb, int kl, int (*filt)(char *))
{
    size_t n = strlen(s), cur = caret_get(s);
    switch (ks) {
    case XK_Left: case XK_KP_Left:   caret = u8_prev(s, cur); return 0;
    case XK_Right: case XK_KP_Right: caret = u8_next(s, cur); return 0;
    case XK_Home: case XK_KP_Home:   caret = 0; return 0;
    case XK_End: case XK_KP_End:     caret = n; return 0;
    case XK_BackSpace:
        if (!cur) return 0;
        { size_t p = u8_prev(s, cur); memmove(s + p, s + cur, n - cur + 1); caret = p; }
        return 1;
    case XK_Delete: case XK_KP_Delete:
        if (cur >= n) return 0;
        { size_t q = u8_next(s, cur); memmove(s + cur, s + q, n - q + 1); }
        return 1;
    }
    int chg = 0;
    for (int i = 0; i < kl; i++) {
        char ch = kb[i];
        unsigned char u = (unsigned char)ch;
        if (filt ? !filt(&ch) : !((u >= 32 && u <= 126) || u >= 160)) continue;
        if (n + 1 >= size) break;
        memmove(s + caret + 1, s + caret, n - caret + 1);
        s[caret++] = ch; n++; chg = 1;
    }
    return chg;
}
static int filt_call(char *ch)
{
    if (*ch >= 'a' && *ch <= 'z') *ch = (char)(*ch - 32);
    return (*ch >= 'A' && *ch <= 'Z') || (*ch >= '0' && *ch <= '9') || *ch == '/';
}
static int filt_digit(char *ch) { return *ch >= '0' && *ch <= '9'; }
static int filt_freq(char *ch) { return (*ch >= '0' && *ch <= '9') || *ch == '.'; }
static int filt_ascii(char *ch) { return *ch >= 32 && *ch <= 126; }
static int filt_name(char *ch) { return isalnum((unsigned char)*ch) || *ch == ' ' || *ch == '-' || *ch == '_'; }

/* text input box; a caret when focused */
static void field_box(int x, int y, int w, int h, const char *s, int focus)
{
    if (focus) ui_rrect_line(x - 2, y - 2, w + 5, h + 5, 7, c.accent, 0.35);
    ui_rrect(x, y, w + 1, h + 1, 5, c.inset, 1);
    ui_rrect_line(x, y, w + 1, h + 1, 5, focus ? c.accent : c.ctrl, 1);
    field_text(F_REG, x, y, w, h, s, focus, c.text);
}
/* panel: rounded surface with a title (accent mark + bold label) */
static void panel(int x, int y, int w, int h, const char *title, col_t accent)
{
    fill(x, y, w, h, c.bg);
    int r = cfg.light ? 10 : 12;
    ui_rrect(x, y, w, h, r, c.panel, 1);
    ui_rrect_line(x, y, w, h, r, c.border, 1);
    if (title) {
        ui_rrect(x + 12, y + 9, 3, 13, 1, accent, 1);
        ui_text(F_SMALLB, x + 21, y + 20, title, c.title);
    }
}
/* small rounded label */
static int chip(int x, int y, const char *s, col_t fg, col_t bg)
{
    int w = ui_text_w(F_SMALLB, s) + 14;
    ui_rrect(x, y, w, 18, 9, bg, 1);
    ui_text(F_SMALLB, x + 7, y + 13, s, fg);
    return w;
}
static int hit(int px, int py, int x, int y, int w, int h) { return px >= x && px < x + w && py >= y && py < y + h; }
static const char *short_path(const char *p)        /* $HOME/... -> ~/... */
{
    static char b[2][300]; static int k = 0; k ^= 1;
    const char *h = getenv("HOME"); size_t n = h ? strlen(h) : 0;
    if (n && !strncmp(p, h, n) && (p[n] == '/' || !p[n])) snprintf(b[k], sizeof b[k], "~%.290s", p + n);
    else snprintf(b[k], sizeof b[k], "%.290s", p);
    return b[k];
}

static void put_rgb(const image *img, int x, int y, int dw, int dh) { ui_image(img, x, y, dw, dh); }
/* largest size of img that fits in w x h (integer zoom when it can be) */
static void fit_size(const image *img, int w, int h, int *dw, int *dh)
{
    double s = fmin((double)w / img->w, (double)h / img->h);
    if (s >= 1) s = floor(s);
    *dw = (int)(img->w * s); *dh = (int)(img->h * s);
}

/* ================================================================ layout */

#define LX 12
#define LY 104
#define LPW 664
static int log_bar_y(void) { return height - 41; }   /* the log bar is the bottom row */
static int lp_h(void) { return log_bar_y() - 12 - LY - 40; }       /* picture panel; progress row below */
static int RX0(void) { return LX + LPW + 14; }
static int RW(void) { return width - RX0() - 12; }
#define TUN_Y LY
#define TUN_H (cfg.wf_big ? 220 : 120)        /* Big: a taller waterfall, the panels below move down */
#define TXP_Y (LY + TUN_H + 10)
#define TXP_H 270
#define GAL_Y (TXP_Y + TXP_H + 10)

/* ============================================================== transmit */

static int cmpstr(const void *a, const void *b) { return strcmp((const char *)a, (const char *)b); }
static void tx_scan(void)
{
    static const char *ext[] = { "png", "PNG", "jpg", "JPG", "jpeg", "JPEG", "bmp", "BMP", "ppm", "gif", "GIF" };
    tx_nfiles = 0;
    for (size_t k = 0; k < sizeof ext / sizeof ext[0]; k++) {
        char pat[320]; snprintf(pat, sizeof pat, "%.290s/*.%s", cfg.tx_dir, ext[k]);
        glob_t g; if (glob(pat, 0, NULL, &g) != 0) continue;
        for (size_t i = 0; i < g.gl_pathc && tx_nfiles < 512; i++) snprintf(tx_files[tx_nfiles++], sizeof tx_files[0], "%s", g.gl_pathv[i]);
        globfree(&g);
    }
    qsort(tx_files, (size_t)tx_nfiles, sizeof tx_files[0], cmpstr);
    if (tx_idx >= tx_nfiles) tx_idx = 0;
}

/* built-in test card when the TX folder is empty */
static image *test_card(void)
{
    image *im = image_new(320, 256);
    static const unsigned char bars[8][3] = { {255,255,255},{255,255,0},{0,255,255},{0,255,0},{255,0,255},{255,0,0},{0,0,255},{0,0,0} };
    for (int y = 0; y < 256; y++)
        for (int x = 0; x < 320; x++) {
            unsigned char *p = im->px + ((size_t)y * 320 + x) * 3;
            if (y < 150) memcpy(p, bars[x / 40], 3);
            else if (y < 190) p[0] = p[1] = p[2] = (unsigned char)(x * 255 / 319);
            else { p[0] = 20; p[1] = 40; p[2] = (unsigned char)(80 + y / 2); }
        }
    return im;
}

/* the report for %S %O %K %Q: the picture being viewed (if it has reception data), else
   the last analog picture received */
static int report_get(Report *r)
{
    if (view_img && view_meta[0]) {
        char v[32];
        memset(r, 0, sizeof *r);
        r->snr = img_meta_get(view_meta, "snr", v, sizeof v) ? atof(v) : NAN;
        r->offset = img_meta_get(view_meta, "offset", v, sizeof v) ? atof(v) : NAN;
        r->ppm = img_meta_get(view_meta, "ppm", v, sizeof v) ? atof(v) : NAN;
        if (img_meta_get(view_meta, "sync", v, sizeof v)) r->syncs = atoi(v);
        if (img_meta_get(view_meta, "lines", v, sizeof v)) { char *sl = strchr(v, '/'); r->lines = sl ? atoi(sl + 1) : 0; }
        img_meta_get(view_meta, "call", r->call, sizeof r->call);
        r->valid = 1;
        return 1;
    }
    *r = last_rep;
    return r->valid;
}

static void macros_now(tpl_macros *m)
{
    static char snr[16], off[16], clk[20], rep[80];
    m->my_call = cfg.call; m->his_call = his_call; m->rst = lg_rs;
    m->mhz = atof(lg_freq); m->now = time(NULL);
    Report r;
    snr[0] = off[0] = clk[0] = rep[0] = 0;
    if (report_get(&r)) {
        if (!isnan(r.snr)) snprintf(snr, sizeof snr, "%.0f dB", r.snr > 30 ? 30 : r.snr);
        if (!isnan(r.offset)) snprintf(off, sizeof off, "%+.0f Hz", r.offset);
        if (!isnan(r.ppm)) snprintf(clk, sizeof clk, "%+.0f ppm", r.ppm);
        int o = 0;                                /* compact: it has to fit one line */
        if (!isnan(r.snr)) o += snprintf(rep + o, sizeof rep - o, "SNR %.0fdB  ", r.snr > 30 ? 30 : r.snr);
        if (!isnan(r.offset)) o += snprintf(rep + o, sizeof rep - o, "QRG %+.0fHz  ", r.offset);
        if (!isnan(r.ppm)) o += snprintf(rep + o, sizeof rep - o, "CLK %+.0fppm", r.ppm);
        while (o > 0 && rep[o - 1] == ' ') rep[--o] = 0;
    }
    m->snr = snr; m->offset = off; m->clock = clk; m->report = rep;
}

/* background + template -> the picture that goes out (and the preview) */
static void tx_render(void)
{
    if (!tx_bg) return;
    image *im = image_new(tx_bg->w, tx_bg->h);
    memcpy(im->px, tx_bg->px, (size_t)im->w * im->h * 3);
    tpl_macros m; macros_now(&m);
    tpl_render(&cur_tpl, im, &m);
    if (tx_is_drm()) {
        int len = 0, q = 0;
        free(img_jpeg_fit(im, drm_kbs[cfg.drm_kb] * 1024, &len, &q));
        tx_jpeg_len = len; tx_jpeg_q = q;
    } else if (!tx_is_nds() && sstv_is_bw(tx_mode())) {          /* B/W mode: the preview shows what goes out */
        for (long i = 0; i < (long)im->w * im->h; i++) {
            unsigned char *p = im->px + i * 3;
            unsigned char g = (unsigned char)(0.299 * p[0] + 0.587 * p[1] + 0.114 * p[2] + 0.5);
            p[0] = p[1] = p[2] = g;
        }
    }
    pthread_mutex_lock(&tx_img_mutex); image_free(tx_img); tx_img = im; pthread_mutex_unlock(&tx_img_mutex);
}

/* rebuild the picture that will be sent (file or mode changed) */
static void tx_prepare(int reload)
{
    if (reload) {
        if (cam_mode) { cam_stop(); cam_mode = 0; cam_name[0] = 0; tx_set_msg(""); }   /* back to the files */
        image_free(tx_src); tx_src = NULL;
        if (tx_nfiles > 0) tx_src = img_load(tx_files[tx_idx]);
        if (!tx_src) tx_src = test_card();
    }
    image_free(tx_bg);
    tx_bg = img_fit(tx_src, tx_w(), tx_h());
    if (cfg.tx3d && tx_bg && (tx_is_digital() || !sstv_is_bw(tx_mode()))) {   /* red-cyan 3D from the photo (templates stay in the screen plane) */
        image *a = anaglyph_make(tx_bg, cfg.tx3d);
        if (a) { image_free(tx_bg); tx_bg = a; }
    }
    img_jpeg_444(cfg.tx3d != 0);
    tx_render();
}

/* ---- webcam: the live picture goes into the preview (with the template); Snap keeps one.
   Send while live sends the newest frame. */
static void cam_live(int idx)
{
    if (idx < 0) idx = 0;
    if (idx != cfg.cam) { cfg.cam = idx; config_save(); }
    cam_start(idx); cam_mode = 1; cam_gen = 0; cam_name[0] = 0;
    tx_set_msg("Camera: starting...");
}

static void cam_snap(void)
{
    if (cam_mode != 1) return;
    image *f = cam_frame(&cam_gen);
    if (f) { image_free(tx_src); tx_src = f; }
    cam_stop();
    if (!cam_gen) { cam_mode = 0; tx_prepare(1); tx_set_msg("Camera: no picture yet"); return; }
    cam_mode = 2;
    time_t t = time(NULL); struct tm tm; localtime_r(&t, &tm);
    strftime(cam_when, sizeof cam_when, "%H:%M:%S", &tm);
    tx_prepare(0);
    tx_set_msg("Camera picture kept - Send (F1), Cam (F3): live again");
}

/* called all the time; 1: the TX panel has to be drawn again */
static int cam_poll(void)
{
    if (cam_mode != 1) return 0;
    char nm[200]; int ci = 0, cn = 0, s = cam_state(nm, sizeof nm, &ci, &cn), chg = 0;
    if (s == CAM_ERROR) {
        char m[240]; snprintf(m, sizeof m, "Camera: %s", nm);
        cam_stop(); cam_name[0] = 0;
        if (cam_gen) { cam_mode = 2; snprintf(cam_when, sizeof cam_when, "last"); }   /* keep the last picture */
        else { cam_mode = 0; tx_prepare(1); }
        tx_set_msg(m);
        return 1;
    }
    if (s != CAM_LIVE) return 0;
    if (strcmp(nm, cam_name)) {
        snprintf(cam_name, sizeof cam_name, "%s", nm);
        if (cn > 1) { char m[240]; snprintf(m, sizeof m, "Camera %d of %d - right click on Snap: next camera", ci + 1, cn); tx_set_msg(m); }
        else tx_set_msg("");
        if (ci != cfg.cam) { cfg.cam = ci; config_save(); }
        chg = 1;
    }
    if (tx_active() || edit_mode) return chg;        /* the picture on air / being edited stays */
    image *f = cam_frame(&cam_gen);
    if (f) { image_free(tx_src); tx_src = f; tx_prepare(0); chg = 1; }
    return chg;
}

static const char *tx_device(void)
{
    if (cfg.audio_out[0]) return cfg.audio_out;     /* chosen separately in the audio menu */
    if (audio_device_selected < 0 || !strcmp(audio_devices[audio_device_selected], STDIN_DEV)) return "default";
    return audio_devices[audio_device_selected];   /* same sound card as the input */
}

/* a 1750 Hz tone burst and a short pause in front of x, to open a repeater (Radio window) */
static float *access_tone(float *x, long *n)
{
    if (!cfg.tone1750) return x;
    long tone = (long)cfg.tone1750 * AUDIO_RATE / 1000, lead = tone + AUDIO_RATE / 5;
    float *y = calloc((size_t)(lead + *n), sizeof(float));
    if (!y) return x;                             /* rather send without it */
    for (long i = 0; i < tone; i++) {
        double r = fmin(1.0, fmin(i, tone - 1 - i) / (0.005 * AUDIO_RATE));   /* 5 ms ramps */
        y[i] = (float)(0.5 * r * sin(2 * M_PI * 1750.0 * i / AUDIO_RATE));
    }
    memcpy(y + lead, x, sizeof(float) * (size_t)*n);
    free(x); *n += lead;
    return y;
}
/* Encode the whole picture, then play it with the PTT keyed. Safety as in DigiPan:
 * the PTT is released on normal end, Esc, error, time limit, window close,
 * SIGINT/SIGTERM/SIGHUP and X connection loss; RX is muted while transmitting. */
static void tx_session(void)
{
    atomic_store(&tx_abort, 0);
    atomic_store(&tx_state, 1);
    tx_set_msg("TX: preparing...");
    int kind = tx_kind;
    int nds = tx_is_nds() && kind == 0;
    int drm = !nds && (tx_is_drm() || kind != 0) && kind < 3;
    const sstv_mode *m = tx_mode();
    char mname[32];
    double tune_hz = !tx_is_digital() && sstv_is_narrow(m) ? TUNE_HZ_NARROW : TUNE_HZ;
    if (kind == 3) snprintf(mname, sizeof mname, "tune tone %.0f Hz", tune_hz);
    else if (kind == 4) snprintf(mname, sizeof mname, "level tone %.0f Hz", tune_hz);
    else if (kind == 1) snprintf(mname, sizeof mname, "repeat request");
    else if (kind == 2) snprintf(mname, sizeof mname, "fix (%d segments)", fix_n);
    else if (kind == 5) snprintf(mname, sizeof mname, "NDS-500 repeat request");
    else if (kind == 6) snprintf(mname, sizeof mname, "NDS-500 fix (%d blocks)", nds_fix_n);
    else if (nds) snprintf(mname, sizeof mname, "NDS-500 %s", nds_level_name[cfg.nds_level]);
    else if (drm) snprintf(mname, sizeof mname, "DRM %c %d-QAM", "ABE"[cfg.drm_rob], 4 << (2 * cfg.drm_qam));
    else snprintf(mname, sizeof mname, "%s", m->name);
    image *img = NULL;
    pthread_mutex_lock(&tx_img_mutex);
    if (tx_img) { img = image_new(tx_img->w, tx_img->h); memcpy(img->px, tx_img->px, (size_t)img->w * img->h * 3); }
    pthread_mutex_unlock(&tx_img_mutex);
    if (kind == 0 && (!img || img->w != tx_w() || img->h != tx_h())) {
        image_free(img); tx_set_msg("TX: picture not ready"); atomic_store(&tx_req, 0); atomic_store(&tx_state, 0); return;
    }
    long n = 0;
    float *x = NULL;
    if (kind == 3 || kind == 4) {                 /* steady tone, same level as a picture: ATU, ALC, power */
        n = (long)((kind == 4 ? LVL_TONE_S : TUNE_S) * AUDIO_RATE);
        x = malloc(sizeof(float) * (size_t)n);
        if (x) for (long i = 0; i < n; i++) {
            double r = fmin(1.0, fmin(i, n - 1 - i) / (0.005 * AUDIO_RATE));   /* 5 ms ramps, no clicks */
            x[i] = (float)(0.5 * r * sin(2 * M_PI * tune_hz * i / AUDIO_RATE));
        }
    } else if (nds) {
        int len = 0, type = 0, w, h, nb = 0;
        tx_set_msg("TX: coding the picture...");
        unsigned char *pic = nds_picture(img, NDS_PW, NDS_PH, cfg.nds_kb * 1000, &len, &type, &w, &h);
        nds_file f = { .type = type, .utc = (uint32_t)time(NULL), .data = pic, .len = len };
        snprintf(f.call, sizeof f.call, "%.12s", cfg.call);
        time_t now = time(NULL); struct tm g; gmtime_r(&now, &g);
        char ts[16]; strftime(ts, sizeof ts, "%m%d%H%M%S", &g);
        snprintf(f.name, sizeof f.name, "%.10s.%.4s", ts, nds_type_ext(type));
        for (int i = 0; i < NSENT && pic; i++) {      /* the same picture again: the same file */
            NdsSent *o = &nds_sent[i];
            if (o->data && o->level == cfg.nds_level && o->f.len == len && !strcmp(o->f.call, f.call) && !memcmp(o->data, pic, (size_t)len)) {
                f = o->f; f.data = pic;
            }
        }
        nds_block *b = pic ? nds_file_blocks(&f, cfg.nds_level, -1, &nb) : NULL;
        if (b) x = nds_tx_render(b, nb, AUDIO_RATE, &n);
        if (x) for (long i = 0; i < n; i++) x[i] *= 0.5f;      /* the peaks as high as an analog picture: same drive */
        if (x) {                                      /* remember it for repeat requests */
            int i = 0;
            while (i < NSENT && !(nds_sent[i].data && nds_sent[i].id == b->bi.id && nds_sent[i].level == cfg.nds_level)) i++;
            if (i == NSENT) {
                NdsSent *o = &nds_sent[nds_nsent++ % NSENT];
                free(o->data);
                o->data = pic; pic = NULL;
                o->f = f; o->f.data = o->data;
                o->id = b->bi.id; o->level = cfg.nds_level; o->next = nb;
            }
            nds_fix_idx = -1;                         /* the whole picture goes: requests are answered */
        }
        free(b); free(pic);
    } else if (kind == 5) {                       /* NDS-500: ask for more blocks */
        nds_block b;
        nds_request_build(&nds_ask, &b);
        x = nds_tx_render(&b, 1, AUDIO_RATE, &n);
        if (x) for (long i = 0; i < n; i++) x[i] *= 0.5f;
    } else if (kind == 6) {                       /* NDS-500: fresh parity blocks for those who asked */
        NdsSent *o = &nds_sent[nds_fix_idx];
        int k = nds_data_blocks(o->f.len, o->level);
        if (o->next + nds_fix_n > NDS_MAX_BLOCKS) o->next = k;       /* all used up: from the first one again */
        if (nds_fix_n > NDS_MAX_BLOCKS - k) nds_fix_n = NDS_MAX_BLOCKS - k;
        nds_block *b = nds_parity_blocks(&o->f, o->level, o->next - k, nds_fix_n);
        if (b) x = nds_tx_render(b, nds_fix_n, AUDIO_RATE, &n);
        if (x) { for (long i = 0; i < n; i++) x[i] *= 0.5f; o->next += nds_fix_n; }
        free(b);
    } else if (kind == 1) {                       /* ask for the missing segments */
        drm_params p = tx_drm_params();
        tx_set_msg("TX: coding the repeat request...");
        x = drm_tx_render(&p, (const unsigned char *)tx_bsr_text, tx_bsr_len, "bsr.bin", NULL, 0, AUDIO_RATE, &n, NULL);
    } else if (kind == 2) {                       /* resend what another station asked for */
        DrmSent *d = &drm_sent[fix_idx];
        tx_set_msg("TX: coding the missing segments...");
        x = drm_tx_render(&d->p, d->data, d->len, d->name, fix_list, fix_n, AUDIO_RATE, &n, NULL);
    } else if (drm) {
        int len = 0, q = 0;
        unsigned char *jpg = img_jpeg_fit(img, drm_kbs[cfg.drm_kb] * 1024, &len, &q);
        char fname[64], call[16]; time_t now = time(NULL); struct tm g; gmtime_r(&now, &g);
        snprintf(call, sizeof call, "%.12s", cfg.call[0] ? cfg.call : "SSTV");
        for (char *p = call; *p; p++) if (*p == '/' || *p == ' ') *p = '-';
        char ts[24]; strftime(ts, sizeof ts, "%Y%m%d%H%M%S", &g);
        snprintf(fname, sizeof fname, "%s-%s.jpg", ts, call);
        if (jpg && cfg.drm_rs) {                  /* Reed-Solomon protected: name.rsN */
            long ol = 0;
            unsigned char *enc = rs_file_encode(jpg, len, "jpg", cfg.drm_rs, &ol);
            free(jpg); jpg = enc; len = (int)ol;
            snprintf(fname, sizeof fname, "%s-%s.rs%d", ts, call, cfg.drm_rs);
        }
        drm_params p = tx_drm_params();
        tx_set_msg("TX: coding the digital signal...");
        if (jpg) x = drm_tx_render(&p, jpg, len, fname, NULL, 0, AUDIO_RATE, &n, NULL);
        if (jpg && x) {                           /* remember it for repeat requests */
            DrmSent *d = &drm_sent[drm_nsent % NSENT];
            free(d->data);
            d->data = jpg; jpg = NULL; d->len = len; d->p = p;
            snprintf(d->name, sizeof d->name, "%s", fname);
            d->tid = mot_transport_id(fname);
            drm_nsent++;
        }
        free(jpg);
    } else {
        sstv_tx_opts o; sstv_tx_defaults(&o);
        o.fs = AUDIO_RATE; o.lead_ms = 50; o.tail_ms = 150;
        x = sstv_encode(m, img, &o, &n);
        if (x && cfg.fskid && cfg.call[0]) {      /* our callsign as FSK ID after the picture */
            long nf;
            /* narrow modes: 1900 Hz instead of 1500 Hz before it, the signal stays in 500 Hz (as MMSSTV) */
            float *fid = fskid_tx_ex(cfg.call, AUDIO_RATE, sstv_is_narrow(m) ? 1900.0 : 1500.0, &nf);
            float *x2 = fid ? realloc(x, sizeof(float) * (n + nf)) : NULL;
            if (x2) { x = x2; memcpy(x + n, fid, sizeof(float) * nf); n += nf; }
            free(fid);
        }
    }
    image_free(img);
    if (kind == 6) nds_fix_idx = -1;
    if (kind == 2) fix_idx = -1;                  /* answered */
    if (!x) { tx_set_msg("TX: cannot code the picture"); atomic_store(&tx_req, 0); atomic_store(&tx_state, 0); return; }
    if (kind != 3 && kind != 4) x = access_tone(x, &n);      /* not before a tune or level tone */
    x = clock_fix(x, &n);
    atomic_store(&tx_total, n); atomic_store(&tx_done, 0);
    char err[128] = "";
    audio_out *ao = audio_out_open(tx_device(), tx_wav, AUDIO_RATE, err, sizeof err);
    if (!ao) { tx_set_msg(err); free(x); atomic_store(&tx_req, 0); atomic_store(&tx_state, 0); return; }
    rx_mute(lv, 1);
    tx_set_msg("TX: PTT on");
    if (rig_ptt(1) != 0) {
        tx_set_msg("TX: PTT FAILED - check the Radio setup (CAT / serial port)");
        rig_ptt(0);
        audio_out_close(ao, 0); free(x);
        rx_mute(lv, 0);
        atomic_store(&tx_req, 0); atomic_store(&tx_state, 0);
        return;
    }
    msleep_ms(150);                               /* let the relay / PA settle before the audio */
    atomic_store(&tx_state, 2);
    char m1[96]; snprintf(m1, sizeof m1, "TX: sending %s", mname); tx_set_msg(m1);
    double t0 = mono_now(), limit = (double)n / AUDIO_RATE + TX_LIMIT_EXTRA;
    int error = 0, stopped = 0;
    float g = (float)pow(10.0, cfg.tx_db / 20.0), blk[1024];   /* TX level (the wizard sets it) */
    for (long off = 0; off < n; off += 1024) {
        if (atomic_load(&tx_abort)) { tx_set_msg(kind == 3 ? "TX: tune tone stopped" : kind == 4 ? "TX: level tone stopped" : "TX: aborted"); stopped = 1; break; }
        if (mono_now() - t0 > limit) { tx_set_msg("TX: time limit reached"); stopped = 1; break; }
        int k = n - off < 1024 ? (int)(n - off) : 1024;
        if (kind == 4) g = (float)pow(10.0, atomic_load(&lvl_gain_cdb) / 2000.0);
        for (int i = 0; i < k; i++) { float v = x[off + i] * g; blk[i] = v > 1.0f ? 1.0f : v < -1.0f ? -1.0f : v; }
        if (audio_out_write(ao, blk, k) != 0) { tx_set_msg("TX: audio error"); error = 1; break; }
        if (kind == 4 && tx_wav[0]) msleep_ms(1000 * k / AUDIO_RATE);   /* -x test: a WAV file takes it at once */
        atomic_store(&tx_done, off + k);
    }
    atomic_store(&tx_state, 3);
    audio_out_close(ao, !error && !stopped);
    free(x);
    int ok = 0;
    for (int k = 0; k < 6 && !ok; k++) { if (rig_ptt(0) == 0) ok = 1; else msleep_ms(200); }
    if (!ok) tx_set_msg("TX: PTT OFF FAILED - CHECK THE RADIO!");
    else if (kind == 3) tx_set_msg(stopped ? "TX: tune tone stopped" : "TX: tune tone end - right click on Tune: TX level wizard");
    else if (kind == 4) tx_set_msg(stopped ? "TX: level tone stopped" : "TX: level tone end");
    else if (!error && !stopped) {
        snprintf(m1, sizeof m1, "TX: %s sent%s", mname, tx_wav[0] ? " (to WAV file)" : "");
        tx_set_msg(m1);
        snprintf(last_mode_name, sizeof last_mode_name, "%.31s", mname);
    }
    msleep_ms(300);                               /* receiver recovery before decoding again */
    rx_mute(lv, 0);
    atomic_store(&tx_req, 0);
    atomic_store(&tx_state, 0);
}
static void *tx_worker(void *unused)
{
    (void)unused;
    while (atomic_load(&tx_running)) { if (atomic_load(&tx_req)) tx_session(); else msleep_ms(20); }
    return NULL;
}
static void tx_toggle(void)
{
    if (tx_active()) atomic_store(&tx_abort, 1);          /* a picture cannot be finished early: abort */
    else {
        if (cam_mode == 1) { cam_snap(); if (cam_mode != 2) return; }   /* live camera: this frame goes */
        tx_render(); tx_set_msg(""); tx_kind = 0; atomic_store(&tx_req, 1);   /* fresh macros (%T ...) */
    }
}
static void tx_shutdown(void)
{
    atomic_store(&tx_abort, 1); atomic_store(&tx_req, 0);
    atomic_store(&tx_running, 0);
    pthread_join(tx_thread, NULL);
    rig_shutdown();                                       /* PTT off, rigctld stopped */
}
static void draw(void);
static int quit_dlg = 0;                           /* "Quit SSTV Next?" is on screen */
static void on_signal(int sig) { (void)sig; quit_sig = 1; }
#ifdef _WIN32
static void win_setup_home(void)
{
    const char *u = getenv("USERPROFILE");     /* always: a HOME from MSYS/Cygwin/Wine may be a Unix path */
    if (!(u && *u) && getenv("HOME") && *getenv("HOME")) return;
    char h[400];
    snprintf(h, sizeof h, "%s", u && *u ? u : "C:/SSTVNext");
    for (char *p = h; *p; p++) if (*p == '\\') *p = '/';
    _putenv_s("HOME", h);
}
#endif
/* open a web page in the default browser, without waiting for it */
static void open_url(const char *url)
{
#ifdef _WIN32
    ShellExecuteA(NULL, "open", url, NULL, NULL, SW_SHOWNORMAL);
#else
    pid_t pid = fork();
    if (pid == 0) {                      /* double fork: the browser is not our child, no zombie */
        if (fork() == 0) {
            setsid();
            execlp("xdg-open", "xdg-open", url, (char *)NULL);
            _exit(127);
        }
        _exit(0);
    }
    if (pid > 0) waitpid(pid, NULL, 0);
#endif
}

static int on_x_io_error(Display *d) { (void)d; rig_ptt(0); _exit(1); }   /* never leave the radio keyed */

/* ================================================================ receive */

static atomic_int wav_fast;            /* a WAV file is fed as fast as the receiver takes it */

static void on_audio(const float *x, int n, void *u)
{
    (void)u;
    if (atomic_load(&wav_fast))           /* (the feeding thread waits, never the sound card) */
        for (int k = 0; k < 2000 && live_backlog(lv) > AUDIO_RATE / 2; k++) msleep_ms(1);
    live_push(lv, x, n);
    pthread_mutex_lock(&spec_mutex);
    for (int i = 0; i < n; i++) spec_ring[(spec_wr + (unsigned long)i) & (SPEC_RING - 1)] = x[i];
    spec_wr += (unsigned long)n;
    pthread_mutex_unlock(&spec_mutex);
}

static unsigned stdin_rate;                        /* --stdin RATE: audio from standard input (SDR) */
/* the capture devices, plus standard input when the program was started with --stdin */
static void list_inputs(void)
{
    audio_device_count = audio_list(audio_devices, 29);
    if (stdin_rate) snprintf(audio_devices[audio_device_count++], sizeof audio_devices[0], "%s", STDIN_DEV);
}

static void audio_select(int idx)
{
    audio_device_selected = idx;
    if (!strcmp(audio_devices[idx], STDIN_DEV)) {    /* not saved: only for this run */
        audio_start_stdin(stdin_rate, AUDIO_RATE, on_audio, NULL, audio_status, sizeof audio_status);
        live_reset(lv);
        return;
    }
    /* the choice is kept even if the device cannot be opened now (busy, unplugged):
       the status says why, and the next start tries it again */
    audio_start(audio_devices[idx], AUDIO_RATE, on_audio, NULL, audio_status, sizeof audio_status);
    snprintf(cfg.audio, sizeof cfg.audio, "%s", audio_devices[idx]);
    config_save();
    live_reset(lv);
}

static void apply_rx_force(void)
{
    live_set_force(lv, rx_force < 0 ? NULL : sstv_mode_at(rx_force));
    snprintf(cfg.rx_mode, sizeof cfg.rx_mode, "%s", rx_force < 0 ? "auto" : MODE_ID(rx_force));
}

static void gal_add(const char *path, int front)
{
    image *full = img_load(path);
    if (!full) return;
    image *th = img_fit(full, TW, TH);
    image_free(full);
    GalItem *g = NULL;
    for (int i = 0; i < ngal && !g; i++)          /* the same file again (updated): in place, */
        if (!strcmp(gal[i].path, path)) {           /* a combined picture that got better: to the front */
            image_free(gal[i].thumb);
            if (front && strstr(path, "_combined.png")) {
                memmove(&gal[i], &gal[i + 1], (size_t)(ngal - i - 1) * sizeof gal[0]);
                ngal--;
                break;
            }
            g = &gal[i];
        }
    if (!g) {
        if (ngal == NGAL) { image_free(gal[NGAL - 1].thumb); ngal--; }
        if (front) { memmove(&gal[1], &gal[0], (size_t)ngal * sizeof gal[0]); }
        g = &gal[front ? 0 : ngal];
        ngal++;
    }
    snprintf(g->path, sizeof g->path, "%s", path);
    g->thumb = th;
    g->snr[0] = 0;
    char meta[2048], v[16];
    if (img_png_meta(path, meta, sizeof meta)) {
        if (img_meta_get(meta, "combined", v, sizeof v)) snprintf(g->snr, sizeof g->snr, "%dx", atoi(v));   /* copies combined */
        else if (img_meta_get(meta, "snr", v, sizeof v)) snprintf(g->snr, sizeof g->snr, "%.0f dB", atof(v) > 30 ? 30 : atof(v));
    }
}
static void gal_load_dir(void)
{
    char pat[320]; snprintf(pat, sizeof pat, "%.300s/*.png", cfg.rx_dir);
    glob_t g; if (glob(pat, 0, NULL, &g) != 0) return;
    for (size_t i = g.gl_pathc; i-- > 0 && ngal < NGAL;) gal_add(g.gl_pathv[i], 0);   /* newest first */
    globfree(&g);
}

/* radix-2 FFT of the newest FFT_N samples -> spec_db */
static void update_spectrum(void)
{
    static double re[FFT_N], im[FFT_N];
    pthread_mutex_lock(&spec_mutex);
    unsigned long wr = spec_wr; int have = wr >= FFT_N;
    if (have) for (unsigned i = 0; i < FFT_N; i++) re[i] = spec_ring[(wr - FFT_N + i) & (SPEC_RING - 1)];
    pthread_mutex_unlock(&spec_mutex);
    if (!have) { for (int k = 0; k <= FFT_N / 2; k++) spec_db[k] = -100; return; }
    for (int i = 0; i < FFT_N; i++) { re[i] *= 0.5 - 0.5 * cos(2.0 * M_PI * i / (FFT_N - 1)); im[i] = 0; }
    unsigned j = 0;
    for (unsigned i = 1; i < FFT_N; i++) {
        unsigned bit = FFT_N >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) { double t = re[i]; re[i] = re[j]; re[j] = t; t = im[i]; im[i] = im[j]; im[j] = t; }
    }
    for (unsigned len = 2; len <= FFT_N; len <<= 1) {
        double a = -2.0 * M_PI / len, wr0 = cos(a), wi0 = sin(a);
        for (unsigned base = 0; base < FFT_N; base += len) {
            double wre = 1, wim = 0; unsigned half = len >> 1;
            for (unsigned k = 0; k < half; k++) {
                unsigned p = base + k, q = p + half;
                double tr = wre * re[q] - wim * im[q], ti = wre * im[q] + wim * re[q];
                re[q] = re[p] - tr; im[q] = im[p] - ti; re[p] += tr; im[p] += ti;
                double nw = wre * wr0 - wim * wi0; wim = wre * wi0 + wim * wr0; wre = nw;
            }
        }
    }
    for (int k = 0; k <= FFT_N / 2; k++) {
        double v = 20 * log10(hypot(re[k], im[k]) / (FFT_N * 0.25) + 1e-7);
        spec_db[k] = spec_db[k] <= -99.9 ? v : spec_db[k] * 0.5 + v * 0.5;   /* light smoothing */
    }
}

/* ============================================================ UI panels */

static void draw_editor_canvas(void);
static void draw_editor_tools(void);

/* filled triangle pointing right (play icon) */
static void tri_right(int x, int y, int h, col_t c)
{
    for (int i = 0; i < h; i++) { int w = (i < h / 2 ? i : h - 1 - i) * 2 / 2 + 1; fill(x, y + i, w, 1, c); }
}

static void draw_picture(void)
{
    if (edit_mode) { draw_editor_canvas(); return; }
    int ph = lp_h();
    begin_buf(LX, LY, LPW, ph);
    fill(LX, LY, LPW, ph, c.bg);
    ui_rrect(LX, LY, LPW, ph, 10, c.inset, 1);
    ui_rrect_line(LX, LY, LPW, ph, 10, c.border, 1);
    const image *im = view_img ? view_img : rx_img;
    if (im) {
        int dw, dh; fit_size(im, LPW - 8, ph - 8, &dw, &dh);
        int px = LX + (LPW - dw) / 2, py = LY + (ph - dh) / 2;
        ui_shadow(px, py, dw, dh, 4, 14, 0.45);
        put_rgb(im, px, py, dw, dh);
        ui_rrect_line(px - 1, py - 1, dw + 2, dh + 2, 3, RGB(255, 255, 255), 0.08);
    } else {
        /* empty state: a stylised picture icon and what the receiver is doing */
        int cx = LX + LPW / 2, cy = LY + ph / 2 - 30;
        if (ph >= 380) {                                 /* room for it: the HG0MV logo */
            cy += 20;
            ui_rgba(logo_big, LOGO_BIG_W, LOGO_BIG_H, cx - LOGO_BIG_W / 2, cy + 40 - LOGO_BIG_H);
        } else {
            ui_rrect(cx - 46, cy - 34, 92, 68, 10, c.panel2, 1);
            ui_rrect_line(cx - 46, cy - 34, 92, 68, 10, c.grid, 1);
            static const col_t bars[3] = { 0xE5534B, 0x57AB5A, 0x539BF5 };
            for (int i = 0; i < 3; i++) ui_rrect(cx - 30, cy - 18 + i * 13, 60, 7, 3, bars[i], 0.85);
        }
        int na = !audio_ok();
        int off = !na && !atomic_load(&rx_on);
        const char *m1 = na ? "No audio input selected" : off ? "Receiver off" : "Waiting for an SSTV picture";
        ui_text(F_TITLE, cx - ui_text_w(F_TITLE, m1) / 2, cy + 66, m1, na ? c.yellow : c.text);
        char m2[96];
        if (na) snprintf(m2, sizeof m2, "Click \"Choose audio input\" above and pick the sound card of your radio");
        else if (off) snprintf(m2, sizeof m2, "Nothing is received or saved - click \"RX off\" above to listen again");
        else snprintf(m2, sizeof m2, "Automatic detection - all %d analog modes, digital SSTV (HamDRM) and NDS-500", sstv_mode_count());
        ui_text(F_SMALL, cx - ui_text_w(F_SMALL, m2) / 2, cy + 88, m2, c.muted);
    }
    /* badges in the top margin */
    if (view_img) {
        int w = chip(LX + 12, LY + 10, "VIEW", c.on_accent, c.accent);
        ui_text_fit(F_SMALL, LX + 20 + w, LY + 23, view_name, c.muted, LPW - w - 40);
    } else if (rx_st.state == LIVE_RX && rx_st.mode) {
        ui_rrect(LX + 12, LY + 10, 58, 18, 9, RGB(110, 22, 22), 1);
        ui_circle(LX + 23, LY + 19, 4, c.red, 1);
        ui_text(F_SMALLB, LX + 32, LY + 23, "LIVE", RGB(255, 205, 205));
        chip(LX + 76, LY + 10, rx_st.mode->name, c.text, c.panel2);
    } else if (rx_st.drm_sync) {
        ui_rrect(LX + 12, LY + 10, 74, 18, 9, RGB(20, 70, 110), 1);
        ui_circle(LX + 23, LY + 19, 4, c.accent, 1);
        ui_text(F_SMALLB, LX + 32, LY + 23, "DIGITAL", RGB(200, 230, 255));
        int w = chip(LX + 92, LY + 10, rx_st.drm_info, c.text, c.panel2);
        if (rx_st.drm_call[0]) chip(LX + 100 + w, LY + 10, rx_st.drm_call, c.accent2, c.panel2);
    } else if (rx_st.nds_sync) {
        char t[40];
        ui_rrect(LX + 12, LY + 10, 74, 18, 9, RGB(20, 70, 110), 1);
        ui_circle(LX + 23, LY + 19, 4, c.accent, 1);
        ui_text(F_SMALLB, LX + 32, LY + 23, "DIGITAL", RGB(200, 230, 255));
        snprintf(t, sizeof t, "NDS-500 %s", nds_level_name[rx_st.nds_level % 3]);
        int w = chip(LX + 92, LY + 10, t, c.text, c.panel2);
        if (rx_st.nds_call[0]) chip(LX + 100 + w, LY + 10, rx_st.nds_call, c.accent2, c.panel2);
    } else if (rx_st.mode && im) {
        int w = chip(LX + 12, LY + 10, rx_st.mode->name, c.muted, c.panel2);
        if (rx_st.combined) {
            char t[48]; snprintf(t, sizeof t, "COMBINED FROM %d RECEPTIONS", rx_st.combined);
            chip(LX + 20 + w, LY + 10, t, c.on_accent, c.accent);
        }
    }
    end_buf();
}

/* the "Ask repeat" button of an incomplete NDS-500 picture is on the status line */
static int nds_ask_shown(void)
{
    const live_status *s = &rx_st;
    return s->nds_can_ask && !s->drm_sync && s->state != LIVE_RX && !s->mode && !view_img && !edit_mode && !tx_active();
}

/* "label value" pairs in one line */
static int kv(int x, int y, const char *k, const char *v, col_t vc)
{
    int w = ui_text(F_SMALL, x, y, k, c.muted);
    w += 5 + ui_text(F_SMALLB, x + w + 5, y, v, vc);
    return w + 16;
}

static int reply_shown;      /* the Reply button is on the live status line (Ask repeat has the same place) */
static void draw_rx_status(void)
{
    reply_shown = 0;
    int y = LY + lp_h() + 4;
    begin_buf(LX, y, LPW, 36);
    fill(LX, y, LPW, 36, c.bg);
    if (edit_mode) {
        char t[200];
        snprintf(t, sizeof t, "Editing template \"%s\" on %s", cur_tpl.name, tx_name());
        ui_text(F_BOLD, LX + 4, y + 14, t, c.cyan);
        if (rx_st.state == LIVE_RX) snprintf(t, sizeof t, "Receiving in the background: %s  %d/%d lines", rx_st.mode->name, rx_st.lines, rx_st.lines_total);
        else snprintf(t, sizeof t, "Click: select    drag: move    corner: resize    Del: delete    arrows: nudge    Esc: done");
        ui_text(F_SMALL, LX + 4, y + 31, t, rx_st.state == LIVE_RX ? c.accent2 : c.muted);
    } else if (view_img) {
        if (view_meta[0]) {             /* reception data stored with the picture */
            char v[64], t[40];
            int x = LX + 2, ty = y + 22;
            if (img_meta_get(view_meta, "mode", v, sizeof v)) {   /* the mode and when it came */
                if (!strcmp(v, "nds")) snprintf(v, sizeof v, "NDS-500");
                else for (int i = 0; i < NMODEIDS; i++) if (!strcmp(MODE_ID(i), v)) { snprintf(v, sizeof v, "%s", sstv_mode_at(i)->name); break; }
                x += kv(x, ty, "", v, c.cyan) - 5;
            }
            if (img_meta_get(view_meta, "utc", v, sizeof v) && strlen(v) >= 16) {   /* 2026-12-13T17:42:05Z */
                static const char *mon[12] = {"Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec"};
                int mo = atoi(v + 5);
                snprintf(t, sizeof t, "%s %d %.5sZ", mo >= 1 && mo <= 12 ? mon[mo - 1] : "", atoi(v + 8), v + 11);
                x += ui_text(F_SMALLB, x, ty, t, c.text) + 16;
            }
            if (img_meta_get(view_meta, "call", v, sizeof v)) x += kv(x, ty, "from", v, c.accent2);
            if (img_meta_get(view_meta, "snr", v, sizeof v)) { double d = atof(v); snprintf(t, sizeof t, "%.0f dB", d > 30 ? 30 : d); x += kv(x, ty, "SNR", t, d < 5 ? c.yellow : c.text); }
            if (img_meta_get(view_meta, "offset", v, sizeof v)) { snprintf(t, sizeof t, "%+.0f Hz", atof(v)); x += kv(x, ty, "offset", t, fabs(atof(v)) > 50 ? c.yellow : c.text); }
            if (x < LX + LPW - 300 && img_meta_get(view_meta, "ppm", v, sizeof v)) { snprintf(t, sizeof t, "%+.0f ppm", atof(v)); x += kv(x, ty, "clock", t, c.text); }
            if (x < LX + LPW - 290 && img_meta_get(view_meta, "lines", v, sizeof v)) x += kv(x, ty, "lines", v, c.text);
            if (img_meta_get(view_meta, "combined", v, sizeof v)) x += kv(x, ty, "combined", v, c.accent);
        } else ui_text(F_SMALL, LX + 4, y + 22, "Saved picture - receiving goes on in the background", c.muted);
        if (!tx_active()) button(LX + LPW - 170, y + 4, 82, 28, "Reply", 0);
        button_primary(LX + LPW - 80, y + 4, 80, 28, "Live");
    } else {
        const live_status *s = &rx_st;
        int H = s->lines_total;
        double fr = H ? (double)s->lines / H : 0;
        ui_rrect(LX, y + 1, LPW, 7, 3, c.panel2, 1);
        if (s->mode && fr > 0) {
            int fw = (int)(LPW * fr); if (fw < 7) fw = 7;
            if (s->state == LIVE_RX) ui_rrect_grad(LX, y + 1, fw, 7, 3, cfg.light ? RGB(64, 224, 180) : c.accent2, cfg.light ? RGB(35, 170, 140) : c.accent2);
            else ui_rrect(LX, y + 1, fw, 7, 3, RGB(56, 110, 170), 1);
        }
        char v[64];
        int x = LX + 2, ty = y + 28;
        if (s->state != LIVE_RX && (s->drm_sync || (s->drm_total > 0 && s->drm_have > 0 && !s->nds_k))) {
            /* digital picture: progress in segments */
            double f2 = s->drm_total ? (double)s->drm_have / s->drm_total : 0;
            if (f2 > 0) {
                int fw = (int)(LPW * f2); if (fw < 7) fw = 7;
                if (s->drm_sync) ui_rrect_grad(LX, y + 1, fw, 7, 3, RGB(83, 155, 245), RGB(50, 110, 200));
                else ui_rrect(LX, y + 1, fw, 7, 3, RGB(56, 110, 170), 1);
            }
            x += ui_text(F_BOLD, x, ty, "DRM", s->drm_sync ? c.accent : c.text) + 14;
            if (s->drm_sync) {
                if (s->drm_call[0]) x += kv(x, ty, "from", s->drm_call, c.accent2);
                snprintf(v, sizeof v, "%.0f dB", s->drm_snr);      x += kv(x, ty, "SNR", v, s->drm_snr < 8 ? c.yellow : c.text);
                snprintf(v, sizeof v, "%+.0f Hz", s->drm_foff);    x += kv(x, ty, "offset", v, c.text);
            }
            if (s->drm_total) snprintf(v, sizeof v, "%d / %d", s->drm_have, s->drm_total);
            else snprintf(v, sizeof v, "%d", s->drm_have);
            x += kv(x, ty, "segments", v, c.text);
            int bw2 = s->drm_can_bsr && !tx_active() ? 112 : 0;
            if (s->drm_name[0]) ui_text_fit(F_SMALL, x, ty, s->drm_name, c.muted, LX + LPW - x - 8 - bw2);
            if (bw2) button_primary(LX + LPW - bw2, y + 10, bw2, 26, "Ask repeat");
        } else if (s->state != LIVE_RX && (s->nds_sync || (s->nds_k > 0 && !s->mode))) {
            /* narrow digital: progress in blocks */
            if (s->nds_have > 0) {
                int fw = LPW * s->nds_have / s->nds_k; if (fw < 7) fw = 7;
                if (s->nds_sync) ui_rrect_grad(LX, y + 1, fw, 7, 3, RGB(83, 155, 245), RGB(50, 110, 200));
                else ui_rrect(LX, y + 1, fw, 7, 3, RGB(56, 110, 170), 1);
            }
            snprintf(v, sizeof v, "NDS-500 %s", nds_level_name[s->nds_level % 3]);
            x += ui_text(F_BOLD, x, ty, v, s->nds_sync ? c.accent : c.text) + 14;
            if (s->nds_call[0]) x += kv(x, ty, "from", s->nds_call, c.accent2);
            snprintf(v, sizeof v, "%d / %d", s->nds_have, s->nds_k);  x += kv(x, ty, "blocks", v, c.text);
            snprintf(v, sizeof v, "%+.0f dB", s->nds_snr);            x += kv(x, ty, "SNR", v, s->nds_snr < (s->nds_level == 2 ? 7 : 1) ? c.yellow : c.text);
            snprintf(v, sizeof v, "%+.0f Hz", fabs(s->nds_foff) < 0.5 ? 0.0 : s->nds_foff);   x += kv(x, ty, "offset", v, c.text);
            if (s->nds_bad) { snprintf(v, sizeof v, "%d", s->nds_bad); x += kv(x, ty, "lost", v, c.yellow); }
            const char *w = s->nds_done ? "complete" : s->nds_sync ? "" : "incomplete";
            int ww = ui_text_w(F_SMALL, w);
            if (nds_ask_shown()) button_primary(LX + LPW - 112, y + 10, 112, 26, "Ask repeat");
            else if (x < LX + LPW - ww - 4) ui_text(F_SMALL, LX + LPW - ww - 4, ty, w, s->nds_done ? c.accent2 : c.muted);
        } else if (s->state == LIVE_RX || s->mode) {
            x += ui_text(F_BOLD, x, ty, s->mode->name, s->state == LIVE_RX ? c.accent2 : c.text) + 14;
            snprintf(v, sizeof v, "%d / %d", s->lines, H);           x += kv(x, ty, "lines", v, c.text);
            if (s->state == LIVE_RX) { snprintf(v, sizeof v, "%d", s->syncs); x += kv(x, ty, "sync", v, c.text); }
            if (!isnan(s->snr)) { snprintf(v, sizeof v, "%.0f dB", s->snr > 30 ? 30 : s->snr); x += kv(x, ty, "SNR", v, s->snr < 5 ? c.yellow : c.text); }
            {   /* the sender's clock: ours taken off when known */
                double own = own_clock();
                snprintf(v, sizeof v, "%+.0f ppm", isnan(own) ? s->clock_ppm : s->clock_ppm - own);
                x += kv(x, ty, isnan(own) ? "slant" : "clock", v, c.text);
            }
            snprintf(v, sizeof v, "%+.0f Hz", s->offset);              x += kv(x, ty, "offset", v, fabs(s->offset) > 50 ? c.yellow : c.text);
            if (s->state != LIVE_RX && ngal > 0 && !tx_active() && x < LX + LPW - 86) { button(LX + LPW - 82, y + 10, 82, 26, "Reply", 0); reply_shown = 1; }
            else if (s->state != LIVE_RX && x < LX + LPW - ui_text_w(F_SMALL, "last picture") - 4) ui_text(F_SMALL, LX + LPW - ui_text_w(F_SMALL, "last picture") - 4, ty, "last picture", c.muted);
        } else {
            int na = !audio_ok();
            ui_circle(x + 5, ty - 4, 4, na ? c.yellow : c.accent2, 0.9);
            ui_text(F_SMALL, x + 16, ty, na ? "Idle - no audio input" : !atomic_load(&rx_on) ? "Receiver off" : "Idle - listening on all modes", c.muted);
        }
    }
    end_buf();
}

/* spectrum 1000..2600 Hz with the SSTV tone markers: tune the 1900 Hz leader onto its line.
 * Everything is shown relative to the noise floor (the radio's AGC moves the absolute
 * level), as a curve on top and a scrolling waterfall below, so a VIS header or a
 * picture shows up as clear bright lines over the noise. */
static col_t wf_col(double d)
{
    static const struct { double d; int r, g, b; } st[] = {
        { 0, 13, 20, 36 }, { 8, 22, 44, 96 }, { 15, 30, 120, 200 }, { 22, 60, 210, 220 },
        { 28, 245, 212, 66 }, { 35, 255, 255, 255 } };
    if (d <= 0) return RGB(st[0].r, st[0].g, st[0].b);
    for (int i = 1; i < 6; i++)
        if (d < st[i].d) {
            double t = (d - st[i - 1].d) / (st[i].d - st[i - 1].d);
            return RGB((int)(st[i - 1].r + t * (st[i].r - st[i - 1].r)), (int)(st[i - 1].g + t * (st[i].g - st[i - 1].g)),
                       (int)(st[i - 1].b + t * (st[i].b - st[i - 1].b)));
        }
    return RGB(255, 255, 255);
}
static int cmp_dbl(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }

/* waterfall controls (title row of TUNING) and the big waterfall in the picture area */
static const char *const wf_speed_name[3] = { "Slow", "Normal", "Fast" };
static const double wf_speed_dt[3] = { 0.16, 0.08, 0.04 };
static const double wf_range_db[3] = { 24, 36, 48 };
static int wf_ctl_x[3], wf_ctl_w[3];              /* speed, range, big */
static double wf_noise = 1;                       /* noise floor in dB; 1: not measured yet */
/* dB above the noise across f0..f1 at n columns */
static void wf_rel(double *rel, int n, int have, double *pk, double *pkf)
{
    const double f0 = 1000, f1 = 2600;
    for (int i = 0; i < n; i++) {
        double f = f0 + (f1 - f0) * i / n, bin = f * FFT_N / AUDIO_RATE;
        int b = (int)bin; double fr = bin - b;
        rel[i] = have ? spec_db[b] * (1 - fr) + spec_db[b + 1] * fr - wf_noise : -50;
        if (pk && rel[i] > *pk) { *pk = rel[i]; *pkf = f; }
    }
}
/* scroll one new row into a waterfall picture */
static void wf_row(image *im, const double *rel, int live)
{
    double k = 36.0 / wf_range_db[cfg.wf_range];
    memmove(im->px + (size_t)im->w * 3, im->px, (size_t)im->w * (im->h - 1) * 3);
    for (int i = 0; i < im->w; i++) {
        col_t cc = wf_col(rel[i] * k);
        im->px[i * 3] = cc >> 16; im->px[i * 3 + 1] = (cc >> 8) & 255; im->px[i * 3 + 2] = cc & 255;
    }
    if (live)                                     /* a picture is being received: mark the left edge */
        for (int i = 0; i < 4 && i < im->w; i++) { im->px[i * 3] = 64; im->px[i * 3 + 1] = 224; im->px[i * 3 + 2] = 180; }
}

static void draw_tuning(void)
{
    if (edit_mode) return;                        /* the editor's tools are there */
    int x = RX0(), y = TUN_Y, w = RW(), h = TUN_H;
    begin_buf(x, y, w, h);
    panel(x, y, w, h, "TUNING", c.accent2);
    int px = x + 10, pw = w - 20, py = y + 28, phh = h - 50;
    ui_rrect(px, py, pw, phh, 6, c.inset, 1);
    const double f0 = 1000, f1 = 2600;
    int npw = pw - 4 < 2048 ? pw - 4 : 2048;
    int sph = 26, wy = py + sph + 2, wh = phh - sph - 5;      /* curve on top, waterfall below */

    /* noise floor: the lower quarter of the bins in the band, smoothed */
    double nf = wf_noise;
    int have = spec_db[FFT_N / 4] > -99.9;        /* update_spectrum fills -100 until audio comes */
    if (have) {
        static double v[FFT_N / 2];
        int k0 = (int)(f0 * FFT_N / AUDIO_RATE), k1 = (int)(f1 * FFT_N / AUDIO_RATE), n = 0;
        for (int k = k0; k <= k1 && n < FFT_N / 2; k++) v[n++] = spec_db[k];
        qsort(v, (size_t)n, sizeof v[0], cmp_dbl);
        double q = v[n / 4];
        if (nf > 0) nf = q;
        else nf += (q < nf ? 0.5 : 0.15) * (q - nf);   /* follows a falling floor faster (AGC) */
        wf_noise = nf;
    }
    static double rel[2048];
    double pk = -1, pkf = 0;
    wf_rel(rel, npw, have, &pk, &pkf);

    /* waterfall: one row per 40/80/160 ms, newest on top */
    static image *wf;
    static double wf_t;
    if (!wf || wf->w != npw || wf->h != wh) {    /* keep the rows we have (Big on/off) */
        image *nw = image_new(npw, wh); memset(nw->px, 0, (size_t)npw * wh * 3);
        if (wf && wf->w == npw) memcpy(nw->px, wf->px, (size_t)npw * (wf->h < wh ? wf->h : wh) * 3);
        image_free(wf); wf = nw;
    }
    double tnow = mono_now();
    if (have && tnow - wf_t >= wf_speed_dt[cfg.wf_speed] * 0.8) {   /* (the main loop's tick jitters) */
        wf_t = tnow;
        wf_row(wf, rel, rx_st.state == LIVE_RX);
    }
    ui_image(wf, px + 2, wy, npw, wh);

    /* the curve, dB above the noise */
    static int top[2048];
    for (int i = 0; i < npw; i++) {
        int v = (int)(rel[i] / wf_range_db[cfg.wf_range] * (sph - 4)); if (v < 0) v = 0; if (v > sph - 4) v = sph - 4;
        top[i] = py + sph - v;
    }
    ui_vgrad_area(px + 2, py + 2, npw, top, py + sph, cfg.light ? c.cyan : c.accent2, 0.38, 0.03);
    for (int i = 1; i < npw; i++) ui_line(px + 2 + i - 0.5, top[i - 1] + 0.5, px + 2 + i + 0.5, top[i] + 0.5, cfg.light ? RGB(121, 192, 255) : c.accent2, 1);

    /* tone markers across both */
    static const struct { double f; const char *n; } mk[] = { {1200,"SYNC 1200"}, {1500,"BLACK 1500"}, {1900,"VIS 1900"}, {2300,"WHITE 2300"} };
    int strong = pk >= 10;                        /* a clear tone over the noise */
    int on1900 = strong && fabs(pkf - 1900) < 40;
    for (size_t i = 0; i < 4; i++) {
        int mx = px + 2 + (int)((mk[i].f - f0) / (f1 - f0) * npw);
        if (i == 2) ui_fill_a(mx, py + 2, 1, phh - 4, on1900 ? c.accent : c.yellow, 0.75);
        else ui_vline_dash(mx, py + 3, py + phh - 4, c.muted, 0.45);
        int tw = ui_text_w(F_SMALL, mk[i].n);
        ui_text(F_SMALL, mx - tw / 2, y + h - 7, mk[i].n, i == 2 ? (on1900 ? c.accent : c.yellow) : c.muted);
    }

    /* title row: waterfall speed, range and the big waterfall */
    {
        char rb[16]; snprintf(rb, sizeof rb, "%.0f dB", wf_range_db[cfg.wf_range]);
        const char *lab[3] = { wf_speed_name[cfg.wf_speed], rb, "Big" };
        int cx0 = x + 86;
        for (int i = 0; i < 3; i++) {
            int on = i == 2 && cfg.wf_big;
            wf_ctl_w[i] = ui_text_w(F_SMALL, lab[i]) + 14; wf_ctl_x[i] = cx0;
            if (on) ui_rrect(cx0, y + 5, wf_ctl_w[i], 19, 5, c.accent, 1);
            else ui_rrect_line(cx0, y + 5, wf_ctl_w[i], 19, 5, c.ctrl, 1);
            ui_text(F_SMALL, cx0 + 7, y + 19, lab[i], on ? c.on_accent : c.muted);
            cx0 += wf_ctl_w[i] + 6;
        }
    }
    /* title row: strongest tone (dB above noise; offset from 1900 when it is the leader), audio level */
    double lv = audio_level();
    int mw = 60, mx = x + w - mw - 12;
    ui_rrect(mx, y + 11, mw, 8, 4, c.inset, 1);
    int lw = (int)(mw * fmin(1.0, lv * 2.5));
    if (lw > 3) ui_rrect_grad(mx, y + 11, lw, 8, 4, lv > 0.32 ? c.red : cfg.light ? RGB(64, 224, 180) : c.accent2, lv > 0.32 ? (cfg.light ? RGB(200, 60, 50) : c.red) : cfg.light ? RGB(35, 170, 140) : c.accent2);
    int tx = mx - 8 - ui_text_w(F_SMALL, "audio");
    ui_text(F_SMALL, tx, y + 20, "audio", c.muted);
    char t[80];
    if (on1900) snprintf(t, sizeof t, "1900 Hz %+.0f Hz   +%.0f dB", pkf - 1900, pk);
    else if (strong) snprintf(t, sizeof t, "%.0f Hz   +%.0f dB", pkf, pk);
    else snprintf(t, sizeof t, "no signal");
    int tw2 = ui_text_w(F_SMALL, t);
    ui_text(F_SMALL, tx - 16 - tw2, y + 20, t, on1900 ? c.accent : strong ? c.text : c.muted);
    end_buf();
}

static void draw_tx_panel(void)
{
    if (edit_mode) { draw_editor_tools(); return; }
    int x = RX0(), y = TXP_Y, w = RW(), h = TXP_H;
    begin_buf(x, y, w, h);
    int on = tx_active();
    panel(x, y, w, h, "TRANSMIT", c.tx);
    if (on) ui_rrect_line(x, y, w, h, 10, c.red, 0.8);
    /* preview */
    int bw = 264, bh = 212;
    ui_rrect(x + 10, y + 28, bw, bh, 6, c.inset, 1);
    pthread_mutex_lock(&tx_img_mutex);
    if (tx_img) {
        int dw, dh; double sc = fmin((double)bw / tx_img->w, (double)bh / tx_img->h);
        dw = (int)(tx_img->w * sc); dh = (int)(tx_img->h * sc);
        int ix = x + 10 + (bw - dw) / 2, iy = y + 28 + (bh - dh) / 2;
        put_rgb(tx_img, ix, iy, dw, dh);
        ui_round_corners(ix, iy, dw, dh, 6, c.inset);
    }
    pthread_mutex_unlock(&tx_img_mutex);
    ui_rrect_line(x + 10, y + 28, bw, bh, 6, on ? c.red : c.ctrl, 1);
    if (!on) {     /* 3D anaglyph switch in the preview's corner */
        char b[8];
        if (cfg.tx3d) snprintf(b, sizeof b, "3D %d", cfg.tx3d); else snprintf(b, sizeof b, "3D");
        button(x + 10 + bw - 52, y + 32, 48, 22, b, cfg.tx3d != 0);
        menu_mark(x + 10 + bw - 52, y + 32, 48, 22, cfg.tx3d != 0);
    }
    /* controls */
    int cx = x + bw + 22, cw = w - bw - 32;
    button(cx, y + 28, 34, 28, "<", 0); button(cx + 40, y + 28, 34, 28, ">", 0);
    char fn[160];
    int camw = cw - 84 >= 150 ? 58 : 0;                  /* webcam button at the end of the row */
    if (camw) { button(cx + cw - camw, y + 28, camw, 28, cam_mode == 1 ? "Snap" : "Cam", cam_mode == 1); menu_mark(cx + cw - camw, y + 28, camw, 28, cam_mode == 1); }
    int fw = cw - 84 - (camw ? camw + 6 : 0);
    if (cam_mode == 1) {
        int nw = chip(cx + 84, y + 33, "LIVE", c.on_red, c.red);
        ui_text_fit(F_REG, cx + 92 + nw, y + 47, cam_name[0] ? cam_name : "camera starting...", cam_name[0] ? c.text : c.muted, fw - 8 - nw);
    } else if (cam_mode == 2) {
        int nw = ui_text(F_SMALLB, cx + 84, y + 46, "Camera", c.muted);
        ui_text_fit(F_REG, cx + 92 + nw, y + 47, cam_when, c.text, fw - 8 - nw);
    } else if (tx_nfiles) {
        const char *b = strrchr(tx_files[tx_idx], '/');
        (void)b; snprintf(fn, sizeof fn, "Picture %d of %d", tx_idx + 1, tx_nfiles);
        ui_text_fit(F_SMALL, cx + 84, y + 46, fn, c.muted, fw - 4);
    } else ui_text_fit(F_SMALL, cx + 84, y + 46, "No pictures yet", c.muted, fw - 4);
    ui_text(F_SMALL, cx, y + 85, "Mode", c.muted);
    button(cx + 44, y + 66, 120, 28, tx_name(), tx_is_digital()); menu_mark(cx + 44, y + 66, 120, 28, tx_is_digital());
    char dur[32];
    if (tx_is_nds()) snprintf(dur, sizeof dur, "~%.0f s  %d kB", nds_blocks() * NDS_BLOCK_S, cfg.nds_kb);
    else if (tx_is_drm()) {
        drm_params p = tx_drm_params();
        long sent = cfg.drm_rs ? (long)((tx_jpeg_len + 7 + rs_kk(cfg.drm_rs) - 1) / rs_kk(cfg.drm_rs)) * 255 : tx_jpeg_len;
        snprintf(dur, sizeof dur, "~%.0f s  %.1f kB", drm_tx_duration(&p, (int)sent) + 0.5, tx_jpeg_len / 1024.0);
    }
    else { const sstv_mode *m = tx_mode(); snprintf(dur, sizeof dur, "%.0f s", (m->pre_sync_ms + sstv_nlines(m) * sstv_line_ms(m)) / 1000 + 2.1); }
    chip(cx + 174, y + 71, dur, c.muted, c.panel2);
    ui_text(F_SMALL, cx, y + 123, "Tmpl", c.muted);
    button(cx + 44, y + 104, 26, 28, "<", 0);
    { int nw = cw - 44 - 26 - 26 - 70 - 12;
      ui_rrect(cx + 74, y + 104, nw + 1, 29, 5, c.inset, 1); ui_rrect_line(cx + 74, y + 104, nw + 1, 29, 5, c.ctrl, 1);
      ui_text_fit(F_REG, cx + 81, y + 123, cur_tpl.name, c.text, nw - 12);
      button(cx + 78 + nw, y + 104, 26, 28, ">", 0); }
    button(cx + cw - 64, y + 104, 64, 28, "Edit", 0);
    /* send / abort */
    if (on) {
        ui_shadow(cx, y + 146, 120, 31, 7, 6, 0.35);
        if (cfg.light) { ui_rrect_grad(cx, y + 146, 120, 32, 7, RGB(248, 81, 73), RGB(200, 45, 40));
                         ui_rrect_line(cx, y + 146, 120, 32, 7, RGB(255, 160, 150), 0.5); }
        else ui_rrect(cx, y + 146, 120, 32, 8, c.red, 1);
        ui_circle(cx + 17, y + 162, 5, c.on_red, 1);
        ui_text(F_BOLD, cx + 30, y + 167, "ON AIR - Esc", c.on_red);
    } else {
        ui_shadow(cx, y + 146, 120, 31, 7, 6, 0.3);
        if (cfg.light) { ui_rrect_grad(cx, y + 146, 120, 32, 7, RGB(247, 150, 75), RGB(214, 104, 34));
                         ui_rrect_line(cx, y + 146, 120, 32, 7, RGB(255, 200, 150), 0.45); }
        else ui_rrect(cx, y + 146, 120, 32, 8, c.tx, 1);
        tri_right(cx + 16, y + 155, 15, c.on_tx);
        ui_text(F_BOLD, cx + 36, y + 167, "Send", c.on_tx);
        ui_text(F_SMALL, cx + 76, y + 167, "F1", cfg.light ? RGB(255, 230, 210) : c.on_tx);
    }
    if ((fix_idx >= 0 || nds_fix_idx >= 0) && !on) {
        char b[32]; snprintf(b, sizeof b, "Fix %d", nds_fix_idx >= 0 ? nds_fix_n : fix_n);
        button(cx + 130, y + 148, 80, 28, b, 1);
    } else if (on && cfg.cluster_spot && tx_kind != 3) {   /* own spot to the cluster: only on this click */
        long left = cfg.self_spot_last + SPOTPOST_GAP - (long)time(NULL);
        char b[32]; if (left > 0) snprintf(b, sizeof b, "in %ld min", left / 60 + 1); else snprintf(b, sizeof b, "Spot me");
        button(cx + 130, y + 148, 80, 28, b, 0);
    } else button(cx + 130, y + 148, 80, 28, "Rescan", 0);
    if (cw - 216 >= 56) { button(cx + 216, y + 148, cw - 216, 28, on && tx_kind == 3 ? "Stop" : "Tune", on && tx_kind == 3); menu_mark(cx + 216, y + 148, cw - 216, 28, on && tx_kind == 3); }
    if (!tx_is_digital() && !on) {
        ui_text(F_SMALL, cx, y + 205, "ID", c.muted);
        button(cx + 44, y + 187, 120, 26, cfg.fskid ? "FSK ID on" : "FSK ID off", cfg.fskid);
    }
    if (!on) {     /* own sound card clock: measured on received pictures, corrects the transmission */
        char b[40];
        double e = own_clock();
        int bx = cx + 172, bw = tx_is_digital() ? 0 : cw - 172;   /* analog: next to FSK ID (the DRM row is full) */
        if (bw >= 90) {
            if (isnan(e)) { snprintf(b, sizeof b, "Clock: %d/%d pics", cfg.nclk, CLK_MIN); button(bx, y + 187, bw, 26, b, 0); }
            else { snprintf(b, sizeof b, "Clock %s %+.0f", cfg.txclk ? "fix" : "off", e); button(bx, y + 187, bw, 26, b, cfg.txclk); }
        }
    }
    if (tx_is_nds() && !on) {
        /* narrow digital: speed level, size of the picture file */
        char b[24];
        ui_text(F_SMALL, cx, y + 205, "NDS", c.muted);
        for (int i = 0; i < 3; i++) button(cx + 44 + i * 44, y + 187, 40, 26, nds_level_name[i], cfg.nds_level == i);
        ui_text_fit(F_SMALL, cx + 182, y + 205, cfg.nds_level == 0 ? "weak signals" : cfg.nds_level == 1 ? "normal" : "good signals", c.muted, cw - 182);
        ui_text(F_SMALL, cx, y + 235, "Pic", c.muted);
        snprintf(b, sizeof b, "max %d kB", cfg.nds_kb);           button(cx + 44, y + 217, 84, 26, b, 0);
        ui_text_fit(F_SMALL, cx + 138, y + 235, "500 Hz, experimental", c.muted, cw - 138);
    }
    if (tx_is_drm() && !on) {
        /* digital settings: robustness, QAM, protection, bandwidth / picture size, JPEG size */
        char b[24];
        ui_text(F_SMALL, cx, y + 205, "DRM", c.muted);
        snprintf(b, sizeof b, "%c", "ABE"[cfg.drm_rob]);           button(cx + 44, y + 187, 34, 26, b, 0);
        snprintf(b, sizeof b, "%d-QAM", 4 << (2 * cfg.drm_qam));  button(cx + 82, y + 187, 70, 26, b, 0);
        button(cx + 156, y + 187, 52, 26, cfg.drm_prot ? "Norm" : "High", 0);
        button(cx + 212, y + 187, 50, 26, cfg.drm_so ? "2.5k" : "2.3k", 0);
        ui_text(F_SMALL, cx, y + 235, "Pic", c.muted);
        snprintf(b, sizeof b, "%dx%d", tx_w(), tx_h());           button(cx + 44, y + 217, 84, 26, b, 0);
        snprintf(b, sizeof b, "max %d kB", drm_kbs[cfg.drm_kb]);  button(cx + 132, y + 217, 84, 26, b, 0);
        if (cfg.drm_rs) snprintf(b, sizeof b, "RS%d", cfg.drm_rs); else snprintf(b, sizeof b, "no RS");
        button(cx + 220, y + 217, 58, 26, b, cfg.drm_rs != 0);
    }
    if (on) {
        double fr = (double)atomic_load(&tx_done) / (double)atomic_load(&tx_total);
        ui_rrect(cx, y + 190, cw, 8, 4, c.panel2, 1);
        int pw2 = (int)(cw * fr); if (pw2 > 8) ui_rrect_grad(cx, y + 190, pw2, 8, 4, RGB(255, 140, 90), RGB(248, 81, 73));
        char left[32]; snprintf(left, sizeof left, "%.0f s left", (atomic_load(&tx_total) - atomic_load(&tx_done)) / (double)AUDIO_RATE);
        ui_text(F_SMALL, cx + cw - ui_text_w(F_SMALL, left), y + 213, left, c.muted);
    }
    char msg[sizeof tx_msg];
    pthread_mutex_lock(&tx_msg_mutex); snprintf(msg, sizeof msg, "%s", tx_msg); pthread_mutex_unlock(&tx_msg_mutex);
    /* above the folder name; with the two rows of digital settings there is no room for both */
    int two_rows = (tx_is_drm() || tx_is_nds()) && !on;
    ui_text_fit(F_SMALL, cx, y + (two_rows ? h - 10 : on ? 230 : 237), msg, strstr(msg, "FAIL") ? c.red : c.yellow, cw);
    { const char *nm = "Test card"; if (cam_mode == 0 && tx_nfiles) { const char *b = strrchr(tx_files[tx_idx], '/'); nm = b ? b + 1 : tx_files[tx_idx]; }
      else if (cam_mode) nm = "Camera picture";
      char d[300]; snprintf(d, sizeof d, "%s", two_rows && msg[0] ? "" : short_path(cfg.tx_dir));
      int dw = ui_text_w(F_SMALL, d);
      ui_text_fit(F_REG, x + 12, y + h - 10, nm, c.text, two_rows && msg[0] ? bw : w - 24 - dw - 20);
      ui_text(F_SMALL, x + w - 12 - dw, y + h - 10, d, c.muted); }
    end_buf();
}

static int gal_cols(void) { int n = (RW() - 12) / (TW + 8); return n < 1 ? 1 : n; }
/* the contest calendar at the bottom of the RECEIVED panel: what one row of pictures leaves, at most 104 px */
static int cal_h(void)
{
    if (edit_mode) return 0;
    int avail = log_bar_y() - 12 - GAL_Y - 26 - (TH + 8) - 4;
    return avail >= 62 ? (avail > 104 ? 104 : avail) : 0;
}
static int gal_rows(void) { int n = (log_bar_y() - 12 - GAL_Y - 28 - cal_h()) / (TH + 8); return n < 0 ? 0 : n; }   /* 0: Big waterfall on a small window */

#define CAL_MAX 4
static char cal_url[CAL_MAX][200];
static int cal_ly[CAL_MAX], cal_n;
static int cal_sw_x, cal_sw_y, cal_sw_w;      /* the online/offline switch in the header */
static void short_span(long s, char *o, size_t n)
{
    if (s < 3600) snprintf(o, n, "%ld min", s / 60 + 1);
    else if (s < 2 * 86400) snprintf(o, n, "%ld h", (s + 1800) / 3600);
    else snprintf(o, n, "%ld d", (s + 43200) / 86400);
}
/* the box under the pictures: two tabs, the contest calendar and the SSTV spots */
static int tab_x[2], tab_w[2], tab_y;
static int snd_sw_x, snd_sw_w;                /* "send: on/off" (spots to the cluster) */
static int spot_n, spot_scroll, spot_seen_new;
static int spot_ly[CAL_MAX];
static spot spot_row[CAL_MAX];
static void draw_spots(int x, int y, int w, int h);
static int cal_tz_x, cal_tz_w;   /* the UTC / Local time switch */
static void cal_tm(time_t t, struct tm *o) { if (cfg.cal_local) localtime_r(&t, o); else gmtime_r(&t, o); }
static void draw_calendar(int x, int y, int w, int h)
{
    cal_n = 0; spot_n = 0;
    if (h < 40) return;
    ui_fill_a(x + 10, y + 2, w - 20, 1, c.grid, 1);
    {   /* the tabs */
        static spot tmp[1];
        int ns = spots_get(tmp, 1) ? 1 : 0;
        const char *nm[2] = { "SSTV CONTESTS & EVENTS", "DX SPOTS" };
        int tx = x + 12; tab_y = y + 4;
        for (int i = 0; i < 2; i++) {
            int on = cfg.bottom_tab == i;
            tab_x[i] = tx;
            int tw = ui_text(F_SMALLB, tx, y + 18, nm[i], on ? c.text : c.muted);
            if (on) ui_rrect(tx, y + 22, tw, 2, 1, c.accent2, 1);
            if (i == 1 && ns && cfg.spots_online) {          /* a dot: there are spots (accent: new ones) */
                ui_circle(tx + tw + 8, y + 14, 3.5, spot_seen_new && !on ? c.accent : c.accent2, 1);
                tw += 12;
            }
            tab_w[i] = tw; tx += tw + 18;
        }
    }
    {   /* UTC or local time: a click switches */
        const char *tz = cfg.cal_local ? "Local time" : "UTC";
        cal_tz_w = ui_text_w(F_SMALL, tz) + 14; cal_tz_x = x + w - 12 - cal_tz_w + 7;
        ui_rrect_line(cal_tz_x - 7, y + 4, cal_tz_w, 19, 5, c.ctrl, 1);
        ui_text(F_SMALL, cal_tz_x, y + 18, tz, cfg.cal_local ? c.text : c.muted);
    }
    int ux = cal_tz_x - 7;
    {   /* download from the web: on / off (off: the program makes no connection for it) */
        int on = cfg.bottom_tab ? cfg.spots_online : cfg.contests_online;
        const char *sw = cfg.bottom_tab ? (on ? "spots: on" : "spots: off") : (on ? "web list: on" : "web list: off");
        cal_sw_w = ui_text_w(F_SMALL, sw) + 14; cal_sw_x = ux - 12 - cal_sw_w; cal_sw_y = y + 4;
        ui_rrect_line(cal_sw_x, cal_sw_y, cal_sw_w, 19, 5, on ? c.cyan : c.ctrl, 1);
        ui_text(F_SMALL, cal_sw_x + 7, y + 18, sw, on ? c.cyan : c.muted);
    }
    snd_sw_w = 0;
    if (cfg.bottom_tab) {   /* sending spots (the Spot me / Spot buttons): off by default */
        const char *sw = cfg.cluster_spot ? "send: on" : "send: off";
        snd_sw_w = ui_text_w(F_SMALL, sw) + 14; snd_sw_x = cal_sw_x - 8 - snd_sw_w;
        ui_rrect_line(snd_sw_x, cal_sw_y, snd_sw_w, 19, 5, cfg.cluster_spot ? c.yellow : c.ctrl, 1);
        ui_text(F_SMALL, snd_sw_x + 7, y + 18, sw, cfg.cluster_spot ? c.yellow : c.muted);
    }
    if (cfg.bottom_tab) { spot_seen_new = 0; draw_spots(x, y, w, h); return; }
    contest ev[CAL_MAX];
    int lines = (h - 26) / 20; if (lines > CAL_MAX) lines = CAL_MAX;
    time_t now = time(NULL);
    int n = contests_upcoming(now, ev, lines);
    if (!n) { ui_text_fit(F_SMALL, x + 12, y + 40, "No events known - your own: ~/.config/sstvnext/contests.txt", c.muted, w - 24); return; }
    for (int i = 0; i < n; i++) {
        int ly = y + 38 + i * 20, run = ev[i].start <= now;
        char d[40], left[48];
        struct tm t; cal_tm(ev[i].start, &t);
        if (run) {
            int cw = chip(x + 12, ly - 13, "NOW", c.on_red, c.red);
            snprintf(d, sizeof d, "%s", ""); (void)cw;
            char sp[32]; short_span((long)(ev[i].end - now), sp, sizeof sp); snprintf(left, sizeof left, "%s left", sp);
        } else {
            strftime(d, sizeof d, "%a %d %b %H:%M", &t);
            ui_text(F_SMALL, x + 12, ly, d, c.text);
            char sp[32]; short_span((long)(ev[i].start - now), sp, sizeof sp); snprintf(left, sizeof left, "in %s", sp);
        }
        int nx = x + 128, rw = ui_text_w(F_SMALL, left);
        ui_text(F_SMALL, x + w - 12 - rw, ly, left, run ? c.red : c.muted);
        int room = x + w - 24 - rw - nx;
        int nw = ui_text_fit(F_SMALLB, nx, ly, ev[i].name, ev[i].url[0] ? c.cyan : c.text, room);
        int ax = nx + nw + 8;
        if (ev[i].unverified && ax < x + w - 40 - rw) ax += ui_text(F_SMALL, ax, ly, "(unverified)", c.yellow) + 8;
        if (ev[i].note[0] && ax < x + w - 40 - rw) ui_text_fit(F_SMALL, ax, ly, ev[i].note, c.muted, x + w - 24 - rw - ax);
        snprintf(cal_url[i], sizeof cal_url[i], "%s", ev[i].url);
        cal_ly[i] = ly; cal_n = i + 1;
    }
}
static void draw_spots(int x, int y, int w, int h)
{
    static spot all[100];
    int n = spots_get(all, 100);
    int lines = (h - 26) / 20; if (lines > CAL_MAX) lines = CAL_MAX;
    if (spot_scroll > n - lines) spot_scroll = n - lines;
    if (spot_scroll < 0) spot_scroll = 0;
    if (!n) {
        const char *m = !cfg.spots_online ? "Spots are off - the program makes no connection for them"
                      : spots_state() == 0 ? "Reading the DX cluster spots..."
                      : spots_state() < 0 ? "The DX cluster feeds cannot be reached - trying again every minute"
                      : "No SSTV spots on the DX clusters in the last 3 hours";
        ui_text_fit(F_SMALL, x + 12, y + 40, m, c.muted, w - 24);
        return;
    }
    time_t now = time(NULL);
    for (int i = 0; i < lines && spot_scroll + i < n; i++) {
        const spot *s = &all[spot_scroll + i];
        int ly = y + 38 + i * 20;
        char t[16], f[24], right[64];
        struct tm tm; cal_tm(s->t, &tm); strftime(t, sizeof t, "%H:%M", &tm);
        snprintf(f, sizeof f, "%.1f", s->khz);
        long age = (long)(now - s->t); if (age < 0) age = 0;
        char sp[32]; short_span(age, sp, sizeof sp);
        snprintf(right, sizeof right, "%s%.15s%s%s ago", s->de[0] ? "de " : "", s->de, s->de[0] ? "  " : "", sp);
        ui_text(F_SMALL, x + 12, ly, t, c.muted);
        ui_text(F_SMALLB, x + 54, ly, f, rig_enabled ? c.cyan : c.text);
        int rw = ui_text_w(F_SMALL, right);
        ui_text(F_SMALL, x + w - 12 - rw, ly, right, c.muted);
        int dx = x + 128;
        int dw = ui_text_fit(F_SMALLB, dx, ly, s->dx, c.text, 90);
        int ax = dx + (dw > 70 ? dw : 70) + 10, room = x + w - 24 - rw - ax;
        if (room > 20) {
            if (s->by_freq) {
                int k = ui_text(F_SMALL, ax, ly, "on the SSTV frequency", c.yellow) + 8;
                if (s->comment[0] && room - k > 20) ui_text_fit(F_SMALL, ax + k, ly, s->comment, c.muted, room - k);
            } else ui_text_fit(F_SMALL, ax, ly, s->comment, c.text, room);
        }
        spot_ly[i] = ly; spot_row[i] = *s; spot_n = i + 1;
    }
    if (n > lines) {                                       /* more: the wheel scrolls */
        char m[40]; snprintf(m, sizeof m, "%d-%d / %d", spot_scroll + 1, spot_scroll + spot_n, n);
        int mw = ui_text_w(F_SMALL, m);
        ui_text(F_SMALL, (snd_sw_w ? snd_sw_x : cal_sw_x) - 12 - mw, y + 18, m, c.muted);
    }
}
static void draw_gallery(void)
{
    int x = RX0(), y = GAL_Y, w = RW(), h = log_bar_y() - 12 - GAL_Y;
    if (h < 40) return;
    begin_buf(x, y, w, h);
    panel(x, y, w, h, edit_mode ? "RECEIVED - click to paste" : "RECEIVED", c.accent2);
    { char n[16]; snprintf(n, sizeof n, "%d", ngal);
      int tx0 = x + 21 + ui_text_w(F_SMALLB, edit_mode ? "RECEIVED - click to paste" : "RECEIVED") + 8;
      int cw2 = chip(tx0, y + 7, n, c.text, c.panel2);
      ui_text_fit(F_SMALL, tx0 + cw2 + 10, y + 20, short_path(cfg.rx_dir), c.muted, x + w - (tx0 + cw2 + 22) - 104);
      /* FTP upload: state and the way to its settings */
      char st[200]; int pend = 0, code = ftp_status(st, sizeof st, &pend);
      int on = cfg.ftp_on && cfg.ftp_host[0];
      char lb[24];
      const char *fp = cfg.ftp_tls ? "FTPS" : "FTP";
      if (!on) snprintf(lb, sizeof lb, "Upload off");
      else if (code < 0) snprintf(lb, sizeof lb, "%s error", fp);
      else if (pend > 0) snprintf(lb, sizeof lb, "%s %d...", fp, pend);
      else snprintf(lb, sizeof lb, "%s on", fp);
      int bx = x + w - 100;
      ui_rrect(bx, y + 5, 90, 20, 6, c.panel2, 1);
      col_t dc = !on ? c.muted : code < 0 ? c.red : pend > 0 || code > 0 ? c.yellow : c.green;
      ui_circle(bx + 11, y + 15, 3.5, dc, 1);
      ui_text_fit(F_SMALL, bx + 20, y + 20, lb, on ? c.text : c.muted, 66); }
    int cols = gal_cols(), rows = gal_rows();
    for (int r = 0; r < rows; r++)
        for (int k = 0; k < cols; k++) {
            int i = gal_scroll * cols + r * cols + k;
            if (i >= ngal) break;
            int tx = x + 8 + k * (TW + 8), ty = y + 26 + r * (TH + 8);
            put_rgb(gal[i].thumb, tx, ty, TW, TH);
            ui_round_corners(tx, ty, TW, TH, 6, c.panel);
            if (gal[i].snr[0]) {
                int bw = ui_text_w(F_SMALLB, gal[i].snr) + 10;
                int comb = gal[i].snr[strlen(gal[i].snr) - 1] == 'x';
                ui_rrect(tx + TW - bw - 4, ty + TH - 20, bw, 16, 8, comb ? c.accent : RGB(0, 0, 0), comb ? 0.95 : 0.62);
                ui_text(F_SMALLB, tx + TW - bw + 1, ty + TH - 8, gal[i].snr, comb && !cfg.light ? c.on_accent : RGB(235, 240, 245));
            }
            int sel_ = view_img && !strcmp(view_name, strrchr(gal[i].path, '/') + 1);
            if (sel_) { ui_rrect_line(tx - 2, ty - 2, TW + 4, TH + 4, 8, c.accent, 1); ui_rrect_line(tx - 1, ty - 1, TW + 2, TH + 2, 7, c.accent, 1); }
            else ui_rrect_line(tx, ty, TW, TH, 6, RGB(255, 255, 255), 0.08);
        }
    if (!ngal && rows) ui_text(F_SMALL, x + 14, y + 50, "Nothing received yet - pictures appear here and are saved automatically.", c.muted);
    if (cal_h()) draw_calendar(x, y + h - cal_h(), w, cal_h());
    end_buf();
}

/* ---------------------------------------------------------------- log bar */
static char *log_field_ptr(int idx, size_t *mx)
{
    switch (idx) {
    case 0: *mx = sizeof his_call; return his_call;
    case 1: *mx = 4; return lg_rs;              /* RST: 3 digits (the box shows no more) */
    case 2: *mx = 4; return lg_rr;
    default: *mx = sizeof lg_freq; return lg_freq;
    }
}
static void log_say(const char *m, int ok) { snprintf(log_msg, sizeof log_msg, "%s", m); log_msg_ok = ok; log_msg_until = time(NULL) + 6; }

/* ---- Decode WAV file...: a recording goes through the same receiver as the sound card
 * (all analog modes and HamDRM, gallery, combining), as fast as the computer can do it.
 * Picture times come from the recording (file time - length). Afterwards the sound card
 * that was in use is opened again. */
static int wav_prev_dev = -1, wav_pics, wav_pct = -1, wav_phase;  /* phase 0 feeding, 1 finishing */
static long wav_len;
static double wav_finish_at;
static double now_s(void);

static const char *wav_base(const char *p)
{
    const char *b = strrchr(p, '/'), *bw = strrchr(p, '\\');
    if (bw && (!b || bw > b)) b = bw;
    return b ? b + 1 : p;
}

static const char *wav_label(void)
{
    static char l[64];
    long pos, len; int st = audio_file_state(&pos, &len);
    if (!atomic_load(&wav_fast)) return "Test WAV input";     /* -f: paced like a sound card */
    if (st == AF_LOADING) return "Loading WAV file...";
    if (wav_phase || (len > 0 && pos >= len)) return "WAV file: finishing";
    if (len > 0) { snprintf(l, sizeof l, "Decoding WAV file %d%%", (int)(100.0 * pos / len)); return l; }
    return "WAV file input";
}

static void wav_start(const char *path, double speed)
{
    if (!test_wav[0]) wav_prev_dev = audio_device_selected;
    snprintf(test_wav, sizeof test_wav, "%s", path);
    wav_pics = 0; wav_pct = -1; wav_phase = 0; wav_len = 0;
    atomic_store(&wav_fast, speed <= 0);
    live_set_file_clock(lv, 0);
    live_set_clock(lv, NAN);                     /* the recorder's sound card, not ours */
    live_reset(lv);
    audio_start_file(path, AUDIO_RATE, speed, on_audio, NULL, audio_status, sizeof audio_status);
    char m[120]; snprintf(m, sizeof m, "Decoding %.80s ...", wav_base(path));
    log_say(m, 1);
}

/* back to the sound card; msg NULL: the user chose another input */
static void wav_end(const char *msg, int ok)
{
    if (!test_wav[0]) return;
    test_wav[0] = 0;
    atomic_store(&wav_fast, 0);
    audio_stop();
    live_set_file_clock(lv, 0);
    live_set_clock(lv, own_clock());
    if (msg) {
        live_reset(lv);
        if (wav_prev_dev < 0)                    /* started with the WAV: the saved sound card */
            for (int i = 0; i < audio_device_count; i++) if (cfg.audio[0] && !strcmp(audio_devices[i], cfg.audio)) wav_prev_dev = i;
        if (wav_prev_dev >= 0 && wav_prev_dev < audio_device_count) audio_select(wav_prev_dev);
        else snprintf(audio_status, sizeof audio_status, "Audio input not connected");
        log_say(msg, ok);
        log_msg_until = time(NULL) + 30;         /* the result stays a while */
    }
    wav_prev_dev = -1;
}

/* called all the time from the main loop; 1: draw again */
static int wav_poll(void)
{
    if (!test_wav[0]) return 0;
    long pos, len; int st = audio_file_state(&pos, &len);
    char m[120];
    if (st == AF_ERROR) {
#ifdef _WIN32
        snprintf(m, sizeof m, "Cannot read %.60s: not a WAV, MP3 or AAC recording", wav_base(test_wav));
#else
        snprintf(m, sizeof m, "Cannot read %.50s: not a WAV file (MP3, AAC... need ffmpeg)", wav_base(test_wav));
#endif
        wav_end(m, 0); return 1;
    }
    if (st != AF_PLAYING) return 0;
    if (!wav_len && len > 0) {                   /* loaded: the recording's own times */
        wav_len = len;
        struct stat sb;
        if (stat(test_wav, &sb) == 0 && sb.st_mtime > (time_t)(len / AUDIO_RATE))
            live_set_file_clock(lv, (double)sb.st_mtime - (double)len / AUDIO_RATE);
    }
    if (!atomic_load(&wav_fast)) return 0;       /* -f test input: runs on like a sound card */
    int chg = 0;
    if (wav_phase == 0) {
        int pct = len > 0 ? (int)(100.0 * (pos < len ? pos : len) / len) : 0;
        if (pct != wav_pct) { wav_pct = pct; chg = 1; }
        /* 20 s of silence after the end: pictures cut off by the end are finished */
        if (pos >= len + 20L * AUDIO_RATE) {     /* (the receiver is at most 0.5 s behind) */
            live_end_input(lv); wav_phase = 1; wav_finish_at = now_s() + 0.7; chg = 1;
        }
    } else if (now_s() >= wav_finish_at) {
        snprintf(m, sizeof m, "%.70s decoded: %d picture%s", wav_base(test_wav), wav_pics, wav_pics == 1 ? "" : "s");
        wav_end(m, wav_pics > 0); return 1;
    }
    return chg;
}

/* the file dialog: Windows' own; on Linux zenity or kdialog (run in a thread, the
   window keeps drawing). The answer is taken by wav_pick_poll(). */
static atomic_int pick_state;                    /* 0 none, 1 open, 2 answered, 3 no dialog program */
static char pick_out[512];

#ifdef _WIN32
static void wav_pick(void)
{
    wchar_t file[1024] = L"", dir[300] = L"";
    if (cfg.wav_dir[0]) MultiByteToWideChar(CP_UTF8, 0, cfg.wav_dir, -1, dir, 300);
    OPENFILENAMEW o; memset(&o, 0, sizeof o);
    o.lStructSize = sizeof o; o.hwndOwner = win;
    o.lpstrFilter = L"Recordings (*.wav, *.mp3, *.m4a, *.aac)\0*.wav;*.mp3;*.m4a;*.aac;*.wma\0All files (*.*)\0*.*\0";
    o.lpstrFile = file; o.nMaxFile = 1024;
    o.lpstrInitialDir = dir[0] ? dir : NULL;
    o.lpstrTitle = L"Decode a recording";
    o.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER | OFN_HIDEREADONLY;
    pick_out[0] = 0;
    if (GetOpenFileNameW(&o)) WideCharToMultiByte(CP_UTF8, 0, file, -1, pick_out, sizeof pick_out, NULL, NULL);
    atomic_store(&pick_state, 2);
}
#else
static int run_picker(char *const argv[], char *out, size_t n)   /* exit code, 127: not installed */
{
    int fd[2];
    if (pipe(fd)) return 127;
    pid_t pid = fork();
    if (pid == 0) {
        dup2(fd[1], 1); close(fd[0]); close(fd[1]);
        execvp(argv[0], argv);
        _exit(127);
    }
    close(fd[1]);
    size_t k = 0; ssize_t r;
    while (pid > 0 && (r = read(fd[0], out + k, n - 1 - k)) > 0) { k += (size_t)r; if (k >= n - 1) break; }
    close(fd[0]);
    out[k] = 0;
    while (k && (out[k - 1] == '\n' || out[k - 1] == '\r')) out[--k] = 0;
    int stc = 127;
    if (pid > 0 && waitpid(pid, &stc, 0) == pid) stc = WIFEXITED(stc) ? WEXITSTATUS(stc) : 1;
    return stc;
}

static void *pick_thread(void *u)
{
    (void)u;
    char dir[300], fn[320];
    const char *h = getenv("HOME");
    snprintf(dir, sizeof dir, "%s", cfg.wav_dir[0] ? cfg.wav_dir : h && *h ? h : ".");
    snprintf(fn, sizeof fn, "--filename=%s/", dir);
    char *z[] = {"zenity", "--file-selection", "--title=Decode a recording", fn,
                 "--file-filter=Recordings | *.wav *.WAV *.Wav *.mp3 *.MP3 *.m4a *.M4A *.aac *.AAC *.flac *.ogg *.opus", "--file-filter=All files | *", NULL};
    char *kd[] = {"kdialog", "--title", "Decode a recording", "--getopenfilename", dir, "*.wav *.WAV *.Wav *.mp3 *.MP3 *.m4a *.M4A *.aac *.AAC *.flac *.ogg *.opus|Recordings", NULL};
    int r = run_picker(z, pick_out, sizeof pick_out);
    if (r == 127) r = run_picker(kd, pick_out, sizeof pick_out);
    if (r == 127) { pick_out[0] = 0; atomic_store(&pick_state, 3); return NULL; }
    if (r != 0) pick_out[0] = 0;                 /* cancelled */
    atomic_store(&pick_state, 2);
    return NULL;
}

static void wav_pick(void)
{
    if (atomic_load(&pick_state) == 1) return;
    atomic_store(&pick_state, 1);
    pthread_t t;
    if (pthread_create(&t, NULL, pick_thread, NULL) == 0) pthread_detach(t);
    else atomic_store(&pick_state, 0);
}
#endif

/* 1: something changed on the screen */
static int wav_pick_poll(void)
{
    int st = atomic_load(&pick_state);
    if (st < 2) return 0;
    atomic_store(&pick_state, 0);
    if (st == 3) {
        log_say("No file dialog found: install zenity (or kdialog), or start: sstv_next recording.wav", 0);
        return 1;
    }
    if (!pick_out[0]) return 0;                  /* cancelled */
    snprintf(cfg.wav_dir, sizeof cfg.wav_dir, "%.250s", pick_out);
    char *b = (char *)wav_base(cfg.wav_dir);
    if (b > cfg.wav_dir) b[-1] = 0;
    config_save();
    if (tx_active()) { log_say("Transmitting - decode the WAV file afterwards", 0); return 1; }
    wav_start(pick_out, 0);
    return 1;
}
/* ---- spots to the DX cluster: only on a click, "send: on" in the DX SPOTS tab (off by default) */
static long self_spot_prev = -1;
static char rspot_last[24]; static time_t rspot_t; static int rspot_pending;   /* the last received station spotted */    /* the 30 min clock before a self-spot that is on its way (failed: back) */
static int contest_running(char *name, size_t n)   /* also the unverified ones: better safe */
{
    contest ev[1]; time_t now = time(NULL);
    if (contests_upcoming(now, ev, 1) > 0 && ev[0].start <= now) { snprintf(name, n, "%s", ev[0].name); return 1; }
    return 0;
}
static double spot_khz(void)      /* the radio's frequency (CAT), else the log's MHz field */
{
    double hz;
    if (rig_get_freq(&hz) == 0) return hz / 1000.0;
    return atof(lg_freq) * 1000.0;
}
static int valid_call(const char *s)
{
    int n = 0, dig = 0;
    for (; *s; s++, n++) { if (isdigit((unsigned char)*s)) dig = 1; else if (!isalpha((unsigned char)*s) && *s != '/') return 0; }
    return n >= 3 && dig;
}
static int spot_can_send(void)
{
    if (!cfg.call[0]) { log_say("Spot: set your callsign first (Radio)", 0); return 0; }
    if (spotpost_state(NULL, 0) == 1) { log_say("Spot: the last one is still being sent", 0); return 0; }
    return 1;
}
/* "Spot me" during the transmission: our own call, at most one per 30 minutes, not in a contest */
static void spot_me(void)
{
    if (!spot_can_send()) return;
    char cn[64];
    if (contest_running(cn, sizeof cn)) { char m[120]; snprintf(m, sizeof m, "No self-spot during a contest (%.60s)", cn); log_say(m, 0); return; }
    long left = cfg.self_spot_last + SPOTPOST_GAP - (long)time(NULL);
    if (left > 0) { char m[80]; snprintf(m, sizeof m, "Spot me: the next one in %ld min (one per 30 min)", left / 60 + 1); log_say(m, 0); return; }
    double k = spot_khz();
    if (k < 1800) { log_say("Spot me: frequency unknown - CAT or the MHz field", 0); return; }
    char cm[64]; snprintf(cm, sizeof cm, "SSTV %s CQ", tx_name());
    long prev = cfg.self_spot_last;
    if (spotpost_send(cfg.cluster_node, cfg.call, k, cfg.call, cm) == 0) { self_spot_prev = prev; cfg.self_spot_last = (long)time(NULL); config_save(); }
}
/* "Spot" in the log bar: the station received (Call field), with the mode of its picture */
static void spot_received(void)
{
    if (!spot_can_send()) return;
    if (!valid_call(his_call)) { log_say("Spot: put the station's callsign in the Call field", 0); return; }
    if (!strcasecmp(his_call, cfg.call)) { log_say("Spot: that is your own call - use Spot me while sending", 0); return; }
    if (!strcasecmp(his_call, rspot_last) && time(NULL) - rspot_t < SPOTPOST_GAP) { log_say("Spot: this station was spotted less than 30 min ago", 0); return; }
    double k = spot_khz();
    if (k < 1800) { log_say("Spot: frequency unknown - CAT or the MHz field", 0); return; }
    char cm[64];
    if (last_mode_name[0]) snprintf(cm, sizeof cm, "SSTV %s", last_mode_name); else snprintf(cm, sizeof cm, "SSTV");
    if (spotpost_send(cfg.cluster_node, cfg.call, k, his_call, cm) == 0) { snprintf(rspot_last, sizeof rspot_last, "%s", his_call); rspot_t = time(NULL); rspot_pending = 1; }
}
static void log_poll_freq(void)
{
    double hz;
    if (tx_active() || rig_get_freq(&hz) != 0) return;
    snprintf(lg_freq, sizeof lg_freq, "%.5f", hz / 1e6); freq_auto = 1;
}
static void log_check_dupe(void) { log_dupe_hard = adif_dupe(his_call, atof(lg_freq), log_dupe, sizeof log_dupe) == 2; }
static void log_reset_fields(void)
{
    his_call[0] = 0; snprintf(lg_rs, sizeof lg_rs, "595"); snprintf(lg_rr, sizeof lg_rr, "595");
    qso_start = 0; log_dupe[0] = 0; log_dupe_hard = 0;
}
static void log_do(void)
{
    time_t now = time(NULL); if (!qso_start) qso_start = now;
    if (freq_auto || !lg_freq[0]) log_poll_freq();
    char comment[48] = "";
    if (last_mode_name[0]) snprintf(comment, sizeof comment, "%s", last_mode_name);
    else if (rx_st.mode) snprintf(comment, sizeof comment, "%s", rx_st.mode->name);
    char m[120];
    int before = nqso;
    int ok = adif_log(his_call, atof(lg_freq), lg_rs, lg_rr, comment, cfg.call, (long)qso_start, (long)now, m, sizeof m) == 0;
    log_say(m, ok);
    if (ok && nqso > before) wl_queue(qsos[nqso - 1].raw);
    if (ok) { log_reset_fields(); tx_render(); }
}
#define LB_H 28
static void log_box(int idx, int x, int y, int w, int h)
{
    size_t mx; char *s = log_field_ptr(idx, &mx); int foc = (log_focus == idx);
    if (foc) ui_rrect_line(x - 2, y - 2, w + 5, h + 5, 7, c.accent, 0.35);
    ui_rrect(x, y, w + 1, h + 1, 5, c.inset, 1);
    ui_rrect_line(x, y, w + 1, h + 1, 5, foc ? c.accent : (idx == 0 && log_dupe_hard) ? c.red : c.ctrl, 1);
    col_t tc = (idx == 0 && log_dupe_hard) ? c.red : (idx == 3 && freq_auto && s[0]) ? c.yellow : c.text;
    field_text(idx == 0 ? F_BOLD : F_REG, x, y, w, h, s, foc, tc);
}static void draw_log_bar(void)
{
    int ly = log_bar_y(), ty = ly + LB_H / 2 + 5;
    begin_buf(8, ly - 4, width - 16, LB_H + 8);
    fill(8, ly - 4, width - 16, LB_H + 8, c.bg);
    ui_rrect(8, ly - 4, width - 16, LB_H + 8, 9, c.panel, 1);
    ui_rrect_line(8, ly - 4, width - 16, LB_H + 8, 9, c.border, 1);
    ui_text(F_SMALL, 16, ty, "Call", c.muted); log_box(0, 44, ly, 104, LB_H);
    ui_text(F_SMALL, 158, ty, "S", c.muted);   log_box(1, 170, ly, 40, LB_H);
    ui_text(F_SMALL, 218, ty, "R", c.muted);   log_box(2, 230, ly, 40, LB_H);
    ui_text(F_SMALL, 280, ty, "MHz", c.muted); log_box(3, 310, ly, 80, LB_H);
    int room = width - 244 - 410 - (cfg.cluster_spot ? 64 : 0);
    if (room > 40) {
        char info[200]; col_t col = c.muted; int pill = 0;
        if (log_msg[0] && time(NULL) < log_msg_until) { snprintf(info, sizeof info, "%s", log_msg); col = log_msg_ok ? c.green : c.red; pill = 1; }
        else if (log_dupe[0]) { snprintf(info, sizeof info, "%s", log_dupe); col = log_dupe_hard ? c.red : c.yellow; pill = 1; }
        if (pill) {
            ui_circle(410, ty - 4, 4, col, 1);
            ui_text_fit(F_REG, 420, ty, info, col, room - 20);
        } else {
            time_t now = time(NULL); struct tm g; gmtime_r(&now, &g);
            char t[32]; snprintf(t, sizeof t, "%02d:%02d:%02d", g.tm_hour, g.tm_min, g.tm_sec);
            int x = 404 + ui_text(F_SMALL, 404, ty, "UTC", c.muted) + 6;
            x += ui_text(F_BOLD, x, ty, t, c.text) + 16;
            const char *band = band_of(atof(lg_freq));
            if (band[0]) x += chip(x, ly + 5, band, c.text, c.panel2) + 12;
            ui_text_fit(F_SMALL, x, ty, cfg.call[0] ? cfg.call : "no callsign yet", cfg.call[0] ? c.green : c.yellow, 404 + room - x);
        }
    }
    if (cfg.cluster_spot) button(width - 300, ly, 56, LB_H, "Spot", 0);
    button_primary(width - 236, ly, 84, LB_H, "Log QSO"); button(width - 142, ly, 56, LB_H, "Clear", 0); button(width - 78, ly, 64, LB_H, "List", 0);
    end_buf();
}
/* ------------------------------------------------------------ radio dialog */
#define DLG_W 640
#define DLG_H 608
#define DLG_Y 100
#define DLG_ROWS 8
static void rig_refilter(void)
{
    free(rig_vis); rig_vis = malloc((size_t)(rig_nmodels + 1) * sizeof *rig_vis); rig_nvis = 0;
    if (!rig_vis) return;
    char toks[6][48]; int nt = 0;
    { const char *s = rig_filter;
      while (*s && nt < 6) { while (*s == ' ') s++; if (!*s) break; int n = 0; while (*s && *s != ' ' && n < 47) { toks[nt][n++] = (char)tolower((unsigned char)*s); s++; } toks[nt][n] = 0; nt++; } }
    for (int i = 0; i < rig_nmodels; i++) {
        char hay[120]; snprintf(hay, sizeof hay, "%d %s", rig_models[i].id, rig_models[i].name);
        for (char *q = hay; *q; q++) *q = (char)tolower((unsigned char)*q);
        int ok = 1; for (int t = 0; t < nt && ok; t++) if (!strstr(hay, toks[t])) ok = 0;
        if (ok) rig_vis[rig_nvis++] = i;
    }
    if (rig_scroll > rig_nvis - DLG_ROWS) rig_scroll = rig_nvis - DLG_ROWS;
    if (rig_scroll < 0) rig_scroll = 0;
}
static int rig_vis_index(void) { for (int i = 0; i < rig_nvis; i++) if (rig_models[rig_vis[i]].id == cfg_model) return i; return -1; }
static void rig_select_vis(int i)
{
    if (i < 0) i = 0;
    if (i >= rig_nvis) i = rig_nvis - 1;
    if (i < 0) return;
    cfg_model = rig_models[rig_vis[i]].id;
    snprintf(cfg_model_name, sizeof cfg_model_name, "%s", rig_models[rig_vis[i]].name);
    if (i < rig_scroll) rig_scroll = i;
    if (i >= rig_scroll + DLG_ROWS) rig_scroll = i - DLG_ROWS + 1;
}
/* the model list's scroll bar: track at the right edge of the list, the thumb follows the mouse */
#define SB_X 604
#define SB_W 16
static int rig_sb_thumb(void) { int th = (DLG_ROWS * 22) * DLG_ROWS / (rig_nvis > 0 ? rig_nvis : 1); return th < 14 ? 14 : th; }
static void rig_sb_set(int ry)       /* ry: dialog-relative y of the mouse */
{
    if (rig_nvis <= DLG_ROWS) return;
    int th = rig_sb_thumb(), span = DLG_ROWS * 22 - th;
    int pos = ry - (142 + 2) - th / 2;
    if (pos < 0) pos = 0;
    if (pos > span) pos = span;
    rig_scroll = span > 0 ? (pos * (rig_nvis - DLG_ROWS) + span / 2) / span : 0;
}
#define PORT_ROWS 12
static int port_menu_n(void) { return rig_nports < PORT_ROWS ? rig_nports : PORT_ROWS; }
static int port_menu_y(void) { return (rig_port_menu == 2 ? 430 : 350) - port_menu_n() * 22 - 10; }   /* dialog-relative top, above its field */
static int rig_is_numeric(const char *s) { if (!*s) return 0; for (; *s; s++) if (*s < '0' || *s > '9') return 0; return 1; }
static char *rig_field(size_t *max)
{
    if (rig_focus == 0) { *max = 20; return cfg.call; }
    if (rig_focus == 2) { *max = 90; return cfg_port; }
    if (rig_focus == 3) { *max = 70; return cfg_server; }
    if (rig_focus == 4) { *max = 90; return cfg_ptt_dev; }
    *max = 40; return rig_filter;
}
static void rig_dlg_open(void)
{
    rig_load_models(); rig_scan_ports();
    rig_filter[0] = 0; rig_refilter();
    int i = rig_vis_index();
    rig_scroll = i >= 0 ? (i > 3 ? i - 3 : 0) : 0;
    if (rig_scroll > rig_nvis - DLG_ROWS) rig_scroll = rig_nvis - DLG_ROWS;
    if (rig_scroll < 0) rig_scroll = 0;
    rig_focus = 1; rig_dlg = 1; rig_sb_drag = 0; rig_port_menu = 0;
    if (cfg_cat != CAT_RIGCTLD && cfg_cat != CAT_FLRIG && !rig_busy()) {   /* the user's own rigctld / flrig: offer it */
        if (rig_probe(4532)) snprintf(rig_status, sizeof rig_status, "A rigctld is running on port 4532: choose CAT rigctld to use it");
        else if (rig_probe(12345)) snprintf(rig_status, sizeof rig_status, "flrig is running (port 12345): choose CAT flrig to use it");
    }
}
static void rig_dlg_close(void) { rig_dlg = 0; config_save(); tx_prepare(0); }
static void rig_do_apply(void)
{
    if (tx_active()) { snprintf(rig_status, sizeof rig_status, "Stop the transmission first"); return; }
    if (rig_busy()) { snprintf(rig_status, sizeof rig_status, "Rig: busy, try again in a moment"); return; }
    if (cfg_model <= 0 && rig_nmodels == 0 && rig_is_numeric(rig_filter)) { cfg_model = atoi(rig_filter); snprintf(cfg_model_name, sizeof cfg_model_name, "model %d", cfg_model); }
    if (cfg_cat == CAT_HAMLIB && cfg_model <= 0) { snprintf(rig_status, sizeof rig_status, "Select the radio model, then Apply"); config_save(); return; }
    rig_apply_async();                               /* in the background: the window keeps answering */
    config_save();
}
/* dialog frame: shadow, surface, title + hint */
/* the open dialog's frame: a key or click inside redraws only the dialog, not the whole window */
static int dlg_x, dlg_y, dlg_w, dlg_h, dlg_partial;
static void dialog_frame(int x, int y, int w, int h, const char *title, const char *hint)
{
    dlg_x = x; dlg_y = y; dlg_w = w; dlg_h = h;
    if (!dlg_partial) ui_shadow(x, y, w, h, 12, 26, 0.55);   /* the shadow is already there */
    ui_rrect(x, y, w, h, 12, c.menu, 1);
    ui_rrect_line(x, y, w, h, 12, c.menuline, 1);
    ui_text(F_TITLE, x + 20, y + 27, title, c.text);
    if (hint) ui_text(F_SMALL, x + w - 20 - ui_text_w(F_SMALL, hint), y + 26, hint, c.muted);
    ui_fill_a(x + 1, y + 38, w - 2, 1, RGB(255, 255, 255), 0.06);
}

static void lvl_open(void);
static void draw_rig_dialog(void)
{
    if (!rig_dlg) return;
    int dx = (width - DLG_W) / 2, dy = DLG_Y;
    dialog_frame(dx, dy, DLG_W, DLG_H, "Radio / CAT setup", "Tab: next field    Esc: close");
    ui_text(F_SMALL, dx + 20, dy + 63, "Callsign", c.muted); field_box(dx + 90, dy + 44, 120, 28, cfg.call, rig_focus == 0);
    /* TX keying: VOX, CAT (rigctld), or the RTS / DTR line of the serial port (as FreeDV's Serial Port PTT) */
    ui_text(F_SMALL, dx + 222, dy + 63, "PTT", c.muted);
    static const char *pn[6] = {"VOX", "CAT", "RTS", "DTR", "CM108", "GPIO"};
    for (int i = 0; i < 6; i++) button(dx + 252 + i * 61, dy + 44, 58, 28, pn[i], cfg_ptt == i);
    char hd[80]; snprintf(hd, sizeof hd, "Radio model - type to search   (%d of %d)", rig_nvis, rig_nmodels);
    ui_text(F_SMALL, dx + 20, dy + 100, hd, c.muted);
    field_box(dx + 20, dy + 108, 600, 28, rig_filter, rig_focus == 1);
    int ly = dy + 142;
    ui_rrect(dx + 20, ly, 601, DLG_ROWS * 22 + 5, 6, c.inset, 1);
    ui_rrect_line(dx + 20, ly, 601, DLG_ROWS * 22 + 5, 6, c.ctrl, 1);
    if (rig_nmodels == 0) ui_text_fit(F_SMALL, dx + 30, ly + 20, "No model list: rigctl not found. Install Hamlib, or type a model number and press Apply.", c.yellow, 580);
    for (int r = 0; r < DLG_ROWS; r++) {
        int i = rig_scroll + r; if (i >= rig_nvis) break;
        const RigModel *m = &rig_models[rig_vis[i]];
        if (m->id == cfg_model) ui_rrect(dx + 23, ly + 2 + r * 22, 586, 22, 5, c.blue, 1);
        char id[16]; snprintf(id, sizeof id, "%5d", m->id);
        ui_text(F_MONO, dx + 30, ly + 18 + r * 22, id, m->id == cfg_model ? RGB(220, 235, 255) : c.muted);
        ui_text_fit(F_REG, dx + 84, ly + 18 + r * 22, m->name, c.text, 520);
    }
    if (rig_nvis > DLG_ROWS) {   /* scroll bar: the thumb can be dragged, a click on the track jumps */
        int th = rig_sb_thumb();
        int ty = ly + 2 + (DLG_ROWS * 22 - th) * rig_scroll / (rig_nvis - DLG_ROWS);
        ui_rrect(dx + SB_X + 5, ly + 2, 6, DLG_ROWS * 22, 3, c.grid, 0.6);
        ui_rrect(dx + SB_X + 4, ty, 8, th, 4, rig_sb_drag ? c.accent : c.muted, 0.9);
    }
    ui_text(F_SMALL, dx + 20, dy + 340, "Selected", c.muted);
    ui_text_fit(F_BOLD, dx + 80, dy + 340, cfg_model > 0 ? cfg_model_name : "(none)", c.cyan, 290);
    if (cfg_cat == CAT_RIGCTLD || cfg_cat == CAT_FLRIG) ui_text_fit(F_SMALL, dx + 380, dy + 340, "(the model is set in the other program)", c.muted, 240);
    /* CAT (frequency, meters, scanning) on or off, apart from the PTT choice above, as in FreeDV */
    ui_text(F_SMALL, dx + 20, dy + 371, "Port", c.muted); field_box(dx + 60, dy + 352, 230, 28, cfg_port, rig_focus == 2);
    button(dx + 296, dy + 352, 54, 28, "List", rig_port_menu == 1);
    ui_text(F_SMALL, dx + 360, dy + 371, "Baud", c.muted);
    char bs[16]; if (cfg_baud > 0) snprintf(bs, sizeof bs, "%d", cfg_baud); else snprintf(bs, sizeof bs, "Default"); button(dx + 398, dy + 352, 84, 28, bs, 0);
    button(dx + 490, dy + 352, 130, 28, "Test PTT (1 s)", 0);
    col_t sc = strstr(rig_status, "OK") ? c.green : (strstr(rig_status, "fail") || strstr(rig_status, "not") || strstr(rig_status, "Select") || strstr(rig_status, "Stop")) ? c.yellow : c.muted;
    /* CAT: off, Hamlib through our own rigctld, or a rigctld / flrig that already runs */
    ui_text(F_SMALL, dx + 20, dy + 411, "CAT", c.muted);
    static const char *cn[4] = { "Off", "Hamlib", "rigctld", "flrig" };
    static const int cx_[4] = { 60, 114, 194, 274 }, cw_[4] = { 50, 76, 76, 60 };
    for (int i = 0; i < 4; i++) button(dx + cx_[i], dy + 392, cw_[i], 28, cn[i], cfg_cat == i);
    if (cfg_cat == CAT_RIGCTLD || cfg_cat == CAT_FLRIG) {
        ui_text(F_SMALL, dx + 346, dy + 411, "Server", c.muted);
        char ph[40]; snprintf(ph, sizeof ph, "127.0.0.1:%d", cfg_cat == CAT_FLRIG ? 12345 : 4532);
        field_box(dx + 396, dy + 392, 224, 28, cfg_server, rig_focus == 3);
        if (!cfg_server[0] && rig_focus != 3) ui_text(F_SMALL, dx + 404, dy + 411, ph, c.muted);
    } else ui_text_fit(F_SMALL, dx + 346, dy + 411, cfg_cat ? "Hamlib: the program runs its own rigctld" : "no frequency / mode control", c.muted, 274);
    /* where the PTT of the program's own is: another serial port, a CM108 chip, a GPIO line */
    ui_text(F_SMALL, dx + 20, dy + 451, "PTT on", c.muted);
    if (cfg_ptt >= PTT_RTS) {
        const char *ph = cfg_ptt == PTT_CM108 ? "/dev/hidraw0  (:4 = GPIO pin 4, default 3)" : cfg_ptt == PTT_GPIO ? "line, e.g. 17 or gpiochip4:17" : "(the CAT port above)";
        field_box(dx + 80, dy + 432, 470, 28, cfg_ptt_dev, rig_focus == 4);
        if (!cfg_ptt_dev[0] && rig_focus != 4) ui_text_fit(F_SMALL, dx + 88, dy + 451, ph, c.muted, 456);
        button(dx + 556, dy + 432, 64, 28, "List", rig_port_menu == 2);
    } else ui_text_fit(F_SMALL, dx + 80, dy + 451, cfg_ptt == PTT_CAT ? "the CAT program keys the radio" : "VOX: the radio keys itself on the audio", c.muted, 540);
    ui_text(F_SMALL, dx + 20, dy + 491, "TX level", c.muted);
    char lv_s[32]; snprintf(lv_s, sizeof lv_s, "%+.1f dB", cfg.tx_db);
    ui_text(F_BOLD, dx + 80, dy + 491, lv_s, c.text);
    button(dx + 170, dy + 472, 170, 28, "TX level wizard...", 0);
    /* lines kept high, e.g. a CAT interface powered from DTR (FreeDV's Force DTR / RTS) */
    ui_text(F_SMALL, dx + 358, dy + 491, "Keep on", c.muted);
    button(dx + 420, dy + 472, 96, 28, "DTR +V", cfg_force_dtr && cfg_ptt != PTT_DTR);
    button(dx + 522, dy + 472, 96, 28, "RTS +V", cfg_force_rts && cfg_ptt != PTT_RTS);
    ui_text(F_SMALL, dx + 20, dy + 531, "Repeater", c.muted);
    button(dx + 80, dy + 512, 200, 28, cfg.tone1750 == 1000 ? "1750 Hz tone: 1 s" : cfg.tone1750 ? "1750 Hz tone: 0.5 s" : "1750 Hz tone: off", cfg.tone1750 != 0);
    ui_text_fit(F_SMALL, dx + 292, dy + 531, "to open an FM repeater", c.muted, 160);
    button(dx + 458, dy + 512, 160, 28, cfg.update_check ? "Update check: on" : "Update check: off", cfg.update_check);
    ui_circle(dx + 344, dy + 581, 4, sc, 1);
    ui_text_fit(F_SMALL, dx + 354, dy + 586, rig_status, sc, DLG_W - 374);
    button_primary(dx + 20, dy + 568, 100, 28, "Apply"); button(dx + 130, dy + 568, 110, 28, "Disconnect", 0); button(dx + 250, dy + 568, 80, 28, "Close", 0);
    if (rig_port_menu) {   /* the serial ports found, over the dialog above the Port field */
        int n = port_menu_n(), my = dy + port_menu_y(), mw = 560;
        ui_shadow(dx + 60, my, mw, n * 22 + 10, 8, 16, 0.5);
        ui_rrect(dx + 60, my, mw, n * 22 + 10, 8, c.menu, 1);
        ui_rrect_line(dx + 60, my, mw, n * 22 + 10, 8, c.menuline, 1);
        for (int i = 0; i < n; i++) {
            int on = !strcmp(rig_ports[i], rig_port_menu == 2 ? cfg_ptt_dev : cfg_port), yy = my + 5 + i * 22;
            if (on) ui_rrect(dx + 64, yy, mw - 8, 22, 5, c.blue, 1);
            ui_text_fit(F_REG, dx + 74, yy + 16, rig_ports[i], c.text, mw - 28);
        }
    }
}static void rig_dlg_click(int bx, int by, int btn)
{
    int rx = bx - (width - DLG_W) / 2, ry = by - DLG_Y;
    if (btn == 4 || btn == 5) { rig_scroll += btn == 4 ? -3 : 3; if (rig_scroll > rig_nvis - DLG_ROWS) rig_scroll = rig_nvis - DLG_ROWS; if (rig_scroll < 0) rig_scroll = 0; return; }
    if (btn != 1) return;
    int dx0 = (width - DLG_W) / 2;
    if (rig_port_menu) {                                /* a port from the list, or a click away closes it */
        int n = port_menu_n(), my = port_menu_y();
        int tgt = rig_port_menu;                      /* 2: the PTT on field, 1: the CAT port */
        rig_port_menu = 0;
        if (hit(rx, ry, 60, my + 5, 560, n * 22)) {
            const char *v = rig_ports[(ry - my - 5) / 22];
            if (tgt == 2) snprintf(cfg_ptt_dev, sizeof cfg_ptt_dev, "%.90s", v); else snprintf(cfg_port, sizeof cfg_port, "%.90s", v);
            caret_buf = NULL;
        }
        return;
    }
    if (rig_nvis > DLG_ROWS && hit(rx, ry, SB_X, 142, SB_W + 2, DLG_ROWS * 22 + 4)) { rig_sb_drag = 1; rig_sb_set(ry); return; }
    if (hit(rx, ry, 90, 44, 120, 28)) { if (rig_focus == 0) field_click(F_REG, dx0 + 90, 120, cfg.call, bx); rig_focus = 0; }
    else if (hit(rx, ry, 252, 44, 6 * 61 - 3, 28) && (rx - 252) % 61 < 58) {   /* PTT: VOX / CAT / RTS / DTR / CM108 / GPIO, takes effect at once */
        int i = (rx - 252) / 61;
        if (tx_active()) snprintf(rig_status, sizeof rig_status, "Stop the transmission first");
        else if (i != cfg_ptt) {
            /* the PTT on field belongs to one kind: a serial port is no CM108 or GPIO line and
               the other way round - opening the wrong one could key the radio */
            int hid = strstr(cfg_ptt_dev, "hidraw") != NULL, ser = cfg_ptt_dev[0] && !hid && !strchr(cfg_ptt_dev, ':') && cfg_ptt_dev[0] == '/';
            int old_ser = cfg_ptt == PTT_RTS || cfg_ptt == PTT_DTR;
            if ((i == PTT_CM108 && !hid) || (i == PTT_GPIO && (hid || ser)) || ((i == PTT_RTS || i == PTT_DTR) && !old_ser && cfg_ptt_dev[0] && (hid || !ser)))
                cfg_ptt_dev[0] = 0;
            cfg_ptt = i;
            if (i == PTT_CAT && !cfg_cat) cfg_cat = CAT_HAMLIB;
            if (i >= PTT_CM108 && !cfg_ptt_dev[0]) {        /* not keyed: the device first */
                rig_focus = 4;
                snprintf(rig_status, sizeof rig_status, "%s", i == PTT_CM108 ? "Choose the CM108 device (List), then Apply" : "Type the GPIO line (e.g. 17), then Apply");
                config_save();
            } else rig_do_apply();
        }
    }
    else if (hit(rx, ry, 20, 108, 600, 28)) { if (rig_focus == 1) field_click(F_REG, dx0 + 20, 600, rig_filter, bx); rig_focus = 1; }
    else if (hit(rx, ry, 20, 142, 600, DLG_ROWS * 22 + 4)) { int i = rig_scroll + (ry - 142 - 2) / 22; if (i >= 0 && i < rig_nvis) { rig_select_vis(i); if (!cfg_cat) cfg_cat = CAT_HAMLIB; } }
    else if (ry >= 392 && ry < 420 && rx >= 60 && rx < 334) {   /* CAT: Off / Hamlib / rigctld / flrig */
        static const int cx_[4] = { 60, 114, 194, 274 }, cw_[4] = { 50, 76, 76, 60 };
        int i = -1; for (int k = 0; k < 4; k++) if (rx >= cx_[k] && rx < cx_[k] + cw_[k]) i = k;
        if (i < 0) return;
        if (i == CAT_OFF && cfg_ptt == PTT_CAT) snprintf(rig_status, sizeof rig_status, "PTT by CAT needs CAT: choose VOX, RTS or DTR first");
        else if (tx_active()) snprintf(rig_status, sizeof rig_status, "Stop the transmission first");
        else {
            cfg_cat = i;
            if (i == CAT_RIGCTLD || i == CAT_FLRIG) rig_focus = 3;
            if (i == CAT_HAMLIB && cfg_model <= 0) { snprintf(rig_status, sizeof rig_status, "Select the radio model, then Apply"); config_save(); }
            else rig_do_apply();
        }
    }
    else if (cfg_ptt >= PTT_RTS && hit(rx, ry, 80, 432, 470, 28)) { if (rig_focus == 4) field_click(F_REG, dx0 + 80, 470, cfg_ptt_dev, bx); rig_focus = 4; }
    else if (cfg_ptt >= PTT_RTS && hit(rx, ry, 556, 432, 64, 28)) {
        rig_scan_ptt_devs(cfg_ptt == PTT_CM108 ? 1 : cfg_ptt == PTT_GPIO ? 2 : 0);
        if (rig_nports == 0) snprintf(rig_status, sizeof rig_status, "%s", cfg_ptt == PTT_CM108 ? "No /dev/hidraw* found (CM108 sound card plugged in? access rights?)" :
                                      cfg_ptt == PTT_GPIO ? "No /dev/gpiochip* found" : "No serial ports found");
        else rig_port_menu = 2;
    }
    else if ((cfg_cat == CAT_RIGCTLD || cfg_cat == CAT_FLRIG) && hit(rx, ry, 396, 392, 224, 28)) { if (rig_focus == 3) field_click(F_REG, dx0 + 396, 224, cfg_server, bx); rig_focus = 3; }
    else if (hit(rx, ry, 60, 352, 230, 28)) { if (rig_focus == 2) field_click(F_REG, dx0 + 60, 230, cfg_port, bx); rig_focus = 2; }
    else if (hit(rx, ry, 490, 352, 130, 28)) {          /* key the radio for one second */
        if (tx_active()) snprintf(rig_status, sizeof rig_status, "Stop the transmission first");
        else if (rig_busy()) snprintf(rig_status, sizeof rig_status, "Rig: busy, try again in a moment");
        else if (cfg_ptt == PTT_VOX) snprintf(rig_status, sizeof rig_status, "Test PTT: PTT is VOX - choose CAT, RTS or DTR");
        else if (!rig_enabled && !rig_serial_ok()) snprintf(rig_status, sizeof rig_status, "Test PTT: the radio link is not running - Apply first");
        else rig_test_ptt_async();                   /* in the background: the window keeps answering */
    }
    else if (hit(rx, ry, 296, 352, 54, 28)) {
        rig_scan_ports();                               /* fresh: a cable may just have been plugged in */
#ifdef _WIN32
        if (rig_nports == 0) snprintf(rig_status, sizeof rig_status, "No serial (COM) ports found - type the port name");
#else
        if (rig_nports == 0) snprintf(rig_status, sizeof rig_status, "No serial ports found (/dev/ttyUSB*, /dev/ttyACM*, /dev/serial/by-id) - type or paste the path");
#endif
        else rig_port_menu = 1;
    }
    else if (hit(rx, ry, 398, 352, 84, 28)) { int k = 0; for (int i = 0; i < RIG_NBAUDS; i++) if (rig_bauds[i] == cfg_baud) k = i; cfg_baud = rig_bauds[(k + 1) % RIG_NBAUDS]; }
    else if (hit(rx, ry, 170, 472, 170, 28)) { rig_dlg_close(); lvl_open(); }
    else if (hit(rx, ry, 420, 472, 96, 28) || hit(rx, ry, 522, 472, 96, 28)) {   /* Keep on: DTR / RTS +V */
        int dtr = rx < 522;
        if ((dtr && cfg_ptt == PTT_DTR) || (!dtr && cfg_ptt == PTT_RTS)) snprintf(rig_status, sizeof rig_status, "%s is the PTT line: it cannot be kept on", dtr ? "DTR" : "RTS");
        else if (tx_active()) snprintf(rig_status, sizeof rig_status, "Stop the transmission first");
        else { if (dtr) cfg_force_dtr ^= 1; else cfg_force_rts ^= 1; if (cfg_cat || rig_own_ptt()) rig_do_apply(); else config_save(); }
    }
    else if (hit(rx, ry, 20, 568, 100, 28)) { if (!cfg_cat && (cfg_ptt == PTT_CAT || rig_is_numeric(rig_filter))) cfg_cat = CAT_HAMLIB; rig_do_apply(); }
    else if (hit(rx, ry, 130, 568, 110, 28)) { if (tx_active()) snprintf(rig_status, sizeof rig_status, "Stop the transmission first"); else { cfg_cat = 0; cfg_ptt = PTT_VOX; rig_do_apply(); } }
    else if (hit(rx, ry, 250, 568, 80, 28)) rig_dlg_close();
    else if (hit(rx, ry, 80, 512, 200, 28)) { cfg.tone1750 = cfg.tone1750 == 0 ? 500 : cfg.tone1750 == 500 ? 1000 : 0; config_save(); }
    else if (hit(rx, ry, 458, 512, 160, 28)) { cfg.update_check = !cfg.update_check; config_save(); }
}
static void rig_dlg_key(KeySym ks, const char *kb, int kl)
{
    if (ks == XK_Escape) { if (rig_port_menu) rig_port_menu = 0; else rig_dlg_close(); return; }
    rig_port_menu = 0;
    if (ks == XK_Tab || ks == XK_ISO_Left_Tab) { static const int ord[5] = { 0, 1, 2, 3, 4 }; (void)ord;
        for (int k = 0; k < 5; k++) {
            rig_focus = (rig_focus + (ks == XK_Tab ? 1 : 4)) % 5;
            if ((rig_focus != 3 || cfg_cat == CAT_RIGCTLD || cfg_cat == CAT_FLRIG) && (rig_focus != 4 || cfg_ptt >= PTT_RTS)) break;
        }
        return; }
    if (ks == XK_Return || ks == XK_KP_Enter) { if (!cfg_cat && (cfg_ptt == PTT_CAT || rig_is_numeric(rig_filter))) cfg_cat = CAT_HAMLIB; rig_do_apply(); return; }
    if (ks == XK_Up || ks == XK_Down || ks == XK_Prior || ks == XK_Next) {
        int i = rig_vis_index(), d = ks == XK_Up ? -1 : ks == XK_Down ? 1 : ks == XK_Prior ? -DLG_ROWS : DLG_ROWS;
        rig_select_vis(i < 0 ? (d > 0 ? 0 : rig_nvis - 1) : i + d); if (cfg_model > 0 && !cfg_cat) cfg_cat = CAT_HAMLIB;
        return;
    }
    size_t mx; char *f = rig_field(&mx);
    if (line_edit(f, mx, ks, kb, kl, rig_focus == 0 ? filt_call : filt_ascii) && rig_focus == 1) { rig_scroll = 0; rig_refilter(); }
}

/* ------------------------------------------------------------- FTP dialog */
#define FTPDLG_H 358
static void ftp_apply(void)
{
    ftp_cfg f; memset(&f, 0, sizeof f);
    snprintf(f.host, sizeof f.host, "%s", cfg.ftp_host);
    f.port = cfg.ftp_port;
    snprintf(f.user, sizeof f.user, "%s", cfg.ftp_user);
    snprintf(f.pass, sizeof f.pass, "%s", cfg.ftp_pass);
    snprintf(f.dir, sizeof f.dir, "%s", cfg.ftp_dir);
    f.latest = cfg.ftp_latest;
    f.tls = cfg.ftp_tls; f.verify = cfg.ftp_verify;
    ftp_config(&f, cfg.ftp_on && cfg.ftp_host[0]);
}
static void ftp_take_port(void) { int p = atoi(ftp_port_s); cfg.ftp_port = p > 0 && p < 65536 ? p : cfg.ftp_tls == 2 ? 990 : 21; }
/* plain / FTPS / implicit FTPS; the usual port goes with it unless another one was set */
static void ftp_set_tls(int m)
{
    ftp_take_port();
    if (m == 2 && cfg.ftp_port == 21) cfg.ftp_port = 990;
    if (m != 2 && cfg.ftp_port == 990) cfg.ftp_port = 21;
    cfg.ftp_tls = m;
    snprintf(ftp_port_s, sizeof ftp_port_s, "%d", cfg.ftp_port);
}
static void ftp_dlg_open(void) { snprintf(ftp_port_s, sizeof ftp_port_s, "%d", cfg.ftp_port); ftp_focus = cfg.ftp_host[0] ? 4 : 0; ftp_dlg = 1; }
static void ftp_dlg_close(void) { ftp_take_port(); config_save(); ftp_apply(); ftp_dlg = 0; }
static char *ftp_field(int i, size_t *max)
{
    switch (i) {
    case 0: *max = 120; return cfg.ftp_host;
    case 1: *max = 6; return ftp_port_s;
    case 2: *max = 60; return cfg.ftp_user;
    case 3: *max = 60; return cfg.ftp_pass;
    default: *max = 190; return cfg.ftp_dir;
    }
}
/* the password field: stars, the caret where it is in the real text */
static void field_box_mask(int x, int y, int w, int h, const char *s, int focus)
{
    char m[80]; size_t n = strlen(s); if (n >= sizeof m) n = sizeof m - 1;
    memset(m, '*', n); m[n] = 0;
    if (focus) ui_rrect_line(x - 2, y - 2, w + 5, h + 5, 7, c.accent, 0.35);
    ui_rrect(x, y, w + 1, h + 1, 5, c.inset, 1);
    ui_rrect_line(x, y, w + 1, h + 1, 5, focus ? c.accent : c.ctrl, 1);
    size_t cur = focus ? caret_get(s) : n; if (cur > n) cur = n;
    size_t st = field_start(F_REG, m, cur, w - 16);
    ui_text_fit(F_REG, x + 7, y + h / 2 + 5, m + st, c.text, w - 14);
    if (focus) fill(x + 8 + sub_w(F_REG, m, st, cur), y + 6, 1, h - 11, c.accent);
}
static void draw_ftp_dialog(void)
{
    if (!ftp_dlg) return;
    int dx = (width - DLG_W) / 2, dy = DLG_Y;
    dialog_frame(dx, dy, DLG_W, FTPDLG_H, cfg.ftp_tls ? "Picture upload (FTPS)" : "Picture upload (FTP)", "Tab: next field    Esc: close");
    ui_text(F_SMALL, dx + 20, dy + 63, "Upload", c.muted);
    button(dx + 90, dy + 44, 80, 28, "Off", !cfg.ftp_on); button(dx + 176, dy + 44, 250, 28, "On - every received picture", cfg.ftp_on);
    ui_text(F_SMALL, dx + 20, dy + 107, "Server", c.muted); field_box(dx + 90, dy + 88, 330, 28, cfg.ftp_host, ftp_focus == 0);
    ui_text(F_SMALL, dx + 440, dy + 107, "Port", c.muted); field_box(dx + 480, dy + 88, 80, 28, ftp_port_s, ftp_focus == 1);
    ui_text(F_SMALL, dx + 20, dy + 147, "User", c.muted); field_box(dx + 90, dy + 128, 200, 28, cfg.ftp_user, ftp_focus == 2);
    ui_text(F_SMALL, dx + 310, dy + 147, "Password", c.muted); field_box_mask(dx + 380, dy + 128, 180, 28, cfg.ftp_pass, ftp_focus == 3);
    ui_text(F_SMALL, dx + 20, dy + 187, "Folder", c.muted); field_box(dx + 90, dy + 168, 470, 28, cfg.ftp_dir, ftp_focus == 4);
    ui_text(F_SMALL, dx + 20, dy + 227, "Security", c.muted);
    button(dx + 90, dy + 208, 100, 28, "Plain FTP", cfg.ftp_tls == 0);
    button(dx + 196, dy + 208, 80, 28, "FTPS", cfg.ftp_tls == 1);
    button(dx + 282, dy + 208, 130, 28, "Implicit FTPS", cfg.ftp_tls == 2);
    if (cfg.ftp_tls) button(dx + 420, dy + 208, 140, 28, cfg.ftp_verify ? "Cert check: on" : "Cert check: off", cfg.ftp_verify);
    button(dx + 90, dy + 248, 170, 28, cfg.ftp_latest ? "latest.png: on" : "latest.png: off", cfg.ftp_latest);
    ui_text_fit(F_SMALL, dx + 272, dy + 267, "the newest picture also as latest.png (for a web page)", c.muted, DLG_W - 292);
    char st[200]; int pend = 0;
    int code = ftp_status(st, sizeof st, &pend);
    if (!st[0]) snprintf(st, sizeof st, "%s", cfg.ftp_on ? "Waiting for a picture" : "Uploading is off - the folder is created when missing");
    col_t sc = code < 0 ? c.red : code > 0 ? c.yellow : strstr(st, "go to") || strstr(st, "uploaded") ? c.green : c.muted;
    ui_circle(dx + 24, dy + 298, 4, sc, 1);
    ui_text_fit(F_SMALL, dx + 34, dy + 303, st, sc, DLG_W - 54);
    button_primary(dx + 20, dy + 316, 100, 28, "Save"); button(dx + 130, dy + 316, 100, 28, "Test", 0); button(dx + 240, dy + 316, 80, 28, "Close", 0);
    ui_text_fit(F_SMALL, dx + 340, dy + 335, cfg.ftp_tls ? "Password and pictures go encrypted"
                                                          : "Not encrypted - choose FTPS if your host has it", c.muted, DLG_W - 360);
}
static void ftp_dlg_click(int bx, int by, int btn)
{
    if (btn != 1) return;
    int dx0 = (width - DLG_W) / 2, rx = bx - dx0, ry = by - DLG_Y;
    static const int fx[5] = { 90, 480, 90, 380, 90 }, fy[5] = { 88, 88, 128, 128, 168 }, fw[5] = { 330, 80, 200, 180, 470 };
    for (int i = 0; i < 5; i++) if (hit(rx, ry, fx[i], fy[i], fw[i], 28)) {
        size_t mx; char *f = ftp_field(i, &mx);
        if (ftp_focus == i && i != 3) field_click(F_REG, dx0 + fx[i], fw[i], f, bx);
        else caret_buf = NULL;
        ftp_focus = i; return;
    }
    if (hit(rx, ry, 90, 44, 80, 28)) { cfg.ftp_on = 0; ftp_take_port(); config_save(); ftp_apply(); }
    else if (hit(rx, ry, 176, 44, 250, 28)) { cfg.ftp_on = 1; ftp_take_port(); config_save(); ftp_apply(); }
    else if (hit(rx, ry, 90, 208, 100, 28)) ftp_set_tls(0);
    else if (hit(rx, ry, 196, 208, 80, 28)) ftp_set_tls(1);
    else if (hit(rx, ry, 282, 208, 130, 28)) ftp_set_tls(2);
    else if (cfg.ftp_tls && hit(rx, ry, 420, 208, 140, 28)) cfg.ftp_verify = !cfg.ftp_verify;
    else if (hit(rx, ry, 90, 248, 170, 28)) cfg.ftp_latest = !cfg.ftp_latest;
    else if (hit(rx, ry, 20, 316, 100, 28)) { ftp_take_port(); config_save(); ftp_apply(); }
    else if (hit(rx, ry, 130, 316, 100, 28)) { ftp_take_port(); config_save(); ftp_apply(); ftp_test(); }
    else if (hit(rx, ry, 240, 316, 80, 28)) ftp_dlg_close();
}
static int filt_host(char *ch) { return *ch > 32 && *ch <= 126; }
static void ftp_dlg_key(KeySym ks, const char *kb, int kl)
{
    if (ks == XK_Escape) { ftp_dlg_close(); return; }
    if (ks == XK_Tab) { ftp_focus = (ftp_focus + 1) % 5; caret_buf = NULL; return; }
    if (ks == XK_ISO_Left_Tab) { ftp_focus = (ftp_focus + 4) % 5; caret_buf = NULL; return; }
    if (ks == XK_Return || ks == XK_KP_Enter) { ftp_take_port(); config_save(); ftp_apply(); return; }
    size_t mx; char *f = ftp_field(ftp_focus, &mx);
    line_edit(f, mx, ks, kb, kl, ftp_focus == 1 ? filt_digit : ftp_focus == 3 || ftp_focus == 4 ? filt_ascii : filt_host);
}

/* ------------------------------------------------------- TX level wizard */
/* A steady tone goes out while its level rises step by step; the radio's ALC
 * and power meters are read over CAT, and the level stops just below the
 * point where the ALC starts to act (taken over from FT-8 Next). Without CAT
 * meters (or with VOX) the level is set by hand while watching the radio. */
#define LVL_H 486
#define LVL_STEP_S   1.3        /* one level per step: the sound card's buffer (Windows ~0.75 s) + ALC + CAT */
#define LVL_SETTLE_S 0.85       /* meter readings this soon after a change are ignored */
#define LVL_FIRST_S  1.5        /* PTT switching and the first CAT round trip */
#define LVL_MIN (-40.0)
#define LVL_MAX 6.0
static int lvl_dlg = 0, lvl_mode = 0;              /* mode: 0 idle, 1 automatic search, 2 manual */
static int lvl_onair = 0;                          /* the level tone reached the air (tx_state 2) */
static double lvl_db;                              /* the level shown / tried */
static txl_search lvl_s;
static double lvl_t;                               /* when the current step started (0: not yet on the air) */
static unsigned lvl_seen;                          /* meter readings taken */
static double lvl_alc, lvl_swr, lvl_pw; static int lvl_npw, lvl_nrd;   /* the step's readings */
static double lvl_peak;                            /* highest power reading of this run */
static char lvl_msg[400]; static col_t lvl_msgc;
/* the newest meter reading (meter thread -> UI) */
typedef struct { unsigned seq; int has[4]; double v[4]; } lvl_meters;   /* ALC, power 0..1, watts, SWR */
static lvl_meters lvl_m;
static pthread_mutex_t lvl_m_mutex = PTHREAD_MUTEX_INITIALIZER;
static atomic_int lvl_gen = 0;                     /* a meter thread runs while its number is the current one */

static void *lvl_meter_worker(void *arg)
{
    int gen = (int)(intptr_t)arg;
    static const char *nm[4] = { "ALC", "RFPOWER_METER", "RFPOWER_METER_WATTS", "SWR" };
    int bad[4] = { 0 };
    while (atomic_load(&lvl_gen) == gen) {
        lvl_meters m; memset(&m, 0, sizeof m);
        for (int k = 0; k < 4; k++) {
            if (bad[k] >= 3) continue;                /* this radio does not report it */
            int r = rig_get_level(nm[k], &m.v[k]);
            if (r == 0) { m.has[k] = 1; bad[k] = 0; } else if (r == -2) bad[k]++;
            if (atomic_load(&lvl_gen) != gen) return NULL;
        }
        pthread_mutex_lock(&lvl_m_mutex);
        m.seq = lvl_m.seq + 1; lvl_m = m;
        pthread_mutex_unlock(&lvl_m_mutex);
        msleep_ms(150);
    }
    return NULL;
}
static void lvl_set_msg(col_t col, const char *m) { snprintf(lvl_msg, sizeof lvl_msg, "%s", m); lvl_msgc = col; }
static void lvl_set_db(double db)
{
    if (db < LVL_MIN) db = LVL_MIN;
    if (db > LVL_MAX) db = LVL_MAX;
    lvl_db = round(db * 10) / 10;
    atomic_store(&lvl_gain_cdb, (int)lround(lvl_db * 100));
}
static void lvl_stop(void)
{
    atomic_fetch_add(&lvl_gen, 1);                 /* the meter thread ends */
    if (lvl_mode && tx_active() && tx_kind == 4) atomic_store(&tx_abort, 1);
    lvl_mode = 0;
}
static void lvl_open(void)
{
    if (tx_active()) { tx_set_msg("Wait for the end of the transmission (or abort)"); return; }
    lvl_dlg = 1; lvl_mode = 0; lvl_peak = 0;
    lvl_set_db(cfg.tx_db);
    pthread_mutex_lock(&lvl_m_mutex); memset(&lvl_m, 0, sizeof lvl_m); pthread_mutex_unlock(&lvl_m_mutex);
    lvl_seen = 0;
    if (rig_enabled) lvl_set_msg(c.muted, "Press Automatic to start. Esc stops the tone at once.");
    else lvl_set_msg(c.yellow, "No CAT link to the radio (Radio: VOX), so only Manual works: watch the ALC meter on the radio. For Automatic, set up the radio with CAT first.");
}
static void lvl_close(void) { lvl_stop(); lvl_dlg = 0; }
static void lvl_start(int mode)
{
    if (tx_active()) { lvl_set_msg(c.yellow, "Wait for the end of the transmission first."); return; }
    if (mode == 1 && !rig_enabled) return;
    txl_params p; txl_defaults(&p);
    p.min_db = LVL_MIN; p.max_db = LVL_MAX;
    if (mode == 1) { txl_init(&lvl_s, &p); lvl_set_db(lvl_s.gain); }
    else lvl_set_db(lvl_db);
    lvl_mode = mode; lvl_onair = 0; lvl_t = 0; lvl_peak = 0;
    lvl_alc = lvl_swr = -1; lvl_pw = 0; lvl_npw = lvl_nrd = 0;
    pthread_mutex_lock(&lvl_m_mutex); memset(&lvl_m, 0, sizeof lvl_m); pthread_mutex_unlock(&lvl_m_mutex);
    lvl_seen = 0;
    if (rig_enabled) {
        pthread_t th; int gen = atomic_fetch_add(&lvl_gen, 1) + 1;
        if (pthread_create(&th, NULL, lvl_meter_worker, (void *)(intptr_t)gen) == 0) pthread_detach(th);
    }
    lvl_set_msg(c.tx, mode == 1 ? "On the air: the level rises step by step..."
                               : "On the air. Raise the level until the radio's ALC meter just starts to move, then go back 1-2 dB to where it stays still. Then Apply.");
    tx_kind = 4; tx_set_msg(""); atomic_store(&tx_req, 1);
}
static void lvl_finish(void)
{
    char m[400], db[16];
    lvl_stop();
    double r = lvl_s.result;
    snprintf(db, sizeof db, "%+.1f dB", r);
    col_t col = c.green;
    switch (lvl_s.reason) {
    case TXL_R_ALC_KNEE:
        snprintf(m, sizeof m, "Done: %s. The ALC started to act 1 dB higher, so the level stays just below it. Press Apply to keep it.", db); break;
    case TXL_R_POWER_PLATEAU:
        if (txl_had_alc(&lvl_s)) snprintf(m, sizeof m, "Done: %s. Here the output reaches about 90 %% of its peak; above it the power does not grow, the signal would only be distorted. Press Apply to keep it.", db);
        else snprintf(m, sizeof m, "Done: %s. The radio gave no ALC reading; here the output reaches about 90 %% of its peak, above it the power does not grow. Press Apply to keep it.", db);
        break;
    case TXL_R_MAX_DRIVE:
        col = c.yellow;
        snprintf(m, sizeof m, "Even the highest level (%+.0f dB, full scale) did not move the ALC or fill the output. Raise the sound card's output volume (%s) or the radio's DATA / USB input level menu, then run it again.",
                 LVL_MAX,
#ifdef _WIN32
                 "Windows sound settings: the radio's USB audio CODEC"
#else
                 "pavucontrol or alsamixer: the radio's USB audio CODEC"
#endif
                 ); break;
    case TXL_R_NO_OUTPUT:
        col = c.red; snprintf(m, sizeof m, "No output power was measured. Check that the PTT works and that the radio takes its audio from the rear DATA / USB input."); break;
    case TXL_R_HIGH_SWR:
        col = c.red; snprintf(m, sizeof m, "Stopped: high SWR. Check the antenna or the tuner before you transmit!"); break;
    case TXL_R_NO_METERS:
        col = c.yellow; snprintf(m, sizeof m, "The radio reports neither ALC nor power over CAT. Use Manual and watch the ALC meter on the radio."); break;
    case TXL_R_TOO_HOT:
        col = c.yellow;
        snprintf(m, sizeof m, "The ALC acts even at the lowest level: the sound card's output is too loud. Turn down the radio's USB audio CODEC volume (%s), then run it again.",
#ifdef _WIN32
                 "Windows sound settings"
#else
                 "pavucontrol or alsamixer"
#endif
                 ); break;
    default: m[0] = 0;
    }
    lvl_set_msg(col, m);
    if (lvl_s.state == TXL_DONE || lvl_s.reason == TXL_R_TOO_HOT) lvl_set_db(r);
}
/* called every loop; 1: the dialog has to be drawn again */
static int lvl_tick(void)
{
    if (!lvl_dlg || !lvl_mode) return 0;
    int chg = 0;
    double now = mono_now();
    int st = atomic_load(&tx_state);
    if (!lvl_onair) {
        if (st == 2 && tx_kind == 4) { lvl_onair = 1; lvl_t = now + LVL_FIRST_S - LVL_STEP_S; chg = 1; }
        else if (!tx_active()) {                  /* PTT or sound card error: the reason is in the TX message */
            char tm[130]; pthread_mutex_lock(&tx_msg_mutex); snprintf(tm, sizeof tm, "%s", tx_msg); pthread_mutex_unlock(&tx_msg_mutex);
            lvl_stop(); lvl_set_msg(c.red, tm[0] ? tm : "The transmission did not start."); return 1;
        }
        return chg;
    }
    if (!tx_active()) {                           /* the tone ended by itself (time limit) */
        int was_auto = lvl_mode == 1;
        lvl_stop();
        lvl_set_msg(c.yellow, was_auto ? "Safety stop: the level tone was on the air too long." : "The level tone ended (safety limit). Start it again if needed.");
        return 1;
    }
    lvl_meters m;
    pthread_mutex_lock(&lvl_m_mutex); m = lvl_m; pthread_mutex_unlock(&lvl_m_mutex);
    if (m.seq != lvl_seen) {
        lvl_seen = m.seq; chg = 1;
        double pw = m.has[2] ? m.v[2] : m.has[1] ? m.v[1] : NAN;
        if (!isnan(pw) && pw > lvl_peak) lvl_peak = pw;
        if (lvl_mode == 1 && now - lvl_t >= LVL_SETTLE_S) {
            if (m.has[0] && m.v[0] > lvl_alc) lvl_alc = m.v[0];
            if (m.has[3] && m.v[3] > lvl_swr) lvl_swr = m.v[3];
            if (!isnan(pw)) { lvl_pw += pw; lvl_npw++; }
            lvl_nrd++;
        }
    }
    if (lvl_mode == 1 && now - lvl_t >= LVL_STEP_S && (lvl_nrd > 0 || now - lvl_t >= LVL_STEP_S + 1.5)) {
        txl_sample s; memset(&s, 0, sizeof s);
        s.gain_db = lvl_s.gain;
        if (lvl_alc >= 0) { s.has_alc = 1; s.alc = lvl_alc; }
        if (lvl_swr >= 0) { s.has_swr = 1; s.swr = lvl_swr; }
        if (lvl_npw) { s.has_power = 1; s.power = lvl_pw / lvl_npw; }
        lvl_alc = lvl_swr = -1; lvl_pw = 0; lvl_npw = lvl_nrd = 0;
        if (txl_feed(&lvl_s, &s) == TXL_RUNNING) {
            lvl_set_db(lvl_s.gain); lvl_t = now;
            char t[120]; snprintf(t, sizeof t, "On the air: step %d, trying %+.1f dB...", lvl_s.n + 1, lvl_s.gain);
            lvl_set_msg(c.tx, t);
        } else lvl_finish();
        chg = 1;
    }
    return chg;
}
/* a horizontal meter: frac 0..1 */
static void lvl_bar(int x, int y, int w, double frac, col_t col)
{
    ui_rrect(x, y, w, 16, 5, c.inset, 1);
    ui_rrect_line(x, y, w, 16, 5, c.ctrl, 1);
    if (frac > 0) { int fw = (int)lround((w - 4) * (frac > 1 ? 1 : frac)); if (fw >= 3) ui_rrect(x + 2, y + 2, fw, 12, 4, col, 1); }
}
/* word wrapped text, returns the y after the last line */
static int text_wrap(int font, int x, int y, int w, const char *s, col_t col, int lh)
{
    char line[300];
    while (*s) {
        int n = 0, cut = 0;
        while (s[n] && s[n] != '\n') {
            if (s[n] == ' ') { memcpy(line, s, n); line[n] = 0; if (ui_text_w(font, line) > w && cut) break; cut = n; }
            n++; if (n >= (int)sizeof line - 1) break;
        }
        memcpy(line, s, n); line[n] = 0;
        if ((s[n] && s[n] != '\n') || ui_text_w(font, line) > w) { if (cut) n = cut; }
        memcpy(line, s, n); line[n] = 0;
        ui_text_fit(font, x, y, line, col, w);
        y += lh; s += n;
        while (*s == ' ' || *s == '\n') s++;
    }
    return y;
}
#define LVL_BX 110                                 /* bars: x and width inside the dialog */
#define LVL_BW 400
static void draw_lvl_dialog(void)
{
    if (!lvl_dlg) return;
    int dx = (width - DLG_W) / 2, dy = DLG_Y, w = DLG_W;
    dialog_frame(dx, dy, w, LVL_H, "TX level wizard", lvl_mode ? "Esc: stop the tone" : "Esc: close");
    int y = text_wrap(F_SMALL, dx + 20, dy + 62, w - 40,
        "Sends a steady tone and raises its level step by step while it reads the radio's ALC and power meters over CAT. "
        "It stops just below the point where the ALC starts to act: a clean picture signal at nearly the set power.", c.text, 18);
    y = text_wrap(F_SMALL, dx + 20, y + 6, w - 40,
        "Before you start: antenna or dummy load on the radio, a free frequency (up to about 40 s on the air), "
        "the wanted power set on the radio, USB / DATA mode.", c.muted, 18);
    (void)y;
    int ry = dy + 172;
    char b[64];
    /* level: < bar > value */
    ui_text(F_SMALL, dx + 20, ry + 19, "TX level", c.muted);
    button(dx + LVL_BX - 34, ry + 1, 28, 26, "<", 0);
    ui_rrect(dx + LVL_BX, ry + 4, LVL_BW, 20, 6, c.inset, 1);
    ui_rrect_line(dx + LVL_BX, ry + 4, LVL_BW, 20, 6, c.ctrl, 1);
    { int px = dx + LVL_BX + (int)lround((lvl_db - LVL_MIN) / (LVL_MAX - LVL_MIN) * LVL_BW);
      int zx = dx + LVL_BX + (int)lround((0 - LVL_MIN) / (LVL_MAX - LVL_MIN) * LVL_BW);
      if (px - dx - LVL_BX >= 6) ui_rrect(dx + LVL_BX + 2, ry + 6, px - dx - LVL_BX - 2, 16, 5, lvl_mode ? c.tx : c.accent, 0.85);
      ui_fill_a(zx, ry + 2, 1, 24, RGB(255, 255, 255), 0.5);
      ui_circle(px, ry + 14, 8, RGB(230, 237, 243), 1); }
    button(dx + LVL_BX + LVL_BW + 6, ry + 1, 28, 26, ">", 0);
    snprintf(b, sizeof b, "%+.1f dB", lvl_db);
    ui_text(F_BOLD, dx + LVL_BX + LVL_BW + 44, ry + 19, b, c.text);
    ui_text(F_SMALL, dx + LVL_BX - 2, ry + 40, "-40", c.muted);
    { int zx = dx + LVL_BX + (int)lround((0 - LVL_MIN) / (LVL_MAX - LVL_MIN) * LVL_BW);
      ui_text(F_SMALL, zx - ui_text_w(F_SMALL, "0 (normal)") / 2, ry + 40, "0 (normal)", c.muted); }
    ui_text(F_SMALL, dx + LVL_BX + LVL_BW - ui_text_w(F_SMALL, "+6") + 2, ry + 40, "+6", c.muted);
    /* meters */
    lvl_meters m;
    pthread_mutex_lock(&lvl_m_mutex); m = lvl_m; pthread_mutex_unlock(&lvl_m_mutex);
    int live = lvl_mode && m.seq;
    int my = ry + 56;
    ui_text(F_SMALL, dx + 20, my + 13, "ALC", c.muted);
    lvl_bar(dx + LVL_BX, my, LVL_BW, live && m.has[0] ? m.v[0] : 0, live && m.has[0] && m.v[0] >= 0.10 ? c.red : c.green);
    if (live && m.has[0]) snprintf(b, sizeof b, "%.0f %%", 100 * m.v[0]); else snprintf(b, sizeof b, "-");
    ui_text(F_REG, dx + LVL_BX + LVL_BW + 12, my + 13, b, c.text);
    my += 26;
    ui_text(F_SMALL, dx + 20, my + 13, "Power", c.muted);
    double pw = m.has[2] ? m.v[2] : m.has[1] ? m.v[1] : NAN;
    double frac = live && !isnan(pw) && lvl_peak > 0 ? pw / lvl_peak : 0;
    lvl_bar(dx + LVL_BX, my, LVL_BW, frac, c.cyan);
    if (live && !isnan(pw)) {
        if (m.has[2]) snprintf(b, sizeof b, "%.0f %%  (%.0f W)", 100 * frac, m.v[2]); else snprintf(b, sizeof b, "%.0f %%", 100 * frac);
    } else snprintf(b, sizeof b, "-");
    ui_text_fit(F_REG, dx + LVL_BX + LVL_BW + 12, my + 13, b, c.text, w - LVL_BX - LVL_BW - 32);
    my += 26;
    ui_text(F_SMALL, dx + 20, my + 13, "SWR", c.muted);
    if (live && m.has[3]) snprintf(b, sizeof b, "%.1f", m.v[3]); else snprintf(b, sizeof b, "-");
    ui_text(F_REG, dx + LVL_BX, my + 13, b, live && m.has[3] && m.v[3] > 3.0 ? c.red : c.text);
    ui_text_fit(F_SMALL, dx + LVL_BX + 60, my + 13, rig_enabled ? "power: share of the highest reading (only the ratio counts)" : "meters need CAT (Radio dialog)", c.muted, w - LVL_BX - 80);
    /* state */
    int sy = my + 34;
    ui_fill_a(dx + 20, sy - 10, w - 40, 1, RGB(255, 255, 255), 0.06);
    if (lvl_mode == 1 && lvl_onair) {             /* progress of the search over the whole level range */
        double f = (lvl_s.gain - lvl_s.p.start_db) / (LVL_MAX - lvl_s.p.start_db);
        lvl_bar(dx + 20, sy, w - 40, f < 0.03 ? 0.03 : f, c.tx);
        sy += 26;
    }
    ui_circle(dx + 24, sy + 9, 4, lvl_msgc, 1);
    text_wrap(F_SMALL, dx + 34, sy + 14, w - 54, lvl_msg, lvl_msgc, 18);
    /* buttons */
    int by = dy + LVL_H - 46;
    if (rig_enabled) button(dx + 20, by, 120, 28, lvl_mode == 1 ? "Searching..." : "Automatic", lvl_mode == 0);
    button(dx + (rig_enabled ? 146 : 20), by, 90, 28, "Manual", lvl_mode == 2);
    button(dx + (rig_enabled ? 242 : 116), by, 80, 28, "Stop", 0);
    snprintf(b, sizeof b, "now %+.1f dB", cfg.tx_db);
    ui_text_fit(F_SMALL, dx + (rig_enabled ? 334 : 208), by + 19, b, c.muted, 110);
    button(dx + w - 200, by, 90, 28, "Apply", lvl_mode == 0 && fabs(lvl_db - cfg.tx_db) > 0.05);
    button(dx + w - 104, by, 84, 28, "Cancel", 0);
}
static void lvl_apply(void) { lvl_stop(); cfg.tx_db = lvl_db; config_save(); lvl_dlg = 0; char m[80]; snprintf(m, sizeof m, "TX level %+.1f dB saved", cfg.tx_db); tx_set_msg(m); }
static void lvl_nudge(double d) { if (lvl_mode == 1) return; lvl_set_db(lvl_db + d); }
static void lvl_dlg_click(int bx, int by, int btn)
{
    if (btn == 4 || btn == 5) { lvl_nudge(btn == 4 ? 0.5 : -0.5); return; }
    if (btn != 1) return;
    int dx = (width - DLG_W) / 2, rx = bx - dx, ry = by - DLG_Y, w = DLG_W;
    int lb = LVL_H - 46;
    if (hit(rx, ry, LVL_BX - 34, 173, 28, 26)) lvl_nudge(-0.5);
    else if (hit(rx, ry, LVL_BX + LVL_BW + 6, 173, 28, 26)) lvl_nudge(0.5);
    else if (hit(rx, ry, LVL_BX, 172, LVL_BW, 28)) { if (lvl_mode != 1) lvl_set_db(LVL_MIN + (rx - LVL_BX) * (LVL_MAX - LVL_MIN) / LVL_BW); }
    else if (rig_enabled && hit(rx, ry, 20, lb, 120, 28)) { if (!lvl_mode) lvl_start(1); }
    else if (hit(rx, ry, rig_enabled ? 146 : 20, lb, 90, 28)) { if (!lvl_mode) lvl_start(2); }
    else if (hit(rx, ry, rig_enabled ? 242 : 116, lb, 80, 28)) { if (lvl_mode) { lvl_stop(); lvl_set_msg(c.muted, "Stopped."); } }
    else if (hit(rx, ry, w - 200, lb, 90, 28)) lvl_apply();
    else if (hit(rx, ry, w - 104, lb, 84, 28)) lvl_close();
}
static void lvl_dlg_key(KeySym ks)
{
    if (ks == XK_Escape) { if (lvl_mode) { lvl_stop(); lvl_set_msg(c.muted, "Stopped."); } else lvl_close(); }
    else if (ks == XK_Left || ks == XK_Down) lvl_nudge(-0.5);
    else if (ks == XK_Right || ks == XK_Up) lvl_nudge(0.5);
    else if (ks == XK_Prior) lvl_nudge(3);
    else if (ks == XK_Next) lvl_nudge(-3);
    else if ((ks == XK_Return || ks == XK_KP_Enter) && !lvl_mode) lvl_apply();
}
static void lvl_motion(int bx, int by)
{
    int rx = bx - (width - DLG_W) / 2, ry = by - DLG_Y;
    if (lvl_mode != 1 && ry >= 160 && ry < 212 && rx >= LVL_BX - 10 && rx < LVL_BX + LVL_BW + 10) lvl_set_db(LVL_MIN + (rx - LVL_BX) * (LVL_MAX - LVL_MIN) / LVL_BW);
}

/* ------------------------------------------------------------- log dialog */
static void draw_log_dialog(void);
static void draw_wl_dialog(void);
#define DLG_LH 420
#define LROWS 12
static void draw_log_dialog(void)
{
    if (!log_dlg) return;
    int dx = (width - DLG_W) / 2, dy = DLG_Y;
    char h[80]; snprintf(h, sizeof h, "QSO log  -  %d QSO%s", nqso, nqso == 1 ? "" : "s");
    dialog_frame(dx, dy, DLG_W, DLG_LH, h, NULL);
    ui_text_fit(F_SMALL, dx + 20 + ui_text_w(F_TITLE, h) + 14, dy + 26, short_path(log_path), c.muted, DLG_W - 60 - ui_text_w(F_TITLE, h));
    ui_text(F_MONO, dx + 28, dy + 53, "Date       UTC    Call        Band  Mode  RST      Comment", c.muted);
    for (int r = 0; r < LROWS; r++) {
        int k = nqso - 1 - (log_scroll + r); if (k < 0) break;
        const Qso *q = &qsos[k]; int y = dy + 58 + r * 24;
        if (log_scroll + r == log_sel) ui_rrect(dx + 20, y, 600, 23, 5, c.blue, 1);
        else if (r & 1) ui_rrect(dx + 20, y, 600, 23, 5, RGB(255, 255, 255), 0.025);
        char row[200], d[12] = "", tm[8] = "";
        if (strlen(q->date) == 8) snprintf(d, sizeof d, "%.4s-%.2s-%.2s", q->date, q->date + 4, q->date + 6);
        if (strlen(q->time_on) >= 4) snprintf(tm, sizeof tm, "%.2s:%.2s", q->time_on, q->time_on + 2);
        snprintf(row, sizeof row, "%-10s %-5s  %-11.11s %-5.5s %-5.5s %3.3s/%-3.3s  %.18s", d, tm, q->call, q->band, q->mode, q->rst_s, q->rst_r, q->comment);
        ui_text_fit(F_MONO, dx + 28, y + 16, row, c.text, 586);
    }
    if (nqso == 0) ui_text(F_REG, dx + 28, dy + 84, "No QSOs logged yet.", c.muted);
    button(dx + 20, dy + 382, 170, 28, log_confirm ? "Really delete?" : "Delete selected", log_confirm);
    button_primary(dx + 200, dy + 382, 80, 28, "Close");
    button(dx + 290, dy + 382, 100, 28, "Wavelog...", 0);
    ui_text(F_SMALL, dx + 404, dy + 401, "Up / Down / wheel: scroll    Esc: close", c.muted);
}static void log_dlg_select(int d)
{
    log_sel += d; if (log_sel >= nqso) log_sel = nqso - 1; if (log_sel < 0) log_sel = 0;
    if (log_sel < log_scroll) log_scroll = log_sel;
    if (log_sel >= log_scroll + LROWS) log_scroll = log_sel - LROWS + 1;
    log_confirm = 0;
}
/* ------------------------------------------------------------- Wavelog upload */
#define WLDLG_H 300
static void wl_apply(void)
{
    wl_cfg w; memset(&w, 0, sizeof w);
    snprintf(w.url, sizeof w.url, "%s", cfg.wl_url);
    snprintf(w.key, sizeof w.key, "%s", cfg.wl_key);
    snprintf(w.station, sizeof w.station, "%s", cfg.wl_station);
    wl_config(&w, cfg.wl_on);
}
static void wl_save(void) { config_save(); wl_apply(); }
static void wl_dlg_open(void) { log_dlg = 0; wl_focus = cfg.wl_url[0] ? 2 : 0; caret_buf = NULL; wl_dlg = 1; }
static void wl_dlg_close(void) { wl_save(); wl_dlg = 0; }
static char *wl_field(int i, size_t *max)
{
    switch (i) {
    case 0: *max = 190; return cfg.wl_url;
    case 1: *max = 62; return cfg.wl_key;
    default: *max = 10; return cfg.wl_station;
    }
}
static void draw_wl_dialog(void)
{
    if (!wl_dlg) return;
    int dx = (width - DLG_W) / 2, dy = DLG_Y;
    dialog_frame(dx, dy, DLG_W, WLDLG_H, "Wavelog upload", "Tab: next field    Esc: close");
    ui_text(F_SMALL, dx + 20, dy + 63, "Upload", c.muted);
    button(dx + 90, dy + 44, 80, 28, "Off", !cfg.wl_on); button(dx + 176, dy + 44, 250, 28, "On - every logged QSO", cfg.wl_on);
    ui_text(F_SMALL, dx + 20, dy + 107, "Server", c.muted); field_box(dx + 90, dy + 88, 470, 28, cfg.wl_url, wl_focus == 0);
    ui_text(F_SMALL, dx + 20, dy + 147, "API key", c.muted); field_box_mask(dx + 90, dy + 128, 470, 28, cfg.wl_key, wl_focus == 1);
    ui_text(F_SMALL, dx + 20, dy + 187, "Station ID", c.muted); field_box(dx + 90, dy + 168, 80, 28, cfg.wl_station, wl_focus == 2);
    ui_text_fit(F_SMALL, dx + 182, dy + 187, "the number of your station location in Wavelog", c.muted, DLG_W - 202);
    char st[200], line[240]; int pend = 0;
    int code = wl_status(st, sizeof st, &pend);
    if (!st[0]) snprintf(st, sizeof st, "%s", cfg.wl_on ? "Waiting for a QSO" : "Uploading is off");
    if (pend) snprintf(line, sizeof line, "%d waiting - %s", pend, st); else snprintf(line, sizeof line, "%s", st);
    col_t sc = code < 0 ? c.red : code > 0 ? c.yellow : !strncmp(st, "OK", 2) || strstr(st, "uploaded") ? c.green : c.muted;
    ui_circle(dx + 24, dy + 220, 4, sc, 1);
    ui_text_fit(F_SMALL, dx + 34, dy + 225, line, sc, DLG_W - 54);
    button_primary(dx + 20, dy + 240, 100, 28, "Save"); button(dx + 130, dy + 240, 100, 28, "Test", 0); button(dx + 240, dy + 240, 80, 28, "Close", 0);
    ui_text_fit(F_SMALL, dx + 340, dy + 259, "The key is kept unencrypted in the config file", c.muted, DLG_W - 360);
}
static void wl_dlg_click(int bx, int by, int btn)
{
    if (btn != 1) return;
    int dx0 = (width - DLG_W) / 2, rx = bx - dx0, ry = by - DLG_Y;
    static const int fy[3] = { 88, 128, 168 }, fw[3] = { 470, 470, 80 };
    for (int i = 0; i < 3; i++) if (hit(rx, ry, 90, fy[i], fw[i], 28)) {
        size_t mx; char *f = wl_field(i, &mx);
        if (wl_focus == i && i != 1) field_click(F_REG, dx0 + 90, fw[i], f, bx);
        else caret_buf = NULL;
        wl_focus = i; return;
    }
    if (hit(rx, ry, 90, 44, 80, 28)) { cfg.wl_on = 0; wl_save(); }
    else if (hit(rx, ry, 176, 44, 250, 28)) { cfg.wl_on = 1; wl_save(); }
    else if (hit(rx, ry, 20, 240, 100, 28)) wl_save();
    else if (hit(rx, ry, 130, 240, 100, 28)) { wl_save(); wl_test(); }
    else if (hit(rx, ry, 240, 240, 80, 28)) wl_dlg_close();
}
static void wl_dlg_key(KeySym ks, const char *kb, int kl)
{
    if (ks == XK_Escape) { wl_dlg_close(); return; }
    if (ks == XK_Tab) { wl_focus = (wl_focus + 1) % 3; caret_buf = NULL; return; }
    if (ks == XK_ISO_Left_Tab) { wl_focus = (wl_focus + 2) % 3; caret_buf = NULL; return; }
    if (ks == XK_Return || ks == XK_KP_Enter) { wl_save(); return; }
    size_t mx; char *f = wl_field(wl_focus, &mx);
    line_edit(f, mx, ks, kb, kl, wl_focus == 2 ? filt_digit : filt_host);
}
static void log_dlg_click(int bx, int by, int btn)
{
    int rx = bx - (width - DLG_W) / 2, ry = by - DLG_Y;
    if (btn == 4) { log_dlg_select(-1); return; }
    if (btn == 5) { log_dlg_select(1); return; }
    if (btn != 1) return;
    if (hit(rx, ry, 20, 58, 600, LROWS * 24)) { int i = log_scroll + (ry - 58) / 24; if (i < nqso) log_sel = i; log_confirm = 0; }
    else if (hit(rx, ry, 20, 382, 170, 28)) {
        if (nqso == 0) return;
        if (!log_confirm) { log_confirm = 1; return; }
        if (adif_delete(nqso - 1 - log_sel) != 0) log_say("Cannot rewrite the log file", 0);
        log_confirm = 0; if (log_sel >= nqso) log_sel = nqso - 1; if (log_sel < 0) log_sel = 0;
    }
    else if (hit(rx, ry, 200, 382, 80, 28)) log_dlg = 0;
    else if (hit(rx, ry, 290, 382, 100, 28)) wl_dlg_open();
}
static void log_dlg_key(KeySym ks)
{
    if (ks == XK_Escape || ks == XK_Return || ks == XK_KP_Enter) log_dlg = 0;
    else if (ks == XK_Up) log_dlg_select(-1);
    else if (ks == XK_Down) log_dlg_select(1);
    else if (ks == XK_Prior) log_dlg_select(-LROWS);
    else if (ks == XK_Next) log_dlg_select(LROWS);
}

/* ------------------------------------------------------------- quit question */
/* asked for the window's close button and Ctrl+Q, so that a stray click cannot end
 * a reception or a transmission; signals quit without it */
#define QUIT_W 420
#define QUIT_H 150
static void quit_origin(int *x, int *y) { *x = (width - QUIT_W) / 2; *y = (height - QUIT_H) / 2; }
static void draw_quit_dialog(void)
{
    if (!quit_dlg) return;
    int x, y; quit_origin(&x, &y);
    ui_dim(0, 0, width, height, 0.55);
    dialog_frame(x, y, QUIT_W, QUIT_H, "Quit SSTV Next?", "Enter: quit    Esc: cancel");
    const char *w = tx_active() ? "Transmitting - it will be cut off." :
                    rx_st.state == LIVE_RX || rx_st.drm_sync || rx_st.nds_sync ? "Receiving - the picture will be lost." : "";
    ui_text_fit(F_REG, x + 20, y + 72, w, c.yellow, QUIT_W - 40);
    button_primary(x + QUIT_W - 230, y + QUIT_H - 46, 100, 30, "Quit");
    button(x + QUIT_W - 120, y + QUIT_H - 46, 100, 30, "Cancel", 0);
}
/* a click while the question is shown; 1 = quit */
static int quit_dlg_click(int bx, int by, int btn)
{
    int x, y; quit_origin(&x, &y);
    if (btn != 1) return 0;
    if (hit(bx, by, x + QUIT_W - 230, y + QUIT_H - 46, 100, 30)) return 1;
    if (hit(bx, by, x + QUIT_W - 120, y + QUIT_H - 46, 100, 30)) { quit_dlg = 0; draw(); }
    return 0;
}

/* ------------------------------------------------------------- whole window */
/* Audio menu: two columns, Input (RX) on the left with the channel row under it,
 * Output (TX) on the right ("Same as input" first). */
#define AM_X 104                    /* left edge of the menu */
#define AM_COLW 310                 /* width of one column */
#define AM_OX (AM_X + AM_COLW + 8)  /* left edge of the output column */
#define AM_ROW0 108                 /* top of the first device row (under the headers) */
/* input channel row under the devices: Both / Left / Right */
#define CH_ROW_Y(n) (AM_ROW0 + (n) * 25 + 10)
#define WAV_ROW_H 36                /* the "Decode WAV file..." row under the channel row */
#define WAV_ROW_Y(n) (CH_ROW_Y(n) + 34)
static void draw_channel_row(void)
{
    int y = CH_ROW_Y(audio_device_count);
    static const char *lab[3] = {"Both", "Left", "Right"};
    ui_line(112, y - 4, 406, y - 4, c.menuline, 1);
    ui_text(F_SMALL, 118, y + 19, "Channel", c.muted);
    for (int i = 0; i < 3; i++) button(186 + i * 74, y + 2, 68, 24, lab[i], cfg.in_ch == i);
    int wy = WAV_ROW_Y(audio_device_count);
    ui_line(112, wy - 4, 406, wy - 4, c.menuline, 1);
    button(118, wy + 2, 288, 26, test_wav[0] ? "Stop decoding the recording" : "Decode recording (WAV, MP3)...", 0);
}

static int audio_menu_h(void)
{
    int hi = audio_device_count * 25 + 8 + 40 + WAV_ROW_H, ho = (out_device_count + 1) * 25 + 8 + 24;
    return (AM_ROW0 - 78) + (hi > ho ? hi : ho);
}

/* index of the chosen output in out_devices, -1 = same as input, -2 = saved one not found */
static int out_selected(void)
{
    if (!cfg.audio_out[0]) return -1;
    for (int i = 0; i < out_device_count; i++) if (!strcmp(out_devices[i], cfg.audio_out)) return i;
    return -2;
}

static void menu_row(int x, int i, const char *label, int sel_, const char *tag)
{
    int y = AM_ROW0 + i * 25;
    if (sel_) ui_rrect(x + 4, y + 3, AM_COLW - 8, 23, 5, c.blue, 1);
    int tw = tag ? ui_text_w(F_SMALLB, tag) + 12 : 0;
    ui_text_fit(F_REG, x + 14, y + 19, label, c.text, AM_COLW - 24 - tw);
    if (tag) ui_text(F_SMALLB, x + AM_COLW - tw - 4, y + 19, tag, sel_ ? RGB(200, 220, 255) : c.muted);
}

static void draw_audio_menu_overlay(void)
{
    if (!audio_menu) return;
    int menu_h = audio_menu_h(), menu_w = 2 * AM_COLW + 8;
    ui_shadow(AM_X, 78, menu_w, menu_h, 8, 16, 0.5);
    ui_rrect(AM_X, 78, menu_w, menu_h, 8, c.menu, 1);
    ui_rrect_line(AM_X, 78, menu_w, menu_h, 8, c.menuline, 1);
    ui_line(AM_OX - 4, 86, AM_OX - 4, 78 + menu_h - 8, c.menuline, 1);
    ui_text(F_SMALLB, AM_X + 14, 100, "INPUT (RX)", c.muted);
    ui_text(F_SMALLB, AM_OX + 14, 100, "OUTPUT (TX)", c.muted);
    char lab[200];
    for (int i = 0; i < audio_device_count; i++) {
        int sel_ = i == audio_device_selected && !test_wav[0];
        audio_dev_label(audio_devices[i], lab, sizeof lab);
        menu_row(AM_X, i, lab, sel_, sel_ ? "in use" : NULL);
    }
    draw_channel_row();
    int os = out_selected();
    menu_row(AM_OX, 0, "Same as input", os == -1, os == -1 ? "in use" : NULL);
    for (int i = 0; i < out_device_count; i++) {
        audio_dev_label(out_devices[i], lab, sizeof lab);
        menu_row(AM_OX, i + 1, lab, os == i, os == i ? "in use" : NULL);
    }
    if (os == -2) {                                  /* saved device is unplugged: say so */
        snprintf(lab, sizeof lab, "Not found: %s", cfg.audio_out);
        ui_text_fit(F_SMALL, AM_OX + 14, AM_ROW0 + (out_device_count + 1) * 25 + 20, lab, c.yellow, AM_COLW - 28);
    }
}
/* ------------------------------------------------------------ scanner --- */
/* Goes round the SSTV frequencies (rig in DATA mode: D-L below 10 MHz, D-U above), stays
 * where it finds a picture (analog or digital), and when the frequency has gone quiet
 * after it offers to send (F1). It never transmits by itself. */
/* in the order shown and scanned; bit: its place in cfg.scan_on, never changes (a new
   frequency takes the next free one, so that saved ticks keep their meaning) */
typedef struct { double mhz; int usb, bit; } ScanFreq;
static const ScanFreq scan_list[] = {
    {3.730, 0, 0}, {3.735, 0, 1}, {7.165, 0, 2}, {7.171, 0, 3}, {10.132, 1, 11},
    {14.230, 1, 4},    {14.233, 1, 5}, {18.160, 1, 6}, {21.340, 1, 7}, {24.975, 1, 8}, {27.700, 1, 10}, {28.680, 1, 9},
};
#define NSCAN ((int)(sizeof scan_list / sizeof scan_list[0]))
#define SCAN_MODE_H 30       /* the DATA / SSB row under the frequency list */
#define SCAN_DWELL 12.0      /* s listening on a frequency */
#define SCAN_QUIET 6.0       /* s of silence after a picture: the frequency is free */
#define SCAN_OFFER 45.0      /* s the offer to send stays before scanning on */
enum { SC_OFF, SC_LISTEN, SC_STAY, SC_QUIET, SC_HOLD };
static int scan_state = SC_OFF, scan_i = -1, scan_menu = 0;
static double scan_t0, scan_last_act;
static char scan_err[80] = "";

static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

/* the radio's mode for SSTV: the DATA (packet) modes by default, as the data input of most
   radios is only live in them; plain USB/LSB for a radio wired to the mic input (e.g. FT-950) */
static void rig_set_sstv_mode(int usb)
{
    if (cfg.tune_ssb) rig_cmd(usb ? "M USB 0\n" : "M LSB 0\n");
    else rig_cmd(usb ? "M PKTUSB 0\n" : "M PKTLSB 0\n");
}
static int scan_tune(int i)
{
    char cmd[64];
    snprintf(cmd, sizeof cmd, "F %.0f\n", scan_list[i].mhz * 1e6);
    if (rig_cmd(cmd) != 0) return -1;
    rig_set_sstv_mode(scan_list[i].usb);
    snprintf(lg_freq, sizeof lg_freq, "%.5f", scan_list[i].mhz);
    freq_auto = 1;
    return 0;
}

static int scan_next(void)
{
    if (!cfg.scan_on) return -1;
    for (int k = 1; k <= NSCAN; k++) {
        int i = (scan_i + k + NSCAN) % NSCAN;
        if (cfg.scan_on & (1u << scan_list[i].bit)) return i;
    }
    return -1;
}

static void scan_stop(void) { scan_state = SC_OFF; scan_err[0] = 0; }

/* the receiver was off when the scan was started: a scan that ends while still searching
   switches it off again (kept over a stop on a station, until the RX button is used) */
static int rx_was_off;

static void scan_rx_back(void)
{
    if (!rx_was_off) return;
    rx_was_off = 0;
    atomic_store(&rx_on, 0);
    rx_mute(lv, tx_active());
}

/* the radio's mode from before the scan, and the one the scanner left it in when it was
   stopped on a station (so a new start does not take that one for the operator's own) */
static char mode_before[32], mode_left[32];
static int width_before;

static void scan_keep_mode(void)
{
    char m[32]; int w;
    if (rig_get_mode(m, sizeof m, &w) != 0) { mode_before[0] = 0; return; }
    if (!mode_before[0] || strcmp(m, mode_left)) { snprintf(mode_before, sizeof mode_before, "%s", m); width_before = w; }
    mode_left[0] = 0;
}

/* Stop, or quit: while still searching the radio gets its mode back; on a station (being
   received, just received, or a QSO) it stays as it is, so an answer can go out */
static void scan_end(void)
{
    if (scan_state == SC_LISTEN) scan_rx_back();
    if (scan_state == SC_LISTEN && mode_before[0]) {
        rig_set_mode(mode_before, width_before);
        mode_before[0] = 0;
    } else if (scan_state != SC_OFF) {
        int w;
        if (rig_get_mode(mode_left, sizeof mode_left, &w) != 0) mode_left[0] = 0;
    }
    scan_stop();
}

static double scan_whole_t;          /* when the last whole picture on this frequency ended, 0: none */
static int scan_was_rx, scan_skip;   /* skip: the user discarded the reception */

static void scan_go_next(void)
{
    int running = scan_state != SC_OFF;          /* a scan that dies also gives RX off back */
    scan_whole_t = 0; scan_skip = 0;
    int i = scan_next();
    if (i < 0) { if (running) scan_rx_back(); scan_stop(); snprintf(scan_err, sizeof scan_err, "Scan: no frequency selected (right click on Scan)"); return; }
    if (scan_tune(i) != 0) { if (running) scan_rx_back(); scan_stop(); snprintf(scan_err, sizeof scan_err, "Scan: the radio does not answer (CAT)"); return; }
    scan_i = i; scan_state = SC_LISTEN; scan_t0 = now_s();
}

static void scan_start(void)
{
    if (!rig_enabled) { snprintf(scan_err, sizeof scan_err, "Scan needs CAT: set up the radio (Radio)"); return; }
    scan_err[0] = 0;
    scan_keep_mode();
    scan_go_next();
    if (scan_state != SC_OFF && !atomic_load(&rx_on)) rx_was_off = 1;
}

/* the RX button: off ends the scan; nothing is decoded or saved until it is on again */
static void set_rx(int on)
{
    if (!on) scan_end();
    atomic_store(&rx_on, on);
    rx_mute(lv, tx_active());
}

/* once in a while from the main loop; returns 1 if the display has to change */
static int scan_tick(const live_status *st)
{
    if (scan_state == SC_OFF) return 0;
    double t = now_s();
    int act = st->state == LIVE_RX || st->drm_sync || st->nds_sync;
    if (act) scan_last_act = t;
    /* only a whole picture (or a digital signal) earns the offer to answer; a fragment or
     * a false start does not, and does not restart the offer of the picture before it */
    int rx = st->state == LIVE_RX;
    if ((scan_was_rx && !rx && st->mode && st->lines >= sstv_nlines(st->mode)) || st->drm_sync || st->nds_sync) scan_whole_t = t;
    scan_was_rx = rx;
    if (scan_skip) {                     /* on, as soon as the receiver has dropped the picture */
        if (rx) return 0;
        scan_go_next(); return 1;
    }
    int old = scan_state;
    if (tx_active()) { scan_state = SC_HOLD; return old != SC_HOLD; }     /* a QSO: stay here */
    switch (scan_state) {
    case SC_LISTEN:
        if (act) scan_state = SC_STAY;
        else if (t - scan_t0 > SCAN_DWELL) { scan_go_next(); return 1; }
        break;
    case SC_STAY:
        if (!act && t - scan_last_act > SCAN_QUIET) {
            if (!scan_whole_t || t - (scan_whole_t + SCAN_QUIET) >= SCAN_OFFER) { scan_go_next(); return 1; }
            scan_state = SC_QUIET; scan_t0 = scan_whole_t + SCAN_QUIET;
        }
        break;
    case SC_QUIET:
        if (act) scan_state = SC_STAY;
        else if (t - scan_t0 > SCAN_OFFER) { scan_go_next(); return 1; }
        break;
    }
    if (scan_state != old) return 1;
    return 0;
}

/* while it runs, the button that started it says how to end it */
static void scan_label(char *b, size_t n)
{
    if (scan_state == SC_OFF) { snprintf(b, n, "Scan"); return; }
    snprintf(b, n, "Stop %.3f", scan_list[scan_i].mhz);
}

/* the scanner's word in the message line, or NULL */
static const char *scan_msg(void)
{
    static char m[120];
    if (scan_err[0]) return scan_err;
    if (scan_state == SC_QUIET) {
        snprintf(m, sizeof m, "%.3f quiet now - F1: send", scan_list[scan_i].mhz);
        return m;
    }
    if (scan_state == SC_HOLD) {
        snprintf(m, sizeof m, "Scan paused (QSO) - Stop ends it");
        return m;
    }
    return NULL;
}

/* a click on a spot: the radio to its frequency (DATA mode as the scanner), the log gets it */
static void spot_tune(const spot *sp)
{
    char m[120];
    double mhz = sp->khz / 1000.0;
    if (!his_call[0]) snprintf(his_call, sizeof his_call, "%.20s", sp->dx);
    if (!rig_enabled) {
        snprintf(lg_freq, sizeof lg_freq, "%.5f", mhz); freq_auto = 0;
        snprintf(m, sizeof m, "Spot: %s on %.4f MHz - no radio control (Radio)", sp->dx, mhz);
        log_say(m, 1);
        return;
    }
    if (tx_active()) { log_say("Spot: not while transmitting", 0); return; }
    scan_stop();
    rx_was_off = 0;                              /* a spot was picked to be listened to */
    char cmd[64]; snprintf(cmd, sizeof cmd, "F %.0f\n", sp->khz * 1000.0);
    if (rig_cmd(cmd) != 0) { log_say("Spot: the radio does not answer (CAT)", 0); return; }
    rig_set_sstv_mode(mhz >= 10.0);
    snprintf(lg_freq, sizeof lg_freq, "%.5f", mhz); freq_auto = 1;
    snprintf(m, sizeof m, "Radio on %.4f MHz - spot of %s", mhz, sp->dx);
    log_say(m, 1);
}
static void draw_scan_button(void)
{
    char b[32];
    scan_label(b, sizeof b);
    begin_buf(900, 43, 94, 33);
    fill(900, 43, 94, 33, c.panel);
    button(900, 43, 94, 32, b, scan_state != SC_OFF); menu_mark(900, 43, 94, 32, scan_state != SC_OFF);
    end_buf();
}

/* ---- mode menu: a click on the RX or TX mode button opens every mode at once (right
   click / wheel on the button still steps through them one by one) */
static int mode_menu = 0;                 /* 0 closed, 1 RX mode, 2 TX mode */
#define MM_COLS 3
#define MM_CW 150
#define MM_RH 24
static int mm_n(void) { return NMODEIDS + (mode_menu == 1 ? 1 : 2); }   /* RX: Auto + modes; TX: modes + DRM + NDS */
static int mm_rows(void) { return (mm_n() + MM_COLS - 1) / MM_COLS; }
static int mm_w(void) { return MM_COLS * MM_CW + 16; }
static int mm_foot(void) { return mode_menu == 2 ? MM_RH + 6 : 0; }   /* TX: the "follow" switch */
static int mm_h(void) { return mm_rows() * MM_RH + 40 + mm_foot(); }
static int mm_x(void)
{
    int x = mode_menu == 1 ? 440 : RX0() + 264 + 22 + 44;
    if (x + mm_w() > width - 8) x = width - 8 - mm_w();
    return x < 8 ? 8 : x;
}
static int mm_y(void)
{
    int y = mode_menu == 1 ? 78 : TXP_Y + 96;
    if (y + mm_h() > height - 30) y = height - 30 - mm_h();
    return y < 8 ? 8 : y;
}
static const char *mm_label(int k)
{
    if (mode_menu == 1) return k == 0 ? "Auto (all modes)" : sstv_mode_at(k - 1)->name;
    return k == NMODEIDS + 1 ? "NDS-500 (test)" : k == NMODEIDS ? "Digital DRM" : sstv_mode_at(k)->name;
}
static int mm_current(void) { return mode_menu == 1 ? rx_force + 1 : tx_mode_i; }
static void draw_mode_menu(void)
{
    if (!mode_menu) return;
    int x = mm_x(), y = mm_y(), w = mm_w(), h = mm_h();
    ui_shadow(x, y, w, h, 8, 16, 0.5);
    ui_rrect(x, y, w, h, 8, c.menu, 1);
    ui_rrect_line(x, y, w, h, 8, c.menuline, 1);
    ui_text(F_SMALL, x + 12, y + 20, mode_menu == 1 ? "Receive mode" : "Transmit mode", c.muted);
    int cur = mm_current();
    for (int k = 0; k < mm_n(); k++) {
        int cx = x + 8 + (k / mm_rows()) * MM_CW, cy = y + 30 + (k % mm_rows()) * MM_RH;
        if (k == cur) ui_rrect(cx, cy, MM_CW - 4, MM_RH - 2, 5, c.blue, 1);
        ui_text_fit(F_REG, cx + 8, cy + 16, mm_label(k), c.text, MM_CW - 16);
    }
    if (mm_foot()) {
        int fy = y + 34 + mm_rows() * MM_RH;
        ui_fill(x + 8, fy - 2, w - 16, 1, c.menuline);
        if (cfg.tx_follow) ui_rrect(x + 8, fy + 2, w - 16, MM_RH - 2, 5, c.blue, 1);
        ui_text_fit(F_REG, x + 16, fy + 18, cfg.tx_follow ? "Auto: same as received - on" : "Auto: same as received - off", c.text, w - 32);
    }
}
/* a click with the menu open: picks a mode or closes it; 1 = a mode was chosen */
static int mode_menu_click(int bx, int by)
{
    int x = mm_x(), y = mm_y(), which = mode_menu, foot = mm_foot(), h = mm_h();
    mode_menu = 0;
    if (bx < x + 8 || by < y + 30) return 0;
    if (foot && by >= y + h - foot - 4 && by < y + h && bx < x + mm_w() - 8) { cfg.tx_follow = !cfg.tx_follow; config_save(); return 1; }
    int col = (bx - x - 8) / MM_CW, row = (by - y - 30) / MM_RH;
    if (col >= MM_COLS || row >= mm_rows()) return 0;
    int k = col * mm_rows() + row;
    if (k >= mm_n()) return 0;
    if (which == 1) { rx_force = k - 1; apply_rx_force(); }
    else { if (tx_active()) return 0; tx_mode_set(k); tx_prepare(0); }
    config_save();
    return 1;
}
/* ---- right click on a received picture: View / Delete picture (a false start, a noisy one) */
#define GM_W 170
#define GM_H 90
static void open_view(const char *path);
static void close_view(void);
static void draw_gal_menu(void)
{
    if (!gal_menu || gal_menu > ngal) return;
    int x = gal_menu_x, y = gal_menu_y;
    ui_shadow(x, y, GM_W, GM_H, 8, 16, 0.5);
    ui_rrect(x, y, GM_W, GM_H, 8, c.menu, 1);
    ui_rrect_line(x, y, GM_W, GM_H, 8, c.menuline, 1);
    const char *b = strrchr(gal[gal_menu - 1].path, '/');
    ui_text_fit(F_SMALL, x + 12, y + 20, b ? b + 1 : gal[gal_menu - 1].path, c.muted, GM_W - 24);
    ui_text(F_REG, x + 16, y + 50, "View", c.text);
    ui_text(F_REG, x + 16, y + 76, "Delete picture", c.red);
}
static void gal_menu_click(int bx, int by)
{
    int i = gal_menu - 1, x = gal_menu_x, y = gal_menu_y;
    gal_menu = 0;
    if (i < 0 || i >= ngal || bx < x || bx >= x + GM_W) return;
    if (by >= y + 32 && by < y + 58) { open_view(gal[i].path); return; }
    if (by >= y + 58 && by < y + GM_H) {
        char path[300]; snprintf(path, sizeof path, "%s", gal[i].path);
        if (view_img && !strcmp(view_path, path)) close_view();
        if (remove(path) == 0) {
            const char *b = strrchr(path, '/');
            char m[120]; snprintf(m, sizeof m, "Deleted %.90s", b ? b + 1 : path); log_say(m, 1);
            image_free(gal[i].thumb);                /* out of the list, no reload of 100 pictures */
            memmove(&gal[i], &gal[i + 1], (size_t)(ngal - i - 1) * sizeof gal[0]);
            ngal--;
        } else log_say("Could not delete the picture", 0);
    }
}
#define RM_W 220
#define RM_H 66
static void draw_rx_menu(void)
{
    if (!rx_menu) return;
    int x = rx_menu_x, y = rx_menu_y;
    ui_shadow(x, y, RM_W, RM_H, 8, 16, 0.5);
    ui_rrect(x, y, RM_W, RM_H, 8, c.menu, 1);
    ui_rrect_line(x, y, RM_W, RM_H, 8, c.menuline, 1);
    ui_text(F_SMALL, x + 12, y + 20, "Picture being received", c.muted);
    ui_text(F_REG, x + 16, y + 50, "Stop and discard", c.red);
}
static void rx_menu_click(int bx, int by)
{
    int x = rx_menu_x, y = rx_menu_y;
    rx_menu = 0;
    if (bx < x || bx >= x + RM_W || by < y + 32 || by >= y + RM_H || rx_st.state != LIVE_RX) return;
    live_discard(lv);
    if (scan_state != SC_OFF && scan_state != SC_HOLD) scan_skip = 1;   /* hold: a QSO, stay */
}
static void draw_scan_menu(void)
{
    if (!scan_menu) return;
    int x = 900, y = 78, w = 190, h = NSCAN * 25 + 34 + SCAN_MODE_H;
    ui_shadow(x, y, w, h, 8, 16, 0.5);
    ui_rrect(x, y, w, h, 8, c.menu, 1);
    ui_rrect_line(x, y, w, h, 8, c.menuline, 1);
    ui_text(F_SMALL, x + 12, y + 20, "Frequencies to scan", c.muted);
    for (int i = 0; i < NSCAN; i++) {
        int on = (cfg.scan_on >> scan_list[i].bit) & 1, yy = y + 28 + i * 25;
        if (on) ui_rrect(x + 4, yy, w - 8, 23, 5, c.blue, 1);
        char b[40]; snprintf(b, sizeof b, "%.3f MHz", scan_list[i].mhz);
        ui_text(F_REG, x + 14, yy + 16, b, c.text);
        ui_text(F_SMALLB, x + 130, yy + 16, cfg.tune_ssb ? (scan_list[i].usb ? "USB" : "LSB") : (scan_list[i].usb ? "D-U" : "D-L"), on ? RGB(200, 220, 255) : c.muted);
    }
    /* the radio's mode when tuning: DATA (PKTUSB/PKTLSB) or plain SSB */
    int my = y + 32 + NSCAN * 25;
    ui_fill_a(x + 8, my - 4, w - 16, 1, RGB(255, 255, 255), 0.08);
    ui_text(F_SMALL, x + 12, my + 17, "Mode", c.muted);
    button(x + 52, my + 2, 64, 22, "DATA", !cfg.tune_ssb);
    button(x + 120, my + 2, 60, 22, "SSB", cfg.tune_ssb);
}

static void support_rect(int *x, int *w);
/* the notice of a newer release, after the logo: its place; 0 when there is none */
static int new_release(int *x, int *w, char *text, size_t n)
{
    if (!cfg.update_check || !ver_newer(cfg.update_ver, SSTVNEXT_VERSION)) return 0;
    char t[64]; snprintf(t, sizeof t, "New version: %.30s", cfg.update_ver);
    if (text) snprintf(text, n, "%s", t);
    *x = 44 + ui_text_w(F_TITLE, "SSTV Next") + 16 + ui_text_w(F_SMALL, SSTVNEXT_VERSION) + 24 + LOGO_SMALL_W + 12;
    *w = ui_text_w(F_BOLD, t) + 24;
    return 1;
}
static int hdr_status_x(void)
{
    int x, w;
    if (new_release(&x, &w, NULL, 0)) return x + w + 16;
    return 44 + ui_text_w(F_TITLE, "SSTV Next") + 16 + ui_text_w(F_SMALL, SSTVNEXT_VERSION) + 24 + LOGO_SMALL_W + 16;
}
/* the audio and radio state, in the header (one bar for the title and the state: the
   status bar at the bottom is gone, its height went to the panels) */
static void draw_status_bar(void)
{
    int x0 = hdr_status_x(), sx, sw; support_rect(&sx, &sw);
    int w = sx - 30 - 12 - x0; if (w < 120) return;      /* (the theme button before Support) */
    begin_buf(x0, 0, w, 36);
    for (int j = 0; j < 36; j++) ui_fill(x0, j, w, 1, ui_mix(c.hdr0, c.hdr1, j / 35.0));
    int ok = audio_ok(), aw = w * 45 / 100;
    ui_circle(x0 + 6, 18, 4, ok ? c.green : c.yellow, 1);
    ui_text_fit(F_SMALL, x0 + 16, 23, audio_status, ok ? c.title : c.yellow, aw - 26);
    int rig_on = rig_enabled || rig_serial_ok(), rx_ = x0 + aw;
    double fhz = rig_freq_now();
    char rs[200];   /* with CAT running: the radio's frequency, read every 2 s */
    if (fhz > 0 && !rig_busy() && strstr(rig_status, "CAT OK"))
        snprintf(rs, sizeof rs, "Rig: %.60s - %.5f MHz", cfg_model_name[0] ? cfg_model_name : "CAT", fhz / 1e6);
    else snprintf(rs, sizeof rs, "%s", rig_status);
    ui_circle(rx_ + 6, 18, 4, rig_on ? c.green : c.muted, 1);
    ui_text_fit(F_SMALL, rx_ + 16, 23, rs, rig_on ? c.title : c.muted, w - aw - 20);
    end_buf();
}static void draw_rx_msg(void)
{
    int x = 1002, w = width - 1014;
    begin_buf(x, 43, w, 33);
    fill(x, 43, w, 33, c.panel);
    int qrm = strstr(rx_st.msg, "QRM") != NULL, live = rx_st.state == LIVE_RX, txon = tx_active();
    col_t dot = txon ? c.tx : qrm ? c.yellow : live ? c.red : c.accent2;
    ui_rrect(x, 43, w, 33, 16, c.inset, 1);
    ui_rrect_line(x, 43, w, 33, 16, qrm ? RGB(120, 100, 40) : c.border, 1);
    ui_circle(x + 17, 59.5, 4.5, dot, 1);
    if (live) ui_circle(x + 17, 59.5, 8, dot, 0.18);
    const char *sm = txon ? NULL : scan_msg();
    if (!txon && !audio_ok()) { ui_rrect_line(x, 43, w, 33, 16, RGB(120, 100, 40), 1); ui_circle(x + 17, 59.5, 4.5, c.yellow, 1);
        ui_text_fit(F_REG, x + 31, 64, "No audio input - not listening", c.yellow, w - 44); end_buf(); return; }
    if (!txon && !atomic_load(&rx_on)) { ui_text_fit(F_REG, x + 31, 64, "Receiver off - click RX off to listen", c.yellow, w - 44); end_buf(); return; }
    ui_text_fit(F_REG, x + 31, 64, txon ? "Transmitting - receiver muted" : sm ? sm : rx_st.msg,
                txon ? c.tx : sm ? (scan_err[0] ? c.yellow : c.accent) : qrm ? c.yellow : c.text, w - 44);
    end_buf();
}/* app icon: a small picture with red/green/blue scan lines */
static void draw_logo(int x, int y)
{
    ui_rrect_grad(x, y, 24, 24, 6, RGB(56, 139, 253), RGB(35, 90, 200));
    static const col_t bars[3] = { 0xFF7B72, 0x7EE787, 0xA5D6FF };
    for (int i = 0; i < 3; i++) ui_rrect(x + 5, y + 6 + i * 5, 14, 3, 1, bars[i], 0.95);
}

/* place of the Support button in the header, left of the callsign */
static void support_rect(int *x, int *w)
{
    int right = width - 12;
    right -= ui_text_w(F_BOLD, cfg.call[0] ? cfg.call : "Set callsign") + 26 + 8;
    *w = ui_text_w(F_BOLD, "Support") + 28;
    *x = right - *w;
}

static void draw(void)
{
    fill(0, 0, width, height, c.bg);
    /* header */
    for (int j = 0; j < 36; j++) ui_fill(0, j, width, 1, ui_mix(c.hdr0, c.hdr1, j / 35.0));
    draw_logo(12, 6);
    int tx = 44 + ui_text(F_TITLE, 44, 23, "SSTV Next", c.text);
    tx += 8 + ui_text(F_SMALL, tx + 8, 23, SSTVNEXT_VERSION, c.muted);
    ui_rgba(logo_small, LOGO_SMALL_W, LOGO_SMALL_H, tx + 16, 3);   /* the HG0MV logo */
    {
        int nx, nw; char nt[64];
        if (new_release(&nx, &nw, nt, sizeof nt)) {
            ui_rrect(nx, 7, nw, 22, 11, c.warnbg, 1);
            ui_rrect_line(nx, 7, nw, 22, 11, c.yellow, 0.8);
            ui_text(F_BOLD, nx + 12, 23, nt, c.yellow);
        }
    }
    if (cfg.call[0]) {
        int w = ui_text_w(F_BOLD, cfg.call) + 26;
        ui_rrect(width - w - 12, 7, w, 22, 11, c.callbg, 1);
        ui_rrect_line(width - w - 12, 7, w, 22, 11, RGB(46, 160, 67), 0.8);
        ui_circle(width - w - 1, 18, 3.5, c.green, 1);
        ui_text(F_BOLD, width - w + 6, 23, cfg.call, c.calltext);
    } else {
        int w = ui_text_w(F_BOLD, "Set callsign") + 26;
        ui_rrect(width - w - 12, 7, w, 22, 11, c.warnbg, 1);
        ui_rrect_line(width - w - 12, 7, w, 22, 11, c.yellow, 0.8);
        ui_circle(width - w - 1, 18, 3.5, c.yellow, 1);
        ui_text(F_BOLD, width - w + 6, 23, "Set callsign", c.yellow);
    }
    int sx, sw; support_rect(&sx, &sw);              /* Support button: opens the Ko-fi page */
    ui_rrect(sx, 7, sw, 22, 11, c.supbg, 1);
    ui_rrect_line(sx, 7, sw, 22, 11, RGB(219, 97, 130), 0.8);
    ui_circle(sx + 11, 18, 3.5, RGB(255, 123, 160), 1);
    ui_text(F_BOLD, sx + 18, 23, "Support", c.suptext);
    {   /* light / dark theme: a half-filled circle */
        int tx0 = sx - 30;
        ui_rrect_line(tx0, 7, 22, 22, 11, c.ctrl, 1);
        ui_circle(tx0 + 11, 18, 6, c.text, 1);
        ui_rrect(tx0 + 11, 11, 7, 15, 0, c.hdr0, 1);
        ui_rrect_line(tx0 + 4, 11, 14, 14, 7, c.text, 1);
    }
    /* toolbar */
    ui_fill(0, 36, width, 58, c.panel);
    ui_fill(0, 36, width, 1, c.border);
    ui_fill(0, 93, width, 1, c.border);
    ui_text(F_SMALL, 16, 63, "Audio input", c.muted);
    button(104, 43, 180, 32, test_wav[0] ? wav_label() : audio_menu ? "Select audio input / output" : (audio_device_selected >= 0 ? audio_devices[audio_device_selected] : "Choose audio input"), audio_menu);
    if (cfg.audio_out[0] && !audio_menu) {           /* a separate TX sound card: show it under the button */
        char o[160]; snprintf(o, sizeof o, "TX out: %s", cfg.audio_out);
        ui_text_fit(F_SMALL, 110, 89, o, c.muted, 250);
    }
    if (!audio_ok() && !audio_menu) ui_rrect_line(102, 41, 184, 36, 8, c.yellow, 0.9);
    ui_text(F_SMALL, 378, 63, "RX mode", c.muted);
    button(440, 43, 140, 32, rx_force < 0 ? "Auto (all modes)" : sstv_mode_at(rx_force)->name, rx_force >= 0); menu_mark(440, 43, 140, 32, rx_force >= 0);
    button(292, 43, 76, 32, atomic_load(&rx_on) ? "RX on" : "RX off", atomic_load(&rx_on));
    button(590, 43, 100, 32, "Save now", 0);
    button(700, 43, 90, 32, cfg_cat == CAT_FLRIG ? "Radio: flrig" : cfg_cat ? "Radio" : cfg_ptt == PTT_RTS ? "Radio: RTS" : cfg_ptt == PTT_DTR ? "Radio: DTR" : cfg_ptt == PTT_CM108 ? "Radio: CM108" : cfg_ptt == PTT_GPIO ? "Radio: GPIO" : "Radio: VOX", rig_enabled || rig_serial_ok());
    button(800, 43, 90, 32, cfg.nr ? "QRM filter" : "QRM filt off", cfg.nr);
    draw_scan_button();
    draw_rx_msg();
    draw_picture();
    draw_rx_status();
    draw_tuning();
    draw_tx_panel();
    draw_gallery();
    draw_log_bar();
    draw_status_bar();
    if (rig_dlg || log_dlg || ftp_dlg || wl_dlg || lvl_dlg) ui_dim(0, 0, width, height, 0.55);
    draw_audio_menu_overlay();
    draw_scan_menu();
    draw_mode_menu();
    draw_gal_menu();
    draw_rx_menu();
    draw_rig_dialog();
    draw_log_dialog();
    draw_ftp_dialog();
    draw_wl_dialog();
    draw_lvl_dialog();
    draw_quit_dialog();
    ui_present(0, 0, width, height);
    flush_ui();
}
/* redraw only the open dialog (inside its rounded edge, so nothing is blended twice) */
static void redraw_dialog(void)
{
    if (quit_dlg) { draw(); return; }
    if (!(rig_dlg || log_dlg || ftp_dlg || wl_dlg || lvl_dlg) || dlg_w <= 0) { draw(); return; }
    dlg_partial = 1;
    ui_clip(dlg_x + 5, dlg_y + 5, dlg_w - 10, dlg_h - 10);
    if (rig_dlg) draw_rig_dialog(); else if (log_dlg) draw_log_dialog(); else if (lvl_dlg) draw_lvl_dialog(); else if (wl_dlg) draw_wl_dialog(); else draw_ftp_dialog();
    ui_noclip();
    dlg_partial = 0;
    ui_present(dlg_x + 5, dlg_y + 5, dlg_w - 10, dlg_h - 10);
    flush_ui();
}
/* ------------------------------------------------------------------ input */
static void open_view(const char *path)
{
    image *im = img_load(path);
    if (!im) return;
    image_free(view_img); view_img = im;
    const char *b = strrchr(path, '/'); snprintf(view_name, sizeof view_name, "%s", b ? b + 1 : path);
    snprintf(view_path, sizeof view_path, "%s", path);
    img_png_meta(path, view_meta, sizeof view_meta);
    tx_render();                                  /* the report macros follow the viewed picture */
}
static void close_view(void) { image_free(view_img); view_img = NULL; view_name[0] = view_path[0] = 0; view_meta[0] = 0; tx_render(); }

/* RSV report from the measured signal/noise (2.5 kHz): readability, strength, video */
static void rsv_from_snr(double snr, char *o, size_t n)
{
    int r = snr >= 10 ? 5 : snr >= 3 ? 4 : snr >= -2 ? 3 : 2;
    int sv = snr >= 25 ? 9 : snr >= 18 ? 8 : snr >= 12 ? 7 : snr >= 7 ? 6 : snr >= 3 ? 5 : snr >= 0 ? 4 : 3;
    int v = snr >= 20 ? 5 : snr >= 12 ? 4 : snr >= 6 ? 3 : snr >= 1 ? 2 : 1;
    snprintf(o, n, "%d%d%d", r, sv, v);
}

/* Reply: get the answer to a received picture ready - the operator checks it and sends.
   Callsign from the picture (FSK ID / DRM label), report from its measured SNR, the
   Report template, and the mode it came in. Nothing is transmitted here. */
static void tpl_select(const char *name);
static void tpl_refresh_list(void);
static void reply_prepare(const char *path)
{
    if (!path || !path[0] || tx_active()) return;
    if (!view_img || strcmp(view_path, path)) { open_view(path); if (!view_img) return; }
    char v[64];
    if (img_meta_get(view_meta, "call", v, sizeof v) && v[0]) snprintf(his_call, sizeof his_call, "%.23s", v);
    if (img_meta_get(view_meta, "snr", v, sizeof v)) rsv_from_snr(atof(v), lg_rs, sizeof lg_rs);
    /* the mode it came in: analog from the picture's data, digital ones are in rx/digital */
    if (strstr(path, "/digital/")) tx_mode_set(NMODEIDS);
    else if (img_meta_get(view_meta, "mode", v, sizeof v) && !strcmp(v, "nds")) tx_mode_set(NMODEIDS + 1);
    else if (img_meta_get(view_meta, "mode", v, sizeof v))
        for (int i = 0; i < NMODEIDS; i++) if (!strcmp(MODE_ID(i), v)) { tx_mode_set(i); break; }
    /* a template with the report: "Report", else one with "reply" in its name */
    tpl_refresh_list();
    int pick = -1;
    for (int i = 0; i < tpl_count && pick < 0; i++) if (!strcasecmp(tpl_names[i], "Report")) pick = i;
    for (int i = 0; i < tpl_count && pick < 0; i++) {
        char lo[48]; int k = 0;
        for (; tpl_names[i][k] && k < 47; k++) lo[k] = (char)tolower((unsigned char)tpl_names[i][k]);
        lo[k] = 0;
        if (strstr(lo, "reply")) pick = i;
    }
    if (pick >= 0) tpl_select(tpl_names[pick]);
    if (his_call[0] && !qso_start) qso_start = time(NULL);
    if (freq_auto || !lg_freq[0]) log_poll_freq();
    log_check_dupe();
    config_save();
    tx_prepare(0);
    if (his_call[0]) tx_set_msg("Reply ready - check it, then Send (F1)");
    else { tx_set_msg("Reply ready - type the callsign (no ID received), then Send"); log_focus = 0; caret_buf = NULL; }
}
/* the picture a Reply answers: the one being viewed, else the newest received */
static const char *reply_source(void) { return view_img && view_path[0] ? view_path : ngal > 0 ? gal[0].path : NULL; }

static int log_bar_click(int x, int y, int btn)
{
    int ly = log_bar_y(), was = log_focus;
    if (!(y >= ly && y < ly + LB_H && btn == 1)) { if (was >= 0) log_focus = -1; return 0; }
    static const int fx[4] = { 44, 170, 230, 310 }, fw[4] = { 104, 40, 40, 80 };
    for (int i = 0; i < 4; i++) if (x >= fx[i] && x < fx[i] + fw[i]) {
        size_t mx; char *f = log_field_ptr(i, &mx);
        if (log_focus == i) field_click(i == 0 ? F_BOLD : F_REG, fx[i], fw[i], f, x);   /* caret to the click */
        else caret_buf = NULL;                                                          /* new field: at the end */
        log_focus = i; ed_focus = 0; return 1;
    }
    log_focus = -1;
    if (cfg.cluster_spot && x >= width - 300 && x < width - 244) spot_received();
    else if (x >= width - 236 && x < width - 152) log_do();
    else if (x >= width - 142 && x < width - 86) log_reset_fields();
    else if (x >= width - 78 && x < width - 14) { log_dlg = 1; log_sel = 0; log_scroll = 0; log_confirm = 0; }
    return 1;
}
static void log_key(KeySym ks, const char *kb, int kl)
{
    if (ks == XK_Escape) { log_focus = -1; return; }
    if (ks == XK_Tab) { log_focus = (log_focus + 1) % 4; return; }
    if (ks == XK_Return || ks == XK_KP_Enter) { log_do(); return; }
    size_t mx; char *f = log_field_ptr(log_focus, &mx);
    int chg = line_edit(f, mx, ks, kb, kl, log_focus == 0 ? filt_call : log_focus == 3 ? filt_freq : filt_digit);
    if (chg) {
        tx_render();
        if (log_focus == 3) freq_auto = 0;
        if (log_focus == 0 && his_call[0] && !qso_start) { qso_start = time(NULL); if (!lg_freq[0] || freq_auto) { draw_log_bar(); flush_ui(); log_poll_freq(); } }
        if (log_focus == 0 || log_focus == 3) log_check_dupe();
    }
}
/* ============================================================ template editor
 * The big picture panel becomes the canvas (background + template at the
 * transmit mode's size), the tools take the place of the tuning and transmit
 * panels; the gallery stays, a click on a received picture pastes it in. */

static void tpl_refresh_list(void) { tpl_count = tpl_list(tpl_dir, tpl_names, 64); }

static int tpl_index(void)
{
    for (int i = 0; i < tpl_count; i++) if (!strcmp(tpl_names[i], cur_tpl.name)) return i;
    return 0;
}

static void tpl_select(const char *name)
{
    tpl_clear(&cur_tpl);
    if (!name || tpl_load(&cur_tpl, tpl_dir, name) != 0) {
        if (tpl_count > 0 && tpl_load(&cur_tpl, tpl_dir, tpl_names[0]) == 0) {}
        else tpl_init(&cur_tpl, "Empty");
    }
    snprintf(cfg.tpl, sizeof cfg.tpl, "%s", cur_tpl.name);
    tpl_dirty = 0; sel = -1;
}

static void tpl_save_cur(void)
{
    if (!cur_tpl.name[0]) snprintf(cur_tpl.name, sizeof cur_tpl.name, "Untitled");
    if (tpl_save(&cur_tpl, tpl_dir) == 0) { tpl_dirty = 0; snprintf(ed_msg, sizeof ed_msg, "Saved \"%s\"", cur_tpl.name); }
    else snprintf(ed_msg, sizeof ed_msg, "Cannot save to %.80s", tpl_dir);
    tpl_refresh_list();
    snprintf(cfg.tpl, sizeof cfg.tpl, "%s", cur_tpl.name);
    config_save();
}

static void tpl_step(int d)
{
    if (tpl_dirty) tpl_save_cur();
    tpl_refresh_list();
    if (tpl_count == 0) return;
    int i = (tpl_index() + d + tpl_count) % tpl_count;
    tpl_select(tpl_names[i]);
    config_save();
    tx_render();
}

static void edit_open(void)
{
    if (tx_active()) { tx_set_msg("Wait for the end of the transmission"); return; }
    close_view();
    edit_mode = 1; sel = -1; drag = 0; ed_focus = 0; del_confirm = 0; ed_msg[0] = 0;
    log_focus = -1;
}

static void edit_close(void)
{
    if (tpl_dirty) tpl_save_cur();
    edit_mode = 0; sel = -1; drag = 0; ed_focus = 0;
    tx_render();
}

static void ed_add_picture(const char *path)
{
    tobj *o = tpl_add(&cur_tpl, OBJ_IMAGE);
    if (!o) { snprintf(ed_msg, sizeof ed_msg, "Too many objects"); return; }
    snprintf(o->text, sizeof o->text, "%s", path);
    image *im = img_load(path);
    if (im && tx_bg) {
        double ar = (double)im->h / im->w * tx_bg->w / tx_bg->h;   /* keep the picture's shape */
        o->w = 0.42; o->h = o->w * ar;
        if (o->h > 0.6) { o->h = 0.6; o->w = o->h / ar; }
        o->x = 0.97 - o->w; o->y = 0.03;
    }
    image_free(im);
    o->shadow = 1;
    sel = cur_tpl.n - 1; tpl_dirty = 1;
    tx_render();
}

/* selection box of an object on the screen */
static void obj_screen(const tobj *o, int *x0, int *y0, int *x1, int *y1)
{
    *x0 = ex0 + (int)lround(o->x * ew); *y0 = ey0 + (int)lround(o->y * eh);
    *x1 = ex0 + (int)lround((o->x + o->w) * ew); *y1 = ey0 + (int)lround((o->y + o->h) * eh);
}

static void handle(int x, int y)
{
    ui_rrect(x - 5, y - 5, 11, 11, 3, RGB(255, 255, 255), 1);
    ui_rrect_line(x - 5, y - 5, 11, 11, 3, c.accent, 1);
}

static void draw_editor_canvas(void)
{
    int ph = lp_h();
    begin_buf(LX, LY, LPW, ph);
    fill(LX, LY, LPW, ph, c.bg);
    ui_rrect(LX, LY, LPW, ph, 10, c.panel2, 1);
    /* checkerboard hint that this is a canvas */
    for (int yy = LY + 2; yy < LY + ph - 2; yy += 16)
        for (int xx = LX + 2 + (((yy - LY) / 16) & 1) * 16; xx < LX + LPW - 2; xx += 32)
            ui_fill_a(xx, yy, 16, 16, RGB(255, 255, 255), 0.018);
    ui_rrect_line(LX, LY, LPW, ph, 10, c.accent, 0.9);
    pthread_mutex_lock(&tx_img_mutex);
    if (tx_img) {
        int dw, dh; fit_size(tx_img, LPW - 8, ph - 8, &dw, &dh);
        ex0 = LX + (LPW - dw) / 2; ey0 = LY + (ph - dh) / 2; ew = dw; eh = dh;
        ui_shadow(ex0, ey0, dw, dh, 2, 16, 0.5);
        put_rgb(tx_img, ex0, ey0, dw, dh);
    }
    pthread_mutex_unlock(&tx_img_mutex);
    chip(LX + 12, LY + 10, "EDIT", c.on_accent, c.accent);
    { char t[96]; snprintf(t, sizeof t, "%s  -  %s, %dx%d", cur_tpl.name, tx_name(), tx_w(), tx_h());
      ui_text_fit(F_SMALL, LX + 64, LY + 23, t, c.muted, LPW - 80); }
    if (sel >= 0 && sel < cur_tpl.n) {
        const tobj *o = &cur_tpl.o[sel];
        int x0, y0, x1, y1; obj_screen(o, &x0, &y0, &x1, &y1);
        if (o->type == OBJ_LINE) {
            handle(x0, y0); handle(x1, y1);
        } else {
            int a = x0 < x1 ? x0 : x1, b = y0 < y1 ? y0 : y1, w = abs(x1 - x0), h = abs(y1 - y0);
            ui_rect(a - 3, b - 3, w + 6, h + 6, RGB(0, 0, 0));
            ui_hline_dash(a - 2, a + w + 2, b - 2, c.cyan, 1); ui_hline_dash(a - 2, a + w + 2, b + h + 2, c.cyan, 1);
            ui_vline_dash(a - 2, b - 2, b + h + 2, c.cyan, 1); ui_vline_dash(a + w + 2, b - 2, b + h + 2, c.cyan, 1);
            handle(x1 + 3, y1 + 3);
        }
    }
    end_buf();
}
/* ---- tools panel: buttons are recorded while drawing, clicks look them up ---- */
enum { B_NONE, B_DONE, B_SAVE, B_NAME, B_ADD_TEXT, B_ADD_RECT, B_ADD_ELL, B_ADD_LINE, B_ADD_PIC, B_TEXTF,
       B_FONT_P, B_FONT_N, B_OUTL, B_SHAD, B_FILLED, B_SIZE_M, B_SIZE_P, B_W_M, B_W_P, B_A_M, B_A_P,
       B_UP, B_DOWN, B_COPY, B_DEL, B_T_PREV, B_T_NEXT, B_T_NEW, B_T_DEL, B_FILL0 = 100, B_LINE0 = 200 };
typedef struct { int x, y, w, h, id; } edbtn;
static edbtn edb[96];
static int nedb = 0;
static void eb(int x, int y, int w, int h, const char *label, int active, int id)
{
    if (id == B_DONE) button_primary(x, y, w, h, label);
    else button(x, y, w, h, label, active);
    if (nedb < 96) { edb[nedb].x = x; edb[nedb].y = y; edb[nedb].w = w; edb[nedb].h = h; edb[nedb].id = id; nedb++; }
}
static void eb_area(int x, int y, int w, int h, int id)
{
    if (nedb < 96) { edb[nedb].x = x; edb[nedb].y = y; edb[nedb].w = w; edb[nedb].h = h; edb[nedb].id = id; nedb++; }
}

static const unsigned char pal[12][3] = {
    {255,255,255}, {0,0,0}, {255,230,40}, {255,140,0}, {230,30,30}, {230,40,200},
    {40,90,255}, {0,200,255}, {40,210,60}, {20,40,120}, {128,128,128}, {120,70,30} };

/* rows of the tools panel: muted label left */
static void elabel(int x, int y, const char *s) { ui_text(F_SMALL, x, y, s, c.muted); }

static void draw_editor_tools(void)
{
    int x = RX0(), y = TUN_Y, w = RW(), h = TUN_H + 10 + TXP_H;
    nedb = 0;
    begin_buf(x, y, w, h);
    fill(x, y, w, h, c.bg);
    ui_rrect(x, y, w, h, 10, c.panel, 1);
    ui_rrect_line(x, y, w, h, 10, c.accent, 0.9);
    tobj *o = sel >= 0 && sel < cur_tpl.n ? &cur_tpl.o[sel] : NULL;

    elabel(x + 10, y + 23, "Template");
    field_box(x + 72, y + 6, 170, 26, cur_tpl.name, ed_focus == 2);
    eb_area(x + 72, y + 6, 170, 26, B_NAME);
    eb(x + 248, y + 6, 54, 26, tpl_dirty ? "Save*" : "Save", tpl_dirty, B_SAVE);
    eb(x + w - 84, y + 6, 74, 26, "Done", 1, B_DONE);
    ui_fill_a(x + 10, y + 36, w - 20, 1, RGB(255, 255, 255), 0.05);

    elabel(x + 10, y + 58, "Add");
    static const char *add[5] = { "Text", "Rect", "Ellipse", "Line", "Picture" };
    for (int i = 0; i < 5; i++) eb(x + 46 + i * 78, y + 40, 72, 26, add[i], 0, B_ADD_TEXT + i);

    elabel(x + 10, y + 92, "Text");
    { int on = o && o->type == OBJ_TEXT;
      if (on) field_box(x + 46, y + 74, w - 56, 26, o->text, ed_focus == 1);
      else { ui_rrect(x + 46, y + 74, w - 55, 27, 5, c.inset, 1); ui_rrect_line(x + 46, y + 74, w - 55, 27, 5, c.ctrl, 1);
             ui_text(F_SMALL, x + 53, y + 91, "select a text object to edit it", c.muted); }
      eb_area(x + 46, y + 74, w - 56, 26, B_TEXTF); }
    { static const char *mac[10][2] = { {"%M","my call"}, {"%C","his"}, {"%R","RST"}, {"%T","UTC"}, {"%D","date"}, {"%F","MHz"},
                                        {"%S","SNR"}, {"%O","offset"}, {"%K","clock"}, {"%Q","report"} };
      int mx = x + 46, tw = 0;                       /* spread the ten over the row, whatever the font size */
      for (int i = 0; i < 10; i++) tw += ui_text_w(F_SMALLB, mac[i][0]) + 3 + ui_text_w(F_SMALL, mac[i][1]);
      int gap = (w - 56 - tw) / 9; if (gap > 12) gap = 12; if (gap < 3) gap = 3;
      for (int i = 0; i < 10; i++) { mx += ui_text(F_SMALLB, mx, y + 116, mac[i][0], c.cyan) + 3; mx += ui_text(F_SMALL, mx, y + 116, mac[i][1], c.muted) + gap; } }

    elabel(x + 10, y + 142, "Font");
    eb(x + 46, y + 124, 26, 26, "<", 0, B_FONT_P);
    { const char *fn = o && o->type == OBJ_TEXT ? o->font : tpl_font_name(0);
      char t[64]; snprintf(t, sizeof t, "%.40s", fn[0] ? fn : "-"); size_t L = strlen(t); if (L > 4 && !strcasecmp(t + L - 4, ".ttf")) t[L - 4] = 0;
      ui_rrect(x + 76, y + 124, 171, 27, 5, c.inset, 1);
      ui_text_fit(F_REG, x + 83, y + 142, t, o && o->type == OBJ_TEXT ? c.text : c.muted, 158); }
    eb(x + 250, y + 124, 26, 26, ">", 0, B_FONT_N);
    eb(x + 286, y + 124, 76, 26, "Outline", o && o->outline, B_OUTL);
    eb(x + 368, y + 124, 70, 26, "Shadow", o && o->shadow, B_SHAD);
    eb(x + 444, y + 124, 64, 26, "Filled", o && o->filled, B_FILLED);

    static const char *rown[2] = { "Fill", "Line" };
    for (int r = 0; r < 2; r++) {
        int yy = y + 160 + r * 30;
        elabel(x + 10, yy + 16, rown[r]);
        const unsigned char *cur = o ? (r ? o->line : o->fill) : NULL;
        for (int i = 0; i < 12; i++) {
            int sx = x + 46 + i * 30;
            int same = cur && !memcmp(cur, pal[i], 3);
            if (same) ui_rrect_line(sx - 3, yy - 3, 32, 30, 7, c.accent, 1);
            ui_rrect(sx, yy, 26, 24, 5, rgb(pal[i][0], pal[i][1], pal[i][2]), 1);
            ui_rrect_line(sx, yy, 26, 24, 5, RGB(255, 255, 255), same ? 0.6 : 0.12);
            eb_area(sx, yy, 26, 24, (r ? B_LINE0 : B_FILL0) + i);
        }
    }

    { int yy = y + 226; char t[32];
      elabel(x + 10, yy + 18, "Size");
      eb(x + 46, yy, 26, 26, "-", 0, B_SIZE_M);
      if (o) snprintf(t, sizeof t, "%.0f%%", (o->type == OBJ_TEXT ? o->h : fmax(fabs(o->w), fabs(o->h))) * 100); else snprintf(t, sizeof t, "-");
      ui_text(F_BOLD, x + 97 - ui_text_w(F_BOLD, t) / 2, yy + 18, t, c.text);
      eb(x + 122, yy, 26, 26, "+", 0, B_SIZE_P);
      elabel(x + 166, yy + 18, "Width");
      eb(x + 210, yy, 26, 26, "-", 0, B_W_M);
      if (o) snprintf(t, sizeof t, "%.1f", o->lw); else snprintf(t, sizeof t, "-");
      ui_text(F_BOLD, x + 257 - ui_text_w(F_BOLD, t) / 2, yy + 18, t, c.text);
      eb(x + 278, yy, 26, 26, "+", 0, B_W_P);
      elabel(x + 322, yy + 18, "Alpha");
      eb(x + 366, yy, 26, 26, "-", 0, B_A_M);
      if (o) snprintf(t, sizeof t, "%d%%", o->alpha); else snprintf(t, sizeof t, "-");
      ui_text(F_BOLD, x + 417 - ui_text_w(F_BOLD, t) / 2, yy + 18, t, c.text);
      eb(x + 442, yy, 26, 26, "+", 0, B_A_P); }

    { int yy = y + 262;
      elabel(x + 10, yy + 18, "Layer");
      eb(x + 56, yy, 60, 26, "Up", 0, B_UP);
      eb(x + 120, yy, 60, 26, "Down", 0, B_DOWN);
      eb(x + 184, yy, 60, 26, "Copy", 0, B_COPY);
      eb(x + 248, yy, 70, 26, "Delete", 0, B_DEL);
      char t[48]; snprintf(t, sizeof t, "%d object%s", cur_tpl.n, cur_tpl.n == 1 ? "" : "s");
      chip(x + 332, yy + 4, t, c.muted, c.panel2); }
    ui_fill_a(x + 10, y + 295, w - 20, 1, RGB(255, 255, 255), 0.05);

    { int yy = y + 302;
      elabel(x + 10, yy + 18, "Templates");
      eb(x + 84, yy, 26, 26, "<", 0, B_T_PREV);
      eb(x + 114, yy, 26, 26, ">", 0, B_T_NEXT);
      eb(x + 150, yy, 56, 26, "New", 0, B_T_NEW);
      eb(x + 212, yy, 96, 26, del_confirm ? "Really?" : "Delete tpl", del_confirm, B_T_DEL);
      char t[48]; snprintf(t, sizeof t, "%d saved", tpl_count);
      chip(x + 320, yy + 4, t, c.muted, c.panel2); }

    if (ed_msg[0]) { ui_circle(x + 15, y + 348, 4, c.yellow, 1); ui_text_fit(F_SMALL, x + 25, y + 352, ed_msg, c.yellow, w - 35); }
    ui_text(F_SMALL, x + 10, y + 378, "Tip: click a received picture in the gallery below to paste it into the template.", c.muted);
    end_buf();
}
static void ed_changed(void) { tpl_dirty = 1; tx_render(); }

static void ed_tool(int id)
{
    tobj *o = sel >= 0 && sel < cur_tpl.n ? &cur_tpl.o[sel] : NULL;
    if (id != B_T_DEL) del_confirm = 0;
    ed_focus = 0; ed_fresh = 0;
    ed_msg[0] = 0;
    if (id >= B_FILL0 && id < B_FILL0 + 12) { if (o) { memcpy(o->fill, pal[id - B_FILL0], 3); if (o->type == OBJ_RECT || o->type == OBJ_ELLIPSE) o->filled = 1; ed_changed(); } return; }
    if (id >= B_LINE0 && id < B_LINE0 + 12) { if (o) { memcpy(o->line, pal[id - B_LINE0], 3); if (o->type == OBJ_TEXT) o->outline = 1; if (o->lw < 0.5) o->lw = 2; ed_changed(); } return; }
    switch (id) {
    case B_DONE: edit_close(); break;
    case B_SAVE: tpl_save_cur(); break;
    case B_NAME: ed_focus = 2; break;
    case B_ADD_TEXT: case B_ADD_RECT: case B_ADD_ELL: case B_ADD_LINE: {
        static const obj_type ty[4] = { OBJ_TEXT, OBJ_RECT, OBJ_ELLIPSE, OBJ_LINE };
        if (tpl_add(&cur_tpl, ty[id - B_ADD_TEXT])) { sel = cur_tpl.n - 1; if (id == B_ADD_TEXT) { ed_focus = 1; ed_fresh = 1; } ed_changed(); }
        else snprintf(ed_msg, sizeof ed_msg, "Too many objects");
        break; }
    case B_ADD_PIC:
        if (ngal > 0) ed_add_picture(gal[0].path);
        else snprintf(ed_msg, sizeof ed_msg, "Nothing received yet - pictures come from the gallery");
        break;
    case B_TEXTF: if (o && o->type == OBJ_TEXT) ed_focus = 1; else snprintf(ed_msg, sizeof ed_msg, "Select a text object first"); break;
    case B_FONT_P: case B_FONT_N:
        if (o && o->type == OBJ_TEXT && tpl_font_count() > 0) {
            int n = tpl_font_count(), i = (tpl_font_index(o->font) + (id == B_FONT_N ? 1 : -1) + n) % n;
            snprintf(o->font, sizeof o->font, "%s", tpl_font_name(i)); ed_changed();
        }
        break;
    case B_OUTL: if (o) { o->outline = !o->outline; if (o->outline && o->lw < 0.5) o->lw = 2; ed_changed(); } break;
    case B_SHAD: if (o) { o->shadow = !o->shadow; ed_changed(); } break;
    case B_FILLED: if (o) { o->filled = !o->filled; ed_changed(); } break;
    case B_SIZE_M: case B_SIZE_P:
        if (o) {
            double f = id == B_SIZE_P ? 1.1 : 1 / 1.1;
            if (o->type == OBJ_TEXT) o->h = fmax(0.02, fmin(0.6, o->h * f));
            else { double cx = o->x + o->w / 2, cy = o->y + o->h / 2; o->w *= f; o->h *= f; o->x = cx - o->w / 2; o->y = cy - o->h / 2; }
            ed_changed();
        }
        break;
    case B_W_M: if (o) { o->lw = fmax(0, o->lw - 0.5); ed_changed(); } break;
    case B_W_P: if (o) { o->lw = fmin(20, o->lw + 0.5); ed_changed(); } break;
    case B_A_M: if (o) { o->alpha = o->alpha > 10 ? o->alpha - 10 : 10; ed_changed(); } break;
    case B_A_P: if (o) { o->alpha = o->alpha < 90 ? o->alpha + 10 : 100; ed_changed(); } break;
    case B_UP: if (o && sel < cur_tpl.n - 1) { tpl_move(&cur_tpl, sel, 1); sel++; ed_changed(); } break;
    case B_DOWN: if (o && sel > 0) { tpl_move(&cur_tpl, sel, -1); sel--; ed_changed(); } break;
    case B_COPY:
        if (o && cur_tpl.n < TPL_MAXOBJ) {
            cur_tpl.o[cur_tpl.n] = *o; cur_tpl.o[cur_tpl.n].cache = NULL; cur_tpl.o[cur_tpl.n].cache_path[0] = 0;
            cur_tpl.o[cur_tpl.n].x += 0.03; cur_tpl.o[cur_tpl.n].y += 0.03;
            sel = cur_tpl.n++; ed_changed();
        }
        break;
    case B_DEL: if (o) { tpl_delete(&cur_tpl, sel); sel = -1; ed_changed(); } break;
    case B_T_PREV: tpl_step(-1); break;
    case B_T_NEXT: tpl_step(1); break;
    case B_T_NEW: {
        if (tpl_dirty) tpl_save_cur();
        char nm[48]; int k = 1;
        do { snprintf(nm, sizeof nm, k == 1 ? "New" : "New %d", k); k++; }
        while (k < 100 && ({ int f = 0; for (int i = 0; i < tpl_count; i++) f |= !strcmp(tpl_names[i], nm); f; }));
        tpl_clear(&cur_tpl); tpl_init(&cur_tpl, nm); sel = -1;
        tpl_save_cur(); tx_render(); ed_focus = 2;
        snprintf(ed_msg, sizeof ed_msg, "New template - type its name, then add objects");
        break; }
    case B_T_DEL:
        if (!del_confirm) { del_confirm = 1; break; }
        del_confirm = 0;
        tpl_remove(tpl_dir, cur_tpl.name);
        tpl_refresh_list();
        if (tpl_count == 0) { tpl_make_defaults(tpl_dir, "%M"); tpl_refresh_list(); }
        tpl_select(tpl_names[0]); config_save(); tx_render();
        snprintf(ed_msg, sizeof ed_msg, "Template deleted");
        break;
    }
}

/* mouse in editor mode; returns 1 if used */
static int ed_click(int mx, int my, int btn)
{
    /* tools */
    if (mx >= RX0() && my >= TUN_Y && my < TXP_Y + TXP_H) {
        if (btn != 1) return 1;
        for (int i = nedb - 1; i >= 0; i--)
            if (hit(mx, my, edb[i].x, edb[i].y, edb[i].w, edb[i].h)) {
                int was = ed_focus, id = edb[i].id;
                ed_tool(id);
                /* a click in the focused text / name field moves the caret there */
                char *f = id == B_TEXTF && sel >= 0 && sel < cur_tpl.n ? cur_tpl.o[sel].text : id == B_NAME ? cur_tpl.name : NULL;
                if (f && ((id == B_TEXTF && was == 1 && ed_focus == 1) || (id == B_NAME && was == 2 && ed_focus == 2)))
                    field_click(F_REG, edb[i].x, edb[i].w, f, mx);
                else if (f) caret_buf = NULL;              /* newly focused: caret at the end */
                break;
            }
        draw_editor_tools(); draw_editor_canvas(); draw_rx_status(); flush_ui();
        return 1;
    }
    /* canvas (whole left panel) */
    if (mx >= LX && mx < LX + LPW && my >= LY && my < LY + lp_h()) {
        if (btn != 1) { if (btn == 3) { sel = -1; draw_editor_canvas(); draw_editor_tools(); } return 1; }
        ed_focus = 0; del_confirm = 0; ed_fresh = 0;
        double fx = (mx - ex0) / (double)ew, fy = (my - ey0) / (double)eh;
        drag = 0;
        if (sel >= 0 && sel < cur_tpl.n) {
            const tobj *o = &cur_tpl.o[sel];
            int x0, y0, x1, y1; obj_screen(o, &x0, &y0, &x1, &y1);
            if (abs(mx - x1 - 3) <= 7 && abs(my - y1 - 3) <= 7) drag = 2;            /* corner / line end */
            else if (o->type == OBJ_LINE && abs(mx - x0) <= 7 && abs(my - y0) <= 7) drag = 3;
            else if (o->type == OBJ_LINE && abs(mx - x1) <= 7 && abs(my - y1) <= 7) drag = 2;
        }
        if (!drag) {
            sel = tpl_hit(&cur_tpl, fx, fy, tx_bg ? (double)tx_bg->h / tx_bg->w : 0.8);
            if (sel >= 0) drag = 1;
        }
        if (sel >= 0) drag_start = cur_tpl.o[sel];
        drag_fx = fx; drag_fy = fy;
        draw_editor_canvas(); draw_editor_tools(); flush_ui();
        return 1;
    }
    /* gallery: handled by right_click (pastes the picture) */
    return 0;
}

static void ed_motion(int mx, int my)
{
    if (!drag || sel < 0 || sel >= cur_tpl.n) return;
    double dx = (mx - ex0) / (double)ew - drag_fx, dy = (my - ey0) / (double)eh - drag_fy;
    tobj *o = &cur_tpl.o[sel];
    const tobj *s = &drag_start;
    if (drag == 1) { o->x = s->x + dx; o->y = s->y + dy; }
    else if (drag == 2) {
        if (o->type == OBJ_TEXT) o->h = fmax(0.02, fmin(0.6, s->h + dy));
        else if (o->type == OBJ_LINE) { o->w = s->w + dx; o->h = s->h + dy; }
        else { o->w = fmax(0.02, s->w + dx); o->h = fmax(0.02, s->h + dy); }
    } else if (drag == 3) { o->x = s->x + dx; o->y = s->y + dy; o->w = s->w - dx; o->h = s->h - dy; }
    tpl_dirty = 1;
    tx_render();
    draw_editor_canvas();
    flush_ui();
}

static void ed_release(void)
{
    if (!drag) return;
    drag = 0;
    draw_editor_tools(); flush_ui();
}

static void ed_key(KeySym ks, const char *kb, int kl)
{
    tobj *o = sel >= 0 && sel < cur_tpl.n ? &cur_tpl.o[sel] : NULL;
    if (ed_focus == 1 && o && o->type == OBJ_TEXT) {
        if (ks == XK_Escape || ks == XK_Return || ks == XK_KP_Enter || ks == XK_Tab) { ed_focus = 0; return; }
        if (kl > 0 || ks == XK_BackSpace || ks == XK_Delete) {             /* (not on Shift or an arrow) */
            if (ed_fresh) { o->text[0] = 0; caret_buf = NULL; }            /* typing replaces the default */
            ed_fresh = 0;
        }
        if (line_edit(o->text, sizeof o->text, ks, kb, kl, NULL)) ed_changed();
        else draw_editor_tools();                                          /* the caret moved */
        return;
    }
    if (ed_focus == 2) {
        if (ks == XK_Escape || ks == XK_Tab) { ed_focus = 0; return; }
        if (ks == XK_Return || ks == XK_KP_Enter) { ed_focus = 0; tpl_save_cur(); return; }
        if (line_edit(cur_tpl.name, 40, ks, kb, kl, filt_name)) tpl_dirty = 1;
        else draw_editor_tools();
        return;
    }
    ed_focus = 0;
    if (ks == XK_Escape) { if (sel >= 0) sel = -1; else edit_close(); return; }
    if (ks == XK_F1) { snprintf(ed_msg, sizeof ed_msg, "Press Done first, then send"); return; }
    if (!o) return;
    double px = tx_bg ? 1.0 / tx_bg->w : 0.003, py = tx_bg ? 1.0 / tx_bg->h : 0.004;
    if (ks == XK_Delete || ks == XK_BackSpace) { tpl_delete(&cur_tpl, sel); sel = -1; ed_changed(); }
    else if (ks == XK_Left) { o->x -= px; ed_changed(); }
    else if (ks == XK_Right) { o->x += px; ed_changed(); }
    else if (ks == XK_Up) { o->y -= py; ed_changed(); }
    else if (ks == XK_Down) { o->y += py; ed_changed(); }
}

/* clicks in the right column; returns 1 if handled */
/* 0: not here, 1: redraw everything, 2: only the TX panel changed, 3: only the gallery */
static int right_click(int x, int y, int btn)
{
    int X = RX0(), cx = X + 264 + 22, cw = RW() - 264 - 32;
    if (!edit_mode && btn >= 1 && btn <= 5 && btn != 2 && y >= TUN_Y + 5 && y < TUN_Y + 24)
        for (int i = 0; i < 3; i++)
            if (x >= wf_ctl_x[i] && x < wf_ctl_x[i] + wf_ctl_w[i]) {     /* waterfall speed / range / big */
                int d = (btn == 3 || btn == 4) ? 2 : 1;
                if (i == 0) cfg.wf_speed = (cfg.wf_speed + d) % 3;
                else if (i == 1) cfg.wf_range = (cfg.wf_range + d) % 3;
                else { cfg.wf_big = !cfg.wf_big; gal_scroll = 0; }
                config_save(); return 1;
            }
    if (!edit_mode && y >= TXP_Y && y < TXP_Y + TXP_H && x >= X) {
        if (hit(x, y, cx + 44, TXP_Y + 66, 120, 28) && btn >= 3 && btn <= 5 && !tx_active()) {   /* back: right click / wheel up */
            int d = btn == 5 ? 1 : -1;
            tx_mode_set(tx_mode_i + d); config_save(); tx_prepare(0);
            return 2;
        }
        if (!tx_active() && btn >= 1 && btn <= 5 && btn != 2 && hit(x, y, X + 10 + 264 - 52, TXP_Y + 32, 48, 22)) {
            int d = (btn == 3 || btn == 4) ? -1 : 1;    /* 3D: off, 1, 2, 3 (right click / wheel: back) */
            cfg.tx3d = (cfg.tx3d + 4 + d) % 4;
            if (cfg.tx3d && !tx_is_digital() && sstv_is_bw(tx_mode())) tx_set_msg("3D needs a colour mode");
            else tx_set_msg("");
            config_save(); tx_prepare(0); return 2;
        }
        if (!tx_is_digital() && !tx_active() && btn == 1 && hit(x, y, cx + 44, TXP_Y + 187, 120, 26)) {
            cfg.fskid = !cfg.fskid; config_save(); return 2;
        }
        {   /* own clock correction on/off (right click: forget the measurements) */
            int bx = cx + 172, bw = tx_is_digital() ? 0 : cw - 172;   /* analog: next to FSK ID (the DRM row is full) */
            if (!tx_active() && bw >= 90 && (btn == 1 || btn == 3) && hit(x, y, bx, TXP_Y + 187, bw, 26)) {
                if (btn == 3) { cfg.nclk = 0; cfg.txclk = 0; live_set_clock(lv, NAN); }
                else if (!isnan(own_clock())) cfg.txclk = !cfg.txclk;
                config_save(); return 2;
            }
        }
        if (tx_is_nds() && !tx_active() && btn >= 1 && btn <= 5 && btn != 2 && y >= TXP_Y + 185) {
            int d = (btn == 3 || btn == 4) ? -1 : 1, hitp = 0;
            for (int i = 0; i < 3; i++) if (btn == 1 && hit(x, y, cx + 44 + i * 44, TXP_Y + 187, 40, 26)) { cfg.nds_level = i; hitp = 1; }
            if (hit(x, y, cx + 44, TXP_Y + 217, 84, 26)) { cfg.nds_kb = 2 + (cfg.nds_kb - 2 + 4 + d) % 4; hitp = 1; }   /* 2 .. 5 kB */
            if (hitp) { config_save(); return 2; }
        }
        if (tx_is_drm() && !tx_active() && btn >= 1 && btn <= 5 && btn != 2 && y >= TXP_Y + 185) {
            int d = (btn == 3 || btn == 4) ? -1 : 1, hitp = 1, size = 0;
            if (hit(x, y, cx + 44, TXP_Y + 187, 34, 26)) cfg.drm_rob = (cfg.drm_rob + 3 + d) % 3;
            else if (hit(x, y, cx + 82, TXP_Y + 187, 70, 26)) cfg.drm_qam = (cfg.drm_qam + 3 + d) % 3;
            else if (hit(x, y, cx + 156, TXP_Y + 187, 52, 26)) cfg.drm_prot = !cfg.drm_prot;
            else if (hit(x, y, cx + 212, TXP_Y + 187, 50, 26)) cfg.drm_so = !cfg.drm_so;
            else if (hit(x, y, cx + 44, TXP_Y + 217, 84, 26)) { cfg.drm_size = (cfg.drm_size + NDRMSIZE + d) % NDRMSIZE; size = 1; }
            else if (hit(x, y, cx + 132, TXP_Y + 217, 84, 26)) { cfg.drm_kb = (cfg.drm_kb + NDRMKB + d) % NDRMKB; size = 1; }
            else if (hit(x, y, cx + 220, TXP_Y + 217, 58, 26)) cfg.drm_rs = (cfg.drm_rs + 5 + d) % 5;
            else hitp = 0;
            if (hitp) { config_save(); if (size) tx_prepare(0); return 2; }
        }
        int camw = cw - 84 >= 150 ? 58 : 0;
        if (camw && btn == 3 && !tx_active() && hit(x, y, cx + cw - camw, TXP_Y + 28, camw, 28)) {   /* next camera */
            cam_live(cam_mode == 1 ? cfg.cam + 1 : cfg.cam); return 2;
        }
        if (btn == 3 && cw - 216 >= 56 && hit(x, y, cx + 216, TXP_Y + 148, cw - 216, 28)) { lvl_open(); return 1; }   /* TX level wizard */
        if (btn != 1) return 2;
        if (cw - 216 >= 56 && hit(x, y, cx + 216, TXP_Y + 148, cw - 216, 28)) {   /* tune tone on / off */
            if (tx_active()) { if (tx_kind == 3) atomic_store(&tx_abort, 1); else tx_set_msg("Wait for the end of the transmission (or abort)"); }
            else { tx_kind = 3; tx_set_msg(""); atomic_store(&tx_req, 1); }
            return 2;
        }
        if (tx_active() && cfg.cluster_spot && tx_kind != 3 && hit(x, y, cx + 130, TXP_Y + 148, 80, 28)) { spot_me(); draw_log_bar(); draw_tx_panel(); return 2; }
        if (tx_active() && !hit(x, y, cx, TXP_Y + 146, 120, 32)) { tx_set_msg("Wait for the end of the transmission (or abort)"); return 2; }
        int nw = cw - 44 - 26 - 26 - 70 - 12;
        if (camw && hit(x, y, cx + cw - camw, TXP_Y + 28, camw, 28)) { if (cam_mode == 1) cam_snap(); else cam_live(cfg.cam); }
        else if (cam_mode && !tx_nfiles && (hit(x, y, cx, TXP_Y + 28, 34, 28) || hit(x, y, cx + 40, TXP_Y + 28, 34, 28))) tx_prepare(1);
        else if (hit(x, y, cx, TXP_Y + 28, 34, 28) && tx_nfiles) { tx_idx = (tx_idx + tx_nfiles - 1) % tx_nfiles; tx_prepare(1); }
        else if (hit(x, y, cx + 40, TXP_Y + 28, 34, 28) && tx_nfiles) { tx_idx = (tx_idx + 1) % tx_nfiles; tx_prepare(1); }
        else if (hit(x, y, cx + 44, TXP_Y + 66, 120, 28)) { mode_menu = 2; return 1; }
        else if (hit(x, y, cx + 44, TXP_Y + 104, 26, 28)) tpl_step(-1);
        else if (hit(x, y, cx + 78 + nw, TXP_Y + 104, 26, 28)) tpl_step(1);
        else if (hit(x, y, cx + cw - 64, TXP_Y + 104, 64, 28)) { edit_open(); return 1; }
        else if (hit(x, y, cx, TXP_Y + 146, 120, 32)) { tx_toggle(); return 1; }
        else if (hit(x, y, cx + 130, TXP_Y + 148, 80, 28) && nds_fix_idx >= 0) { tx_kind = 6; tx_set_msg(""); atomic_store(&tx_req, 1); }
        else if (hit(x, y, cx + 130, TXP_Y + 148, 80, 28) && fix_idx >= 0) { tx_kind = 2; tx_set_msg(""); atomic_store(&tx_req, 1); }
        else if (hit(x, y, cx + 130, TXP_Y + 148, 80, 28)) { tx_scan(); tx_prepare(1); }
        return 2;
    }
    if (btn == 1 && !edit_mode && hit(x, y, X + RW() - 100, GAL_Y + 5, 90, 20)) { ftp_dlg_open(); return 1; }
    if (btn == 1 && cal_h() && y >= log_bar_y() - 12 - cal_h() && y < log_bar_y() - 12 && x >= X) {
        for (int i = 0; i < 2; i++)                      /* the tabs: events / spots */
            if (hit(x, y, tab_x[i] - 4, tab_y, tab_w[i] + 8, 22)) {
                if (cfg.bottom_tab != i) { cfg.bottom_tab = i; spot_scroll = 0; config_save(); }
                return 3;
            }
        if (snd_sw_w && hit(x, y, snd_sw_x, cal_sw_y, snd_sw_w, 19)) {   /* sending spots on / off */
            cfg.cluster_spot = !cfg.cluster_spot; config_save();
            log_say(cfg.cluster_spot ? "Spot me (during TX) and Spot (log bar) buttons on - only a click sends" : "Sending spots off", 1);
            draw_log_bar(); if (!edit_mode) draw_tx_panel();
            return 3;
        }
        if (hit(x, y, cal_tz_x - 7, cal_sw_y, cal_tz_w, 19)) { cfg.cal_local = !cfg.cal_local; config_save(); return 3; }   /* UTC / local */
        if (hit(x, y, cal_sw_x, cal_sw_y, cal_sw_w, 19)) {        /* web list / spots on / off */
            if (cfg.bottom_tab) { cfg.spots_online = !cfg.spots_online; spots_online(cfg.spots_online); }
            else { cfg.contests_online = !cfg.contests_online; contests_online(cfg.contests_online); }
            config_save();
            return 3;
        }
        for (int i = 0; i < spot_n; i++)                 /* a spot: the radio to its frequency */
            if (y >= spot_ly[i] - 15 && y < spot_ly[i] + 5) { spot_tune(&spot_row[i]); return 3; }
        for (int i = 0; i < cal_n; i++)                  /* a contest line: its rules page */
            if (y >= cal_ly[i] - 15 && y < cal_ly[i] + 5 && cal_url[i][0]) { open_url(cal_url[i]); return 3; }
        return 3;
    }
    if ((btn == 4 || btn == 5) && cfg.bottom_tab && cal_h() && y >= log_bar_y() - 12 - cal_h() && y < log_bar_y() - 12 && x >= X) {
        spot_scroll += btn == 5 ? 1 : -1;                /* the spot list scrolls (draw_spots keeps it in range) */
        return 3;
    }
    if (y >= GAL_Y && y < log_bar_y() - 12 && x >= X) {
        if (btn == 4) { if (gal_scroll > 0) gal_scroll--; return 3; }
        if (btn == 5) { if (gal_rows() && (gal_scroll + gal_rows()) * gal_cols() < ngal) gal_scroll++; return 3; }
        if (btn != 1 && btn != 3) return 3;
        int k = (x - X - 8) / (TW + 8), r = (y - GAL_Y - 26) / (TH + 8);
        if (k >= 0 && k < gal_cols() && r >= 0 && r < gal_rows() && y >= GAL_Y + 26) {
            int i = gal_scroll * gal_cols() + r * gal_cols() + k;
            if (i < ngal && btn == 3) {                  /* right click: View / Delete */
                if (edit_mode) return 3;
                gal_menu = i + 1; gal_menu_x = x; gal_menu_y = y;
                if (gal_menu_x + GM_W > width - 8) gal_menu_x = width - 8 - GM_W;
                if (gal_menu_y + GM_H > height - 30) gal_menu_y = height - 30 - GM_H;
                return 1;
            }
            if (i < ngal) { if (edit_mode) ed_add_picture(gal[i].path); else open_view(gal[i].path); return 1; }
        }
        return 3;
    }
    return 0;
}

static void usage(const char *prog)
{
    fprintf(stderr, "Usage: %s [-r host:port|none] [-c CALLSIGN] [-l log.adi] [-f test.wav [-s speed]] [-x tx.wav] [--stdin [rate]] [recording.wav]\n"
                    "  The radio is normally set up in the program (Radio button): the program then\n"
                    "  starts and stops Hamlib's rigctld by itself and remembers the settings.\n"
                    "  -r  use an already running rigctld instead ('none' = no PTT control / VOX)\n"
                    "  -c  your callsign (saved; %%M in the picture templates)\n"
                    "  -l  ADIF log file (default ~/sstvnext_log.adi)\n"
                    "  -f  test: play a WAV recording into the receiver instead of the sound card\n"
                    "  -s  test: speed of -f (e.g. 10 = ten times real time)\n"
                    "  -x  test: transmit into a WAV file instead of the sound card\n"
                    "  --stdin [rate]  (or -i) receive raw 16-bit mono audio from standard input, e.g.\n"
                    "      from an SDR: rtl_fm -M usb -f 14.230M -s 48k - | sstv_next --stdin 48000\n"
                    "      (default rate %d Hz; it appears as an extra audio input, not saved)\n"
                    "  A recording (WAV, MP3, AAC...) named alone, or dropped on the icon, is decoded at once,\n"
                    "  as with Audio input > Decode recording...\n", prog, AUDIO_RATE);
}

/* ---- paste (Ctrl+V: the clipboard; middle click: the X selection) into the focused text
   field, e.g. a /dev/serial/by-id/... path into the Port field. The text goes in as if
   typed: the field's own filter applies; only the first line, printable ASCII. */
static int paste_target(void)
{
    if (rig_dlg || ftp_dlg || wl_dlg) return 1;
    if (log_dlg || lvl_dlg) return 0;
    return log_focus >= 0 || (edit_mode && (ed_focus == 1 || ed_focus == 2));
}
static void paste_text(const char *t, size_t n)
{
    char b[256]; int k = 0;
    while (n > 0 && (*t == ' ' || *t == '\t' || *t == '\r' || *t == '\n')) { t++; n--; }
    for (size_t i = 0; i < n && k < (int)sizeof b - 1; i++) {
        unsigned char ch = (unsigned char)t[i];
        if (ch == '\r' || ch == '\n') break;
        if (ch == '\t') ch = ' ';
        if (ch >= 32 && ch <= 126) b[k++] = (char)ch;
    }
    while (k > 0 && b[k - 1] == ' ') k--;
    b[k] = 0;
    if (!k || !paste_target()) return;
    if (rig_dlg) { rig_dlg_key(NoSymbol, b, k); redraw_dialog(); }
    else if (ftp_dlg) { ftp_dlg_key(NoSymbol, b, k); redraw_dialog(); }
    else if (wl_dlg) { wl_dlg_key(NoSymbol, b, k); redraw_dialog(); }
    else if (log_focus >= 0) { log_key(NoSymbol, b, k); draw_log_bar(); flush_ui(); }
    else if (edit_mode) { ed_key(NoSymbol, b, k); draw_editor_tools(); draw_editor_canvas(); flush_ui(); }
}
#ifdef _WIN32
static void paste_request(int primary)
{
    (void)primary;                                   /* Windows has only the clipboard */
    char b[1024]; int n = winx_clipboard(b, sizeof b);
    if (n > 0) paste_text(b, (size_t)n);
}
#else
static Atom paste_prop, paste_utf8;
static void paste_request(int primary)
{
    if (!paste_prop) { paste_prop = XInternAtom(dpy, "SSTVNEXT_PASTE", False); paste_utf8 = XInternAtom(dpy, "UTF8_STRING", False); }
    Atom sel = primary ? XA_PRIMARY : XInternAtom(dpy, "CLIPBOARD", False);
    XConvertSelection(dpy, sel, paste_utf8, paste_prop, win, CurrentTime);
}
static void paste_arrived(XSelectionEvent *se)
{
    if (se->property == None) {                      /* no UTF-8 offered: ask once more for plain text */
        if (se->target == paste_utf8) XConvertSelection(dpy, se->selection, XA_STRING, paste_prop, win, CurrentTime);
        return;
    }
    Atom type; int fmt; unsigned long n = 0, after = 0; unsigned char *data = NULL;
    if (XGetWindowProperty(dpy, win, se->property, 0, 1024, True, AnyPropertyType, &type, &fmt, &n, &after, &data) == Success && data) {
        if (fmt == 8 && n > 0) paste_text((const char *)data, n);
        XFree(data);
    }
}
#endif

int main(int argc, char **argv)
{
#ifdef _WIN32
    win_setup_home();                    /* HOME = the user profile folder, so ~/... paths work */
#endif
    config_load();
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-r") && i + 1 < argc) {
            const char *a = argv[++i];
            cli_rig = 1;
            if (strcmp(a, "none")) {
                char host[64] = "127.0.0.1"; int port = 4532;
                const char *col = strrchr(a, ':');
                if (col) { size_t n = (size_t)(col - a); if (n >= sizeof host) n = sizeof host - 1; memcpy(host, a, n); host[n] = 0; port = atoi(col + 1); }
                else snprintf(host, sizeof host, "%.60s", a);
                if (port <= 0 || port > 65535) { usage(argv[0]); return 1; }
                rig_use_external(host, port);
            }
        } else if (!strcmp(argv[i], "-l") && i + 1 < argc) snprintf(log_path, sizeof log_path, "%.290s", argv[++i]);
        else if (!strcmp(argv[i], "-c") && i + 1 < argc) {
            snprintf(cfg.call, sizeof cfg.call, "%.20s", argv[++i]);
            for (char *q = cfg.call; *q; q++) if (*q >= 'a' && *q <= 'z') *q = (char)(*q - 32);
        }
        else if (!strcmp(argv[i], "-f") && i + 1 < argc) snprintf(test_wav, sizeof test_wav, "%.290s", argv[++i]);
        else if (!strcmp(argv[i], "-s") && i + 1 < argc) test_speed = atof(argv[++i]);
        else if (!strcmp(argv[i], "--stdin") || !strcmp(argv[i], "-i")) {
            stdin_rate = AUDIO_RATE;
            if (i + 1 < argc && argv[i + 1][0] >= '0' && argv[i + 1][0] <= '9') stdin_rate = (unsigned)atoi(argv[++i]);
            if (stdin_rate < 4000 || stdin_rate > 384000) { usage(argv[0]); return 1; }
        }
        else if (!strcmp(argv[i], "-x") && i + 1 < argc) snprintf(tx_wav, sizeof tx_wav, "%.290s", argv[++i]);
        else if (argv[i][0] != '-' && !test_wav[0]) { snprintf(test_wav, sizeof test_wav, "%s", argv[i]); wav_arg_fast = 1; }   /* a WAV dropped on the program */
        else { usage(argv[0]); return strcmp(argv[i], "-h") ? 1 : 0; }
    }
    adif_open();
    signal(SIGINT, on_signal); signal(SIGTERM, on_signal);
#ifndef _WIN32
    signal(SIGHUP, on_signal);
    signal(SIGPIPE, SIG_IGN);
#endif
    dpy = XOpenDisplay(NULL);
    if (!dpy) { fprintf(stderr, "Cannot open X display. Run inside an X11 desktop session.\n"); return 1; }
    scr = DefaultScreen(dpy); vis = DefaultVisual(dpy, scr); depth = DefaultDepth(dpy, scr);
    if (vis->class != TrueColor) { fprintf(stderr, "A true-colour display is needed.\n"); return 1; }
    init_palette();
    win = XCreateSimpleWindow(dpy, RootWindow(dpy, scr), 40, 40, W0, H0, 1, BlackPixel(dpy, scr), BlackPixel(dpy, scr));
    XStoreName(dpy, win, APP);
#ifndef _WIN32
    { XClassHint ch = { "sstv_next", "sstv_next" }; XSetClassHint(dpy, win, &ch); }   /* matches the .desktop file */
#endif
    XSelectInput(dpy, win, ExposureMask | KeyPressMask | ButtonPressMask | ButtonReleaseMask | ButtonMotionMask | StructureNotifyMask);
    XSizeHints hints = { 0 }; hints.flags = PMinSize; hints.min_width = MIN_W; hints.min_height = MIN_H; XSetWMNormalHints(dpy, win, &hints);
    XSetIOErrorHandler(on_x_io_error);
    Atom wm_delete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(dpy, win, &wm_delete, 1);
    gc = XCreateGC(dpy, win, 0, NULL);
    if (ui_init(dpy, win, vis, depth) != 0) { fprintf(stderr, "Cannot set up the drawing buffer.\n"); return 1; }
    XMapWindow(dpy, win);

    if (cfg.drm_rob < 0 || cfg.drm_rob > 2) cfg.drm_rob = 1;
    if (cfg.drm_qam < 0 || cfg.drm_qam > 2) cfg.drm_qam = 1;
    if (cfg.drm_size < 0 || cfg.drm_size >= NDRMSIZE) cfg.drm_size = 0;
    if (cfg.drm_kb < 0 || cfg.drm_kb >= NDRMKB) cfg.drm_kb = 3;
    cfg.drm_prot = !!cfg.drm_prot; cfg.drm_so = !!cfg.drm_so;
    if (cfg.drm_rs < 0 || cfg.drm_rs > 4) cfg.drm_rs = 0;        /* (rs_kk() of anything else is 0: a division) */
    if (!strcmp(cfg.tx_mode, "drm")) tx_mode_i = NMODEIDS;
    if (!strcmp(cfg.tx_mode, "nds")) tx_mode_i = NMODEIDS + 1;
    if (cfg.nds_level < 0 || cfg.nds_level > 2) cfg.nds_level = 1;
    if (cfg.nds_kb < 2 || cfg.nds_kb > 5) cfg.nds_kb = 3;
    for (int i = 0; i < NMODEIDS; i++) {
        if (!strcmp(MODE_ID(i), cfg.tx_mode)) tx_mode_i = i;
        if (!strcmp(MODE_ID(i), cfg.rx_mode)) rx_force = i;
    }
    mkdir_p(cfg.rx_dir); mkdir_p(cfg.tx_dir);
    lv = live_new(AUDIO_RATE, cfg.rx_dir);
    ftp_start(); ftp_apply();                     /* uploads of received pictures, when set */
    { const char *h = getenv("HOME"); char wq[320];  /* logged QSOs not yet in Wavelog */
      snprintf(wq, sizeof wq, "%.250s/.config/sstvnext/wavelog.queue", h && *h ? h : "/tmp");
      wl_init(wq); wl_apply(); wl_start(); }
    if (cfg.update_check && (long)time(NULL) - cfg.update_last >= 86400) relwatch_start();   /* at most once a day */
    { const char *h = getenv("HOME"); char cd[300];
      snprintf(cd, sizeof cd, "%.250s/.config/sstvnext", h && *h ? h : "/tmp");
      contests_init(cd, cfg.contests_url, cfg.contests_online); }      /* SSTV contest calendar */
    spots_init(cfg.spots_urls, cfg.spots_online);       /* SSTV spots from the DX clusters */
    if (lv) live_set_clock(lv, own_clock());
    live_set_nr(lv, cfg.nr);
    apply_rx_force();
    gal_load_dir();
    { const char *h = getenv("HOME"); snprintf(tpl_dir, sizeof tpl_dir, "%.250s/.config/sstvnext/templates", h && *h ? h : "/tmp"); }
    tpl_make_defaults(tpl_dir, cfg.overlay);        /* first start: Call (the old text), CQ, QSO reply */
    if (!cfg.tpl_report) { tpl_make_report(tpl_dir); cfg.tpl_report = 1; config_save(); }   /* once, also for older installs */
    tpl_refresh_list();
    tpl_select(cfg.tpl[0] ? cfg.tpl : "Call");
    tx_scan(); tx_prepare(1);

    list_inputs();
    audio_set_channel(cfg.in_ch);
    if (test_wav[0]) { char p2[512]; snprintf(p2, sizeof p2, "%s", test_wav); wav_start(p2, wav_arg_fast ? 0 : test_speed); }
    else if (stdin_rate) audio_select(audio_device_count - 1);
    else for (int i = 0; i < audio_device_count; i++) if (cfg.audio[0] && !strcmp(audio_devices[i], cfg.audio)) { audio_select(i); break; }

    if (!cli_rig && ((cfg_cat && (cfg_model > 0 || cfg_cat >= CAT_RIGCTLD)) || rig_own_ptt())) rig_apply_async();   /* start the saved radio link */
    rig_poll_start();
    atomic_store(&tx_running, 1);
    pthread_create(&tx_thread, NULL, tx_worker, NULL);

    struct timespec pause = { 0, 40000000 };
    unsigned ticks = 0;
    int quit = 0, was_tx = 0;
    while (!quit) {
        if (quit_sig) quit = 1;
        while (XPending(dpy)) {
            XEvent e; XNextEvent(dpy, &e);
            if (e.type == Expose) { if (e.xexpose.count == 0) draw(); }
            else if (e.type == ClientMessage) { if ((Atom)e.xclient.data.l[0] == wm_delete && !quit_dlg) { quit_dlg = 1; draw(); } }
            else if (e.type == ConfigureNotify) {
                if (e.xconfigure.width != width || e.xconfigure.height != height) { width = e.xconfigure.width; height = e.xconfigure.height; ui_resize(width, height); draw(); }
            }
            else if (e.type == KeyPress) {
                char kb[16]; KeySym ks = NoSymbol;
                int kl = XLookupString(&e.xkey, kb, (int)sizeof kb, &ks, NULL);
                if (quit_dlg) {
                    if (ks == XK_Return || ks == XK_KP_Enter) quit = 1;
                    else if (ks == XK_Escape) { quit_dlg = 0; draw(); }
                    continue;
                }
                if ((ks == XK_q || ks == XK_Q) && (e.xkey.state & ControlMask)) { quit_dlg = 1; draw(); continue; }   /* Ctrl+Q, not a bare q */
                if ((ks == XK_v || ks == XK_V) && (e.xkey.state & ControlMask)) { if (paste_target()) paste_request(0); continue; }   /* Ctrl+V into the text field */
                if (rig_dlg) { rig_dlg_key(ks, kb, kl); if (rig_dlg) redraw_dialog(); else draw(); continue; }
                if (log_dlg) { log_dlg_key(ks); if (log_dlg) redraw_dialog(); else draw(); continue; }
                if (ftp_dlg) { ftp_dlg_key(ks, kb, kl); if (ftp_dlg) redraw_dialog(); else draw(); continue; }
                if (wl_dlg) { wl_dlg_key(ks, kb, kl); if (wl_dlg) redraw_dialog(); else draw(); continue; }
                if (lvl_dlg) { lvl_dlg_key(ks); if (lvl_dlg) redraw_dialog(); else draw(); continue; }
                if (log_focus >= 0) { log_key(ks, kb, kl); draw_log_bar(); flush_ui(); continue; }
                if (edit_mode) { ed_key(ks, kb, kl); draw_editor_tools(); draw_editor_canvas(); draw_rx_status(); flush_ui(); continue; }
                if (mode_menu || gal_menu || rx_menu) { mode_menu = gal_menu = rx_menu = 0; draw(); continue; }   /* any key closes the menu */
                int txon = tx_active();
                /* Esc stops a transmission or closes the picture view; it never closes the program
                   (a stray key must not end a running reception) - the window's X button and Ctrl+Q ask first */
                if (ks == XK_Escape) { if (txon) { atomic_store(&tx_abort, 1); draw(); } else if (view_img) { close_view(); draw(); } }
                else if (ks == XK_F1) { tx_toggle(); draw(); }
                else if (ks == XK_F2 && !txon) { reply_prepare(reply_source()); draw(); }
                else if (!txon && ks == XK_Left && tx_nfiles) { tx_idx = (tx_idx + tx_nfiles - 1) % tx_nfiles; tx_prepare(1); draw_tx_panel(); }
                else if (!txon && ks == XK_Right && tx_nfiles) { tx_idx = (tx_idx + 1) % tx_nfiles; tx_prepare(1); draw_tx_panel(); }
                else if (!txon && ks == XK_F3) { if (cam_mode == 1) cam_snap(); else cam_live(cfg.cam); draw_tx_panel(); }
            }
            else if (quit_dlg && (e.type == ButtonRelease || e.type == MotionNotify)) continue;
            else if (e.type == MotionNotify) {
                while (XCheckTypedWindowEvent(dpy, win, MotionNotify, &e)) {}      /* only the newest position */
                if (lvl_dlg) { lvl_motion(e.xmotion.x, e.xmotion.y); redraw_dialog(); }
                else if (rig_dlg && rig_sb_drag) { rig_sb_set(e.xmotion.y - DLG_Y); redraw_dialog(); }
                else if (edit_mode) ed_motion(e.xmotion.x, e.xmotion.y);
            }
            else if (e.type == ButtonRelease) { if (rig_sb_drag) { rig_sb_drag = 0; if (rig_dlg) redraw_dialog(); } if (edit_mode) ed_release(); }
#ifndef _WIN32
            else if (e.type == SelectionNotify) paste_arrived(&e.xselection);
#endif
            else if (e.type == ButtonPress) {
                int bx = e.xbutton.x, by = e.xbutton.y, btn = (int)e.xbutton.button;
                if (quit_dlg) { if (quit_dlg_click(bx, by, btn)) quit = 1; continue; }
                if (btn == 2 && paste_target()) { paste_request(1); continue; }   /* middle click: the X selection into the focused field */
                if (rig_dlg) { rig_dlg_click(bx, by, btn); if (rig_dlg) redraw_dialog(); else draw(); continue; }
                if (log_dlg) { log_dlg_click(bx, by, btn); if (log_dlg) redraw_dialog(); else draw(); continue; }
                if (ftp_dlg) { ftp_dlg_click(bx, by, btn); if (ftp_dlg) redraw_dialog(); else draw(); continue; }
                if (wl_dlg) { wl_dlg_click(bx, by, btn); if (wl_dlg) redraw_dialog(); else draw(); continue; }
                if (lvl_dlg) { lvl_dlg_click(bx, by, btn); if (lvl_dlg) redraw_dialog(); else draw(); continue; }
                if (mode_menu) { mode_menu_click(bx, by); draw(); continue; }   /* the RX / TX mode list */
                if (gal_menu) { if (btn == 1) gal_menu_click(bx, by); else gal_menu = 0; draw(); continue; }
                if (rx_menu) { if (btn == 1) rx_menu_click(bx, by); else rx_menu = 0; draw(); continue; }
                if (btn == 3 && !edit_mode && !view_img && rx_st.state == LIVE_RX && !tx_active() && hit(bx, by, LX, LY, LPW, lp_h())) {
                    rx_menu = 1; rx_menu_x = bx; rx_menu_y = by;
                    if (rx_menu_x + RM_W > width - 8) rx_menu_x = width - 8 - RM_W;
                    if (rx_menu_y + RM_H > height - 30) rx_menu_y = height - 30 - RM_H;
                    draw_rx_menu(); ui_present(rx_menu_x - 16, rx_menu_y - 16, RM_W + 32, RM_H + 32); flush_ui(); continue;
                }
                if (scan_menu) {                          /* frequency list of the scanner */
                    int i = (by - 78 - 28) / 25;
                    if (btn == 1 && bx >= 900 && bx < 1090 && by >= 106 && i >= 0 && i < NSCAN) {
                        cfg.scan_on ^= 1u << scan_list[i].bit; config_save(); draw_scan_menu(); flush_ui(); continue;
                    }
                    int my = 78 + 32 + NSCAN * 25;
                    if (btn == 1 && by >= my + 2 && by < my + 24 && (hit(bx, by, 952, my + 2, 64, 22) || hit(bx, by, 1020, my + 2, 60, 22))) {
                        cfg.tune_ssb = bx >= 1020; config_save();
                        if (scan_state != SC_OFF && scan_i >= 0 && rig_enabled) rig_set_sstv_mode(scan_list[scan_i].usb);   /* at once */
                        draw_scan_menu(); flush_ui(); continue;
                    }
                    if (btn == 1 && hit(bx, by, 900, 78, 190, NSCAN * 25 + 34 + SCAN_MODE_H)) continue;   /* inside the menu: stays open */
                    scan_menu = 0; draw(); continue;
                }
                if (hit(bx, by, 900, 43, 94, 32) && (btn == 1 || btn == 3)) {
                    if (btn == 3) { if (!tx_active()) { scan_menu = 1; draw_scan_menu(); flush_ui(); } continue; }
                    if (tx_active()) continue;
                    int was_on = atomic_load(&rx_on);
                    if (scan_state == SC_OFF) { scan_start(); if (scan_state != SC_OFF && !atomic_load(&rx_on)) set_rx(1); } else scan_end();
                    if (atomic_load(&rx_on) != was_on) draw();
                    draw_scan_button(); draw_rx_msg(); flush_ui(); continue;
                }
                if (audio_menu) {
                    int cy = CH_ROW_Y(audio_device_count) + 2;
                    if (btn == 1 && by >= cy && by < cy + 24 && bx >= 186 && bx < 186 + 3 * 74) {   /* channel */
                        int ch = (bx - 186) / 74;
                        if (ch != cfg.in_ch) {
                            cfg.in_ch = ch; config_save(); audio_set_channel(ch);
                            if (test_wav[0]) { char p2[512]; snprintf(p2, sizeof p2, "%s", test_wav); wav_start(p2, atomic_load(&wav_fast) ? 0 : test_speed); }
                            else if (audio_device_selected >= 0) audio_select(audio_device_selected);
                            live_reset(lv);
                        }
                        draw_audio_menu_overlay(); flush_ui(); continue;
                    }
                    int wy = WAV_ROW_Y(audio_device_count) + 2;
                    if (btn == 1 && by >= wy && by < wy + 26 && bx >= 118 && bx < 118 + 288) {   /* Decode WAV file... */
                        audio_menu = 0;
                        if (test_wav[0]) wav_end("WAV file decoding stopped", 1);
                        else { draw(); wav_pick(); wav_pick_poll(); }
                        draw(); continue;
                    }
                    if (btn == 1 && bx >= AM_X && bx < AM_OX - 4 && by >= AM_ROW0 && by < AM_ROW0 + audio_device_count * 25) {
                        int idx = (by - AM_ROW0) / 25;
                        if (idx >= 0 && idx < audio_device_count) { wav_end(NULL, 0); audio_select(idx); }
                    }
                    else if (btn == 1 && bx >= AM_OX - 4 && bx < AM_OX + AM_COLW && by >= AM_ROW0 && by < AM_ROW0 + (out_device_count + 1) * 25) {
                        int idx = (by - AM_ROW0) / 25 - 1;           /* -1 = same as input */
                        if (idx >= -1 && idx < out_device_count) {
                            snprintf(cfg.audio_out, sizeof cfg.audio_out, "%s", idx < 0 ? "" : out_devices[idx]);
                            config_save();
                        }
                    }
                    else if (btn == 1 && bx >= AM_X && bx < AM_X + 2 * AM_COLW + 8 && by >= 78 && by < 78 + audio_menu_h()) {
                        draw_audio_menu_overlay(); flush_ui(); continue;   /* a click on a header or gap keeps it open */
                    }
                    audio_menu = 0; draw(); continue;
                }
                if (btn == 1) {
                    int sx, sw; support_rect(&sx, &sw);
                    int nx, nw;                        /* "New version": opens the release page, nothing else */
                    if (new_release(&nx, &nw, NULL, 0) && hit(bx, by, nx, 7, nw, 22)) { open_url(RELWATCH_PAGE); continue; }
                    if (hit(bx, by, sx, 7, sw, 22)) { open_url(SUPPORT_URL); continue; }
                    if (hit(bx, by, sx - 30, 7, 22, 22)) { cfg.light = !cfg.light; config_save(); init_palette(); draw(); continue; }   /* theme */
                    if (!cfg.call[0] && !rig_dlg && !log_dlg && !ftp_dlg && !wl_dlg && !lvl_dlg && !tx_active() && hit(bx, by, sx + sw + 8, 7, width - 12 - sx - sw - 8, 22)) {
                        rig_dlg_open(); rig_focus = 0; draw(); continue;           /* "Set callsign" chip: Radio dialog, callsign field */
                    }
                }
                if (log_bar_click(bx, by, btn)) { if (log_dlg) draw(); else { draw_log_bar(); draw_tx_panel(); flush_ui(); } continue; }
                if (edit_mode && ed_click(bx, by, btn)) { if (!edit_mode) draw(); continue; }
                {
                    int rc = right_click(bx, by, btn);
                    if (rc == 2) { draw_tx_panel(); flush_ui(); continue; }
                    if (rc == 3) { draw_gallery(); flush_ui(); continue; }
                    if (rc) { draw(); continue; }
                }
                if (hit(bx, by, 440, 43, 140, 32) && btn >= 3 && btn <= 5) {          /* RX mode back / wheel */
                    int d = btn == 5 ? 1 : -1, n = NMODEIDS + 1;                      /* -1 = auto */
                    rx_force = (rx_force + 1 + d + n) % n - 1;
                    apply_rx_force(); config_save(); draw(); continue;
                }
                if (btn != 1) continue;
                if (hit(bx, by, 292, 43, 76, 32)) { set_rx(!atomic_load(&rx_on)); rx_was_off = 0; draw(); }
                else if (hit(bx, by, 104, 43, 180, 32)) {
                    if (tx_active()) continue;
                    list_inputs();
                    out_device_count = audio_out_list(out_devices, 30);
                    audio_menu = 1; draw_audio_menu_overlay(); flush_ui();
                }
                else if (hit(bx, by, 440, 43, 140, 32)) { mode_menu = 1; draw(); }
                else if (hit(bx, by, 590, 43, 100, 32)) live_stop(lv);
                else if (hit(bx, by, 700, 43, 90, 32)) { rig_dlg_open(); draw(); }
                else if (hit(bx, by, 800, 43, 90, 32)) { cfg.nr = !cfg.nr; live_set_nr(lv, cfg.nr); config_save(); draw(); }
                else if (view_img && hit(bx, by, LX + LPW - 80, LY + lp_h() + 8, 80, 28)) { close_view(); draw(); }
                else if (!edit_mode && !tx_active() && ((view_img && hit(bx, by, LX + LPW - 170, LY + lp_h() + 8, 82, 28)) ||
                         (!view_img && reply_shown && rx_st.state != LIVE_RX && ngal > 0 && hit(bx, by, LX + LPW - 82, LY + lp_h() + 14, 82, 26)))) {
                    reply_prepare(reply_source()); draw();
                }
                else if (nds_ask_shown() && hit(bx, by, LX + LPW - 112, LY + lp_h() + 14, 112, 26)) {
                    if (!cfg.call[0]) tx_set_msg("Set your callsign first (top right)");
                    else if (live_nds_request(lv, &nds_ask)) {
                        snprintf(nds_ask.from, sizeof nds_ask.from, "%.12s", cfg.call);
                        tx_kind = 5; tx_set_msg(""); atomic_store(&tx_req, 1);
                    }
                }
                else if (!view_img && !edit_mode && rx_st.drm_can_bsr && !tx_active() &&
                         hit(bx, by, LX + LPW - 112, LY + lp_h() + 14, 112, 26)) {
                    tx_bsr_len = live_bsr_request(lv, tx_bsr_text, sizeof tx_bsr_text);
                    if (tx_bsr_len > 0) { tx_kind = 1; tx_set_msg(""); atomic_store(&tx_req, 1); }
                }
            }
        }

        /* live picture: redraw when the engine has something new */
        image *ni = NULL; live_status st;
        int newpic = live_snapshot(lv, &rx_gen, &ni, &st);
        int started = st.state == LIVE_RX && rx_st.state != LIVE_RX;
        if (st.state != LIVE_RX && rx_st.state == LIVE_RX && st.mode) {      /* analog picture finished */
            if (!test_wav[0]) clock_learn(&st);     /* a recording: not our sound card's clock */
            last_rep.valid = 1; last_rep.snr = st.snr; last_rep.offset = st.offset;
            last_rep.ppm = isnan(own_clock()) ? st.clock_ppm : st.clock_ppm - own_clock();
            last_rep.syncs = st.syncs; last_rep.lines = st.lines_total; last_rep.call[0] = 0;
            if (!view_img) { tx_render(); if (!(rig_dlg || log_dlg || ftp_dlg || wl_dlg || lvl_dlg || quit_dlg || audio_menu || scan_menu || mode_menu || gal_menu || rx_menu) && !edit_mode) draw_tx_panel(); }   /* %S %O %K %Q in the reply */
        }
        int stchg = memcmp(&st, &rx_st, sizeof st) != 0;
        int drmchg = st.drm_sync != rx_st.drm_sync || strcmp(st.drm_call, rx_st.drm_call) || strcmp(st.drm_info, rx_st.drm_info) ||
                     st.nds_sync != rx_st.nds_sync || strcmp(st.nds_call, rx_st.nds_call) || st.nds_level != rx_st.nds_level;
        live_status was = rx_st;
        rx_st = st;
        if (st.state == LIVE_RX && st.mode) snprintf(last_mode_name, sizeof last_mode_name, "%s", st.mode->name);
        else if (st.drm_sync) snprintf(last_mode_name, sizeof last_mode_name, "DRM");
        else if (st.nds_sync) snprintf(last_mode_name, sizeof last_mode_name, "NDS-500 %s", nds_level_name[st.nds_level % 3]);
        if (newpic) { image_free(rx_img); rx_img = ni; }
        if (rx_menu && st.state != LIVE_RX) { rx_menu = 0; draw(); }   /* nothing left to stop */
        int tx_was = tx_mode_i;
        tx_follow(&was, &st);
        int covered = rig_dlg || log_dlg || ftp_dlg || wl_dlg || lvl_dlg || quit_dlg || audio_menu || scan_menu || mode_menu || gal_menu || rx_menu;     /* a dialog or menu lies over the panels */
        int rx_shown = atomic_load(&rx_on);
        int scan_news = scan_tick(&st);
        if (atomic_load(&rx_on) != rx_shown && !covered) draw();   /* the scan gave RX off back */
        if (scan_news && !rig_dlg && !log_dlg && !ftp_dlg && !wl_dlg && !lvl_dlg && !quit_dlg) { draw_scan_button(); draw_rx_msg(); if (scan_menu) draw_scan_menu(); if (mode_menu) { draw_mode_menu(); flush_ui(); } if (gal_menu) { draw_gal_menu(); flush_ui(); } }
        if (tx_mode_i != tx_was && !covered && !edit_mode) draw_tx_panel();
        if (started && view_img) { close_view(); if (!covered) draw(); }
        else if (!covered) {
            if ((newpic || drmchg) && !view_img && !edit_mode) draw_picture();
            if (stchg) { draw_rx_status(); draw_rx_msg(); }
        }
        if (st.heard_new != seen_heard) {         /* the other station's callsign (FSK ID / DRM) */
            seen_heard = st.heard_new;
            if (last_rep.valid && !last_rep.call[0]) snprintf(last_rep.call, sizeof last_rep.call, "%s", st.heard_call);
            if (st.heard_call[0] && !his_call[0] && log_focus != 0) {
                snprintf(his_call, sizeof his_call, "%s", st.heard_call);
                if (!qso_start) qso_start = time(NULL);
                char m[80];
                snprintf(m, sizeof m, "Call %s filled in from the %s", st.heard_call, st.heard_src == 1 ? "FSK ID" : "digital signal");
                log_say(m, 1);
                tx_render();                                         /* %C in the reply */
                if (!covered && !edit_mode) { draw_log_bar(); draw_tx_panel(); }
            }
        }
        if (st.nds_req_new != seen_ndsreq) {      /* NDS-500: a station asks for more blocks */
            seen_ndsreq = st.nds_req_new;
            nds_request q; live_last_nds_request(lv, &q);
            int idx = -1; char m[120];
            for (int i = 0; i < NSENT; i++) if (nds_sent[i].data && nds_sent[i].id == q.id && nds_sent[i].level == q.level) idx = i;
            if (q.type == NDS_Q_REPEAT && idx >= 0 && q.need > 0) {
                int want = q.need + 1;               /* one more for safety */
                if (nds_fix_idx != idx || want > nds_fix_n) nds_fix_n = want;       /* several stations: the largest number */
                nds_fix_idx = idx;
                snprintf(m, sizeof m, "%s needs %d more block%s - press Fix", q.from[0] ? q.from : "?", q.need, q.need == 1 ? "" : "s");
            } else if (q.type == NDS_Q_REPEAT) snprintf(m, sizeof m, "Repeat request from %s for another station's picture", q.from[0] ? q.from : "?");
            else snprintf(m, sizeof m, "%s has received %s", q.from[0] ? q.from : "?", idx >= 0 ? "your picture" : "a picture");
            tx_set_msg(m);
            if (!covered && !edit_mode) draw_tx_panel();
        }
        if (st.bsr_new != seen_bsr) {             /* a repeat request arrived */
            seen_bsr = st.bsr_new;
            unsigned tid; int n = live_last_bsr(lv, &tid, fix_list, 4096, fix_from, sizeof fix_from);
            int idx = -1;
            for (int i = 0; i < NSENT; i++) if (drm_sent[i].data && drm_sent[i].tid == tid) idx = i;
            char m[120];
            if (idx >= 0 && n > 0) {
                fix_idx = idx; fix_n = n;
                snprintf(m, sizeof m, "BSR from %s: %d segments of your picture missing - press Fix", fix_from[0] ? fix_from : "?", n);
            } else snprintf(m, sizeof m, "BSR from %s for another station's picture", fix_from[0] ? fix_from : "?");
            tx_set_msg(m);
            if (!covered && !edit_mode) draw_tx_panel();
        }
        if (wav_pick_poll() | wav_poll()) { if (!(rig_dlg || log_dlg || ftp_dlg || wl_dlg || lvl_dlg || quit_dlg || audio_menu || scan_menu || mode_menu || gal_menu || rx_menu)) draw(); }
        char saved[300]; int got = 0;
        while (live_take_saved(lv, saved, sizeof saved)) {
            gal_add(saved, 1); gal_scroll = 0; got = 1;
            if (test_wav[0]) wav_pics++;           /* from a recording: not uploaded as just received */
            else if (!strstr(saved, "_part.")) ftp_queue(saved);   /* only complete pictures go to the web */
        }
        if (got && !covered) draw_gallery();
        {   /* the calendar: a new list arrived, or a minute passed (the "in 3 h" texts) */
            static time_t cal_min;
            time_t nowm = time(NULL) / 60;
            int sch = spots_changed();
            if (sch && cfg.bottom_tab == 0) spot_seen_new = 1;
            if ((contests_changed() || sch || nowm != cal_min) && !covered && !got) { cal_min = nowm; draw_gallery(); flush_ui(); }
            else if (nowm != cal_min && !covered) cal_min = nowm;
        }
        {   /* a spot sent to the cluster: its result in the log bar */
            static int last_sp;
            char m[160]; int st2 = spotpost_state(m, sizeof m);
            if (st2 != last_sp) {
                last_sp = st2;
                if (st2 == -1 && self_spot_prev >= 0) { cfg.self_spot_last = self_spot_prev; config_save(); }   /* not sent: may try again */
                if (st2 == -1 && rspot_pending) rspot_last[0] = 0;
                if (st2 != 1) { self_spot_prev = -1; rspot_pending = 0; }
                if (st2 != 0) { log_say(m, st2 != -1); if (!covered) { draw_log_bar(); flush_ui(); } }
            }
        }
        {   /* the release watcher answered */
            char v[32];
            if (relwatch_poll(v, sizeof v)) {
                cfg.update_last = (long)time(NULL);
                if (v[0]) snprintf(cfg.update_ver, sizeof cfg.update_ver, "%s", v);
                config_save();
                if (v[0] && !covered) draw();
            }
        }
        {   /* Wavelog: a result or a failure in the log bar, or in the open dialog */
            static char last_wl[240];
            char ws[200], key[240]; int pend = 0, code = wl_status(ws, sizeof ws, &pend);
            snprintf(key, sizeof key, "%d|%d|%s", code, pend, ws);
            if (strcmp(key, last_wl)) {
                snprintf(last_wl, sizeof last_wl, "%s", key);
                if (wl_dlg) redraw_dialog();
                else if (code == 2 || code < 0 || strstr(ws, "uploaded")) { log_say(ws, code == 0); if (!covered) { draw_log_bar(); flush_ui(); } }
            }
        }
        {   /* FTP upload state changed: the gallery header (or the open dialog) shows it */
            static char last_ftp[220];
            char fs[200], key[220]; int pend = 0, code = ftp_status(fs, sizeof fs, &pend);
            snprintf(key, sizeof key, "%d|%d|%s", code, pend, fs);
            if (strcmp(key, last_ftp)) {
                snprintf(last_ftp, sizeof last_ftp, "%s", key);
                if (ftp_dlg) redraw_dialog(); else if (!covered) { draw_gallery(); flush_ui(); }
            }
        }

        {   /* %T in the template: new minute, new preview */
            static int last_min = -1;
            time_t now = time(NULL); int mn = (int)(now / 60);
            if (mn != last_min) { if (last_min >= 0 && !drag) { tx_render(); if (!rig_dlg && !log_dlg && !ftp_dlg && !wl_dlg && !lvl_dlg && !quit_dlg && !audio_menu && !scan_menu && !mode_menu && !gal_menu && !rx_menu) { if (edit_mode) draw_editor_canvas(); else draw_tx_panel(); } } last_min = mn; }
        }
        if (cam_poll() && !covered && !edit_mode) { draw_tx_panel(); flush_ui(); }   /* webcam picture */
        if (lvl_tick() || (lvl_dlg && lvl_mode && ticks % 5 == 0)) redraw_dialog();   /* TX level wizard */
        {   /* the background apply / PTT test changed the radio state: show it */
            static char last_rs[sizeof rig_status]; static int last_busy;
            int busy = rig_busy();
            if (busy != last_busy || strcmp(last_rs, rig_status)) {
                last_busy = busy; snprintf(last_rs, sizeof last_rs, "%s", rig_status);
                if (rig_dlg) redraw_dialog(); else if (!covered) draw();
            }
        }
        {   /* the radio's frequency (read in the background): the log's MHz field follows it
               unless a frequency was typed there */
            rig_poll_hold(tx_active());
            double fhz = rig_freq_now();
            if (fhz > 0 && log_focus != 3 && (freq_auto || !lg_freq[0]) && fabs(atof(lg_freq) * 1e6 - fhz) > 5)
                { snprintf(lg_freq, sizeof lg_freq, "%.5f", fhz / 1e6); freq_auto = 1; }
        }
        ++ticks;
        {   /* the tuning panel and waterfall: one step per waterfall row (40, 80 or 160 ms),
               so the speed setting takes effect (the rest of the screen every 200 ms) */
            static const int every[3] = { 4, 2, 1 };
            if (ticks % every[cfg.wf_speed] == 0 && !audio_menu && !scan_menu && !mode_menu && !gal_menu && !rx_menu && !rig_dlg && !log_dlg && !ftp_dlg && !wl_dlg && !lvl_dlg && !quit_dlg) {
                update_spectrum(); draw_tuning();
                flush_ui();
            }
        }
        if (ticks % 5 == 0) {
            if (!audio_menu && !scan_menu && !mode_menu && !gal_menu && !rx_menu && !rig_dlg && !log_dlg && !ftp_dlg && !wl_dlg && !lvl_dlg && !quit_dlg) { draw_log_bar(); draw_status_bar(); }
            int txnow = tx_active();
            if ((txnow || was_tx) && !audio_menu && !scan_menu && !mode_menu && !gal_menu && !rx_menu && !rig_dlg && !log_dlg && !ftp_dlg && !wl_dlg && !lvl_dlg && !quit_dlg && !edit_mode) { draw_tx_panel(); if (txnow != was_tx) { draw_rx_status(); draw_rx_msg(); } }
            was_tx = txnow;
            flush_ui();
        }
        nanosleep(&pause, NULL);
    }
    scan_end();
    tx_shutdown();                                   /* releases the PTT first */
    audio_out_release();
    cam_stop();
    audio_stop();
    live_free(lv);
    config_save();
    ui_free();
    if (edit_mode && tpl_dirty) tpl_save_cur();
    tpl_clear(&cur_tpl);
    XFreeGC(dpy, gc); XDestroyWindow(dpy, win); XCloseDisplay(dpy);
    return 0;
}
