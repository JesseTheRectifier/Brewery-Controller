/* brew-iod - I/O and safety daemon (ARCHITECTURE 3, 4).
 *
 * Threads: one per bus (I2C, FreeWave, Coriolis) or the simulator, filling struct io_image.
 * Main thread: control socket for brewd, interlocks every 100 ms, heater PWM every 10 ms under
 * the supply budget, snapshots every second, hardware watchdog. */
#include "bclock.h"
#include "config.h"
#include "guard.h"
#include "interlocks.h"
#include "io.h"
#include "ipc.h"
#include "linebuf.h"
#include "log.h"
#include "power.h"

#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <linux/watchdog.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define PWM_TICK_MS 10
#define IL_TICK_MS 100
#define WATCHDOG_TIMEOUT_S 15

static volatile sig_atomic_t stop_requested;

static void on_signal(int sig)
{
    (void)sig;
    stop_requested = 1;
}

struct opts {
    const char *socket_path, *config_path, *watchdog_path;
    int sim, read_only, outputs_off, verbose;
    int bus_i2c, bus_fw, bus_cor;
    double time_scale;
};

struct client {
    int fd;
    struct linebuf rx;
    int64_t last_heartbeat;
};

struct iod {
    struct opts o;
    struct site_config cfg;
    struct io_image img;
    atomic_int stop;
    struct bus_ctx bus;
    pthread_t threads[3];
    int n_threads;

    int listen_fd;
    struct client c;
    int heartbeat_ok;
    unsigned long snap_seq;

    /* requests from brewd */
    double duty[HTR_N];
    int valve_req[VLV_N];
    int64_t valve_since[VLV_N];
    int valve_coil[VLV_N];
    int still_mode;
    struct il_sample still_temp;

    /* safety */
    struct il_state ils;
    struct il_result ilr;
    uint32_t prev_heater_block[HTR_N], prev_valve_block[VLV_N];
    int s9_tripped;

    /* heater PWM */
    struct pwr_slot slot[HTR_N];
    struct pwr_avg avg;
    int64_t cycle_start;
    int gpio_fd[CFG_MAX_OUT];
    int gpio_level[CFG_MAX_OUT];

    /* roles */
    int th_hlt, th_rims_out, m_mash, m_kettle, di_hlt_full;

    int wd_fd;
};

static struct iod S;   /* large (linebuf, image): static, not on the stack */

static void usage(FILE *f)
{
    fprintf(f,
        "usage: brew-iod [options]\n"
        "  --config PATH       site configuration (default /etc/brewery/site.json)\n"
        "  --sim               simulated plant instead of hardware\n"
        "  --time-scale X      simulation speed-up (with --sim), default 1\n"
        "  --read-only         read inputs only, never drive outputs (bring-up beside Node-RED)\n"
        "  --buses LIST        hardware buses to run: i2c,freewave,coriolis (default all)\n"
        "  --socket PATH       control socket (default " IPC_DEFAULT_SOCKET ")\n"
        "  --watchdog PATH     pet a hardware watchdog (e.g. /dev/watchdog, %d s timeout)\n"
        "  --outputs-off       drive every output off and exit (used by brewery-mode)\n"
        "  -v, --verbose       debug logging\n", WATCHDOG_TIMEOUT_S);
}

static int parse_opts(int argc, char **argv, struct opts *o)
{
    static const struct option longopts[] = {
        { "config", required_argument, NULL, 'c' },
        { "sim", no_argument, NULL, 's' },
        { "time-scale", required_argument, NULL, 't' },
        { "read-only", no_argument, NULL, 'r' },
        { "buses", required_argument, NULL, 'b' },
        { "socket", required_argument, NULL, 'S' },
        { "watchdog", required_argument, NULL, 'w' },
        { "outputs-off", no_argument, NULL, 'o' },
        { "verbose", no_argument, NULL, 'v' },
        { "help", no_argument, NULL, 'h' },
        { NULL, 0, NULL, 0 },
    };
    memset(o, 0, sizeof *o);
    o->socket_path = IPC_DEFAULT_SOCKET;
    o->config_path = "/etc/brewery/site.json";
    o->time_scale = 1.0;
    o->bus_i2c = o->bus_fw = o->bus_cor = 1;

    int c;
    while ((c = getopt_long(argc, argv, "vh", longopts, NULL)) != -1) {
        switch (c) {
        case 'c': o->config_path = optarg; break;
        case 's': o->sim = 1; break;
        case 't': o->time_scale = atof(optarg); break;
        case 'r': o->read_only = 1; break;
        case 'b':
            o->bus_i2c = strstr(optarg, "i2c") != NULL;
            o->bus_fw = strstr(optarg, "freewave") != NULL;
            o->bus_cor = strstr(optarg, "coriolis") != NULL;
            break;
        case 'S': o->socket_path = optarg; break;
        case 'w': o->watchdog_path = optarg; break;
        case 'o': o->outputs_off = 1; break;
        case 'v': o->verbose = 1; break;
        case 'h': usage(stdout); exit(0);
        default: usage(stderr); return -1;
        }
    }
    if (optind < argc || o->time_scale <= 0 || (o->time_scale != 1.0 && !o->sim)) {
        usage(stderr);
        return -1;
    }
    return 0;
}

