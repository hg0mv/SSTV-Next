/* config.h - settings file (~/.config/sstvnext/config)
 *
 * On the first start the callsign and the radio setup are taken over from
 * DigiPan Next (~/.config/digipan/config), so the radio need not be set again.
 */
#ifndef CONFIG_H
#define CONFIG_H

typedef struct {
    char call[24];
    char audio[128];        /* last used audio device (input, RX) */
    char audio_out[128];    /* output (TX) device; "" = the same sound card as the input */
    int  in_ch;             /* input channel: 0 both (mono), 1 left, 2 right */
    char rx_dir[256];       /* received images are saved here */
    char tx_dir[256];       /* images offered for transmission */
    char wav_dir[256];      /* where "Decode WAV file..." opened a recording last ("" = home) */
    char overlay[64];       /* text put on the TX image, %M = my call */
    char tx_mode[16];       /* mode id, e.g. "s2" */
    int tx_follow;          /* the TX mode follows the received picture */
    int tone1750;           /* ms of 1750 Hz before a transmission, to open a repeater; 0 = off */
    char rx_mode[16];       /* "auto" or a mode id (receive without VIS) */
    int  nr;                /* QRM speck removal on received pictures */
    char tpl[48];           /* template put on the transmitted picture */
    /* digital (HamDRM) transmission */
    int  drm_rob, drm_qam, drm_prot, drm_so;   /* mode A/B/E, 4/16/64-QAM, high/normal, 2.3/2.5 kHz */
    int  drm_size, drm_kb;                     /* picture size index, JPEG size limit (kB) */
    int  nds_level, nds_kb;                    /* NDS-500: 0 XR 1 R 2 F, picture size limit (kB) */
    int  drm_rs;                               /* Reed-Solomon protection 0 (off) .. 4 */
    int  fskid;                                /* send FSK ID (callsign) after analog pictures */
    int  tpl_report;                           /* the "Report" template has been created once */
    /* own sound card clock: the slant measured on good received pictures (decoder's ppm);
       the median is our card's error, every station seems to have it */
    double clk[16]; int nclk;
    int  tx3d;                                 /* 3D anaglyph from the TX photo: 0 off, 1..3 depth */
    int  txclk;                                /* correct our transmission by it */
    unsigned scan_on;                          /* scanner: the frequencies in use, by their bit in scan_list */
    int  tune_ssb;                             /* scanner / spot click: plain USB/LSB instead of the DATA modes (PKTUSB/PKTLSB) */
    /* FTP upload of every received picture (the password is in this file: it is made 0600) */
    int  ftp_on, ftp_port, ftp_latest;
    int  ftp_tls, ftp_verify;                  /* 0 plain FTP, 1 FTPS (AUTH TLS), 2 implicit FTPS; check the certificate */
    char ftp_host[128], ftp_user[64], ftp_pass[64], ftp_dir[200];
    /* upload of logged QSOs to Wavelog (the API key is in this file: it is made 0600) */
    int  wl_on;
    char wl_url[200], wl_key[64], wl_station[12];
    /* the release watcher: on by default; when it last asked and what it found */
    int  update_check;
    long update_last;
    char update_ver[32];
    char contests_url[200];
    int  cam;                                  /* webcam: which one (index among those found) */
    int  contests_online;                      /* download the contest list (default on) */
    int  spots_online;                         /* read SSTV spots from the DX cluster feeds (default on) */
    char spots_urls[300];                      /* the feeds, separated by spaces ("" = none) */
    int  cluster_spot;                         /* "Spot me" / "Spot" buttons: send spots to a DX cluster (default off) */
    char cluster_node[128];                    /* host:port of the node (telnet, login with the callsign) */
    long self_spot_last;                       /* time of the last own spot (at most one per 30 minutes) */
    int  wf_speed;                             /* waterfall: 0 slow, 1 normal, 2 fast */
    int  wf_big;                               /* big waterfall in the picture area while idle */
    int  wf_range;                             /* waterfall contrast: 0 strong (24 dB), 1 normal (36), 2 soft (48) */
    int  light;                                /* light theme */
    int  cal_local;                            /* contest calendar and spot times in local time (default UTC) */
    int  bottom_tab;                           /* the box under the pictures: 0 events, 1 spots */
    double tx_db;                              /* TX audio level, dB: 0 = normal (half of full scale), -40..+6 */
} app_config;

extern app_config cfg;

void config_load(void);     /* also sets the rig cfg_* values */
void config_save(void);

#endif
