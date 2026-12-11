/* Simulated brewery (ARCHITECTURE 8): a plant model that fills the same io_image the bus threads
 * fill, from the same commands (heater power, coils). Process time runs `time_scale` times faster
 * than real time; reading timestamps stay in real time so staleness checks behave as on hardware.
 *
 * Model (deliberately simple, tuned for plausible brew-day behaviour, not accuracy):
 *   HLT, MLT, kettle: well-mixed volumes; element power heats, losses pull toward ambient,
 *   nothing exceeds boiling. Mash pump recirculates MLT -> RIMS tube -> MLT through MMI1;
 *   kettle pump recirculates through MMI2. HLT fill adds mains water; HLT pump moves HLT -> MLT
 *   and is counted by pulse input P3. Motorised valves travel over valve_full_travel_s.
 * Faults: {"type":"sim","fault":"<target>","mode":"open|short|stale|value|dead|lost","value":x}
 *   target = thermistor role (e.g. rims_outlet_temp), "mash_meter", "kettle_meter", "freewave",
 *   "msp430", "<heater>_element" (no heat) or "estop" (all elements dead); {"type":"sim","clear":true}. */
#include "bclock.h"
#include "cJSON.h"
#include "io.h"
#include "log.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define STEP_MS 100
#define GAL_KG 3.785
#define C_WATER 4186.0
#define AMBIENT_F 68.0
#define MAINS_F 55.0
#define BOIL_F 212.0

enum fault_mode { F_NONE, F_OPEN, F_SHORT, F_STALE, F_VALUE, F_DEAD, F_LOST };

#define MAX_FAULTS 16
static struct fault { char target[CFG_NAME]; enum fault_mode mode; double value; } faults[MAX_FAULTS];
static int n_faults;
static pthread_mutex_t fault_lock = PTHREAD_MUTEX_INITIALIZER;

static enum fault_mode fault_for(const char *target, double *value)
{
    enum fault_mode m = F_NONE;
    pthread_mutex_lock(&fault_lock);
    for (int i = 0; i < n_faults; i++)
        if (strcmp(faults[i].target, target) == 0) {
            m = faults[i].mode;
            if (value)
                *value = faults[i].value;
        }
    pthread_mutex_unlock(&fault_lock);
    return m;
}

int sim_command(const cJSON *msg, char *err, unsigned errlen)
{
    if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(msg, "clear"))) {
        pthread_mutex_lock(&fault_lock);
        n_faults = 0;
        pthread_mutex_unlock(&fault_lock);
        log_info("sim: faults cleared");
        return 0;
    }
    const cJSON *t = cJSON_GetObjectItemCaseSensitive(msg, "fault");
    const cJSON *m = cJSON_GetObjectItemCaseSensitive(msg, "mode");
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(msg, "value");
    if (!cJSON_IsString(t) || strlen(t->valuestring) >= CFG_NAME) {
        snprintf(err, errlen, "sim: need \"fault\"");
        return -1;
    }
    static const char *names[] = { "none", "open", "short", "stale", "value", "dead", "lost" };
    enum fault_mode mode = F_NONE;
    for (int i = 0; i < 7; i++)
        if (cJSON_IsString(m) && strcmp(m->valuestring, names[i]) == 0)
            mode = (enum fault_mode)i;
    if (!cJSON_IsString(m) || (mode == F_NONE && strcmp(m->valuestring, "none") != 0)) {
        snprintf(err, errlen, "sim: bad mode");
        return -1;
    }
    pthread_mutex_lock(&fault_lock);
    int i;
    for (i = 0; i < n_faults && strcmp(faults[i].target, t->valuestring) != 0; i++)
        ;
    if (i == MAX_FAULTS) {
        pthread_mutex_unlock(&fault_lock);
        snprintf(err, errlen, "sim: too many faults");
        return -1;
    }
    if (i == n_faults)
        n_faults++;
    strcpy(faults[i].target, t->valuestring);
    faults[i].mode = mode;
    faults[i].value = cJSON_IsNumber(v) ? v->valuedouble : 0;
    pthread_mutex_unlock(&fault_lock);
    log_info("sim: fault %s = %s", t->valuestring, names[mode]);
    return 0;
}

struct vessel {
    double gal, f;
};

static void heat(struct vessel *v, double watts, double dt_s)
{
    if (v->gal < 0.05)
        return;
    double kg = v->gal * GAL_KG;
    v->f += watts * dt_s / (kg * C_WATER) * 9.0 / 5.0;
    /* Losses: about 1 F/min at 160 F for 10 gal, more when smaller. */
    v->f -= (v->f - AMBIENT_F) * 0.0002 * dt_s * (10.0 / (v->gal + 2.0));
    if (v->f > BOIL_F)
        v->f = BOIL_F;
}