/* ---------- messages to brewd ---------- */

static void drop_client(const char *why)
{
    if (S.c.fd < 0)
        return;
    log_info("brewd disconnected (%s)", why);
    close(S.c.fd);
    S.c.fd = -1;
}

static void send_or_drop(cJSON *msg)
{
    if (S.c.fd >= 0 && ipc_send(S.c.fd, msg) < 0)
        drop_client("send failed");
    cJSON_Delete(msg);
}

static void send_event(const char *event, const char *target, uint32_t reasons, const char *detail)
{
    char buf[48];
    cJSON *m = cJSON_CreateObject();
    cJSON_AddStringToObject(m, "type", "event");
    cJSON_AddStringToObject(m, "event", event);
    if (target)
        cJSON_AddStringToObject(m, "target", target);
    if (reasons)
        cJSON_AddStringToObject(m, "reasons", il_describe(reasons, buf, sizeof buf));
    if (detail)
        cJSON_AddStringToObject(m, "detail", detail);
    send_or_drop(m);
}

static void send_hello(void)
{
    cJSON *m = cJSON_CreateObject();
    cJSON_AddStringToObject(m, "type", "hello");
    cJSON_AddNumberToObject(m, "proto", IPC_PROTO);
    cJSON_AddStringToObject(m, "role", "brew-iod");
    cJSON_AddStringToObject(m, "mode", S.o.sim ? "sim" : "hw");
    cJSON_AddBoolToObject(m, "read_only", S.o.read_only);
    cJSON_AddNumberToObject(m, "time_scale", bclock_scale());
    cJSON_AddStringToObject(m, "site", S.cfg.site);
    send_or_drop(m);
}

/* A reading is reported only while valid and fresh; after a bus error the
 * last value is kept (so the interlocks' staleness check rides out a dropped
 * poll) but must not be shown as current once it is older than sensor_stale_s. */
static void add_reading(cJSON *o, const char *key, const struct io_reading *r)
{
    int64_t age = bclock_mono_ms() - r->t_ms;
    if (r->valid && isfinite(r->v) && age <= (int64_t)(S.cfg.il.sensor_stale_s * 1000))
        cJSON_AddNumberToObject(o, key, r->v);
    else
        cJSON_AddNullToObject(o, key);
}

