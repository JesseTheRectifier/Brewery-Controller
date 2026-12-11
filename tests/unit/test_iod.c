/* Unit tests for brew-iod's pure logic. */
#include "config.h"
#include "interlocks.h"
#include "modbus.h"
#include "power.h"
#include "tests.h"
#include "thermistor.h"

#include <string.h>

static size_t with_crc(uint8_t *b, size_t n)
{
    uint16_t c = mb_crc16(b, n);
    b[n] = (uint8_t)c;
    b[n + 1] = (uint8_t)(c >> 8);
    return n + 2;
}

void test_modbus(void)
{
    static const uint8_t r1[] = { 0x01, 0x03, 0x00, 0x00, 0x00, 0x01 };
    CHECK(mb_crc16(r1, sizeof r1) == 0x0A84);

    uint8_t req[8];
    static const uint8_t coil_on[8] = { 0x11, 0x05, 0x00, 0xAC, 0xFF, 0x00, 0x4E, 0x8B };  /* spec example */
    CHECK(mb_build(req, 0x11, MB_WRITE_COIL, 0xAC, 1) == 8 && memcmp(req, coil_on, 8) == 0);
    mb_build(req, 1, MB_READ_INPUT, 30040, 8);
    CHECK(req[2] == 0x75 && req[3] == 0x58 && req[4] == 0 && req[5] == 8);

    CHECK(mb_response_len(MB_READ_DI, 6) == 6);
    CHECK(mb_response_len(MB_READ_INPUT, 8) == 21);

    /* Holding registers: 1.0f high word first, then 1.0f low word first (Micro Motion). */
    uint8_t rsp[32] = { 0x02, 0x03, 0x08, 0x3F, 0x80, 0x00, 0x00, 0x00, 0x00, 0x3F, 0x80 };
    size_t n = with_crc(rsp, 11), dl;
    uint8_t data[16];
    CHECK(mb_parse(rsp, n, 2, MB_READ_HOLDING, 4, data, &dl) == MB_OK && dl == 8);
    CHECK(mb_float(data, 0, 1) == 1.0f);
    CHECK(mb_float(data, 2, 0) == 1.0f);
    CHECK(mb_parse(rsp, n, 3, MB_READ_HOLDING, 4, data, &dl) == MB_EFRAME);  /* wrong unit */
    rsp[5] ^= 1;
    CHECK(mb_parse(rsp, n, 2, MB_READ_HOLDING, 4, data, &dl) == MB_ECRC);

    uint8_t ex[8] = { 0x01, 0x82, 0x02 };
    CHECK(mb_parse(ex, with_crc(ex, 3), 1, MB_READ_DI, 6, data, &dl) == 2);

    uint8_t di[8] = { 0x01, 0x02, 0x01, 0x25 };   /* inputs 0, 2, 5 on */
    CHECK(mb_parse(di, with_crc(di, 4), 1, MB_READ_DI, 6, data, &dl) == MB_OK);
    CHECK(mb_bit(data, 0) && !mb_bit(data, 1) && mb_bit(data, 2) && mb_bit(data, 5));

    uint8_t wc[8];
    memcpy(wc, coil_on, 8);                       /* FC5 echoes the request */
    CHECK(mb_parse(wc, 8, 0x11, MB_WRITE_COIL, 1, NULL, NULL) == MB_OK);
}

void test_thermistor(void)
{
    CHECK_NEAR(therm_beta_f(10000, 10000, 3950), 77.0, 1e-9);
    CHECK_NEAR(therm_beta_f(therm_beta_ohms(152, 10000, 3950), 10000, 3950), 152, 1e-9);
    CHECK_NEAR(therm_beta_ohms(212, 10000, 3950), 680, 30);   /* ~0.68 k at boiling */
    CHECK_NEAR(therm_ohms(0.2, 10, 20), 1000, 1e-9);
    CHECK(therm_pick_pga(1296) == 5 && therm_pick_pga(1297) == 4 && therm_pick_pga(20752) == 0);
    CHECK_NEAR(adc_raw_to_volts(16384, 3), 0.512, 1e-12);
}