static void mix(struct vessel *dst, double gal, double f)
{
    if (gal <= 0)
        return;
    double total = dst->gal + gal;
    dst->f = (dst->f * dst->gal + f * gal) / total;
    dst->gal = total;
}

static int coil(const struct site_config *c, const int *want, const char *role)
{
    int i = cfg_coil_by_role(c, role);
    return i >= 0 && want[i];
}

static void set_reading(struct io_reading *r, double v, int64_t t, int ok)
{
    r->valid = ok;
    if (ok) {
        r->v = v;
        r->t_ms = t;
    }
}

void *sim_thread(void *arg)
{
    struct bus_ctx *bx = arg;
    const struct site_config *c = bx->cfg;
    struct io_image *img = bx->img;

    struct vessel hlt = { 0, MAINS_F }, mlt = { 0, AMBIENT_F }, kettle = { 0, AMBIENT_F };
    double rims_out_f = AMBIENT_F, mlt_valve = 0, vorlauf_valve = 0;
    double vol_mmi1 = 0, vol_mmi2 = 0, pulses_p3 = 0;
    const double travel_s = 10.0;

    int t_hlt = cfg_therm_by_role(c, "hlt_temp"), t_mlt = cfg_therm_by_role(c, "mlt_temp");
    int t_rin = cfg_therm_by_role(c, "rims_inlet_temp"), t_rout = cfg_therm_by_role(c, "rims_outlet_temp");
    int m_mash = cfg_meter_by_role(c, "mash"), m_kettle = cfg_meter_by_role(c, "kettle");
    int p_hlt = cfg_pulse_by_role(c, "hlt_outlet_flow");

    log_info("sim: plant model running at x%g", bx->time_scale);
    int64_t prev = bclock_mono_ms();

    while (!atomic_load(bx->stop)) {
        struct timespec ts = { 0, STEP_MS * 1000000L };
        nanosleep(&ts, NULL);
        int64_t now = bclock_mono_ms();
        double dt = (double)(now - prev) / 1000.0 * bx->time_scale;
        prev = now;

        int want[CFG_MAX_COIL];
        double duty[HTR_N];
        int still_mode;
        pthread_mutex_lock(&img->lock);
        memcpy(want, img->coil_want, sizeof want);
        memcpy(duty, img->heater_applied, sizeof duty);
        still_mode = img->still_mode;
        pthread_mutex_unlock(&img->lock);

        int estop = fault_for("estop", NULL) == F_DEAD;
        double w[HTR_N];
        for (int h = 0; h < HTR_N; h++) {
            char name[CFG_NAME];
            snprintf(name, sizeof name, "%s_element", heater_name(h));
            int dead = estop || fault_for(name, NULL) == F_DEAD;
            w[h] = dead ? 0 : duty[h] * c->heat.h[h].watts;
        }

        /* Water movements (gal over this step) */
        double fill = coil(c, want, "hlt_fill_valve") ? 3.0 * dt / 60 : 0;
        mix(&hlt, fill, MAINS_F);
        if (hlt.gal > 20)
            hlt.gal = 20;
        double hlt_out = coil(c, want, "hlt_pump") && hlt.gal > 0.2 ? 1.5 * dt / 60 : 0;
        if (hlt_out > hlt.gal)
            hlt_out = hlt.gal;
        hlt.gal -= hlt_out;
        mix(&mlt, hlt_out, hlt.f);
        pulses_p3 += hlt_out * (p_hlt >= 0 ? c->pulse.ch[p_hlt].pulses_per_gal : 0);

        /* Motorised valves: enable + direction */
        if (coil(c, want, "mlt_fill_valve_enable"))
            mlt_valve += (coil(c, want, "mlt_fill_valve_direction") ? 1 : -1) * dt / travel_s;
        if (coil(c, want, "vorlauf_valve_enable"))
            vorlauf_valve += (coil(c, want, "vorlauf_valve_direction") ? 1 : -1) * dt / travel_s;
        mlt_valve = fmin(1, fmax(0, mlt_valve));
        vorlauf_valve = fmin(1, fmax(0, vorlauf_valve));

        /* Mash recirculation through MMI1 and the RIMS tube */
        double mash_gpm = coil(c, want, "mash_pump") && mlt.gal > 1 ? 1.2 : 0;
        double kg_s = mash_gpm * GAL_KG / 60;
        if (!still_mode && kg_s > 0) {
            rims_out_f = mlt.f + w[HTR_RIMS] / (kg_s * C_WATER) * 9.0 / 5.0;
            double moved = mash_gpm * dt / 60;
            mlt.f += (rims_out_f - mlt.f) * fmin(1, moved / fmax(mlt.gal, 0.1));
        } else if (!still_mode) {
            rims_out_f += w[HTR_RIMS] * dt / (0.3 * C_WATER) * 9.0 / 5.0;   /* stagnant tube: fast */
            rims_out_f -= (rims_out_f - mlt.f) * 0.01 * dt;
        }
        vol_mmi1 += mash_gpm * dt / 60;
        heat(&mlt, 0, dt);

        double kettle_gpm = coil(c, want, "kettle_pump") && kettle.gal > 1 ? 2.0 : 0;
        vol_mmi2 += kettle_gpm * dt / 60;
        if (coil(c, want, "kettle_fill_valve_open") && mash_gpm > 0) {
            double moved = fmin(mash_gpm * dt / 60, mlt.gal);
            mlt.gal -= moved;
            mix(&kettle, moved, mlt.f);
        }
        heat(&hlt, w[HTR_HLT], dt);
        heat(&kettle, w[HTR_KETTLE], dt);
        if (coil(c, want, "chill_water_valve") && kettle_gpm > 0)
            kettle.f -= (kettle.f - MAINS_F) * 0.004 * dt;

        /* Publish */
        double fv;
        pthread_mutex_lock(&img->lock);
        for (int i = 0; i < c->therm.n; i++) {
            double f = AMBIENT_F;
            if (i == t_hlt) f = hlt.f;
            else if (i == t_mlt || i == t_rin) f = mlt.f;
            else if (i == t_rout) f = rims_out_f;
            enum fault_mode fm = fault_for(c->therm.ch[i].role, &fv);
            if (fm == F_STALE)
                continue;                                   /* keep the old timestamp */
            if (fm == F_VALUE)
                f = fv;
            int ok = fm != F_OPEN && fm != F_SHORT;
            strcpy(img->temp_fault[i], fm == F_OPEN ? "open" : fm == F_SHORT ? "short" : "");
            img->raw_f[i] = f;
            set_reading(&img->temp_f[i], f + c->therm.ch[i].offset_f, now, ok);
        }

        if (fault_for("msp430", NULL) != F_LOST) {
            if (p_hlt >= 0)
                img->pulse_count[p_hlt] = (uint32_t)pulses_p3;
            img->pulse_t_ms = now;
            img->pulse_valid = 1;
        } else {
            img->pulse_valid = 0;
        }

        struct { int idx; const char *name; double gpm, f, vol; } mt[2] = {
            { m_mash, "mash_meter", mash_gpm, mlt.f, vol_mmi1 },
            { m_kettle, "kettle_meter", kettle_gpm, kettle.f, vol_mmi2 },
        };
        for (int k = 0; k < 2; k++) {
            if (mt[k].idx < 0)
                continue;
            struct io_meter *im = &img->meter[mt[k].idx];
            enum fault_mode fm = fault_for(mt[k].name, &fv);
            if (fm == F_STALE)
                continue;
            im->ok = fm != F_LOST;
            im->polls++;
            if (fm == F_LOST) {                 /* as the real bus: last values age out */
                im->errors++;
                continue;
            }
            set_reading(&im->flow_gpm, fm == F_VALUE ? fv : mt[k].gpm, now, 1);
            set_reading(&im->temp_f, mt[k].f, now, 1);
            set_reading(&im->density, 1.0 - (mt[k].f - 60) * 0.00012, now, 1);
            set_reading(&im->volume, mt[k].vol, now, 1);
        }

        int fw_up = fault_for("freewave", NULL) != F_LOST;
        img->fw_ok = fw_up;
        if (fw_up) {
            for (int i = 0; i < c->fw.n_ai; i++) {
                const struct cfg_ai *a = &c->fw.ai[i];
                double v = strcmp(a->role, "mlt_level") == 0 ? 0.5 + mlt.gal * 1.2 : AMBIENT_F;
                img->ai_ma[i] = 4 + 16 * (v - a->min) / (a->max - a->min);
                set_reading(&img->ai[i], v, now, 1);
            }
            for (int i = 0; i < c->fw.n_di; i++) {
                const char *r = c->fw.di[i].role;
                double v = 0;
                if (strcmp(r, "hlt_full_float") == 0) v = hlt.gal >= 15;
                else if (strcmp(r, "mlt_fill_valve_open") == 0) v = mlt_valve >= 1;
                else if (strcmp(r, "mlt_fill_valve_closed") == 0) v = mlt_valve <= 0;
                else if (strcmp(r, "vorlauf_valve_open") == 0) v = vorlauf_valve >= 1;
                else if (strcmp(r, "vorlauf_valve_closed") == 0) v = vorlauf_valve <= 0;
                set_reading(&img->di[i], v, now, 1);
            }
            for (int i = 0; i < c->fw.n_coil; i++) {
                img->coil_actual[i] = want[i];
                img->coil_known[i] = 1;
                img->coil_pulse_ms[i] = 0;
            }
        } else {
            for (int i = 0; i < c->fw.n_coil; i++)
                img->coil_known[i] = 0;
        }
        pthread_mutex_unlock(&img->lock);
    }
    return NULL;
}
