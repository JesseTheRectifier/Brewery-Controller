/* site.json -> struct site_config (ARCHITECTURE 6.2). Only the parts brew-iod needs so far;
 * brewd sections (PID, MQTT, storage) are added in phase 2. */
#ifndef BREWERY_CONFIG_H
#define BREWERY_CONFIG_H

#include <stddef.h>

#define CFG_NAME 32
#define CFG_MAX_OUT 5
#define CFG_MAX_TH 8
#define CFG_MAX_PULSE 3
#define CFG_MAX_AI 8
#define CFG_MAX_DI 16
#define CFG_MAX_COIL 32
#define CFG_MAX_METER 2

struct cfg_output { char name[8]; int gpio; char role[CFG_NAME]; };
struct cfg_therm  { char name[4]; int adc; int ain; char role[CFG_NAME]; double filter; double beta; double offset_f; };
struct cfg_pulse  { char name[4]; char role[CFG_NAME]; double pulses_per_gal; };
struct cfg_ai     { char role[CFG_NAME]; int reg; int channel; double min, max; };
struct cfg_di     { char role[CFG_NAME]; int reg; int channel; int inverted; };
struct cfg_coil   { char role[CFG_NAME]; int coil; int inverted; };
struct cfg_meter  { char name[8]; int unit; char role[CFG_NAME]; };

/* Fixed heater roles: the interlocks are written against these. OUT3 is RIMS or still (S10). */
enum heater_id { HTR_HLT, HTR_KETTLE, HTR_RIMS, HTR_N };

struct cfg_heater {
    int output;          /* index into out[] */
    double watts;
};

struct cfg_interlocks {
    double rims_min_flow_gpm, rims_min_flow_hold_s, rims_outlet_max_f, hlt_max_f, still_cutoff_f;
    double sensor_stale_s, still_sensor_stale_s, heartbeat_timeout_s;
    double hlt_fill_max_min, chill_water_max_min;
};

struct site_config {
    char site[64];

    struct cfg_output out[CFG_MAX_OUT];
    int n_out;

    struct {
        char bus[64];
        double bias_ua, gain, r25_ohm, beta, min_valid_f, max_valid_f, saturation_v;
        struct cfg_therm ch[CFG_MAX_TH];
        int n;
    } therm;

    struct {
        char bus[64];
        int addr;
        struct cfg_pulse ch[CFG_MAX_PULSE];
        int n;
    } pulse;

    struct {
        char port[64];
        int baud, unit, first_channel, timeout_ms;
        struct cfg_ai ai[CFG_MAX_AI];
        int n_ai;
        struct cfg_di di[CFG_MAX_DI];
        int n_di;
        struct cfg_coil coil[CFG_MAX_COIL];
        int n_coil;
        int pulse_min_ms, pulse_max_ms;
    } fw;

    struct {
        char host[64];
        int port, timeout_ms;
        struct cfg_meter m[CFG_MAX_METER];
        int n;
    } cor;

    struct {
        struct cfg_heater h[HTR_N];
        int priority[HTR_N];      /* heater ids, highest priority first */
        int pwm_cycle_ms;
        double budget_w, window_s;
    } heat;

    struct cfg_interlocks il;
};

/* 0 on success; on failure -1 and a message in err. */
int config_parse(const char *json, struct site_config *c, char *err, size_t errlen);
int config_load(const char *path, struct site_config *c, char *err, size_t errlen);

/* Index of the entry with this role, or -1. */
int cfg_therm_by_role(const struct site_config *c, const char *role);
int cfg_coil_by_role(const struct site_config *c, const char *role);
int cfg_di_by_role(const struct site_config *c, const char *role);
int cfg_ai_by_role(const struct site_config *c, const char *role);
int cfg_meter_by_role(const struct site_config *c, const char *role);
int cfg_pulse_by_role(const struct site_config *c, const char *role);

const char *heater_name(int id);

#endif