static void send_snapshot(void)
{
    const struct site_config *c = &S.cfg;
    static struct io_image im;            /* copy, so the lock is held briefly */
    pthread_mutex_lock(&S.img.lock);
    memcpy((char *)&im + sizeof im.lock, (char *)&S.img + sizeof S.img.lock, sizeof im - sizeof im.lock);
    pthread_mutex_unlock(&S.img.lock);

    char buf[48];
    cJSON *m = cJSON_CreateObject();
    cJSON_AddStringToObject(m, "type", "snapshot");
    cJSON_AddNumberToObject(m, "seq", (double)++S.snap_seq);
    cJSON_AddNumberToObject(m, "t_ms", (double)bclock_now_ms());
    cJSON_AddBoolToObject(m, "heartbeat_ok", S.heartbeat_ok);
    cJSON_AddBoolToObject(m, "still_mode", S.still_mode);

    cJSON *temps = cJSON_AddObjectToObject(m, "temps");
    for (int i = 0; i < c->therm.n; i++) {
        cJSON *t = cJSON_AddObjectToObject(temps, c->therm.ch[i].name);
        cJSON_AddStringToObject(t, "role", c->therm.ch[i].role);
        add_reading(t, "f", &im.temp_f[i]);
        cJSON_AddStringToObject(t, "fault", im.temp_fault[i]);
        if (!S.o.sim)
            cJSON_AddNumberToObject(t, "ohms", round(im.ohms[i]));
    }

    cJSON *pul = cJSON_AddObjectToObject(m, "pulses");
    cJSON_AddBoolToObject(pul, "ok", im.pulse_valid);
    cJSON_AddNumberToObject(pul, "msp_resets", im.msp_resets);
    for (int i = 0; i < c->pulse.n; i++) {
        cJSON *p = cJSON_AddObjectToObject(pul, c->pulse.ch[i].name);
        cJSON_AddStringToObject(p, "role", c->pulse.ch[i].role);
        cJSON_AddNumberToObject(p, "count", im.pulse_count[i]);
    }

    cJSON *fw = cJSON_AddObjectToObject(m, "freewave");
    cJSON_AddBoolToObject(fw, "ok", im.fw_ok);
    cJSON_AddNumberToObject(fw, "cycle_ms", im.fw_cycle_ms);
    cJSON *ai = cJSON_AddObjectToObject(fw, "ai");
    for (int i = 0; i < c->fw.n_ai; i++) {
        cJSON *a = cJSON_AddObjectToObject(ai, c->fw.ai[i].role);
        add_reading(a, "v", &im.ai[i]);
        cJSON_AddNumberToObject(a, "ma", im.ai_ma[i]);
    }
    cJSON *di = cJSON_AddObjectToObject(fw, "di");
    for (int i = 0; i < c->fw.n_di; i++) {
        if (im.di[i].valid)
            cJSON_AddBoolToObject(di, c->fw.di[i].role, im.di[i].v != 0);
        else
            cJSON_AddNullToObject(di, c->fw.di[i].role);
    }
    cJSON *coils = cJSON_AddObjectToObject(fw, "coils");
    for (int i = 0; i < c->fw.n_coil; i++) {
        cJSON *k = cJSON_AddObjectToObject(coils, c->fw.coil[i].role);
        cJSON_AddBoolToObject(k, "want", im.coil_want[i]);
        if (im.coil_known[i])
            cJSON_AddBoolToObject(k, "actual", im.coil_actual[i]);
        else
            cJSON_AddNullToObject(k, "actual");
    }

    cJSON *meters = cJSON_AddObjectToObject(m, "meters");
    for (int i = 0; i < c->cor.n; i++) {
        cJSON *mm = cJSON_AddObjectToObject(meters, c->cor.m[i].name);
        cJSON_AddStringToObject(mm, "role", c->cor.m[i].role);
        cJSON_AddBoolToObject(mm, "ok", im.meter[i].ok);
        add_reading(mm, "density", &im.meter[i].density);
        add_reading(mm, "temp_f", &im.meter[i].temp_f);
        add_reading(mm, "flow_gpm", &im.meter[i].flow_gpm);
        add_reading(mm, "volume", &im.meter[i].volume);
        cJSON_AddNumberToObject(mm, "status", im.meter[i].status);
        cJSON_AddNumberToObject(mm, "polls", im.meter[i].polls);
        cJSON_AddNumberToObject(mm, "errors", im.meter[i].errors);
    }

    cJSON *heaters = cJSON_AddObjectToObject(m, "heaters");
    for (int h = 0; h < HTR_N; h++) {
        cJSON *o = cJSON_AddObjectToObject(heaters, heater_name(h));
        cJSON_AddNumberToObject(o, "request", S.duty[h]);
        cJSON_AddNumberToObject(o, "granted", S.slot[h].dur_ms / (double)c->heat.pwm_cycle_ms);
        cJSON_AddBoolToObject(o, "limited", S.slot[h].limited);
        cJSON_AddStringToObject(o, "block", il_describe(S.ilr.heater_block[h], buf, sizeof buf));
    }
    cJSON *valves = cJSON_AddObjectToObject(m, "valves");
    static const char *vnames[VLV_N] = { "hlt_fill_valve", "chill_water_valve" };
    for (int v = 0; v < VLV_N; v++) {
        cJSON *o = cJSON_AddObjectToObject(valves, vnames[v]);
        cJSON_AddBoolToObject(o, "open", S.valve_req[v]);
        cJSON_AddStringToObject(o, "block", il_describe(S.ilr.valve_block[v], buf, sizeof buf));
    }
    cJSON *pw = cJSON_AddObjectToObject(m, "power");
    cJSON_AddNumberToObject(pw, "avg_w", round(pwr_avg_watts(&S.avg)));
    cJSON_AddNumberToObject(pw, "budget_w", c->heat.budget_w);
    cJSON_AddBoolToObject(pw, "s9_tripped", S.s9_tripped);

    send_or_drop(m);
}

