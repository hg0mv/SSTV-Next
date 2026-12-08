/* txlevel.c - automatic TX audio level search (see txlevel.h) */
#include <string.h>
#include "txlevel.h"

void txl_defaults(txl_params *p)
{
    /* 0 dB = the program's normal level (half of full scale); +6 dB = full scale */
    p->start_db = -20.0;
    p->step_db = 1.0;
    p->max_db = 6.0;
    p->min_db = -40.0;
    p->alc_threshold = 0.10;
    p->backoff_db = 1.0;
    p->plateau_ratio = 0.03;
    p->swr_limit = 3.0;
}

void txl_init(txl_search *t, const txl_params *p)
{
    memset(t, 0, sizeof *t);
    t->p = *p;
    t->gain = p->start_db;
    t->state = TXL_RUNNING;
}

static void finish(txl_search *t, int st, int r, double result)
{
    if (result < t->p.min_db) result = t->p.min_db;
    if (result > t->p.max_db) result = t->p.max_db;
    t->state = st; t->reason = r; t->result = result; t->gain = result;
}

int txl_had_alc(const txl_search *t)
{
    for (int i = 0; i < t->n; i++) if (t->s[i].has_alc) return 1;
    return 0;
}

int txl_feed(txl_search *t, const txl_sample *in)
{
    if (t->state != TXL_RUNNING) return t->state;
    if (t->n >= TXL_MAX_SAMPLES) { finish(t, TXL_FAILED, TXL_R_NO_OUTPUT, t->gain); return t->state; }
    txl_sample s = *in;
    s.gain_db = t->gain;
    t->s[t->n++] = s;

    if (s.has_swr && s.swr > t->p.swr_limit) { finish(t, TXL_FAILED, TXL_R_HIGH_SWR, t->p.min_db); return t->state; }
    if (!s.has_alc && !s.has_power) { finish(t, TXL_FAILED, TXL_R_NO_METERS, t->gain); return t->state; }

    int alc_acts = s.has_alc && s.alc >= t->p.alc_threshold;

    /* started too hot: walk down until the ALC is quiet again */
    if (t->n == 1 && alc_acts) t->going_down = 1;
    if (t->going_down) {
        if (!alc_acts) finish(t, TXL_DONE, TXL_R_ALC_KNEE, t->gain - t->p.backoff_db);
        else if (t->gain - 3.0 < t->p.min_db) finish(t, TXL_FAILED, TXL_R_TOO_HOT, t->p.min_db);
        else t->gain -= 3.0;
        return t->state;
    }
    if (alc_acts) { finish(t, TXL_DONE, TXL_R_ALC_KNEE, t->gain - t->p.step_db - t->p.backoff_db); return t->state; }

    /* power plateau: compare with the step before; only meaningful once the
       output is clearly above the meter's noise */
    if (s.has_power && t->n >= 3) {
        double peak = 0, floor = 1e300;
        for (int i = 0; i < t->n; i++) if (t->s[i].has_power) {
            if (t->s[i].power > peak) peak = t->s[i].power;
            if (t->s[i].power < floor) floor = t->s[i].power;
        }
        /* the output must have risen well above where it started (meter offset),
           otherwise a flat reading only means "not transmitting yet" */
        int risen = peak > 4.0 * (floor > 1e-9 ? floor : 1e-9);
        const txl_sample *prev = &t->s[t->n - 2], *prev2 = &t->s[t->n - 3];
        if (risen && prev->has_power && prev2->has_power && s.power > 0.33 * peak) {
            double g1 = (s.power - prev->power) / (prev->power > 1e-9 ? prev->power : 1e-9);
            double g2 = (prev->power - prev2->power) / (prev2->power > 1e-9 ? prev2->power : 1e-9);
            if (g1 < t->p.plateau_ratio && g2 < t->p.plateau_ratio) {
                double best = t->gain;      /* lowest level that already gave ~90 % of the plateau power */
                for (int i = 0; i < t->n; i++) if (t->s[i].has_power && t->s[i].power >= 0.9 * peak) { best = t->s[i].gain_db; break; }
                finish(t, TXL_DONE, TXL_R_POWER_PLATEAU, best);
                return t->state;
            }
        }
    }

    if (t->gain + t->p.step_db > t->p.max_db + 1e-9) {
        double peak = 0;
        for (int i = 0; i < t->n; i++) if (t->s[i].has_power && t->s[i].power > peak) peak = t->s[i].power;
        if (s.has_power && peak < 0.02) finish(t, TXL_FAILED, TXL_R_NO_OUTPUT, t->p.max_db);
        else finish(t, TXL_DONE, TXL_R_MAX_DRIVE, t->p.max_db);
        return t->state;
    }
    t->gain += t->p.step_db;
    return t->state;
}
