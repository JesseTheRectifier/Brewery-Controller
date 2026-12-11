#include "config.h"

#include "cJSON.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct ctx {
    char *err;
    size_t errlen;
    int failed;
};

static void fail(struct ctx *x, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void fail(struct ctx *x, const char *fmt, ...)
{
    if (x->failed)
        return;          /* keep the first error */
    x->failed = 1;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(x->err, x->errlen, fmt, ap);
    va_end(ap);
}

static const cJSON *obj(struct ctx *x, const cJSON *parent, const char *key, int required)
{
    const cJSON *o = cJSON_GetObjectItemCaseSensitive(parent, key);
    if (!o) {
        if (required)
            fail(x, "missing object '%s'", key);
        return NULL;
    }
    if (!cJSON_IsObject(o)) {
        fail(x, "'%s' must be an object", key);
        return NULL;
    }
    return o;
}

static double num(struct ctx *x, const cJSON *parent, const char *key, double def, int required)
{
    const cJSON *o = cJSON_GetObjectItemCaseSensitive(parent, key);
    if (!o) {
        if (required)
            fail(x, "missing number '%s'", key);
        return def;
    }
    if (!cJSON_IsNumber(o)) {
        fail(x, "'%s' must be a number", key);
        return def;
    }
    return o->valuedouble;
}

static void str(struct ctx *x, const cJSON *parent, const char *key, char *dst, size_t n, const char *def)
{
    const cJSON *o = cJSON_GetObjectItemCaseSensitive(parent, key);
    const char *v = def;
    if (o) {
        if (!cJSON_IsString(o)) {
            fail(x, "'%s' must be a string", key);
            return;
        }
        v = o->valuestring;
    } else if (!def) {
        fail(x, "missing string '%s'", key);
        return;
    }
    if (strlen(v) >= n) {
        fail(x, "'%s' is too long", key);
        return;
    }
    strcpy(dst, v);
}

static int flag(const cJSON *parent, const char *key)
{
    return cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(parent, key));
}

/* "0x48" or 72 */
static int addr(struct ctx *x, const cJSON *parent, const char *key)
{
    const cJSON *o = cJSON_GetObjectItemCaseSensitive(parent, key);
    if (cJSON_IsNumber(o))
        return o->valueint;
    if (cJSON_IsString(o)) {
        char *end;
        long v = strtol(o->valuestring, &end, 0);
        if (*end == '\0' && v > 0 && v < 128)
            return (int)v;
    }
    fail(x, "'%s' must be an I2C address", key);
    return -1;
}

static int is_meta(const cJSON *item)
{
    return item->string && item->string[0] == '_';   /* "_comment", "_spare" */
}

static void parse_outputs(struct ctx *x, const cJSON *root, struct site_config *c)
{
    const cJSON *outs = obj(x, root, "outputs", 1), *o;
    cJSON_ArrayForEach(o, outs) {
        if (is_meta(o))
            continue;
        if (c->n_out == CFG_MAX_OUT) {
            fail(x, "too many outputs");
            return;
        }
        struct cfg_output *d = &c->out[c->n_out++];
        if (strlen(o->string) >= sizeof d->name) {
            fail(x, "output name '%s' too long", o->string);
            return;
        }
        strcpy(d->name, o->string);
        d->gpio = (int)num(x, o, "gpio", -1, 1);
        str(x, o, "role", d->role, sizeof d->role, NULL);
    }
}