/* ---------- outputs ---------- */

static void set_gpio(int out, int on)
{
    if (out < 0 || S.gpio_level[out] == on)
        return;
    S.gpio_level[out] = on;
    if (S.gpio_fd[out] >= 0 && gpio_write(S.gpio_fd[out], on) < 0)
        log_err("%s: gpio write failed: %s", S.cfg.out[out].name, strerror(errno));
}

static void set_coil_want(int coil, int on)
{
    if (coil < 0)
        return;
    pthread_mutex_lock(&S.img.lock);
    S.img.coil_want[coil] = on;
    pthread_mutex_unlock(&S.img.lock);
}

static void heaters_all_off(void)
{
    for (int h = 0; h < HTR_N; h++) {
        S.duty[h] = 0;
        S.slot[h].dur_ms = 0;
        set_gpio(S.cfg.heat.h[h].output, 0);
    }
}

/* ---------- requests from brewd ---------- */

static int coil_index(const char *role)
{
    return cfg_coil_by_role(&S.cfg, role);
}

static void refuse(const char *target, uint32_t reasons, const char *detail)
{
    log_warn("refused %s: %s", target, detail);
    send_event("refused", target, reasons, detail);
}

static void handle_request(const cJSON *m)
{
    const cJSON *heater = cJSON_GetObjectItemCaseSensitive(m, "heater");
    const cJSON *coil = cJSON_GetObjectItemCaseSensitive(m, "coil");
    const cJSON *still = cJSON_GetObjectItemCaseSensitive(m, "still_mode");

    if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(m, "all_off"))) {
        heaters_all_off();
        for (int v = 0; v < VLV_N; v++)
            S.valve_req[v] = 0;
        pthread_mutex_lock(&S.img.lock);
        for (int i = 0; i < S.cfg.fw.n_coil; i++)
            S.img.coil_want[i] = S.cfg.fw.coil[i].inverted;
        pthread_mutex_unlock(&S.img.lock);
        log_info("all outputs off (brewd request)");
        return;
    }
    if (S.o.read_only) {
        refuse("request", 0, "read-only mode");
        return;
    }

    if (cJSON_IsString(heater)) {
        int h;
        for (h = 0; h < HTR_N && strcmp(heater_name(h), heater->valuestring) != 0; h++)
            ;
        const cJSON *d = cJSON_GetObjectItemCaseSensitive(m, "duty");
        if (h == HTR_N || !cJSON_IsNumber(d) || d->valuedouble < 0 || d->valuedouble > 1) {
            refuse(heater->valuestring, 0, "bad heater request");
            return;
        }
        if (d->valuedouble > 0 && S.ilr.heater_block[h]) {
            refuse(heater_name(h), S.ilr.heater_block[h], "interlock active");
            return;
        }
        S.duty[h] = d->valuedouble;
        return;
    }

    if (cJSON_IsString(coil)) {
        int k = coil_index(coil->valuestring);
        if (k < 0) {
            refuse(coil->valuestring, 0, "unknown coil");
            return;
        }
        const cJSON *pulse = cJSON_GetObjectItemCaseSensitive(m, "pulse_ms");
        if (cJSON_IsNumber(pulse)) {
            int ms = pulse->valueint;
            if (ms < S.cfg.fw.pulse_min_ms) ms = S.cfg.fw.pulse_min_ms;
            if (ms > S.cfg.fw.pulse_max_ms) ms = S.cfg.fw.pulse_max_ms;
            pthread_mutex_lock(&S.img.lock);
            S.img.coil_pulse_ms[k] = ms;
            pthread_mutex_unlock(&S.img.lock);
            return;
        }
        const cJSON *on = cJSON_GetObjectItemCaseSensitive(m, "on");
        if (!cJSON_IsBool(on)) {
            refuse(coil->valuestring, 0, "need on or pulse_ms");
            return;
        }
        int want = cJSON_IsTrue(on);
        for (int v = 0; v < VLV_N; v++) {
            if (S.valve_coil[v] != k)
                continue;
            if (want && S.ilr.valve_block[v] && S.valve_req[v]) {
                refuse(coil->valuestring, S.ilr.valve_block[v], "interlock active");
                return;
            }
            /* HLT fill: timer from opening. Chill water: every request renews it (S8). */
            if (want && (!S.valve_req[v] || v == VLV_CHILL))
                S.valve_since[v] = bclock_mono_ms();
            S.valve_req[v] = want;
        }
        set_coil_want(k, want);
        return;
    }

    if (cJSON_IsBool(still)) {
        int want = cJSON_IsTrue(still);
        int out3 = S.cfg.heat.h[HTR_RIMS].output;
        if (want != S.still_mode && (S.duty[HTR_RIMS] > 0 || S.gpio_level[out3])) {
            refuse("still_mode", IL_S10, "OUT3 must be off to change mode");
            return;
        }
        S.still_mode = want;
        pthread_mutex_lock(&S.img.lock);
        S.img.still_mode = want;
        pthread_mutex_unlock(&S.img.lock);
        log_info("OUT3 mode: %s", want ? "still" : "RIMS");
        return;
    }
    refuse("request", 0, "unrecognised request");
}