static struct cfg_interlocks il_cfg(void)
{
    struct cfg_interlocks c = { 0.5, 2, 200, 200, 200, 5, 30, 5, 10, 90 };
    return c;
}

static struct il_sample ok_sample(double v, int64_t t)
{
    struct il_sample s = { v, 1, t };
    return s;
}

void test_interlocks(void)
{
    struct cfg_interlocks cfg = il_cfg();
    const int64_t T = 1000000;
    struct il_inputs in;
    memset(&in, 0, sizeof in);
    in.now_ms = T;
    in.hlt_temp = ok_sample(150, T);
    in.rims_outlet_temp = ok_sample(155, T);
    in.kettle_temp = ok_sample(180, T);
    in.mash_flow_gpm = ok_sample(1.0, T);
    in.hlt_full = ok_sample(0, T);
    in.heartbeat_ok = 1;

    struct il_requests rq;
    memset(&rq, 0, sizeof rq);
    rq.valve_open[VLV_HLT_FILL] = rq.valve_open[VLV_CHILL] = 1;
    rq.valve_since[VLV_HLT_FILL] = rq.valve_since[VLV_CHILL] = T - 1000;

    struct il_state st = { T - 10000 };   /* flow fine for 10 s */
    struct il_result r;

    il_eval(&cfg, &in, &st, &rq, &r);
    CHECK(r.heater_block[HTR_HLT] == 0 && r.heater_block[HTR_KETTLE] == 0 && r.heater_block[HTR_RIMS] == 0);
    CHECK(r.valve_block[VLV_HLT_FILL] == 0 && r.valve_block[VLV_CHILL] == 0);

    /* S6 */
    in.heartbeat_ok = 0;
    il_eval(&cfg, &in, &st, &rq, &r);
    CHECK(r.heater_block[HTR_HLT] & IL_S6 && r.heater_block[HTR_RIMS] & IL_S6);
    CHECK(r.valve_block[VLV_CHILL] & IL_S6);
    CHECK(r.valve_block[VLV_HLT_FILL] == 0);
    in.heartbeat_ok = 1;

    /* S1: flow drops, then returns - blocked until held for 2 s */
    in.mash_flow_gpm.v = 0.3;
    il_eval(&cfg, &in, &st, &rq, &r);
    CHECK(r.heater_block[HTR_RIMS] == IL_S1);
    in.mash_flow_gpm.v = 0.8;
    il_eval(&cfg, &in, &st, &rq, &r);
    CHECK(r.heater_block[HTR_RIMS] == IL_S1);
    in.now_ms = T + 2500;
    in.mash_flow_gpm.t_ms = in.rims_outlet_temp.t_ms = T + 2500;
    in.hlt_temp.t_ms = in.kettle_temp.t_ms = in.hlt_full.t_ms = T + 2500;
    il_eval(&cfg, &in, &st, &rq, &r);
    CHECK(r.heater_block[HTR_RIMS] == 0);

    /* S1 on stale meter data */
    in.now_ms = T + 2500 + 6000;
    il_eval(&cfg, &in, &st, &rq, &r);
    CHECK(r.heater_block[HTR_RIMS] & IL_S1 && r.heater_block[HTR_RIMS] & IL_S3);
    CHECK(r.heater_block[HTR_HLT] == IL_S3 && r.heater_block[HTR_KETTLE] == IL_S3);
    CHECK(r.valve_block[VLV_HLT_FILL] == IL_S7);   /* float unknown -> close */

    /* fresh again; S2, S4 */
    in.now_ms = T;
    in.mash_flow_gpm.t_ms = in.rims_outlet_temp.t_ms = in.hlt_temp.t_ms = in.kettle_temp.t_ms = in.hlt_full.t_ms = T;
    st.mash_flow_ok_since = T - 10000;
    in.rims_outlet_temp.v = 201;
    in.hlt_temp.v = 200.5;
    il_eval(&cfg, &in, &st, &rq, &r);
    CHECK(r.heater_block[HTR_RIMS] == IL_S2);
    CHECK(r.heater_block[HTR_HLT] == IL_S4);
    in.rims_outlet_temp.v = 155;
    in.hlt_temp.v = 150;
    in.rims_outlet_temp.valid = 0;
    il_eval(&cfg, &in, &st, &rq, &r);
    CHECK(r.heater_block[HTR_RIMS] == IL_S3);
    in.rims_outlet_temp.valid = 1;

    /* Still mode: S1/S2 don't apply, S3/S5 on the boiler sensor */
    in.still_mode = 1;
    in.mash_flow_gpm.v = 0;
    il_eval(&cfg, &in, &st, &rq, &r);
    CHECK(r.heater_block[HTR_RIMS] == IL_S3);            /* no still sensor yet */
    in.still_temp = ok_sample(150, T - 20000);           /* 20 s old: OK for the still */
    il_eval(&cfg, &in, &st, &rq, &r);
    CHECK(r.heater_block[HTR_RIMS] == 0);
    in.still_temp.v = 200;
    il_eval(&cfg, &in, &st, &rq, &r);
    CHECK(r.heater_block[HTR_RIMS] == IL_S5);
    in.still_mode = 0;
    in.mash_flow_gpm.v = 1.0;

    /* S7: full, and max open time; S8: renewal */
    in.hlt_full.v = 1;
    il_eval(&cfg, &in, &st, &rq, &r);
    CHECK(r.valve_block[VLV_HLT_FILL] == IL_S7);
    in.hlt_full.v = 0;
    rq.valve_since[VLV_HLT_FILL] = T - 10 * 60000 - 1;
    rq.valve_since[VLV_CHILL] = T - 90 * 60000 - 1;
    il_eval(&cfg, &in, &st, &rq, &r);
    CHECK(r.valve_block[VLV_HLT_FILL] == IL_S7 && r.valve_block[VLV_CHILL] == IL_S8);
    rq.valve_open[VLV_HLT_FILL] = rq.valve_open[VLV_CHILL] = 0;
    il_eval(&cfg, &in, &st, &rq, &r);
    CHECK(r.valve_block[VLV_HLT_FILL] == 0 && r.valve_block[VLV_CHILL] == 0);   /* closed: nothing to block */

    char buf[48];
    CHECK(strcmp(il_describe(IL_S1 | IL_S3 | IL_S10, buf, sizeof buf), "S1 S3 S10") == 0);
}