static void parse_therm(struct ctx *x, const cJSON *root, struct site_config *c)
{
    const cJSON *t = obj(x, root, "thermistors", 1);
    if (!t)
        return;
    str(x, t, "bus", c->therm.bus, sizeof c->therm.bus, "/dev/i2c-0");
    c->therm.bias_ua = num(x, t, "bias_ua", 20, 0);
    c->therm.gain = num(x, t, "gain", 10, 0);
    c->therm.r25_ohm = num(x, t, "r25_ohm", 10000, 0);
    c->therm.beta = num(x, t, "beta", 3950, 0);
    c->therm.saturation_v = num(x, t, "saturation_v", 4.8, 0);
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(t, "valid_f");
    c->therm.min_valid_f = 35;
    c->therm.max_valid_f = 250;
    if (v) {
        if (!cJSON_IsArray(v) || cJSON_GetArraySize(v) != 2) {
            fail(x, "'valid_f' must be [min, max]");
            return;
        }
        c->therm.min_valid_f = cJSON_GetArrayItem(v, 0)->valuedouble;
        c->therm.max_valid_f = cJSON_GetArrayItem(v, 1)->valuedouble;
    }

    const cJSON *chs = obj(x, t, "channels", 1), *o;
    cJSON_ArrayForEach(o, chs) {
        if (is_meta(o))
            continue;
        if (c->therm.n == CFG_MAX_TH) {
            fail(x, "too many thermistor channels");
            return;
        }
        struct cfg_therm *d = &c->therm.ch[c->therm.n++];
        snprintf(d->name, sizeof d->name, "%s", o->string);
        d->adc = addr(x, o, "adc");
        d->ain = (int)num(x, o, "ain", 0, 1);
        if (d->ain < 0 || d->ain > 3)
            fail(x, "%s: ain must be 0-3", o->string);
        str(x, o, "role", d->role, sizeof d->role, NULL);
        d->filter = num(x, o, "filter", 0.1, 0);
        d->beta = num(x, o, "beta", c->therm.beta, 0);
        d->offset_f = num(x, o, "offset_f", 0, 0);
        if (d->filter <= 0 || d->filter > 1)
            fail(x, "%s: filter must be in (0, 1]", o->string);
    }
}

static void parse_pulse(struct ctx *x, const cJSON *root, struct site_config *c)
{
    const cJSON *p = obj(x, root, "pulse_inputs", 0);
    if (!p)
        return;
    str(x, p, "bus", c->pulse.bus, sizeof c->pulse.bus, "/dev/i2c-0");
    c->pulse.addr = addr(x, p, "address");
    const cJSON *chs = obj(x, p, "channels", 1), *o;
    cJSON_ArrayForEach(o, chs) {
        if (is_meta(o))
            continue;
        if (c->pulse.n == CFG_MAX_PULSE) {
            fail(x, "too many pulse channels");
            return;
        }
        struct cfg_pulse *d = &c->pulse.ch[c->pulse.n++];
        snprintf(d->name, sizeof d->name, "%s", o->string);
        str(x, o, "role", d->role, sizeof d->role, NULL);
        d->pulses_per_gal = num(x, o, "pulses_per_gal", 0, 0);
    }
}

static void parse_freewave(struct ctx *x, const cJSON *root, struct site_config *c)
{
    const cJSON *f = obj(x, root, "freewave", 0), *o;
    if (!f)
        return;
    str(x, f, "port", c->fw.port, sizeof c->fw.port, NULL);
    c->fw.baud = (int)num(x, f, "baud", 57600, 0);
    c->fw.unit = (int)num(x, f, "unit", 1, 0);
    c->fw.first_channel = (int)num(x, f, "first_channel", 5, 0);
    c->fw.timeout_ms = (int)num(x, f, "timeout_ms", 200, 0);

    cJSON_ArrayForEach(o, obj(x, f, "analog_inputs", 0)) {
        if (is_meta(o))
            continue;
        if (c->fw.n_ai == CFG_MAX_AI) { fail(x, "too many analog inputs"); return; }
        struct cfg_ai *d = &c->fw.ai[c->fw.n_ai++];
        snprintf(d->role, sizeof d->role, "%s", o->string);
        d->reg = (int)num(x, o, "register", 0, 1);
        d->channel = (int)num(x, o, "channel", 0, 1);
        d->min = num(x, o, "min", 0, 1);
        d->max = num(x, o, "max", 0, 1);
    }
    cJSON_ArrayForEach(o, obj(x, f, "digital_inputs", 0)) {
        if (is_meta(o))
            continue;
        if (c->fw.n_di == CFG_MAX_DI) { fail(x, "too many digital inputs"); return; }
        struct cfg_di *d = &c->fw.di[c->fw.n_di++];
        snprintf(d->role, sizeof d->role, "%s", o->string);
        d->reg = (int)num(x, o, "register", 0, 1);
        d->channel = (int)num(x, o, "channel", 0, 1);
        d->inverted = flag(o, "inverted");
    }
    cJSON_ArrayForEach(o, obj(x, f, "coils", 0)) {
        if (is_meta(o))
            continue;
        if (c->fw.n_coil == CFG_MAX_COIL) { fail(x, "too many coils"); return; }
        struct cfg_coil *d = &c->fw.coil[c->fw.n_coil++];
        snprintf(d->role, sizeof d->role, "%s", o->string);
        if (cJSON_IsNumber(o)) {
            d->coil = o->valueint;
        } else if (cJSON_IsObject(o)) {
            d->coil = (int)num(x, o, "coil", 0, 1);
            d->inverted = flag(o, "inverted");
        } else {
            fail(x, "coil '%s' must be a number or object", o->string);
        }
    }
    for (int i = 0; i < c->fw.n_ai; i++)
        if (c->fw.ai[i].channel < c->fw.first_channel || c->fw.ai[i].channel > c->fw.first_channel + 3)
            fail(x, "analog input '%s': channel out of range", c->fw.ai[i].role);
    for (int i = 0; i < c->fw.n_di; i++)
        if (c->fw.di[i].channel < c->fw.first_channel || c->fw.di[i].channel > c->fw.first_channel + 5)
            fail(x, "digital input '%s': channel out of range", c->fw.di[i].role);

    const cJSON *p = cJSON_GetObjectItemCaseSensitive(f, "valve_pulse_ms");
    c->fw.pulse_min_ms = 40;
    c->fw.pulse_max_ms = 60;
    if (cJSON_IsArray(p) && cJSON_GetArraySize(p) == 2) {
        c->fw.pulse_min_ms = cJSON_GetArrayItem(p, 0)->valueint;
        c->fw.pulse_max_ms = cJSON_GetArrayItem(p, 1)->valueint;
    }
}