static void handle_line(const char *line)
{
    cJSON *m = cJSON_Parse(line);
    if (!m) {
        log_warn("bad message from brewd: %.80s", line);
        return;
    }
    const char *type = ipc_type(m);
    if (strcmp(type, "heartbeat") == 0) {
        S.c.last_heartbeat = bclock_mono_ms();
    } else if (strcmp(type, "request") == 0) {
        handle_request(m);
    } else if (strcmp(type, "still_temp") == 0) {
        const cJSON *f = cJSON_GetObjectItemCaseSensitive(m, "f");
        S.still_temp.valid = cJSON_IsNumber(f);
        if (S.still_temp.valid) {
            S.still_temp.v = f->valuedouble;
            S.still_temp.t_ms = bclock_mono_ms();
        }
    } else if (strcmp(type, "sim") == 0) {
        char err[80];
        if (!S.o.sim)
            refuse("sim", 0, "not in simulation");
        else if (sim_command(m, err, sizeof err) < 0)
            refuse("sim", 0, err);
    } else if (strcmp(type, "hello") == 0) {
        const cJSON *p = cJSON_GetObjectItemCaseSensitive(m, "proto");
        if (!cJSON_IsNumber(p) || p->valueint != IPC_PROTO) {
            log_err("brewd speaks a different protocol version");
            drop_client("protocol mismatch");
        } else {
            log_info("brewd connected");
        }
    } else {
        log_warn("unknown message type '%s'", type);
    }
    cJSON_Delete(m);
}

static void read_client(void)
{
    for (;;) {
        size_t avail;
        char *p = linebuf_space(&S.c.rx, &avail);
        ssize_t r = read(S.c.fd, p, avail);
        if (r > 0) {
            linebuf_commit(&S.c.rx, (size_t)r);
            char *line;
            while (S.c.fd >= 0 && (line = linebuf_next(&S.c.rx)))
                handle_line(line);
            if (S.c.fd < 0)
                return;
            continue;
        }
        if (r == 0)
            drop_client("closed");
        else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
            drop_client(strerror(errno));
        return;
    }
}

static void accept_client(void)
{
    int fd = ipc_accept(S.listen_fd);
    if (fd < 0)
        return;
    if (S.c.fd >= 0) {
        log_warn("second control connection refused");
        close(fd);
        return;
    }
    S.c.fd = fd;
    S.c.last_heartbeat = 0;
    linebuf_init(&S.c.rx);
    send_hello();
}

/* ---------- safety + PWM ---------- */

static struct il_sample sample(const struct io_reading *r)
{
    struct il_sample s = { r->v, r->valid, r->t_ms };
    return s;
}

