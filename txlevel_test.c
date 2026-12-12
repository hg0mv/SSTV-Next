/* txlevel_test.c - the TX level search against a simple transmitter model (make check) */
#include <math.h>
#include <stdio.h>
#include "txlevel.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

/* output power follows drive^2 up to saturation; beyond it the ALC acts in
   proportion to the overdrive. sens_db: level that gives full power = -sens */
static txl_sample radio(double g, double sens, int alc, int pwr, double swr)
{
    double drive = pow(10.0, (g + sens) / 10.0);
    txl_sample s = { 0 };
    s.gain_db = g;
    if (pwr) { s.has_power = 1; s.power = 100.0 * (drive < 1 ? drive : 1) + 0.3; }
    if (alc) { s.has_alc = 1; s.alc = drive > 1 ? fmin(1.0, 0.5 * (drive - 1)) : 0; }
    s.has_swr = 1; s.swr = swr;
    return s;
}
static int run(txl_search *t, double sens, int alc, int pwr, double swr)
{
    txl_params p; txl_defaults(&p); txl_init(t, &p);
    for (int i = 0; i < 200 && t->state == TXL_RUNNING; i++) { txl_sample s = radio(t->gain, sens, alc, pwr, swr); txl_feed(t, &s); }
    return t->state;
}

int main(void)
{
    txl_search t;
    CHECK(run(&t, 12, 1, 1, 1.2) == TXL_DONE && t.reason == TXL_R_ALC_KNEE && t.result <= -12 && t.result >= -15);
    CHECK(run(&t, 12, 0, 1, 1.2) == TXL_DONE && t.reason == TXL_R_POWER_PLATEAU && t.result <= -12 && t.result >= -14);
    CHECK(run(&t, 36, 1, 1, 1.2) == TXL_DONE && t.reason == TXL_R_ALC_KNEE && t.result <= -36 && t.result >= -40);
    CHECK(run(&t, -10, 1, 1, 1.2) == TXL_DONE && t.reason == TXL_R_MAX_DRIVE && t.result == 6.0);
    CHECK(run(&t, 12, 1, 1, 4.5) == TXL_FAILED && t.reason == TXL_R_HIGH_SWR);
    CHECK(run(&t, 12, 0, 0, 1.2) == TXL_FAILED && t.reason == TXL_R_NO_METERS);
    CHECK(run(&t, 60, 1, 1, 1.2) == TXL_FAILED && t.reason == TXL_R_TOO_HOT);
    CHECK(run(&t, 0, 1, 1, 1.2) == TXL_DONE && t.reason == TXL_R_ALC_KNEE && t.result <= 0 && t.result >= -3);
    printf(fails ? "txlevel: %d failures\n" : "txlevel: all tests passed\n", fails);
    return fails != 0;
}