static void parse_coriolis(struct ctx *x, const cJSON *root, struct site_config *c)
{
    const cJSON *co = obj(x, root, "coriolis", 0), *o;
    if (!co)
        return;
    const cJSON *gw = obj(x, co, "gateway", 1);
    if (gw) {
        str(x, gw, "host", c->cor.host, sizeof c->cor.host, NULL);
        c->cor.port = (int)num(x, gw, "port", 8899, 0);
    }
    c->cor.timeout_ms = (int)num(x, co, "timeout_ms", 600, 0);   /* replies take up to ~420 ms */
    cJSON_ArrayForEach(o, obj(x, co, "meters", 1)) {
        if (is_meta(o))
            continue;
        if (c->cor.n == CFG_MAX_METER) { fail(x, "too many meters"); return; }
        struct cfg_meter *d = &c->cor.m[c->cor.n++];
        snprintf(d->name, sizeof d->name, "%s", o->string);
        d->unit = (int)num(x, o, "unit", 0, 1);
        str(x, o, "role", d->role, sizeof d->role, NULL);
    }
}

static int output_index(const struct site_config *c, const char *name)
{
    for (int i = 0; i < c->n_out; i++)
        if (strcmp(c->out[i].name, name) == 0)
            return i;
    return -1;
}

static int heater_by_name(const char *name)
{
    for (int i = 0; i < HTR_N; i++)
        if (strcmp(heater_name(i), name) == 0)
            return i;
    return -1;
}

static void parse_heaters(struct ctx *x, const cJSON *root, struct site_config *c)
{
    const cJSON *h = obj(x, root, "heaters", 1);
    if (!h)
        return;
    const cJSON *els = obj(x, h, "elements", 1);
    for (int i = 0; i < HTR_N; i++) {
        const cJSON *e = obj(x, els, heater_name(i), 1);
        if (!e)
            return;
        char out[8];
        str(x, e, "output", out, sizeof out, NULL);
        c->heat.h[i].output = output_index(c, out);
        if (c->heat.h[i].output < 0)
            fail(x, "heater %s: unknown output '%s'", heater_name(i), out);
        c->heat.h[i].watts = num(x, e, "watts", 5500, 0);
    }
    c->heat.pwm_cycle_ms = (int)num(x, h, "pwm_cycle_ms", 1000, 0);
    c->heat.budget_w = num(x, h, "budget_watts", 11000, 0);
    c->heat.window_s = num(x, h, "budget_window_s", 60, 0);
    if (c->heat.pwm_cycle_ms < 100 || c->heat.pwm_cycle_ms % 10 != 0)
        fail(x, "pwm_cycle_ms must be a multiple of 10, at least 100");
    if (c->heat.window_s < 1 || c->heat.window_s > 600)
        fail(x, "budget_window_s must be 1-600");

    const cJSON *pr = cJSON_GetObjectItemCaseSensitive(h, "priority");
    if (!cJSON_IsArray(pr) || cJSON_GetArraySize(pr) != HTR_N) {
        fail(x, "heaters.priority must list all %d heaters", HTR_N);
        return;
    }
    int seen = 0;
    for (int i = 0; i < HTR_N; i++) {
        const cJSON *p = cJSON_GetArrayItem(pr, i);
        int id = cJSON_IsString(p) ? heater_by_name(p->valuestring) : -1;
        if (id < 0 || (seen & (1 << id))) {
            fail(x, "heaters.priority: bad or repeated entry");
            return;
        }
        seen |= 1 << id;
        c->heat.priority[i] = id;
    }
}