static void check_heartbeat(int64_t now)
{
    int ok = S.c.fd >= 0 && S.c.last_heartbeat != 0 &&
             now - S.c.last_heartbeat < (int64_t)(S.cfg.il.heartbeat_timeout_s * 1000);
    if (ok == S.heartbeat_ok)
        return;
    S.heartbeat_ok = ok;
    if (ok)
        log_info("S6 brewd heartbeat ok");
    else
        log_warn("S6 brewd heartbeat lost");
}

static void run_interlocks(int64_t now)
{
    struct il_inputs in;
    memset(&in, 0, sizeof in);
    in.now_ms = now;
    pthread_mutex_lock(&S.img.lock);
    if (S.th_hlt >= 0) in.hlt_temp = sample(&S.img.temp_f[S.th_hlt]);
    if (S.th_rims_out >= 0) in.rims_outlet_temp = sample(&S.img.temp_f[S.th_rims_out]);
    if (S.m_kettle >= 0) in.kettle_temp = sample(&S.img.meter[S.m_kettle].temp_f);
    if (S.m_mash >= 0) in.mash_flow_gpm = sample(&S.img.meter[S.m_mash].flow_gpm);
    if (S.di_hlt_full >= 0) in.hlt_full = sample(&S.img.di[S.di_hlt_full]);
    pthread_mutex_unlock(&S.img.lock);
    in.still_temp = S.still_temp;
    in.heartbeat_ok = S.heartbeat_ok;
    in.still_mode = S.still_mode;

    struct il_requests rq;
    memset(&rq, 0, sizeof rq);
    memcpy(rq.duty, S.duty, sizeof rq.duty);
    memcpy(rq.valve_open, S.valve_req, sizeof rq.valve_open);
    memcpy(rq.valve_since, S.valve_since, sizeof rq.valve_since);
    il_eval(&S.cfg.il, &in, &S.ils, &rq, &S.ilr);

    char buf[48];
    for (int h = 0; h < HTR_N; h++) {
        uint32_t b = S.ilr.heater_block[h];
        if (b && S.duty[h] > 0) {
            /* Interlocks only force off, and the request is dropped: brewd must ask again. */
            S.duty[h] = 0;
            S.slot[h].dur_ms = 0;
            set_gpio(S.cfg.heat.h[h].output, 0);
            log_warn("%s heater off: %s", heater_name(h), il_describe(b, buf, sizeof buf));
            send_event("interlock", heater_name(h), b, "heater forced off");
        }
        S.prev_heater_block[h] = b;
    }
    static const char *vnames[VLV_N] = { "hlt_fill_valve", "chill_water_valve" };
    for (int v = 0; v < VLV_N; v++) {
        uint32_t b = S.ilr.valve_block[v];
        if (b && S.valve_req[v]) {
            S.valve_req[v] = 0;
            set_coil_want(S.valve_coil[v], 0);
            log_warn("%s closed: %s", vnames[v], il_describe(b, buf, sizeof buf));
            send_event("interlock", vnames[v], b, "valve closed");
        }
        S.prev_valve_block[v] = b;
    }
}

/* New heater windows only at a cycle boundary, so windows never shift mid-cycle and overlap. */
static void schedule_cycle(void)
{
    double watts[HTR_N];
    for (int h = 0; h < HTR_N; h++)
        watts[h] = S.cfg.heat.h[h].watts;
    pwr_schedule(HTR_N, S.duty, watts, S.cfg.heat.priority, S.cfg.heat.budget_w,
                 S.cfg.heat.pwm_cycle_ms, S.slot);
    pthread_mutex_lock(&S.img.lock);
    for (int h = 0; h < HTR_N; h++)
        S.img.heater_applied[h] = S.slot[h].dur_ms / (double)S.cfg.heat.pwm_cycle_ms;
    pthread_mutex_unlock(&S.img.lock);
}