/* Max power switched on at any 10 ms step of the cycle. */
static double peak_watts(const struct pwr_slot *s, const double *w, int n, int cycle)
{
    double peak = 0;
    for (int t = 0; t < cycle; t += 10) {
        double sum = 0;
        for (int i = 0; i < n; i++)
            if (pwr_is_on(&s[i], cycle, t))
                sum += w[i];
        if (sum > peak)
            peak = sum;
    }
    return peak;
}

static int on_time(const struct pwr_slot *s, int cycle)
{
    int n = 0;
    for (int t = 0; t < cycle; t += 10)
        n += pwr_is_on(s, cycle, t) ? 10 : 0;
    return n;
}

void test_power(void)
{
    const double w[3] = { 5500, 5500, 5500 };            /* HLT, kettle, RIMS */
    const int order[3] = { HTR_RIMS, HTR_KETTLE, HTR_HLT };
    struct pwr_slot s[3];

    /* 60 / 80 / 60 % = two elements' worth: everything granted, never 3 at once. */
    double d1[3] = { 0.6, 0.8, 0.6 };
    pwr_schedule(3, d1, w, order, 11000, 1000, s);
    CHECK(s[0].dur_ms == 600 && s[1].dur_ms == 800 && s[2].dur_ms == 600);
    CHECK(!s[0].limited && !s[1].limited && !s[2].limited);
    CHECK(peak_watts(s, w, 3, 1000) <= 11000);
    CHECK(on_time(&s[0], 1000) == 600 && on_time(&s[1], 1000) == 800 && on_time(&s[2], 1000) == 600);

    /* HLT 100, kettle 100, RIMS 50: priority RIMS -> kettle -> HLT. */
    double d2[3] = { 1.0, 1.0, 0.5 };
    pwr_schedule(3, d2, w, order, 11000, 1000, s);
    CHECK(s[HTR_RIMS].dur_ms == 500 && !s[HTR_RIMS].limited);
    CHECK(s[HTR_KETTLE].dur_ms == 1000 && !s[HTR_KETTLE].limited);
    CHECK(s[HTR_HLT].dur_ms == 500 && s[HTR_HLT].limited);
    CHECK(peak_watts(s, w, 3, 1000) <= 11000);

    /* Bigger budget: three at full power. One element over budget never runs. */
    double d3[3] = { 1.0, 1.0, 1.0 };
    pwr_schedule(3, d3, w, order, 16500, 1000, s);
    CHECK(s[0].dur_ms == 1000 && s[1].dur_ms == 1000 && s[2].dur_ms == 1000);
    const double w2[3] = { 12000, 5500, 5500 };
    pwr_schedule(3, d3, w2, order, 11000, 1000, s);
    CHECK(s[HTR_HLT].dur_ms == 0 && s[HTR_HLT].limited);
    CHECK(s[HTR_KETTLE].dur_ms == 1000 && s[HTR_RIMS].dur_ms == 1000);

    /* 1 % steps; 0 stays off */
    double d4[3] = { 0.004, 0.015, 0 };
    pwr_schedule(3, d4, w, order, 11000, 1000, s);
    CHECK(s[0].dur_ms == 0 && s[1].dur_ms == 20 && s[2].dur_ms == 0);

    /* Rolling average */
    struct pwr_avg a;
    pwr_avg_init(&a, 60, 0);
    for (int64_t t = 10; t <= 120000; t += 10)
        pwr_avg_add(&a, 11000, 10, t);
    CHECK_NEAR(pwr_avg_watts(&a), 11000, 250);
    for (int64_t t = 120010; t <= 150000; t += 10)
        pwr_avg_add(&a, 0, 10, t);
    CHECK_NEAR(pwr_avg_watts(&a), 5500, 300);
}

