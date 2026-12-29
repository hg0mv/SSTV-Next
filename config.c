/* config.c - settings file */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "config.h"
#include "spots.h"
#include "spotpost.h"
#include "rig.h"

app_config cfg;

static const char *home(void) { const char *h = getenv("HOME"); return h && *h ? h : "/tmp"; }

static void cfg_path(char *out, size_t n, const char *app, int mk)
{
    char d[300];
    snprintf(d, sizeof d, "%s/.config", home()); if (mk) mkdir(d, 0700);
    snprintf(d, sizeof d, "%s/.config/%s", home(), app); if (mk) mkdir(d, 0700);
    snprintf(out, n, "%s/.config/%s/config", home(), app);
}

/* keys shared with DigiPan (callsign, radio) and our own */
static int ptt_seen;                    /* "ptt" (or the older "ptt_line") was in the file */
static int load_file(const char *path, int ours)
{
    FILE *f = fopen(path, "r"); if (!f) return -1;
    char l[400];
    while (fgets(l, sizeof l, f)) {
        char *nl = strchr(l, '\n'); if (nl) *nl = 0;
        char *eq = strchr(l, '='); if (!eq) continue;
        *eq = 0; const char *k = l, *v = eq + 1;
        if (!strcmp(k, "call")) snprintf(cfg.call, sizeof cfg.call, "%.20s", v);
        else if (!strcmp(k, "model")) cfg_model = atoi(v);
        else if (!strcmp(k, "name")) snprintf(cfg_model_name, sizeof cfg_model_name, "%.60s", v);
        else if (!strcmp(k, "port")) snprintf(cfg_port, sizeof cfg_port, "%.90s", v);
        else if (!strcmp(k, "baud")) { cfg_baud = atoi(v); if (cfg_baud != 0 && (cfg_baud < 300 || cfg_baud > 4000000)) cfg_baud = 0; }   /* 0 = Hamlib default */
        else if (!strcmp(k, "cat")) { cfg_cat = atoi(v); if (cfg_cat < 0 || cfg_cat > 3) cfg_cat = 1; }
        else if (!strcmp(k, "ptt_dev")) snprintf(cfg_ptt_dev, sizeof cfg_ptt_dev, "%s", v);
        else if (!strcmp(k, "cat_server")) snprintf(cfg_server, sizeof cfg_server, "%s", v);
        else if (!ours) continue;
        else if (!strcmp(k, "audio")) snprintf(cfg.audio, sizeof cfg.audio, "%.120s", v);
        else if (!strcmp(k, "force_dtr")) cfg_force_dtr = atoi(v) ? 1 : 0;
        else if (!strcmp(k, "force_rts")) cfg_force_rts = atoi(v) ? 1 : 0;
        else if (!strcmp(k, "ptt")) { cfg_ptt = atoi(v) >= PTT_VOX && atoi(v) <= PTT_GPIO ? atoi(v) : PTT_VOX; ptt_seen = 1; }
        else if (!strcmp(k, "ptt_line")) { if (!ptt_seen && atoi(v) >= 1 && atoi(v) <= 2) { cfg_ptt = atoi(v) == 2 ? PTT_DTR : PTT_RTS; ptt_seen = 1; } }   /* 1.1 test builds */
        else if (!strcmp(k, "audio_out")) snprintf(cfg.audio_out, sizeof cfg.audio_out, "%.120s", v);
        else if (!strcmp(k, "in_channel")) cfg.in_ch = atoi(v) >= 0 && atoi(v) <= 2 ? atoi(v) : 0;
        else if (!strcmp(k, "rxdir")) snprintf(cfg.rx_dir, sizeof cfg.rx_dir, "%.250s", v);
        else if (!strcmp(k, "txdir")) snprintf(cfg.tx_dir, sizeof cfg.tx_dir, "%.250s", v);
        else if (!strcmp(k, "wav_dir")) snprintf(cfg.wav_dir, sizeof cfg.wav_dir, "%.250s", v);
        else if (!strcmp(k, "overlay")) snprintf(cfg.overlay, sizeof cfg.overlay, "%.60s", v);
        else if (!strcmp(k, "txmode")) snprintf(cfg.tx_mode, sizeof cfg.tx_mode, "%.12s", v);
        else if (!strcmp(k, "txfollow")) cfg.tx_follow = atoi(v) ? 1 : 0;
        else if (!strcmp(k, "tone1750")) { int ms = atoi(v); cfg.tone1750 = ms == 500 || ms == 1000 ? ms : 0; }
        else if (!strcmp(k, "rxmode")) snprintf(cfg.rx_mode, sizeof cfg.rx_mode, "%.12s", v);
        else if (!strcmp(k, "nr")) cfg.nr = atoi(v) ? 1 : 0;
        else if (!strcmp(k, "fskid")) cfg.fskid = atoi(v);
        else if (!strcmp(k, "camera")) { cfg.cam = atoi(v); if (cfg.cam < 0 || cfg.cam > 63) cfg.cam = 0; }
        else if (!strcmp(k, "tpl_report")) cfg.tpl_report = atoi(v);
        else if (!strcmp(k, "txclk")) cfg.txclk = atoi(v);
        else if (!strcmp(k, "tx_db")) { cfg.tx_db = atof(v); if (!(cfg.tx_db >= -40 && cfg.tx_db <= 6)) cfg.tx_db = 0; }
        else if (!strcmp(k, "tx3d")) { cfg.tx3d = atoi(v); if (cfg.tx3d < 0 || cfg.tx3d > 3) cfg.tx3d = 0; }
        else if (!strcmp(k, "scan_on")) cfg.scan_on = (unsigned)strtoul(v, NULL, 0);
        else if (!strcmp(k, "tune_ssb")) cfg.tune_ssb = atoi(v);
        else if (!strcmp(k, "cal_local")) cfg.cal_local = atoi(v);
        else if (!strcmp(k, "wf_speed")) { cfg.wf_speed = atoi(v); if (cfg.wf_speed < 0 || cfg.wf_speed > 2) cfg.wf_speed = 1; }
        else if (!strcmp(k, "wf_big")) cfg.wf_big = atoi(v) != 0;
        else if (!strcmp(k, "light")) cfg.light = atoi(v) != 0;
        else if (!strcmp(k, "wf_range")) { cfg.wf_range = atoi(v); if (cfg.wf_range < 0 || cfg.wf_range > 2) cfg.wf_range = 1; }
        else if (!strcmp(k, "update_check")) cfg.update_check = atoi(v) ? 1 : 0;
        else if (!strcmp(k, "update_last")) cfg.update_last = atol(v);
        else if (!strcmp(k, "update_ver")) snprintf(cfg.update_ver, sizeof cfg.update_ver, "%.30s", v);
        else if (!strcmp(k, "wavelog_on")) cfg.wl_on = atoi(v) ? 1 : 0;
        else if (!strcmp(k, "wavelog_url")) snprintf(cfg.wl_url, sizeof cfg.wl_url, "%.190s", v);
        else if (!strcmp(k, "wavelog_key")) snprintf(cfg.wl_key, sizeof cfg.wl_key, "%.62s", v);
        else if (!strcmp(k, "wavelog_station")) snprintf(cfg.wl_station, sizeof cfg.wl_station, "%.10s", v);
        else if (!strcmp(k, "ftp_on")) cfg.ftp_on = atoi(v) ? 1 : 0;
        else if (!strcmp(k, "ftp_port")) { cfg.ftp_port = atoi(v); if (cfg.ftp_port <= 0 || cfg.ftp_port > 65535) cfg.ftp_port = 21; }
        else if (!strcmp(k, "ftp_latest")) cfg.ftp_latest = atoi(v) ? 1 : 0;
        else if (!strcmp(k, "ftp_tls")) { cfg.ftp_tls = atoi(v); if (cfg.ftp_tls < 0 || cfg.ftp_tls > 2) cfg.ftp_tls = 0; }
        else if (!strcmp(k, "ftp_verify")) cfg.ftp_verify = atoi(v) ? 1 : 0;
        else if (!strcmp(k, "ftp_host")) snprintf(cfg.ftp_host, sizeof cfg.ftp_host, "%.120s", v);
        else if (!strcmp(k, "ftp_user")) snprintf(cfg.ftp_user, sizeof cfg.ftp_user, "%.60s", v);
        else if (!strcmp(k, "ftp_pass")) snprintf(cfg.ftp_pass, sizeof cfg.ftp_pass, "%.60s", v);
        else if (!strcmp(k, "ftp_dir")) snprintf(cfg.ftp_dir, sizeof cfg.ftp_dir, "%.190s", v);
        else if (!strcmp(k, "contests_online")) cfg.contests_online = atoi(v) ? 1 : 0;
        else if (!strcmp(k, "contests_url")) snprintf(cfg.contests_url, sizeof cfg.contests_url, "%.190s", v);
        else if (!strcmp(k, "spots_online")) cfg.spots_online = atoi(v) ? 1 : 0;
        else if (!strcmp(k, "spots_urls")) snprintf(cfg.spots_urls, sizeof cfg.spots_urls, "%.290s", v);
        else if (!strcmp(k, "cluster_spot")) cfg.cluster_spot = atoi(v) ? 1 : 0;
        else if (!strcmp(k, "cluster_node")) snprintf(cfg.cluster_node, sizeof cfg.cluster_node, "%.120s", v);
        else if (!strcmp(k, "self_spot_last")) cfg.self_spot_last = atol(v);
        else if (!strcmp(k, "bottom_tab")) cfg.bottom_tab = atoi(v) == 1;
        else if (!strcmp(k, "clk")) {
            cfg.nclk = 0;
            for (const char *p = v; *p && cfg.nclk < 16; ) {
                char *e; double d = strtod(p, &e);
                if (e == p) break;
                cfg.clk[cfg.nclk++] = d;
                p = *e == ',' ? e + 1 : e;
            }
        }
        else if (!strcmp(k, "template")) snprintf(cfg.tpl, sizeof cfg.tpl, "%.46s", v);
        else if (!strcmp(k, "drm")) sscanf(v, "%d,%d,%d,%d,%d,%d,%d", &cfg.drm_rob, &cfg.drm_qam, &cfg.drm_prot, &cfg.drm_so, &cfg.drm_size, &cfg.drm_kb, &cfg.drm_rs);
        else if (!strcmp(k, "nds")) sscanf(v, "%d,%d", &cfg.nds_level, &cfg.nds_kb);
    }
    fclose(f);
    return 0;
}