static void pwm_tick(int64_t now)
{
    int cycle = S.cfg.heat.pwm_cycle_ms;
    if (now - S.cycle_start >= cycle) {
        S.cycle_start += (now - S.cycle_start) / cycle * cycle;
        schedule_cycle();
    }
    /* Energy since the last tick at the power that was on during it. */
    static int64_t last_tick;
    static double last_on_w;
    if (last_tick)
        pwr_avg_add(&S.avg, last_on_w, (int)(now - last_tick), now);
    last_tick = now;

    int t = (int)(now - S.cycle_start);
    double on_w = 0;
    for (int h = 0; h < HTR_N; h++) {
        int on = !S.o.read_only && pwr_is_on(&S.slot[h], cycle, t) && S.ilr.heater_block[h] == 0;
        set_gpio(S.cfg.heat.h[h].output, on);
        if (on)
            on_w += S.cfg.heat.h[h].watts;
    }
    last_on_w = on_w;

    /* S9 backstop: the scheduler should make this impossible. 2 % margin for tick jitter. */
    if (pwr_avg_watts(&S.avg) > S.cfg.heat.budget_w * 1.02 && !S.s9_tripped) {
        S.s9_tripped = 1;
        heaters_all_off();
        log_err("S9: average heater power above budget - all heaters off");
        send_event("interlock", "heaters", IL_S9, "supply budget exceeded");
    } else if (S.s9_tripped && pwr_avg_watts(&S.avg) < S.cfg.heat.budget_w * 0.5) {
        S.s9_tripped = 0;
    }
    if (S.s9_tripped)
        for (int h = 0; h < HTR_N; h++)
            S.duty[h] = 0;
}

/* ---------- startup ---------- */

static int open_outputs(void)
{
    for (int i = 0; i < CFG_MAX_OUT; i++) {
        S.gpio_fd[i] = -1;
        S.gpio_level[i] = 0;
    }
    if (S.o.read_only || S.o.sim)
        return 0;
    for (int i = 0; i < S.cfg.n_out; i++) {
        S.gpio_fd[i] = gpio_open_out(S.cfg.out[i].gpio);   /* driven low before output mode */
        if (S.gpio_fd[i] < 0) {
            log_err("%s (gpio %d): %s", S.cfg.out[i].name, S.cfg.out[i].gpio, strerror(errno));
            return -1;
        }
    }
    return 0;
}

static int start_threads(void)
{
    S.bus.cfg = &S.cfg;
    S.bus.img = &S.img;
    S.bus.stop = &S.stop;
    S.bus.read_only = S.o.read_only;
    S.bus.time_scale = bclock_scale();

    void *(*fns[3])(void *);
    int n = 0;
    if (S.o.sim) {
        fns[n++] = sim_thread;
    } else {
        if (S.o.bus_i2c) fns[n++] = i2c_thread;
        if (S.o.bus_fw && S.cfg.fw.n_coil + S.cfg.fw.n_ai + S.cfg.fw.n_di > 0) fns[n++] = freewave_thread;
        if (S.o.bus_cor && S.cfg.cor.n > 0) fns[n++] = coriolis_thread;
    }
    for (int i = 0; i < n; i++) {
        int e = pthread_create(&S.threads[i], NULL, fns[i], &S.bus);
        if (e) {
            log_err("pthread_create: %s", strerror(e));
            return -1;
        }
        S.n_threads++;
    }
    return 0;
}

static void watchdog_open(void)
{
    S.wd_fd = -1;
    if (!S.o.watchdog_path)
        return;
    S.wd_fd = open(S.o.watchdog_path, O_WRONLY | O_CLOEXEC);
    if (S.wd_fd < 0) {
        log_err("watchdog %s: %s", S.o.watchdog_path, strerror(errno));
        return;
    }
    int t = WATCHDOG_TIMEOUT_S;
    if (ioctl(S.wd_fd, WDIOC_SETTIMEOUT, &t) < 0)
        log_warn("watchdog: cannot set timeout: %s", strerror(errno));
    log_info("hardware watchdog %s, timeout %d s", S.o.watchdog_path, t);
}

static void watchdog_close(void)
{
    if (S.wd_fd < 0)
        return;
    if (write(S.wd_fd, "V", 1) != 1)        /* magic close: disarm on a clean exit */
        log_warn("watchdog: magic close failed");
    close(S.wd_fd);
}

static void resolve_roles(void)
{
    const struct site_config *c = &S.cfg;
    S.th_hlt = cfg_therm_by_role(c, "hlt_temp");
    S.th_rims_out = cfg_therm_by_role(c, "rims_outlet_temp");
    S.m_mash = cfg_meter_by_role(c, "mash");
    S.m_kettle = cfg_meter_by_role(c, "kettle");
    S.di_hlt_full = cfg_di_by_role(c, "hlt_full_float");
    S.valve_coil[VLV_HLT_FILL] = cfg_coil_by_role(c, "hlt_fill_valve");
    S.valve_coil[VLV_CHILL] = cfg_coil_by_role(c, "chill_water_valve");
    if (S.th_hlt < 0 || S.th_rims_out < 0 || S.m_mash < 0 || S.m_kettle < 0)
        log_warn("config lacks a sensor role used by the interlocks; affected heaters stay off");
}