static void parse_interlocks(struct ctx *x, const cJSON *root, struct site_config *c)
{
    const cJSON *o = obj(x, root, "interlocks", 1);
    struct cfg_interlocks *il = &c->il;
    il->rims_min_flow_gpm = num(x, o, "rims_min_flow_gpm", 0.5, 0);
    il->rims_min_flow_hold_s = num(x, o, "rims_min_flow_hold_s", 2, 0);
    il->rims_outlet_max_f = num(x, o, "rims_outlet_max_f", 200, 0);
    il->hlt_max_f = num(x, o, "hlt_max_f", 200, 0);
    il->still_cutoff_f = num(x, o, "still_cutoff_f", 200, 0);
    il->sensor_stale_s = num(x, o, "sensor_stale_s", 5, 0);
    il->still_sensor_stale_s = num(x, o, "still_sensor_stale_s", 30, 0);
    il->heartbeat_timeout_s = num(x, o, "brewd_heartbeat_timeout_s", 5, 0);
    il->hlt_fill_max_min = num(x, o, "hlt_fill_max_min", 10, 0);
    il->chill_water_max_min = num(x, o, "chill_water_max_min", 90, 0);
}

int config_parse(const char *json, struct site_config *c, char *err, size_t errlen)
{
    struct ctx x = { err, errlen, 0 };
    memset(c, 0, sizeof *c);

    cJSON *root = cJSON_Parse(json);
    if (!root) {
        snprintf(err, errlen, "JSON syntax error near: %.40s", cJSON_GetErrorPtr() ? cJSON_GetErrorPtr() : "?");
        return -1;
    }
    str(&x, root, "site", c->site, sizeof c->site, NULL);
    parse_outputs(&x, root, c);
    parse_therm(&x, root, c);
    parse_pulse(&x, root, c);
    parse_freewave(&x, root, c);
    parse_coriolis(&x, root, c);
    parse_heaters(&x, root, c);
    parse_interlocks(&x, root, c);
    cJSON_Delete(root);
    return x.failed ? -1 : 0;
}

int config_load(const char *path, struct site_config *c, char *err, size_t errlen)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        snprintf(err, errlen, "cannot open %s", path);
        return -1;
    }
    char *buf = NULL;
    size_t len = 0, cap = 0;
    for (;;) {
        if (cap - len < 4096) {
            cap = cap ? cap * 2 : 16384;
            if (cap > (1u << 20)) {
                free(buf);
                fclose(f);
                snprintf(err, errlen, "%s is too large", path);
                return -1;
            }
            char *nb = realloc(buf, cap);
            if (!nb) {
                free(buf);
                fclose(f);
                snprintf(err, errlen, "out of memory");
                return -1;
            }
            buf = nb;
        }
        size_t n = fread(buf + len, 1, cap - len - 1, f);
        len += n;
        if (n == 0)
            break;
    }
    fclose(f);
    buf[len] = '\0';
    int r = config_parse(buf, c, err, errlen);
    free(buf);
    return r;
}

#define BY_ROLE(fn, arr, count)                                    \
    int fn(const struct site_config *c, const char *role)          \
    {                                                              \
        for (int i = 0; i < c->count; i++)                         \
            if (strcmp(c->arr[i].role, role) == 0)                 \
                return i;                                          \
        return -1;                                                 \
    }

BY_ROLE(cfg_therm_by_role, therm.ch, therm.n)
BY_ROLE(cfg_coil_by_role, fw.coil, fw.n_coil)
BY_ROLE(cfg_di_by_role, fw.di, fw.n_di)
BY_ROLE(cfg_ai_by_role, fw.ai, fw.n_ai)
BY_ROLE(cfg_meter_by_role, cor.m, cor.n)
BY_ROLE(cfg_pulse_by_role, pulse.ch, pulse.n)

const char *heater_name(int id)
{
    static const char *names[HTR_N] = { "hlt", "kettle", "rims" };
    return id >= 0 && id < HTR_N ? names[id] : "?";
}