void test_config(void)
{
    static struct site_config c;
    char err[160];
    int r = config_load("config/site.example.json", &c, err, sizeof err);
    if (r != 0)
        fprintf(stderr, "config error: %s\n", err);
    CHECK(r == 0);
    CHECK(strcmp(c.site, "BrewSite") == 0);
    CHECK(c.n_out == 5 && c.out[2].gpio == 64);
    CHECK(c.therm.n == 8 && cfg_therm_by_role(&c, "rims_outlet_temp") == 3);
    CHECK(c.therm.ch[4].adc == 0x49 && c.therm.ch[3].filter == 0.3);
    CHECK(c.therm.ch[0].filter == 0.25 && c.therm.ch[0].beta == 3950 && c.therm.ch[1].beta == 3875);
    CHECK(c.heat.h[HTR_RIMS].output == 2 && c.heat.h[HTR_HLT].watts == 5500);
    CHECK(c.heat.priority[0] == HTR_RIMS && c.heat.priority[2] == HTR_HLT);
    int cp = cfg_coil_by_role(&c, "coriolis_power");
    CHECK(cp >= 0 && c.fw.coil[cp].coil == 802 && c.fw.coil[cp].inverted);
    CHECK(c.fw.coil[cfg_coil_by_role(&c, "chill_water_valve")].coil == 203);
    CHECK(cfg_coil_by_role(&c, "_spare") == -1);
    CHECK(c.fw.di[cfg_di_by_role(&c, "mlt_fill_valve_open")].inverted);
    CHECK(c.cor.n == 2 && c.cor.m[cfg_meter_by_role(&c, "kettle")].unit == 3);
    CHECK(c.pulse.addr == 0x4A && c.pulse.ch[cfg_pulse_by_role(&c, "hlt_outlet_flow")].pulses_per_gal == 2038);
    CHECK(c.il.rims_min_flow_gpm == 0.5 && c.il.chill_water_max_min == 90);

    CHECK(config_parse("{\"site\":\"x\"}", &c, err, sizeof err) == -1 && strstr(err, "outputs"));
    CHECK(config_parse("{not json", &c, err, sizeof err) == -1);
}