int main(int argc, char **argv)
{
    S.c.fd = -1;
    if (parse_opts(argc, argv, &S.o) < 0)
        return 2;
    log_init("brew-iod", S.o.verbose ? BLOG_DEBUG : BLOG_INFO);
    bclock_init(S.o.time_scale);

    char err[160];
    if (config_load(S.o.config_path, &S.cfg, err, sizeof err) < 0) {
        log_err("%s: %s", S.o.config_path, err);
        return 1;
    }

    if (!S.o.sim && !S.o.read_only) {
        long pid = guard_find_nodered("/proc");
        if (pid > 0) {
            log_err("Node-RED is running (pid %ld); refusing to drive outputs. "
                    "Use 'brewery-mode new' to switch systems.", pid);
            return 1;
        }
        if (pid < 0)
            log_warn("could not scan /proc for Node-RED");
    }
    if (S.o.outputs_off) {
        if (S.o.sim || S.o.read_only) {
            log_err("--outputs-off needs hardware mode");
            return 2;
        }
        return outputs_all_off(&S.cfg) == 0 ? 0 : 1;
    }

    io_image_init(&S.img, &S.cfg);
    resolve_roles();
    if (open_outputs() < 0)
        return 1;

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    S.listen_fd = ipc_listen(S.o.socket_path);
    if (S.listen_fd < 0) {
        log_err("cannot listen on %s: %s", S.o.socket_path, strerror(errno));
        return 1;
    }
    if (start_threads() < 0)
        return 1;
    watchdog_open();
    log_info("started (%s%s, time x%g), config %s, socket %s", S.o.sim ? "sim" : "hardware",
             S.o.read_only ? ", read-only" : "", bclock_scale(), S.o.config_path, S.o.socket_path);

    int64_t now = bclock_mono_ms();
    S.cycle_start = now;
    pwr_avg_init(&S.avg, (int)S.cfg.heat.window_s, now);
    int64_t next_pwm = now, next_il = now, next_snap = now + IPC_SNAPSHOT_PERIOD_MS;

    while (!stop_requested) {
        now = bclock_mono_ms();
        int timeout = next_pwm > now ? (int)(next_pwm - now) : 0;
        struct pollfd pf[2] = {
            { .fd = S.listen_fd, .events = POLLIN },
            { .fd = S.c.fd, .events = POLLIN },
        };
        if (poll(pf, 2, timeout) < 0 && errno != EINTR) {
            log_err("poll: %s", strerror(errno));
            break;
        }
        if (pf[0].revents & POLLIN)
            accept_client();
        if (S.c.fd >= 0 && pf[1].fd == S.c.fd && (pf[1].revents & (POLLIN | POLLHUP | POLLERR)))
            read_client();

        now = bclock_mono_ms();
        if (now >= next_il) {
            next_il = now + IL_TICK_MS;
            check_heartbeat(now);
            run_interlocks(now);
            if (S.wd_fd >= 0 && ioctl(S.wd_fd, WDIOC_KEEPALIVE, 0) < 0)
                log_warn("watchdog keepalive failed");
        }
        if (now >= next_pwm) {
            next_pwm += PWM_TICK_MS;
            if (next_pwm <= now)
                next_pwm = now + PWM_TICK_MS;
            pwm_tick(now);
        }
        if (now >= next_snap) {
            next_snap = now + IPC_SNAPSHOT_PERIOD_MS;
            if (S.c.fd >= 0)
                send_snapshot();
        }
    }

    heaters_all_off();
    atomic_store(&S.stop, 1);
    for (int i = 0; i < S.n_threads; i++)
        pthread_join(S.threads[i], NULL);
    /* Leave the plant safe: GPIOs low and every coil off (brewery-mode relies on this). */
    if (!S.o.sim && !S.o.read_only)
        outputs_all_off(&S.cfg);
    drop_client("shutting down");
    close(S.listen_fd);
    unlink(S.o.socket_path);
    watchdog_close();
    log_info("stopped");
    return 0;
}