void config_load(void)
{
    memset(&cfg, 0, sizeof cfg);
    snprintf(cfg.rx_dir, sizeof cfg.rx_dir, "%s/sstv/rx", home());
    snprintf(cfg.tx_dir, sizeof cfg.tx_dir, "%s/sstv/tx", home());
    snprintf(cfg.overlay, sizeof cfg.overlay, "%%M");
    snprintf(cfg.tx_mode, sizeof cfg.tx_mode, "s2");
    snprintf(cfg.rx_mode, sizeof cfg.rx_mode, "auto");
    cfg.nr = 1;
    cfg.tx_follow = 1;
    cfg.wf_speed = 1; cfg.wf_range = 1;
    cfg.fskid = 1;
    cfg.scan_on = 0x6B6;      /* 3.735 7.165 14.230 14.233 21.340 27.700 28.680 */
    cfg.ftp_port = 21; cfg.ftp_latest = 1; cfg.ftp_verify = 1;
    cfg.update_check = 1;
    snprintf(cfg.contests_url, sizeof cfg.contests_url, "https://hg0mv.hu/sstv/contests.txt");
    cfg.contests_online = 1;
    snprintf(cfg.spots_urls, sizeof cfg.spots_urls, "%s", SPOTS_DEFAULT_URLS);
    cfg.spots_online = 1;
    snprintf(cfg.cluster_node, sizeof cfg.cluster_node, "%s", SPOTPOST_DEFAULT_NODE);
    cfg.drm_rob = 1; cfg.drm_qam = 1; cfg.drm_prot = 1; cfg.drm_so = 1; cfg.drm_size = 0; cfg.drm_kb = 3;
    cfg.nds_level = 1; cfg.nds_kb = 3;
    char p[400];
    cfg_path(p, sizeof p, "sstvnext", 0);
    if (load_file(p, 1) != 0) {                  /* first start: borrow DigiPan's setup */
        cfg_path(p, sizeof p, "digipan", 0);
        load_file(p, 0);
    }
    if (!ptt_seen) cfg_ptt = cfg_cat ? PTT_CAT : PTT_VOX;   /* before 1.1: CAT keyed by command, else VOX */
}

