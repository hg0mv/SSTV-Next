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
extern int  cfg_model, cfg_baud, cfg_cat;
/* PTT on a serial line of cfg_port instead of CAT: 0 off (VOX or CAT), 1 RTS, 2 DTR */
extern int  cfg_ptt_line;
/* with CAT: how rigctld keys the radio: 0 CAT command, 1 RTS, 2 DTR of the CAT port
   (as FreeDV's Hamlib "PTT uses"; Hamlib shares the one open port) */
extern int  cfg_cat_ptt;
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

void rig_use_external(const char *host, int port);   /* "-r host:port" */
int  rig_apply(void);        /* (re)start the radio link from cfg_*; 0 = ok */
void rig_shutdown(void);     /* stop rigctld, close the socket */

int  rig_cmd(const char *cmd);       /* 0 = "RPRT 0" */
int  rig_ptt(int on);                /* 0 = ok (also when no rig: VOX); serial line or CAT */
int  rig_serial_ok(void);            /* the RTS/DTR PTT port is open */
int  rig_get_freq(double *hz);       /* 0 = ok */
/* one Hamlib level ("ALC", "RFPOWER_METER", "SWR" ...): 0 = ok, -1 = no link,
   -2 = the radio / backend does not report it */
int  rig_get_level(const char *name, double *v);

#endif
