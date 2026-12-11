#include "interlocks.h"

#include <stdio.h>
#include <string.h>

static int fresh(const struct il_sample *s, int64_t now, double stale_s)
{
    return s->valid && now - s->t_ms <= (int64_t)(stale_s * 1000);
}

void il_eval(const struct cfg_interlocks *cfg, const struct il_inputs *in, struct il_state *st,
             const struct il_requests *req, struct il_result *out)
{
    memset(out, 0, sizeof *out);
    int64_t now = in->now_ms;
    double stale = cfg->sensor_stale_s;

    /* S6: everything that heats needs brewd alive. */
    uint32_t all = in->heartbeat_ok ? 0 : IL_S6;
    for (int h = 0; h < HTR_N; h++)
        out->heater_block[h] |= all;

    /* HLT: S3 sensor, S4 max temperature. */
    if (!fresh(&in->hlt_temp, now, stale))
        out->heater_block[HTR_HLT] |= IL_S3;
    else if (in->hlt_temp.v > cfg->hlt_max_f)
        out->heater_block[HTR_HLT] |= IL_S4;

    /* Kettle: S3 on the MMI2 temperature (it boils, so no upper limit). */
    if (!fresh(&in->kettle_temp, now, stale))
        out->heater_block[HTR_KETTLE] |= IL_S3;

    /* S1 state is tracked in both modes so switching to RIMS doesn't skip the hold time. */
    int flow_ok = fresh(&in->mash_flow_gpm, now, stale) &&
                  in->mash_flow_gpm.v >= cfg->rims_min_flow_gpm;
    if (!flow_ok)
        st->mash_flow_ok_since = 0;
    else if (st->mash_flow_ok_since == 0)
        st->mash_flow_ok_since = now;

    if (in->still_mode) {
        /* OUT3 = still heater: S5 (boiler sensor via brewd, longer staleness). */
        if (!fresh(&in->still_temp, now, cfg->still_sensor_stale_s))
            out->heater_block[HTR_RIMS] |= IL_S3;
        else if (in->still_temp.v >= cfg->still_cutoff_f)
            out->heater_block[HTR_RIMS] |= IL_S5;
    } else {
        /* OUT3 = RIMS: S1 flow held for the minimum time, S2 outlet temperature. */
        if (!flow_ok || now - st->mash_flow_ok_since < (int64_t)(cfg->rims_min_flow_hold_s * 1000))
            out->heater_block[HTR_RIMS] |= IL_S1;
        if (!fresh(&in->rims_outlet_temp, now, stale))
            out->heater_block[HTR_RIMS] |= IL_S3;
        else if (in->rims_outlet_temp.v > cfg->rims_outlet_max_f)
            out->heater_block[HTR_RIMS] |= IL_S2;
    }

    /* S7: HLT fill closes when full, when the float can't be read, or after the max time. */
    if (req->valve_open[VLV_HLT_FILL]) {
        if (!fresh(&in->hlt_full, now, stale) || in->hlt_full.v != 0 ||
            now - req->valve_since[VLV_HLT_FILL] > (int64_t)(cfg->hlt_fill_max_min * 60000))
            out->valve_block[VLV_HLT_FILL] |= IL_S7;
    }
    /* S8: chill water needs renewing; S6 also closes it (failure table 4.2). */
    if (req->valve_open[VLV_CHILL]) {
        if (now - req->valve_since[VLV_CHILL] > (int64_t)(cfg->chill_water_max_min * 60000))
            out->valve_block[VLV_CHILL] |= IL_S8;
        out->valve_block[VLV_CHILL] |= all;
    }
}

const char *il_describe(uint32_t mask, char *buf, unsigned len)
{
    size_t n = 0;
    buf[0] = '\0';
    for (int i = 1; i <= 10 && n < len; i++)
        if (mask & (1u << i))
            n += (size_t)snprintf(buf + n, len - n, "%sS%d", n ? " " : "", i);
    return buf;
}
