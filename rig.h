/* rig.h - radio control through Hamlib rigctld (taken over from DigiPan Next)
 *
 * The program normally starts and supervises its own rigctld (model, port and
 * baud chosen in the Radio dialog); an external rigctld can be used instead.
 * All calls are thread safe.
 */
#ifndef RIG_H
#define RIG_H

#include <stddef.h>

typedef struct { int id; char name[80]; } RigModel;

/* settings (saved in the config file) */
extern int  cfg_model, cfg_baud, cfg_cat;   /* cfg_cat: CAT_* */
/* CAT: off; Hamlib through the program's own rigctld; a rigctld or flrig the user already
   runs (cfg_server host:port, default 127.0.0.1:4532 / :12345) */
enum { CAT_OFF = 0, CAT_HAMLIB, CAT_RIGCTLD, CAT_FLRIG };
extern char cfg_server[80];
int  rig_server(char *host, size_t hn);   /* host of cfg_server, returns the port */
int  rig_probe(int port);                 /* 1: something listens on 127.0.0.1:port */
/* How the radio is keyed, as in FreeDV:
   PTT_VOX   - not at all (the radio's VOX)
   PTT_CAT   - CAT command (needs cfg_cat)
   PTT_RTS / PTT_DTR - that line of cfg_port, high = transmit. With CAT on, rigctld keys
               it on the CAT port (Hamlib "PTT uses"); with CAT off we open the port
               ourselves ("Use Serial Port PTT"). */
enum { PTT_VOX = 0, PTT_CAT, PTT_RTS, PTT_DTR, PTT_CM108, PTT_GPIO };
/* RTS/DTR: a serial port for PTT only ("" = the CAT port); CM108: "/dev/hidrawN[:gpio]"
   (pin 3 by default); GPIO: "line" or "gpiochipN:line" (Linux) */
extern char cfg_ptt_dev[96];
int  rig_own_ptt(void);      /* 1: the program keys the radio itself (not Hamlib / flrig) */
extern int  cfg_ptt;
/* keep a line of cfg_port high (+V) all the time, e.g. a CAT interface powered from DTR
   (FreeDV's "Force DTR" / "Force RTS"); never the line that is the PTT */
extern int  cfg_force_dtr, cfg_force_rts;
extern char cfg_port[96], cfg_model_name[80];

extern int  rig_enabled;             /* 1: PTT/CAT through rigctld */
extern char rig_status[160];         /* human readable state for the UI */

/* model list from "rigctl -l" and serial port scan (for the dialog) */
extern RigModel *rig_models;
extern int rig_nmodels;
extern char rig_ports[16][96];
extern int rig_nports;
#define RIG_NBAUDS 7
extern const int rig_bauds[RIG_NBAUDS];   /* [0] = 0: Hamlib default rate */
void rig_load_models(void);
void rig_scan_ports(void);
void rig_scan_ptt_devs(int kind);   /* 0 serial ports, 1 /dev/hidraw*, 2 /dev/gpiochip* */

void rig_use_external(const char *host, int port);   /* "-r host:port" */
int  rig_apply(void);        /* (re)start the radio link from cfg_*; 0 = ok (blocks: up to seconds) */
void rig_apply_async(void);  /* the same in a background thread; rig_status shows the result */
int  rig_busy(void);         /* an apply or PTT test is running */
void rig_test_ptt_async(void);   /* key for 1 s in the background, result in rig_status */
void rig_shutdown(void);     /* stop rigctld, close the socket */
void rig_poll_start(void);   /* read the frequency every 2 s in the background (CAT on) */
void rig_poll_hold(int on);  /* 1: no reading now (transmitting) */
double rig_freq_now(void);   /* the last frequency read, Hz; 0 = unknown / no CAT */

int  rig_cmd(const char *cmd);       /* 0 = "RPRT 0" */
/* the radio's mode by its name there (rigctld's or flrig's), and back; width in Hz, 0 = default */
int  rig_get_mode(char *mode, size_t n, int *width);   /* 0 = ok */
int  rig_set_mode(const char *mode, int width);        /* 0 = ok */
int  rig_ptt(int on);                /* 0 = ok (also when no rig: VOX); serial line or CAT */
int  rig_serial_ok(void);            /* the RTS/DTR PTT port is open */
int  rig_get_freq(double *hz);       /* 0 = ok */
/* one Hamlib level ("ALC", "RFPOWER_METER", "SWR" ...): 0 = ok, -1 = no link,
   -2 = the radio / backend does not report it */
int  rig_get_level(const char *name, double *v);

#endif