void config_save(void)
{
    char p[400]; cfg_path(p, sizeof p, "sstvnext", 1);
    FILE *f = fopen(p, "w"); if (!f) return;
#ifndef _WIN32
    fchmod(fileno(f), 0600);                     /* it holds the FTP password and the Wavelog key */
#endif
    fprintf(f, "call=%s\nmodel=%d\nname=%s\nport=%s\nbaud=%d\ncat=%d\n",
            cfg.call, cfg_model, cfg_model_name, cfg_port, cfg_baud, cfg_cat);
    fprintf(f, "in_channel=%d\n", cfg.in_ch);
    fprintf(f, "audio_out=%s\n", cfg.audio_out);
    fprintf(f, "ptt=%d\nforce_dtr=%d\nforce_rts=%d\n", cfg_ptt, cfg_force_dtr, cfg_force_rts);
    fprintf(f, "cat_server=%s\nptt_dev=%s\n", cfg_server, cfg_ptt_dev);
    fprintf(f, "audio=%s\nrxdir=%s\ntxdir=%s\noverlay=%s\ntxmode=%s\nrxmode=%s\nnr=%d\ntemplate=%s\n",
            cfg.audio, cfg.rx_dir, cfg.tx_dir, cfg.overlay, cfg.tx_mode, cfg.rx_mode, cfg.nr, cfg.tpl);
    fprintf(f, "wav_dir=%s\n", cfg.wav_dir);
    fprintf(f, "fskid=%d\n", cfg.fskid);
    fprintf(f, "txfollow=%d\n", cfg.tx_follow);
    fprintf(f, "tone1750=%d\n", cfg.tone1750);
    fprintf(f, "tpl_report=%d\n", cfg.tpl_report);
    fprintf(f, "scan_on=0x%x\n", cfg.scan_on);
    fprintf(f, "tune_ssb=%d\n", cfg.tune_ssb);
    fprintf(f, "cal_local=%d\n", cfg.cal_local);
    fprintf(f, "wf_speed=%d\nwf_big=%d\nwf_range=%d\nlight=%d\n", cfg.wf_speed, cfg.wf_big, cfg.wf_range, cfg.light);
    fprintf(f, "tx3d=%d\n", cfg.tx3d);
    fprintf(f, "camera=%d\n", cfg.cam);
    fprintf(f, "tx_db=%.1f\n", cfg.tx_db);
    fprintf(f, "txclk=%d\nclk=", cfg.txclk);
    for (int i = 0; i < cfg.nclk; i++) fprintf(f, "%s%.0f", i ? "," : "", cfg.clk[i]);
    fprintf(f, "\n");
    fprintf(f, "drm=%d,%d,%d,%d,%d,%d,%d\n", cfg.drm_rob, cfg.drm_qam, cfg.drm_prot, cfg.drm_so, cfg.drm_size, cfg.drm_kb, cfg.drm_rs);
    fprintf(f, "nds=%d,%d\n", cfg.nds_level, cfg.nds_kb);
    fprintf(f, "ftp_on=%d\nftp_host=%s\nftp_port=%d\nftp_user=%s\nftp_pass=%s\nftp_dir=%s\nftp_latest=%d\nftp_tls=%d\nftp_verify=%d\n",
            cfg.ftp_on, cfg.ftp_host, cfg.ftp_port, cfg.ftp_user, cfg.ftp_pass, cfg.ftp_dir, cfg.ftp_latest, cfg.ftp_tls, cfg.ftp_verify);
    fprintf(f, "wavelog_on=%d\nwavelog_url=%s\nwavelog_key=%s\nwavelog_station=%s\n", cfg.wl_on, cfg.wl_url, cfg.wl_key, cfg.wl_station);
    fprintf(f, "update_check=%d\nupdate_last=%ld\nupdate_ver=%s\n", cfg.update_check, cfg.update_last, cfg.update_ver);
    fprintf(f, "contests_url=%s\ncontests_online=%d\n", cfg.contests_url, cfg.contests_online);
    if (strcmp(cfg.spots_urls, SPOTS_DEFAULT_URLS)) fprintf(f, "spots_urls=%s\n", cfg.spots_urls);   /* own feeds only: a new default reaches everyone else */
    fprintf(f, "spots_online=%d\nbottom_tab=%d\n", cfg.spots_online, cfg.bottom_tab);
    fprintf(f, "cluster_spot=%d\ncluster_node=%s\nself_spot_last=%ld\n", cfg.cluster_spot, cfg.cluster_node, cfg.self_spot_last);
    fclose(f);
}
