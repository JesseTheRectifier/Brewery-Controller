/* Safety interlocks S1-S8, S10 (ARCHITECTURE 3.4). Pure logic: inputs + requests in, permitted
 * outputs and the reasons for any block out. S9 (supply budget) lives in power.c.
 *
 * An interlock only ever forces an output OFF. brew-iod clears a blocked request, so an output
 * comes back only when brewd asks again after the condition has cleared. */
#ifndef BREWERY_INTERLOCKS_H
#define BREWERY_INTERLOCKS_H

#include "config.h"

#include <stdint.h>

#define IL_S1  (1u << 1)   /* RIMS: mash flow below minimum / meter stale */
#define IL_S2  (1u << 2)   /* RIMS: outlet temperature high */
#define IL_S3  (1u << 3)   /* control sensor invalid or stale */
#define IL_S4  (1u << 4)   /* vessel temperature high (HLT) */
#define IL_S5  (1u << 5)   /* still: boiler temperature at cut-off */
#define IL_S6  (1u << 6)   /* brewd heartbeat lost */
#define IL_S7  (1u << 7)   /* HLT fill: full, float unknown, or max open time */
#define IL_S8  (1u << 8)   /* chill water: max open time without renewal */
#define IL_S9  (1u << 9)   /* supply budget backstop (power.c) */
#define IL_S10 (1u << 10)  /* OUT3 mode change while on */

enum valve_id { VLV_HLT_FILL, VLV_CHILL, VLV_N };

struct il_sample {
    double v;
    int valid;
    int64_t t_ms;       /* bclock_mono_ms of the reading */
};

struct il_inputs {
    int64_t now_ms;
    struct il_sample hlt_temp, rims_outlet_temp, kettle_temp, mash_flow_gpm, still_temp;
    struct il_sample hlt_full;          /* v != 0 = float switch says full */
    int heartbeat_ok;
    int still_mode;                     /* OUT3 drives the still heater */
};

struct il_requests {
    double duty[HTR_N];                 /* 0..1 */
    int valve_open[VLV_N];
    int64_t valve_since[VLV_N];         /* HLT fill: when opened; chill: last renewal */
};

struct il_state {
    int64_t mash_flow_ok_since;         /* 0 = flow not OK */
};

struct il_result {
    uint32_t heater_block[HTR_N];
    uint32_t valve_block[VLV_N];
};

void il_eval(const struct cfg_interlocks *cfg, const struct il_inputs *in, struct il_state *st,
             const struct il_requests *req, struct il_result *out);

/* "S1 S3" style text for a block mask; buf >= 48 bytes. */
const char *il_describe(uint32_t mask, char *buf, unsigned len);

#endif
